cmake_minimum_required(VERSION 3.22)
project(analogrx C CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

# Windows: keep <windows.h> (pulled in by libusb.h) from defining min/max and other noise.
if(WIN32)
  add_compile_definitions(NOMINMAX WIN32_LEAN_AND_MEAN)
endif()
set(COMPAT_DIR ${CMAKE_CURRENT_SOURCE_DIR}/src/platform/compat)  # <sys/resource.h> for kepyur's radio

# Our patched libusb (scripts/build-libusb.sh: WinUSB RAW_IO on request) ahead of MSYS2's, so devourer's
# pkg_check_modules(libusb-1.0) finds it. Without it the build still works, but 40 MS/s does not stream.
set(ARX_LIBUSB_DIR "C:/msys64/opt/arx-libusb" CACHE PATH "patched libusb install (scripts/build-libusb.sh)")
if(WIN32 AND EXISTS "${ARX_LIBUSB_DIR}/lib/pkgconfig/libusb-1.0.pc")
  set(ENV{PKG_CONFIG_PATH} "${ARX_LIBUSB_DIR}/lib/pkgconfig;$ENV{PKG_CONFIG_PATH}")
  set(ARX_LIBUSB_DLL "${ARX_LIBUSB_DIR}/bin/libusb-1.0.dll")
  message(STATUS "AnalogRX: patched libusb from ${ARX_LIBUSB_DIR}")
elseif(WIN32)
  get_filename_component(_mingw_bin_l "${CMAKE_CXX_COMPILER}" DIRECTORY)
  set(ARX_LIBUSB_DLL "${_mingw_bin_l}/libusb-1.0.dll")
  message(WARNING "AnalogRX: patched libusb not found (run scripts/build-libusb.sh): 40 MS/s will not stream")
endif()

# macOS: Homebrew has no mipsel binutils for the adapter's on-chip programs; they come prebuilt
# (mac/prebuilt-fw, through mac/mips-stub.sh). Homebrew's libraries (libusb, libjpeg-turbo) through pkg-config.
# macOS and Linux (a Raspberry Pi): the on-chip programs come prebuilt too (no cross binutils to install), unless
# -DARX_ASSEMBLE_FW=ON with mipsel binutils installed assembles them from wifi-sdr/src/fw.
option(ARX_ASSEMBLE_FW "assemble the adapter's on-chip programs with mipsel binutils instead of mac/prebuilt-fw" OFF)
if(NOT WIN32 AND NOT ARX_ASSEMBLE_FW)
  set(_mips_stub ${CMAKE_CURRENT_SOURCE_DIR}/mac/mips-stub.sh)
  execute_process(COMMAND chmod +x ${_mips_stub})
  set(MIPS_AS ${_mips_stub} CACHE FILEPATH "" FORCE)
  set(MIPS_LD ${_mips_stub} CACHE FILEPATH "" FORCE)
  set(MIPS_OBJCOPY ${_mips_stub} CACHE FILEPATH "" FORCE)
  # A build folder from before an on-chip program changed keeps the old one (its rule only looks at the .S): make it again
  file(GLOB _fw_bins CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/mac/prebuilt-fw/*.bin)
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${_fw_bins})
  foreach(_bin ${_fw_bins})
    get_filename_component(_n ${_bin} NAME_WE)
    set(_was ${CMAKE_CURRENT_BINARY_DIR}/kepyur/wifi-sdr/fw/${_n})
    if(EXISTS ${_was}.bin)
      file(SHA256 ${_bin} _new_sum)
      file(SHA256 ${_was}.bin _old_sum)
      if(NOT _new_sum STREQUAL _old_sum)
        file(REMOVE ${_was}.h)
        message(STATUS "on-chip program ${_n}: changed, made again")
      endif()
    endif()
  endforeach()
endif()
if(APPLE)
  enable_language(OBJCXX)
  foreach(_brew /opt/homebrew /usr/local)
    if(EXISTS ${_brew}/lib/pkgconfig)
      set(ENV{PKG_CONFIG_PATH} "${_brew}/lib/pkgconfig:${_brew}/opt/jpeg-turbo/lib/pkgconfig:${_brew}/opt/libusb/lib/pkgconfig:$ENV{PKG_CONFIG_PATH}")
    endif()
  endforeach()
endif()

# kepyur's native code, unchanged: the video decoder + scanner DSP (kepyur_dsp), wifi-sdr + devourer + libusb
# (wsdrcore), kepyur's radio (kepyur_radio) and its desktop tools (kp_replay, kp_live, kp_sim).
add_subdirectory(third_party/kepyur/native kepyur)
add_subdirectory(third_party/fpvdroid fpvdroid)  # fpvDROID's analog decoder, beside kepyur's
set(KEPYUR_NATIVE ${CMAKE_CURRENT_SOURCE_DIR}/third_party/kepyur/native)

if(WIN32)
  # Windows stdin/stdout default to text mode (CRLF translation, ^Z = EOF), which corrupts raw IQ/frame pipes.
  foreach(t kp_replay kp_live kp_sim)
    if(TARGET ${t})
      target_sources(${t} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src/platform/win_binary_stdio.cpp)
    endif()
  endforeach()
  foreach(t kepyur_radio kp_sim)
    if(TARGET ${t})
      target_include_directories(${t} BEFORE PRIVATE ${COMPAT_DIR})
    endif()
  endforeach()
  # kp_live hooks SIGPIPE, which Windows does not have (a broken pipe is just a failed write there).
  foreach(t kp_live kp_sim)
    if(TARGET ${t})
      target_compile_definitions(${t} PRIVATE SIGPIPE=SIGTERM)
    endif()
  endforeach()
  # kp_live streams from the adapter: WinUSB RAW_IO, and our libusb DLL beside it (ahead of MSYS2's on PATH)
  if(TARGET kp_live)
    target_sources(kp_live PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src/platform/win_libusb_env.cpp)
    # (a POST_BUILD can only hang off targets made in this file, so copy at configure time)
    file(COPY "${ARX_LIBUSB_DLL}" DESTINATION "${CMAKE_BINARY_DIR}/kepyur")
  endif()
endif()

# ---- our tools ----
# fuse.cpp is sums over samples: -ffast-math lets the compiler do several at once
set_source_files_properties(src/radio/fuse.cpp PROPERTIES COMPILE_OPTIONS "-O3;-ffast-math")
add_executable(gen_testsignal tools/gen_testsignal.cpp)
target_compile_options(gen_testsignal PRIVATE -O2 -Wall)

# ---- the app ----
if(TARGET wsdrcore AND WIN32)
  set(APP_COMMON src/app/main.cpp src/radio/radio.cpp src/radio/radio_hdz.cpp src/radio/analyse.cpp src/radio/hdz_repair.cpp src/platform/perf.cpp src/radio/combine.cpp src/radio/fuse.cpp src/dvr/dvr.cpp src/dvr/h264_file.cpp src/feeds/feed_server.cpp src/timing/timing.cpp src/app/voice.cpp src/league/league.cpp src/league/zipfile.cpp src/rh/rh_client.cpp src/rh/rh_sim.cpp
                 src/platform/win_libusb_env.cpp src/stream/live_out.cpp src/stream/rtmp.cpp src/stream/live_encoder_win.cpp src/vcam/vcam_writer.cpp src/lowlat/lowlat_win.cpp src/capture/capture_win.cpp src/capture/net_feed.cpp)
  set(APP_INCLUDES src/capture src/vcam src/lowlat src/stream src/platform src/radio src/feeds src/sim src/timing src/league src/rh src/dvr)
  # WebView2 via webview (header-only, MSYS2 mingw-w64-ucrt-x86_64-webview) for the window
  set(APP_LIBS kepyur_dsp hdz_dsp fpvd wsdrcore user32 shell32 ws2_32 windowscodecs ole32 oleaut32 advapi32 shlwapi version bcrypt sapi winmm sqlite3 mf mfplat mfreadwrite mfuuid uuid strmiids d3d11 dxgi setupapi cfgmgr32 powrprof)
  # the feeds' JPEGs: libjpeg-turbo, linked in (MSYS2 mingw-w64-ucrt-x86_64-libjpeg-turbo), about a third faster
  # than Windows' own encoder (WIC); without it the feeds fall back to WIC
  find_library(ARX_TURBOJPEG_LIB NAMES libturbojpeg.a turbojpeg)
  find_path(ARX_TURBOJPEG_INC turbojpeg.h)
  if(ARX_TURBOJPEG_LIB AND ARX_TURBOJPEG_INC)
    list(APPEND APP_LIBS ${ARX_TURBOJPEG_LIB})
    set_property(SOURCE src/feeds/feed_server.cpp APPEND PROPERTY COMPILE_DEFINITIONS ARX_TURBOJPEG)
  else()
    message(WARNING "libjpeg-turbo not found: the feeds use Windows' slower JPEG encoder (WIC)")
  endif()

  # Two products from one source (src/app/main.cpp, web\):
  #   PlayLeague  receivers + racing (timing, race start, voice, race board)
  #   PlayRX      receivers only: feeds in the app window and to OBS (ARX_EDITION_RX)
  # Each also as *_sim: virtual adapters and transmitters (src/sim) in place of wifi-sdr's receiver.
  add_executable(PlayLeague WIN32 ${APP_COMMON} src/radio/adapters.cpp)
  add_executable(PlayLeague_sim WIN32 ${APP_COMMON} src/sim/sim_receiver.cpp src/sim/sim_adapters.cpp)
  target_compile_definitions(PlayLeague_sim PRIVATE ANALOGRX_SIM)
  add_executable(PlayRX WIN32 ${APP_COMMON} src/radio/adapters.cpp)
  target_compile_definitions(PlayRX PRIVATE ARX_EDITION_RX)
  add_executable(PlayRX_sim WIN32 ${APP_COMMON} src/sim/sim_receiver.cpp src/sim/sim_adapters.cpp)
  target_compile_definitions(PlayRX_sim PRIVATE ARX_EDITION_RX ANALOGRX_SIM)

  # the release number shown in the window title and the UI: the VERSION file (CMake re-runs when it changes)
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/VERSION")
  file(READ "${CMAKE_CURRENT_SOURCE_DIR}/VERSION" ARX_VERSION)
  string(STRIP "${ARX_VERSION}" ARX_VERSION)

  get_filename_component(_mingw_bin "${CMAKE_CXX_COMPILER}" DIRECTORY)
  foreach(t PlayLeague PlayLeague_sim PlayRX PlayRX_sim)
    # the version only into the one file that uses it: a new version then recompiles main.cpp, not every file
    set_source_files_properties(src/app/main.cpp PROPERTIES COMPILE_DEFINITIONS ARX_VERSION="${ARX_VERSION}")
    target_include_directories(${t} BEFORE PRIVATE ${COMPAT_DIR} ${APP_INCLUDES})
    target_link_libraries(${t} PRIVATE ${APP_LIBS})
    target_compile_options(${t} PRIVATE -O2 -Wall -Wno-format)  # %zu: MinGW false alarm (UCRT has it)
    target_link_options(${t} PRIVATE -static-libgcc -static-libstdc++)
    # ship the MinGW runtime DLLs next to the app so it starts outside the MSYS2 shell
    if(MINGW)
      foreach(dll "${ARX_LIBUSB_DLL}" "${_mingw_bin}/libwinpthread-1.dll" "${_mingw_bin}/libsqlite3-0.dll")
        add_custom_command(TARGET ${t} POST_BUILD COMMAND ${CMAKE_COMMAND} -E copy_if_different
                           "${dll}" "$<TARGET_FILE_DIR:${t}>")
      endforeach()
    endif()
  endforeach()

  # the virtual cameras ("Play League Pilot 1" ...): a DirectShow source DLL that FPV Trackside, OBS and others load,
  # fed from the app's shared memory (src/vcam/vcam_shared.h); self-contained (no MinGW runtime DLLs)
  add_library(PlayLeagueCam SHARED src/vcam/vcam_filter.cpp)
  set_target_properties(PlayLeagueCam PROPERTIES PREFIX "" OUTPUT_NAME PlayLeagueCam)
  target_include_directories(PlayLeagueCam PRIVATE src/vcam)
  target_compile_options(PlayLeagueCam PRIVATE -O2 -Wall)
  target_link_libraries(PlayLeagueCam PRIVATE ole32 oleaut32 uuid strmiids gdi32 user32 advapi32)
  target_link_options(PlayLeagueCam PRIVATE -static)
endif()

# ---- the app on macOS (Apple silicon): the same engine and web UI, a .app per product ----
#   window: webview's WKWebView (third_party/webview, the same header as Windows' WebView2 build)
#   voice: AVSpeechSynthesizer (src/app/voice_mac.mm); DVR: AVFoundation's H.264 (src/dvr/h264_file_mac.mm)
#   feeds: libjpeg-turbo for the MJPEG; the engine loop on its own thread (src/platform/engine_loop.h)
# Build with mac/build.sh (Homebrew: cmake, pkg-config, libusb, jpeg-turbo).
if(TARGET wsdrcore AND APPLE)
  find_package(PkgConfig REQUIRED)
  pkg_check_modules(TURBOJPEG REQUIRED IMPORTED_TARGET libturbojpeg)
  set(MAC_COMMON src/app/main.cpp src/platform/perf.cpp src/app/mac_window.mm src/app/voice_mac.mm src/radio/radio.cpp src/radio/radio_hdz.cpp src/radio/analyse.cpp src/radio/hdz_repair.cpp src/radio/combine.cpp src/radio/fuse.cpp
                 src/dvr/dvr.cpp src/dvr/h264_file_mac.mm src/feeds/feed_server.cpp src/timing/timing.cpp src/league/league.cpp src/league/zipfile.cpp
                 src/rh/rh_client.cpp src/rh/rh_sim.cpp src/stream/live_out.cpp src/stream/rtmp.cpp src/stream/live_encoder_mac.mm src/capture/capture_stub.cpp src/capture/net_feed.cpp)
  set(MAC_INCLUDES src/capture src/stream src/platform src/app src/radio src/feeds src/sim src/timing src/league src/rh src/dvr third_party/webview)
  file(READ "${CMAKE_CURRENT_SOURCE_DIR}/VERSION" ARX_VERSION)
  string(STRIP "${ARX_VERSION}" ARX_VERSION)
  string(REGEX MATCH "^[0-9]+[.][0-9]+[.][0-9]+" ARX_VERSION_SHORT "${ARX_VERSION}")
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/VERSION")

  # name | product | bundle id | sources | defines (lists inside an entry: commas)
  set(_mac_apps
      "PlayLeague|Play League|playleague|src/radio/adapters.cpp|"
      "PlayRX|Play RX|playrx|src/radio/adapters.cpp|ARX_EDITION_RX"
      "PlayLeague_sim|Play League Sim|playleague.sim|src/sim/sim_receiver.cpp,src/sim/sim_adapters.cpp|ANALOGRX_SIM"
      "PlayRX_sim|Play RX Sim|playrx.sim|src/sim/sim_receiver.cpp,src/sim/sim_adapters.cpp|ARX_EDITION_RX,ANALOGRX_SIM")
  foreach(_app ${_mac_apps})
    string(REPLACE "|" ";" _f "${_app}")
    list(GET _f 0 t)
    list(GET _f 1 product)
    list(GET _f 2 idsuffix)
    list(GET _f 3 extra)
    list(GET _f 4 defs)
    string(REPLACE "," ";" extra "${extra}")
    string(REPLACE "," ";" defs "${defs}")
    add_executable(${t} MACOSX_BUNDLE ${MAC_COMMON} ${extra})
    if(defs)
      target_compile_definitions(${t} PRIVATE ${defs})
    endif()
    # the version only into the one file that uses it: a new version then recompiles main.cpp, not every file
    set_source_files_properties(src/app/main.cpp PROPERTIES COMPILE_DEFINITIONS ARX_VERSION="${ARX_VERSION}")
    target_include_directories(${t} BEFORE PRIVATE ${MAC_INCLUDES})
    target_link_libraries(${t} PRIVATE kepyur_dsp hdz_dsp fpvd wsdrcore PkgConfig::TURBOJPEG sqlite3
                          "-framework Cocoa" "-framework WebKit" "-framework AVFoundation" "-framework CoreMedia"
                          "-framework CoreVideo" "-framework VideoToolbox" "-framework Foundation")
    target_compile_options(${t} PRIVATE -O2 -Wall -Wno-format)
    set_source_files_properties(src/app/mac_window.mm src/app/voice_mac.mm src/dvr/h264_file_mac.mm
                                PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
    set_target_properties(${t} PROPERTIES
      OUTPUT_NAME "${product}"
      MACOSX_BUNDLE_INFO_PLIST ${CMAKE_CURRENT_SOURCE_DIR}/mac/Info.plist.in
      MACOSX_BUNDLE_BUNDLE_NAME "${product}"
      MACOSX_BUNDLE_GUI_IDENTIFIER "com.playleague.${idsuffix}"
      MACOSX_BUNDLE_SHORT_VERSION_STRING "${ARX_VERSION_SHORT}"  # macOS wants x.y.z here; the build number is in the bundle version
      MACOSX_BUNDLE_BUNDLE_VERSION "${ARX_VERSION}")
    # the web UI inside the bundle (Contents/Resources/web), refreshed on every build
    add_custom_command(TARGET ${t} POST_BUILD
      COMMAND ${CMAKE_COMMAND} -E copy_directory ${CMAKE_CURRENT_SOURCE_DIR}/web "$<TARGET_BUNDLE_CONTENT_DIR:${t}>/Resources/web")
  endforeach()
endif()

# ---- the app on Linux (a Raspberry Pi, headless): no window; the UI, feeds and OBS pages through a browser on
# another device (a PC, a tablet, a phone on the Pi's own Wi-Fi). Voice: espeak-ng + aplay; DVR: ffmpeg (the Pi 4's
# hardware H.264 encoder). Installed by linux/install.sh to /opt/play-league with a systemd service.
if(TARGET wsdrcore AND UNIX AND NOT APPLE)
  find_package(PkgConfig REQUIRED)
  find_package(Threads REQUIRED)
  pkg_check_modules(TURBOJPEG REQUIRED IMPORTED_TARGET libturbojpeg)
  pkg_check_modules(SQLITE REQUIRED IMPORTED_TARGET sqlite3)
  # the app window on a Linux desktop: WebKitGTK through webview (as WebView2 / WKWebView on Windows / macOS). Without
  # it (Raspberry Pi OS Lite, a server) the app is headless only; with it, it is still headless without a display.
  option(ARX_LINUX_WINDOW "Linux: the app window (needs WebKitGTK: webkit2gtk-4.1 or webkitgtk-6.0)" ON)
  if(ARX_LINUX_WINDOW)
    pkg_check_modules(WEBKIT QUIET IMPORTED_TARGET gtk+-3.0 webkit2gtk-4.1)
    if(NOT WEBKIT_FOUND)
      pkg_check_modules(WEBKIT QUIET IMPORTED_TARGET gtk4 webkitgtk-6.0)
    endif()
    if(WEBKIT_FOUND)
      message(STATUS "Linux: the app window (WebKitGTK)")
    else()
      message(STATUS "Linux: WebKitGTK not found (webkit2gtk-4.1): headless only")
    endif()
  endif()
  set(LINUX_COMMON src/app/main.cpp src/platform/perf.cpp src/app/voice_linux.cpp src/radio/radio.cpp src/radio/radio_hdz.cpp src/radio/analyse.cpp src/radio/hdz_repair.cpp src/radio/combine.cpp src/radio/fuse.cpp src/dvr/dvr.cpp
                   src/dvr/h264_file_linux.cpp src/feeds/feed_server.cpp src/timing/timing.cpp src/league/league.cpp src/league/zipfile.cpp
                   src/rh/rh_client.cpp src/rh/rh_sim.cpp src/stream/live_out.cpp src/capture/capture_stub.cpp src/capture/net_feed.cpp)
  file(READ "${CMAKE_CURRENT_SOURCE_DIR}/VERSION" ARX_VERSION)
  string(STRIP "${ARX_VERSION}" ARX_VERSION)
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/VERSION")
  # target | program name | sources | defines (lists inside an entry: commas)
  set(_linux_apps
      "PlayLeague|play-league|src/radio/adapters.cpp|"
      "PlayRX|play-rx|src/radio/adapters.cpp|ARX_EDITION_RX"
      "PlayLeague_sim|play-league-sim|src/sim/sim_receiver.cpp,src/sim/sim_adapters.cpp|ANALOGRX_SIM"
      "PlayRX_sim|play-rx-sim|src/sim/sim_receiver.cpp,src/sim/sim_adapters.cpp|ARX_EDITION_RX,ANALOGRX_SIM")
  foreach(_app ${_linux_apps})
    string(REPLACE "|" ";" _f "${_app}")
    list(GET _f 0 t)
    list(GET _f 1 prog)
    list(GET _f 2 extra)
    list(GET _f 3 defs)
    string(REPLACE "," ";" extra "${extra}")
    string(REPLACE "," ";" defs "${defs}")
    add_executable(${t} ${LINUX_COMMON} ${extra})
    if(defs)
      target_compile_definitions(${t} PRIVATE ${defs})
    endif()
    # the version only into the one file that uses it: a new version then recompiles main.cpp, not every file
    set_source_files_properties(src/app/main.cpp PROPERTIES COMPILE_DEFINITIONS ARX_VERSION="${ARX_VERSION}")
    target_include_directories(${t} BEFORE PRIVATE src/capture src/stream src/platform src/app src/radio src/feeds src/sim src/timing src/league src/rh src/dvr)
    target_link_libraries(${t} PRIVATE kepyur_dsp hdz_dsp fpvd wsdrcore PkgConfig::TURBOJPEG PkgConfig::SQLITE Threads::Threads)
    target_compile_options(${t} PRIVATE -O3 -Wall -Wno-format)  # -O3 like kepyur_dsp: the radio work is CPU-bound on a Pi
    if(WEBKIT_FOUND)
      target_compile_definitions(${t} PRIVATE ARX_LINUX_WINDOW)
      target_include_directories(${t} PRIVATE third_party/webview)
      target_link_libraries(${t} PRIVATE PkgConfig::WEBKIT)
    endif()
    set_target_properties(${t} PROPERTIES OUTPUT_NAME ${prog})
  endforeach()
endif()

# arx_usbmode: list adapters, switch them USB 2 <-> USB 3 (bring-up and port testing)
if(TARGET wsdrcore)
  add_executable(arx_usbmode tools/arx_usbmode.cpp src/radio/adapters.cpp src/platform/win_libusb_env.cpp)
  target_include_directories(arx_usbmode PRIVATE src/radio)
  target_link_libraries(arx_usbmode PRIVATE wsdrcore)
  target_compile_options(arx_usbmode PRIVATE -O2 -Wall)
endif()

# usb_speedtest: each adapter's real USB throughput (MB/s, % of samples received, restarts), alone and together
if(TARGET wsdrcore AND WIN32)
  add_executable(usb_speedtest tools/usb_speedtest.cpp src/radio/radio.cpp src/radio/radio_hdz.cpp src/radio/analyse.cpp src/radio/hdz_repair.cpp src/platform/perf.cpp src/radio/combine.cpp src/radio/fuse.cpp src/radio/adapters.cpp
                 src/platform/win_libusb_env.cpp)
  target_include_directories(usb_speedtest BEFORE PRIVATE ${COMPAT_DIR} src/platform src/radio)
  target_link_libraries(usb_speedtest PRIVATE kepyur_dsp hdz_dsp fpvd wsdrcore)
  target_compile_options(usb_speedtest PRIVATE -O2 -Wall -Wno-format)
  target_link_options(usb_speedtest PRIVATE -static-libgcc -static-libstdc++)
endif()

# fm_baseband: what is in a recording's FM-demodulated baseband (video-quality diagnostics)
add_executable(fm_baseband tools/fm_baseband.cpp)
target_link_libraries(fm_baseband PRIVATE kepyur_dsp)
target_compile_options(fm_baseband PRIVATE -O2 -Wall)

# league_test: checks of the race scoring and channel planning (src/league)
if(WIN32 OR APPLE)
  set(LEAGUE_TEST_SQLITE sqlite3)
elseif(TARGET PkgConfig::SQLITE)
  set(LEAGUE_TEST_SQLITE PkgConfig::SQLITE)
endif()
if(LEAGUE_TEST_SQLITE)
  add_executable(league_test tools/league_test.cpp src/league/league.cpp src/league/zipfile.cpp)
  target_include_directories(league_test PRIVATE src/league)
  target_link_libraries(league_test PRIVATE ${LEAGUE_TEST_SQLITE})
  target_compile_options(league_test PRIVATE -O2 -Wall)
endif()

# timing_test: the gate's lap detection on made-up signal levels (src/timing)
add_executable(timing_test tools/timing_test.cpp src/timing/timing.cpp)
target_include_directories(timing_test PRIVATE src/timing src/feeds)
target_compile_options(timing_test PRIVATE -O2 -Wall)

# hd_test: HD-mode picture features (channel filter, denoise, wide luma; 20 vs 40 MS/s) measured on a recording
add_executable(hd_test tools/hd_test.cpp)
target_link_libraries(hd_test PRIVATE kepyur_dsp)
target_compile_options(hd_test PRIVATE -O2 -Wall)
# hold_test: does the picture stay in place through noise, fades and lost samples (compared with the undamaged one)
add_executable(hold_test tools/hold_test.cpp)
target_link_libraries(hold_test PRIVATE kepyur_dsp)
target_compile_options(hold_test PRIVATE -O2 -Wall)
# wide_test: the widescreen-signal detection (PAL WSS / NTSC ID-1) on a recording (gen_testsignal --wss)
add_executable(wide_test tools/wide_test.cpp)
target_link_libraries(wide_test PRIVATE kepyur_dsp)
target_compile_options(wide_test PRIVATE -O2 -Wall)

# ab_test: two-antenna video (src/radio/combine.cpp) measured: A only, B only, switching, A + B combined
add_executable(ab_test tools/ab_test.cpp src/radio/combine.cpp src/radio/fuse.cpp)
target_include_directories(ab_test PRIVATE src/radio)
target_link_libraries(ab_test PRIVATE kepyur_dsp)
target_compile_options(ab_test PRIVATE -O2 -Wall)

# analyse_test: the signal analyser (src/radio/analyse.cpp): made-up rooms and recordings, does it name what is there
add_executable(analyse_test tools/analyse_test.cpp src/radio/analyse.cpp)
target_include_directories(analyse_test PRIVATE src/radio src/sim)
target_link_libraries(analyse_test PRIVATE hdz_dsp kepyur_dsp)
target_compile_options(analyse_test PRIVATE -O2 -Wall)

# eq_test: echo cancelling (src/radio/equalize.cpp) on a recording, before / after
add_executable(eq_test tools/eq_test.cpp src/radio/equalize.cpp)
target_include_directories(eq_test PRIVATE src/radio)
target_link_libraries(eq_test PRIVATE kepyur_dsp)
target_compile_options(eq_test PRIVATE -O2 -Wall)

# dvr_test: the DVR's H.264 encoder (src/dvr/h264_file.cpp) on a recording, and the MP4 read back
if(WIN32)
  add_executable(dvr_test tools/dvr_test.cpp src/dvr/h264_file.cpp)
  target_include_directories(dvr_test PRIVATE src/dvr)
  target_link_libraries(dvr_test PRIVATE kepyur_dsp mfplat mfreadwrite mfuuid ole32)
  target_compile_options(dvr_test PRIVATE -O2 -Wall)
endif()
