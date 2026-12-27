// AnalogRX: analog 5.8 GHz FPV receivers on Windows, one RTL8812BU adapter per pilot, each pilot's video
// served to OBS, lap timing from the adapters' second antenna input.
//
// The program is an engine plus a web UI:
//   - the engine (this file, on the main thread): adapters, one kepyur radio per pilot slot, the scanner,
//     lap timing, settings. A message-only window gives it timers and lets the HTTP threads call into it.
//   - the HTTP server (src/feeds): the UI (web\ folder: one design system for the app, the gate tuning, the
//     race board and the OBS pages), the JSON API below, and every pilot's video as MJPEG.
//   - the window: a WebView2 view of http://localhost:PORT/. The same UI works from any browser on the
//     network with --lan (a tablet for the race director).
//
// analogrx.exe uses the USB adapters. analogrx_sim.exe is the same app with simulated adapters and
// transmitters (--sim-adapters N, --sim FILE.cs16 ...; default: every rec\sim_*.cs16).
#ifdef _WIN32
#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <knownfolders.h>
#include <io.h>  // _commit
#else
// macOS / Linux: the engine loop under Win32's names, Unix process / path calls; macOS also the Cocoa bits
// (mac_window.mm). Linux: the app window on a desktop (WebKitGTK, ARX_LINUX_WINDOW), headless on a Pi / as the service.
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif
#include <csignal>
#include <pwd.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
#include "engine_loop.h"
#ifdef __APPLE__
#include "mac_window.h"
#endif
extern char **environ;
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iomanip>
#include <memory>
#include <mutex>
#include <random>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#ifndef __linux__
#include "webview/webview.h"  // the app window (WebView2 / WKWebView); Linux: below
#endif
#ifdef __linux__
// Linux: headless (a Pi, the service, no desktop, --headless) or the app window on a desktop (ARX_LINUX_WINDOW).
// Decided at the start of main(); until then (and in a build without the window) headless.
bool g_headless = true;
#endif

#include "adapters.h"
#include "receiver.h"  // wsdr::kPid8812bu
#include "usbmode.h"   // wsdr::request_usb3
#include "dvr.h"
#include "live_out.h"
#ifdef _WIN32
#include "vcam_writer.h"
#include "lowlat.h"
#endif
#include "feed_server.h"
#include "perf.h"
#include "log.h"
#include "radio.h"
#include "spectrum.h"
#include "league.h"     // @league-line
#include "zipfile.h"    // the full backup  // @league-line
#include "rh_client.h"  // @league-line
#include "capture.h"
#include "net_feed.h"
#include "timing.h"
#include "bringup.h"  // short waits kept short while an adapter opens
#include "usb_info.h"  // USB check: host controller, power source and plan
#include "voice.h"  // @league-line
#ifdef ANALOGRX_SIM
#include "sim.h"
#endif
#if defined(__linux__) && defined(ARX_LINUX_WINDOW)
// the app window on a Linux desktop (WebKitGTK). After the other headers: GTK brings in X11's, whose macros (None,
// Status, Bool ...) would break devourer's enums; dropped again for the rest of this file.
#include "webview/webview.h"
#undef None
#undef Status
#undef Bool
#undef Success
#undef Always
#undef True
#undef False
#endif

namespace {

using arx::kMaxSlots;

// ---------------------------------------------------------------- small helpers
#ifndef _WIN32
// macOS: file names are UTF-8; std::filesystem converts to and from the wide strings the Windows code uses
std::string narrow(const std::wstring &w) {
  const auto u = std::filesystem::path(w).u8string();
  return std::string(u.begin(), u.end());
}
std::wstring widen(const std::string &s) { return std::filesystem::path(std::u8string(s.begin(), s.end())).wstring(); }
// Explorer's "open this folder / URL": Finder or the default browser, through /usr/bin/open (not waited for)
void open_with_system(const std::string &target) {
#ifdef __linux__
  if (g_headless) return;  // headless: no desktop to open it on
  pid_t pid = 0;
  const char *argv[] = {"xdg-open", target.c_str(), nullptr};  // the desktop's default browser / file manager
  if (posix_spawnp(&pid, argv[0], nullptr, nullptr, const_cast<char *const *>(argv), environ) == 0)
#else
  pid_t pid = 0;
  const char *argv[] = {"/usr/bin/open", target.c_str(), nullptr};
  if (posix_spawn(&pid, argv[0], nullptr, nullptr, const_cast<char *const *>(argv), environ) == 0)
#endif
    std::thread([pid] { int st = 0; waitpid(pid, &st, 0); }).detach();
}
constexpr int SW_SHOWNORMAL = 1;
void ShellExecuteW(void *, const wchar_t *, const wchar_t *target, const wchar_t *, const wchar_t *, int) {
  open_with_system(narrow(target));
}
void ShellExecuteA(void *, const char *, const char *target, const char *, const char *, int) { open_with_system(target); }
// Windows' local date and time, for the few places that format one
struct SYSTEMTIME {
  int wYear, wMonth, wDay, wHour, wMinute, wSecond, wMilliseconds;
};
void GetLocalTime(SYSTEMTIME *t) {
  const auto now = std::chrono::system_clock::now();
  const std::time_t tt = std::chrono::system_clock::to_time_t(now);
  std::tm lt{};
  localtime_r(&tt, &lt);
  *t = {lt.tm_year + 1900, lt.tm_mon + 1, lt.tm_mday, lt.tm_hour, lt.tm_min, lt.tm_sec,
        static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count() % 1000)};
}
void CreateDirectoryW(const wchar_t *p, void *) {
  std::error_code ec;
  std::filesystem::create_directories(std::filesystem::path(p), ec);
}
std::string home_dir() {
  const char *h = std::getenv("HOME");
  if (h && *h) return h;
  const passwd *pw = getpwuid(getuid());
  return pw && pw->pw_dir ? pw->pw_dir : "/tmp";
}
#else
std::string narrow(const std::wstring &w) {
  if (w.empty()) return {};
  const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
  std::string s(n, '\0');
  WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
  return s;
}
[[maybe_unused]] std::wstring widen(const std::string &s) {  // (Play RX: unused on Windows)
  if (s.empty()) return {};
  const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
  std::wstring w(n, L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
  return w;
}
#endif

// Minimal JSON lookups: Radio::status_json() and the UI's request bodies (JSON.stringify: no spaces).
// The first occurrence of a key wins (top level or "video" for every key used here).
double jnum(const std::string &j, const char *key, double def = 0) {
  const std::string k = std::string("\"") + key + "\":";
  const size_t p = j.find(k);
  return p == std::string::npos ? def : std::strtod(j.c_str() + p + k.size(), nullptr);
}
bool jhas(const std::string &j, const char *key) { return j.find(std::string("\"") + key + "\":") != std::string::npos; }
bool jbool(const std::string &j, const char *key) {
  const std::string k = std::string("\"") + key + "\"";
  size_t p = j.find(k);
  if (p == std::string::npos) return false;
  p += k.size();
  while (p < j.size() && (j[p] == ' ' || j[p] == ':' || j[p] == '\t' || j[p] == '\n' || j[p] == '\r')) p++;  // "key": true
  return j.compare(p, 4, "true") == 0;
}
std::string jstr(const std::string &j, const char *key) {
  const std::string k = std::string("\"") + key + "\":\"";
  const size_t p = j.find(k);
  if (p == std::string::npos) return {};
  std::string o;
  for (size_t i = p + k.size(); i < j.size() && j[i] != '"'; i++) {
    if (j[i] == '\\' && i + 1 < j.size()) i++;
    o += j[i];
  }
  return o;
}
// Cut UTF-8 text to at most `max` bytes without splitting a character (an accented letter, an emoji) in two
void utf8_cut(std::string &s, size_t max) {
  if (s.size() <= max) return;
  size_t n = max;
  while (n > 0 && (static_cast<unsigned char>(s[n]) & 0xC0) == 0x80) n--;  // s[n] continues a character: back to its start
  s.resize(n);
}
std::string q(const std::string &s) {  // JSON string literal
  std::string o = "\"";
  for (char c : s) {
    if (c == '"' || c == '\\') o += '\\';
    if (static_cast<unsigned char>(c) < 0x20) continue;
    o += c;
  }
  return o + "\"";
}
std::string num(double v, int prec = 1) {
  char b[48];
  std::snprintf(b, sizeof b, "%.*f", prec, std::isfinite(v) ? v : 0.0);
  return b;
}

int64_t now_ms() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

#if defined(__linux__) && !defined(ARX_EDITION_RX)
// A Raspberry Pi (taken outside, run from phones) or a Linux PC (video, like Windows): the first start's settings differ
bool on_a_pi() {
  std::ifstream f("/proc/device-tree/model");
  std::string m;
  std::getline(f, m, '\0');
  return m.find("Raspberry Pi") != std::string::npos || m.find("Compute Module") != std::string::npos;
}
#endif
// ---------------------------------------------------------------- settings (engine thread)
struct Settings {
  std::string bands = "R";  // channel bands offered in the UI (A B E F R L); Raceband only by default
  bool lan = false;         // serve the UI and feeds to other devices on the network (applies at next start)
  bool guided = true;       // guided race start: video check, gate check, review, staging
  int passes = 2;           // gate passes per pilot in the gate check
  // automatic gate tuning: the gate check applies clear-cut suggestions itself (marginal / not picked up, at most
  // twice a pilot, then a recheck) and goes straight to staging once every pilot is good. Off = all by hand.
  bool auto_gate = false;
  bool buzz_pass = false;   // the Pi's buzzer blips on each gate pass (setting up the gate alone)  // @league-line
  bool voice = true;        // spoken prompts on this PC
  int volume = 100;         // 0..100
  int rate = 0;             // speech speed -5..5
  int pitch = 0;            // voice pitch -10..10
  std::string voice_id;     // the Windows voice (SAPI token id); "" = Windows' default
  std::string precheck = "brief";
  // timing only: no video; each adapter times up to 4 pilots on neighbouring channels (lap timing for more
  // pilots than adapters, and a light load: a Raspberry Pi times 4+ pilots)
#if defined(__linux__) && !defined(ARX_EDITION_RX)  // (Play RX shows video on Linux too)
  bool timing_only = on_a_pi();  // a Pi: timing only and portable by default (easy to turn off from a PC, hard to turn on from a phone)
#else
  bool timing_only = false;
#endif
  // timing only, experimental: let one adapter take 3 neighbouring Raceband pilots (74 MHz from the lowest to the
  // highest: the outer two at the very edges of the adapter's ~77 MHz view, weaker and partly cut off)
  bool timing_wide = false;
  // timing only: up to 4 pilots on channels that fit one adapter's view (F1..F4) wherever channels are planned
  bool one_adapter = false;
  // portable mode: a Raspberry Pi taken outside, run from phones (the field page, /field): lap timing only, the
  // voice spoken by the phones. Turning it on also turns timing only on.
#if defined(__linux__) && !defined(ARX_EDITION_RX)
  bool portable = on_a_pi();
#else
  bool portable = false;
#endif
  // gate check callouts: full (every pass) | brief (each pilot once) | minimal
  bool call_laps = true;    // speak each lap during the race
  bool comb = true;         // picture: comb filter (no ringing) vs the classic notch (DecoderOpts::luma_filter via ARX_LUMA)
  int msps = 20;            // receiver sample rate while watching: 20 (robust on Windows USB) or 40 (wider, cleaner)
  bool diversity = true;    // video from both of each adapter's antennas (A + B combined), like diversity goggles
  bool fpvd = false;        // ... or fpvDROID's decoder and its own way of combining them (radio/fpvd.h), with:
  bool fd_recover = true, fd_noise = true, fd_hold = true, fd_levels = false;  // its picture switches (arx::FpvdOpts)
  bool fusion = false;      // ... through a filter each (radio/fuse.h) instead of one weight each
  // the DVR: every slot recorded while it is on (H.264 MP4), oldest deleted past the limit. Play League: on from the
  // start; Play RX: off at every start, until Record is pressed (load_settings)
  bool dvr_on = true;
  std::string dvr_dir;      // "" = Videos\<the app's name> (simulator: next to the app)
  double dvr_max_gb = 100;
  std::string dvr_quality = "standard";  // small | standard | high | max | custom (dvr_mbps, the same for every feed)
  double dvr_mbps = 6;
  int dvr_hold_s = 10;        // a lost feed: seconds its recording goes on, waiting for it (dvr_hold_ok)
  bool dvr_nosignal = false;  // go on recording a slot with no signal: its static (analog), else black
  // @league-begin
  std::string scene_replay; // the OBS scene the Replay page cuts to
  std::string obs_layout;   // a layout from the layout editor that switches OBS scenes ("" = the phases above)
  // @league-end
  bool repair = false;      // sparkle repair: FM clicks patched over, badly hit lines kept from the last field
  bool offset_tune = true;  // tune each receiver ~4 MHz beside its pilot (off the chip's DC point: no edge stripes)
  bool acomb = true;        // adaptive comb: clean OSD text (no halo, no rainbow edges); NTSC with the comb filter on
  bool smooth_lines = true; // each field's lines in place, the lines between interpolated (no stair-steps, no bobbing)
  bool two_core = false;    // each feed decoded on two cores (kp::set_two_core_decode): slower PCs whose one core can't keep up
  bool hd = false;          // HD picture on every feed (Live view's HD button): steady picture, channel filter
  bool sharp_osd = true;    // Sharp OSD (Settings -> Picture): clean colour at sharp edges + still weave (full vertical detail where still)
  bool hdz_clean = true;    // HDZero clean-up (Settings -> Picture): badly received blocks kept as they were, strays repaired
  bool show_static = false; // analog, no signal: the receiver's static instead of NO SIGNAL (Settings -> Picture)
  bool sharp_feeds = true;  // Sharper feeds (Settings -> Picture): lighter JPEG compression to the app and OBS on this computer
  bool usb3_recovery = true; // USB 3 recovery (Settings -> Receivers): free a locked-up adapter USB link in place (wsdr::set_usb3_recovery)
  // a race without a heat loaded (Start race on whoever is in the slots): its format
  std::string quick_mode = "laps";  // laps (first to N, the default) | practice | timed | best3
  int quick_laps = 3;
  int quick_time = 120;  // s
  bool quick_cap = false;  // first to N laps: the race also stops at quick_time (whoever is ahead then wins)
  int64_t pin_league = 0;  // the league pinned to the Dashboard (0 none)
  // OBS scene switching (obs-websocket, built into OBS 28+), driven from the app window
  bool obs_on = false;
  // the OBS pages (browser sources): off = blank and idle, no video encoded for them (the top bar's OBS switch)
  bool obs_sources = true;
  std::string obs_url = "ws://localhost:4455";
  // FPV Trackside: every pilot's video as an RTMP stream to rtmp://<host>:<port + slot - 1> (Trackside's RTMP Server
  // sources listen on 19301, 19302, ...)
  bool ts_on = false;
  std::string ts_host = "127.0.0.1";
  int ts_port = 19301, ts_fps = 30, ts_kbps = 2500;
  int vcam_mask = 0;  // virtual cameras other programs list: bit n = "<product> Pilot n" (none until switched on)
  bool ts_bars = false;  // the 4:3 picture with black bars in the 16:9 stream (off: filling it; Trackside's 4:3 views)
  std::string obs_pass;  // handed only to the app window (a bound function), never over HTTP
  std::string scene_pre, scene_race, scene_results;  // "" = don't switch for that phase
  // RotorHazard does the lap timing (Play League hosts the race)
  bool rh_on = false;
  std::string rh_url = "http://localhost:5000";
  std::string rh_user, rh_pass;  // RH's admin login (race control, frequencies); never sent to the UI
  bool rh_sync = true;           // set RH's node frequencies to the slots' channels
  std::string rh_skip;           // RH nodes left out (1-based, "3,5"): a faulty node, or one kept for something else
  bool rh_control = true;        // stage / stop RH's race with ours (laps mode)
  // feed node: this PC lends its adapters to a race PC on the network (src/capture/net_feed.h)
  bool node_mode = false;
  std::string node_name;  // what race PCs list it as ("" = the computer name)
  std::string nodes;      // race PC: feed nodes added by hand, "host:port" comma separated
  std::string rh_mode = "laps";  // laps: RH's laps | crossings: RH's raw gate crossings, timed here
  bool lowlat_solo = false;      // low latency mode: pause the other feeds while it is on
  bool setup_done = true;        // the guided setup was finished or closed (false: a new installation, it opens at the start)
  std::string seen_version;      // the version whose What's new note was closed on this computer (shown again after an update)
} g_settings;
std::filesystem::path dvr_folder();  // the DVR's folder (Settings, else the app's own in Videos)
// Settings -> Recording -> Quality: megabits a second for an analog picture (measured with dvr_test on a real
// recording: brightness PSNR 28 / 31 / 33 / 36 dB). HDZero's bigger pictures get more (Dvr::configure, scaled).
double dvr_quality_mbps(const std::string &q) { return q == "small" ? 2 : q == "standard" ? 4 : q == "high" ? 8 : q == "max" ? 15 : 0; }
bool dvr_hold_ok(int s) { return s == 0 || s == 5 || s == 10 || s == 15 || s == 30 || s == 60; }  // as offered in Settings
bool dvr_quality_ok(const std::string &q) { return q == "custom" || dvr_quality_mbps(q) > 0; }
constexpr const char *kAllBands = "ABEFRL";

// The channel a frequency is: `prefer` when it names one within 3 MHz (R7 and F8 are both 5880), else the
// nearest in an enabled band, else the nearest in any band. "" when none is within 3 MHz.
std::string channel_name(double mhz, const std::string &prefer = {}) {
  const kp::FpvChannel *best = nullptr;
  auto pick = [&](bool enabled_only) {
    for (const auto &c : kp::fpv_channels()) {
      if (std::fabs(c.mhz - mhz) > 3) continue;
      if (enabled_only && g_settings.bands.find(c.name[0]) == std::string::npos) continue;
      if (!best || std::fabs(c.mhz - mhz) < std::fabs(best->mhz - mhz)) best = &c;
    }
  };
  for (const auto &c : kp::fpv_channels())
    if (prefer == c.name && std::fabs(c.mhz - mhz) <= 3) return c.name;
  pick(true);
  if (!best) pick(false);
  return best ? best->name : "";
}

std::wstring exe_dir() {
#ifdef _WIN32
  wchar_t p[MAX_PATH];
  GetModuleFileNameW(nullptr, p, MAX_PATH);
  std::wstring s = p;
#else
  char buf[4096];
  uint32_t n = sizeof buf;
#ifdef __APPLE__
  std::wstring s = _NSGetExecutablePath(buf, &n) == 0 ? widen(std::filesystem::canonical(buf).string()) : L"./x";
#else
  (void)n;
  std::error_code ec;
  const auto self = std::filesystem::read_symlink("/proc/self/exe", ec);
  std::wstring s = ec ? std::wstring(L"./x") : widen(self.string());
  (void)buf;
#endif
#endif
  return s.substr(0, s.find_last_of(L"\\/") + 1);
}

// ---------------------------------------------------------------- log
struct LogRing {
  std::mutex m;
  std::deque<std::string> lines;
  uint64_t seq = 0;  // lines ever logged; lines.back() is number seq
} g_log;
#ifdef __linux__
// Linux: the log also in <data folder>/log.txt (the previous run's in log.prev.txt), to read over SSH whether
// the app runs in its window, from a terminal or as the service. Opened in main() once the data folder is known.
FILE *g_log_file = nullptr;
#endif

void log_sink(kp::LogLevel l, const char *line) {
  static const char *tag[] = {"D", "I", "W", "E"};
  std::lock_guard<std::mutex> g(g_log.m);
  g_log.lines.push_back(std::string(tag[static_cast<int>(l)]) + " " + line);
#ifdef __linux__
  std::fprintf(stderr, "%s %s\n", tag[static_cast<int>(l)], line);  // the service's journal
  if (g_log_file) std::fprintf(g_log_file, "%s %s\n", tag[static_cast<int>(l)], line), std::fflush(g_log_file);
#endif
  while (g_log.lines.size() > 500) g_log.lines.pop_front();
  g_log.seq++;
}

// ---------------------------------------------------------------- state
HWND g_engine = nullptr;  // message-only window: timers + calls from the HTTP threads
constexpr UINT WM_APP_OPENED = WM_APP + 2;    // wParam = slot (0 = the scanner): its open() finished
constexpr UINT WM_APP_ADAPTERS = WM_APP + 3;  // the adapter list was refreshed
constexpr UINT WM_APP_CALL = WM_APP + 4;      // lParam = std::function<void()>*: run it on the engine thread
constexpr UINT_PTR kTimerStatus = 1;          // 250 ms: radio status, adapter assignment
constexpr UINT_PTR kTimerTiming = 2;          // 50 ms: levels -> lap detectors
#ifdef __linux__
// Headless Linux waits for SIGINT / SIGTERM with sigwait() in main(): block them before ANY thread starts (the
// globals below start threads, e.g. the voice), so every thread inherits the mask and the signal reaches main.
const bool g_signals_blocked = [] {
  sigset_t set;
  sigemptyset(&set);
  sigaddset(&set, SIGINT);
  sigaddset(&set, SIGTERM);
  return pthread_sigmask(SIG_BLOCK, &set, nullptr) == 0;
}();
#endif
arx::FeedServer g_feeds;
arx::Dvr g_dvr;
arx::LiveOut g_live;  // FPV Trackside / RTMP: every pilot's video as a stream
#ifdef _WIN32
arx::VCamWriter g_vcam;  // virtual cameras: every pilot as its own video device ("Play League Pilot 1" ...)
arx::LowLatWindow g_lowlat;  // low latency mode: one pilot in its own Direct3D window, drawn line by line
#endif
arx::Timing g_timing;
// RotorHazard nodes left out (Settings): "3, 5" -> {3, 5}
std::vector<int> rh_skip_list(const std::string &s) {
  std::vector<int> v;
  for (size_t i = 0; i < s.size();) {
    if (!std::isdigit(static_cast<unsigned char>(s[i]))) {
      i++;
      continue;
    }
    const int x = std::atoi(s.c_str() + i);
    if (x >= 1 && x <= 64 && std::find(v.begin(), v.end(), x) == v.end()) v.push_back(x);
    while (i < s.size() && std::isdigit(static_cast<unsigned char>(s[i]))) i++;
  }
  std::sort(v.begin(), v.end());
  return v;
}
// @league-begin
// The voice (race prompts + the start tone on this PC), and a log of everything it says for phones: the field page
// (/field) speaks it in the phone's browser, since outside the Pi has no speaker. Each phrase or tone gets a number;
// GET /api/voice/said?since=N returns the newer ones. Logged even with this PC's voice off (the phone has its own switch).
struct VoiceOut {
  struct Said {
    int64_t seq = 0;
    double t = 0;
    std::string text;      // words; empty: a tone (hz, ms), or with hz 0 a "cut" (everything queued dropped)
    int hz = 0, ms = 0;
    bool now = false;      // the start tone: cuts the speech short
  };
  arx::Voice v;
  std::mutex m;
  std::deque<Said> log;
  std::deque<std::pair<std::string, double>> recent;  // the voice's repeat guard, mirrored
  int64_t seq = 0;
  void add(const std::string &text, int hz, int ms, bool now, bool force = false) {
    std::lock_guard<std::mutex> l(m);
    const double t = arx::now_s();
    if (!text.empty() && !force) {  // the same words within 6 s: once (as the voice itself does)
      while (!recent.empty() && t - recent.front().second > 6) recent.pop_front();
      for (const auto &r : recent)
        if (r.first == text) return;
      recent.push_back({text, t});
    }
    log.push_back({++seq, t, text, hz, ms, now});
    while (log.size() > 60) log.pop_front();
  }
  void say(const std::string &text, bool force = false) {
    add(text, 0, 0, false, force);
    v.say(text, force);
  }
  void tone(int hz, int ms) {
    add({}, hz, ms, false);
    v.tone(hz, ms);
  }
  void tone_now(int hz, int ms) {
    add({}, hz, ms, true);
    v.tone_now(hz, ms);
  }
  void clear() {
    add({}, 0, 0, true);
    v.clear();
  }
  void set(bool enabled, int volume, int rate, int pitch = 0, const std::string &voice_id = {}) { v.set(enabled, volume, rate, pitch, voice_id); }
  std::vector<arx::Voice::Info> voices() { return v.voices(); }
  // since < 0: only the current number (a phone that just opened the page must not hear the old ones)
  std::string json(double since) {
    std::lock_guard<std::mutex> l(m);
    std::ostringstream o;
    o << "{\"seq\":" << seq << ",\"now\":" << num(arx::now_s(), 3) << ",\"items\":[";
    bool comma = false;
    if (since >= 0)
      for (const Said &x : log) {
        if (x.seq <= since) continue;
        o << (comma ? "," : "") << "{\"seq\":" << x.seq << ",\"t\":" << num(x.t, 3) << ",\"text\":" << q(x.text) << ",\"hz\":" << x.hz
          << ",\"ms\":" << x.ms << ",\"now\":" << (x.now ? "true" : "false") << "}";
        comma = true;
      }
    o << "]}";
    return o.str();
  }
};
VoiceOut g_voice;
// @league-end

// A live event for the UI and the overlays (/ws/events): {"type":"...", ...extra}
[[maybe_unused]] void emit(const char *type, const std::string &extra = {}) {  // (Play RX: nothing to announce)
  g_feeds.publish(std::string("{\"type\":\"") + type + "\"" + extra + "}");
}

// The two products built from this file: Play League (receivers + racing) and Play RX (receivers only:
// feeds to the app window and OBS; no timing, race, race start or voice).
#ifdef ARX_EDITION_RX
constexpr bool kRx = true;
constexpr const char *kProduct = "Play RX";
#else
constexpr bool kRx = false;
constexpr const char *kProduct = "Play League";
#endif

// the release, from the VERSION file (CMake passes it in)
#ifndef ARX_VERSION
#define ARX_VERSION "dev"
#endif
constexpr const char *kVersion = ARX_VERSION;
// A radio being opened on a worker thread (open() blocks ~5 s for chip bring-up).
struct Rx {
  std::unique_ptr<kp::Radio> radio;
  std::thread opener;
  std::atomic<bool> opening{false};
  std::string adapter;  // the adapter id it holds ("" = none)
  std::string error;
  std::string status;   // Radio::status_json(), polled
  int64_t retry_ms = 0; // don't try to (re)open before this
  // given up after a fault, or it would not open: opened again after reopen_delay_ms(), shown as "Reconnecting". Both
  // reset once it has streamed for 2 s.
  int reopens = 0;
  bool reconnecting = false;
  int64_t streaming_since = 0, lost_ms = 0;
};

// How long before an adapter is opened again after its reopens-th fault or failed open in a row: at once, then less
// often. (After Uncle-Wade's fork of Play RX, as is adapter_settled() below. Before: 3 s after a fault, 5 s after a
// failed open, every time.) The first wait lets the USB stack settle after the release.
int64_t reopen_delay_ms(int reopens) {
  static const int64_t k[] = {150, 1000, 2000, 3000};
  return k[std::clamp(reopens, 0, 3)];
}

struct Slot {
  std::string name;
  double mhz = 5769;
  std::string channel;  // the channel the pilot picked ("R7"), "" = whatever the frequency is
  std::string ch() const { return channel_name(mhz, channel); }
  kp::Kind kind = kp::Kind::Analog;  // the video system its radio decodes (Slots page: Analog / HDZero)
  int64_t pilot_id = 0;  // from the pilot list (a loaded heat); 0 = a name typed into the slot
  // which slot this radio's pictures go to (changes when a warm spare's radio moves to another slot)
  std::shared_ptr<std::atomic<int>> sink = std::make_shared<std::atomic<int>>(0);
  Rx rx;
  double level_t = 0;        // newest level point handed to g_timing
  uint64_t spec_seq = 0;     // newest spectrum handed over
  uint64_t cfg_seen = 0;     // g_timing config version already applied to the radio (its gain)
  uint64_t cfg_saved = 0;    // g_timing config version already in pilots.cfg (any slot, with or without a radio)
  double gain_applied = -1;  // the gain the radio runs with (< 0 = AGC)
  // timing only: the slot whose radio times this pilot (itself when it holds the adapter; 0 = not grouped
  // yet) and this pilot's channel in that radio's list
  int lead = 0, lead_ch = 0;
  uint64_t timed_run = 0;  // the tuning its levels came from (Radio::timing_run): another one = learn the background afresh
};

struct App {
  std::unique_ptr<Slot> slots[kMaxSlots + 1];
  Rx scanner;  // a spare adapter scanning for transmitters
  std::vector<kp::Pilot> found;
  bool scan_running = false;

  std::mutex adapters_m;
  std::vector<arx::AdapterInfo> adapters, adapters_new;
  std::vector<arx::DriverProblem> driver_problems, driver_problems_new;  // adapters Windows gave its Wi-Fi driver
  std::vector<std::string> receiver_infs, receiver_infs_new;                 // the receiver driver's files on this PC
  std::string adapters_log;
  bool adapters_new_switched = false;  // adapters_new came after a USB 3 switch and its wait (they have settled)
  std::thread usb_thread;
  std::atomic<bool> usb_busy{false};

  bool sim = false;
  int sim_adapters = 4;
  std::vector<std::string> sim_files;
  bool sim_two = false;  // --sim-two-antennas: path B a second video antenna (fading), not a gate antenna
  double sim_snr = 12;   // --sim-snr DB: its mean SNR
  int port = 8090;
  bool lan = false, devtools = false, force_headless = false;  // force_headless: --headless (Linux, Windows)
  std::string feed_error;
  std::filesystem::path web_dir;
} g_app;

// ---------------------------------------------------------------- parked slots
// A slot nobody flies in right now (a smaller heat, a removed pilot) is parked, not closed: its radio keeps
// running so the next pilot in it starts at once instead of a fresh adapter bring-up (~5 s, much longer on
// some Windows PCs). Every adapter without a pilot is also opened into a parked spare slot. Parked slots are
// hidden from the UI, the OBS feeds and races; the scanner may borrow a spare's adapter.
std::atomic<bool> g_parked[kMaxSlots + 1];
bool parked(int n) { return g_parked[n].load(); }
bool active(int n) { return g_app.slots[n] && !parked(n); }
// RotorHazard times the races and Timing only is on: no video wanted and the adapters' timing is not used, so
// the adapters stay closed (a race needs no adapter at all)
bool rh_only() { return !kRx && g_settings.rh_on && g_settings.timing_only; }

// The adapter chosen for slot n in Slots ("" = Auto: whichever is free). Kept by slot number, like the slot's OBS
// feed and gate tuning, so it stays when a warm spare's radio is handed over. An adapter is identified by its USB
// port (two identical adapters report the same serial), so a choice means "the adapter in that port".
std::string g_pin[kMaxSlots + 1];
// Picture shape per slot: 0 auto (16:9 when the camera says so: PAL WSS / NTSC ID-1), 1 4:3, 2 16:9. A 16:9 camera
// squeezes its picture into the 4:3 frame; slot_frame un-squeezes it, with black bars above and below, in the same
// 4:3 frame shape (nothing that shows it changes size). g_wide: the shape in force (every tick).
int g_shape[kMaxSlots + 1] = {};
std::atomic<bool> g_wide[kMaxSlots + 1];
// The slot's video from a capture device (a USB video receiver, a capture card): its id, "" = from the adapter.
// The adapter (if one is free) then only times laps; with RotorHazard timing the slot needs no adapter at all.
std::string g_vsrc[kMaxSlots + 1];
std::atomic<bool> g_ext[kMaxSlots + 1];  // g_vsrc[n] non-empty (read by the decoder threads)
arx::Capture g_cap[kMaxSlots + 1];
int64_t g_cap_retry[kMaxSlots + 1];
std::mutex g_capdevs_m;
std::vector<arx::CaptureDevice> g_capdevs;  // the last list (names for the UI)
bool ext_video(int n) { return g_ext[n].load(); }
std::string capture_name(const std::string &id) {
  {
    std::lock_guard<std::mutex> l(g_capdevs_m);
    for (const auto &d : g_capdevs)
      if (d.id == id) return d.name;
  }
  std::string h;
  int p;
  return arx::parse_net_source(id, h, p) ? h + ":" + std::to_string(p) : "";
}
// Shared cameras (src/capture/net_feed.h). Race PC: a slot whose video source is "net:<host>:<port>" takes its
// pictures and gate levels from a feed node (no adapter of its own). Feed node: the slots handed to race PCs
// (key = which race PC slot asked), and each slot's status for them.
arx::NetFeed g_net[kMaxSlots + 1];
bool net_video(int n) { return n >= 1 && n <= kMaxSlots && ext_video(n) && g_vsrc[n].compare(0, 4, "net:") == 0; }
std::string g_node_key[kMaxSlots + 1];
int64_t g_node_idle[kMaxSlots + 1];
std::mutex g_node_stat_m;
std::string g_node_stat[kMaxSlots + 1];
std::mutex g_nodes_m;
std::string g_nodes_manual;  // g_settings.nodes, for the server threads
std::string host_name() {  // what race PCs list a feed node as, unless named in Settings
#ifdef _WIN32
  wchar_t b[MAX_COMPUTERNAME_LENGTH + 1] = {0};
  DWORD n = MAX_COMPUTERNAME_LENGTH + 1;
  if (GetComputerNameW(b, &n) && n) return narrow(b);
#else
  char b[256] = {0};
  if (gethostname(b, sizeof b - 1) == 0 && b[0]) return b;
#endif
  return "Feed node";
}
// names given to adapters (USB port id -> "Gate left"), adapters.cfg in the data folder
std::map<std::string, std::string> g_adapter_names;
bool pinned_by_other(const std::string &id, int n) {
  for (int i = 1; i <= kMaxSlots; i++)
    if (i != n && active(i) && g_pin[i] == id) return true;
  return false;
}
std::string adapter_label(const std::string &id) {
  const auto it = g_adapter_names.find(id);
  return it != g_adapter_names.end() && !it->second.empty() ? it->second : id;
}
void tune_slot(int n);  // (re)tune slot n's radio: video, or timing only (below)
bool set_slot_kind(int n, kp::Kind k);  // Analog / HDZero (below)
double hdz_channel_mhz(double mhz);

// ---------------------------------------------------------------- persistence
// The apps keep their files in the user's profile, %APPDATA%\Play League (or Play RX), because an installed
// exe in Program Files cannot write next to itself. The simulated builds (development) stay next to the exe.
// Play RX keeps its own feeds and settings, so it never touches Play League's pilots.
std::filesystem::path data_dir() {
  static std::filesystem::path d;
  if (!d.empty()) return d;
  if (g_app.sim) return d = std::filesystem::path(exe_dir());
#ifdef _WIN32
  const wchar_t *ad = _wgetenv(L"APPDATA");
  d = std::filesystem::path(ad && *ad ? std::wstring(ad) : exe_dir()) / (kRx ? L"Play RX" : L"Play League");
#else
#ifdef __APPLE__
  // macOS: ~/Library/Application Support/Play League (or Play RX)
  d = std::filesystem::path(home_dir()) / "Library" / "Application Support" / (kRx ? "Play RX" : "Play League");
#else
  // Linux: $XDG_DATA_HOME/play-league (or play-rx), normally ~/.local/share/play-league
  const char *xdg = std::getenv("XDG_DATA_HOME");
  d = (xdg && *xdg ? std::filesystem::path(xdg) : std::filesystem::path(home_dir()) / ".local" / "share") /
      (kRx ? "play-rx" : "play-league");
#endif
#endif
  std::error_code ec;
  std::filesystem::create_directories(d, ec);
  return d;
}
std::filesystem::path config_path() {
  if (kRx) return data_dir() / (g_app.sim ? L"playrx_feeds_sim.cfg" : L"playrx_feeds.cfg");
  return data_dir() / (g_app.sim ? L"pilots_sim.cfg" : L"pilots.cfg");
}
std::filesystem::path settings_path() {
  if (kRx) return data_dir() / (g_app.sim ? L"playrx_settings_sim.cfg" : L"playrx_settings.cfg");
  return data_dir() / (g_app.sim ? L"settings_sim.cfg" : L"settings.cfg");
}

// A whole file written safely: into a temporary file next to it, flushed to the disk, then swapped in. A power cut
// mid-write (the Pi is switched off by pulling the plug) leaves the old file, never an empty one.
bool write_file_safe(const std::filesystem::path &to, const std::string &text) {
  std::filesystem::path tmp = to;
  tmp += L".tmp";
#ifdef _WIN32
  FILE *f = _wfopen(tmp.wstring().c_str(), L"wb");
#else
  FILE *f = std::fopen(tmp.string().c_str(), "wb");
#endif
  if (!f) return false;
  bool ok = std::fwrite(text.data(), 1, text.size(), f) == text.size() && std::fflush(f) == 0;
#ifdef _WIN32
  ok = ok && _commit(_fileno(f)) == 0;
#else
  ok = ok && fsync(fileno(f)) == 0;
#endif
  ok = std::fclose(f) == 0 && ok;
  if (ok) {
#ifdef _WIN32
    ok = MoveFileExW(tmp.wstring().c_str(), to.wstring().c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
#else
    ok = std::rename(tmp.string().c_str(), to.string().c_str()) == 0;
#endif
  }
  if (!ok) {
    std::error_code ec;
    std::filesystem::remove(tmp, ec);
    KP_LOGW("could not save %s", narrow(to.wstring()).c_str());
  }
  return ok;
}

void save_settings() {
  const Settings &s = g_settings;
  std::ostringstream f;
  f << "# AnalogRX settings\nbands=" << s.bands << "\nlan=" << s.lan << "\nguided=" << s.guided << "\nauto_gate=" << s.auto_gate << "\npasses=" << s.passes
    << "\nvoice=" << s.voice << "\nvolume=" << s.volume << "\nrate=" << s.rate << "\npitch=" << s.pitch << "\nvoice_id=" << s.voice_id << "\nprecheck=" << s.precheck << "\ntiming_only=" << s.timing_only << "\nts_on=" << s.ts_on << "\nts_host=" << s.ts_host << "\nts_port=" << s.ts_port << "\nts_fps=" << s.ts_fps << "\nts_kbps=" << s.ts_kbps << "\nts_bars=" << s.ts_bars << "\nvcam_mask=" << s.vcam_mask << "\ntiming_wide=" << s.timing_wide << "\none_adapter=" << s.one_adapter << "\nportable=" << s.portable << "\ncall_laps=" << s.call_laps << "\nmsps=" << s.msps << "\ndiversity=" << s.diversity << "\nfusion=" << s.fusion << "\nfpvd=" << s.fpvd << "\nfd_recover=" << s.fd_recover << "\nfd_noise=" << s.fd_noise << "\nfd_hold=" << s.fd_hold << "\nfd_levels=" << s.fd_levels << "\nrepair=" << s.repair << "\noffset_tune=" << s.offset_tune << "\nacomb=" << s.acomb << "\nsmooth_lines=" << s.smooth_lines << "\ntwo_core=" << s.two_core << "\nhd=" << s.hd << "\nsharp_osd=" << s.sharp_osd << "\nshow_static=" << s.show_static << "\nsharp_feeds=" << s.sharp_feeds << "\nhdz_clean=" << s.hdz_clean << "\nusb3_recovery=" << s.usb3_recovery << "\ncomb=" << s.comb << "\nquick_mode=" << s.quick_mode << "\nquick_laps=" << s.quick_laps
    << "\nquick_time=" << s.quick_time << "\nquick_cap=" << s.quick_cap << "\npin_league=" << s.pin_league << "\nobs_on=" << s.obs_on << "\nobs_sources=" << s.obs_sources << "\nobs_url=" << s.obs_url << "\nobs_pass=" << s.obs_pass
    << "\ndvr_on=" << s.dvr_on << "\ndvr_dir=" << s.dvr_dir << "\ndvr_max_gb=" << s.dvr_max_gb << "\ndvr_quality=" << s.dvr_quality << "\ndvr_mbps=" << s.dvr_mbps << "\ndvr_hold_s=" << s.dvr_hold_s << "\ndvr_nosignal=" << s.dvr_nosignal
    << "\nscene_replay=" << s.scene_replay << "\nobs_layout=" << s.obs_layout  // @league-line
    << "\nscene_pre=" << s.scene_pre << "\nscene_race=" << s.scene_race << "\nscene_results=" << s.scene_results
    << "\nrh_on=" << s.rh_on << "\nrh_url=" << s.rh_url << "\nrh_user=" << s.rh_user << "\nrh_pass=" << s.rh_pass << "\nrh_sync=" << s.rh_sync << "\nrh_skip=" << s.rh_skip
    << "\nrh_control=" << s.rh_control << "\nrh_mode=" << s.rh_mode << "\nnode_mode=" << s.node_mode << "\nnode_name=" << s.node_name
    << "\nnodes=" << s.nodes << "\nlowlat_solo=" << s.lowlat_solo << "\nsetup_done=" << s.setup_done << "\nseen_version=" << s.seen_version << "\n";
  f << "buzz_pass=" << s.buzz_pass << "\n";  // @league-line
  write_file_safe(settings_path(), f.str());
}

void load_settings() {
  std::ifstream f(settings_path());
  std::string line;
  while (std::getline(f, line)) {
    const size_t eq = line.find('=');
    if (line.empty() || line[0] == '#' || eq == std::string::npos) continue;
    const std::string k = line.substr(0, eq), v = line.substr(eq + 1);
    if (k == "bands") {
      std::string b;
      for (char c : std::string(kAllBands))
        if (v.find(c) != std::string::npos) b += c;
      if (!b.empty()) g_settings.bands = b;
    } else if (k == "lan") {
      g_settings.lan = v == "1";
    } else if (k == "guided") {
      g_settings.guided = v == "1";
    } else if (k == "auto_gate") {
      g_settings.auto_gate = v == "1";
    } else if (k == "buzz_pass") {  // @league-line
      g_settings.buzz_pass = v == "1";  // @league-line
    } else if (k == "diversity") {
      g_settings.diversity = v == "1";
    } else if (k == "fusion") {
      g_settings.fusion = v == "1";
    } else if (k == "fpvd") {
      g_settings.fpvd = v == "1";
    } else if (k == "fd_recover") {
      g_settings.fd_recover = v == "1";
    } else if (k == "fd_noise") {
      g_settings.fd_noise = v == "1";
    } else if (k == "fd_hold") {
      g_settings.fd_hold = v == "1";
    } else if (k == "fd_levels") {
      g_settings.fd_levels = v == "1";
    } else if (k == "repair") {
      g_settings.repair = v == "1";
    } else if (k == "offset_tune") {
      g_settings.offset_tune = v == "1";
    } else if (k == "acomb") {
      g_settings.acomb = v == "1";
    } else if (k == "smooth_lines") {
      g_settings.smooth_lines = v == "1";
    } else if (k == "two_core") {
      g_settings.two_core = v == "1";
    } else if (k == "hd") {
      g_settings.hd = v == "1";
    } else if (k == "sharp_osd") {
      g_settings.sharp_osd = v == "1";
    } else if (k == "hdz_clean") {
      g_settings.hdz_clean = v == "1";
    } else if (k == "show_static") {
      g_settings.show_static = v == "1";
    } else if (k == "sharp_feeds") {
      g_settings.sharp_feeds = v == "1";
    } else if (k == "usb3_recovery") {
      g_settings.usb3_recovery = v == "1";
    } else if (k == "passes") {
      g_settings.passes = std::clamp(std::atoi(v.c_str()), 1, 5);
    } else if (k == "voice") {
      g_settings.voice = v == "1";
    } else if (k == "volume") {
      g_settings.volume = std::clamp(std::atoi(v.c_str()), 0, 100);
    } else if (k == "rate") {
      g_settings.rate = std::clamp(std::atoi(v.c_str()), -5, 5);
    } else if (k == "pitch") {
      g_settings.pitch = std::clamp(std::atoi(v.c_str()), -10, 10);
    } else if (k == "voice_id") {
      g_settings.voice_id = v;
    } else if (k == "timing_only") {
      g_settings.timing_only = v == "1";
    } else if (k == "one_adapter") {
      g_settings.one_adapter = v == "1";
    } else if (k == "timing_wide") {
      g_settings.timing_wide = v == "1";
    } else if (k == "portable") {
      g_settings.portable = v == "1";
    } else if (k == "precheck") {
      if (v == "full" || v == "brief" || v == "minimal") g_settings.precheck = v;
    } else if (k == "call_laps") {
      g_settings.call_laps = v == "1";
    } else if (k == "msps") {
      g_settings.msps = std::atoi(v.c_str()) == 40 ? 40 : 20;
    } else if (k == "comb") {
      g_settings.comb = v == "1";
    } else if (k == "quick_mode") {
      if (v == "practice" || v == "laps" || v == "timed" || v == "best3") g_settings.quick_mode = v;
    } else if (k == "quick_laps") {
      g_settings.quick_laps = std::clamp(std::atoi(v.c_str()), 1, 20);
    } else if (k == "pin_league") {
      g_settings.pin_league = std::atoll(v.c_str());
    } else if (k == "quick_time") {
      g_settings.quick_time = std::clamp(std::atoi(v.c_str()), 10, 900);
    } else if (k == "quick_cap") {
      g_settings.quick_cap = v == "1";
    } else if (k == "obs_on") {
      g_settings.obs_on = v == "1";
    } else if (k == "obs_sources") {
      g_settings.obs_sources = v == "1";
    } else if (k == "ts_on") {
      g_settings.ts_on = v == "1";
    } else if (k == "ts_host") {
      if (!v.empty()) g_settings.ts_host = v;
    } else if (k == "ts_port") {
      g_settings.ts_port = std::clamp(std::atoi(v.c_str()), 1, 65000);
    } else if (k == "ts_fps") {
      g_settings.ts_fps = std::atoi(v.c_str()) >= 50 ? 60 : 30;
    } else if (k == "vcam_mask") {
      g_settings.vcam_mask = std::atoi(v.c_str()) & 0x1FE;
    } else if (k == "ts_bars") {
      g_settings.ts_bars = v == "1";
    } else if (k == "ts_kbps") {
      g_settings.ts_kbps = std::clamp(std::atoi(v.c_str()), 300, 20000);
    } else if (k == "obs_url") {
      if (!v.empty()) g_settings.obs_url = v;
    } else if (k == "obs_pass") {
      g_settings.obs_pass = v;
    } else if (k == "scene_pre") {
      g_settings.scene_pre = v;
    } else if (k == "scene_race") {
      g_settings.scene_race = v;
    } else if (k == "scene_results") {
      g_settings.scene_results = v;
    } else if (k == "scene_replay") {  // @league-line
      g_settings.scene_replay = v;  // @league-line
    } else if (k == "obs_layout") {  // @league-line
      g_settings.obs_layout = v;  // @league-line
    } else if (k == "node_mode") {
      g_settings.node_mode = v == "1";
    } else if (k == "node_name") {
      g_settings.node_name = v;
    } else if (k == "nodes") {
      g_settings.nodes = v;
    } else if (k == "dvr_on") {
      g_settings.dvr_on = v == "1";
    } else if (k == "dvr_dir") {
      g_settings.dvr_dir = v;
    } else if (k == "dvr_max_gb") {
      g_settings.dvr_max_gb = std::clamp(std::atof(v.c_str()), 1.0, 100000.0);
    } else if (k == "dvr_quality") {
      if (dvr_quality_ok(v)) g_settings.dvr_quality = v;
    } else if (k == "dvr_hold_s") {
      if (dvr_hold_ok(std::atoi(v.c_str()))) g_settings.dvr_hold_s = std::atoi(v.c_str());
    } else if (k == "dvr_nosignal") {
      g_settings.dvr_nosignal = v == "1";
    } else if (k == "dvr_mbps") {
      g_settings.dvr_mbps = std::clamp(std::atof(v.c_str()), 1.0, 50.0);
    } else if (k == "rh_on") {
      g_settings.rh_on = v == "1";
    } else if (k == "rh_url") {
      if (!v.empty()) g_settings.rh_url = v;
    } else if (k == "rh_user") {
      g_settings.rh_user = v;
    } else if (k == "rh_pass") {
      g_settings.rh_pass = v;
    } else if (k == "rh_sync") {
      g_settings.rh_sync = v == "1";
    } else if (k == "rh_skip") {
      g_settings.rh_skip = v;
    } else if (k == "rh_control") {
      g_settings.rh_control = v == "1";
    } else if (k == "rh_mode") {
      g_settings.rh_mode = v == "crossings" ? "crossings" : "laps";
    } else if (k == "lowlat_solo") {
      g_settings.lowlat_solo = v == "1";
    } else if (k == "setup_done") {
      g_settings.setup_done = v != "0";
    } else if (k == "seen_version") {
      g_settings.seen_version = v;
    }
  }
  f.close();
  if (kRx) {
    g_settings.timing_only = false;  // lap timing is Play League's: here it would only stop the video
    g_settings.dvr_on = false;       // Play RX records only from a press of Record: never by itself after a start
  }
  if (g_settings.seen_version.empty()) {
    std::error_code ec;
    const bool fresh = !std::filesystem::exists(settings_path(), ec) && !ec;
    // a first start has nothing to catch up on; settings from before this was kept: what came after the last release
    g_settings.seen_version = fresh ? kVersion : kRx ? "0.9.3.43" : "0.9.3.49";
    if (fresh) {
      g_settings.setup_done = std::filesystem::exists(config_path(), ec);  // nothing set up here before: the guided setup
      save_settings();  // so the next version is seen as an update
    }
  }
}

std::string settings_json() {
  const Settings &s = g_settings;
  auto b = [](bool v) { return v ? "true" : "false"; };
  std::ostringstream o;
  o << "{\"bands\":[";
  for (size_t i = 0; i < s.bands.size(); i++) o << (i ? "," : "") << "\"" << s.bands[i] << "\"";
  o << "],\"lan\":" << b(s.lan) << ",\"lan_active\":" << b(g_app.lan) << ",\"port\":" << g_feeds.port()
    << ",\"guided\":" << b(s.guided) << ",\"auto_gate\":" << b(s.auto_gate)
    << ",\"buzz_pass\":" << b(s.buzz_pass)  // @league-line
    << ",\"passes\":" << s.passes << ",\"voice\":" << b(s.voice)
    << ",\"volume\":" << s.volume << ",\"rate\":" << s.rate << ",\"pitch\":" << s.pitch << ",\"voice_id\":" << q(s.voice_id) << ",\"precheck\":" << q(s.precheck) << ",\"timing_only\":" << b(s.timing_only) << ",\"timing_wide\":" << b(s.timing_wide) << ",\"one_adapter\":" << b(s.one_adapter) << ",\"portable\":" << b(s.portable) << ",\"call_laps\":" << b(s.call_laps) << ",\"msps\":" << s.msps << ",\"diversity\":" << b(s.diversity) << ",\"antennas\":" << q(!s.diversity ? "off" : s.fpvd ? "fpvdroid" : s.fusion ? "fusion" : "diversity") << ",\"fd_recover\":" << b(s.fd_recover) << ",\"fd_noise\":" << b(s.fd_noise) << ",\"fd_hold\":" << b(s.fd_hold) << ",\"fd_levels\":" << b(s.fd_levels) << ",\"repair\":" << b(s.repair) << ",\"offset_tune\":" << b(s.offset_tune) << ",\"acomb\":" << b(s.acomb) << ",\"smooth_lines\":" << b(s.smooth_lines) << ",\"two_core\":" << b(s.two_core) << ",\"hd\":" << b(s.hd) << ",\"sharp_osd\":" << b(s.sharp_osd) << ",\"show_static\":" << b(s.show_static) << ",\"sharp_feeds\":" << b(s.sharp_feeds) << ",\"hdz_clean\":" << b(s.hdz_clean) << ",\"usb3_recovery\":" << b(s.usb3_recovery) << ",\"comb\":" << b(s.comb) << ",\"quick_mode\":" << q(s.quick_mode)
    << ",\"quick_laps\":" << s.quick_laps << ",\"quick_time\":" << s.quick_time << ",\"quick_cap\":" << b(s.quick_cap) << ",\"pin_league\":" << s.pin_league << ",\"obs_on\":" << b(s.obs_on) << ",\"obs_sources\":" << b(s.obs_sources)
    << ",\"ts_on\":" << b(s.ts_on) << ",\"ts_host\":" << q(s.ts_host) << ",\"ts_port\":" << s.ts_port << ",\"ts_fps\":" << s.ts_fps << ",\"ts_kbps\":" << s.ts_kbps << ",\"ts_bars\":" << b(s.ts_bars) << ",\"vcam_mask\":" << s.vcam_mask
    << ",\"obs_url\":" << q(s.obs_url) << ",\"obs_pass_set\":" << b(!s.obs_pass.empty()) << ",\"scene_pre\":" << q(s.scene_pre)
    << ",\"scene_race\":" << q(s.scene_race) << ",\"scene_results\":" << q(s.scene_results)
    << ",\"scene_replay\":" << q(s.scene_replay) << ",\"obs_layout\":" << q(s.obs_layout)  // @league-line
    << ",\"dvr_on\":" << b(s.dvr_on) << ",\"dvr_dir\":" << q(s.dvr_dir) << ",\"dvr_dir_now\":" << q(narrow(dvr_folder().wstring()))
    << ",\"dvr_max_gb\":" << num(s.dvr_max_gb, 0) << ",\"dvr_quality\":" << q(s.dvr_quality) << ",\"dvr_mbps\":" << num(s.dvr_mbps, 1) << ",\"dvr_hold_s\":" << s.dvr_hold_s << ",\"dvr_nosignal\":" << b(s.dvr_nosignal) << ",\"rh_on\":" << b(s.rh_on)
    << ",\"rh_url\":" << q(s.rh_url) << ",\"rh_user\":" << q(s.rh_user) << ",\"rh_pass_set\":" << b(!s.rh_pass.empty())
    << ",\"rh_sync\":" << b(s.rh_sync) << ",\"rh_skip\":" << q(s.rh_skip) << ",\"rh_control\":" << b(s.rh_control) << ",\"rh_mode\":" << q(s.rh_mode)
    << ",\"node_mode\":" << b(s.node_mode) << ",\"node_name\":" << q(s.node_name) << ",\"nodes\":" << q(s.nodes) << ",\"setup_done\":" << b(s.setup_done) << ",\"seen_version\":" << q(s.seen_version) << "}";
  return o.str();
}

void publish_info(int n);
void dvr_apply();
void node_apply();
std::string clean_name(std::string s);
void live_apply();
void vcam_apply();
void rh_apply();
void apply_voice_settings();
void apply_sample_rate();

// {"bands":["R","F"],"lan":true}: partial updates, only the keys present
void apply_settings(const std::string &body) {
  const size_t p = body.find("\"bands\":[");
  if (p != std::string::npos) {
    const std::string list = body.substr(p + 9, body.find(']', p) - p - 9);
    std::string b;
    for (char c : std::string(kAllBands))
      if (list.find(std::string("\"") + c + "\"") != std::string::npos) b += c;
    if (!b.empty()) g_settings.bands = b;  // at least one band stays on
  }
  Settings &s = g_settings;
  if (jhas(body, "lan")) s.lan = jbool(body, "lan");
  if (jhas(body, "guided")) s.guided = jbool(body, "guided");
  if (jhas(body, "buzz_pass")) {  // @league-begin
    s.buzz_pass = jbool(body, "buzz_pass");
    KP_LOGI("buzz on each pass %s", s.buzz_pass ? "on" : "off");
  }  // @league-end
  if (jhas(body, "auto_gate")) {
    s.auto_gate = jbool(body, "auto_gate");
    KP_LOGI("automatic gate tuning %s", s.auto_gate ? "on" : "off");
  }
  if (jhas(body, "smooth_lines")) {
    s.smooth_lines = jbool(body, "smooth_lines");
    kp::set_smooth_lines(s.smooth_lines);
    KP_LOGI("smooth lines %s", s.smooth_lines ? "on" : "off");
  }
  if (jhas(body, "two_core")) {
    s.two_core = jbool(body, "two_core");
    kp::set_two_core_decode(s.two_core);
    KP_LOGI("decoding spread over more cores: %s", s.two_core ? "on" : "off");
  }
  if (jhas(body, "sharp_osd")) {
    s.sharp_osd = jbool(body, "sharp_osd");
    KP_LOGI("sharp OSD %s", s.sharp_osd ? "on" : "off");  // the radios pick it up on the next tick
  }
  if (jhas(body, "hdz_clean")) {
    s.hdz_clean = jbool(body, "hdz_clean");
    KP_LOGI("HDZero clean-up %s", s.hdz_clean ? "on" : "off");  // the radios pick it up on the next tick
  }
  if (jhas(body, "show_static")) {
    s.show_static = jbool(body, "show_static");
    KP_LOGI("static with no signal %s", s.show_static ? "on" : "off");  // the radios pick it up on the next tick
  }
  if (jhas(body, "sharp_feeds")) {
    s.sharp_feeds = jbool(body, "sharp_feeds");
    g_feeds.set_sharp(s.sharp_feeds);
    KP_LOGI("sharper feeds %s", s.sharp_feeds ? "on" : "off");
  }
  if (jhas(body, "usb3_recovery")) {
    s.usb3_recovery = jbool(body, "usb3_recovery");
    KP_LOGI("USB 3 recovery %s", s.usb3_recovery ? "on" : "off");  // each receiver picks it up at its next stream start
  }
  if (jhas(body, "hd")) {
    s.hd = jbool(body, "hd");
    KP_LOGI("HD picture %s", s.hd ? "on" : "off");  // the radios pick it up on the next tick
  }
  if (jhas(body, "acomb")) {
    s.acomb = jbool(body, "acomb");
    kp::set_adaptive_comb(s.acomb);
    KP_LOGI("adaptive comb %s", s.acomb ? "on" : "off");
  }
  if (jhas(body, "offset_tune")) {
    s.offset_tune = jbool(body, "offset_tune");
    KP_LOGI("tuning beside the channel %s", s.offset_tune ? "on" : "off");
  }
  if (jhas(body, "repair")) {
    s.repair = jbool(body, "repair");
    kp::set_repair(s.repair);
    KP_LOGI("sparkle repair %s", s.repair ? "on" : "off");
  }
  if (jhas(body, "fd_recover")) s.fd_recover = jbool(body, "fd_recover");
  if (jhas(body, "fd_noise")) s.fd_noise = jbool(body, "fd_noise");
  if (jhas(body, "fd_hold")) s.fd_hold = jbool(body, "fd_hold");
  if (jhas(body, "fd_levels")) s.fd_levels = jbool(body, "fd_levels");
  if (jhas(body, "diversity") || jhas(body, "antennas")) {  // antennas: "off", "diversity", "fusion" or "fpvdroid"
    const bool was = s.diversity;
    if (jhas(body, "diversity")) s.diversity = jbool(body, "diversity");
    const std::string how = jstr(body, "antennas");
    if (how == "off") s.diversity = false;
    else if (how == "diversity" || how == "fusion") s.diversity = true, s.fusion = how == "fusion", s.fpvd = false;
    else if (how == "fpvdroid") s.diversity = s.fpvd = true;
    if (s.diversity && !was) {
      // B is now a video antenna, not a gate antenna: time on the stronger of A and B
      for (int i = 1; i <= kMaxSlots; i++) {
        arx::GateConfig c = g_timing.config(i);
        if (c.path == 1) {
          c.path = 2;
          g_timing.set_config(i, c);
        }
      }
    }
    KP_LOGI("diversity %s: video from %s", s.diversity ? "on" : "off", !s.diversity ? "antenna A" : s.fpvd ? "both antennas (fpvDROID's decoder)" : s.fusion ? "both antennas (A + B, fusion)" : "both antennas (A + B combined)");
  }
  if (jhas(body, "passes")) s.passes = std::clamp(static_cast<int>(jnum(body, "passes")), 1, 5);
  if (jhas(body, "voice")) s.voice = jbool(body, "voice");
  if (jhas(body, "volume")) s.volume = std::clamp(static_cast<int>(jnum(body, "volume")), 0, 100);
  if (jhas(body, "rate")) s.rate = std::clamp(static_cast<int>(jnum(body, "rate")), -5, 5);
  if (jhas(body, "pitch")) s.pitch = std::clamp(static_cast<int>(jnum(body, "pitch")), -10, 10);
  if (jhas(body, "voice_id")) s.voice_id = jstr(body, "voice_id");
  if (jhas(body, "timing_only")) s.timing_only = !kRx && jbool(body, "timing_only");
  if (jhas(body, "setup_done")) s.setup_done = jbool(body, "setup_done");
  if (jhas(body, "seen_version")) {
    const std::string v = jstr(body, "seen_version");
    if (!v.empty() && v.size() < 24 && v.find_first_not_of("0123456789.") == std::string::npos) s.seen_version = v;
  }
  if (jhas(body, "timing_wide")) s.timing_wide = jbool(body, "timing_wide");
  if (jhas(body, "one_adapter")) s.one_adapter = jbool(body, "one_adapter");
  if (jhas(body, "portable") && jbool(body, "portable") != s.portable) {
    s.portable = jbool(body, "portable");
    if (s.portable) s.timing_only = true, s.lan = true;  // no video outside; phones must reach it (lan: at the next start on a PC)
    KP_LOGI("portable mode %s", s.portable ? "on: lap timing only, run from phones (/field)" : "off");
  }
  if (jhas(body, "precheck")) {
    const std::string p = jstr(body, "precheck");
    if (p == "full" || p == "brief" || p == "minimal") s.precheck = p;
  }
  if (jhas(body, "call_laps")) s.call_laps = jbool(body, "call_laps");
  if (jhas(body, "quick_mode")) {
    const std::string m = jstr(body, "quick_mode");
    if (m == "practice" || m == "laps" || m == "timed" || m == "best3") s.quick_mode = m;
  }
  if (jhas(body, "pin_league")) s.pin_league = std::max<int64_t>(0, static_cast<int64_t>(jnum(body, "pin_league")));
  if (jhas(body, "quick_laps")) s.quick_laps = std::clamp(static_cast<int>(jnum(body, "quick_laps")), 1, 20);
  if (jhas(body, "quick_time")) s.quick_time = std::clamp(static_cast<int>(jnum(body, "quick_time")), 10, 900);
  if (jhas(body, "quick_cap")) s.quick_cap = jbool(body, "quick_cap");
  auto line = [](std::string v) {  // one line in settings.cfg
    for (char &c : v)
      if (c == '\n' || c == '\r' || c == '\t') c = ' ';
    utf8_cut(v, 200);
    return v;
  };
  if (jhas(body, "obs_on")) s.obs_on = jbool(body, "obs_on");
  if (jhas(body, "obs_sources") && jbool(body, "obs_sources") != s.obs_sources) {
    s.obs_sources = jbool(body, "obs_sources");
    g_feeds.set_broadcast(s.obs_sources);  // their video stops (or starts) at once
    g_feeds.publish(std::string("{\"type\":\"obs\",\"on\":") + (s.obs_sources ? "true" : "false") + "}");  // the pages blank / wake
  }
  if (jhas(body, "obs_url")) {
    const std::string u = line(jstr(body, "obs_url"));
    if (u.compare(0, 5, "ws://") == 0 || u.compare(0, 6, "wss://") == 0) s.obs_url = u;
  }
  if (jhas(body, "obs_pass")) s.obs_pass = line(jstr(body, "obs_pass"));
  if (jhas(body, "scene_pre")) s.scene_pre = line(jstr(body, "scene_pre"));
  if (jhas(body, "scene_race")) s.scene_race = line(jstr(body, "scene_race"));
  if (jhas(body, "scene_results")) s.scene_results = line(jstr(body, "scene_results"));
  if (jhas(body, "scene_replay")) s.scene_replay = line(jstr(body, "scene_replay"));  // @league-line
  if (jhas(body, "obs_layout")) s.obs_layout = line(jstr(body, "obs_layout"));  // @league-line
  if (jhas(body, "node_mode") && jbool(body, "node_mode") != s.node_mode) {
    s.node_mode = jbool(body, "node_mode");
    if (s.node_mode) s.lan = true;  // a race PC must be able to reach it (applies at the next start if it was off)
    node_apply();
  }
  if (jhas(body, "node_name")) s.node_name = clean_name(jstr(body, "node_name")), node_apply();
  if (jhas(body, "nodes")) {
    s.nodes = line(jstr(body, "nodes"));
    std::lock_guard<std::mutex> l(g_nodes_m);
    g_nodes_manual = s.nodes;
  }
  if (jhas(body, "dvr_on") || jhas(body, "dvr_dir") || jhas(body, "dvr_max_gb") || jhas(body, "dvr_quality") || jhas(body, "dvr_mbps") || jhas(body, "dvr_nosignal") || jhas(body, "dvr_hold_s")) {
    if (jhas(body, "dvr_quality") && dvr_quality_ok(jstr(body, "dvr_quality"))) s.dvr_quality = jstr(body, "dvr_quality");
    if (jhas(body, "dvr_mbps")) s.dvr_mbps = std::clamp(jnum(body, "dvr_mbps"), 1.0, 50.0);
    if (jhas(body, "dvr_on")) s.dvr_on = jbool(body, "dvr_on");
    if (jhas(body, "dvr_hold_s") && dvr_hold_ok(static_cast<int>(jnum(body, "dvr_hold_s")))) s.dvr_hold_s = static_cast<int>(jnum(body, "dvr_hold_s"));
    if (jhas(body, "dvr_nosignal")) s.dvr_nosignal = jbool(body, "dvr_nosignal");
    if (jhas(body, "dvr_dir")) s.dvr_dir = line(jstr(body, "dvr_dir"));
    if (jhas(body, "dvr_max_gb")) s.dvr_max_gb = std::clamp(jnum(body, "dvr_max_gb"), 1.0, 100000.0);
    dvr_apply();
  }
  if (jhas(body, "ts_on") || jhas(body, "ts_host") || jhas(body, "ts_port") || jhas(body, "ts_fps") || jhas(body, "ts_kbps") || jhas(body, "ts_bars")) {
    if (jhas(body, "ts_bars")) s.ts_bars = jbool(body, "ts_bars");
    if (jhas(body, "ts_on")) s.ts_on = jbool(body, "ts_on");
    if (jhas(body, "ts_host") && !line(jstr(body, "ts_host")).empty()) s.ts_host = line(jstr(body, "ts_host"));
    if (jhas(body, "ts_port")) s.ts_port = std::clamp(static_cast<int>(jnum(body, "ts_port")), 1, 65000);
    if (jhas(body, "ts_fps")) s.ts_fps = jnum(body, "ts_fps") >= 50 ? 60 : 30;
    if (jhas(body, "ts_kbps")) s.ts_kbps = std::clamp(static_cast<int>(jnum(body, "ts_kbps")), 300, 20000);
    live_apply();
  }
  if (jhas(body, "vcam_mask")) {
    s.vcam_mask = static_cast<int>(jnum(body, "vcam_mask")) & 0x1FE;
    vcam_apply();
  }
  bool rh_changed = false;
  if (jhas(body, "rh_on")) rh_changed |= s.rh_on != jbool(body, "rh_on"), s.rh_on = jbool(body, "rh_on");
  if (jhas(body, "rh_url") && !jstr(body, "rh_url").empty()) rh_changed = true, s.rh_url = line(jstr(body, "rh_url"));
  if (jhas(body, "rh_user")) rh_changed = true, s.rh_user = line(jstr(body, "rh_user"));
  if (jhas(body, "rh_pass")) rh_changed = true, s.rh_pass = line(jstr(body, "rh_pass"));
  if (jhas(body, "rh_sync")) s.rh_sync = jbool(body, "rh_sync");
  if (jhas(body, "rh_skip")) {  // only node numbers: "3, 5" -> "3,5"
    std::string v;
    for (const auto &x : rh_skip_list(jstr(body, "rh_skip"))) v += (v.empty() ? "" : ",") + std::to_string(x);
    s.rh_skip = v;
  }
  if (jhas(body, "rh_control")) s.rh_control = jbool(body, "rh_control");
  if (jhas(body, "rh_mode")) s.rh_mode = jstr(body, "rh_mode") == "crossings" ? "crossings" : "laps";
  if (rh_changed) rh_apply();
  if (jhas(body, "comb") && jbool(body, "comb") != s.comb) {
    s.comb = jbool(body, "comb");
#ifdef _WIN32
    _putenv_s("ARX_LUMA", s.comb ? "comb" : "classic");  // every decoder built from now on
#else
    setenv("ARX_LUMA", s.comb ? "comb" : "classic", 1);  // every decoder built from now on
#endif
    apply_sample_rate();                              // retunes: each radio builds a new decoder
  }
  if (jhas(body, "msps")) {
    const int m = static_cast<int>(jnum(body, "msps")) == 40 ? 40 : 20;
    if (m != s.msps) {
      s.msps = m;
      apply_sample_rate();
    }
  }
  apply_voice_settings();
  save_settings();
  for (int i = 1; i <= kMaxSlots; i++) publish_info(i);  // channel names may change with the bands
  KP_LOGI("settings: bands %s, network access %s", g_settings.bands.c_str(), g_settings.lan ? "on" : "off");
}

void save_pilots() {
  std::ostringstream f;
  f << "# AnalogRX pilots: slot<TAB>name<TAB>MHz<TAB>timing input (0 A, 1 B, 2 best)<TAB>enter dB<TAB>exit dB<TAB>min lap s"
       "<TAB>smoothing ms<TAB>gain dB (-1 AGC)<TAB>channel<TAB>threshold mode (0 fixed, 1 relative)<TAB>rise dB<TAB>hysteresis dB"
       "<TAB>pilot list id (0 none)<TAB>chosen adapter (USB port, empty = auto)<TAB>video device (empty = the adapter)"
       "<TAB>video system (analog / hdzero)\n";
  for (int i = 1; i <= kMaxSlots; i++)
    if (active(i)) {
      const arx::GateConfig c = g_timing.config(i);
      f << i << "\t" << g_app.slots[i]->name << "\t" << g_app.slots[i]->mhz << "\t" << c.path << "\t" << c.enter_db
        << "\t" << c.exit_db << "\t" << c.min_lap_s << "\t" << c.smooth_ms << "\t" << c.gain_db << "\t"
        << g_app.slots[i]->channel << "\t" << c.mode << "\t" << c.rise_db << "\t" << c.hyst_db << "\t"
        << g_app.slots[i]->pilot_id << "\t" << g_pin[i] << "\t" << g_vsrc[i] << "\t" << kp::kind_name(g_app.slots[i]->kind) << "\t" << g_shape[i] << "\n";
    }
  write_file_safe(config_path(), f.str());
}

std::filesystem::path adapters_path() {
  return data_dir() / (kRx ? (g_app.sim ? "playrx_adapters_sim.cfg" : "playrx_adapters.cfg") : (g_app.sim ? "adapters_sim.cfg" : "adapters.cfg"));
}
void save_adapter_names() {
  std::ostringstream f;
  f << "# adapter names: USB port<TAB>name\n";
  for (const auto &[id, nm] : g_adapter_names)
    if (!nm.empty()) f << id << "\t" << nm << "\n";
  write_file_safe(adapters_path(), f.str());
}
void load_adapter_names() {
  std::ifstream f(adapters_path());
  std::string line;
  while (std::getline(f, line)) {
    if (line.empty() || line[0] == '#') continue;
    const size_t t = line.find('\t');
    if (t != std::string::npos && t > 0) g_adapter_names[line.substr(0, t)] = line.substr(t + 1);
  }
}

void load_pilots() {
  std::ifstream f(config_path());
  std::string line;
  while (std::getline(f, line)) {
    if (line.empty() || line[0] == '#') continue;
    std::vector<std::string> col;
    std::istringstream ls(line);
    for (std::string c; std::getline(ls, c, '\t');) col.push_back(c);
    if (col.size() < 3) continue;
    const int n = std::atoi(col[0].c_str());
    if (n < 1 || n > kMaxSlots || g_app.slots[n]) continue;
    auto s = std::make_unique<Slot>();
    s->name = col[1];
    s->mhz = std::atof(col[2].c_str());
    if (col.size() >= 9) {
      arx::GateConfig c;
      c.path = std::atoi(col[3].c_str());
      c.enter_db = static_cast<float>(std::atof(col[4].c_str()));
      c.exit_db = static_cast<float>(std::atof(col[5].c_str()));
      c.min_lap_s = std::atof(col[6].c_str());
      c.smooth_ms = std::atof(col[7].c_str());
      c.gain_db = std::atof(col[8].c_str());
      if (col.size() >= 13) {
        c.mode = std::atoi(col[10].c_str());
        c.rise_db = static_cast<float>(std::atof(col[11].c_str()));
        c.hyst_db = static_cast<float>(std::atof(col[12].c_str()));
      }
      g_timing.set_config(n, c);
    }
    if (col.size() >= 10) s->channel = col[9];
    if (col.size() >= 14) s->pilot_id = std::atoll(col[13].c_str());
    g_pin[n] = col.size() >= 15 ? col[14] : "";
    g_vsrc[n] = col.size() >= 16 ? col[15] : "";
    g_ext[n] = !g_vsrc[n].empty();
    s->kind = col.size() >= 17 && col[16] == "hdzero" ? kp::Kind::Hdz : kp::Kind::Analog;
    g_shape[n] = col.size() >= 18 ? std::clamp(std::atoi(col[17].c_str()), 0, 2) : 0;
    s->cfg_seen = s->cfg_saved = g_timing.config_version(n);
    g_app.slots[n] = std::move(s);
  }
}

// ---------------------------------------------------------------- feeds
void publish_info(int n) {
  const Slot *s = g_app.slots[n].get();
  if (!s || parked(n)) {
    g_feeds.clear(n);
    return;
  }
  arx::SlotInfo in;
  in.used = true;
  in.name = s->name;
  in.mhz = s->mhz;
  in.channel = s->ch();
  if (in.channel.empty()) in.channel = num(s->mhz, 0) + " MHz";
  in.locked = s->rx.radio && s->rx.radio->is_open() && jbool(s->rx.status, "locked");
  if (ext_video(n)) in.locked = net_video(n) ? g_net[n].connected() && now_ms() - g_net[n].last_frame_ms() < 1500  // a feed node: pictures arriving
                                    : g_cap[n].running() && now_ms() - g_cap[n].last_frame_ms() < 1500;  // USB video: pictures arriving
  g_feeds.set_info(n, in);
  g_dvr.set_pilot(n, s->name, in.channel, s->pilot_id);  // the next recording segment carries it
}

// Where pictures of static go (set with every tick from the settings; read on the decoder threads)
std::atomic<bool> g_static_show{false}, g_static_rec{false};
enum class Pic { Real, Static, Stray };  // Stray: a picture or two out of noise or a very weak signal, amid the static

// One picture of slot n (BGRX) to everyone who shows, records or sends it.
// A 16:9 camera (g_wide): black bars above and below un-squeeze the picture inside the same 4:3 frame, so every view,
// recording and output keeps its shape and shows the picture 16:9. The frame grows by the bars (480 lines -> 640,
// 576 -> 768, HDZero's 720 -> 960) and the picture keeps every line it came with. The virtual cameras give 480 lines whatever they get:
// theirs is scaled into the middle 3/4 instead, as is a picture already taller than PAL (a capture card's 1080
// lines). (The Trackside stream gets the squeezed picture and makes its own 16:9 frame from it.)
void squeeze_bars(const uint8_t *bgrx, int w, int h, std::vector<uint8_t> &lb) {
  const size_t row = static_cast<size_t>(w) * 4;
  lb.assign(row * h, 0);
  const int ph = (h * 3 / 4) & ~1, y0 = ((h - ph) / 2) & ~1;
  for (int y = 0; y < ph; y++) {
    const float fy = (y + 0.5f) * h / ph - 0.5f;
    const int a = std::clamp(static_cast<int>(fy), 0, h - 2);
    const int t = static_cast<int>(std::clamp(fy - a, 0.f, 1.f) * 256.f + 0.5f);
    const uint8_t *r0 = bgrx + row * a, *r1 = r0 + row;
    uint8_t *d = lb.data() + row * (y0 + y);
    for (size_t i = 0; i < row; i++) d[i] = static_cast<uint8_t>((r0[i] * (256 - t) + r1[i] * t + 128) >> 8);
  }
}
#ifdef _WIN32
// 2/3 the size each way: every 3 x 3 pixels to 2 x 2, each the average of what it covers (weights 2 1 / 1 2).
void two_thirds(const uint8_t *in, int w, int h, std::vector<uint8_t> &out) {
  const int ow = w / 3 * 2, oh = h / 3 * 2;
  out.resize(static_cast<size_t>(ow) * oh * 4);
  for (int y = 0; y < oh; y++) {
    const int sy = y / 2 * 3 + (y & 1), wy = y & 1 ? 1 : 2;  // rows sy (weight wy) and sy + 1 (3 - wy)
    const uint8_t *r0 = in + static_cast<size_t>(sy) * w * 4, *r1 = r0 + static_cast<size_t>(w) * 4;
    uint8_t *d = out.data() + static_cast<size_t>(y) * ow * 4;
    for (int x = 0; x < ow; x++) {
      const int sx = (x / 2 * 3 + (x & 1)) * 4, wx = x & 1 ? 1 : 2;
      for (int c = 0; c < 4; c++)
        d[4 * x + c] = static_cast<uint8_t>((wy * (wx * r0[sx + c] + (3 - wx) * r0[sx + 4 + c]) + (3 - wy) * (wx * r1[sx + c] + (3 - wx) * r1[sx + 4 + c]) + 4) / 9);
    }
  }
}
#endif
// show, kind: static (no signal) goes only where Settings wants it; a real picture goes everywhere.
void slot_frame(int n, const uint8_t *bgrx, int w, int h, bool show = true, Pic kind = Pic::Real) {
  const bool wide = n >= 1 && n <= kMaxSlots && g_wide[n].load(std::memory_order_relaxed) && w >= 2 && h >= 8;
  const uint8_t *pic = bgrx;
  int ph = h;
  thread_local std::vector<uint8_t> lb;
  if (wide && (h <= 576 || (w == 960 && h == 720))) {  // (960 x 720: HDZero)
    const size_t row = static_cast<size_t>(w) * 4;
    ph = (h * 4 / 3 + 1) & ~1;
    const int y0 = ((ph - h) / 2) & ~1;
    lb.assign(row * ph, 0);
    std::memcpy(lb.data() + row * y0, bgrx, row * h);
    pic = lb.data();
  } else if (wide) {
    squeeze_bars(bgrx, w, h, lb);
    pic = lb.data();
  }
  if (show) g_feeds.push(n, pic, w, ph);
  if (kind != Pic::Static || g_static_rec)
    g_dvr.frame(n, pic, w, ph, kind == Pic::Static ? arx::Dvr::Kind::Static : kind == Pic::Stray ? arx::Dvr::Kind::Stray : arx::Dvr::Kind::Picture);  // copies the picture; the recorder's own thread encodes it
  if (!show) return;
  g_live.frame(n, bgrx, w, h, wide);  // the same for the Trackside stream (only when it is on)
#ifdef _WIN32
  if (ph != h && (g_vcam.mask() >> n & 1)) {
    squeeze_bars(bgrx, w, h, lb);
    pic = lb.data();
  }
  if (w == 1440 && h == 1080 && (g_vcam.mask() >> n & 1)) {  // HDZero 1080p30: the cameras carry 960 x 720 at most
    thread_local std::vector<uint8_t> sm;
    two_thirds(pic, w, h, sm);
    g_vcam.frame(n, sm.data(), 960, 720);
    return;
  }
  if (ph == h || (g_vcam.mask() >> n & 1)) g_vcam.frame(n, pic, w, h);  // the virtual camera (a copy into shared memory)
#endif
}

// Slot n's picture shape in force: 16:9 when chosen, or (Auto) when its camera sends the 16:9 signal.
void update_wide(int n) {
  const Slot *s = g_app.slots[n].get();
  bool w = false;
  if (s) {  // (HDZero says its camera's shape with every status packet)
    if (g_shape[n] == 2) w = true;
    else if (g_shape[n] == 0 && !ext_video(n) && s->rx.radio && !s->rx.opening) {
      // The camera's signal goes unheard on a weak or lost picture: the shape stays as it was until the picture has
      // been good (nearly every line locked) without it for 20 s in all, or the channel changes. (A change of shape changes the frame's size,
      // and the recorder starts a new file on that.)
      static double said_mhz[kMaxSlots + 1] = {};
      static int64_t quiet_ms[kMaxSlots + 1] = {}, last_ms[kMaxSlots + 1] = {};
      const double sig = jnum(s->rx.status, "wide", -1);
      if (sig == 1) said_mhz[n] = s->mhz;
      else if (sig == 0) said_mhz[n] = 0;
      const int64_t t = now_ms(), dt = std::min<int64_t>(t - last_ms[n], 1000);
      last_ms[n] = t;
      if (sig == 1) quiet_ms[n] = 0;
      else if (jbool(s->rx.status, "locked") && jnum(s->rx.status, "lock", 0) >= 0.9) quiet_ms[n] += dt;
      w = said_mhz[n] == s->mhz && quiet_ms[n] < 20000;
      if (!w) said_mhz[n] = 0;
    }
  }
  if (g_wide[n].exchange(w) != w) KP_LOGI("pilot %d: picture %s", n, w ? "16:9" : "4:3");
}

// The decoder threads' frame sink for slot n: RGBA -> BGRX into the feed store.
void take_frame(const std::shared_ptr<std::atomic<int>> &to, const kp::Frame &f, Pic kind) {
  const int n = to->load();
  if (n < 1 || parked(n) || ext_video(n)) return;  // a warm spare: nobody watches it; or video from a USB device
  thread_local std::vector<uint8_t> bgrx;
  const size_t px = static_cast<size_t>(f.width) * f.height;
  bgrx.resize(px * 4);
  const uint8_t *s = f.data;
  uint8_t *d = bgrx.data();
  for (size_t i = 0; i < px; i++, s += 4, d += 4) {
    d[0] = s[2];
    d[1] = s[1];
    d[2] = s[0];
    d[3] = 0;
  }
  const bool show = g_static_show && g_feeds.node_clients(n) == 0;  // (a race PC takes any picture from a feed node as a good one)
  if (kind == Pic::Real) slot_frame(n, bgrx.data(), f.width, f.height);
  else if (kind == Pic::Static) slot_frame(n, bgrx.data(), f.width, f.height, show, kind);
  else slot_frame(n, bgrx.data(), f.width, f.height, !show, kind);  // where no static goes, better than nothing
}
kp::FrameSink frame_sink(std::shared_ptr<std::atomic<int>> to) {
  return [to](const kp::Frame &f) { take_frame(to, f, Pic::Real); };
}
kp::Radio::StaticSink static_sink(std::shared_ptr<std::atomic<int>> to) {
  return [to](const kp::Frame &f, bool picture) { take_frame(to, f, picture ? Pic::Stray : Pic::Static); };
}

// The decoder threads' line sink for slot n: each line straight to the low latency window when it shows slot n.
kp::LineSink line_sink(std::shared_ptr<std::atomic<int>> to) {
#ifdef _WIN32
  return [to](const kp::Line &l) {
    const int n = to->load();
    if (n < 1 || n != g_lowlat.slot() || parked(n) || ext_video(n)) return;
    g_lowlat.line(n, l);
  };
#else
  (void)to;
  return {};
#endif
}

// ---------------------------------------------------------------- signal analyser
// The Analyser page borrows one adapter (its radio goes on running, in the analyser's mode: no fresh bring-up), and it
// goes back to its feed when the page stops asking (closed, another page), a race starts or the user stops it.
// Kept by adapter, not slot: a radio can move between slots.
struct AnalyserRun {
  std::shared_ptr<arx::Analyser> an = std::make_shared<arx::Analyser>();
  std::string adapter;     // "" = not running
  int64_t asked_ms = 0;    // the page's last question
  std::string note;        // why it stopped by itself
} g_an;

// Settings -> Diversity / Fusion / fpvDROID, and its picture switches
void set_antennas(kp::Radio &r) {
  const Settings &s = g_settings;
  r.set_combine(s.diversity, s.fusion);
  r.set_fpvd(s.diversity && s.fpvd, {s.comb, s.smooth_lines, s.fd_recover, s.fd_noise, s.fd_hold, s.fd_levels});
}

bool analysing(int n) { return !g_an.adapter.empty() && g_app.slots[n] && g_app.slots[n]->rx.adapter == g_an.adapter; }
int analyser_slot() {
  for (int i = 1; i <= kMaxSlots; i++)
    if (analysing(i)) return i;
  return 0;
}
void analyser_stop(const std::string &why) {
  if (g_an.adapter.empty()) return;
  const int n = analyser_slot();
  KP_LOGI("signal analyser: stopped%s%s", why.empty() ? "" : ", ", why.c_str());
  g_an.adapter.clear();
  g_an.note = why;
  if (n) tune_slot(n);  // back to its feed
}
// "" = started, else why not
std::string analyser_start(const std::string &id, arx::Analyser::Band band) {
  // @league-begin
  if (!kRx && g_timing.race_running()) return "A race is on. Check the signal after it.";
  // @league-end
  Slot *s = nullptr;
  for (int i = 1; i <= kMaxSlots; i++)
    if (g_app.slots[i] && g_app.slots[i]->rx.adapter == id) s = g_app.slots[i].get();
  if (!s || !s->rx.radio) return "This adapter is not running. Check it on the Adapters & scan page.";
  if (s->rx.opening || !s->rx.radio->is_open()) return "This adapter is still starting. Try again in a few seconds.";
  if (!s->rx.radio->superspeed()) return "This adapter is on USB 2, which is too slow for this. Use a USB 3 port.";
  if (g_an.adapter != id) analyser_stop("");
  g_an.an->start(band);
  g_an.adapter = id;
  g_an.asked_ms = now_ms();
  g_an.note.clear();
  s->rx.radio->analyse(g_an.an);
  KP_LOGI("signal analyser: adapter %s", adapter_label(id).c_str());
  return "";
}
void analyser_tick() {
  if (g_an.adapter.empty()) return;
  if (!analyser_slot()) return analyser_stop("the adapter was unplugged");
  if (!kRx && g_timing.race_running()) return analyser_stop("a race started");  // @league-line
  if (now_ms() - g_an.asked_ms > 8000) analyser_stop("");  // nobody is looking any more
}
std::string analyser_json(uint64_t since) {
  g_an.asked_ms = now_ms();
  const int n = analyser_slot();
  return "{\"running\":" + std::string(g_an.adapter.empty() ? "false" : "true") + ",\"adapter\":" + q(g_an.adapter) + ",\"slot\":" +
         std::to_string(n && active(n) ? n : 0) + ",\"note\":" + q(g_an.note) + "," + g_an.an->json(since) + "}";
}

// Low latency upkeep (every 250 ms): the shown pilot's radio runs in low latency (see Radio::set_low_latency),
// every other radio normally; with "pause other feeds" the other radios idle (no demodulating or decoding: their
// CPU to the low latency pilot) and go back to their channels when it ends.

bool g_solo_idled[kMaxSlots + 1] = {};
void lowlat_tick() {
#ifdef _WIN32
  const int L = g_lowlat.slot();
  g_lowlat.set_wide(L >= 1 && L <= kMaxSlots && g_wide[L].load());
  for (int i = 1; i <= kMaxSlots; i++) {
    Slot *s = g_app.slots[i].get();
    kp::Radio *r = s && s->rx.radio && !s->rx.opening && s->rx.radio->is_open() ? s->rx.radio.get() : nullptr;
    if (r) r->set_low_latency(i == L);
    const bool pause = L && g_settings.lowlat_solo && i != L && r && !analysing(i);
    if (pause) {
      if (!r->is_idle()) r->idle();
      if (!g_solo_idled[i]) KP_LOGI("low latency: pilot %d paused", i);
      g_solo_idled[i] = true;
    } else if (g_solo_idled[i]) {
      g_solo_idled[i] = false;
      if (r) {
        KP_LOGI("low latency: pilot %d back", i);
        tune_slot(i);
      }
    }
  }
  if (g_app.scanner.radio && !g_app.scanner.opening) g_app.scanner.radio->set_low_latency(false);
#endif
}

// The low latency window's caption: "Pilot 1 · R4 5865 MHz"
std::string lowlat_title(int n) {
  const Slot *s = n >= 1 && n <= kMaxSlots ? g_app.slots[n].get() : nullptr;
  if (!s) return "Low latency";
  const std::string ch = s->ch().empty() ? num(s->mhz, 0) + " MHz" : s->ch() + " " + num(s->mhz, 0) + " MHz";
  return (s->name.empty() ? "Pilot " + std::to_string(n) : s->name) + "  ·  " + ch;
}

// Capture devices: each slot with one runs it (re-opened 3 s after it fails or is unplugged).
void net_tick();
void capture_tick() {
  net_tick();  // slots fed by a feed node
  const int64_t t = now_ms();
  for (int i = 1; i <= kMaxSlots; i++) {
    const std::string want = active(i) && ext_video(i) && !net_video(i) ? g_vsrc[i] : "";
    arx::Capture &c = g_cap[i];
    if (c.id() != want) {
      if (!c.id().empty()) {
        KP_LOGI("pilot %d: USB video closed", i);
        c.stop();
        if (active(i)) g_feeds.clear(i), publish_info(i);
      }
      if (!want.empty()) {
        KP_LOGI("pilot %d: video from USB device %s", i, capture_name(want).c_str());
        c.start(want, [i](const uint8_t *p, int w, int h) {
          if (!parked(i)) slot_frame(i, p, w, h);
        });
        g_cap_retry[i] = 0;
      }
    } else if (!want.empty() && !c.running()) {
      if (!g_cap_retry[i]) {
        g_cap_retry[i] = t + 3000;
        KP_LOGW("pilot %d: USB video: %s", i, c.error().c_str());
      } else if (t >= g_cap_retry[i]) {
        c.start(want, [i](const uint8_t *p, int w, int h) {
          if (!parked(i)) slot_frame(i, p, w, h);
        });
        g_cap_retry[i] = 0;
      }
    }
  }
}

// Race PC: slots fed by a feed node over the network (net_feed.h). The node is told who flies (name, channel),
// tunes one of its adapters, and streams the pictures and gate levels; lap timing then runs here as usual.
bool update_pilot(int n, const std::string &body);
int add_pilot(const std::string &name, double mhz, const std::string &channel, int64_t pilot_id);
bool remove_pilot(int n);
bool video_ok(int n);
std::string slot_state(const Slot &s);
std::string net_key(int n) { return host_name() + ":" + std::to_string(g_feeds.port()) + "/" + std::to_string(n); }
void net_tick() {
  for (int i = 1; i <= kMaxSlots; i++) {
    const std::string want = active(i) && net_video(i) ? g_vsrc[i] : "";
    arx::NetFeed &f = g_net[i];
    const Slot *s = g_app.slots[i].get();
    if (f.id() != want) {
      if (!f.id().empty()) {
        KP_LOGI("pilot %d: feed node %s let go", i, f.id().c_str());
        f.stop(true);
        if (active(i)) g_feeds.clear(i), publish_info(i);
      }
      if (!want.empty() && s) {
        KP_LOGI("pilot %d: video and timing from feed node %s", i, capture_name(want).c_str());
        f.start(want, net_key(i), s->name, s->mhz, s->ch(), g_timing.config(i).gain_db, [i](const uint8_t *p, int w, int h) { if (!parked(i)) slot_frame(i, p, w, h); },
                [i](const std::vector<arx::LevelPoint> &pts) { if (!parked(i)) g_timing.add_levels(i, pts); });
      }
    } else if (!want.empty() && s) {
      // the node retunes when the pilot, channel, gain or video system changes
      f.set_pilot(s->name, s->mhz, s->ch(), g_timing.config(i).gain_db, s->kind == kp::Kind::Hdz);
    }
  }
}
// what the node says about the slot feeding us: "Node slot 2 · locked"
std::string net_format(int n) {
  const std::string st = g_net[n].node_status();
  if (!g_net[n].node_slot()) return "";
  std::string o = "node slot " + std::to_string(g_net[n].node_slot());
  const std::string state = jstr(st, "state");
  if (!state.empty()) o += " · " + state;
  return o;
}

// Feed node: the race PC tunes the gate (it has the Timing page; a node has none), so its gain drives this adapter
void node_gain(int n, const std::string &body) {
  if (!jhas(body, "gain_db")) return;  // no gain sent: it stays as it is
  arx::GateConfig c = g_timing.config(n);
  const double g = jnum(body, "gain_db");
  if (c.gain_db == g) return;
  c.gain_db = g;
  g_timing.set_config(n, c);  // the engine applies it (and retunes) on its next pass
}
// Feed node: hand a slot (and so an adapter) to a race PC's pilot, or the same one again for the same key
int node_feed(const std::string &key, const std::string &body) {
  for (int i = 1; i <= kMaxSlots; i++)
    if (active(i) && g_node_key[i] == key) {
      update_pilot(i, body);
      node_gain(i, body);
      g_node_idle[i] = 0;
      return i;
    }
  // after a restart of the node: the slot it still has for that pilot
  const std::string nm = clean_name(jstr(body, "name"));
  for (int i = 1; i <= kMaxSlots; i++)
    if (active(i) && g_node_key[i].empty() && g_app.slots[i]->name == nm && g_feeds.node_clients(i) == 0) {
      g_node_key[i] = key;
      update_pilot(i, body);
      node_gain(i, body);
      return i;
    }
  const int n = add_pilot(nm, jnum(body, "mhz"), jstr(body, "channel"), 0);
  if (n) {
    g_node_key[n] = key, g_node_idle[n] = 0;
    set_slot_kind(n, jstr(body, "system") == "hdzero" ? kp::Kind::Hdz : kp::Kind::Analog);
    node_gain(n, body);
    KP_LOGI("feed node: slot %d to %s (%s)", n, key.c_str(), nm.c_str());
  }
  return n;
}
void node_release(const std::string &key) {
  for (int i = 1; i <= kMaxSlots; i++)
    if (!key.empty() && g_node_key[i] == key) {
      KP_LOGI("feed node: slot %d released by %s", i, key.c_str());
      g_node_key[i].clear();
      if (active(i)) remove_pilot(i);
    }
}
// every second: each slot's status for the race PCs, and slots nobody has streamed for 2 minutes go back
void node_tick() {
  const int64_t t = now_ms();
  for (int i = 1; i <= kMaxSlots; i++) {
    const Slot *s = g_app.slots[i].get();
    std::string st = "{}";
    if (s && active(i))
      st = "{\"name\":" + q(s->name) + ",\"channel\":" + q(s->ch()) + ",\"mhz\":" + num(s->mhz, 0) + ",\"live\":" + (video_ok(i) ? "true" : "false") +
           ",\"state\":" + q(slot_state(*s)) + "}";
    {
      std::lock_guard<std::mutex> l(g_node_stat_m);
      g_node_stat[i] = st;
    }
    if (g_node_key[i].empty() || !g_settings.node_mode) continue;
    if (g_feeds.node_clients(i) > 0) g_node_idle[i] = 0;
    else if (!g_node_idle[i]) g_node_idle[i] = t;
    else if (t - g_node_idle[i] > 120000) {
      KP_LOGI("feed node: slot %d unused for 2 minutes, released", i);
      node_release(g_node_key[i]);
      g_node_idle[i] = 0;
    }
  }
}
std::string ips_json() {  // this PC's network addresses (the feed node page shows where to find it)
  static std::string cached;
  static int64_t at = 0;
  if (now_ms() - at > 10000 || !at) {
    cached.clear();
    for (const auto &ip : arx::local_ips()) cached += (cached.empty() ? "" : ",") + q(ip);
    at = now_ms();
  }
  return cached;
}
void node_apply() {
  arx::node_beacon(g_settings.node_mode, g_feeds.port(), g_settings.node_name.empty() ? host_name() : g_settings.node_name);
  arx::node_listen(!g_settings.node_mode);  // a race PC listens for feed nodes
  dvr_apply();
  KP_LOGI("feed node mode %s", g_settings.node_mode ? "on" : "off");
}

// ---------------------------------------------------------------- adapters and radios
std::set<std::string> adapters_in_use() {
  std::set<std::string> u;
  for (int i = 1; i <= kMaxSlots; i++)
    if (g_app.slots[i] && !g_app.slots[i]->rx.adapter.empty()) u.insert(g_app.slots[i]->rx.adapter);
  if (!g_app.scanner.adapter.empty()) u.insert(g_app.scanner.adapter);
  return u;
}

// A free adapter for slot `for_slot` (0: a spare or the scanner): never one another active slot has chosen
// An adapter is left alone for kSettleMs after it comes back on the bus (plugged in again) or after its radio lost it:
// opened before that, it is slow to start or fails. Not for the first list at start-up, nor after a USB 3 switch, whose
// own wait is as long. Engine thread.
constexpr int64_t kSettleMs = 2000;
std::map<std::string, int64_t> g_settle_until;  // adapter id: not opened before this (now_ms)
bool adapter_settled(const std::string &id) {
  const auto it = g_settle_until.find(id);
  return it == g_settle_until.end() || now_ms() >= it->second;
}
void settle_adapter(const std::string &id, const char *why) {
  if (id.empty()) return;
  g_settle_until[id] = now_ms() + kSettleMs;
  KP_LOGI("adapter %s %s: opened once it has settled, in %.1f s", id.c_str(), why, kSettleMs / 1000.0);
}

const arx::AdapterInfo *free_adapter(int for_slot = 0) {
  const auto used = adapters_in_use();
  for (const auto &a : g_app.adapters)
    if (!used.count(a.id()) && !pinned_by_other(a.id(), for_slot) && adapter_settled(a.id())) return &a;
  return nullptr;
}
const arx::AdapterInfo *adapter_by_id(const std::string &id) {
  for (const auto &a : g_app.adapters)
    if (a.id() == id) return &a;
  return nullptr;
}

// Refresh the adapter list on a worker thread: switch any USB 2 adapters to USB 3 first, then list.
void refresh_adapters() {
  if (g_app.usb_busy.exchange(true)) return;
  if (g_app.usb_thread.joinable()) g_app.usb_thread.join();
  g_app.usb_thread = std::thread([] {
    std::string log;
    // ask each USB 2 adapter to switch to USB 3 once per port (a port without USB 3 lines never will, and
    // this runs every 5 s); `tried` lives on this worker thread's side only
    static std::set<std::string> tried;
    // adapters Windows has given its own Wi-Fi driver (Windows Update): they list at USB 2 and cannot be opened,
    // so the USB 3 switch is not tried on them; the UI says what to do instead
    std::vector<std::string> receivers;
    auto problems = g_app.sim ? std::vector<arx::DriverProblem>{} : arx::adapter_driver_problems(&receivers);
    const auto now_list = arx::list_adapters();
    if (g_app.sim && std::getenv("ARX_SIM_WRONG_DRIVER") && !now_list.empty())  // try the warning in the simulator
      problems.push_back({"Realtek 8812BU Wireless LAN 802.11ac USB NIC", "oem106.inf", "RtlWlanu", now_list[0].port}), receivers = {"oem104.inf"};
    const size_t before = now_list.size();
    // a port whose adapter is gone is asked again next time: a replug brings the adapter back at USB 2
    for (auto it = tried.begin(); it != tried.end();)
      it = std::none_of(now_list.begin(), now_list.end(), [&](const arx::AdapterInfo &a) { return a.id() == *it; })
               ? tried.erase(it) : std::next(it);
    int asked = 0;
    std::set<std::string> asked_ids;  // asked to switch, speed known: not back until listed at USB 3
    for (const auto &a : now_list) {
      // speed unknown (Apple silicon): ask anyway; the switch checks the chip's own mode and leaves USB 3 alone
      if ((a.superspeed && a.speed_known) || tried.count(a.id())) continue;
      if (std::any_of(problems.begin(), problems.end(), [&](const arx::DriverProblem &p) { return p.port == a.port; })) continue;
      tried.insert(a.id());
      std::string detail;
      auto r = wsdr::request_usb3(wsdr::kPid8812bu, a.bus, a.port, &detail);
      log += a.id() + ": usb3 switch " + wsdr::usb3_switch_name(r) + (detail.empty() ? "" : " - " + detail) + "\n";
      // "already tried" can be how a chip powers up (seen on a Mac, right after a replug): switch anyway, once per
      // port while the app runs (not again on every replug: a link without USB 3 lines would bounce for ever)
      static std::set<std::string> forced;
      if (r == wsdr::Usb3Switch::AlreadyTried && forced.insert(a.id()).second) {
        detail.clear();
        r = wsdr::request_usb3(wsdr::kPid8812bu, a.bus, a.port, &detail, true);
        log += a.id() + ": usb3 switch (forced) " + wsdr::usb3_switch_name(r) + (detail.empty() ? "" : " - " + detail) + "\n";
      }
      if (r == wsdr::Usb3Switch::Requested) {
        asked++;
        if (a.speed_known) asked_ids.insert(a.id());
      }
    }
    std::vector<arx::AdapterInfo> list;
    if (asked > 0) {
      // the switched adapters drop off the bus and come back as SuperSpeed devices on a new port number; on
      // some controllers that takes well over 4 s. Wait until they are all back (or ~12 s), then list.
      // One that has not dropped off yet is still listed, at USB 2: it is not back, and opened now the switch would take
      // it away in the middle of its bring-up. Nor is one that came back only a moment ago ready: it must have been
      // back for 1 s. (A port that never switches ends at the 12 s, once per port: `tried`, and is opened at USB 2.)
      int back_at = -1;
      for (int i = 0; i < 24; i++) {
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
        list = arx::list_adapters();
        const bool still_usb2 = std::any_of(list.begin(), list.end(), [&](const arx::AdapterInfo &a) { return !a.superspeed && asked_ids.count(a.id()); });
        if (list.size() < before || still_usb2) back_at = -1;
        else if (back_at < 0) back_at = i;
        if (i >= 3 && back_at >= 0 && i - back_at >= 2) break;
      }
      log += "adapters back after the USB 3 switch: " + std::to_string(list.size()) + " of " + std::to_string(before) + "\n";
    } else {
      // the list the switch looked at: an adapter that came on the bus a moment after it, at USB 2, waits for the next
      // pass, which switches it first, instead of being opened just before it drops off for its switch
      list = now_list;
    }
    {
      std::lock_guard<std::mutex> l(g_app.adapters_m);
      g_app.adapters_new = std::move(list);
      g_app.driver_problems_new = std::move(problems);
      g_app.receiver_infs_new = std::move(receivers);
      g_app.adapters_log = log;
      g_app.adapters_new_switched = asked > 0;
    }
    PostMessage(g_engine, WM_APP_ADAPTERS, 0, 0);
  });
}

void start_open(Rx &rx, const arx::AdapterInfo &a, kp::FrameSink sink, int which, kp::LineSink lines = {}, kp::Radio::StaticSink statics = {}) {
  if (rx.opener.joinable()) rx.opener.join();
  rx.radio = std::make_unique<kp::Radio>(std::move(sink), std::move(lines), std::move(statics));
  rx.radio->set_tag(which ? "slot " + std::to_string(which) : "scanner");  // its threads' names (the CPU readout)
  rx.adapter = a.id();
  rx.error.clear();
  rx.opening = true;
  const int bus = a.bus;
  const std::string port = a.port;
  rx.opener = std::thread([&rx, bus, port, which] {
    arx::BringUp quick;  // Windows: 10.5 s -> 2.1 s
    try {
      rx.radio->open(bus, port);
    } catch (const std::exception &e) {
      rx.error = e.what();
    }
    rx.opening = false;
    PostMessage(g_engine, WM_APP_OPENED, static_cast<WPARAM>(which), 0);
  });
}

void release(Rx &rx) {
  if (rx.opener.joinable()) rx.opener.join();
  if (rx.radio) rx.radio->close();
  rx.radio.reset();
  rx.adapter.clear();
  rx.status.clear();
}

// Slots i and j trade places (their radios, pilots and parked state); each radio's pictures follow.
void swap_slots(int i, int j) {
  std::swap(g_app.slots[i], g_app.slots[j]);
  const bool pi = parked(i), pj = parked(j);
  g_parked[i] = pj;
  g_parked[j] = pi;
  for (int k : {i, j}) {
    g_timing.clear(k);
    Slot *s = g_app.slots[k].get();
    if (!s) continue;
    s->sink->store(k);
    s->cfg_seen = ~0ull;  // re-apply slot k's gate settings (its gain) to this radio
    s->gain_applied = -2;
    s->level_t = 0;
  }
}

// Give slot i (a pilot without a radio) the running radio of a parked spare: an instant start instead of an
// adapter bring-up. The pilot stays in slot i (its OBS feed); the spare takes slot i's place. false: no spare.
bool warm_into(int i) {
  Slot *cur = g_app.slots[i].get();
  if (cur && (cur->rx.radio || cur->rx.opening)) return false;
  int j = 0;
  for (int k = 1; k <= kMaxSlots && !j; k++) {
    const Slot *s = g_app.slots[k].get();
    if (k != i && s && parked(k) && s->rx.radio && !s->rx.opening && s->rx.radio->is_open() &&
        (g_pin[i].empty() ? !pinned_by_other(s->rx.adapter, i) : s->rx.adapter == g_pin[i]))
      j = k;
  }
  if (!j) return false;
  const bool pilot = cur && !parked(i);
  const std::string name = cur ? cur->name : "", channel = cur ? cur->channel : "";
  const double mhz = cur ? cur->mhz : 0;
  const int64_t pid = cur ? cur->pilot_id : 0;
  const kp::Kind kind = cur ? cur->kind : kp::Kind::Analog;
  swap_slots(i, j);
  if (pilot) {
    Slot &s = *g_app.slots[i];
    g_parked[i] = false;
    g_parked[j] = true;
    s.name = name;
    s.pilot_id = pid;
    if ((mhz > 0 && mhz != s.mhz) || kind != s.kind) {  // the pilot's channel and video system, not the spare's
      if (mhz > 0) s.mhz = mhz;
      s.kind = kind;
      tune_slot(i);
    }
    s.channel = channel_name(s.mhz, channel);
    if (g_app.slots[j]) {
      g_app.slots[j]->name.clear();
      g_app.slots[j]->pilot_id = 0;
    }
  }
  KP_LOGI("slot %d: takes the warm adapter %s of spare slot %d", i, g_app.slots[i]->rx.adapter.c_str(), j);
  publish_info(i);
  publish_info(j);
  return true;
}

void assign_adapters() {
  const int64_t t = now_ms();
  if (rh_only()) {  // RotorHazard without video: every adapter closed (the scanner may still use one)
    for (int i = 1; i <= kMaxSlots; i++) {
      Slot *s = g_app.slots[i].get();
      if (s && s->rx.radio && !s->rx.opening) {
        KP_LOGI("slot %d: adapter %s closed (RotorHazard timing, no video)", i, s->rx.adapter.c_str());
        release(s->rx);
      }
    }
    return;
  }
  // chosen adapters first: a slot on another adapter than its choice gives it up; whoever holds the chosen one
  // (a pilot on Auto, the scanner) gives it up for it (a warm spare holding it hands it over below)
  for (int i = 1; i <= kMaxSlots; i++) {
    Slot *s = g_app.slots[i].get();
    if (!s || !active(i) || g_pin[i].empty() || s->rx.opening) continue;
    if (g_settings.timing_only && s->lead != 0 && s->lead != i) continue;  // the group's lead holds the adapter
    if (ext_video(i) && (g_settings.rh_on || net_video(i))) continue;  // USB video + RotorHazard, or a feed node: no adapter needed
    if (s->rx.radio && s->rx.adapter != g_pin[i]) {
      KP_LOGI("pilot %d: moving to the chosen adapter %s", i, adapter_label(g_pin[i]).c_str());
      release(s->rx);
    }
    if (s->rx.radio || !adapter_by_id(g_pin[i])) continue;
    for (int k = 1; k <= kMaxSlots; k++) {
      Slot *o = g_app.slots[k].get();
      if (k != i && o && active(k) && !o->rx.opening && o->rx.adapter == g_pin[i]) {
        KP_LOGI("pilot %d: gives adapter %s to pilot %d, who chose it", k, adapter_label(g_pin[i]).c_str(), i);
        release(o->rx);
      }
    }
    if (g_app.scanner.adapter == g_pin[i] && !g_app.scanner.opening) {
      release(g_app.scanner);
      g_app.scan_running = false;
      KP_LOGI("scan: stopped, pilot %d chose its adapter", i);
    }
  }
  // USB video pilots last: they only need an adapter for lap timing (none at all with RotorHazard)
  std::vector<int> order;
  for (int pass = 0; pass < 2; pass++)
    for (int i = 1; i <= kMaxSlots; i++)
      if ((g_settings.timing_only ? 0 : ext_video(i) ? 1 : 0) == pass) order.push_back(i);
  for (int i : order) {
    Slot *s = g_app.slots[i].get();
    if (s && active(i) && ext_video(i) && (g_settings.rh_on || net_video(i)) && !g_settings.timing_only) {
      if (s->rx.radio && !s->rx.opening) {
        KP_LOGI("pilot %d: adapter %s freed (video and timing from elsewhere)", i, s->rx.adapter.c_str());
        release(s->rx);
      }
      continue;
    }
    if (!s || parked(i) || s->rx.opening || s->rx.radio || t < s->rx.retry_ms) continue;
    if (g_settings.timing_only && s->lead != 0 && s->lead != i) continue;  // timed by another slot's adapter
    if (warm_into(i)) continue;  // a running spare first: no bring-up wait
    if (!g_pin[i].empty()) {  // its chosen adapter only: wait while it is not plugged in or still busy
      const arx::AdapterInfo *a = adapter_by_id(g_pin[i]);
      if (!a || adapters_in_use().count(a->id()) || !adapter_settled(a->id())) continue;
      KP_LOGI("pilot %d (%s): its chosen adapter %s", i, s->name.c_str(), adapter_label(a->id()).c_str());
      s->sink->store(i);
      start_open(s->rx, *a, frame_sink(s->sink), i, line_sink(s->sink), static_sink(s->sink));
      continue;
    }
    // a pilot outranks the scanner: take its adapter if nothing else is free
    if (!free_adapter(i) && !g_app.scanner.adapter.empty() && !g_app.scanner.opening && !pinned_by_other(g_app.scanner.adapter, i)) {
      release(g_app.scanner);
      g_app.scan_running = false;
      KP_LOGI("scan: stopped, pilot %d needs the adapter", i);
    }
    const arx::AdapterInfo *a = free_adapter(i);
    if (!a) continue;
    KP_LOGI("pilot %d (%s): adapter %s", i, s->name.c_str(), a->id().c_str());
    s->sink->store(i);
    start_open(s->rx, *a, frame_sink(s->sink), i, line_sink(s->sink), static_sink(s->sink));
  }
  // then warm spares: parked slots without a radio, and new parked slots for adapters nobody has, while the
  // scanner is not after one
  if (g_app.scanner.radio || g_app.scanner.opening) return;
  for (int i = 1; i <= kMaxSlots; i++) {
    const arx::AdapterInfo *a = free_adapter();
    if (!a) return;
    if (!g_app.slots[i]) {
      auto s = std::make_unique<Slot>();
      s->mhz = 5658;
      s->cfg_seen = g_timing.config_version(i);
      g_parked[i] = true;
      g_app.slots[i] = std::move(s);
    }
    Slot *s = g_app.slots[i].get();
    if (!parked(i) || s->rx.opening || s->rx.radio || t < s->rx.retry_ms) continue;
    KP_LOGI("slot %d: spare, warming adapter %s", i, a->id().c_str());
    s->sink->store(i);
    start_open(s->rx, *a, frame_sink(s->sink), i, line_sink(s->sink), static_sink(s->sink));
  }
}

// Park slot n: hidden, its radio kept running. `reset_gate`: the next pilot starts from default gate settings.
void park(int n, bool reset_gate) {
  if (!g_app.slots[n]) return;
  g_parked[n] = true;
  g_app.slots[n]->pilot_id = 0;
  g_feeds.clear(n);
  g_timing.clear(n);
  if (reset_gate) {
    g_timing.set_config(n, arx::GateConfig{});
    g_app.slots[n]->cfg_seen = g_timing.config_version(n);
  }
}

// A parked slot for a pilot: the one with a running radio first, else an empty slot, else any parked one. 0: full.
int take_slot() {
  for (int i = 1; i <= kMaxSlots; i++)
    if (g_app.slots[i] && parked(i) && g_app.slots[i]->rx.radio && !g_app.slots[i]->rx.opening) return i;
  for (int i = 1; i <= kMaxSlots; i++)
    if (!g_app.slots[i]) return i;
  for (int i = 1; i <= kMaxSlots; i++)
    if (g_app.slots[i] && parked(i)) return i;
  return 0;
}

bool scan_possible() {
  if (free_adapter()) return true;
  for (int i = 1; i <= kMaxSlots; i++)
    if (g_app.slots[i] && parked(i) && !g_app.slots[i]->rx.opening && g_app.slots[i]->rx.radio) return true;
  return false;
}

void start_scan() {
  if (g_app.scanner.opening || g_app.scanner.radio) return;
  if (!free_adapter())  // borrow a warm spare's adapter (it comes back as a spare after the scan)
    for (int i = kMaxSlots; i >= 1; i--) {
      Slot *s = g_app.slots[i].get();
      if (!s || !parked(i) || s->rx.opening) continue;
      KP_LOGI("scan: borrowing spare slot %d's adapter %s", i, s->rx.adapter.c_str());
      release(s->rx);
      g_app.slots[i].reset();
      g_parked[i] = false;
      break;
    }
  const arx::AdapterInfo *a = free_adapter();
  if (!a) {
    KP_LOGW("scan: no spare adapter (every adapter is assigned to a pilot)");
    return;
  }
  g_app.found.clear();
  g_app.scan_running = true;
  start_open(g_app.scanner, *a, [](const kp::Frame &) {}, 0);
}

// ---------------------------------------------------------------- pilots
std::string clean_name(std::string s) {
  for (char &c : s)
    if (c == '\t' || c == '\n' || c == '\r') c = ' ';
  utf8_cut(s, 40);
  return s;
}

bool pilot_from_list(int64_t id, std::string &name, std::string &channel);  // (the league section)

int add_pilot(const std::string &name, double mhz, const std::string &channel, int64_t pilot_id = 0) {
  std::string nm = name, pch;
  if (pilot_id > 0 && !pilot_from_list(pilot_id, nm, pch)) pilot_id = 0;
  const int n = take_slot();  // a warm spare if there is one
  if (!n) return 0;
  if (!g_app.slots[n]) {
    auto s = std::make_unique<Slot>();
    s->cfg_seen = g_timing.config_version(n);
    s->mhz = 0;
    g_app.slots[n] = std::move(s);
  }
  Slot *s = g_app.slots[n].get();
  g_parked[n] = false;
  s->name = clean_name(nm);
  if (s->name.empty()) s->name = "Pilot " + std::to_string(n);
  s->pilot_id = pilot_id;
  double f = mhz > 0 ? mhz : 5658;
  if (s->kind == kp::Kind::Hdz && hdz_channel_mhz(f) != f) {  // an HDZero slot: Raceband only
    KP_LOGW("pilot %d: %.0f MHz is not a Raceband channel; HDZero slot moved to %.0f MHz", n, f, hdz_channel_mhz(f));
    f = hdz_channel_mhz(f);
  }
  if (f != s->mhz) {
    s->mhz = f;
    tune_slot(n);
  }
  s->channel = channel_name(s->mhz, channel);
  publish_info(n);
  save_pilots();
  assign_adapters();
  KP_LOGI("pilot %d added: %s on %.0f MHz", n, g_app.slots[n]->name.c_str(), g_app.slots[n]->mhz);
  return n;
}

bool update_pilot(int n, const std::string &body) {
  Slot *s = n >= 1 && n <= kMaxSlots ? g_app.slots[n].get() : nullptr;
  if (!s || parked(n)) return false;
  if (jhas(body, "pilot_id")) {  // a pilot from the list (> 0), or a typed name (0)
    const int64_t id = static_cast<int64_t>(jnum(body, "pilot_id"));
    std::string nm, ch;
    if (id > 0 && pilot_from_list(id, nm, ch)) {
      s->name = clean_name(nm);
      s->pilot_id = id;
    } else {
      s->pilot_id = 0;
    }
  }
  if (jhas(body, "name")) {
    const std::string nm = clean_name(jstr(body, "name"));
    if (!nm.empty()) s->name = nm, s->pilot_id = jhas(body, "pilot_id") ? s->pilot_id : 0;  // typed: a guest
  }
  if (jhas(body, "system")) {  // "analog" / "hdzero"
    const bool changed = set_slot_kind(n, jstr(body, "system") == "hdzero" ? kp::Kind::Hdz : kp::Kind::Analog);
    if (changed) publish_info(n);
  }
  if (jhas(body, "mhz")) {
    double mhz = jnum(body, "mhz");
    if (s->kind == kp::Kind::Hdz) mhz = hdz_channel_mhz(mhz);  // HDZero: Raceband only
    if (mhz > 5000 && mhz < 6100 && mhz != s->mhz) {
      s->mhz = mhz;
      tune_slot(n);
    }
    s->channel = channel_name(s->mhz, s->kind == kp::Kind::Hdz ? "" : jstr(body, "channel"));
  }
  if (jhas(body, "video")) {  // "" = from the adapter, else a capture device id
    const std::string v = jstr(body, "video");
    if (v != g_vsrc[n]) {
      g_vsrc[n] = v;
      g_ext[n] = !v.empty();
      KP_LOGI("pilot %d: video from %s", n, v.empty() ? "the adapter" : capture_name(v).c_str());
      g_feeds.clear(n);
      publish_info(n);
      tune_slot(n);  // the adapter: video again, or timing only
      capture_tick();
      assign_adapters();
    }
  }
  if (jhas(body, "shape")) {  // picture shape: 0 auto, 1 4:3, 2 16:9
    const int sh = std::clamp(static_cast<int>(jnum(body, "shape")), 0, 2);
    if (sh != g_shape[n]) KP_LOGI("pilot %d: picture %s", n, sh == 2 ? "16:9" : sh == 1 ? "4:3" : "auto");
    g_shape[n] = sh;
    update_wide(n);
  }
  if (jhas(body, "adapter")) {  // "" = Auto, else a USB port id
    const std::string a = jstr(body, "adapter");
    if (a != g_pin[n]) {
      g_pin[n] = a;
      KP_LOGI("pilot %d: adapter %s", n, a.empty() ? "auto" : adapter_label(a).c_str());
      s->rx.retry_ms = 0;
      assign_adapters();
    }
  }
  publish_info(n);
  save_pilots();
  return true;
}

bool remove_pilot(int n) {
  if (n < 1 || n > kMaxSlots || !active(n)) return false;
  park(n, true);  // the radio keeps running as a spare; the next pilot here starts from default gate settings
  g_pin[n].clear();
  g_shape[n] = 0;
  g_vsrc[n].clear();
  g_ext[n] = false;
  g_cap[n].stop();
  g_net[n].stop(true);
  save_pilots();
  KP_LOGI("pilot %d removed (slot %d kept warm as a spare)", n, n);
  return true;
}

// ---------------------------------------------------------------- periodic work
void timing_regroup();
const std::string &pilot_name(int n);
void poll_status() {
  node_tick();
  analyser_tick();
  timing_regroup();
  // streams for pilots with video (not spares, not timing-only mode)
  for (int i = 1; i <= kMaxSlots; i++) g_live.set_active(i, active(i) && (!g_settings.timing_only || ext_video(i)));
#ifdef _WIN32
  for (int i = 1; i <= kMaxSlots; i++) g_vcam.set_slot(i, active(i) && (!g_settings.timing_only || ext_video(i)), pilot_name(i));
  // low latency window: its caption follows the pilot's name and channel; it closes when the pilot goes
  if (const int L = g_lowlat.slot()) {
    if (!active(L)) g_lowlat.show(0, "");
    else g_lowlat.set_title(lowlat_title(L));
  }
  lowlat_tick();
#endif
  capture_tick();
  // look for newly plugged (or unplugged) adapters every 5 s, every second while a pilot waits for one to come back:
  // there is no USB hotplug notice on Windows here
  static int64_t next_scan = 0;
  if (now_ms() >= next_scan) {
    bool reconnecting = false;
    for (int i = 1; i <= kMaxSlots && !reconnecting; i++)
      reconnecting = g_app.slots[i] && active(i) && g_app.slots[i]->rx.reconnecting;
    next_scan = now_ms() + (reconnecting ? 1000 : 5000);
    refresh_adapters();  // no-op while one is still running
  }
  wsdr::set_usb3_recovery(g_settings.usb3_recovery);  // read by each receiver at its next stream start
  g_static_show = g_settings.show_static;
  g_static_rec = (g_settings.dvr_nosignal || g_settings.dvr_hold_s > 0) && g_settings.dvr_on && !g_settings.node_mode;
  for (int i = 1; i <= kMaxSlots; i++) {
    Slot *s = g_app.slots[i].get();
    if (!s) g_dvr.set_fill(i, false);
    if (!s) continue;
    if (s->rx.radio && !s->rx.opening) {
      s->rx.status = s->rx.radio->status_json();
      s->rx.radio->set_hd(g_settings.hd);  // HD picture (a radio can move between slots: set every tick)
      s->rx.radio->set_sharp_osd(g_settings.sharp_osd);
      s->rx.radio->set_hdz_clean(g_settings.hdz_clean);
      s->rx.radio->set_static(g_static_show || g_static_rec, g_static_show);
      // the adapter went away (unplugged): give it up and look again
      const std::string st = jstr(s->rx.status, "rx_state");
      if (st == "lost" || st == "error") {
        const int64_t wait = reopen_delay_ms(s->rx.reopens);
        const std::string why = jstr(s->rx.status, "rx_error");
        KP_LOGW("pilot %d: adapter %s %s (%s), releasing it (opened again in %.2f s)", i, s->rx.adapter.c_str(), st.c_str(), why.c_str(),
                (st == "lost" ? std::max(wait, kSettleMs) : wait) / 1000.0);
        if (st == "lost") settle_adapter(s->rx.adapter, "lost at the USB level");
        release(s->rx);
        s->rx.retry_ms = now_ms() + wait;
        s->rx.reopens++;
        s->rx.reconnecting = true;
        s->rx.lost_ms = now_ms();
        s->rx.streaming_since = 0;
        refresh_adapters();
      } else if (st != "streaming") {
        s->rx.streaming_since = 0;
      } else if (!s->rx.streaming_since) {
        s->rx.streaming_since = now_ms();
      } else if ((s->rx.reopens || s->rx.reconnecting) && now_ms() - s->rx.streaming_since > 2000) {
        if (s->rx.reconnecting) KP_LOGI("pilot %d: adapter %s streaming again", i, s->rx.adapter.c_str());
        s->rx.reopens = 0;
        s->rx.reconnecting = false;
      }
    }
    update_wide(i);
    publish_info(i);
    {  // Settings -> Recording -> Record no signal: a slot whose receiver is there but has no picture
      const std::string st = slot_state(*s);
      g_dvr.set_fill(i, g_static_rec && g_settings.dvr_nosignal && active(i) && (st == "no_signal" || st == "locked" || st.rfind("usb_wait", 0) == 0 || st == "usb_live" || st == "net_wait" || st == "net_live"));
    }
  }
  if (g_app.scanner.radio && !g_app.scanner.opening) {
    g_app.scanner.status = g_app.scanner.radio->status_json();
    g_app.found = g_app.scanner.radio->pilots();
    // kepyur's scan ends by watching the strongest pilot: that means the sweep is done
    if (jstr(g_app.scanner.status, "mode") == "watch") {
      KP_LOGI("scan: done, %zu transmitter(s)", g_app.found.size());
      release(g_app.scanner);
      g_app.scan_running = false;
    }
  }
  assign_adapters();
}

void feed_timing() {
  bool save = false;
  for (int i = 1; i <= kMaxSlots; i++) {
    Slot *s = g_app.slots[i].get();
    if (!s) continue;
    // gate settings changed (the tuning view, the gate check): save them, whether or not this slot has a radio of
    // its own (timed by another slot's adapter, a feed node, RotorHazard, an adapter not plugged in)
    if (const uint64_t v = g_timing.config_version(i); v != s->cfg_saved) {
      s->cfg_saved = v;
      if (!parked(i)) save = true;
    }
    // timing only, a pilot timed by another slot's adapter: that radio's level for this pilot's channel
    if (g_settings.timing_only && !parked(i) && s->lead != 0 && s->lead != i) {
      const Slot *ls = g_app.slots[s->lead].get();
      if (!ls || !ls->rx.radio || ls->rx.opening || !ls->rx.radio->is_open()) continue;
      if (const uint64_t run = ls->rx.radio->timing_run(); run != s->timed_run) s->timed_run = run, g_timing.rebase(i);
      const auto lv = ls->rx.radio->levels_since(s->level_t, s->lead_ch);
      if (!lv.empty()) {
        std::vector<arx::LevelPoint> pts;
        pts.reserve(lv.size());
        for (const auto &p : lv) pts.push_back({p.t_s, p.a_db, p.b_db});
        s->level_t = lv.back().t_s;
        g_timing.add_levels(i, pts);
      }
      continue;
    }
    if (!s->rx.radio || s->rx.opening || !s->rx.radio->is_open()) continue;
    kp::Radio &r = *s->rx.radio;
    if (parked(i)) {  // a spare: drop its levels, nobody times it
      const auto lv = r.levels_since(s->level_t);
      if (!lv.empty()) s->level_t = lv.back().t_s;
      continue;
    }
    const bool timed = g_settings.timing_only || ext_video(i);  // USB video: the adapter only times
    if (const uint64_t run = r.timing_run(); timed && run != s->timed_run) s->timed_run = run, g_timing.rebase(i);
    const auto lv = timed ? r.levels_since(s->level_t, s->lead == i ? s->lead_ch : 0) : r.levels_since(s->level_t);
    if (!lv.empty()) {
      std::vector<arx::LevelPoint> pts;
      pts.reserve(lv.size());
      for (const auto &p : lv) pts.push_back({p.t_s, p.a_db, p.b_db});
      s->level_t = lv.back().t_s;
      g_timing.add_levels(i, pts);
    }
    const auto sp = r.spectrum();
    if (sp.seq != s->spec_seq && !sp.db.empty()) {
      s->spec_seq = sp.seq;
      g_timing.set_spectrum(i, sp.centre_hz, sp.fs, sp.db, s->mhz * 1e6);
    }
    if (!timed) set_antennas(r);  // Settings -> Diversity (takes effect at once)
    if (r.set_offset_tuning(g_settings.offset_tune)) tune_slot(i);  // Settings -> Tune beside the channel: retune
    // gate settings changed (on the tuning view): apply the gain
    const uint64_t v = g_timing.config_version(i);
    if (v != s->cfg_seen) {
      s->cfg_seen = v;
      const double g = g_timing.config(i).gain_db;
      if (g != s->gain_applied) {
        s->gain_applied = g;
        r.set_gain(g);
        tune_slot(i);  // the gain takes effect on a retune
        KP_LOGI("pilot %d: gain %s", i, g < 0 ? "AGC" : (std::to_string(static_cast<int>(g)) + " dB").c_str());
      }
    }
  }
  if (save) save_pilots();
}

struct Slot;
std::string slot_state(const Slot &s);

// The channels slot n's radio times (timing only): the slots it leads, in channel order
std::vector<double> timed_channels(int n) {
  std::vector<std::pair<int, double>> v;
  for (int i = 1; i <= kMaxSlots; i++) {
    const Slot *s = g_app.slots[i].get();
    if (s && active(i) && s->lead == n) v.push_back({s->lead_ch, s->mhz * 1e6});
  }
  std::sort(v.begin(), v.end());
  std::vector<double> hz;
  for (auto &p : v) hz.push_back(p.second);
  if (hz.empty() && g_app.slots[n]) hz.push_back(g_app.slots[n]->mhz * 1e6);
  return hz;
}

// (Re)tune slot n's radio for what it does now: its pilot's video, or (timing only) its group's channels.
void tune_slot(int n) {
  Slot *s = g_app.slots[n].get();
  if (!s || !s->rx.radio || s->rx.opening || !s->rx.radio->is_open()) return;
  if (analysing(n)) return s->rx.radio->analyse(g_an.an);  // the Analyser page has it
  if ((g_settings.timing_only || ext_video(n)) && !parked(n)) {
    if (s->lead != 0 && s->lead != n) return;  // timed by another slot's radio
    s->rx.radio->time_channels(timed_channels(n));  // (USB video pilot: just its own channel)
  } else {
    s->rx.radio->watch(s->mhz * 1e6, s->kind);
  }
}

// HDZero transmits on Raceband only (R1..R8): the nearest of those to mhz.
double hdz_channel_mhz(double mhz) {
  static const double r[8] = {5658, 5695, 5732, 5769, 5806, 5843, 5880, 5917};
  double best = r[0];
  for (double f : r)
    if (std::fabs(f - mhz) < std::fabs(best - mhz)) best = f;
  return best;
}

// Slot n's video system (the Slots page's Analog / HDZero, or a quad profile's). HDZero moves the slot onto the
// nearest Raceband channel. True if it changed (the radio retuned).
bool set_slot_kind(int n, kp::Kind k) {
  Slot *s = n >= 1 && n <= kMaxSlots ? g_app.slots[n].get() : nullptr;
  if (!s) return false;
  bool changed = s->kind != k;
  s->kind = k;
  if (k == kp::Kind::Hdz) {
    const double f = hdz_channel_mhz(s->mhz);
    if (f != s->mhz) s->mhz = f, s->channel = channel_name(f, ""), changed = true;
  }
  if (!changed) return false;
  KP_LOGI("pilot %d: %s video on %s", n, k == kp::Kind::Hdz ? "HDZero" : "analog", s->ch().c_str());
  tune_slot(n);
  return true;
}

// How far apart (lowest to highest) the pilots on one adapter may be: ~64 MHz, or 76 MHz with the experimental
// 3-Raceband-pilots setting (R1 + R2 + R3 span 74 MHz)
double timing_span_hz() { return g_settings.timing_wide ? 76e6 : kp::Radio::kMaxTimedSpanHz; }

// Timing only: pilots sorted by channel, grouped greedily onto adapters (channels within ~64 MHz of each other,
// up to 4 per adapter); each group's lead holds the adapter (one that already has a radio if any), the others
// give theirs up. Video mode: every pilot its own adapter again. Runs every 250 ms; acts only on a change.
void timing_regroup() {
  static std::string last;
  if (rh_only()) {  // no adapters in use: nobody leads a group
    if (last == "R") return;
    last = "R";
    for (int i = 1; i <= kMaxSlots; i++)
      if (Slot *s = g_app.slots[i].get()) s->lead = s->lead_ch = 0;
    KP_LOGI("timing only with RotorHazard: adapters closed, RotorHazard times every pilot");
    return;
  }
  std::string sig = g_settings.timing_only ? "T" : "V";
  if (!g_settings.timing_only) {
    if (last == sig) return;
    last = sig;
    for (int i = 1; i <= kMaxSlots; i++)
      if (Slot *s = g_app.slots[i].get()) {
        s->lead = s->lead_ch = 0;
        tune_slot(i);
      }
    KP_LOGI("timing only: off (video for every pilot)");
    return;
  }
  std::vector<int> act;
  for (int i = 1; i <= kMaxSlots; i++)
    if (active(i)) act.push_back(i);
  std::sort(act.begin(), act.end(), [](int a, int b) { return g_app.slots[a]->mhz < g_app.slots[b]->mhz; });
  std::vector<std::vector<int>> groups;
  for (int i : act) {
    const double mhz = g_app.slots[i]->mhz;
    if (!groups.empty() && groups.back().size() < static_cast<size_t>(kp::Radio::kMaxTimed) &&
        (mhz - g_app.slots[groups.back().front()]->mhz) * 1e6 <= timing_span_hz())
      groups.back().push_back(i);
    else
      groups.push_back({i});
  }
  for (const auto &g : groups) {
    sig += "|";
    for (int i : g) sig += std::to_string(i) + "@" + num(g_app.slots[i]->mhz, 0) + ",";
  }
  // every tick: a pilot timed by another slot gives up an adapter it still holds (e.g. one that was still
  // opening when the groups were made), so the group that needs it gets it
  for (int i = 1; i <= kMaxSlots; i++) {
    Slot *s = g_app.slots[i].get();
    if (s && !parked(i) && s->lead > 0 && s->lead != i && s->rx.radio && !s->rx.opening) {
      KP_LOGI("pilot %d: adapter %s freed (timed by pilot %d's adapter)", i, s->rx.adapter.c_str(), s->lead);
      release(s->rx);
    }
  }
  if (sig == last) return;
  last = sig;
  std::string log;
  for (const auto &g : groups) {
    int lead = 0;
    for (int i : g)  // a member who chose an adapter leads the group (the choice applies to the whole group)
      if (!g_pin[i].empty()) {
        lead = i;
        break;
      }
    if (!lead)
      for (int i : g)
        if (g_app.slots[i]->rx.radio || g_app.slots[i]->rx.opening) {
          lead = i;
          break;
        }
    if (!lead) lead = g.front();
    for (size_t k = 0; k < g.size(); k++) {
      Slot &s = *g_app.slots[g[k]];
      s.lead = lead;
      s.lead_ch = static_cast<int>(k);
    }
    log += " [";
    for (int i : g) log += (i == g.front() ? "" : " + ") + g_app.slots[i]->ch();
    log += "]";
    tune_slot(lead);
  }
  KP_LOGI("timing only: %zu adapter(s) for %zu pilot(s):%s", groups.size(), act.size(), log.c_str());
}

// The receiver sample rate changed in Settings: every open radio retunes at the new rate.
void apply_sample_rate() {
  for (int i = 1; i <= kMaxSlots; i++) {
    Slot *s = g_app.slots[i].get();
    if (!s || !s->rx.radio || s->rx.opening || !s->rx.radio->is_open()) continue;
    s->rx.radio->set_watch_rate(g_settings.msps == 40 ? 1 : 2);
    tune_slot(i);  // takes effect on the retune
  }
  KP_LOGI("receiver sample rate: %d MS/s", g_settings.msps);
}

// @league-begin (to the JSON for the UI: race start, league, RotorHazard, quick races)
// ---------------------------------------------------------------- race start flow (engine thread)
// idle -> [video -> gate -> review ->] staging -> countdown -> racing -> finished
// The bracketed steps are the guided race start (Settings); without it, Start race goes straight to the
// countdown. The gate check's Skip goes straight to staging. Voice prompts follow every step.
struct Flow {
  std::string phase = "idle";
  std::vector<int> slots;            // the pilots in this race
  double since[kMaxSlots + 1] = {};  // each pilot's gate check started at (recheck restarts it)
  bool manual[kMaxSlots + 1] = {};   // timed by hand this race: left out of the gate check
  double go_at = 0;                  // countdown: the start tone and race clock (steady s)
  double ready_at = 0;               // countdown: "Ready" is said here (after "Arm your quads"); the tone follows at random
  bool said_ready = false;
  // what the voice has already said, so each prompt is said once
  int said_passes[kMaxSlots + 1] = {}, said_missed[kMaxSlots + 1] = {}, said_laps[kMaxSlots + 1] = {};
  bool warned[kMaxSlots + 1] = {};  // "not seeing you" said for this pilot's gate check (once per check)
  bool said_video = false, said_gates = false;
  std::string skipped_from;          // Skip jumped to staging from here (Back returns here)
  // automatic gate tuning (Settings auto_gate)
  int auto_applied[kMaxSlots + 1] = {};  // suggestions applied automatically for this pilot this race (max 2)
  bool auto_hold = false;                // Back to the gate check: no automatic continue until a pilot is rechecked
  double auto_go_at = 0;                 // all good: continue to staging at this time (0 = not pending)
} g_flow;

void apply_voice_settings() {
  if (kRx) g_voice.set(false, 0, 0);  // Play RX: no voice
  else g_voice.set(g_settings.voice, g_settings.volume, g_settings.rate, g_settings.pitch, g_settings.voice_id);
}
// @league-end (pilot_name and video_ok: Play RX uses them too)

const std::string &pilot_name(int n) {
  static const std::string none;
  return g_app.slots[n] ? g_app.slots[n]->name : none;
}

bool video_ok(int n) {
  const Slot *s = g_app.slots[n].get();
  if (s && net_video(n)) return g_net[n].connected() && now_ms() - g_net[n].last_frame_ms() < 1500;
  if (s && ext_video(n)) return g_cap[n].running() && now_ms() - g_cap[n].last_frame_ms() < 1500;
  return s && s->rx.radio && !s->rx.opening && jbool(s->rx.status, "locked");
}
// @rx: bool pilot_from_list(int64_t, std::string &, std::string &) { return false; }  // no pilot list in Play RX

// @league-begin
// the OBS demo race (web/demo.js, GET/POST /api/demo): on for every OBS source, and its shared clock.
// A real race start switches it off, so the stream never shows made-up pilots during a race.
std::mutex g_demo_m;
const char *const kDemoOff = "{\"on\":false,\"t0\":0,\"pause\":-1}";
std::string g_demo = kDemoOff;

void flow_set(const std::string &phase) {
  KP_LOGI("race start: %s -> %s", g_flow.phase.c_str(), phase.c_str());
  g_flow.phase = phase;
  emit("flow", ",\"phase\":" + q(phase));
  if (phase != "idle" && phase != "finished") {
    bool was;
    {
      std::lock_guard<std::mutex> l(g_demo_m);
      was = g_demo.find("\"on\":true") != std::string::npos;
      if (was) g_demo = kDemoOff;
    }
    if (was) {
      KP_LOGI("OBS demo race off: a real race is starting");
      emit("demo");
    }
  }
}

// the race record (league section below)
void rr_begin();
void rr_end(bool announce);
void rr_tick();
void gauntlet_pair(std::vector<int> &slots);
bool rh_active();
void rh_race_staged(double go_at_steady);
void rh_race_closed();

void flow_gate_restart(int n) {
  g_flow.auto_hold = false;
  g_flow.auto_go_at = 0;
  g_flow.since[n] = arx::now_s();
  g_flow.said_passes[n] = g_flow.said_missed[n] = 0;
  g_flow.warned[n] = false;
  g_flow.said_gates = false;
}

// Staging: the pilots land at the start gate; the director presses Pilots ready once they all have (flow_go).
void flow_staging(const char *lead) {
  flow_set("staging");
  g_voice.say(std::string(lead) + "Pilots, land at the start gate.");
}

// Pilots ready: "Arm your quads", time to arm, "Ready", then the tone after a random 1-4 s hold so nobody can
// anticipate it. The tone's time is fixed now (RotorHazard is staged to start on it).
constexpr double kArmS = 5.0;  // from "Arm your quads" to "Ready"
void flow_go() {
  flow_set("countdown");
  g_voice.clear();
  g_voice.say("Arm your quads.");
  static std::mt19937 rng(std::random_device{}());
  g_flow.ready_at = arx::now_s() + kArmS;
  g_flow.said_ready = false;
  g_flow.go_at = g_flow.ready_at + 1.0 + std::uniform_real_distribution<double>(1.0, 4.0)(rng);
  rh_race_staged(g_flow.go_at);
}

// Gate passes on the Pi's buzzer (Settings buzz_pass, the phone's Gate tab): one blip for each pass the gate counts,
// any slot, race or not. The passes are watched all the time, so switching it on never buzzes for old ones.
#ifdef __linux__
std::string run_out(const std::string &cmd);  // (the field Wi-Fi section)
const char *kFieldWifi = "sudo -n /opt/play-league/field-wifi.sh";  // linux/install.sh lets this app run it through sudo
#endif
double g_buzz_seen[kMaxSlots + 1] = {};
void buzz_passes() {
  for (int i = 1; i <= kMaxSlots; i++) {
    if (!active(i)) continue;
    const double t = g_timing.last_pass(i);
    if (t <= g_buzz_seen[i]) continue;
    const bool first = g_buzz_seen[i] == 0;
    g_buzz_seen[i] = t;
#ifdef __linux__
    if (!first && g_settings.buzz_pass) std::thread([] { run_out(std::string(kFieldWifi) + " buzz 1 blip"); }).detach();
#else
    (void)first;
#endif
  }
}

void flow_next();
bool unlimited_session();
void unlimited_start();
void unl_sync();
void flow_start() {
  if (g_flow.phase != "idle" && g_flow.phase != "finished") return;
  if (unlimited_session()) return unlimited_start();
  if (g_timing.race_running()) g_timing.race_stop();
  g_flow = Flow{};
  for (int i = 1; i <= kMaxSlots; i++)
    if (active(i)) g_flow.slots.push_back(i);
  gauntlet_pair(g_flow.slots);  // the gauntlet: only the champion and the next challenger race
  if (!g_settings.guided) {
    flow_staging("");
    return;
  }
  flow_set("video");
  if (g_settings.timing_only) {  // no video to check: straight to the gate check
    g_voice.say("Pilots, power up your quads.");
    flow_next();
    return;
  }
  g_voice.say("Pilots, power up your quads. Checking video.");
}

void flow_next() {
  const std::string &p = g_flow.phase;
  if (p == "video" && (rh_active() || rh_only())) {
    flow_staging("Video good. ");  // the gate check is for the adapters' gate antennas: RotorHazard times this race
  } else if (p == "video") {
    flow_set("gate");
    for (int n : g_flow.slots) flow_gate_restart(n);
    g_voice.say("Pilots, fly through the start gate " + std::string(g_settings.passes == 1 ? "once." : std::to_string(g_settings.passes) + " times."));
  } else if (p == "gate") {
    flow_set("review");
    g_voice.say("Review the gate tuning.");
  } else if (p == "review") {
    flow_staging("Gate tuning confirmed. ");
  } else if (p == "staging") {
    flow_go();
  }
}

// One step back in the race start (to adjust something): staging -> review -> gate check -> video check.
void flow_back() {
  const std::string p = g_flow.phase;
  g_voice.clear();
  if (p == "gate") {
    flow_set("video");
    g_flow.said_video = false;
  } else if (p == "review") {
    flow_set("gate");  // the passes so far stay; Recheck starts a pilot again
    g_flow.said_gates = false;
    g_flow.auto_hold = true;  // they came back to look: don't jump straight on again
    g_flow.auto_go_at = 0;
  } else if (p == "staging") {
    if (!g_settings.guided) flow_set("idle");  // no checks before staging: back is the start
    else if (rh_active() || rh_only()) flow_set("video");
    else flow_set(g_flow.skipped_from.empty() ? "review" : g_flow.skipped_from);
    if (g_flow.phase == "gate") {
      g_flow.auto_hold = true;
      g_flow.auto_go_at = 0;
    }
    if (g_flow.phase == "video") g_flow.said_video = false;
    g_flow.skipped_from.clear();
  } else if (p == "countdown") {
    rh_race_closed();
    flow_set("staging");
  }
}

void flow_skip() {
  if (g_flow.phase == "video" || g_flow.phase == "gate" || g_flow.phase == "review") {
    g_voice.clear();
    g_flow.skipped_from = g_flow.phase;
    flow_staging("Gate check skipped. ");
  }
}

void flow_abort() {
  if (g_flow.phase == "idle") return;
  if (g_flow.phase == "results") return;  // confirm or discard the result instead
  const bool racing = g_flow.phase == "racing";
  g_voice.clear();
  if (racing) {
    rr_end(true);  // -> results (review and marshalling)
  } else {
    if (g_flow.phase == "countdown") rh_race_closed();
    flow_set("idle");
    g_voice.say("Race start cancelled.");
  }
}

// Every 50 ms: the start tone, and the prompts that follow what the radios and the gate see.
void rr_after_tick();
void quad_tick();
void flow_tick() {
  rr_after_tick();  // after the finish: the gate still logged for a while, the recordings cut
  quad_tick();      // the pilots' quad profiles: their gate timing onto their slot, changes saved back
  Flow &f = g_flow;
  if (f.phase == "countdown" && !f.said_ready && arx::now_s() >= f.ready_at) {
    f.said_ready = true;
    g_voice.say("Ready.");
  }
  if (f.phase == "countdown" && arx::now_s() >= f.go_at) {
    g_voice.tone_now(1000, 900);
    g_timing.race_start();
    flow_set("racing");
    rr_begin();
    KP_LOGI("race: started (%zu pilots)", f.slots.size());
    return;
  }
  if (f.phase == "video" && !f.said_video) {
    bool all = !f.slots.empty();
    for (int n : f.slots) all = all && video_ok(n);
    if (all) {
      f.said_video = true;
      g_voice.say("All video good.");
    }
  } else if (f.phase == "gate") {
    // Callouts (Settings -> precheck): "full" says every pass, "brief" each pilot once when their gate is
    // confirmed (a short blip for the passes before), "minimal" only problems and "All gates confirmed". Never
    // again for a pilot already confirmed (they keep circling the gate), and "not seeing you" once per check.
    const std::string &mode = g_settings.precheck;
    const int need = g_settings.passes;
    const bool autog = g_settings.auto_gate;
    bool all = true, all_good = true, any = false;
    std::vector<std::string> confirmed;  // pilots confirmed on this tick
    for (int n : f.slots) {
      if (!g_app.slots[n] || f.manual[n]) continue;
      any = true;
      const arx::GateCheck c = g_timing.check(n, f.since[n], need);
      const std::string &name = pilot_name(n);
      // Automatic tuning, only the clear-cut cases, with a suggestion that lowers the trigger by 1 dB or more and no
      // overload or auto gain (those need a person); at most twice a pilot per race.
      //  - marginal: every pass was counted, only just. Apply and carry on (those passes stand: no re-fly).
      //  - not picked up: the quad clearly rose over the background `need` times and NOT ONE pass counted. Apply
      //    and recheck. (Some passes counted plus extra peaks is usually a near miss or a second lap inside the
      //    minimum lap time, not a threshold problem: left alone.)
      const arx::GateConfig gc = g_timing.config(n);
      const double lower_by = gc.mode == 1 ? gc.rise_db - c.sug_rise : gc.enter_db - c.sug_enter;
      const bool marginal = c.verdict == "marginal";
      const bool missed_all = c.verdict == "not_detected" && c.passes == 0 && c.peaks >= need;
      if (autog && c.can_suggest && !c.saturated && !c.agc && f.auto_applied[n] < 2 && lower_by >= 1.0 &&
          (marginal || missed_all) && g_timing.apply_suggestion(n, f.since[n], need)) {
        f.auto_applied[n]++;
        KP_LOGI("pilot %d: gate settings adjusted automatically (%s, %.1f dB lower, %d of 2)", n, c.verdict.c_str(), lower_by,
                f.auto_applied[n]);
        if (missed_all) {
          flow_gate_restart(n);
          g_voice.say(name + ", gate adjusted. Fly through again.");
        }
        all = all_good = false;  // judged again on the next tick, with the new settings
        continue;
      }
      if (c.passes > f.said_passes[n]) {
        const int before = f.said_passes[n];
        f.said_passes[n] = c.passes;
        if (before < need && c.passes >= need) confirmed.push_back(name);
        else if (before < need && mode == "full") g_voice.say(name + ", pass " + std::to_string(c.passes) + ".");
        else if (before < need && mode == "brief") g_voice.tone(1400, 70);
      }
      const int missed = c.peaks - c.passes;
      if (missed > f.said_missed[n] && c.passes < need && (c.verdict == "not_detected" || c.verdict == "weak")) {
        f.said_missed[n] = missed;
        if (!f.warned[n]) {
          f.warned[n] = true;
          g_voice.say(name + ", the gate is not picking you up. Fly through again.");
        }
      }
      all = all && c.passes >= need;
      all_good = all_good && c.passes >= need && c.verdict == "good";
    }
    // Automatic continue: every pilot good -> staging after a short pause (time to see the last pass).
    // Anything else (overloaded, auto gain, weak, still marginal after two goes) waits for the operator.
    const bool auto_next = autog && any && all_good && !f.auto_hold;
    if (auto_next) {
      if (f.auto_go_at == 0) f.auto_go_at = arx::now_s() + 2.0;
      else if (arx::now_s() >= f.auto_go_at) {
        f.auto_go_at = 0;
        KP_LOGI("gate check: every pilot good, continuing to staging automatically");
        g_voice.clear();
        flow_staging("All gates confirmed. ");
        return;
      }
    } else f.auto_go_at = 0;
    const bool all_now = all && !f.said_gates && !f.slots.empty() && !auto_next;
    // the last pilots confirming: "All gates confirmed" says it for them
    if (!confirmed.empty() && !all_now && !auto_next && mode != "minimal") {
      std::string who = confirmed[0];
      for (size_t i = 1; i < confirmed.size(); i++) who += (i + 1 == confirmed.size() ? " and " : ", ") + confirmed[i];
      g_voice.say(who + ", confirmed.");
    }
    if (all_now) {
      f.said_gates = true;
      g_voice.say("All gates confirmed.");
    }
  } else if (f.phase == "racing") {
    if (!g_timing.race_running()) {  // the timing was stopped by something else: end the race record with it
      rr_end(false);
      return;
    }
    unl_sync();  // unlimited: pilots join and leave while it runs
    rr_tick();  // passes, lap callouts, the finish
  }
}

std::string flow_json() {
  const Flow &f = g_flow;
  std::ostringstream o;
  o << "{\"phase\":" << q(f.phase) << ",\"guided\":" << (g_settings.guided ? "true" : "false")
    << ",\"passes_needed\":" << g_settings.passes << ",\"auto_gate\":" << (g_settings.auto_gate ? "true" : "false")
    << ",\"auto_hold\":" << (f.auto_hold ? "true" : "false") << ",\"auto_go_at\":" << num(f.auto_go_at, 3) << ",\"now\":" << num(arx::now_s(), 3)
    << ",\"go_at\":" << num(f.go_at, 3) << ",\"ready_at\":" << num(f.ready_at, 3) << ",\"pilots\":[";
  bool comma = false;
  for (int n : f.slots) {
    const Slot *s = g_app.slots[n].get();
    if (!s) continue;
    const arx::GateCheck c = g_timing.check(n, f.since[n], g_settings.passes);
    const arx::GateConfig g = g_timing.config(n);
    o << (comma ? "," : "") << "{\"slot\":" << n << ",\"name\":" << q(s->name) << ",\"channel\":" << q(s->ch())
      << ",\"mhz\":" << num(s->mhz, 0) << ",\"state\":" << q(slot_state(*s)) << ",\"video_ok\":" << (video_ok(n) ? "true" : "false")
      << ",\"manual\":" << (f.manual[n] ? "true" : "false") << ",\"auto_applied\":" << f.auto_applied[n] << ",\"check\":{\"passes\":" << c.passes << ",\"peaks\":" << c.peaks
      << ",\"base_db\":" << num(c.base_db) << ",\"peak_db\":" << num(c.peak_db) << ",\"lowest_db\":" << num(c.lowest_db)
      << ",\"saturated\":" << (c.saturated ? "true" : "false") << ",\"agc\":" << (c.agc ? "true" : "false")
      << ",\"verdict\":" << q(c.verdict) << ",\"can_suggest\":" << (c.can_suggest ? "true" : "false")
      << ",\"sug_enter\":" << num(c.sug_enter) << ",\"sug_exit\":" << num(c.sug_exit) << ",\"sug_rise\":" << num(c.sug_rise)
      << ",\"sug_hyst\":" << num(c.sug_hyst) << "},\"gate\":{\"mode\":" << g.mode << ",\"enter_db\":" << num(c.enter_now)
      << ",\"exit_db\":" << num(c.exit_now) << ",\"rise_db\":" << num(g.rise_db) << ",\"hyst_db\":" << num(g.hyst_db)
      << ",\"gain_db\":" << num(g.gain_db, 0) << "}}";
    comma = true;
  }
  o << "]}";
  return o.str();
}

// ---------------------------------------------------------------- league (Play League, engine thread)
// The pilot list, events and heats live in league.db (src/league). Loading a heat puts its pilots in slots
// 1..N: each slot keeps its adapter and gate settings and retunes to the pilot's channel. A race keeps its own
// record: the gate passes copied from g_timing, laps entered by hand, marshalling (passes struck out, DNF/DQ,
// penalties), scored by the heat's format. Its end goes to review; confirming saves the result.
namespace lg = arx::league;
lg::Store g_store;
std::string g_store_error;

struct Loaded {
  bool on = false;
  lg::Heat heat;
} g_heat;  // the heat whose pilots are in the slots
bool g_heat_retune = false;  // its channels changed while a race was on: load it again once the race is over

struct Casual {  // a quick race session (no event): solo or 1v1
  bool on = false;
  std::string mode;  // solo | duel
  lg::Format fmt;
  int best_of = 1;   // 1v1 series: 1, 3 or 5
  struct P {
    int slot = 0;
    int64_t id = 0;  // 0: a guest (a typed name)
    std::string name, channel;
    int wins = 0;
    double pb = 0, pb3 = 0;  // personal bests before this race (best lap, best 3 laps)
  };
  std::vector<P> pilots;
  int races = 0;
  std::string winner;  // the series is decided
} g_cas;
std::string casual_label();
void casual_after_race();
void gauntlet_after_race();

// Unlimited and Elimination (no event): whoever is in the slots flies; chosen on the Race page.
//   unlimited    no start process, no finish: lap times called out, pilots join and leave (the slots) while it runs
//   elimination  the usual start; every every_s the pilot with the fewest laps in that round is out, to a winner
// The fun modes (koth, target, consistency, relay, pursuit) are sessions too: the usual start, then lg::score.
struct Session {
  std::string kind;       // "" (off) | unlimited | elimination | koth | target | consistency | relay | pursuit
  double every_s = 120;   // elimination by time: each round
  std::string elim_by = "time";  // elimination: "time" (fewest laps in each round is out) | "laps" (last to complete the lap)
  int out_every = 1;      // elimination by laps: one out every this many laps
  int grace = 0;          // elimination: laps nobody goes out in (0..3)
  double max_lap_s = 60;  // unlimited: a longer gap between passes is a break (landed), not a lap
  int laps = 3;           // target, consistency: laps per pilot; relay: laps per leg; pursuit: laps
  double time_s = 180;    // king of the hill: the race's length
  int rounds = 1;         // relay: how many times the legs go round each team
  int team[kMaxSlots + 1] = {};       // relay, pursuit: each slot's team (0 = none yet)
  double target[kMaxSlots + 1] = {};  // target time: each slot's called lap time
  double limit_s = 30;    // streak: the lap time to beat; pit stop: the longest stop; beat the clock: lap 1's limit
  double step_s = 1;      // beat the clock: the limit shrinks this much every lap
  int leader = 1;         // mirror: the leader's slot
  // gauntlet: a series of 1v1 races (first to `laps`): the champion against the next challenger; the winner stays on,
  // the loser goes to the back of the queue; `need` wins in a row take it (0: one win over each of the others)
  struct Gauntlet {
    std::vector<int> queue;  // slots: [0] the champion, [1] the next challenger, then the rest in turn
    int run[kMaxSlots + 1] = {}, best[kMaxSlots + 1] = {}, wins[kMaxSlots + 1] = {};  // wins in a row now, best run, all wins
    int races = 0, winner = 0;  // races flown; the slot that took the gauntlet (0: not yet)
  } gt;
  int need = 0;
} g_sess;
bool fun_kind(const std::string &k) {  // the fun modes scored by lg::score (the gauntlet is a series of first-to-N races)
  return k == "koth" || k == "target" || k == "consistency" || k == "relay" || k == "pursuit" || k == "streak" ||
         k == "mirror" || k == "pitstop" || k == "clock";
}
bool sess_kind_ok(const std::string &k) { return k == "unlimited" || k == "elimination" || k == "gauntlet" || fun_kind(k); }
int gauntlet_need() { return g_sess.need > 0 ? g_sess.need : std::max(1, static_cast<int>(g_sess.gt.queue.size()) - 1); }
std::string session_json() {
  std::string o = "{\"kind\":" + q(g_sess.kind) + ",\"every_s\":" + num(g_sess.every_s, 0) + ",\"elim_by\":" + q(g_sess.elim_by) +
                  ",\"out_every\":" + std::to_string(g_sess.out_every) + ",\"grace\":" + std::to_string(g_sess.grace) + ",\"max_lap_s\":" + num(g_sess.max_lap_s, 0) +
                  ",\"laps\":" + std::to_string(g_sess.laps) + ",\"time_s\":" + num(g_sess.time_s, 0) + ",\"rounds\":" + std::to_string(g_sess.rounds) +
                  ",\"limit_s\":" + num(g_sess.limit_s, 1) + ",\"step_s\":" + num(g_sess.step_s, 1) + ",\"leader\":" + std::to_string(g_sess.leader) +
                  ",\"need\":" + std::to_string(g_sess.need) + ",\"team\":[";
  for (int i = 0; i <= kMaxSlots; i++) o += (i ? "," : "") + std::to_string(g_sess.team[i]);
  o += "],\"target\":[";
  for (int i = 0; i <= kMaxSlots; i++) o += (i ? "," : "") + num(g_sess.target[i], 2);
  const auto &g = g_sess.gt;
  o += "],\"gauntlet\":{\"races\":" + std::to_string(g.races) + ",\"winner\":" + std::to_string(g.winner) + ",\"need\":" +
       std::to_string(gauntlet_need()) + ",\"queue\":[";
  for (size_t i = 0; i < g.queue.size(); i++) {
    const int s = g.queue[i];
    o += (i ? ",{" : "{") + std::string("\"slot\":") + std::to_string(s) + ",\"run\":" + std::to_string(g.run[s]) + ",\"best\":" +
         std::to_string(g.best[s]) + ",\"wins\":" + std::to_string(g.wins[s]) + "}";
  }
  return o + "]}}";
}
const char *fun_label(const std::string &k) {
  return k == "koth" ? "King of the hill" : k == "target" ? "Target time" : k == "consistency" ? "Consistency" : k == "relay" ? "Team relay"
       : k == "pursuit" ? "Team pursuit" : k == "streak" ? "Streak" : k == "mirror" ? "Mirror"
       : k == "pitstop" ? "Pit stop" : k == "clock" ? "Beat the clock" : k == "gauntlet" ? "Gauntlet" : "";
}
// the gauntlet: the race is the champion and the next challenger only
void gauntlet_pair(std::vector<int> &slots) {
  const auto &q = g_sess.gt.queue;
  if (g_sess.kind == "gauntlet" && !g_heat.on && !g_cas.on && q.size() >= 2 && active(q[0]) && active(q[1])) slots = {q[0], q[1]};
}
// a new gauntlet: the pilots in the slots in order (slot 1 the first champion), no wins yet
void gauntlet_reset() {
  g_sess.gt = Session::Gauntlet{};
  for (int i = 1; i <= kMaxSlots; i++)
    if (active(i)) g_sess.gt.queue.push_back(i);
}

struct RaceRec {
  uint64_t id = 0;              // 0 = no race since the app started
  std::string phase = "none";   // none | racing | review | confirmed | discarded
  lg::Format fmt;               // the heat's format; practice without a heat
  bool has_heat = false;
  lg::Heat heat;
  std::vector<lg::Run> runs;
  std::vector<lg::Outcome> out;
  size_t taken[kMaxSlots + 1] = {};  // gate passes already copied from g_timing
  double start = 0, length_s = 0;    // start (steady s); how long it ran, once ended
  std::string started;               // local date and time of the start tone
  std::string label;                 // a quick race: "Alex v Bea · Race 2"
  int64_t saved_id = 0;
  int64_t reopen_id = 0;  // editing this confirmed race (Save writes over it)
  bool said_finish[kMaxSlots + 1] = {}, said_horn = false;
  bool rh = false;  // timed by RotorHazard (its passes, not the adapters' gate antennas)
  double after_until = 0;  // after the finish: the gate still logged into the race in review until then (steady s)
  double cut_at = 0;       // when to start new recording files (a few seconds after the finish)
  bool recovered = false;  // brought back after the app stopped (a crash, a power cut) during the race or its review
  int round = 1;                  // elimination: the round being flown
  int king = 0;                   // king of the hill: the slot holding the crown (0 none yet)
  double king_emit = 0;           // king of the hill: the last time the standings went out (the crown clock ticks)
  int said_go[kMaxSlots + 1] = {};    // relay: the last leg whose "go!" was said (1-based)
  int said_done[kMaxSlots + 1] = {};  // relay: legs whose end was said
  int said_wait[kMaxSlots + 1] = {};  // relay: the leg before which "wait for your teammate" was said
  bool said_out[kMaxSlots + 1] = {}, said_pit[kMaxSlots + 1] = {};  // elimination, beat the clock: out said; pit stop: the stop said
  bool said_grace = false;        // elimination: "grace laps over" said
  bool off_now[kMaxSlots + 1] = {};      // pit stop: the pilot's video gone now ...
  double off_since[kMaxSlots + 1] = {};  // ... since then (s since the start)
  bool said_pitin[kMaxSlots + 1] = {};   // pit stop: "in the pits" said
  int said_streak[kMaxSlots + 1] = {};  // streak: the run last said
  std::set<int> said_team;        // relay, pursuit: teams announced home (by their first slot)
  std::vector<lg::Run> past;      // unlimited: pilots whose slot another pilot took over (their laps are kept)
  std::vector<lg::Outcome> past_out;
  bool live[kMaxSlots + 1] = {};  // unlimited: the slot's pilot is flying (in the slots) now
} g_rr;
uint64_t g_rr_seq = 0;  // race record numbers
constexpr double kAfterFinishS = 180;  // the gate logged for this long after the finish (rr_after_tick)

// Quad profiles: each pilot from the pilot list keeps their quads' gate timing (Store quads). Put into a slot, or
// another of their quads picked, the quad's saved timing goes onto the slot's gate (and their RotorHazard node).
// Changes to the timing are the slot's until Save puts them into the quad (or + New quad makes a quad of them):
// quad_dirty says there are some, so the pages can say so.
struct QuadProf {
  int64_t pilot = -1;  // whose quad the slot's gate is (-1: not looked at yet)
  int64_t quad = 0;    // their quad flying now (0: none yet)
  std::string name;
  std::string gate;    // its saved gate timing (gate_profile)
  double rh_enter = 0, rh_exit = 0;  // the quad's RotorHazard node levels (0: none saved)
  bool rh_base = false;              // the node's levels when the quad went on (or was saved) are known ...
  double base_enter = 0, base_exit = 0;  // ... and were these
};
QuadProf g_qp[kMaxSlots + 1];
// the slot's gate settings that belong to the quad (not the antenna path, which is the receiver's)
std::string gate_profile(int n) {
  const arx::GateConfig c = g_timing.config(n);
  char b[256];
  const Slot *s = n >= 1 && n <= kMaxSlots ? g_app.slots[n].get() : nullptr;
  // the quad's video system too (HDZero or analog: it is the quad's camera and transmitter)
  std::snprintf(b, sizeof b, "{\"mode\":%d,\"enter_db\":%.1f,\"exit_db\":%.1f,\"rise_db\":%.1f,\"hyst_db\":%.1f,\"min_lap_s\":%.2f,\"smooth_ms\":%.1f,\"gain_db\":%.1f,\"system\":\"%s\"}",
                c.mode, c.enter_db, c.exit_db, c.rise_db, c.hyst_db, c.min_lap_s, c.smooth_ms, c.gain_db,
                s ? kp::kind_name(s->kind) : "analog");
  return b;
}
void rh_apply_quad(int slot);
bool rh_levels_of(int slot, double &enter, double &exit);
// the pilot's quad flying now onto slot n (its gate settings, and its RotorHazard levels on their node), and
// tracked from here
void quad_load(int n, int64_t pid) {
  QuadProf &q = g_qp[n];
  q = QuadProf{};
  q.pilot = pid;
  std::string gate;
  if (pid > 0 && g_store.active_quad(pid, q.quad, q.name, gate, &q.rh_enter, &q.rh_exit) && !gate.empty()) {
    g_timing.config_from_json(n, gate);
    // its video system (a quad saved before HDZero came in: analog)
    set_slot_kind(n, jstr(gate, "system") == "hdzero" ? kp::Kind::Hdz : kp::Kind::Analog);
    KP_LOGI("slot %d: %s's quad \"%s\" gate settings", n, g_app.slots[n] ? g_app.slots[n]->name.c_str() : "?", q.name.c_str());
  }
  q.gate = q.quad ? gate_profile(n) : "";  // (what the slot now has: its saved timing, in the same form)
  rh_apply_quad(n);
  q.rh_base = rh_levels_of(n, q.base_enter, q.base_exit);
}
// the slot's timing now into the pilot's quad (a new quad: `name`, or "Quad N"); with RotorHazard, their node's
// levels too
bool quad_save(int n, bool as_new, const std::string &name) {
  QuadProf &q = g_qp[n];
  if (q.pilot <= 0) return false;
  const std::string g = gate_profile(n);
  if (as_new || !q.quad) {
    if (!g_store.add_quad(q.pilot, name, g)) return false;
  } else if (!g_store.save_quad_gate(q.quad, g)) {
    return false;
  }
  std::string gate;
  g_store.active_quad(q.pilot, q.quad, q.name, gate, &q.rh_enter, &q.rh_exit);
  q.gate = g;
  double e = 0, x = 0;
  if (rh_levels_of(n, e, x) && g_store.save_quad_rh(q.quad, e, x)) q.rh_enter = e, q.rh_exit = x;
  q.rh_base = rh_levels_of(n, q.base_enter, q.base_exit);
  KP_LOGI("slot %d: timing saved to %s's quad \"%s\"", n, g_app.slots[n] ? g_app.slots[n]->name.c_str() : "?", q.name.c_str());
  return true;
}
// timing changed since the quad was put on (or saved): by hand, the gate check's automatic tuning, auto gain
bool quad_dirty(int n) {
  QuadProf &q = g_qp[n];
  if (q.pilot <= 0) return false;
  if (!q.quad) return false;  // nothing saved yet: Save makes their first quad
  if (gate_profile(n) != q.gate) return true;
  double e = 0, x = 0;
  if (!rh_levels_of(n, e, x)) return false;
  if (!q.rh_base) q.rh_base = true, q.base_enter = e, q.base_exit = x;  // (RotorHazard's levels arrived since)
  return std::round(e) != std::round(q.base_enter) || std::round(x) != std::round(q.base_exit);
}
void quad_tick() {
  if (!g_store.is_open() || g_settings.node_mode) return;
  for (int n = 1; n <= kMaxSlots; n++) {
    QuadProf &q = g_qp[n];
    const int64_t pid = active(n) ? g_app.slots[n]->pilot_id : 0;
    if (pid != q.pilot) {  // another pilot in the slot: their quad's timing
      quad_load(n, pid);
      continue;
    }
  }
}
std::string slot_quad_json(int n) {
  if (n < 1 || n > kMaxSlots) return "";
  return ",\"quad\":{\"id\":" + std::to_string(g_qp[n].quad) + ",\"name\":" + q(g_qp[n].name) + ",\"dirty\":" + (quad_dirty(n) ? "true" : "false") + "}";
}
void rh_sync_freqs();
void rh_race_stopped();

std::vector<lg::Channel> all_channels() {
  std::vector<lg::Channel> v;
  for (const auto &c : kp::fpv_channels()) v.push_back({std::string(c.name), c.mhz});
  return v;
}
double channel_mhz(const std::string &name);
// A race's channels: well spaced, or (timing only, "Everyone on one adapter") a set one adapter sees all of
std::vector<std::string> plan_for_race(const std::vector<std::string> &bands, const std::vector<std::string> &preferred) {
  if (g_settings.one_adapter && g_settings.timing_only) {
    const auto v = lg::plan_one_adapter(bands, all_channels(), preferred, timing_span_hz() / 1e6);
    if (!v.empty()) return v;
  }
  return lg::plan_channels(bands, g_settings.bands, all_channels(), preferred);
}
// "Everyone on one adapter" turned on: the pilots in the slots now move onto channels that fit (not during a race,
// not a loaded heat's: its channels are the event's)
void one_adapter_now() {
  if (!g_settings.one_adapter || !g_settings.timing_only || g_heat.on || (g_flow.phase != "idle" && g_flow.phase != "finished")) return;
  std::vector<int> who;
  std::vector<std::string> bands, have;
  for (int i = 1; i <= kMaxSlots; i++) {
    Slot *s = g_app.slots[i].get();
    if (!s || !active(i)) continue;
    int64_t id = s->pilot_id;
    std::string nm, pb, pch;
    if (id > 0 && g_store.is_open()) g_store.pilot_brief(id, nm, pb, pch);
    who.push_back(i), bands.push_back(pb), have.push_back(s->channel);
  }
  const auto plan = lg::plan_one_adapter(bands, all_channels(), have, timing_span_hz() / 1e6);
  if (plan.empty()) return;
  for (size_t k = 0; k < who.size(); k++) {
    Slot &s = *g_app.slots[who[k]];
    if (plan[k] == s.channel || s.kind == kp::Kind::Hdz) continue;
    KP_LOGI("one adapter: pilot %d (%s) moves from %s to %s", who[k], s.name.c_str(), s.channel.c_str(), plan[k].c_str());
    s.mhz = channel_mhz(plan[k]);
    s.channel = plan[k];
    publish_info(who[k]);
  }
  if (g_cas.on)
    for (auto &p : g_cas.pilots)
      if (p.slot >= 1 && p.slot <= kMaxSlots && active(p.slot)) p.channel = g_app.slots[p.slot]->channel;
  save_pilots();
  rh_sync_freqs();
}
lg::Store::Planner planner() {
  return [](const std::vector<std::string> &bands, const std::vector<std::string> &preferred) {
    return plan_for_race(bands, preferred);
  };
}
double channel_mhz(const std::string &name) {
  for (const auto &c : kp::fpv_channels())
    if (name == c.name) return c.mhz;
  return 0;
}
// The local date and time (to the millisecond) of a moment ago_s seconds back: a race's start tone.
std::string local_time_ms(double ago_s) {
#ifndef _WIN32
  const auto at = std::chrono::system_clock::now() -
                  std::chrono::duration_cast<std::chrono::system_clock::duration>(std::chrono::duration<double>(std::max(0.0, ago_s)));
  const std::time_t tt = std::chrono::system_clock::to_time_t(at);
  std::tm lt{};
  localtime_r(&tt, &lt);
  const int ms = static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(at.time_since_epoch()).count() % 1000);
  char b[40];
  std::snprintf(b, sizeof b, "%04d-%02d-%02d %02d:%02d:%02d.%03d", lt.tm_year + 1900, lt.tm_mon + 1, lt.tm_mday, lt.tm_hour,
                lt.tm_min, lt.tm_sec, ms);
  return b;
#else
  FILETIME ft;
  GetSystemTimePreciseAsFileTime(&ft);
  ULARGE_INTEGER u;
  u.LowPart = ft.dwLowDateTime, u.HighPart = ft.dwHighDateTime;
  u.QuadPart -= static_cast<ULONGLONG>(std::max(0.0, ago_s) * 1e7);
  ft.dwLowDateTime = u.LowPart, ft.dwHighDateTime = u.HighPart;
  FILETIME lf;
  SYSTEMTIME t;
  FileTimeToLocalFileTime(&ft, &lf);
  FileTimeToSystemTime(&lf, &t);
  char b[40];
  std::snprintf(b, sizeof b, "%04d-%02d-%02d %02d:%02d:%02d.%03d", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond, t.wMilliseconds);
  return b;
#endif
}

// A pilot into slot n (made if needed) on `mhz`: the slot keeps its adapter and gate settings.
void set_slot_pilot(int n, const std::string &name, int64_t pilot_id, double mhz, const std::string &channel) {
  auto &up = g_app.slots[n];
  if (!up) {
    up = std::make_unique<Slot>();
    up->cfg_seen = g_timing.config_version(n);
    up->mhz = mhz;
  }
  Slot &s = *up;
  g_parked[n] = false;
  s.name = clean_name(name);
  s.pilot_id = pilot_id;
  if (mhz > 0 && mhz != s.mhz) {
    s.mhz = mhz;
    tune_slot(n);
  }
  s.channel = channel_name(s.mhz, channel);
  publish_info(n);
}

bool load_heat(int64_t id, std::string &err);
// a heat's channels changed during a race: retune the slots once it is over (results confirmed or discarded)
void heat_retune_tick() {
  if (!g_heat_retune || !g_heat.on || (g_flow.phase != "idle" && g_flow.phase != "finished")) return;
  g_heat_retune = false;
  std::string err;
  if (load_heat(g_heat.heat.id, err)) KP_LOGI("heat channels changed during the race: slots retuned");
}

bool load_heat(int64_t id, std::string &err) {
  if (g_flow.phase != "idle" && g_flow.phase != "finished") {
    err = g_flow.phase == "results" ? "Confirm or discard the last race first" : "A race is in progress";
    return false;
  }
  lg::Heat h;
  if (!g_store.heat(id, h)) {
    err = "No such heat";
    return false;
  }
  if (h.pilots.empty()) {
    err = "The heat has no pilots";
    return false;
  }
  std::set<int> want;
  for (const auto &p : h.pilots) want.insert(p.slot);
  for (const auto &p : h.pilots) {
    double mhz = channel_mhz(p.channel);
    if (mhz <= 0) mhz = g_app.slots[p.slot] ? g_app.slots[p.slot]->mhz : 5658;
    set_slot_pilot(p.slot, p.name, p.pilot_id, mhz, p.channel);
  }
  for (int i = 1; i <= kMaxSlots; i++)
    if (active(i) && !want.count(i)) park(i, false);  // kept warm for a bigger heat; gate settings kept
  save_pilots();
  assign_adapters();
  g_heat.on = true;
  g_heat.heat = h;
  g_cas.on = false;  // a heat ends any quick race session
  g_sess.kind.clear();
  rh_sync_freqs();
  KP_LOGI("heat loaded: %s, %s (%zu pilots)", h.event_name.c_str(), h.label.c_str(), h.pilots.size());
  emit("heat");
  return true;
}

bool pilot_from_list(int64_t id, std::string &name, std::string &channel) {
  std::string bands;
  return g_store.is_open() && g_store.pilot_brief(id, name, bands, channel);
}

void elim_rank();
void rr_score() {
  // king of the hill: the crown time counts to now while the race runs; beat the clock: out when not back in time
  // (after the race: to when it ended)
  const double now = g_rr.phase == "racing" ? arx::now_s() - g_rr.start : g_rr.fmt.mode == lg::Mode::clock && g_rr.length_s > 0 ? g_rr.length_s : 1e18;
  g_rr.out = lg::score(g_rr.fmt, g_rr.runs, now);
  if (g_rr.fmt.mode == lg::Mode::elimination && g_rr.fmt.every_s > 0) elim_rank();  // (by laps: lg::score ranks it)
  g_rr.past_out = lg::score(g_rr.fmt, g_rr.past);
}
// Elimination: the laps that ended in round k (1-based), i.e. in ((k-1) * every_s, k * every_s]; last: when the
// latest of them ended (unchanged when none)
// Rounds count from the end of the grace laps (elim_t0; before then: round 1 has not begun).
double elim_t0() { return lg::grace_t0(g_rr.fmt, g_rr.runs, g_rr.out); }
int elim_laps(const lg::Outcome &o, int k, double *last = nullptr) {
  const double t0 = elim_t0();
  if (t0 < 0) return 0;
  const double a = t0 + (k - 1) * g_rr.fmt.every_s, b = t0 + k * g_rr.fmt.every_s;
  int n = 0;
  for (double t : o.lap_at)
    if (t > a && t <= b) {
      n++;
      if (last) *last = t;
    }
  return n;
}
// positions: those still in by laps this round (equal: who got there first), then the eliminated (the latest out
// first), then DNF / DNS / DQ
void elim_rank() {
  const size_t N = g_rr.runs.size();
  std::vector<double> last(N, 1e18);
  for (size_t i = 0; i < N; i++) {
    const lg::Run &r = g_rr.runs[i];
    g_rr.out[i].round_laps = elim_laps(g_rr.out[i], r.out_round ? r.out_round : g_rr.round, &last[i]);
  }
  auto grp = [&](size_t i) {
    const lg::Run &r = g_rr.runs[i];
    return r.status == "dq" ? 4 : r.status == "dns" ? 3 : r.status == "dnf" ? 2 : r.out_round ? 1 : 0;
  };
  std::vector<size_t> ord(N);
  for (size_t i = 0; i < N; i++) ord[i] = i;
  std::stable_sort(ord.begin(), ord.end(), [&](size_t a, size_t b) {
    const int ga = grp(a), gb = grp(b);
    if (ga != gb) return ga < gb;
    if (ga == 1 && g_rr.runs[a].out_round != g_rr.runs[b].out_round) return g_rr.runs[a].out_round > g_rr.runs[b].out_round;
    if (g_rr.out[a].round_laps != g_rr.out[b].round_laps) return g_rr.out[a].round_laps > g_rr.out[b].round_laps;
    if (last[a] != last[b]) return last[a] < last[b];
    return g_rr.out[a].laps > g_rr.out[b].laps;
  });
  for (size_t k = 0; k < N; k++) g_rr.out[ord[k]].position = static_cast<int>(k) + 1;
}
lg::Run *rr_run(int slot) {
  for (auto &r : g_rr.runs)
    if (r.slot == slot) return &r;
  return nullptr;
}
void rr_add_pass(lg::Run &r, const lg::Pass &p) {
  const auto at = std::upper_bound(r.passes.begin(), r.passes.end(), p.t, [](double t, const lg::Pass &x) { return t < x.t; });
  r.passes.insert(at, p);
}
// copy new gate passes from the timing; true if there were any
bool rr_pull() {
  if (g_rr.rh) return false;  // RotorHazard's passes arrive through rh_poll
  bool any = false;
  for (auto &r : g_rr.runs) {
    if (g_rr.fmt.mode == lg::Mode::unlimited && !g_rr.live[r.slot]) continue;  // left the slots (unl_sync)
    const auto v = g_timing.race_passes(r.slot);
    for (size_t k = g_rr.taken[r.slot]; k < v.size(); k++) {
      lg::Pass p;
      p.t = v[k].t;
      if (v[k].early) {  // inside the minimum lap time: logged, not a lap ...
        p.early = true;
        // ... unless nothing counts before it (the last pass was in staging, before the tone): then it is the holeshot
        p.removed = std::any_of(r.passes.begin(), r.passes.end(), [](const lg::Pass &x) { return !x.removed; });
      }
      rr_add_pass(r, p);
      any = true;
    }
    g_rr.taken[r.slot] = v.size();
  }
  return any;
}

void rr_begin() {
  g_rr = RaceRec{};
  g_rr.id = ++g_rr_seq;
  g_rr.phase = "racing";
  g_rr.has_heat = g_heat.on;
  if (g_heat.on) {
    g_rr.heat = g_heat.heat;
    g_rr.fmt = g_heat.heat.format;
  } else if (g_cas.on) {  // a quick race session
    g_rr.fmt = g_cas.fmt;
    g_rr.label = casual_label();
  } else if (g_sess.kind == "elimination") {
    g_rr.fmt.mode = lg::Mode::elimination;
    const bool by_laps = g_sess.elim_by == "laps";
    g_rr.fmt.every_s = by_laps ? 0 : g_sess.every_s;
    g_rr.fmt.time_s = g_rr.fmt.every_s;
    g_rr.fmt.laps = by_laps ? g_sess.out_every : 1;
    g_rr.fmt.grace = g_sess.grace;
    g_rr.label = "Elimination";
  } else if (g_sess.kind == "unlimited") {
    g_rr.fmt.mode = lg::Mode::unlimited;
    g_rr.fmt.max_lap_s = g_sess.max_lap_s;
    g_rr.fmt.time_s = 0;
    g_rr.label = "Unlimited";
  } else if (fun_kind(g_sess.kind)) {
    g_rr.fmt.mode = lg::mode_from(g_sess.kind);
    g_rr.fmt.laps = g_sess.laps;
    g_rr.fmt.time_s = g_sess.kind == "koth" || g_sess.kind == "streak" ? g_sess.time_s : 0;
    g_rr.fmt.rounds = g_sess.kind == "relay" ? g_sess.rounds : 1;
    g_rr.fmt.limit_s = g_sess.kind == "streak" || g_sess.kind == "pitstop" || g_sess.kind == "clock" ? g_sess.limit_s : 0;
    g_rr.fmt.step_s = g_sess.step_s;
    g_rr.label = fun_label(g_sess.kind);
  } else if (g_sess.kind == "gauntlet") {  // this race of the series: the champion and the challenger (flow_start)
    g_rr.fmt.mode = lg::Mode::laps;
    g_rr.fmt.laps = g_sess.laps;
    g_rr.label = "Gauntlet";
    if (g_flow.slots.size() == 2 && g_app.slots[g_flow.slots[0]] && g_app.slots[g_flow.slots[1]])
      g_rr.label += " · " + g_app.slots[g_flow.slots[0]]->name + " v " + g_app.slots[g_flow.slots[1]]->name;
  } else {  // no heat loaded: the quick race format (Settings)
    g_rr.fmt.mode = lg::mode_from(g_settings.quick_mode);
    g_rr.fmt.laps = g_settings.quick_laps;
    g_rr.fmt.time_s = g_settings.quick_time;
    if (g_rr.fmt.mode == lg::Mode::laps && g_settings.quick_cap) g_rr.fmt.cap_s = g_settings.quick_time;
  }
  g_rr.start = g_timing.race_start_s();
  g_rr.started = local_time_ms(arx::now_s() - g_rr.start);  // the tone, to the ms (Replay lines footage up with it)
  g_rr.rh = rh_active();
  for (int n : g_flow.slots) {
    const Slot *s = g_app.slots[n].get();
    if (!s) continue;
    lg::Run r;
    r.slot = n;
    r.pilot_id = s->pilot_id;
    r.name = s->name;
    r.channel = s->ch();
    if (lg::team_mode(g_rr.fmt.mode)) r.team = g_sess.team[n];
    // pit stop: the stop is the pilot's video going (battery out), when an adapter receives it
    if (g_rr.fmt.mode == lg::Mode::pitstop) r.watched = !g_settings.timing_only && !ext_video(n) && s->rx.radio != nullptr;
    if (g_rr.fmt.mode == lg::Mode::mirror && n == g_sess.leader) r.team = -1;  // the leader
    if (g_rr.fmt.mode == lg::Mode::target) r.target_s = g_sess.target[n];
    g_rr.runs.push_back(r);
    g_rr.live[n] = true;
  }
  rr_score();
  emit("result");
}

// Unlimited: the runs follow the slots while it runs. A pilot added gets a run (their first pass starts their
// laps); a pilot who leaves keeps their laps; a slot taken over by another pilot keeps the old pilot's (past).
bool unlimited_session() { return g_sess.kind == "unlimited" && !g_heat.on && !g_cas.on; }
void unl_sync() {
  if (g_rr.fmt.mode != lg::Mode::unlimited || g_rr.phase != "racing") return;
  bool changed = false;
  std::vector<int> act;
  for (int i = 1; i <= kMaxSlots; i++)
    if (active(i)) act.push_back(i);
  g_flow.slots = act;
  for (int i = 1; i <= kMaxSlots; i++) {
    if (!active(i)) {
      if (g_rr.live[i]) {
        changed = true;
        KP_LOGI("unlimited: pilot %d left", i);
      }
      g_rr.live[i] = false;
      continue;
    }
    const Slot *s = g_app.slots[i].get();
    lg::Run *r = rr_run(i);
    if (r && (s->pilot_id > 0 ? r->pilot_id != s->pilot_id : r->pilot_id > 0 || r->name != s->name)) {  // another pilot
      g_rr.past.push_back(*r);
      g_rr.runs.erase(g_rr.runs.begin() + (r - g_rr.runs.data()));
      r = nullptr;
    }
    if (!g_rr.live[i]) {  // (re)joined: passes from before now are not theirs
      g_rr.taken[i] = g_timing.race_passes(i).size();
      g_rr.live[i] = true;
      changed = true;
    }
    if (r) {
      r->channel = s->ch();
      continue;
    }
    lg::Run nr;
    nr.slot = i;
    nr.pilot_id = s->pilot_id;
    nr.name = s->name;
    nr.channel = s->ch();
    g_rr.runs.push_back(nr);
    g_flow.said_laps[i] = 0;
    g_rr.said_finish[i] = false;
    changed = true;
    KP_LOGI("unlimited: %s joined (pilot %d)", s->name.c_str(), i);
  }
  if (changed) {
    std::sort(g_rr.runs.begin(), g_rr.runs.end(), [](const lg::Run &a, const lg::Run &b) { return a.slot < b.slot; });
    rr_score();
    emit("result");
  }
}

// Unlimited: no checks, no countdown, no tone: timing runs from now and every lap is called out.
void unlimited_start() {
  if (g_timing.race_running()) g_timing.race_stop();
  g_flow = Flow{};
  for (int i = 1; i <= kMaxSlots; i++)
    if (active(i)) g_flow.slots.push_back(i);
  rh_race_staged(arx::now_s() + 0.3);  // RotorHazard (laps mode) runs a race alongside
  g_timing.race_start();
  flow_set("racing");
  rr_begin();
  g_voice.clear();
  g_voice.say("Unlimited flying. Lap times on.");
  KP_LOGI("unlimited: started (%zu pilots)", g_flow.slots.size());
}

// Elimination: the end of a round. The buzzer, then the pilot with the fewest laps in it is out (equal: the one
// who finished their last lap latest; no lap at all is worst). One pilot left: they win and the race ends.
std::vector<size_t> elim_in() {
  std::vector<size_t> in;
  for (size_t i = 0; i < g_rr.runs.size(); i++)
    if (g_rr.runs[i].status == "ok" && !g_rr.runs[i].out_round) in.push_back(i);
  return in;
}
// who goes out at the end of round k (in: those still in, 2 or more); wl: their laps in it
size_t elim_worst(int k, const std::vector<size_t> &in, int &wl) {
  size_t worst = in[0];
  int wtot = 1 << 30;
  double wt = -1;
  wl = 1 << 30;
  for (size_t i : in) {
    double last = 1e18;  // no lap this round: the worst
    const int l = elim_laps(g_rr.out[i], k, &last);
    if (l < wl || (l == wl && (last > wt || (last == wt && g_rr.out[i].laps < wtot)))) worst = i, wl = l, wt = last, wtot = g_rr.out[i].laps;
  }
  return worst;
}
// A saved elimination race back in review: the round being shown is the last one flown. Races saved before
// 0.9.3.04 kept no out_round: the eliminations are worked out again from the laps, round by round, as the race
// made them (up to the round holding the last gate pass).
void elim_restore() {
  if (g_rr.fmt.mode != lg::Mode::elimination || g_rr.fmt.every_s <= 0) return;
  bool saved = false;
  for (const auto &r : g_rr.runs) saved = saved || r.out_round > 0;
  if (!saved) {
    rr_score();  // lap_at for elim_laps
    const double t0 = elim_t0();
    const int rounds = t0 < 0 ? 0 : std::max(1, static_cast<int>(std::ceil((g_rr.length_s - t0) / g_rr.fmt.every_s - 1e-9)));
    for (int k = 1; k <= rounds && k <= 200; k++) {
      const auto in = elim_in();
      if (in.size() < 2) break;
      int wl = 0;
      g_rr.runs[elim_worst(k, in, wl)].out_round = k;
    }
  }
  int last = 1;
  for (const auto &r : g_rr.runs) last = std::max(last, r.out_round);
  g_rr.round = last;
}
// the buzzer, then who is out and how many are left ("Alex, you are eliminated. 3 pilots left.")
void elim_say_out(const std::string &name, int left) {
  g_voice.tone(600, 900);
  g_voice.say(name + ", you are eliminated." + (left > 1 ? " " + std::to_string(left) + " pilots left." : std::string()));
}
void elim_step() {
  const int k = g_rr.round;
  const std::vector<size_t> in = elim_in();
  if (in.size() >= 2) {
    int wl = 0;
    const size_t worst = elim_worst(k, in, wl);
    g_rr.runs[worst].out_round = k;
    g_rr.said_out[g_rr.runs[worst].slot] = true;
    g_voice.clear();
    elim_say_out(g_rr.runs[worst].name, static_cast<int>(in.size()) - 1);
    KP_LOGI("elimination: round %d, %s out (%d laps this round)", k, g_rr.runs[worst].name.c_str(), wl);
  }
  if (in.size() <= 2) {  // one pilot left (or nobody to race): the result (the last round stays the round shown)
    rr_score();
    rr_end(true);
    return;
  }
  g_rr.round++;
  rr_score();
  emit("result");
}

std::string team_label(const lg::Run &r);
void rr_end(bool announce) {
  if (g_rr.phase != "racing") return;
  // The gate keeps logging after the finish (rr_after_tick): with nobody at race control a false lap (a double
  // count) can finish a pilot early and end the race while they are still flying; their real laps after it are
  // kept, not counted, and count once the false one is voided in review. RotorHazard stops with the race.
  if (g_rr.rh) {
    g_timing.race_stop();
    rh_race_stopped();
  } else {
    g_rr.after_until = arx::now_s() + kAfterFinishS;
  }
  g_rr.cut_at = arx::now_s() + 3;  // @league-line
  rr_pull();
  g_rr.length_s = arx::now_s() - g_rr.start;
  g_rr.phase = "review";
  rr_score();
  flow_set("results");
  g_voice.clear();
  std::string say = g_rr.fmt.mode == lg::Mode::unlimited ? "Unlimited flying stopped." : "Race finished.";
  if (g_rr.fmt.mode == lg::Mode::laps && g_rr.fmt.cap_s > 0 && g_rr.length_s >= g_rr.fmt.cap_s) {  // stopped by the time limit
    if (announce) g_voice.tone(800, 600);
    say = "Time. " + say;
  }
  if (lg::team_mode(g_rr.fmt.mode)) {  // the winning team, once
    for (size_t i = 0; i < g_rr.runs.size(); i++)
      if (g_rr.out[i].position == 1 && g_rr.out[i].team_laps > 0) {
        say += " " + team_label(g_rr.runs[i]) + " wins.";
        break;
      }
  } else if (g_rr.fmt.mode != lg::Mode::practice && g_rr.fmt.mode != lg::Mode::unlimited) {
    for (size_t i = 0; i < g_rr.runs.size(); i++)
      if (g_rr.out[i].position == 1 && g_rr.runs[i].status == "ok" && g_rr.out[i].laps > 0) say += " " + g_rr.runs[i].name + " wins.";
  }
  if (announce) g_voice.say(say);
  KP_LOGI("race %llu: ended after %.1f s, in review", static_cast<unsigned long long>(g_rr.id), g_rr.length_s);
  emit("result");
}

// After the finish: gate passes still copied into the race in review (not counted unless a pass before them is
// voided) until it is confirmed or discarded, a new race starts, or kAfterFinishS is up. A few seconds after the
// finish every slot's recording goes on in a new file, so the race's footage is in finished (indexed) files and
// the Replay page and OBS find any moment of it at once.
void rr_after_tick() {
  const double now = arx::now_s();
  if (g_rr.cut_at > 0 && now >= g_rr.cut_at) {  // @league-line
    g_rr.cut_at = 0;  // @league-line
    g_dvr.cut();  // @league-line
  }  // @league-line
  if (g_rr.after_until <= 0) return;
  if (g_rr.phase != "review" || now >= g_rr.after_until || !g_timing.race_running()) {
    g_rr.after_until = 0;
    if (g_flow.phase != "racing" && g_flow.phase != "countdown" && g_timing.race_running()) g_timing.race_stop();
    return;
  }
  if (rr_pull()) {
    rr_score();
    emit("result");
  }
}

std::string secs_say(double v, int prec) {
  char b[32];
  std::snprintf(b, sizeof b, "%.*f", prec, v);
  return b;
}
// a team as the voice and the pages name it: "Team A", or the pilot's name for a pilot without a team
std::string team_label(const lg::Run &r) { return r.team > 0 ? lg::team_name(r.team) : r.name; }

// The fun modes' voice (every 50 ms while racing): what each lap means in that mode
void fun_callouts() {
  const lg::Format &f = g_rr.fmt;
  if (!fun_kind(lg::mode_name(f.mode))) return;
  bool crowned = false;
  if (f.mode == lg::Mode::koth) {  // a new king, with the lap that took the crown
    int king = 0;
    for (size_t i = 0; i < g_rr.runs.size(); i++)
      if (g_rr.out[i].king) king = g_rr.runs[i].slot;
    if (king && king != g_rr.king)
      for (size_t i = 0; i < g_rr.runs.size(); i++)
        if (g_rr.runs[i].slot == king) {
          g_voice.say(g_rr.runs[i].name + (g_rr.king ? " takes the crown, " : " is king, ") + secs_say(g_rr.out[i].best_s, 2) + ".");
          crowned = true;
        }
    g_rr.king = king;
  }
  std::set<int> leg_said;  // relay: slots whose leg end was said now (their last lap is not called as well)
  if (f.mode == lg::Mode::relay) {
    // every leg finished first ("Alex done."), then the handovers ("Cleo, go!"), so they come out in that order
    for (size_t i = 0; i < g_rr.runs.size(); i++) {
      const lg::Run &r = g_rr.runs[i];
      const lg::Outcome &o = g_rr.out[i];
      if (r.status != "ok" || o.legs_done <= g_rr.said_done[r.slot]) continue;
      g_rr.said_done[r.slot] = o.legs_done;
      leg_said.insert(r.slot);
      if (!o.team_done) g_voice.say(r.name + " done.");  // (the last leg: "Team A home" says it)
    }
    for (size_t i = 0; i < g_rr.runs.size(); i++) {
      const lg::Run &r = g_rr.runs[i];
      const lg::Outcome &o = g_rr.out[i];
      const int n = r.slot, leg = o.legs_done + 1;  // the pilot's leg flying now
      if (r.status != "ok") continue;
      if (o.leg == 1 && o.from_s > 0 && leg > g_rr.said_go[n]) {  // the handover
        g_rr.said_go[n] = leg;
        g_voice.say(r.name + ", go!" + (f.rounds > 1 ? " Round " + std::to_string(leg) + "." : std::string()));
      } else if (o.leg == 0 && g_rr.said_wait[n] < leg) {
        // through the gate while waiting for a teammate (after their own last leg): that pass does not count
        const double after = o.legs_done ? o.finish_s > 0 ? o.finish_s : o.total_s : 0;
        for (size_t k = 0; k < r.passes.size(); k++)
          if (!r.passes[k].removed && r.passes[k].t > std::max(0.0, after) && !(k < o.counted.size() && o.counted[k])) {
            g_rr.said_wait[n] = leg;
            g_voice.say(r.name + ", wait for your teammate.");
            break;
          }
      }
    }
  }
  for (size_t i = 0; i < g_rr.runs.size(); i++) {
    const lg::Run &r = g_rr.runs[i];
    const lg::Outcome &o = g_rr.out[i];
    const int n = r.slot;
    // the lap is covered by something said here already (target, consistency: the last lap's "finished" line;
    // relay: "Alex done")
    bool quiet = (o.finished && !g_rr.said_finish[n] && (f.mode == lg::Mode::target || f.mode == lg::Mode::consistency)) || leg_said.count(n);
    // miss and out, beat the clock: out (said once; their laps are not called any more)
    if (f.mode == lg::Mode::clock && o.out_lap && !g_rr.said_out[n] && r.status == "ok") {
      g_rr.said_out[n] = true;
      g_voice.say(r.name + ", too slow. You're out.");
      quiet = true;
    }
    if (f.mode == lg::Mode::clock && g_rr.said_out[n]) quiet = true;
    // pit stop: the stop, once it is seen (the lap after the landing)
    if (f.mode == lg::Mode::pitstop && o.pit_lap && !g_rr.said_pit[n] && r.status == "ok") {
      g_rr.said_pit[n] = true;
      g_voice.say(r.name + ", pit stop, " + secs_say(o.stop_s, 1) +
                  (o.stop_pen_s > 0 ? ". Too long, plus " + secs_say(o.stop_pen_s, 1) + "." : std::string(".")));
      if (o.pit_lap == o.laps) quiet = true;
    }
    if (o.laps > g_flow.said_laps[n]) {
      g_flow.said_laps[n] = o.laps;
      emit("pass", ",\"slot\":" + std::to_string(n) + ",\"laps\":" + std::to_string(o.laps));
      if (quiet || r.status != "ok") continue;
      if (f.mode == lg::Mode::target && r.target_s > 0) {  // how far off the called time, every lap
        const double d = o.last_s - r.target_s;
        g_voice.say(r.name + (std::fabs(d) < 0.05 ? ", on target." : (d > 0 ? ", plus " : ", minus ") + secs_say(std::fabs(d), 1) + "."));
      } else if (f.mode == lg::Mode::consistency) {
        g_voice.say(r.name + ", " + secs_say(o.last_s, 1) + (o.laps > 1 ? ", spread " + secs_say(o.score_s, 1) : std::string()) + ".");
      } else if (f.mode == lg::Mode::streak) {  // the run of laps under the limit, or the end of it
        const int was = g_rr.said_streak[n];
        g_rr.said_streak[n] = o.streak_now;
        if (o.streak_now >= 2) g_voice.say(r.name + ", " + std::to_string(o.streak_now) + " in a row.");
        else if (o.streak_now == 0 && was >= 2) g_voice.say(r.name + ", streak over at " + std::to_string(was) + ".");
        else g_voice.say(r.name + ", " + secs_say(o.last_s, 1) + ".");
      } else if (f.mode == lg::Mode::clock) {  // the lap, and the next limit
        g_voice.say(r.name + ", " + secs_say(o.last_s, 1) + ". Next under " + secs_say(o.limit_next, o.limit_next == std::floor(o.limit_next) ? 0 : 1) + ".");
      } else if (f.mode == lg::Mode::mirror) {  // the leader's lap; the others: against the leader's lap of the same number
        double lead = 0;
        for (size_t j = 0; j < g_rr.runs.size(); j++)
          if (g_rr.out[j].leader && g_rr.out[j].lap_times.size() >= static_cast<size_t>(o.laps)) lead = g_rr.out[j].lap_times[static_cast<size_t>(o.laps - 1)];
        if (o.leader) g_voice.say("Leader, " + secs_say(o.last_s, 1) + ".");
        else if (lead > 0) g_voice.say(r.name + ", off by " + secs_say(std::fabs(o.last_s - lead), 1) + ".");
        else g_voice.say(r.name + ", " + secs_say(o.last_s, 1) + ".");
      } else if (g_settings.call_laps && !(crowned && o.king)) {
        g_voice.say(r.name + ", lap " + std::to_string(o.laps) + ", " + secs_say(o.last_s, 1) + ".");
      }
    }
    if (o.finished && !g_rr.said_finish[n] && f.mode == lg::Mode::pitstop && r.status == "ok") {
      g_rr.said_finish[n] = true;
      g_voice.say(r.name + (o.pit_lap ? " finished, position " + std::to_string(o.position) + "." : std::string(" finished, but no pit stop.")));
    }
    if (o.finished && !g_rr.said_finish[n] && (f.mode == lg::Mode::target || f.mode == lg::Mode::consistency)) {
      g_rr.said_finish[n] = true;
      const bool tgt = f.mode == lg::Mode::target;
      if (!tgt || r.target_s > 0)
        g_voice.say(r.name + " finished, " + (tgt ? "off by " : "spread ") + secs_say(o.score_s, 2) + (tgt ? " on average." : "."));
    }
  }
  if (lg::team_mode(f.mode))  // a team home
    for (size_t i = 0; i < g_rr.runs.size(); i++) {
      const lg::Run &r = g_rr.runs[i];
      const int key = r.team > 0 ? r.team : 1000 + r.slot;
      if (!g_rr.out[i].team_done || g_rr.said_team.count(key)) continue;
      g_rr.said_team.insert(key);
      g_voice.say(team_label(r) + " home, " + secs_say(g_rr.out[i].team_s, 1) + ", position " + std::to_string(g_rr.out[i].position) + ".");
    }
}

// Pit stop: each watched pilot's video. Gone and back again is a gap in Run::off (lg::score decides whether it
// is the stop: long enough, soon after a gate pass). Gone for kPitOffMinS soon after a pass: "in the pits".
void pit_watch(double t) {
  bool changed = false;
  for (size_t i = 0; i < g_rr.runs.size() && i < g_rr.out.size(); i++) {
    lg::Run &r = g_rr.runs[i];
    const int n = r.slot;
    if (!r.watched || r.status != "ok") continue;
    const bool ok = video_ok(n);
    if (!ok && !g_rr.off_now[n]) {
      g_rr.off_now[n] = true, g_rr.off_since[n] = t;
    } else if (ok && g_rr.off_now[n]) {
      g_rr.off_now[n] = false;
      if (t - g_rr.off_since[n] >= 1) {  // (a flicker is not worth keeping)
        r.off.emplace_back(g_rr.off_since[n], t);
        changed = true;
        KP_LOGI("pit stop: %s's video was gone %.1f s (from %.1f s)", r.name.c_str(), t - g_rr.off_since[n], g_rr.off_since[n]);
      }
    }
    const lg::Outcome &o = g_rr.out[i];
    if (g_rr.off_now[n] && !o.pit_lap && !g_rr.said_pitin[n] && t - g_rr.off_since[n] >= lg::kPitOffMinS && o.holeshot_s > 0) {
      const double gate = o.lap_at.empty() ? o.holeshot_s : o.lap_at.back();
      if (g_rr.off_since[n] - gate <= lg::kPitNearGateS && o.laps < g_rr.fmt.laps) {
        g_rr.said_pitin[n] = true;
        g_voice.say(r.name + ", in the pits.");
        emit("result");
      }
    }
  }
  if (changed) {
    rr_score();
    emit("result");
  }
}

// Every 50 ms while racing: new passes, lap callouts, the horn, the finish.
void rr_tick() {
  if (g_rr.phase != "racing") return;
  if (rr_pull()) {
    rr_score();
    emit("result");
  }
  const double t = arx::now_s() - g_rr.start;
  const lg::Format &f = g_rr.fmt;
  if ((f.mode == lg::Mode::timed || f.mode == lg::Mode::best3) && t >= f.time_s && !g_rr.said_horn) {
    g_rr.said_horn = true;
    g_voice.tone(800, 600);
    g_voice.say("Time. Finish your lap.");
  }
  if (f.mode == lg::Mode::elimination) {
    const double t0 = elim_t0();
    if (f.grace > 0 && t0 >= 0 && !g_rr.said_grace) {  // the grace laps are over
      g_rr.said_grace = true;
      g_voice.say("Grace laps over. Eliminations start now.");
    }
    if (f.every_s > 0 && t0 >= 0 && t >= t0 + g_rr.round * f.every_s) {
      elim_step();
      if (g_rr.phase != "racing") return;
    }
    if (f.every_s <= 0) {  // by laps: the last to complete the lap is out
      int left = 0;
      for (size_t i = 0; i < g_rr.runs.size(); i++) left += g_rr.runs[i].status == "ok" && !g_rr.out[i].out_lap;
      for (size_t i = 0; i < g_rr.runs.size(); i++) {
        const lg::Run &r = g_rr.runs[i];
        if (r.status != "ok" || !g_rr.out[i].out_lap || g_rr.said_out[r.slot]) continue;
        g_rr.said_out[r.slot] = true;
        g_flow.said_laps[r.slot] = std::max(g_flow.said_laps[r.slot], g_rr.out[i].laps);  // (their last lap is not called as well)
        emit("pass", ",\"slot\":" + std::to_string(r.slot) + ",\"laps\":" + std::to_string(g_rr.out[i].laps));
        elim_say_out(r.name, left);
      }
    }
  }
  if (f.mode == lg::Mode::clock) {  // beat the clock: out when not back in time, without waiting for a pass
    int in0 = 0, in1 = 0;
    for (const auto &o : g_rr.out) in0 += o.out_lap == 0;
    rr_score();
    for (const auto &o : g_rr.out) in1 += o.out_lap == 0;
    if (in1 != in0) emit("result");
  }
  if (f.mode == lg::Mode::koth || f.mode == lg::Mode::streak) {  // the clock runs: fresh standings every second, then the horn
    if (t - g_rr.king_emit >= 1) {
      g_rr.king_emit = t;
      rr_score();
      emit("result");
    }
    if (!g_rr.said_horn && f.time_s - t <= 10 && f.time_s - t > 9) {
      g_rr.said_horn = true;
      g_voice.say("Ten seconds.");
    }
  }
  if (f.mode == lg::Mode::pitstop) pit_watch(t);
  fun_callouts();
  for (size_t i = 0; i < g_rr.runs.size(); i++) {
    if (fun_kind(lg::mode_name(f.mode))) break;  // (fun_callouts said what there is to say)
    const lg::Run &r = g_rr.runs[i];
    const lg::Outcome &o = g_rr.out[i];
    const int n = r.slot;
    if (o.laps <= g_flow.said_laps[n] && !(o.finished && !g_rr.said_finish[n])) continue;
    const bool lap = o.laps > g_flow.said_laps[n];
    g_flow.said_laps[n] = std::max(g_flow.said_laps[n], o.laps);
    if (lap) emit("pass", ",\"slot\":" + std::to_string(n) + ",\"laps\":" + std::to_string(o.laps));
    if (o.finished && !g_rr.said_finish[n]) {
      g_rr.said_finish[n] = true;
      g_voice.say(r.name + " finished, position " + std::to_string(o.position) + ".");
    } else if (lap && f.mode == lg::Mode::unlimited && o.last_s > 0) {  // every lap, with its time
      char b[32];
      std::snprintf(b, sizeof b, "%.2f", o.last_s);
      g_voice.say(r.name + (o.laps > 1 && o.last_s <= o.best_s ? ", best lap, " : ", ") + b + ".");
    } else if (lap && f.mode == lg::Mode::elimination) {
      if (!r.out_round && !o.out_lap && g_settings.call_laps) {  // out already: no more callouts
        char b[32];
        std::snprintf(b, sizeof b, "%.1f", o.last_s);
        g_voice.say(r.name + ", lap " + std::to_string(f.every_s > 0 ? o.round_laps : o.laps) + ", " + b + ".");
      }
    } else if (lap && g_cas.on && g_cas.mode == "solo" && !g_rr.has_heat && !g_cas.pilots.empty() &&
               g_cas.pilots[0].slot == n && o.last_s > 0 && g_cas.pilots[0].pb > 0 && o.last_s < g_cas.pilots[0].pb) {
      char b[32];
      std::snprintf(b, sizeof b, "%.2f", o.last_s);
      g_voice.say(std::string("New personal best lap, ") + b + ".");
      g_cas.pilots[0].pb = o.last_s;
      emit("casual");
    } else if (lap && g_settings.call_laps) {
      char b[32];
      std::snprintf(b, sizeof b, "%.1f", o.last_s);
      g_voice.say(r.name + ", lap " + std::to_string(o.laps) + ", " + b + ".");
    }
  }
  if (lg::over(f, g_rr.runs, g_rr.out, t)) rr_end(true);
}

bool rr_confirm(std::string &err) {
  if (g_rr.phase != "review") {
    err = "There is no race result to confirm";
    return false;
  }
  if (!g_store.is_open()) {  // never "confirmed" with nowhere to keep it
    err = "The league database is not open, so the result cannot be saved: " + (g_store_error.empty() ? std::string("see the Log") : g_store_error);
    return false;
  }
  rr_score();
  if (g_store.is_open() && g_rr.reopen_id) {
    if (!g_store.update_race(g_rr.reopen_id, g_rr.has_heat ? &g_rr.heat : nullptr, g_rr.runs, g_rr.out)) {
      err = "Could not save the changes: " + g_store.last_error();
      return false;
    }
    g_rr.saved_id = g_rr.reopen_id;
  } else if (g_store.is_open() && !g_rr.past.empty()) {
    // unlimited: the pilots whose slot was taken over too (each saved result needs its own slot number)
    std::vector<lg::Run> all = g_rr.runs;
    std::set<int> used;
    for (const auto &r : all) used.insert(r.slot);
    for (lg::Run r : g_rr.past) {
      while (used.count(r.slot)) r.slot++;
      used.insert(r.slot);
      all.push_back(r);
    }
    g_rr.saved_id = g_store.save_race(nullptr, g_rr.fmt, g_rr.started, all, lg::score(g_rr.fmt, all));
    if (!g_rr.saved_id) {
      err = "Could not save the result: " + g_store.last_error();
      return false;
    }
  } else if (g_store.is_open()) {
    g_rr.saved_id = g_store.save_race(g_rr.has_heat ? &g_rr.heat : nullptr, g_rr.fmt, g_rr.started, g_rr.runs, g_rr.out);
    if (!g_rr.saved_id) {
      err = "Could not save the result: " + g_store.last_error();
      return false;
    }
  }
  if (g_store.is_open() && g_rr.has_heat) {
    g_store.resolve(g_rr.heat.event_id, planner());
    // the loaded heat may have changed (chase the ace: the final goes on)
    if (g_heat.on) g_store.heat(g_heat.heat.id, g_heat.heat);
  }
  g_rr.phase = "confirmed";
  flow_set("finished");
  g_voice.say(g_rr.reopen_id ? "Result updated." : "Results confirmed.");
  // race control: straight on to the event's next heat (a heat still to fly again, like a chase-the-ace final,
  // stays loaded; editing an old result changes nothing)
  if (g_store.is_open() && g_rr.has_heat && !g_rr.reopen_id && g_heat.on && g_heat.heat.id == g_rr.heat.id) {
    if (const int64_t next = g_store.next_heat(g_rr.heat.event_id, g_rr.heat.id)) {
      std::string lerr;
      if (load_heat(next, lerr)) KP_LOGI("race control: heat %lld loaded next", static_cast<long long>(next));
      else KP_LOGW("race control: could not load the next heat: %s", lerr.c_str());
    }
  }
  if (g_cas.on && !g_rr.has_heat && !g_rr.reopen_id) casual_after_race();
  if (g_sess.kind == "gauntlet" && !g_cas.on && !g_rr.has_heat && !g_rr.reopen_id) gauntlet_after_race();
  if (g_rr.rh && !g_rr.reopen_id) rh_race_closed();
  KP_LOGI("race %llu: confirmed (saved as race %lld)", static_cast<unsigned long long>(g_rr.id), static_cast<long long>(g_rr.saved_id));
  emit("result");
  emit("league");
  return true;
}

// Open a heat's confirmed result (its latest race) for review again: strike laps, DNS / DNF / DQ, penalties.
bool rr_reopen(int64_t heat_id, std::string &err) {
  if (g_flow.phase != "idle" && g_flow.phase != "finished") {
    err = g_flow.phase == "results" ? "Confirm or discard the race in review first" : "A race is in progress";
    return false;
  }
  const int64_t race = g_store.latest_race(heat_id);
  lg::Heat h;
  if (!race || !g_store.heat(heat_id, h)) {
    err = "This heat has no confirmed result";
    return false;
  }
  RaceRec r;
  r.id = ++g_rr_seq;
  r.phase = "review";
  r.has_heat = true;
  r.heat = h;
  r.reopen_id = race;
  if (!g_store.load_race(race, r.fmt, r.started, r.runs)) {
    err = "Could not read the result";
    return false;
  }
  for (const auto &run : r.runs)
    for (const auto &p : run.passes) r.length_s = std::max(r.length_s, p.t);
  g_rr = std::move(r);
  elim_restore();
  rr_score();
  flow_set("results");
  KP_LOGI("race %lld (%s): reopened for editing", static_cast<long long>(race), h.label.c_str());
  emit("result");
  return true;
}

// Any saved race back into review by its id (the Replay page): a heat's race through rr_reopen (only the heat's
// latest result can change: later rounds were drawn from it), a quick race / practice on its own.
bool rr_reopen_race(int64_t race, std::string &err) {
  const int64_t heat = g_store.race_heat(race);
  if (heat < 0) {
    err = "No such race";
    return false;
  }
  if (heat > 0) {
    if (g_store.latest_race(heat) != race) {
      err = "This heat was raced again later: only its latest result can be changed";
      return false;
    }
    return rr_reopen(heat, err);
  }
  if (g_flow.phase != "idle" && g_flow.phase != "finished") {
    err = g_flow.phase == "results" ? "Confirm or discard the race in review first" : "A race is in progress";
    return false;
  }
  RaceRec r;
  r.id = ++g_rr_seq;
  r.phase = "review";
  r.label = "Quick race";
  r.reopen_id = race;
  if (!g_store.load_race(race, r.fmt, r.started, r.runs)) {
    err = "Could not read the result";
    return false;
  }
  for (const auto &run : r.runs)
    for (const auto &p : run.passes) r.length_s = std::max(r.length_s, p.t);
  g_rr = std::move(r);
  elim_restore();
  rr_score();
  flow_set("results");
  KP_LOGI("race %lld (quick race): reopened for editing", static_cast<long long>(race));
  emit("result");
  return true;
}

void rr_discard() {
  if (g_rr.phase != "review") return;
  if (g_rr.rh && !g_rr.reopen_id) rh_race_closed();
  g_rr.phase = g_rr.reopen_id ? "confirmed" : "discarded";  // cancelling an edit keeps the saved result
  flow_set("finished");
  KP_LOGI("race %llu: %s", static_cast<unsigned long long>(g_rr.id), g_rr.reopen_id ? "edit cancelled" : "discarded");
  emit("result");
}

// Marshalling, during the race and in review. /api/result/<verb>/<slot>
bool rr_edit(const std::string &verb, int n, const std::string &body, std::string &err) {
  lg::Run *r = rr_run(n);
  if (!r || (g_rr.phase != "racing" && g_rr.phase != "review")) {
    err = "That pilot is not in a race being run or reviewed";
    return false;
  }
  if (verb == "lap") {  // a lap by hand: now while racing; in review at {"t": seconds since the start}
    lg::Pass p;
    p.manual = true;
    p.t = g_rr.phase == "racing" ? arx::now_s() - g_rr.start : jnum(body, "t", -1);
    if (p.t < 0) {
      err = "When was the lap? (seconds since the start)";
      return false;
    }
    rr_add_pass(*r, p);
  } else if (verb == "pass") {  // {"i": pass index, "removed": bool}
    const int i = static_cast<int>(jnum(body, "i", -1));
    if (i < 0 || i >= static_cast<int>(r->passes.size())) {
      err = "No such pass";
      return false;
    }
    r->passes[static_cast<size_t>(i)].removed = jbool(body, "removed");
  } else if (verb == "use") {  // {"i": pass index}: this pass is the real one; void the counted pass before it
    // (a near miss that the gate counted, then the pilot came back through: the two make one lap)
    const int i = static_cast<int>(jnum(body, "i", -1));
    if (i < 0 || i >= static_cast<int>(r->passes.size())) {
      err = "No such pass";
      return false;
    }
    r->passes[static_cast<size_t>(i)].removed = false;
    for (int j = i - 1; j >= 0; j--)
      if (!r->passes[static_cast<size_t>(j)].removed) {
        r->passes[static_cast<size_t>(j)].removed = true;
        break;
      }
  } else if (verb == "status") {  // {"status": "ok" | "dnf" | "dns" | "dq"}
    const std::string s = jstr(body, "status");
    if (s != "ok" && s != "dnf" && s != "dns" && s != "dq") {
      err = "Status is ok, dnf, dns or dq";
      return false;
    }
    r->status = s;
  } else if (verb == "penalty") {  // {"s": seconds}
    r->penalty_s = std::clamp(jnum(body, "s"), 0.0, 600.0);
  } else {
    err = "Unknown change";
    return false;
  }
  rr_score();
  emit("result");
  return true;
}

std::string pilot_json(const lg::Run &run, const lg::Outcome &x, bool flying);
std::string rr_json() {
  const RaceRec &r = g_rr;
  auto b = [](bool v) { return v ? "true" : "false"; };
  std::ostringstream o;
  const double el = r.phase == "racing" ? arx::now_s() - r.start : r.length_s;
  o << "{\"id\":" << r.id << ",\"running\":" << b(r.phase == "racing") << ",\"phase\":" << q(r.phase)
    << ",\"elapsed_s\":" << num(std::max(0.0, el), 3) << ",\"mode\":" << q(lg::mode_name(r.fmt.mode))
    << ",\"laps_target\":" << r.fmt.laps << ",\"time_s\":" << num(r.fmt.time_s, 0)
    << ",\"heat\":" << (r.has_heat ? q(r.heat.label) : r.label.empty() ? "null" : q(r.label))
    << ",\"event\":" << (r.has_heat ? q(r.heat.event_name) : r.label.empty() ? "null"
                         : q(r.fmt.mode == lg::Mode::unlimited || r.fmt.mode == lg::Mode::elimination || fun_kind(lg::mode_name(r.fmt.mode)) ? r.label : std::string("Quick race")))
    << ",\"rounds\":" << r.fmt.rounds << ",\"limit_s\":" << num(r.fmt.limit_s, 1) << ",\"step_s\":" << num(r.fmt.step_s, 1) << ",\"cap_s\":" << num(r.fmt.cap_s, 0) << ",\"every_s\":" << num(r.fmt.every_s, 0) << ",\"grace\":" << r.fmt.grace << ",\"round_t0\":" << num(r.fmt.mode == lg::Mode::elimination ? lg::grace_t0(r.fmt, r.runs, r.out) : 0, 2) << ",\"max_lap_s\":" << num(r.fmt.max_lap_s, 0) << ",\"round\":" << r.round
    << ",\"saved\":" << r.saved_id << ",\"reopened\":" << b(r.reopen_id != 0) << ",\"recovered\":" << b(r.recovered) << ",\"started\":" << q(r.started)
    << ",\"db_id\":" << (r.reopen_id ? r.reopen_id : r.saved_id) << ",\"heat_id\":" << (r.has_heat ? r.heat.id : 0) << ",\"pilots\":[";
  for (int i = 1; i <= kMaxSlots; i++) {
    o << (i > 1 ? "," : "") << "{\"slot\":" << i;
    size_t k = 0;
    while (k < r.runs.size() && r.runs[k].slot != i) k++;
    if (k == r.runs.size() || k >= r.out.size()) {
      o << ",\"in\":false,\"laps\":0,\"holeshot_s\":0,\"last_s\":0,\"best_s\":0,\"total_s\":0,\"lap_times\":[]}";
      continue;
    }
    o << pilot_json(r.runs[k], r.out[k], r.phase == "racing" && r.fmt.mode == lg::Mode::unlimited ? r.live[i] : true);
  }
  o << "],\"past\":[";  // unlimited: pilots whose slot was taken over
  for (size_t k = 0; k < r.past.size() && k < r.past_out.size(); k++) o << (k ? "," : "") << "{\"slot\":" << r.past[k].slot << pilot_json(r.past[k], r.past_out[k], false);
  o << "]}";
  return o.str();
}
// pit stop: the pilot is in the pits now (said so, video still gone, no stop counted yet)
bool in_pits(const lg::Run &run, const lg::Outcome &x) {
  const int n = run.slot;
  return run.watched && g_rr.phase == "racing" && n >= 1 && n <= kMaxSlots && g_rr.off_now[n] && g_rr.said_pitin[n] && !x.pit_lap;
}
// one pilot of rr_json, after its "slot"
std::string pilot_json(const lg::Run &run, const lg::Outcome &x, bool flying) {
  auto b = [](bool v) { return v ? "true" : "false"; };
  std::ostringstream o;
  {
    o << ",\"in\":true,\"flying\":" << b(flying) << ",\"round_laps\":" << x.round_laps << ",\"out_round\":" << run.out_round << ",\"pit_watch\":" << b(run.watched) << ",\"in_pits\":" << b(in_pits(run, x)) << ",\"name\":" << q(run.name) << ",\"pilot_id\":" << run.pilot_id << ",\"channel\":" << q(run.channel)
      << ",\"position\":" << x.position << ",\"laps\":" << x.laps << ",\"holeshot_s\":" << num(x.holeshot_s, 3)
      << ",\"last_s\":" << num(x.last_s, 3) << ",\"best_s\":" << num(x.best_s, 3) << ",\"best3_s\":" << num(x.best3_s, 3)
      << ",\"total_s\":" << num(x.total_s, 3) << ",\"finished\":" << b(x.finished) << ",\"finish_s\":" << num(x.finish_s, 3)
      << ",\"status\":" << q(run.status) << ",\"penalty_s\":" << num(run.penalty_s, 1)
      << ",\"team\":" << run.team << ",\"team_name\":" << q(run.team > 0 ? lg::team_name(run.team) : std::string()) << ",\"target_s\":" << num(run.target_s, 2)
      << ",\"crown_s\":" << num(x.crown_s, 1) << ",\"king\":" << b(x.king) << ",\"score_s\":" << num(x.score_s, 3)
      << ",\"team_s\":" << num(x.team_s, 3) << ",\"team_laps\":" << x.team_laps << ",\"team_done\":" << b(x.team_done)
      << ",\"leg\":" << x.leg << ",\"legs_done\":" << x.legs_done << ",\"from_s\":" << num(x.from_s, 3)
      << ",\"streak\":" << x.streak << ",\"streak_now\":" << x.streak_now << ",\"out_lap\":" << x.out_lap << ",\"limit_next\":" << num(x.limit_next, 1)
      << ",\"compared\":" << x.compared << ",\"leader\":" << b(x.leader) << ",\"pit_lap\":" << x.pit_lap << ",\"stop_s\":" << num(x.stop_s, 2)
      << ",\"stop_pen_s\":" << num(x.stop_pen_s, 2) << ",\"lap_times\":[";
    for (size_t j = 0; j < x.lap_times.size(); j++) o << (j ? "," : "") << num(x.lap_times[j], 3);
    o << "],\"lap_at\":[";  // when each lap ended (s since the start)
    for (size_t j = 0; j < x.lap_at.size(); j++) o << (j ? "," : "") << num(x.lap_at[j], 3);
    o << "],\"passes\":[";
    for (size_t j = 0; j < run.passes.size(); j++)
      o << (j ? "," : "") << "{\"t\":" << num(run.passes[j].t, 3) << ",\"manual\":" << b(run.passes[j].manual)
        << ",\"removed\":" << b(run.passes[j].removed) << ",\"early\":" << b(run.passes[j].early) << ",\"counted\":" << b(j < x.counted.size() && x.counted[j]) << "}";
    o << "]}";
  }
  return o.str();
}

std::string heat_json() {
  if (!g_heat.on) return "null";
  const lg::Heat &h = g_heat.heat;
  return "{\"id\":" + std::to_string(h.id) + ",\"event_id\":" + std::to_string(h.event_id) + ",\"event\":" + q(h.event_name) +
         ",\"label\":" + q(h.label) + ",\"kind\":" + q(h.kind) + ",\"mode\":" + q(lg::mode_name(h.format.mode)) +
         ",\"laps\":" + std::to_string(h.format.laps) + ",\"time_s\":" + num(h.format.time_s, 0) + ",\"pilots\":[" + [&] {
           std::string p;
           for (const auto &x : h.pilots)
             p += (p.empty() ? "" : ",") + std::string("{\"slot\":") + std::to_string(x.slot) + ",\"pilot_id\":" + std::to_string(x.pilot_id) + ",\"channel\":" + q(x.channel) + "}";
           return p;
         }() + "]}";
}

// ---------------------------------------------------------------- race state on disk (nothing lost in a crash)
// The loaded heat, the quick race session and a race being run or reviewed, in race_state.cfg in the data folder.
// Written (safely: write_file_safe) within 50 ms of any change: every gate pass, lap entered by hand, struck pass,
// status, penalty. When the app starts again (after a crash, a power cut, Windows restarting) the heat and session
// are back, and a race that was running or in review comes back into review to be confirmed. One line per item,
// tab separated; a pass line belongs to the run line above it.
std::filesystem::path race_state_path() { return data_dir() / (g_app.sim ? L"race_state_sim.cfg" : L"race_state.cfg"); }
std::string g_race_state_written;  // what is on disk now

std::string race_state_text() {
  std::ostringstream o;
  o.precision(10);
  auto txt = [](std::string s) {  // one field: no tabs or line breaks
    for (char &c : s)
      if (c == '\t' || c == '\n' || c == '\r') c = ' ';
    return s;
  };
  o << "# Play League race state (written by the app: do not edit while it runs)\n";
  if (g_heat.on) o << "heat\t" << g_heat.heat.id << "\n";
  if (!g_sess.kind.empty()) {  // + the fun modes: laps, time, then each slot's team and target
    o << "sess\t" << g_sess.kind << "\t" << g_sess.every_s << "\t" << g_sess.max_lap_s << "\t" << g_sess.laps << "\t" << g_sess.time_s;
    for (int i = 1; i <= kMaxSlots; i++) o << "\t" << g_sess.team[i] << "\t" << g_sess.target[i];
    o << "\t" << g_sess.rounds << "\t" << g_sess.limit_s << "\t" << g_sess.step_s << "\t" << g_sess.leader << "\t" << g_sess.need
      << "\t" << g_sess.elim_by << "\t" << g_sess.out_every << "\t" << g_sess.grace << "\n";
    if (g_sess.kind == "gauntlet") {  // the series so far: races, winner, then the queue and each slot's run, best run, wins
      auto csv = [](const int *a) { std::string s; for (int i = 1; i <= kMaxSlots; i++) s += (i > 1 ? "," : "") + std::to_string(a[i]); return s; };
      std::string qs;
      for (int s : g_sess.gt.queue) qs += (qs.empty() ? "" : ",") + std::to_string(s);
      o << "gaunt\t" << g_sess.gt.races << "\t" << g_sess.gt.winner << "\t" << qs << "\t" << csv(g_sess.gt.run) << "\t" << csv(g_sess.gt.best) << "\t" << csv(g_sess.gt.wins) << "\n";
    }
  }
  if (g_cas.on) {
    o << "cas\t" << txt(g_cas.mode) << "\t" << g_cas.best_of << "\t" << lg::mode_name(g_cas.fmt.mode) << "\t" << g_cas.fmt.laps << "\t"
      << g_cas.fmt.time_s << "\t" << g_cas.races << "\t" << txt(g_cas.winner) << "\t" << g_cas.fmt.cap_s << "\n";
    for (const auto &p : g_cas.pilots)
      o << "casp\t" << p.slot << "\t" << p.id << "\t" << p.wins << "\t" << p.pb << "\t" << p.pb3 << "\t" << txt(p.name) << "\t"
        << txt(p.channel) << "\n";
  }
  if (g_rr.phase == "racing" || g_rr.phase == "review") {
    const RaceRec &r = g_rr;
    o << "rr\t" << r.phase << "\t" << (r.has_heat ? r.heat.id : 0) << "\t" << lg::mode_name(r.fmt.mode) << "\t" << r.fmt.laps << "\t"
      << r.fmt.time_s << "\t" << r.reopen_id << "\t" << txt(r.started) << "\t" << txt(r.label) << "\t" << r.fmt.max_lap_s << "\t"
      << r.fmt.every_s << "\t" << r.round << "\t" << r.fmt.cap_s << "\t" << r.fmt.rounds
      << "\t" << r.fmt.limit_s << "\t" << r.fmt.step_s << "\t" << r.fmt.grace << "\n";
    auto runs = [&](const char *tag, const std::vector<lg::Run> &v) {
      for (const auto &run : v) {
        o << tag << "\t" << run.slot << "\t" << run.pilot_id << "\t" << txt(run.status) << "\t" << run.penalty_s << "\t" << txt(run.name)
          << "\t" << txt(run.channel) << "\t" << run.out_round << "\t" << run.team << "\t" << run.target_s << "\t" << lg::off_text(run) << "\n";
        for (const auto &p : run.passes) o << "pass\t" << p.t << "\t" << p.manual << "\t" << p.removed << "\t" << p.early << "\n";
      }
    };
    runs("run", r.runs);
    runs("prun", r.past);  // unlimited: pilots whose slot was taken over
  }
  return o.str();
}

// Every 50 ms (the timing tick): to disk when anything changed
void race_state_save() {
  if (kRx || !g_store.is_open()) return;
  std::string t = race_state_text();
  if (t == g_race_state_written) return;
  if (write_file_safe(race_state_path(), t)) g_race_state_written = std::move(t);
}

// At start-up, after the slots and the league database: the heat, the session and the race back
void race_state_restore() {
  if (kRx || !g_store.is_open()) return;
  std::ifstream f(race_state_path());
  if (!f) return;
  int64_t heat_id = 0;
  Casual cas;
  RaceRec rr;
  bool have_rr = false;
  std::vector<lg::Run> *into = nullptr;  // the list the last run line went to (its pass lines follow it)
  std::string line;
  while (std::getline(f, line)) {
    if (line.empty() || line[0] == '#') continue;
    std::vector<std::string> c;
    std::istringstream ls(line);
    for (std::string x; std::getline(ls, x, '\t');) c.push_back(x);
    c.resize(std::max<size_t>(c.size(), 10));  // fields left empty at the end of a line
    auto i64 = [&](size_t k) { return static_cast<int64_t>(std::atoll(c[k].c_str())); };
    auto dbl = [&](size_t k) { return std::atof(c[k].c_str()); };
    if (c[0] == "heat") {
      heat_id = i64(1);
    } else if (c[0] == "sess") {
      g_sess.kind = sess_kind_ok(c[1]) ? c[1] : "";
      if (c.size() > 5 && i64(4) > 0) g_sess.laps = static_cast<int>(i64(4)), g_sess.time_s = dbl(5);
      for (int s = 1; s <= kMaxSlots && c.size() > static_cast<size_t>(5 + 2 * s); s++)
        g_sess.team[s] = static_cast<int>(i64(4 + 2 * s)), g_sess.target[s] = dbl(5 + 2 * s);
      if (c.size() > static_cast<size_t>(6 + 2 * kMaxSlots) && i64(6 + 2 * kMaxSlots) > 0) g_sess.rounds = static_cast<int>(i64(6 + 2 * kMaxSlots));
      if (c.size() > static_cast<size_t>(10 + 2 * kMaxSlots)) {
        const size_t b = 7 + 2 * kMaxSlots;
        if (dbl(b) > 0) g_sess.limit_s = dbl(b);
        g_sess.step_s = dbl(b + 1);
        if (i64(b + 2) > 0) g_sess.leader = static_cast<int>(i64(b + 2));
        g_sess.need = static_cast<int>(i64(b + 3));
      }
      if (c.size() > static_cast<size_t>(13 + 2 * kMaxSlots)) {  // elimination: by time or laps, one out every N laps, grace laps
        const size_t b = 11 + 2 * kMaxSlots;
        g_sess.elim_by = c[b] == "laps" ? "laps" : "time";
        g_sess.out_every = std::clamp(static_cast<int>(i64(b + 1)), 1, 5);
        g_sess.grace = std::clamp(static_cast<int>(i64(b + 2)), 0, 3);
      }
      if (dbl(2) > 0) g_sess.every_s = dbl(2);
      if (dbl(3) >= 0) g_sess.max_lap_s = dbl(3);
    } else if (c[0] == "gaunt") {  // the gauntlet so far
      auto ints = [](const std::string &s) {
        std::vector<int> v;
        std::istringstream ss(s);
        for (std::string x; std::getline(ss, x, ',');) v.push_back(std::atoi(x.c_str()));
        return v;
      };
      auto &g = g_sess.gt;
      g = Session::Gauntlet{};
      g.races = static_cast<int>(i64(1));
      g.winner = static_cast<int>(i64(2));
      for (int s : ints(c[3]))
        if (s >= 1 && s <= kMaxSlots) g.queue.push_back(s);
      const auto run = ints(c[4]), best = ints(c[5]), wins = ints(c[6]);
      for (int s = 1; s <= kMaxSlots; s++) {
        const size_t k = static_cast<size_t>(s - 1);
        g.run[s] = k < run.size() ? run[k] : 0, g.best[s] = k < best.size() ? best[k] : 0, g.wins[s] = k < wins.size() ? wins[k] : 0;
      }
    } else if (c[0] == "cas") {
      cas.on = true;
      cas.mode = c[1] == "duel" || c[1] == "race" ? c[1] : "solo";
      cas.best_of = std::clamp(static_cast<int>(i64(2)), 1, 9);
      cas.fmt.mode = lg::mode_from(c[3]);
      cas.fmt.laps = static_cast<int>(i64(4));
      cas.fmt.time_s = dbl(5);
      cas.races = static_cast<int>(i64(6));
      cas.winner = c[7];
      cas.fmt.cap_s = dbl(8);
    } else if (c[0] == "casp") {
      Casual::P p;
      p.slot = static_cast<int>(i64(1));
      p.id = i64(2);
      p.wins = static_cast<int>(i64(3));
      p.pb = dbl(4);
      p.pb3 = dbl(5);
      p.name = c[6];
      p.channel = c[7];
      if (p.slot >= 1 && p.slot <= kMaxSlots) cas.pilots.push_back(p);
    } else if (c[0] == "rr") {
      have_rr = true;
      const int64_t h = i64(2);
      rr.has_heat = h > 0 && g_store.heat(h, rr.heat);
      rr.fmt.mode = lg::mode_from(c[3]);
      rr.fmt.laps = static_cast<int>(i64(4));
      rr.fmt.time_s = dbl(5);
      rr.reopen_id = i64(6);
      rr.started = c[7];
      rr.label = c[8];
      rr.fmt.max_lap_s = dbl(9);
      rr.fmt.every_s = c.size() > 10 ? dbl(10) : 0;
      rr.round = c.size() > 11 && i64(11) > 0 ? static_cast<int>(i64(11)) : 1;
      rr.fmt.cap_s = c.size() > 12 ? dbl(12) : 0;
      rr.fmt.rounds = c.size() > 13 && i64(13) > 0 ? static_cast<int>(i64(13)) : 1;
      if (c.size() > 15) rr.fmt.limit_s = dbl(14), rr.fmt.step_s = dbl(15);
      if (c.size() > 16) rr.fmt.grace = std::clamp(static_cast<int>(i64(16)), 0, 3);
    } else if ((c[0] == "run" || c[0] == "prun") && have_rr) {
      lg::Run run;
      run.slot = static_cast<int>(i64(1));
      run.pilot_id = i64(2);
      run.status = c[3].empty() ? "ok" : c[3];
      run.penalty_s = dbl(4);
      run.name = c[5];
      run.channel = c[6];
      run.out_round = static_cast<int>(i64(7));
      run.team = static_cast<int>(i64(8));
      run.target_s = dbl(9);
      if (c.size() > 10) lg::off_parse(run, c[10]);
      into = c[0] == "prun" ? &rr.past : &rr.runs;
      if (run.slot >= 1 && run.slot <= kMaxSlots) into->push_back(run);
      else into = nullptr;
    } else if (c[0] == "pass" && have_rr && into && !into->empty()) {
      lg::Pass p;
      p.t = dbl(1);
      p.manual = c[2] == "1";
      p.removed = c[3] == "1";
      p.early = c[4] == "1";
      into->back().passes.push_back(p);
    }
  }
  if (heat_id > 0 && g_store.heat(heat_id, g_heat.heat)) {
    g_heat.on = true;
    KP_LOGI("restored after a restart: heat %s, %s", g_heat.heat.event_name.c_str(), g_heat.heat.label.c_str());
  }
  if (cas.on && !cas.pilots.empty() && !g_heat.on) {
    g_cas = cas;
    KP_LOGI("restored after a restart: quick race session %s", casual_label().c_str());
  }
  if (have_rr && !rr.runs.empty()) {
    rr.id = ++g_rr_seq;
    rr.phase = "review";
    rr.recovered = true;
    for (const auto &run : rr.runs)
      for (const auto &p : run.passes) rr.length_s = std::max(rr.length_s, p.t);
    g_rr = std::move(rr);
    rr_score();
    g_flow = Flow{};
    for (const auto &run : g_rr.runs) g_flow.slots.push_back(run.slot);
    g_flow.phase = "results";
    size_t passes = 0;
    for (const auto &run : g_rr.runs) passes += run.passes.size();
    KP_LOGW("restored after a restart: the race in progress (%zu pilots, %zu gate passes) is in review: confirm or discard it",
            g_rr.runs.size(), passes);
  }
  g_race_state_written = race_state_text();
}

// ---------------------------------------------------------------- RotorHazard timing (Play League hosts, RH times)
// With Settings -> RotorHazard on, race passes come from a RotorHazard timer instead of the adapters' gate
// antennas. Node n is slot n + 1 when Play League sets RH's frequencies (it does on every heat / quick race);
// otherwise a pass is matched to the slot on its frequency. "laps" mode takes RH's own laps (pass_record: RH
// must be racing, so Play League stages RH's race to start on our tone and stops it with ours); "crossings"
// mode times RH's raw gate crossings itself (node_crossing_change), for setups where RH runs no race.
arx::RhClient g_rh;
std::map<int64_t, int> g_rh_pref;  // pilot -> the RH node they flew on last (1-based; Store::rh_nodes)
struct RhState {
  double start_ms = 0;  // RH's start of the race, epoch ms (RH's clock): pass_record timestamps count from it
  std::vector<double> freqs;  // RH's node frequencies (frequency_data)
  double cross_since[kMaxSlots + 1] = {};  // crossings mode: when the crossing began (steady s)
  int race_status = -1;
  std::string note;  // the last thing worth showing (auth refused, ...)
  int passes = 0;    // passes taken this session
  // RH's gate, as its web page shows it: each node's RSSI (heartbeat, ~10 a second) and its enter / exit levels
  struct NodeLv {
    std::deque<std::pair<double, float>> rssi;           // (arrival steady s, RSSI), the last 40 s
    std::deque<std::pair<double, double>> cross;          // crossings (start, end), the last 40 s
    std::deque<double> marks;                             // passes RH reported (laps) or crossing middles
    double cross_start = 0;                               // in a crossing since (0: not)
    double last_mark = 0;                                 // the latest pass (steady s), kept past the 40 s graph
    std::deque<double> laps;                              // the latest lap times between passes (newest last, max 8)
  };
  std::vector<NodeLv> lv;
  std::vector<double> enter, exit;  // enter_and_exit_at_levels
  std::string synced;               // the slots and channels last sent to RH's nodes
  double sync_at = 0;               // when (steady s)
} g_rhs;

// Numbers in a JSON array: `"key":[1,2,3]` (true / false count as 1 / 0)
std::vector<double> jnums(const std::string &j, const char *key) {
  std::vector<double> v;
  const std::string k = std::string("\"") + key + "\"";
  size_t p = j.find(k);
  if (p == std::string::npos) return v;
  p = j.find('[', p + k.size());
  const size_t end = p == std::string::npos ? p : j.find(']', p);
  if (end == std::string::npos) return v;
  for (size_t i = p + 1; i < end;) {
    while (i < end && (j[i] == ' ' || j[i] == ',')) i++;
    if (i >= end) break;
    if (j.compare(i, 4, "true") == 0) { v.push_back(1); i += 4; continue; }
    if (j.compare(i, 5, "false") == 0) { v.push_back(0); i += 5; continue; }
    if (j.compare(i, 4, "null") == 0) { v.push_back(0); i += 4; continue; }
    char *e = nullptr;
    v.push_back(std::strtod(j.c_str() + i, &e));
    const size_t n = static_cast<size_t>(e - j.c_str());
    i = n > i ? n : i + 1;
  }
  return v;
}
RhState::NodeLv &rh_lv(size_t node) {
  if (g_rhs.lv.size() <= node) g_rhs.lv.resize(node + 1);
  return g_rhs.lv[node];
}
// A pass RH reported (or a crossing's middle): the graph's mark, and the lap since the last one (the Race page
// shows RH's timing live, race or not). Gaps over 3 min are a break, not a lap.
void rh_mark(RhState::NodeLv &n, double t) {
  n.marks.push_back(t);
  if (n.last_mark > 0 && t - n.last_mark > 1 && t - n.last_mark < 180) {
    n.laps.push_back(t - n.last_mark);
    while (n.laps.size() > 8) n.laps.pop_front();
  }
  n.last_mark = t;
}
template <class D> void rh_trim(D &d, double before) {
  while (!d.empty() && d.front().first < before) d.pop_front();
}

bool rh_active() { return !kRx && g_settings.rh_on && g_rh.running(); }

void rh_apply() {  // (re)start or stop the client after a settings change
  if (kRx || !g_settings.rh_on) {
    g_rh.stop();
    return;
  }
  // the simulator: always the simulated RotorHazard (there is no real one to reach); "sim:N" for N nodes
  const std::string url = g_app.sim && g_settings.rh_url.compare(0, 4, "sim:") != 0 ? std::string("sim") : g_settings.rh_url;
  g_rh.start(url, g_settings.rh_user, g_settings.rh_pass);
  g_rhs = RhState{};
  KP_LOGI("RotorHazard: connecting to %s (%s mode)", url.c_str(), g_settings.rh_mode.c_str());
}

// Which RH node times which slot. Setting RH's frequencies: the pilots in the slots, in slot order, on RH's nodes
// in order (slots 2 and 5 in use -> nodes 1 and 2), whatever slots a heat put them in. Otherwise: the node on
// the slot's channel. The slots this leaves out (more pilots than RH has nodes) get no laps.
// Each pilot keeps the node they flew on last (heat after heat: RH's levels are set per node), when it is free;
// the others take the free nodes in slot order. Nodes left out in Settings (rh_skip) get nobody.
std::vector<int> rh_node_slots() {  // node index -> slot (0: none)
  std::vector<int> v;
  const size_t nodes = g_rhs.freqs.empty() ? static_cast<size_t>(kMaxSlots) : g_rhs.freqs.size();
  if (g_settings.rh_sync) {
    v.assign(nodes, 0);
    std::vector<bool> skip(nodes, false);
    for (int x : rh_skip_list(g_settings.rh_skip))
      if (x >= 1 && static_cast<size_t>(x) <= nodes) skip[static_cast<size_t>(x - 1)] = true;
    std::vector<int> rest;
    for (int i = 1; i <= kMaxSlots; i++) {
      if (!active(i)) continue;
      const int64_t pid = g_app.slots[i]->pilot_id;
      const auto it = pid > 0 ? g_rh_pref.find(pid) : g_rh_pref.end();
      const size_t k = it != g_rh_pref.end() ? static_cast<size_t>(it->second - 1) : nodes;
      if (k < nodes && !skip[k] && !v[k]) v[k] = i;
      else rest.push_back(i);
    }
    size_t k = 0;
    for (int i : rest) {
      while (k < nodes && (skip[k] || v[k])) k++;
      if (k == nodes) break;  // more pilots than nodes: the rest get no laps
      v[k] = i;
    }
  } else {
    v.assign(g_rhs.freqs.size(), 0);
    for (size_t n = 0; n < g_rhs.freqs.size(); n++)
      for (int i = 1; i <= kMaxSlots; i++)
        if (active(i) && g_rhs.freqs[n] > 0 && std::fabs(g_app.slots[i]->mhz - g_rhs.freqs[n]) <= 3) {
          v[n] = i;
          break;
        }
  }
  return v;
}
int rh_node_of(int slot) {  // -1: not timed by any node
  const auto v = rh_node_slots();
  for (size_t n = 0; n < v.size(); n++)
    if (v[n] == slot) return static_cast<int>(n);
  return -1;
}

// RH's nodes to the slots' frequencies (rh_node_slots order)
void rh_sync_freqs() {
  if (!rh_active() || !g_settings.rh_sync) return;
  const auto v = rh_node_slots();
  std::string sig;
  for (size_t n = 0; n < v.size(); n++) {
    if (!v[n]) continue;  // no pilot on this node (left out, or more nodes than pilots)
    g_rh.emit("set_frequency", "{\"node\":" + std::to_string(n) + ",\"frequency\":" + num(g_app.slots[v[n]]->mhz, 0) + "}");
    sig += std::to_string(v[n]) + ":" + num(g_app.slots[v[n]]->mhz, 0) + ",";
    const int64_t pid = g_app.slots[v[n]]->pilot_id;  // their node from now on
    if (pid > 0 && g_rh_pref[pid] != static_cast<int>(n) + 1) {
      g_rh_pref[pid] = static_cast<int>(n) + 1;
      if (g_store.is_open()) g_store.set_rh_node(pid, static_cast<int>(n) + 1);
    }
  }
  // a pilot on another node than before: their quad's levels onto it (not otherwise: a change not yet saved stays)
  static int was[kMaxSlots + 1] = {};
  for (size_t n = 0; n < v.size(); n++)
    if (v[n] && was[v[n]] != static_cast<int>(n) + 1) {
      was[v[n]] = static_cast<int>(n) + 1;
      rh_apply_quad(v[n]);
    }
  g_rhs.synced = sig;
  g_rhs.sync_at = arx::now_s();
  g_rh.emit("load_data", "{\"load_types\":[\"frequency_data\"]}");
}
// Keep RH's nodes on the pilots' channels: send again when the pilots or their channels changed (a pilot added,
// moved or re-channelled by hand), and when RH reports a node on another frequency than ours - RH missed a
// change, or put its own saved frequencies back (it does when it starts up, after our first sync). Not while
// racing; a mismatch is retried every 3 s.
void rh_resync_if_changed() {
  if (!rh_active() || !g_settings.rh_sync || !g_rh.connected() || (g_rr.phase == "racing" && g_rr.fmt.mode != lg::Mode::unlimited)) return;
  const double now = arx::now_s();
  const auto v = rh_node_slots();
  std::string sig;
  for (size_t n = 0; n < v.size(); n++)
    if (v[n]) sig += std::to_string(v[n]) + ":" + num(g_app.slots[v[n]]->mhz, 0) + ",";
  if (sig != g_rhs.synced) return rh_sync_freqs();
  if (now - g_rhs.sync_at < 3) return;
  if (g_rhs.freqs.empty()) {  // RH hasn't said where its nodes are: ask
    g_rhs.sync_at = now;
    g_rh.emit("load_data", "{\"load_types\":[\"frequency_data\"]}");
    return;
  }
  for (size_t n = 0; n < v.size() && n < g_rhs.freqs.size(); n++)
    if (v[n] && std::fabs(g_rhs.freqs[n] - std::round(g_app.slots[v[n]]->mhz)) > 1) {
      KP_LOGI("RotorHazard: node %zu is on %.0f MHz, not %s's %.0f MHz: setting it again", n + 1, g_rhs.freqs[n],
              g_app.slots[v[n]]->name.c_str(), g_app.slots[v[n]]->mhz);
      return rh_sync_freqs();
    }
}

int rh_slot(int node, double freq) {
  const auto v = rh_node_slots();
  if (node >= 0 && static_cast<size_t>(node) < v.size() && v[static_cast<size_t>(node)]) return v[static_cast<size_t>(node)];
  if (g_settings.rh_sync) return 0;  // a node with no pilot
  for (int i = 1; i <= kMaxSlots; i++)
    if (active(i) && freq > 0 && std::fabs(g_app.slots[i]->mhz - freq) <= 3) return i;
  return 0;
}

void rh_add_pass(int slot, double t) {
  lg::Run *r = rr_run(slot);
  if (!r || g_rr.phase != "racing" || t < 0) return;
  lg::Pass p;
  p.t = t;
  rr_add_pass(*r, p);
  g_rhs.passes++;
  rr_score();
  emit("result");
}

// Every 50 ms: what RotorHazard sent.
void rh_poll() {
  if (!rh_active()) return;
  const double keep = arx::now_s() - 40;
  for (auto &n : g_rhs.lv) {
    rh_trim(n.rssi, keep);
    while (!n.cross.empty() && n.cross.front().second < keep) n.cross.pop_front();
    while (!n.marks.empty() && n.marks.front() < keep) n.marks.pop_front();
  }
  rh_resync_if_changed();
  for (const auto &e : g_rh.take()) {
    const std::string &j = e.payload;
    if (e.name == "heartbeat") {  // every node's RSSI now
      const auto r = jnums(j, "current_rssi");
      for (size_t n = 0; n < r.size(); n++) rh_lv(n).rssi.emplace_back(e.rx_s, static_cast<float>(r[n]));
      const auto f = jnums(j, "frequency");  // where the nodes are now: RH changing them shows here first
      if (!f.empty() && (g_rhs.freqs.empty() || f.size() == g_rhs.freqs.size())) g_rhs.freqs = f;
      continue;
    }
    if (e.name == "enter_and_exit_at_levels") {
      g_rhs.enter = jnums(j, "enter_at_levels");
      g_rhs.exit = jnums(j, "exit_at_levels");
      continue;
    }
    if (e.name == "node_crossing_change") {  // the graph's crossings, whichever mode times the laps
      const int node = static_cast<int>(jnum(j, "node_index", -1));
      if (node >= 0 && node < 64) {
        auto &n = rh_lv(static_cast<size_t>(node));
        if (jbool(j, "crossing_flag")) n.cross_start = e.rx_s;
        else if (n.cross_start > 0) {
          n.cross.emplace_back(n.cross_start, e.rx_s);
          if (g_settings.rh_mode == "crossings") rh_mark(n, (n.cross_start + e.rx_s) / 2);
          n.cross_start = 0;
        }
      }
    }
    if (e.name == "pass_record" && g_settings.rh_mode == "laps") {
      const int node = static_cast<int>(jnum(j, "node", -1));
      if (node >= 0 && node < 64) rh_mark(rh_lv(static_cast<size_t>(node)), e.rx_s);
    }
    if (e.name == "connect") {
      KP_LOGI("RotorHazard: connected");
      g_rh.emit("load_data", "{\"load_types\":[\"frequency_data\",\"race_status\",\"enter_and_exit_at_levels\"]}");
      rh_sync_freqs();
    } else if (e.name == "disconnect") {
      KP_LOGW("RotorHazard: %s", g_rh.status().c_str());
    } else if (e.name == "stage_ready") {
      if (jhas(j, "server_start_epoch_ms")) g_rhs.start_ms = jnum(j, "server_start_epoch_ms");
    } else if (e.name == "race_status") {
      g_rhs.race_status = static_cast<int>(jnum(j, "race_status", -1));
    } else if (e.name == "frequency_data") {
      g_rhs.freqs.clear();
      for (size_t p = j.find("\"frequency\":"); p != std::string::npos; p = j.find("\"frequency\":", p + 1))
        g_rhs.freqs.push_back(std::strtod(j.c_str() + p + 12, nullptr));
    } else if (e.name == "priority_message") {
      if (j.find("authentication") != std::string::npos) {
        g_rhs.note = "RotorHazard asks for its admin login: enter the username and password in Settings";
        KP_LOGW("RotorHazard: %s", g_rhs.note.c_str());
      }
    } else if (e.name == "pass_record" && g_settings.rh_mode == "laps" && g_rr.phase == "racing") {
      const int slot = rh_slot(static_cast<int>(jnum(j, "node", -1)), jnum(j, "frequency"));
      // RH's timestamps are epoch ms on RH's clock, counted from RH's start; without that start (RH started by
      // hand), the time the pass arrived
      const double t = g_rhs.start_ms > 0 ? (jnum(j, "timestamp") - g_rhs.start_ms) / 1000.0 : e.rx_s - g_rr.start;
      if (slot) rh_add_pass(slot, t);
    } else if (e.name == "node_crossing_change" && g_settings.rh_mode == "crossings") {
      const int node = static_cast<int>(jnum(j, "node_index", -1));
      const int slot = rh_slot(node, node >= 0 && static_cast<size_t>(node) < g_rhs.freqs.size() ? g_rhs.freqs[static_cast<size_t>(node)] : 0);
      if (!slot) continue;
      if (jbool(j, "crossing_flag")) {
        g_rhs.cross_since[slot] = e.rx_s;
      } else if (g_rhs.cross_since[slot] > 0 && g_rr.phase == "racing") {
        const double t = (g_rhs.cross_since[slot] + e.rx_s) / 2 - g_rr.start;  // the middle of the crossing
        g_rhs.cross_since[slot] = 0;
        lg::Run *r = rr_run(slot);
        double last = -1e9;
        if (r)
          for (const auto &p : r->passes)
            if (!p.removed) last = std::max(last, p.t);
        if (t - last >= g_timing.config(slot).min_lap_s) rh_add_pass(slot, t);  // the slot's minimum lap
      }
    }
  }
}

// Our countdown began: RH's race starts on our tone (laps mode); passes count from that start.
void rh_race_staged(double go_at_steady) {
  if (!rh_active()) return;
  g_rhs.start_ms = 0;
  g_rhs.passes = 0;
  if (g_settings.rh_mode != "laps" || !g_settings.rh_control) return;
  const double epoch_ms = static_cast<double>(std::chrono::duration_cast<std::chrono::milliseconds>(
                              std::chrono::system_clock::now().time_since_epoch()).count()) +
                          (go_at_steady - arx::now_s()) * 1000.0;
  g_rh.emit("discard_laps");  // RH can only stage from READY
  g_rh.emit("stage_race", "{\"start_time_epoch_ms\":" + num(epoch_ms, 0) + "}");
  g_rhs.start_ms = epoch_ms;  // until RH's stage_ready says exactly
}
void rh_race_stopped() {
  if (rh_active() && g_settings.rh_mode == "laps" && g_settings.rh_control) g_rh.emit("stop_race");
}
void rh_race_closed() {  // confirmed or discarded: RH back to READY for the next one
  if (rh_active() && g_settings.rh_mode == "laps" && g_settings.rh_control) g_rh.emit("discard_laps");
}

std::string rh_json() {
  std::ostringstream o;
  o << "{\"on\":" << (g_settings.rh_on ? "true" : "false") << ",\"connected\":" << (g_rh.connected() ? "true" : "false")
    << ",\"status\":" << q(g_rh.status()) << ",\"note\":" << q(g_rhs.note) << ",\"mode\":" << q(g_settings.rh_mode)
    << ",\"race_status\":" << g_rhs.race_status << ",\"passes\":" << g_rhs.passes << ",\"freqs\":[";
  for (size_t i = 0; i < g_rhs.freqs.size(); i++) o << (i ? "," : "") << num(g_rhs.freqs[i], 0);
  o << "],\"node_slots\":[";  // node index -> the slot it times (0: none)
  const auto ns = rh_node_slots();
  for (size_t i = 0; i < ns.size(); i++) o << (i ? "," : "") << ns[i];
  int untimed = 0;  // pilots in slots no node times (more pilots than nodes, or no node on their channel)
  for (int i = 1; i <= kMaxSlots; i++)
    if (active(i) && rh_node_of(i) < 0) untimed++;
  o << "],\"untimed\":" << untimed << ",\"nodes\":[";
  // each node now: its pilot, RSSI, enter / exit levels, crossing, and its latest laps (race or not)
  const double now = arx::now_s();
  const size_t count = std::max(g_rhs.freqs.size(), g_rhs.lv.size());
  for (size_t n = 0; n < count; n++) {
    const RhState::NodeLv empty;
    const auto &L = n < g_rhs.lv.size() ? g_rhs.lv[n] : empty;
    const int slot = n < ns.size() ? ns[n] : 0;
    o << (n ? "," : "") << "{\"node\":" << n << ",\"slot\":" << slot << ",\"name\":" << q(slot && active(slot) ? g_app.slots[slot]->name : "")
      << ",\"freq\":" << (n < g_rhs.freqs.size() ? num(g_rhs.freqs[n], 0) : "0")
      << ",\"rssi\":" << (L.rssi.empty() || now - L.rssi.back().first > 3 ? "null" : num(L.rssi.back().second, 0))
      << ",\"enter\":" << (n < g_rhs.enter.size() ? num(g_rhs.enter[n], 0) : "null")
      << ",\"exit\":" << (n < g_rhs.exit.size() ? num(g_rhs.exit[n], 0) : "null") << ",\"crossing\":" << (L.cross_start > 0 ? "true" : "false")
      << ",\"pass_ago\":" << (L.last_mark > 0 ? num(now - L.last_mark, 1) : "null") << ",\"laps\":[";
    for (size_t i = 0; i < L.laps.size(); i++) o << (i ? "," : "") << num(L.laps[i], 3);
    o << "]}";
  }
  o << "]}";
  return o.str();
}

// The gate graph: each node's RSSI since `since` (steady s), its levels, crossings and passes
std::string rh_levels_json(double since) {
  std::ostringstream o;
  const auto ns = rh_node_slots();
  const double now = arx::now_s();
  o << "{\"now\":" << num(now, 3) << ",\"nodes\":[";
  const size_t count = std::max(g_rhs.freqs.size(), g_rhs.lv.size());
  for (size_t n = 0; n < count; n++) {
    const RhState::NodeLv empty;
    const auto &L = n < g_rhs.lv.size() ? g_rhs.lv[n] : empty;
    o << (n ? "," : "") << "{\"node\":" << n << ",\"slot\":" << (n < ns.size() ? ns[n] : 0)
      << ",\"freq\":" << (n < g_rhs.freqs.size() ? num(g_rhs.freqs[n], 0) : "0")
      << ",\"enter\":" << (n < g_rhs.enter.size() ? num(g_rhs.enter[n], 0) : "null")
      << ",\"exit\":" << (n < g_rhs.exit.size() ? num(g_rhs.exit[n], 0) : "null")
      << ",\"crossing\":" << (L.cross_start > 0 ? "true" : "false") << ",\"t\":[";
    bool first = true;
    for (const auto &p : L.rssi)
      if (p.first > since) { o << (first ? "" : ",") << num(p.first, 3); first = false; }
    o << "],\"v\":[";
    first = true;
    for (const auto &p : L.rssi)
      if (p.first > since) { o << (first ? "" : ",") << num(p.second, 0); first = false; }
    o << "],\"cross\":[";
    for (size_t i = 0; i < L.cross.size(); i++) o << (i ? "," : "") << "[" << num(L.cross[i].first, 3) << "," << num(L.cross[i].second, 3) << "]";
    if (L.cross_start > 0) o << (L.cross.empty() ? "" : ",") << "[" << num(L.cross_start, 3) << "," << num(now, 3) << "]";
    o << "],\"marks\":[";
    for (size_t i = 0; i < L.marks.size(); i++) o << (i ? "," : "") << num(L.marks[i], 3);
    o << "]}";
  }
  o << "]}";
  return o.str();
}

void rh_set_levels(int node, double enter, double exit);
// the slot's pilot's quad: its saved RotorHazard levels onto the pilot's node (when they differ)
void rh_apply_quad(int slot) {
  if (!rh_active() || slot < 1 || slot > kMaxSlots) return;
  const QuadProf &q = g_qp[slot];
  const int node = rh_node_of(slot);
  if (node < 0 || q.rh_enter <= 0 || q.rh_exit <= 0) return;
  const size_t n = static_cast<size_t>(node);
  const bool same = n < g_rhs.enter.size() && n < g_rhs.exit.size() && g_rhs.enter[n] == std::round(q.rh_enter) && g_rhs.exit[n] == std::round(q.rh_exit);
  if (same) return;
  KP_LOGI("RotorHazard node %d: %s's quad \"%s\" levels %.0f / %.0f", node + 1, g_app.slots[slot] ? g_app.slots[slot]->name.c_str() : "?", q.name.c_str(), q.rh_enter, q.rh_exit);
  rh_set_levels(node, q.rh_enter, q.rh_exit);
}
// Set a node's enter / exit levels on RH (its admin login), then read them back
void rh_set_levels(int node, double enter, double exit) {
  if (!rh_active() || node < 0) return;
  const size_t n = static_cast<size_t>(node);
  if (enter >= 0) {
    g_rh.emit("set_enter_at_level", "{\"node\":" + std::to_string(node) + ",\"enter_at_level\":" + num(enter, 0) + "}");
    if (g_rhs.enter.size() <= n) g_rhs.enter.resize(n + 1, 0);
    g_rhs.enter[n] = std::round(enter);
  }
  if (exit >= 0) {
    g_rh.emit("set_exit_at_level", "{\"node\":" + std::to_string(node) + ",\"exit_at_level\":" + num(exit, 0) + "}");
    if (g_rhs.exit.size() <= n) g_rhs.exit.resize(n + 1, 0);
    g_rhs.exit[n] = std::round(exit);
  }
  g_rh.emit("load_data", "{\"load_types\":[\"enter_and_exit_at_levels\"]}");
  // (the pilot's quad keeps them once Save is pressed: quad_save)
}
// the slot's pilot's RotorHazard node levels now (false: RotorHazard not timing, or no node for them)
bool rh_levels_of(int slot, double &enter, double &exit) {
  if (!rh_active()) return false;
  const int node = rh_node_of(slot);
  if (node < 0) return false;
  const size_t n = static_cast<size_t>(node);
  if (n >= g_rhs.enter.size() || n >= g_rhs.exit.size()) return false;
  enter = g_rhs.enter[n], exit = g_rhs.exit[n];
  return true;
}

// ---------------------------------------------------------------- quick races (no event): solo, 1v1
// A session puts one or two pilots in the slots (like a heat) with a format; each confirmed race is saved like
// any other (pilot profiles see it). 1v1 keeps a best-of series score; solo calls out a new personal best.
std::string casual_label() {
  if (!g_cas.on || g_cas.pilots.empty()) return "";
  if (g_cas.mode == "solo") return "Solo · " + g_cas.pilots[0].name;
  if (g_cas.mode == "race") {  // names while they fit, else how many
    std::string who;
    if (g_cas.pilots.size() <= 3)
      for (size_t i = 0; i < g_cas.pilots.size(); i++) who += (i ? ", " : "") + g_cas.pilots[i].name;
    else who = std::to_string(g_cas.pilots.size()) + " pilots";
    return "Race · " + who + (g_cas.races ? " · Race " + std::to_string(g_cas.races + 1) : "");
  }
  return g_cas.pilots[0].name + " v " + g_cas.pilots[1].name + (g_cas.best_of > 1 ? " · Race " + std::to_string(g_cas.races + 1) : "");
}

bool race_pilots(const std::string &body, int n, std::vector<Casual::P> &out, std::string &err);
bool casual_setup(const std::string &body, std::string &err) {
  if (g_flow.phase != "idle" && g_flow.phase != "finished") {
    err = g_flow.phase == "results" ? "Confirm or discard the race in review first" : "A race is in progress";
    return false;
  }
  Casual c;
  c.on = true;
  // solo: one pilot; duel (1v1): two; race: as many as there are slots (count, 2 .. 8)
  const std::string md = jstr(body, "mode");
  c.mode = md == "duel" || md == "race" ? md : "solo";
  const int n = c.mode == "race" ? std::clamp(static_cast<int>(jnum(body, "count", 2)), 2, kMaxSlots) : c.mode == "duel" ? 2 : 1;
  c.fmt.mode = jhas(body, "fmt") ? lg::mode_from(jstr(body, "fmt")) : lg::Mode::laps;
  c.fmt.laps = std::clamp(static_cast<int>(jnum(body, "laps", 3)), 1, 20);
  c.fmt.time_s = std::clamp(jnum(body, "time_s", 120), 10.0, 900.0);
  if (c.fmt.mode == lg::Mode::laps && jbool(body, "cap")) c.fmt.cap_s = c.fmt.time_s;  // first to N laps, stopped at the time
  const int bo = static_cast<int>(jnum(body, "best_of", 1));
  c.best_of = c.mode == "duel" && (bo == 3 || bo == 5) ? bo : 1;
  if (!race_pilots(body, n, c.pilots, err)) return false;
  for (auto &p : c.pilots) g_store.personal_best(p.id, p.pb, p.pb3);
  g_cas = c;
  g_sess.kind.clear();
  KP_LOGI("quick race: %s", casual_label().c_str());
  emit("casual");
  emit("heat");
  return true;
}

// The pilots of a race picked on the Race page (Quick race, Unlimited, Elimination, the fun modes: the same rows):
// "p1".."pN" a pilot from the list (id) or "n1".. a guest's name, "c1".. a channel ("" = planned). Into slots
// 1..N (the slots after them are parked); no heat any more. False: err, and the slots are as they were.
bool race_pilots(const std::string &body, int n, std::vector<Casual::P> &out, std::string &err) {
  std::vector<Casual::P> ps;
  std::vector<std::string> bands;
  for (int i = 1; i <= n; i++) {
    const std::string k = std::to_string(i);
    Casual::P p;
    p.slot = i;
    p.id = static_cast<int64_t>(jnum(body, ("p" + k).c_str()));
    p.name = clean_name(jstr(body, ("n" + k).c_str()));
    std::string pb, pch;
    if (p.id > 0) {
      if (!g_store.is_open() || !g_store.pilot_brief(p.id, p.name, pb, pch)) {
        err = "That pilot is not in the pilot list";
        return false;
      }
    }
    if (p.name.empty()) {
      err = n == 1 ? "Pick a pilot or type a name" : n == 2 ? "Pick or type both pilots" : "Pick or type a name for pilot " + k;
      return false;
    }
    p.channel = jstr(body, ("c" + k).c_str());
    if (p.channel.empty()) p.channel = pch;
    bands.push_back(pb);
    ps.push_back(p);
  }
  for (size_t i = 0; i < ps.size(); i++)
    for (size_t j = 0; j < i; j++)
      if (ps[i].id && ps[i].id == ps[j].id) {
        err = ps[i].name + " is in the race twice";
        return false;
      }
  // channels: as picked; any missing (or the same as an earlier pilot's) are planned around the others
  std::vector<std::string> keep;
  bool replan = false;
  for (const auto &p : ps) {
    const bool ok = channel_mhz(p.channel) > 0 && std::find(keep.begin(), keep.end(), p.channel) == keep.end();
    keep.push_back(ok ? p.channel : "");
    replan = replan || !ok;
  }
  if (g_settings.one_adapter && g_settings.timing_only) {  // all of them, unless what they have fits one adapter
    const std::vector<std::string> plan = plan_for_race(bands, keep);
    for (size_t i = 0; i < ps.size() && i < plan.size(); i++) ps[i].channel = plan[i];
  } else if (replan) {
    const std::vector<std::string> plan = plan_for_race(bands, keep);
    for (size_t i = 0; i < ps.size() && i < plan.size(); i++)
      if (keep[i].empty()) ps[i].channel = plan[i];
  }
  g_heat.on = false;  // the slots are this race's now
  for (const auto &p : ps) {
    const double mhz = channel_mhz(p.channel);
    set_slot_pilot(p.slot, p.name, p.id, mhz > 0 ? mhz : 5658, p.channel);
  }
  for (int i = n + 1; i <= kMaxSlots; i++)
    if (active(i)) park(i, false);
  save_pilots();
  assign_adapters();
  rh_sync_freqs();
  out = std::move(ps);
  return true;
}

// a confirmed gauntlet race: the winner stays on (or takes over), the loser goes to the back; enough wins in a row
// take the gauntlet
void gauntlet_after_race() {
  auto &g = g_sess.gt;
  if (g.winner || g.queue.size() < 2) return;
  int won = 0, lost = 0;
  for (size_t i = 0; i < g_rr.runs.size(); i++) {
    if (g_rr.out[i].position == 1 && g_rr.runs[i].status == "ok" && g_rr.out[i].laps > 0) won = g_rr.runs[i].slot;
    else lost = g_rr.runs[i].slot;
  }
  if (!won || !lost) return;  // nobody flew a lap: the same two race again
  const int champ = g.queue[0];
  g.run[won] = won == champ ? g.run[won] + 1 : 1;
  if (won != champ) g.run[champ] = 0;
  g.run[lost] = 0;
  g.wins[won]++;
  g.best[won] = std::max(g.best[won], g.run[won]);
  g.races++;
  g.queue.erase(std::remove(g.queue.begin(), g.queue.end(), won), g.queue.end());
  g.queue.erase(std::remove(g.queue.begin(), g.queue.end(), lost), g.queue.end());
  g.queue.insert(g.queue.begin(), won);  // the champion
  g.queue.push_back(lost);               // to the back of the queue
  auto name = [](int s) { return g_app.slots[s] ? g_app.slots[s]->name : "Slot " + std::to_string(s); };
  const int need = gauntlet_need();
  if (g.run[won] >= need) {
    g.winner = won;
    g_voice.say(name(won) + " wins the gauntlet, " + std::to_string(g.run[won]) + " in a row!");
  } else {
    g_voice.say(name(won) + (won == champ ? " stays on, " + std::to_string(g.run[won]) + " in a row." : " takes over.") + " Next up, " +
                name(g.queue[1]) + ".");
  }
  KP_LOGI("gauntlet: %s beat %s (%d in a row, %d needed)", name(won).c_str(), name(lost).c_str(), g.run[won], need);
  emit("heat");
}

// a confirmed quick race: the series score, personal bests, said aloud
void casual_after_race() {
  std::string won;
  for (size_t i = 0; i < g_rr.runs.size(); i++)
    if (g_rr.out[i].position == 1 && g_rr.runs[i].status == "ok" && g_rr.out[i].laps > 0)
      for (auto &p : g_cas.pilots)
        if (p.slot == g_rr.runs[i].slot) p.wins++, won = p.name;
  g_cas.races++;
  for (auto &p : g_cas.pilots) g_store.personal_best(p.id, p.pb, p.pb3);
  if (g_cas.mode == "duel" && !won.empty()) {
    const int need = g_cas.best_of / 2 + 1;
    const auto &a = g_cas.pilots[0], &b = g_cas.pilots[1];
    if (g_cas.best_of > 1 && (a.wins >= need || b.wins >= need)) {
      g_cas.winner = a.wins >= need ? a.name : b.name;
      g_voice.say(g_cas.winner + " wins the series, " + std::to_string(std::max(a.wins, b.wins)) + " to " +
                  std::to_string(std::min(a.wins, b.wins)) + ".");
    } else if (g_cas.best_of > 1) {
      g_voice.say(won + " takes race " + std::to_string(g_cas.races) + ". " + a.name + " " + std::to_string(a.wins) + ", " +
                  b.name + " " + std::to_string(b.wins) + ".");
    } else {
      g_cas.winner = won;
      g_voice.say(won + " wins.");
    }
  } else if (g_cas.mode == "race" && !won.empty()) {  // each race on its own; wins add up while the session lasts
    g_cas.winner = won;
    g_voice.say(won + " wins.");
  }
  emit("casual");
}

std::string casual_json() {
  const Casual &c = g_cas;
  std::ostringstream o;
  o << "{\"on\":" << (c.on ? "true" : "false");
  if (c.on) {
    o << ",\"mode\":" << q(c.mode) << ",\"fmt\":" << q(lg::mode_name(c.fmt.mode)) << ",\"laps\":" << c.fmt.laps
      << ",\"time_s\":" << num(c.fmt.time_s, 0) << ",\"cap_s\":" << num(c.fmt.cap_s, 0) << ",\"best_of\":" << c.best_of << ",\"races\":" << c.races
      << ",\"winner\":" << q(c.winner) << ",\"label\":" << q(casual_label()) << ",\"pilots\":[";
    for (size_t i = 0; i < c.pilots.size(); i++) {
      const auto &p = c.pilots[i];
      o << (i ? "," : "") << "{\"slot\":" << p.slot << ",\"id\":" << p.id << ",\"name\":" << q(p.name) << ",\"channel\":" << q(p.channel)
        << ",\"wins\":" << p.wins << ",\"pb\":" << num(p.pb, 3) << ",\"pb3\":" << num(p.pb3, 3) << "}";
    }
    o << "]";
  }
  o << "}";
  return o.str();
}

// ---- request bodies: flat JSON objects (the UI's JSON.stringify)
std::string jval(const std::string &j, const char *key) {  // a string's text, or a number / bool literal
  const std::string k = std::string("\"") + key + "\":";
  size_t p = j.find(k);
  if (p == std::string::npos) return {};
  p += k.size();
  if (p < j.size() && j[p] == '"') return jstr(j, key);
  size_t e = p;
  while (e < j.size() && j[e] != ',' && j[e] != '}' && j[e] != ']') e++;
  const std::string v = j.substr(p, e - p);
  return v == "true" ? "1" : v == "false" ? "0" : v == "null" ? "" : v;
}
lg::Fields body_fields(const std::string &j, std::initializer_list<const char *> keys) {
  lg::Fields f;
  for (const char *k : keys)
    if (jhas(j, k)) f.push_back({k, clean_name(jval(j, k))});
  return f;
}
std::string jlist(const std::string &j, const char *key) {  // the text inside "key":[...]
  const std::string k = std::string("\"") + key + "\":[";
  const size_t p = j.find(k);
  if (p == std::string::npos) return {};
  const size_t e = j.find(']', p);
  return j.substr(p + k.size(), e == std::string::npos ? std::string::npos : e - p - k.size());
}
std::vector<int64_t> jids(const std::string &j, const char *key) {
  std::vector<int64_t> v;
  const std::string s = jlist(j, key);
  for (const char *c = s.c_str(); *c;) {
    char *e;
    const long long x = std::strtoll(c, &e, 10);
    if (e == c) {
      c++;
      continue;
    }
    if (x > 0) v.push_back(x);
    c = e;
  }
  return v;
}
std::vector<std::string> jstrs(const std::string &j, const char *key) {
  std::vector<std::string> v;
  const std::string s = jlist(j, key);
  for (size_t p = s.find('"'); p != std::string::npos; p = s.find('"', p)) {
    const size_t e = s.find('"', p + 1);
    if (e == std::string::npos) break;
    v.push_back(s.substr(p + 1, e - p - 1));
    p = e + 1;
  }
  return v;
}
std::string heat_kind(const std::string &k) { return k == "main" || k == "practice" || k == "round" ? k : "qualifying"; }

// ---- backups of league.db: backups\ (backups_sim\) next to the exe. One automatic copy a day (the last 30 kept)
// plus any made with Back up now.
std::filesystem::path backup_dir() { return data_dir() / (g_app.sim ? L"backups_sim" : L"backups"); }
bool make_backup(const std::string &name, std::string &out_path, std::string &err) {
  std::error_code ec;
  std::filesystem::create_directories(backup_dir(), ec);
  const std::filesystem::path p = backup_dir() / name;
  out_path = narrow(p.wstring());
  return g_store.backup(out_path, err);
}
void daily_backup() {
  if (!g_store.is_open()) return;
  SYSTEMTIME t;
  GetLocalTime(&t);
  char name[48];
  std::snprintf(name, sizeof name, "league-auto-%04d-%02d-%02d.db", t.wYear, t.wMonth, t.wDay);
  std::error_code ec;
  if (std::filesystem::exists(backup_dir() / name, ec)) return;
  std::string path, err;
  if (make_backup(name, path, err)) KP_LOGI("league database backed up: %s", path.c_str());
  else KP_LOGW("league database backup failed: %s", err.c_str());
  std::vector<std::filesystem::path> autos;  // keep the newest 30 automatic copies
  for (const auto &e : std::filesystem::directory_iterator(backup_dir(), ec))
    if (e.path().filename().string().compare(0, 12, "league-auto-") == 0) autos.push_back(e.path());
  std::sort(autos.begin(), autos.end());
  for (size_t i = 0; i + 30 < autos.size(); i++) std::filesystem::remove(autos[i], ec);
}
std::string backups_json() {
  struct B {
    std::string name;
    uintmax_t size;
    int64_t t;
  };
  std::vector<B> v;
  std::error_code ec;
  for (const auto &e : std::filesystem::directory_iterator(backup_dir(), ec)) {
    if (e.path().extension() != ".db") continue;
    const auto ft = std::filesystem::last_write_time(e.path(), ec);
    v.push_back({e.path().filename().string(), std::filesystem::file_size(e.path(), ec),
                 static_cast<int64_t>(std::chrono::duration_cast<std::chrono::seconds>(ft.time_since_epoch()).count())});
  }
  std::sort(v.begin(), v.end(), [](const B &a, const B &b) { return a.t > b.t; });
  std::string o = "{\"folder\":" + q(narrow(backup_dir().wstring())) + ",\"files\":[";
  for (size_t i = 0; i < v.size() && i < 50; i++)
    o += (i ? ",{" : "{") + std::string("\"name\":") + q(v[i].name) + ",\"size\":" + std::to_string(v[i].size) + "}";
  return o + "]}";
}

// /api/db/pilots, /api/events..., /api/heats/..., /api/heat/unload
void league_api(bool get, bool post, const std::string &path, const std::string &body, std::string &status, std::string &out) {
  out = "{}";
  auto fail = [&](const char *code, const std::string &msg) {
    status = code;
    out = "{\"error\":" + q(msg) + "}";
  };
  if (!g_store.is_open()) return fail("503 Service Unavailable", "The league database is not available: " + g_store_error);
  auto id_of = [&](const char *prefix, std::string &rest) -> int64_t {
    const size_t n = std::strlen(prefix);
    if (path.compare(0, n, prefix) != 0) return 0;
    const char *s = path.c_str() + n;
    char *e;
    const long long v = std::strtoll(s, &e, 10);
    if (e == s || v <= 0) return 0;
    rest = e;
    return v;
  };
  const auto pilot_keys = {"name", "callsign", "club", "bands", "channel"};
  const auto event_keys = {"name", "date", "heat_size", "qual_mode", "qual_time_s", "main_mode", "main_laps", "status", "league_id",
                           "format", "rr_points", "qual_rounds"};
  const auto league_keys = {"name", "season", "points", "fastest_bonus", "basis"};
  std::string rest;
  int64_t id;

  if (get && path == "/api/db/pilots") {
    out = g_store.pilots_json();
    return;
  }
  // Replay: recent races, and one race with its passes (times from its start, which "started" gives to the ms)
  if (get && path.compare(0, 10, "/api/races") == 0 && (path.size() == 10 || path[10] == '?')) {
    const size_t p = path.find("limit=");
    out = g_store.races_json(p == std::string::npos ? 100 : std::atoi(path.c_str() + p + 6));
    return;
  }
  if (get && (id = id_of("/api/races/", rest)) && rest.empty()) {
    out = g_store.race_detail_json(id);
    if (out.empty()) return fail("404 Not Found", "No such race");
    return;
  }
  if (post && (id = id_of("/api/races/", rest)) && rest == "/reopen") {  // a saved race back into review (any race)
    std::string err;
    if (!rr_reopen_race(id, err)) return fail("409 Conflict", err);
    out = rr_json();
    return;
  }
  if (post && path == "/api/db/pilots") {
    const int64_t v = g_store.add_pilot(body_fields(body, pilot_keys));
    if (!v) return fail("400 Bad Request", "A pilot needs a name");
    out = "{\"id\":" + std::to_string(v) + "}";
    emit("league");
    return;
  }
  if (get && (id = id_of("/api/db/pilots/", rest)) && rest.empty()) {
    out = g_store.pilot_json(id);
    if (out == "null") return fail("404 Not Found", "No such pilot");
    return;
  }
  if (get && path == "/api/db/backups") {
    out = backups_json();
    return;
  }
  if (post && path == "/api/db/backup") {
    SYSTEMTIME t;
    GetLocalTime(&t);
    char name[48];
    std::snprintf(name, sizeof name, "league-%04d-%02d-%02d-%02d%02d%02d.db", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
    std::string p, err;
    if (!make_backup(name, p, err)) return fail("500 Internal Server Error", "Backup failed: " + err);
    KP_LOGI("league database backed up: %s", p.c_str());
    out = "{\"file\":" + q(p) + "}";
    return;
  }
  if (post && path == "/api/db/backups/open") {  // show the folder in Explorer (on this PC)
    std::error_code ec;
    std::filesystem::create_directories(backup_dir(), ec);
    ShellExecuteW(nullptr, L"open", backup_dir().wstring().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    return;
  }
  if (post && (id = id_of("/api/db/pilots/", rest))) {
    const bool ok = rest == "/remove" ? g_store.archive_pilot(id) : rest.empty() && g_store.update_pilot(id, body_fields(body, pilot_keys));
    if (!ok) return fail("400 Bad Request", "Not saved");
    emit("league");
    return;
  }
  if (get && path == "/api/events") {
    out = g_store.events_json();
    return;
  }
  if (post && path == "/api/events") {
    const int64_t v = g_store.add_event(body_fields(body, event_keys));
    if (!v) return fail("400 Bad Request", "An event needs a name");
    out = "{\"id\":" + std::to_string(v) + "}";
    emit("league");
    return;
  }
  if ((id = id_of("/api/events/", rest))) {
    if (get && rest.empty()) {
      out = g_store.event_json(id);
      if (out == "null") return fail("404 Not Found", "No such event");
      const int64_t loaded = g_heat.on && g_heat.heat.event_id == id ? g_heat.heat.id : 0;
      out.insert(out.size() - 1, ",\"loaded_heat\":" + std::to_string(loaded));
      return;
    }
    if (!post) return fail("405 Method Not Allowed", "POST");
    bool ok = true;
    if (rest.empty()) {
      ok = g_store.update_event(id, body_fields(body, event_keys));
    } else if (rest == "/remove") {
      if ((g_rr.phase == "racing" || g_rr.phase == "review") && g_rr.has_heat && g_rr.heat.event_id == id)
        return fail("409 Conflict", "A race of this event is running or waiting for review: confirm or discard it first");
      ok = g_store.remove_event(id);
      if (ok && g_heat.on && g_heat.heat.event_id == id) g_heat.on = false;
    } else if (rest == "/entrants") {
      ok = g_store.set_entrants(id, jids(body, "pilots"));
    } else if (rest == "/dq") {  // {"pilot": id, "on": bool}: out of the whole event
      const int64_t pid = static_cast<int64_t>(jnum(body, "pilot"));
      ok = g_store.set_dq(id, pid, jbool(body, "on"));
      if (ok) {
        g_store.resolve(id, planner());  // unraced bracket heats move on without them
        KP_LOGI("event %lld: pilot %lld %s", static_cast<long long>(id), static_cast<long long>(pid), jbool(body, "on") ? "disqualified" : "reinstated");
      }
    } else if (rest == "/generate") {
      // {"kind": ..., "rounds": N}: N rounds at once (each mixes the pilots against the rounds before it)
      const int rounds = std::clamp(static_cast<int>(jnum(body, "rounds", 1)), 1, 10);
      int k = 0;
      for (int r = 0; r < rounds; r++) {
        const int made = g_store.generate_round(id, heat_kind(jstr(body, "kind")), planner());
        if (!made) break;
        k += made;
      }
      if (!k) return fail("409 Conflict", "Add entrants to the event first");
      out = "{\"heats\":" + std::to_string(k) + "}";
    } else if (rest == "/bracket") {  // {"type": "double" | "single", "size": 0 | 4 | 8 | 16, "ace": bool}
      std::string err;
      const std::string type = jstr(body, "type") == "single" ? "single" : "double";
      const int k = g_store.generate_bracket(id, type, static_cast<int>(jnum(body, "size", 0)), !jhas(body, "ace") || jbool(body, "ace"),
                                             planner(), err);
      if (!k) return fail("409 Conflict", err);
      out = "{\"heats\":" + std::to_string(k) + "}";
      KP_LOGI("event %lld: %s bracket, %d heats", static_cast<long long>(id), type.c_str(), k);
    } else if (rest == "/bracket/remove") {
      std::string err;
      if (!g_store.remove_bracket(id, err)) return fail("409 Conflict", err.empty() ? g_store.last_error() : err);
      if (g_heat.on && g_heat.heat.event_id == id && g_heat.heat.kind == "main") g_heat.on = false;
    } else if (rest == "/heats") {
      const int64_t h = g_store.add_heat(id, heat_kind(jstr(body, "kind")), jids(body, "pilots"), planner());
      ok = h != 0;
      if (ok) out = "{\"id\":" + std::to_string(h) + "}";
    } else {
      return fail("404 Not Found", "Unknown");
    }
    if (!ok) return fail("400 Bad Request", "Not saved: " + g_store.last_error());
    emit("league");
    return;
  }
  if (post && (id = id_of("/api/heats/", rest))) {
    std::string err;
    bool ok = true;
    if (rest.empty()) {
      lg::Heat before;
      const bool had = g_store.heat(id, before);
      const auto ids = jids(body, "pilots");
      const auto chans = jstrs(body, "channels");
      ok = g_store.set_heat_pilots(id, ids, chans, planner());
      // a channel changed by hand: the pilot's from now on, in their other heats not yet raced too, and the slots
      // retune if one of those heats is loaded (after the race, if one is being flown)
      std::set<int64_t> touched;
      int carried = 0;
      if (ok && had && chans.size() == ids.size()) {
        for (size_t i = 0; i < ids.size(); i++) {
          const auto was = std::find_if(before.pilots.begin(), before.pilots.end(), [&](const lg::HeatPilot &p) { return p.pilot_id == ids[i]; });
          if (chans[i].empty() || channel_mhz(chans[i]) <= 0 || (was != before.pilots.end() && was->channel == chans[i])) continue;
          g_store.set_usual_channel(ids[i], chans[i]);
          touched.insert(id);
          for (int64_t h : g_store.carry_channel(id, ids[i], chans[i], planner())) touched.insert(h), carried++;
          KP_LOGI("heat %lld: pilot %lld on %s (their channel now; %d other heat%s changed)", static_cast<long long>(id),
                  static_cast<long long>(ids[i]), chans[i].c_str(), carried, carried == 1 ? "" : "s");
        }
      }
      bool retuned = false, later = false;
      if (g_heat.on && touched.count(g_heat.heat.id)) {
        if (g_flow.phase == "idle" || g_flow.phase == "finished") {
          std::string e2;
          retuned = load_heat(g_heat.heat.id, e2);
        } else {
          g_heat_retune = true;  // flow_tick loads it again once the race is over
          later = true;
        }
      }
      out = "{\"carried\":" + std::to_string(carried) + ",\"retuned\":" + (retuned ? "true" : "false") + ",\"later\":" + (later ? "true" : "false") + "}";
      if (!ok) return fail("400 Bad Request", "Not saved: " + g_store.last_error());
      emit("league");
      return;
    } else if (rest == "/remove") {
      if (g_heat.on && g_heat.heat.id == id) g_heat.on = false;
      ok = g_store.remove_heat(id);
    } else if (rest == "/load") {
      if (!load_heat(id, err)) return fail("409 Conflict", err);
    } else if (rest == "/reopen") {  // its confirmed result back into review (the Race page)
      if (!rr_reopen(id, err)) return fail("409 Conflict", err);
    } else if (rest == "/bracket_pilot") {  // {"replace": pilot | 0 (an empty place), "with": pilot | 0 (nobody)}
      if (!g_store.set_bracket_pilot(id, static_cast<int64_t>(jnum(body, "replace", 0)), static_cast<int64_t>(jnum(body, "with", 0)),
                                     planner(), err))
        return fail("409 Conflict", err);
      KP_LOGI("bracket heat %lld: pilot %lld -> %lld (by hand)", static_cast<long long>(id),
              static_cast<long long>(jnum(body, "replace", 0)), static_cast<long long>(jnum(body, "with", 0)));
    } else if (rest == "/bracket_reset") {  // back to the pilots the bracket gives
      if (!g_store.reset_bracket_heat(id, planner(), err)) return fail("409 Conflict", err);
    } else {
      return fail("404 Not Found", "Unknown");
    }
    if (!ok) return fail("400 Bad Request", "Not saved: " + g_store.last_error());
    emit("league");
    return;
  }
  if (get && path == "/api/leagues") {
    out = g_store.leagues_json();
    return;
  }
  if (post && path == "/api/leagues") {
    const int64_t v = g_store.add_league(body_fields(body, league_keys));
    if (!v) return fail("400 Bad Request", "A league needs a name");
    out = "{\"id\":" + std::to_string(v) + "}";
    emit("league");
    return;
  }
  if ((id = id_of("/api/leagues/", rest))) {
    if (get && rest.empty()) {
      out = g_store.league_json(id);
      if (out == "null") return fail("404 Not Found", "No such league");
      return;
    }
    if (!post) return fail("405 Method Not Allowed", "POST");
    const bool ok = rest == "/remove" ? g_store.remove_league(id) : rest.empty() && g_store.update_league(id, body_fields(body, league_keys));
    if (!ok) return fail("400 Bad Request", "Not saved");
    emit("league");
    return;
  }
  if (post && path == "/api/heat/unload") {
    g_heat.on = false;
    emit("heat");
    return;
  }
  fail("404 Not Found", "Unknown");
}
// @league-end
// @rx: void rh_apply() {}              // no RotorHazard in Play RX
// @rx: void apply_voice_settings() {}  // no voice in Play RX

// ---------------------------------------------------------------- JSON for the UI (engine thread)
int slot_no(const Slot &s) {
  for (int i = 1; i <= kMaxSlots; i++)
    if (g_app.slots[i].get() == &s) return i;
  return 0;
}
// A slot without a radio: waiting to open its adapter again after a fault (for 15 s), else none to be had, or it would not open
std::string no_radio_state(const Rx &rx) {
  if (rx.reconnecting && !g_app.adapters.empty() && now_ms() - rx.lost_ms < 15000) return "reconnecting";  // else it is gone
  return rx.error.empty() ? "no_adapter" : "error";
}

std::string slot_state(const Slot &s) {
  if (const int n = slot_no(s); n && net_video(n)) {  // video and timing from a feed node
    if (!g_net[n].connected()) return "net_error";
    return now_ms() - g_net[n].last_frame_ms() < 1500 ? "net_live" : "net_wait";
  }
  if (const int n = slot_no(s); n && ext_video(n)) {  // video from a USB device
    const arx::Capture &c = g_cap[n];
    if (!c.running()) return "usb_error";
    return now_ms() - c.last_frame_ms() < 1500 ? "usb_live" : "usb_wait";
  }
  if (const int n = slot_no(s); n && g_solo_idled[n]) return "paused";  // low latency: "pause other feeds"
  if (const int n = slot_no(s); n && analysing(n)) return "analyser";
  if (rh_only()) return "rotorhazard";
  if (g_settings.timing_only && s.lead > 0 && g_app.slots[s.lead] && g_app.slots[s.lead].get() != &s) {
    const Slot &l = *g_app.slots[s.lead];  // timed by another slot's adapter
    if (l.rx.opening) return l.rx.reconnecting ? "reconnecting" : "opening";
    if (!l.rx.radio) return no_radio_state(l.rx);
    return jbool(l.rx.status, "open") && jstr(l.rx.status, "rx_state") == "streaming" ? "timing" : "closed";
  }
  const std::string &j = s.rx.status;
  if (s.rx.opening) return s.rx.reconnecting ? "reconnecting" : "opening";
  if (g_settings.timing_only && s.rx.radio && jbool(j, "open") && jstr(j, "rx_state") == "streaming") return "timing";
  if (!s.rx.radio) return no_radio_state(s.rx);
  if (!jbool(j, "open")) return "closed";
  if (jbool(j, "locked")) return "locked";
  return jstr(j, "rx_state") == "streaming" ? "no_signal" : jstr(j, "rx_state");
}

// Timing only: why pilot n has no adapter when it heads a group of its own (its channel is too far from every
// other pilot's to share an adapter). "" when that is not the case.
std::string share_note(int n) {
  const Slot *s = g_app.slots[n].get();
  if (rh_only()) return "";
  if (net_video(n)) return "";
  if (s && active(n) && ext_video(n) && !g_settings.timing_only) {
    if (g_settings.rh_on) return "";
    if (!s->rx.radio && !s->rx.opening && g_pin[n].empty()) return "Video from a USB device. No adapter is free to time this pilot's laps: plug in another adapter, use RotorHazard, or add laps by hand.";
  }
  if (s && active(n) && !g_pin[n].empty() && !s->rx.radio && !s->rx.opening && !(g_settings.timing_only && s->lead != 0 && s->lead != n)) {
    if (!adapter_by_id(g_pin[n]))
      return "Waiting for its chosen adapter \"" + adapter_label(g_pin[n]) + "\" (not plugged in, or in another USB port). Or set Adapter to Auto.";
    return "Waiting for its chosen adapter \"" + adapter_label(g_pin[n]) + "\" to be free.";
  }
  if (!g_settings.timing_only || !s || parked(n) || s->lead <= 0) return "";
  if (s->lead != n) {  // timed with another pilot: that pair's adapter is the missing one
    const std::string w = share_note(s->lead);
    return w.empty() ? "" : "Timed together with " + g_app.slots[s->lead]->ch() + ". " + w;
  }
  if (s->rx.radio || s->rx.opening) return "";
  int best = 0;
  double gap = 1e9;
  for (int i = 1; i <= kMaxSlots; i++)
    if (i != n && active(i) && std::fabs(g_app.slots[i]->mhz - s->mhz) < gap) gap = std::fabs(g_app.slots[i]->mhz - s->mhz), best = i;
  if (!best) return "";
  if (gap * 1e6 > timing_span_hz())
    return s->ch() + " is " + std::to_string(static_cast<int>(gap + 0.5)) + " MHz from the nearest pilot (" + g_app.slots[best]->ch() +
           "): too far apart to share an adapter (up to " + std::to_string(static_cast<int>(timing_span_hz() / 1e6)) + " MHz). Use neighbouring channels, or plug in another adapter.";
  // close to another pilot, but that adapter already covers as much of the band as it can
  std::string grp;
  int in_grp = 0;
  const int ld = g_app.slots[best]->lead;
  for (int i = 1; i <= kMaxSlots; i++)
    if (active(i) && g_app.slots[i]->lead == ld && ld > 0) grp += (grp.empty() ? "" : " + ") + g_app.slots[i]->ch(), in_grp++;
  if (in_grp >= kp::Radio::kMaxTimed)
    return "The adapter timing " + grp + " has " + std::to_string(in_grp) + " pilots, the most it can time. Plug in another adapter.";
  return "The adapter timing " + (grp.empty() ? g_app.slots[best]->ch() : grp) + " already covers as much of the band as it can (" + std::to_string(static_cast<int>(timing_span_hz() / 1e6)) + " MHz). " +
         "Plug in another adapter, or move pilots onto channels closer together.";
}

// ---- USB check (Settings -> Receivers): how well each open adapter's USB stream keeps up on this PC ----
// Start: a snapshot of every streaming adapter's counters; while it runs and after: the change since then, against
// what the chip sent (fs / 8192 banks a second). Nothing is stopped or retuned: it measures the streams as they are.
// The report line is for users to send in (controller, power, rate, recovery switch, per-adapter results).
struct UsbCheckAdapter {
  std::string id, name, controller;
  bool usb3 = false;
  int slot = 0;
  double rx_banks = 0, restarts = 0, unwedged = 0, mid_drops = 0, start_drops = 0;  // at the start
};
struct UsbCheck {
  bool ran = false;
  int64_t t0_ms = 0, t_end_ms = 0;
  std::vector<UsbCheckAdapter> adapters;
  arx::PowerInfo power;
  std::string cpu;
} g_usbcheck;

void usb_check_start(int seconds) {
  UsbCheck c;
  c.ran = true;
  c.t0_ms = now_ms();
  c.t_end_ms = c.t0_ms + seconds * 1000LL;
  c.power = arx::power_info();
  c.cpu = arx::cpu_name();
  for (int i = 1; i <= kMaxSlots; i++) {
    Slot *s = g_app.slots[i].get();
    if (!s || !s->rx.radio || s->rx.opening || s->rx.adapter.empty()) continue;
    UsbCheckAdapter a;
    a.id = s->rx.adapter;
    a.slot = i;
    const std::string &j = s->rx.status;
    a.usb3 = jbool(j, "usb3");
    a.rx_banks = jnum(j, "rx_banks");
    a.restarts = jnum(j, "restarts");
    a.unwedged = jnum(j, "unwedged");
    a.mid_drops = jnum(j, "mid_drops");
    a.start_drops = jnum(j, "start_drops");
    {
      std::lock_guard<std::mutex> l(g_app.adapters_m);
      for (const auto &ad : g_app.adapters)
        if (ad.id() == a.id) {
          a.name = ad.name;
          a.controller = arx::usb_controller(ad.vid, ad.pid, ad.port);
        }
    }
    c.adapters.push_back(a);
  }
  g_usbcheck = std::move(c);
  KP_LOGI("USB check: %d s, %zu adapter(s)", seconds, g_usbcheck.adapters.size());
}

std::string usb_check_json() {
  const UsbCheck &c = g_usbcheck;
  const int64_t now = now_ms();
  const bool running = c.ran && now < c.t_end_ms;
  const double secs = c.ran ? (std::min(now, c.t_end_ms) - c.t0_ms) / 1000.0 : 0;
  std::ostringstream o, line;
  char buf[256];
#ifdef _WIN32
  const char *os = "Windows";
#elif defined(__APPLE__)
  const char *os = "macOS";
#else
  const char *os = "Linux";
#endif
  line << kProduct << " " << kVersion << " | " << os;
  if (!c.cpu.empty()) line << " | " << c.cpu;
  if (!c.power.source.empty()) line << " | " << c.power.source;
  if (!c.power.plan.empty()) line << ", plan " << c.power.plan;
  if (!c.power.mode.empty()) line << ", mode " << c.power.mode;
  line << " | " << g_settings.msps << " MS/s, USB 3 recovery " << (g_settings.usb3_recovery ? "on" : "off") << " | " << std::fixed
       << std::setprecision(0) << secs << " s";
  o << "{\"ran\":" << (c.ran ? "true" : "false") << ",\"running\":" << (running ? "true" : "false")
    << ",\"seconds\":" << secs << ",\"left\":" << (running ? (c.t_end_ms - now) / 1000.0 : 0)
    << ",\"power\":" << q(c.power.source) << ",\"plan\":" << q(c.power.plan) << ",\"mode\":" << q(c.power.mode)
    << ",\"cpu\":" << q(c.cpu) << ",\"adapters\":[";
  bool first = true;
  for (const auto &a : c.adapters) {
    Slot *s = a.slot >= 1 && a.slot <= kMaxSlots ? g_app.slots[a.slot].get() : nullptr;
    const bool same = s && s->rx.radio && !s->rx.opening && s->rx.adapter == a.id;
    const std::string j = same ? s->rx.status : std::string();
    const double fs = jnum(j, "fs");
    const bool gapped = jbool(j, "gapped");
    const double got = same ? jnum(j, "rx_banks") - a.rx_banks : 0;
    const double expect = fs > 0 && !gapped ? fs / 8192.0 * secs : 0;
    const double pct = expect > 0 ? std::min(100.0, 100.0 * got / expect) : -1;
    const double restarts = same ? jnum(j, "restarts") - a.restarts : 0;
    const double unwedged = same ? jnum(j, "unwedged") - a.unwedged : 0;
    const double drops = same ? jnum(j, "mid_drops") - a.mid_drops + jnum(j, "start_drops") - a.start_drops : 0;
    const std::string fault = jstr(j, "last_fault");
    const std::string label = g_adapter_names.count(a.id) ? g_adapter_names[a.id] : std::string();
    o << (first ? "" : ",") << "{\"id\":" << q(a.id) << ",\"name\":" << q(a.name) << ",\"label\":" << q(label)
      << ",\"slot\":" << a.slot << ",\"usb3\":" << (a.usb3 ? "true" : "false") << ",\"controller\":" << q(a.controller)
      << ",\"streaming\":" << (same && jstr(j, "rx_state") == "streaming" ? "true" : "false")
      << ",\"gone\":" << (same ? "false" : "true") << ",\"gapped\":" << (gapped ? "true" : "false")
      << ",\"fs\":" << fs << ",\"pct\":" << pct << ",\"restarts\":" << restarts << ",\"unwedged\":" << unwedged
      << ",\"drops\":" << drops << ",\"last_fault\":" << q(fault) << "}";
    first = false;
    line << "\n  " << a.id << (kRx ? " (feed " : " (pilot ") << a.slot << ") USB " << (a.usb3 ? "3" : "2");
    if (!a.controller.empty()) line << ", " << a.controller;
    if (!same) {
      line << ": adapter released during the check";
      continue;
    }
    if (pct >= 0) {
      std::snprintf(buf, sizeof buf, ": %.1f%% of samples", pct);
      line << buf;
    } else {
      line << (gapped ? ": gapped (timing only)" : ": not streaming");
    }
    line << ", " << static_cast<long long>(restarts) << " restarts, " << static_cast<long long>(drops) << " banks dropped, "
         << static_cast<long long>(unwedged) << " lockups freed";
    if (!fault.empty() && restarts > 0) line << ", last fault: " << fault;
  }
  if (c.ran && c.adapters.empty()) line << "\n  no adapter was open when the check started";
  o << "],\"report\":" << q(c.ran ? line.str() : std::string()) << "}";
  return o.str();
}

std::string state_json() {
  std::ostringstream o;
  o << "{\"edition\":" << q(kRx ? "rx" : "league") << ",\"product\":" << q(kProduct)
    << ",\"version\":" << q(kVersion)
#ifdef _WIN32
    << ",\"platform\":\"windows\""
#elif defined(__APPLE__)
    << ",\"platform\":\"mac\""
#else
    << ",\"platform\":\"linux\",\"headless\":" << (g_headless ? "true" : "false")
#endif
    << ",\"sim\":" << (g_app.sim ? "true" : "false") << ",\"port\":" << g_feeds.port()
    << ",\"lan\":" << (g_app.lan ? "true" : "false") << ",\"feed_error\":" << q(g_app.feed_error)
    << ",\"host\":" << q(g_settings.node_name.empty() ? host_name() : g_settings.node_name) << ",\"ips\":[" << ips_json() << "]"
    << ",\"dvr\":" << g_dvr.brief_json()
    << ",\"usb_busy\":" << (g_app.usb_busy ? "true" : "false") << ",\"adapters\":[";
  for (size_t k = 0; k < g_app.adapters.size(); k++) {
    const auto &a = g_app.adapters[k];
    std::string user = "free";
    for (int i = 1; i <= kMaxSlots; i++)
      if (g_app.slots[i] && g_app.slots[i]->rx.adapter == a.id()) user = parked(i) ? "spare" : "pilot " + std::to_string(i);
    if (g_app.scanner.adapter == a.id()) user = "scan";
    for (int i = 1; i <= kMaxSlots; i++)
      if (active(i) && g_pin[i] == a.id() && user != "pilot " + std::to_string(i)) user += " (chosen by pilot " + std::to_string(i) + ")";
    o << (k ? "," : "") << "{\"id\":" << q(a.id()) << ",\"name\":" << q(a.name)
      << ",\"label\":" << q(g_adapter_names.count(a.id()) ? g_adapter_names[a.id()] : std::string())
      << ",\"usb3\":" << (a.superspeed ? "true" : "false") << ",\"user\":" << q(user);
    for (const auto &p : g_app.driver_problems)  // on Windows' Wi-Fi driver: the package to remove
      if (p.port == a.port) { o << ",\"driver\":" << q(p.inf.empty() ? p.service : p.inf); break; }
    o << "}";
  }
  o << "],\"driver_problems\":[";
  for (size_t k = 0; k < g_app.driver_problems.size(); k++) {
    const auto &p = g_app.driver_problems[k];
    o << (k ? "," : "") << "{\"name\":" << q(p.name) << ",\"inf\":" << q(p.inf) << ",\"service\":" << q(p.service)
      << ",\"port\":" << q(p.port) << "}";
  }
  o << "],\"receiver_infs\":[";
  for (size_t k = 0; k < g_app.receiver_infs.size(); k++) o << (k ? "," : "") << q(g_app.receiver_infs[k]);
  o << "],\"slots\":[";
  for (int i = 1; i <= kMaxSlots; i++) {
    const Slot *s = g_app.slots[i].get();
    if (parked(i)) s = nullptr;  // a warm spare: not shown
    o << (i > 1 ? "," : "") << "{\"slot\":" << i << ",\"used\":" << (s ? "true" : "false");
    if (s) {
      const std::string &j = s->rx.status;
      o << ",\"name\":" << q(s->name) << ",\"pilot_id\":" << s->pilot_id << ",\"mhz\":" << num(s->mhz) << ",\"channel\":" << q(s->ch())
        << ",\"system\":" << q(kp::kind_name(s->kind))
        << ",\"state\":" << q(slot_state(*s)) << ",\"error\":" << q(s->rx.error)
        << ",\"adapter\":" << q(g_settings.timing_only && s->lead > 0 && s->lead != i && g_app.slots[s->lead] ? g_app.slots[s->lead]->rx.adapter : s->rx.adapter)
        << ",\"timing_only\":" << (g_settings.timing_only ? "true" : "false") << ",\"timed_by\":" << (g_settings.timing_only ? s->lead : 0)
        << ",\"video_name\":" << q(g_vsrc[i].empty() ? "" : capture_name(g_vsrc[i])) << ",\"video_format\":" << q(g_vsrc[i].empty() ? "" : net_video(i) ? net_format(i) : g_cap[i].format())
        << ",\"video_error\":" << q(net_video(i) ? g_net[i].error() : g_vsrc[i].empty() || g_cap[i].running() ? "" : g_cap[i].error())
        << ",\"node_streams\":" << g_feeds.node_clients(i) << ",\"node_lent\":" << (g_node_key[i].empty() ? "false" : "true")
        << ",\"share_note\":" << q(share_note(i)) << ",\"pin\":" << q(g_pin[i]) << ",\"video\":" << q(g_vsrc[i])
        << ",\"shape\":" << g_shape[i] << ",\"wide\":" << (g_wide[i].load() ? "true" : "false") << ",\"wide_signal\":" << num(jnum(j, "wide", -1), 0)
        << ",\"fps\":" << num(jnum(j, "fps"), 0) << ",\"lock\":" << num(jnum(j, "lock"), 2)
        << ",\"std\":" << q(jstr(j, "std")) << ",\"colour\":" << (jbool(j, "colour") ? "true" : "false")
        << ",\"gain_db\":" << num(s->gain_applied, 0) << ",\"url\":" << q(g_feeds.url(i))
        << ",\"ab\":{\"on\":" << (jbool(j, "combine") ? "true" : "false") << ",\"fused\":" << num(jnum(j, "fused", 0), 2) << ",\"snr_a\":" << num(jnum(j, "snr_a", -99), 1)
        << ",\"snr_b\":" << num(jnum(j, "snr_b", -99), 1) << ",\"snr_c\":" << num(jnum(j, "snr_c", -99), 1)
        << ",\"b_share\":" << num(jnum(j, "b_share"), 2) << ",\"a_fade\":" << num(jnum(j, "a_fade"), 3)
        << ",\"rescued\":" << num(jnum(j, "rescued"), 2) << ",\"coherence\":" << num(jnum(j, "coherence"), 2) << "}";
        if (s->kind == kp::Kind::Hdz)  // HDZero: its signal quality (EVM, more negative is better) and the gain it runs at
          o << ",\"hdz\":{\"evm\":" << num(jnum(j, "evm_db"), 1) << ",\"gain\":" << num(jnum(j, "gain_db", -1), 0)
            << ",\"level\":" << num(jnum(j, "level"), 0) << ",\"sync\":" << (jbool(j, "sync") ? "true" : "false")
            << ",\"fc\":" << q(jstr(j, "fc")) << "}";
        o << ",\"glitches\":{\"restarts\":" << num(jnum(j, "restarts"), 0) << ",\"rephases\":" << num(jnum(j, "rephases"), 0)
          << ",\"lost\":" << num(jnum(j, "losses"), 0) << ",\"clicks\":" << num(jnum(j, "clicks_repaired"), 0) << ",\"mended\":" << num(jnum(j, "lines_kept"), 0) << "}";
        if (!kRx) o << slot_quad_json(i);  // the pilot's quad (its gate timing)  // @league-line
    }
    o << "}";
  }
  o << "],\"scan\":{\"running\":" << (g_app.scan_running ? "true" : "false")
    << ",\"step\":" << num(jnum(g_app.scanner.status, "scan_step"), 0)
    << ",\"steps\":" << num(jnum(g_app.scanner.status, "scan_steps"), 0)
    << ",\"spare\":" << (scan_possible() ? "true" : "false") << ",\"found\":[";
  for (size_t k = 0; k < g_app.found.size(); k++) {
    const auto &p = g_app.found[k];
    o << (k ? "," : "") << "{\"name\":" << q(p.name) << ",\"mhz\":" << num(p.mhz) << ",\"std\":" << q(p.std_name)
      << ",\"snr\":" << num(p.snr_db) << "}";
  }
  // low latency window (Windows): which slot it shows (0 = closed) and how it is going
  std::string lowlat = "{\"supported\":false,\"slot\":0}";
#ifdef _WIN32
  {
    const auto ls = g_lowlat.stats();
    lowlat = "{\"supported\":true,\"slot\":" + std::to_string(g_lowlat.slot()) + ",\"tearing\":" + (ls.tearing ? "true" : "false") +
             ",\"fullscreen\":" + (ls.direct ? "true" : "false") + ",\"presents\":" + num(ls.presents_s, 0) +
             ",\"lines\":" + num(ls.lines_s, 0) + ",\"age_ms\":" + num(ls.age_ms, 2) + ",\"age_max_ms\":" + num(ls.age_max_ms, 2) +
             ",\"solo\":" + (g_settings.lowlat_solo ? "true" : "false") + ",\"error\":" + q(ls.error) + "}";
  }
#endif
  {
    std::lock_guard<std::mutex> l(g_log.m);
    // @league-begin
    o << "]},\"log_seq\":" << g_log.seq << ",\"heat\":" << heat_json() << ",\"league_db\":"
      << (kRx ? "false" : g_store.is_open() ? "true" : "false") << ",\"league_error\":" << q(g_store_error) << ",\"casual\":" << casual_json() << ",\"session\":" << session_json() << ",\"rh\":" << rh_json() << ",\"trackside\":" << g_live.status_json()
    // @league-end
    // @rx: o << "]},\"log_seq\":" << g_log.seq << ",\"trackside\":" << g_live.status_json()
#ifdef _WIN32
    << ",\"vcam\":{\"supported\":true,\"error\":" << q(g_vcam.error()) << "}"
#else
    << ",\"vcam\":{\"supported\":false,\"error\":\"\"}"
#endif
    << ",\"lowlat\":" << lowlat
    << "}";
  }
  return o.str();
}

std::string log_json(uint64_t since) {
  std::lock_guard<std::mutex> l(g_log.m);
  std::ostringstream o;
  o << "{\"seq\":" << g_log.seq << ",\"lines\":[";
  const uint64_t first = g_log.seq - g_log.lines.size() + 1;  // number of lines.front()
  bool comma = false;
  for (size_t i = 0; i < g_log.lines.size(); i++)
    if (first + i > since) {
      o << (comma ? "," : "") << q(g_log.lines[i]);
      comma = true;
    }
  o << "]}";
  return o.str();
}

std::string channels_json() {
  std::ostringstream o;
  o << "[";
  const auto &ch = kp::fpv_channels();
  for (size_t i = 0; i < ch.size(); i++)
    o << (i ? "," : "") << "{\"name\":" << q(ch[i].name) << ",\"band\":\"" << ch[i].name[0] << "\",\"mhz\":" << num(ch[i].mhz, 0) << "}";
  o << "]";
  return o.str();
}

// ---------------------------------------------------------------- HTTP (server threads)
// Run fn on the engine thread and wait for it (engine state is only touched there). false: engine busy/gone.
bool engine_call(const std::function<void()> &fn) {
  if (!g_engine) return false;
  DWORD_PTR r = 0;
  return SendMessageTimeoutW(g_engine, WM_APP_CALL, 0, reinterpret_cast<LPARAM>(&fn), SMTO_BLOCK | SMTO_ABORTIFHUNG,
                             5000, &r) != 0;
}

const char *content_type(const std::string &path) {
  const std::string ext = path.substr(path.find_last_of('.') + 1);
  if (ext == "html") return "text/html; charset=utf-8";
  if (ext == "css") return "text/css; charset=utf-8";
  if (ext == "js") return "text/javascript; charset=utf-8";
  if (ext == "svg") return "image/svg+xml";
  if (ext == "png") return "image/png";
  if (ext == "ico") return "image/x-icon";
  if (ext == "json") return "application/json";
  if (ext == "mp4") return "video/mp4";  // keepawake.mp4: the field page keeps a phone's screen on with it  // @league-line
  if (ext == "webmanifest") return "application/manifest+json";
  return "application/octet-stream";
}

// A file from the web folder (read on every request, so the UI can be edited without a rebuild).
bool serve_file(const std::string &rel, std::string &type, std::string &out) {
  if (rel.empty() || rel[0] == '/' || rel.find("..") != std::string::npos || rel.find(':') != std::string::npos || rel.find('\\') != std::string::npos)
    return false;
  std::ifstream f(g_app.web_dir / std::filesystem::path(rel), std::ios::binary);
  if (!f) return false;
  std::ostringstream ss;
  ss << f.rdbuf();
  out = ss.str();
  type = content_type(rel);
  return true;
}

// ---------------------------------------------------------------- the DVR (src/dvr): settings, folder, API
std::filesystem::path dvr_folder() {
  if (!g_settings.dvr_dir.empty()) return std::filesystem::path(widen(g_settings.dvr_dir));
  if (g_app.sim) return std::filesystem::path(exe_dir()) / L"dvr";  // the simulator keeps out of Videos
#ifdef _WIN32
  PWSTR v = nullptr;
  std::filesystem::path p;
  if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Videos, 0, nullptr, &v)) && v) p = std::filesystem::path(v) / (kRx ? L"Play RX" : L"Play League");
  else p = data_dir() / L"DVR";
  CoTaskMemFree(v);
  return p;
#else
#ifdef __APPLE__
  return std::filesystem::path(home_dir()) / "Movies" / (kRx ? "Play RX" : "Play League");  // the Mac's Movies folder
#else
  return std::filesystem::path(home_dir()) / "Videos" / (kRx ? "play-rx" : "play-league");  // ~/Videos/play-league
#endif
#endif
}
void vcam_apply() {  // only the cameras switched on are listed in other programs
#ifdef _WIN32
  const uint32_t m = static_cast<uint32_t>(g_settings.vcam_mask);
  if (g_vcam.cameras(m)) {
    std::string on;
    for (int n = 1; n <= 8; n++)
      if (m >> n & 1) on += (on.empty() ? "" : ",") + std::to_string(n);
    KP_LOGI("virtual cameras: %s", on.empty() ? "none" : (std::string(kProduct) + " Pilot " + on).c_str());
  } else KP_LOGW("virtual cameras: %s", g_vcam.error().c_str());
#endif
}
void live_apply() {
  g_live.configure(g_settings.ts_on, g_settings.ts_host, g_settings.ts_port, g_settings.ts_fps, g_settings.ts_kbps, g_settings.ts_bars);
}
void dvr_apply() {
  const double mbps = dvr_quality_mbps(g_settings.dvr_quality);  // 0 = custom
  g_dvr.set_hold(g_settings.dvr_hold_s);
  g_dvr.configure(dvr_folder(), g_settings.dvr_max_gb, g_settings.dvr_on && !g_settings.node_mode,  // a feed node records nothing (the race PC does)
                  mbps > 0 ? mbps : g_settings.dvr_mbps, mbps > 0);
  KP_LOGI("dvr: %s, %s, limit %.0f GB, %s %.1f Mbit/s", g_settings.dvr_on ? "recording" : "off", narrow(dvr_folder().wstring()).c_str(), g_settings.dvr_max_gb,
          g_settings.dvr_quality.c_str(), mbps > 0 ? mbps : g_settings.dvr_mbps);
}
// @league-begin
std::string url_path(const std::string &rel) {  // a recording's /dvr/ address
  static const char *hex = "0123456789ABCDEF";
  std::string o = "/dvr/";
  for (unsigned char c : rel) {
    if (std::isalnum(c) || c == '/' || c == '-' || c == '_' || c == '.') o += static_cast<char>(c);
    else o += '%', o += hex[c >> 4], o += hex[c & 15];
  }
  return o;
}
// @league-end
// Pick a folder (the Windows folder dialog, on a thread of its own: COM single-threaded there)
#ifndef _WIN32
// macOS: Finder's folder chooser through AppleScript (runs on its own, so no Cocoa main-thread juggling here)
std::string pick_folder(const std::string &start) {
#ifdef __linux__
  (void)start;
  return {};  // headless: no folder dialog
#endif
  std::string esc;
  for (char c : start) esc += c == '"' || c == '\\' ? std::string("\\") + c : std::string(1, c);
  std::string script = "POSIX path of (choose folder with prompt \"Where should recordings go?\"";
  if (!start.empty()) script += " default location (POSIX file \"" + esc + "\")";
  script += ")";
  std::string cmd = "/usr/bin/osascript -e '";
  for (char c : script) cmd += c == '\'' ? std::string("'\\''") : std::string(1, c);
  cmd += "' 2>/dev/null";
  std::string picked;
  if (FILE *p = popen(cmd.c_str(), "r")) {
    char b[1024];
    while (fgets(b, sizeof b, p)) picked += b;
    pclose(p);
  }
  while (!picked.empty() && (picked.back() == '\n' || picked.back() == '\r')) picked.pop_back();
  if (picked.size() > 1 && picked.back() == '/') picked.pop_back();
  return picked;
}
#else
std::string pick_folder(const std::string &start) {
  std::string picked;
  std::thread t([&] {
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    IFileOpenDialog *d = nullptr;
    if (SUCCEEDED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&d)))) {
      DWORD o = 0;
      d->GetOptions(&o);
      d->SetOptions(o | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM);
      d->SetTitle(L"Where should recordings go?");
      IShellItem *si = nullptr;
      if (!start.empty() && SUCCEEDED(SHCreateItemFromParsingName(widen(start).c_str(), nullptr, IID_PPV_ARGS(&si)))) {
        d->SetFolder(si);
        si->Release();
      }
      if (SUCCEEDED(d->Show(nullptr))) {
        IShellItem *r = nullptr;
        if (SUCCEEDED(d->GetResult(&r))) {
          PWSTR p = nullptr;
          if (SUCCEEDED(r->GetDisplayName(SIGDN_FILESYSPATH, &p)) && p) picked = narrow(p), CoTaskMemFree(p);
          r->Release();
        }
      }
      d->Release();
    }
    CoUninitialize();
  });
  t.join();
  return picked;
}
#endif
// @league-begin
// ---- field Wi-Fi (portable mode, a Raspberry Pi): the Pi's own hotspot when no known Wi-Fi is around. The work is
// done by /opt/play-league/field-wifi.sh (linux/install.sh lets this app run it through sudo without a password).
//   GET  /api/wifi                 {"supported", "mode": hotspot|home|off, "ssid", "password", "home", "address", ...}
//   POST /api/wifi/hotspot | /api/wifi/home   switch (in the background: the asking device usually loses the link)
//   GET  /api/wifi/qr/join | /api/wifi/qr/page   QR codes (SVG): join the hotspot / open the field page
#ifdef __linux__
std::string run_out(const std::string &cmd) {  // a command's output (stdout only)
  std::string o;
  // a Linux PC has no field Wi-Fi (linux/install.sh sets it up on a Raspberry Pi only): don't bother sudo about it
  if (cmd.rfind(kFieldWifi, 0) == 0 && access("/opt/play-league/field-wifi.sh", F_OK) != 0) return o;
  if (FILE *p = popen((cmd + " 2>/dev/null").c_str(), "r")) {
    char b[1024];
    size_t n;
    while ((n = fread(b, 1, sizeof b, p)) > 0) o.append(b, n);
    pclose(p);
  }
  return o;
}
std::string shq(const std::string &s) {  // one shell argument, single-quoted
  std::string o = "'";
  for (char c : s) o += c == '\'' ? std::string("'\\''") : std::string(1, c);
  return o + "'";
}
#endif
bool wifi_api(bool get, bool post, const std::string &path, const std::string &body, std::string &type, std::string &status, std::string &out) {
#ifdef __linux__
  if (get && path == "/api/wifi") {
    out = run_out(std::string(kFieldWifi) + " status");
    while (!out.empty() && (out.back() == '\n' || out.back() == '\r')) out.pop_back();
    if (out.empty() || out[0] != '{') out = "{\"supported\":false,\"error\":\"field-wifi.sh did not answer (install with linux/install.sh)\"}";
    return true;
  }
  if (get && path == "/api/wifi/log") {  // the last 15 min of Wi-Fi events (hotspot starts, phones joining): diagnostics
    type = "text/plain; charset=utf-8";
    out = run_out(std::string(kFieldWifi) + " log");
    if (out.empty()) out = "field-wifi.sh gave no log (install with linux/install.sh)\n";
    return true;
  }
  if (post && (path == "/api/wifi/hotspot" || path == "/api/wifi/home")) {
    std::string to = path.substr(10);
    // diagnostics: {"how": hostapd | hostapd-clean | hostapd-plain | nm} tries one way of running the hotspot
    // {"ps": on|off} Wi-Fi power saving, {"bt": on|off} Bluetooth meanwhile, {"ch": 1..13} the channel
    const std::string how = jstr(body, "how");
    if (to == "hotspot" && (how == "hostapd" || how == "hostapd-clean" || how == "hostapd-plain" || how == "nm")) to += " " + how;
    if (to.compare(0, 7, "hotspot") == 0) {
      for (const char *k : {"ps", "bt"}) {
        const std::string v = jstr(body, k);
        if (v == "on" || v == "off") to += std::string(" ") + k + "=" + v;
      }
      const std::string ch = jstr(body, "ch");
      const int c = ch.empty() ? 0 : std::atoi(ch.c_str());
      if (c >= 1 && c <= 13) to += " ch=" + std::to_string(c);
    }
    KP_LOGI("field Wi-Fi: switching to %s", to.compare(0, 7, "hotspot") == 0 ? ("the Pi's own hotspot " + how).c_str() : "a known Wi-Fi");
    std::thread([to] { run_out(std::string(kFieldWifi) + " " + to); }).detach();
    out = "{\"switching\":" + q(to) + "}";
    return true;
  }
  // diagnostics: the default way to run the hotspot {"how": ...}; the Wi-Fi chip firmware {"fw": minimal | standard}
  if (post && path == "/api/wifi/how") {
    const std::string how = jstr(body, "how");
    if (how != "hostapd" && how != "hostapd-clean" && how != "hostapd-plain" && how != "nm") {
      status = "400 Bad Request";
      out = "{\"error\":\"how: hostapd | hostapd-clean | hostapd-plain | nm\"}";
      return true;
    }
    run_out(std::string(kFieldWifi) + " how " + how);
    out = "{\"how\":" + q(how) + "}";
    return true;
  }
  if (post && path == "/api/wifi/defaults") {  // diagnostics: the hotspot's defaults {"ps", "bt", "ch"} (see above)
    std::string args;
    for (const char *k : {"ps", "bt"}) {
      const std::string v = jstr(body, k);
      if (v == "on" || v == "off") args += std::string(" ") + k + "=" + v;
    }
    const std::string ch = jstr(body, "ch");
    const int c = ch.empty() ? 0 : std::atoi(ch.c_str());
    if (c >= 1 && c <= 13) args += " ch=" + std::to_string(c);
    if (args.empty()) {
      status = "400 Bad Request";
      out = "{\"error\":\"ps: on|off, bt: on|off, ch: 1..13\"}";
      return true;
    }
    run_out(std::string(kFieldWifi) + " set" + args);
    out = "{\"set\":" + q(args.substr(1)) + "}";
    return true;
  }
  if (post && path == "/api/wifi/buzz") {  // test the buzzer: {"n": "1".."9", "kind": "short" | "long"}
    const std::string n = jstr(body, "n"), kind = jstr(body, "kind");
    const int c = n.empty() ? 1 : std::atoi(n.c_str());
    const std::string args = " buzz " + std::to_string(c >= 1 && c <= 9 ? c : 1) + (kind == "long" ? " long" : " short");
    std::thread([args] { run_out(std::string(kFieldWifi) + args); }).detach();
    out = "{\"buzz\":" + q(args.substr(6)) + "}";
    return true;
  }
  if (post && path == "/api/wifi/buzz_pin") {  // the buzzer's GPIO pin (BCM number 0..27), or {"pin": "off"}
    const std::string p = jstr(body, "pin");
    const int c = p.empty() ? -1 : std::atoi(p.c_str());
    if (p != "off" && (p.empty() || p.find_first_not_of("0123456789") != std::string::npos || c > 27)) {
      status = "400 Bad Request";
      out = "{\"error\":\"pin: 0..27 (BCM GPIO number) or off\"}";
      return true;
    }
    run_out(std::string(kFieldWifi) + " set buzz=" + (p == "off" ? std::string("off") : std::to_string(c)));
    out = "{\"buzz_pin\":" + q(p == "off" ? p : std::to_string(c)) + "}";
    return true;
  }
  if (post && path == "/api/wifi/reboot") {  // diagnostics: restart the Pi (a new Wi-Fi chip firmware loads at start)
    KP_LOGI("field Wi-Fi: restarting the Pi (asked for)");
    std::thread([] { run_out(std::string(kFieldWifi) + " reboot"); }).detach();
    out = "{\"rebooting\":true}";
    return true;
  }
  if (post && path == "/api/wifi/firmware") {
    const std::string fw = jstr(body, "fw");
    if (fw != "minimal" && fw != "standard") {
      status = "400 Bad Request";
      out = "{\"error\":\"fw: minimal | standard\"}";
      return true;
    }
    KP_LOGI("field Wi-Fi: Wi-Fi chip firmware -> %s", fw.c_str());
    std::thread([fw] { run_out(std::string(kFieldWifi) + " firmware " + fw); }).detach();
    out = "{\"firmware\":" + q(fw) + "}";
    return true;
  }
  if (get && (path == "/api/wifi/qr/join" || path == "/api/wifi/qr/page")) {
    const std::string st = run_out(std::string(kFieldWifi) + " status");
    std::string text;
    if (path == "/api/wifi/qr/join") {
      auto e = [](const std::string &v) {  // the Wi-Fi QR format escapes \ ; , : "
        std::string o;
        for (char c : v) o += std::strchr("\\;,:\"", c) ? std::string("\\") + c : std::string(1, c);
        return o;
      };
      if (jstr(st, "ssid").empty()) text.clear();
      else text = "WIFI:T:WPA;S:" + e(jstr(st, "ssid")) + ";P:" + e(jstr(st, "password")) + ";;";
    } else {
      std::string host = jstr(st, "mode") == "hotspot" ? jstr(st, "hotspot_address") : jstr(st, "address");
      text = host.empty() ? "" : "http://" + host + "/field";  // port 80 is sent on to the app (field-wifi.sh)
    }
    out = text.empty() ? "" : run_out("qrencode -t SVG -m 2 -o - " + shq(text));
    if (out.empty()) {
      status = "404 Not Found";
      type = "text/plain";
      out = "no QR code (is qrencode installed? linux/install.sh adds it)\n";
      return true;
    }
    type = "image/svg+xml";
    return true;
  }
#else
  (void)post;
  (void)body;
  (void)type;
  if (get && path == "/api/wifi") {
    out = "{\"supported\":false}";  // the field hotspot is a Raspberry Pi feature
    return true;
  }
#endif
  status = "404 Not Found";
  out = "{}";
  return true;
}
// @league-end

bool dvr_api(bool get, bool post, const std::string &path, const std::string &query, const std::string &body, std::string &status,
             std::string &out) {
  (void)query;
  // @league-begin (finding, keeping and deleting recordings: the Replay page)
  auto qnum = [&](const char *key) {
    const std::string k = std::string(key) + "=";
    size_t p = query.find(k);
    while (p != std::string::npos && p > 0 && query[p - 1] != '&') p = query.find(k, p + 1);
    return p == std::string::npos ? 0.0 : std::atof(query.c_str() + p + k.size());
  };
  if (get && path == "/api/dvr/segments") {
    // ?from=&to= epoch ms, ?slot=N (0 = all)
    const auto v = g_dvr.segments(static_cast<int64_t>(qnum("from")), static_cast<int64_t>(qnum("to")), static_cast<int>(qnum("slot")));
    std::ostringstream o;
    o << "[";
    for (size_t i = 0; i < v.size(); i++) {
      const auto &s = v[i];
      o << (i ? "," : "") << "{\"file\":" << q(s.rel) << ",\"url\":" << q(url_path(s.rel)) << ",\"slot\":" << s.slot
        << ",\"pilot\":" << q(s.pilot) << ",\"pilot_id\":" << s.pilot_id << ",\"channel\":" << q(s.channel) << ",\"start_ms\":" << s.start_ms
        << ",\"end_ms\":" << s.end_ms << ",\"frames\":" << s.frames << ",\"bytes\":" << s.bytes << ",\"keep\":" << (s.keep ? "true" : "false") << "}";
    }
    o << "]";
    out = o.str();
    return true;
  }
  if (post && path == "/api/dvr/keep") {
    if (!g_dvr.set_keep(jstr(body, "file"), jbool(body, "keep"))) status = "404 Not Found", out = "{\"error\":\"No such recording\"}";
    else out = "{\"ok\":true}";
    return true;
  }
  if (post && path == "/api/dvr/delete") {  // {files:[rel, ...], kept:true also deletes files marked Keep}
    const auto r = g_dvr.remove(jstrs(body, "files"), jbool(body, "kept"));
    KP_LOGI("dvr: deleted %d file(s), %.2f GB (%d still recording, %d kept, %d failed)", r.deleted, r.bytes / 1e9, r.live, r.kept, r.failed);
    std::ostringstream o;
    o << "{\"deleted\":" << r.deleted << ",\"gb\":" << r.bytes / 1e9 << ",\"live\":" << r.live << ",\"kept\":" << r.kept << ",\"failed\":" << r.failed << "}";
    out = o.str();
    return true;
  }
  // @league-end
  if (get && path == "/api/dvr") {
    out = g_dvr.status_json();
    return true;
  }
  if (post && path == "/api/dvr/open") {  // show the folder in Explorer (on the PC the app runs on)
    std::error_code ec;
    std::filesystem::create_directories(dvr_folder(), ec);
    ShellExecuteW(nullptr, L"open", dvr_folder().wstring().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    out = "{\"ok\":true}";
    return true;
  }
  if (post && path == "/api/dvr/pick") {
    const std::string p = pick_folder(narrow(dvr_folder().wstring()));
    out = p.empty() ? "{\"cancelled\":true}" : "{\"dir\":" + q(p) + "}";
    return true;
  }
  status = "404 Not Found";
  out = "{\"error\":\"Unknown\"}";
  return true;
}

// @league-begin
// ---------------------------------------------------------------- OBS layouts (web/overlay-editor.html)
// Each layout the editor saves is one JSON file in overlays\ (its images inside it as data URLs, so up to 8 MB).
// GET /api/layouts: [{id, name, updated}]   GET /api/layouts/ID: the layout   POST /api/layouts/ID: save it
// POST /api/layouts/ID/delete. Every OBS source showing a layout reloads it on the "layout" event.
std::filesystem::path layouts_dir() { return data_dir() / (g_app.sim ? L"overlays_sim" : L"overlays"); }
bool layout_id_ok(const std::string &id) {
  if (id.empty() || id.size() > 48) return false;
  for (char c : id)
    if (!(std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_')) return false;
  return true;
}
bool layouts_api(bool get, bool post, const std::string &path, const std::string &body, std::string &status, std::string &out) {
  static std::mutex m;
  std::lock_guard<std::mutex> l(m);
  std::error_code ec;
  const std::filesystem::path dir = layouts_dir();
  if (get && (path == "/api/layouts" || path == "/api/layouts/")) {
    std::vector<std::pair<std::string, std::string>> rows;  // (updated, the row)
    for (const auto &e : std::filesystem::directory_iterator(dir, ec)) {
      if (!e.is_regular_file() || e.path().extension() != L".json") continue;
      const std::string id = narrow(e.path().stem().wstring());
      if (!layout_id_ok(id)) continue;
      std::ifstream f(e.path(), std::ios::binary);
      std::string head(4096, '\0');  // the editor writes name and updated first
      f.read(head.data(), static_cast<std::streamsize>(head.size()));
      head.resize(static_cast<size_t>(f.gcount()));
      const std::string upd = jstr(head, "updated");
      rows.push_back({upd, "{\"id\":" + q(id) + ",\"name\":" + q(jstr(head, "name")) + ",\"updated\":" + q(upd) + "}"});
    }
    std::sort(rows.begin(), rows.end(), [](const auto &a, const auto &b) { return a.first > b.first; });
    out = "[";
    for (size_t i = 0; i < rows.size(); i++) out += (i ? "," : "") + rows[i].second;
    out += "]";
    return true;
  }
  std::string id = path.size() > 13 ? path.substr(13) : "";
  const bool del = id.size() > 7 && id.compare(id.size() - 7, 7, "/delete") == 0;
  if (del) id.resize(id.size() - 7);
  if (!layout_id_ok(id)) {
    status = "400 Bad Request";
    out = "{\"error\":\"bad layout id\"}";
    return true;
  }
  const std::filesystem::path file = dir / (widen(id) + L".json");
  if (get) {
    std::ifstream f(file, std::ios::binary);
    if (!f) {
      status = "404 Not Found";
      out = "{\"error\":\"no such layout\"}";
      return true;
    }
    std::ostringstream ss;
    ss << f.rdbuf();
    out = ss.str();
    return true;
  }
  if (!post) return false;
  if (del) {
    std::filesystem::remove(file, ec);
    KP_LOGI("OBS layout %s deleted", id.c_str());
  } else {
    const size_t a = body.find_first_not_of(" \t\r\n");
    if (a == std::string::npos || body[a] != '{' || body.size() > (size_t{8} << 20)) {
      status = "400 Bad Request";
      out = "{\"error\":\"not a layout\"}";
      return true;
    }
    std::filesystem::create_directories(dir, ec);
    if (!write_file_safe(file, body)) {
      status = "500 Internal Server Error";
      out = "{\"error\":\"could not save the layout\"}";
      return true;
    }
    KP_LOGI("OBS layout %s saved (%zu bytes)", id.c_str(), body.size());
  }
  emit("layout", ",\"id\":" + q(id));
  out = "{\"ok\":true}";
  return true;
}

// ---------------------------------------------------------------- full backup and restore (Settings -> Backup)
// One zip file with everything, to keep or to move Play League to another computer (Windows, Mac, Linux):
//   playleague-backup.json   what it is: product, version, when, from which system, with or without videos
//   league.db                pilots, events, heats, leagues, every result and gate pass (a consistent copy)
//   settings.cfg             every setting, without the OBS and RotorHazard passwords: a backup can be downloaded
//                            over the network, so those stay on each computer (a restore keeps this PC's)
//   pilots.cfg               the slots (pilot, channel, adapter), adapters.cfg the adapter names
//   race_state.cfg           the heat, quick race session or race in progress
//   overlays/*.json          the OBS layouts from the layout editor, their images inside
//   dvr/...                  the replay videos, when asked for (they can be many GB)
// A restore checks the zip, makes a "before restore" backup of what is here now, notes the zip in
// restore_pending.txt and restarts the app: the files are put in place at the start, before anything reads them.
// Replay videos are copied in the background once the app is up again (into this PC's DVR folder).
std::filesystem::path league_db_path() { return data_dir() / (g_app.sim ? L"league_sim.db" : L"league.db"); }
std::filesystem::path restore_pending_path() { return data_dir() / (g_app.sim ? L"restore_pending_sim.txt" : L"restore_pending.txt"); }
constexpr const char *kBkManifest = "playleague-backup.json";

struct BackupState {
  std::mutex m;
  bool busy = false;
  std::string what;          // "Backing up", "Restoring replay videos"
  uint64_t done = 0, total = 0;
  std::string error, made;   // the last failure; the last backup made
  std::string restored;      // the restore done at this start (Settings says so once)
  std::string videos_zip;    // a restore with videos: copied in once the app is up
} g_bk;
std::atomic<bool> g_restart{false};    // shut down, then start again (a restore)
std::function<void()> g_close_window;  // closes the app window from any thread (set in main)

std::string bk_stamp(bool for_file) {
  SYSTEMTIME t;
  GetLocalTime(&t);
  char b[40];
  std::snprintf(b, sizeof b, for_file ? "%04d-%02d-%02d-%02d%02d%02d" : "%04d-%02d-%02d %02d:%02d:%02d", t.wYear, t.wMonth, t.wDay, t.wHour,
                t.wMinute, t.wSecond);
  return b;
}
std::string read_whole(const std::filesystem::path &p, bool &ok) {
  std::ifstream f(p, std::ios::binary);
  ok = static_cast<bool>(f);
  std::ostringstream s;
  if (ok) s << f.rdbuf();
  return s.str();
}
// lines that stay on each computer: the passwords, which What's new note was closed here, and whether it was set up
bool is_secret_line(const std::string &l) { return l.compare(0, 9, "obs_pass=") == 0 || l.compare(0, 8, "rh_pass=") == 0 || l.compare(0, 13, "seen_version=") == 0 || l.compare(0, 11, "setup_done=") == 0; }
// settings.cfg: the password lines dropped (keep = false) or only those kept (keep = true)
std::string cfg_lines(const std::string &cfg, bool keep) {
  std::istringstream in(cfg);
  std::string l, o;
  while (std::getline(in, l)) {
    if (!l.empty() && l.back() == '\r') l.pop_back();
    if (is_secret_line(l) == keep) o += l + "\n";
  }
  return o;
}
std::string u8(const std::filesystem::path &p) {
  const std::u8string s = p.generic_u8string();
  return std::string(s.begin(), s.end());
}
// the zip name -> this computer's file, for the small files
std::vector<std::pair<std::string, std::filesystem::path>> bk_cfg_files() {
  return {{"settings.cfg", settings_path()}, {"pilots.cfg", config_path()}, {"adapters.cfg", adapters_path()}, {"race_state.cfg", race_state_path()}};
}
// every replay video (and its side files) under the DVR folder, as dvr/<path inside it>
void bk_dvr_files(std::vector<std::pair<std::string, std::filesystem::path>> &out, uint64_t &bytes) {
  std::error_code ec;
  const std::filesystem::path root = dvr_folder();
  for (std::filesystem::recursive_directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
    std::error_code e2;
    if (!it->is_regular_file(e2)) continue;
    const std::string rel = u8(std::filesystem::relative(it->path(), root, e2));
    if (e2 || rel.empty() || rel.find("..") != std::string::npos) continue;
    out.push_back({"dvr/" + rel, it->path()});
    bytes += it->file_size(e2);
  }
}
struct BkItem {
  std::string name;
  std::filesystem::path src;  // empty: `data`
  std::string data;
};
// What a backup can hold, chosen in Settings (each restores on its own: a backup without a part leaves that part
// of the computer it is restored on as it is):
//   league    league.db: pilots, events, heats, leagues, results, laps
//   settings  settings.cfg
//   slots     pilots.cfg (the slots: pilot, channel, adapter) and adapters.cfg (adapter names)
//   layouts   overlays/*.json (OBS layouts with their images)
//   race      race_state.cfg (the heat, quick race session or race in progress)
//   videos    dvr/... (replay videos)
using BkParts = std::set<std::string>;
const BkParts kBkAll = {"league", "settings", "slots", "layouts", "race", "videos"};
std::string bk_part_of(const std::string &cfg) {
  return cfg == "settings.cfg" ? "settings" : cfg == "race_state.cfg" ? "race" : "slots";
}
// the parts in a backup: its manifest's list; a backup made before the choice (0.9.3.05): everything in it
BkParts bk_parts_of(const std::string &manifest, const std::vector<arx::zip::Entry> &ents) {
  BkParts p;
  const size_t a = manifest.find("\"parts\":[");
  if (a != std::string::npos) {
    const size_t b = manifest.find(']', a);
    for (const std::string &k : kBkAll)
      if (manifest.find("\"" + k + "\"", a) < b) p.insert(k);
    return p;
  }
  p = {"league", "settings", "slots", "layouts", "race"};
  for (const auto &e : ents)
    if (e.name.compare(0, 4, "dvr/") == 0) p.insert("videos");
  return p;
}
// How big each part is now (Settings shows it beside each choice): {"league": {"bytes", "files"}, ...}
std::string backup_sizes_json() {
  std::map<std::string, std::pair<uint64_t, int>> s;
  for (const std::string &k : kBkAll) s[k] = {0, 0};
  std::error_code ec;
  for (const char *x : {"", "-wal"}) {
    std::filesystem::path p = league_db_path();
    p += x;
    const uintmax_t n = std::filesystem::file_size(p, ec);
    if (!ec) s["league"].first += n, s["league"].second = 1;
  }
  for (const auto &[name, p] : bk_cfg_files()) {
    const uintmax_t n = std::filesystem::file_size(p, ec);
    if (!ec) s[bk_part_of(name)].first += n, s[bk_part_of(name)].second++;
  }
  for (const auto &e : std::filesystem::directory_iterator(layouts_dir(), ec)) {
    std::error_code e2;
    if (e.is_regular_file(e2) && e.path().extension() == L".json") s["layouts"].first += e.file_size(e2), s["layouts"].second++;
  }
  std::vector<std::pair<std::string, std::filesystem::path>> v;
  bk_dvr_files(v, s["videos"].first);
  s["videos"].second = static_cast<int>(v.size());
  std::string o = "{";
  for (const auto &[k, b] : s)
    o += (o.size() > 1 ? ",\"" : "\"") + k + "\":{\"bytes\":" + std::to_string(b.first) + ",\"files\":" + std::to_string(b.second) + "}";
  return o + "}";
}
// The items of a backup (on the engine thread: the database copy and the settings). False: err.
bool bk_collect(const BkParts &parts, std::vector<BkItem> &items, uint64_t &bytes, std::string &err) {
  std::error_code ec;
  std::filesystem::create_directories(backup_dir(), ec);
  items.clear();
  bytes = 0;
  if (parts.empty()) {
    err = "Choose something to back up";
    return false;
  }
  if (parts.count("league")) {
    const std::filesystem::path snap = backup_dir() / (std::string(".snapshot-") + bk_stamp(true) + ".db");
    if (!g_store.is_open()) {
      err = "The league database is not open: " + g_store_error;
      return false;
    }
    if (!g_store.backup(narrow(snap.wstring()), err)) {
      err = "Could not copy the league database: " + err;
      return false;
    }
    items.push_back({"league.db", snap, {}});
    bytes += std::filesystem::file_size(snap, ec);
  }
  for (const auto &[name, p] : bk_cfg_files()) {
    if (!parts.count(bk_part_of(name))) continue;
    bool ok = false;
    std::string t = read_whole(p, ok);
    if (!ok) continue;
    if (name == "settings.cfg") t = cfg_lines(t, false);
    bytes += t.size();
    items.push_back({name, {}, std::move(t)});
  }
  if (parts.count("layouts"))
    for (const auto &e : std::filesystem::directory_iterator(layouts_dir(), ec)) {
      std::error_code e2;
      if (!e.is_regular_file(e2) || e.path().extension() != L".json") continue;
      items.push_back({"overlays/" + u8(e.path().filename()), e.path(), {}});
      bytes += e.file_size(e2);
    }
  const bool videos = parts.count("videos") > 0;
  std::string plist;
  for (const std::string &k : kBkAll)
    if (parts.count(k)) plist += (plist.empty() ? "\"" : ",\"") + k + "\"";
  int nvid = 0;
  if (videos) {
    std::vector<std::pair<std::string, std::filesystem::path>> v;
    bk_dvr_files(v, bytes);
    for (auto &[n, p] : v) items.push_back({n, p, {}}), nvid++;
  }
  const std::string os =
#ifdef _WIN32
      "windows";
#elif defined(__APPLE__)
      "mac";
#else
      "linux";
#endif
  items.insert(items.begin(), BkItem{kBkManifest, {}, std::string("{\"product\":\"Play League\",\"version\":") + q(kVersion) +
                                                   ",\"created\":" + q(bk_stamp(false)) + ",\"system\":" + q(os) +
                                                   ",\"sim\":" + (g_app.sim ? "true" : "false") + ",\"videos\":" + (videos ? "true" : "false") +
                                                   ",\"video_files\":" + std::to_string(nvid) + ",\"parts\":[" + plist + "]" +
                                                   ",\"bytes\":" + std::to_string(bytes) + ",\"files\":" + std::to_string(items.size() + 1) + "}\n"});
  return true;
}
// writes the zip (any thread); the database copy is removed after
bool bk_write(const std::vector<BkItem> &items, const std::filesystem::path &to, std::string &err) {
  std::filesystem::path part = to;
  part += L".part";
  bool ok;
  {
    arx::zip::Writer w;
    ok = w.open(part, err);
    for (size_t i = 0; ok && i < items.size(); i++) {
      const BkItem &it = items[i];
      ok = it.src.empty() ? w.add_data(it.name, it.data, err) : w.add_file(it.name, it.src, err);
      // a video the DVR deleted meanwhile (oldest past the limit) is left out, not a failure
      if (!ok && it.name.compare(0, 4, "dvr/") == 0 && !std::filesystem::exists(it.src)) ok = true, err.clear();
      std::lock_guard<std::mutex> l(g_bk.m);
      g_bk.done = w.written();
    }
    ok = ok && w.finish(err);
  }
  std::error_code ec;
  for (const BkItem &it : items)
    if (it.name == "league.db") std::filesystem::remove(it.src, ec);
  if (ok) std::filesystem::rename(part, to, ec), ok = !ec;
  if (!ok) std::filesystem::remove(part, ec);
  if (ec && err.empty()) err = "could not save the backup file";
  return ok;
}
// Back up now (videos optional): the zip is written on a thread of its own; GET /api/backup shows the progress
bool backup_start(const BkParts &parts, std::string &err) {
  {
    std::lock_guard<std::mutex> l(g_bk.m);
    if (g_bk.busy) {
      err = "A backup or restore is already running";
      return false;
    }
  }
  std::vector<BkItem> items;
  uint64_t bytes = 0;
  if (!bk_collect(parts, items, bytes, err)) return false;
  const bool videos = parts.count("videos") > 0;
  const std::string name = std::string(g_app.sim ? "PlayLeague-sim-backup-" : "PlayLeague-backup-") + bk_stamp(true) + ".zip";
  {
    std::lock_guard<std::mutex> l(g_bk.m);
    g_bk.busy = true, g_bk.what = videos ? "Backing up (with replay videos)" : "Backing up", g_bk.done = 0, g_bk.total = bytes;
    g_bk.error.clear();
  }
  emit("backup");
  std::thread([items = std::move(items), name] {
    std::string e;
    const bool ok = bk_write(items, backup_dir() / widen(name), e);
    {
      std::lock_guard<std::mutex> l(g_bk.m);
      g_bk.busy = false;
      if (ok) g_bk.made = name;
      else g_bk.error = "Backup failed: " + e;
    }
    if (ok) KP_LOGI("full backup made: %s (%zu files)", name.c_str(), items.size());
    else KP_LOGW("full backup failed: %s", e.c_str());
    emit("backup");
  }).detach();
  return true;
}
bool bk_name_ok(const std::string &n) {
  return n.size() > 4 && n.size() < 200 && n.compare(n.size() - 4, 4, ".zip") == 0 && n.find_first_of("/\\:\"<>|?*") == std::string::npos &&
         n.find("..") == std::string::npos && n[0] != '.';
}
// a zip's manifest, or "" (with err) when it is not a Play League backup
std::string bk_manifest(const std::filesystem::path &zip, std::vector<arx::zip::Entry> &ents, std::string &err) {
  if (!arx::zip::list(zip, ents, err)) return "";
  for (const auto &e : ents)
    if (e.name == kBkManifest) {
      std::string m;
      if (!arx::zip::read(zip, e, m, err)) return "";
      if (jstr(m, "product") != "Play League") {
        err = "This is not a Play League backup";
        return "";
      }
      return m;
    }
  err = "This zip is not a Play League backup (it has no " + std::string(kBkManifest) + ")";
  return "";
}
std::string backup_json() {
  std::lock_guard<std::mutex> l(g_bk.m);
  std::ostringstream o;
  o << "{\"folder\":" << q(narrow(backup_dir().wstring())) << ",\"busy\":" << (g_bk.busy ? "true" : "false") << ",\"what\":" << q(g_bk.what)
    << ",\"done\":" << g_bk.done << ",\"total\":" << g_bk.total << ",\"error\":" << q(g_bk.error) << ",\"made\":" << q(g_bk.made)
    << ",\"restored\":" << q(g_bk.restored) << ",\"files\":[";
  struct F {
    std::string name, manifest;
    uintmax_t size;
    int64_t t;
  };
  std::vector<F> v;
  std::error_code ec;
  for (const auto &e : std::filesystem::directory_iterator(backup_dir(), ec)) {
    std::error_code e2;
    const std::string n = u8(e.path().filename());
    if (!e.is_regular_file(e2) || !bk_name_ok(n)) continue;
    std::vector<arx::zip::Entry> ents;
    std::string err;
    std::string m = bk_manifest(e.path(), ents, err);
    const auto ft = std::filesystem::last_write_time(e.path(), e2);
    v.push_back({n, m.empty() ? "{\"error\":" + q(err) + "}" : m.substr(0, m.find_last_not_of(" \r\n") + 1), e.file_size(e2),
                 static_cast<int64_t>(std::chrono::duration_cast<std::chrono::seconds>(ft.time_since_epoch()).count())});
  }
  std::sort(v.begin(), v.end(), [](const F &a, const F &b) { return a.t > b.t; });
  for (size_t i = 0; i < v.size() && i < 50; i++)
    o << (i ? "," : "") << "{\"name\":" << q(v[i].name) << ",\"size\":" << v[i].size << ",\"info\":" << v[i].manifest << "}";
  o << "]}";
  return o.str();
}
// Restore: checked here, put in place at the next start (restore_pending_apply), then the app restarts
bool restore_start(const std::string &name, std::string &err) {
  if (!bk_name_ok(name)) {
    err = "No such backup";
    return false;
  }
  {
    std::lock_guard<std::mutex> l(g_bk.m);
    if (g_bk.busy) {
      err = "A backup or restore is already running";
      return false;
    }
  }
  if (g_rr.phase == "racing" || g_rr.phase == "review") {
    err = g_rr.phase == "racing" ? "A race is running: finish it first" : "A race is waiting for review: confirm or discard it first";
    return false;
  }
  const std::filesystem::path zip = backup_dir() / widen(name);
  std::vector<arx::zip::Entry> ents;
  const std::string man = bk_manifest(zip, ents, err);
  if (man.empty()) return false;
  BkParts parts = bk_parts_of(man, ents);
  if (parts.empty()) {
    err = "The backup has nothing in it to restore";
    return false;
  }
  // what is here now of the parts the backup replaces, so the restore can be undone (videos are only ever added)
  parts.erase("videos");
  std::vector<BkItem> items;
  uint64_t bytes = 0;
  const std::string before = std::string(g_app.sim ? "PlayLeague-sim-before-restore-" : "PlayLeague-before-restore-") + bk_stamp(true) + ".zip";
  if (!parts.empty() && !bk_collect(parts, items, bytes, err)) {
    err = "Could not back up what is here first, so nothing was changed: " + err;
    return false;
  }
  if (!parts.empty() && !bk_write(items, backup_dir() / widen(before), err)) {
    err = "Could not back up what is here first, so nothing was changed: " + err;
    return false;
  }
  if (!write_file_safe(restore_pending_path(), u8(zip) + "\n")) {
    err = "Could not note the restore";
    return false;
  }
  KP_LOGI("restore of %s: what was here is in %s; restarting", name.c_str(), before.c_str());
  {
    std::lock_guard<std::mutex> l(g_bk.m);
    g_bk.busy = true, g_bk.what = "Restarting to restore", g_bk.done = g_bk.total = 0;
  }
  emit("backup");
  std::thread([] {  // the answer first, then the restart
    std::this_thread::sleep_for(std::chrono::milliseconds(800));
    g_restart = true;
    if (g_close_window) g_close_window();
  }).detach();
  return true;
}
// At the start, before anything is read: a restore asked for. Everything goes to temporary names first, then into
// place, so a damaged backup changes nothing.
void restore_pending_apply() {
  bool ok = false;
  std::string zs = read_whole(restore_pending_path(), ok);
  if (!ok) return;
  std::error_code ec;
  std::filesystem::remove(restore_pending_path(), ec);  // once only, whatever happens
  while (!zs.empty() && (zs.back() == '\n' || zs.back() == '\r')) zs.pop_back();
  const std::filesystem::path zip = std::filesystem::path(std::u8string(zs.begin(), zs.end()));
  auto fail = [&](const std::string &e) {
    KP_LOGE("restore of %s failed: %s (nothing was changed)", zs.c_str(), e.c_str());
    std::lock_guard<std::mutex> l(g_bk.m);
    g_bk.error = "The restore failed, nothing was changed: " + e;
  };
  std::vector<arx::zip::Entry> ents;
  std::string err;
  const std::string man = bk_manifest(zip, ents, err);
  if (man.empty()) return fail(err);
  const BkParts parts = bk_parts_of(man, ents);  // only these change here; the rest stays as it is
  struct Put {
    std::filesystem::path tmp, to;
  };
  std::vector<Put> puts;
  auto undo = [&] {
    for (const Put &p : puts) std::filesystem::remove(p.tmp, ec);
  };
  auto stage = [&](const arx::zip::Entry &e, const std::filesystem::path &to, const std::string *text) {
    std::filesystem::path tmp = to;
    tmp += L".restore";
    bool done;
    if (text) {
      std::ofstream f(tmp, std::ios::binary);
      f << *text;
      done = static_cast<bool>(f.flush());
    } else {
      done = arx::zip::extract(zip, e, tmp, err);
    }
    puts.push_back({tmp, to});
    return done;
  };
  bool has_dvr = false;
  std::set<std::string> cfg_in;
  std::filesystem::create_directories(layouts_dir(), ec);
  for (const auto &e : ents) {
    bool good = true;
    if (e.name == "league.db" && parts.count("league")) {
      good = stage(e, league_db_path(), nullptr);
    } else if (e.name.compare(0, 9, "overlays/") == 0 && parts.count("layouts")) {
      const std::string id = e.name.substr(9);
      if (id.find('/') == std::string::npos && id.size() > 5 && layout_id_ok(id.substr(0, id.size() - 5)))
        good = stage(e, layouts_dir() / widen(id), nullptr);
    } else if (e.name.compare(0, 4, "dvr/") == 0) {
      has_dvr = parts.count("videos") > 0;
    } else {
      for (const auto &[n, p] : bk_cfg_files()) {
        if (e.name != n || !parts.count(bk_part_of(n))) continue;
        std::string t;
        good = arx::zip::read(zip, e, t, err);
        if (good && n == "settings.cfg") {  // this computer's passwords stay
          bool had = false;
          t = cfg_lines(t, false) + cfg_lines(read_whole(p, had), true);
        }
        good = good && stage(e, p, &t);
        cfg_in.insert(n);
      }
    }
    if (!good) {
      undo();
      return fail(err.empty() ? "could not write " + e.name : err);
    }
  }
  // into place: the database's journal files go with the old database
  if (parts.count("league"))
    for (const char *x : {"-wal", "-shm"}) {
      std::filesystem::path j = league_db_path();
      j += x;
      std::filesystem::remove(j, ec);
    }
  if (parts.count("layouts"))  // the layouts become the backup's
    for (const auto &e : std::filesystem::directory_iterator(layouts_dir(), ec))
      if (e.path().extension() == L".json") std::filesystem::remove(e.path(), ec);
  for (const auto &[n, p] : bk_cfg_files())  // a file of a restored part the backup did not have (no race then) goes too
    if (parts.count(bk_part_of(n)) && !cfg_in.count(n)) std::filesystem::remove(p, ec);
  for (const Put &p : puts) {
    std::filesystem::rename(p.tmp, p.to, ec);
    if (ec) KP_LOGE("restore: could not put %s in place: %s", narrow(p.to.wstring()).c_str(), ec.message().c_str());
  }
  std::lock_guard<std::mutex> l(g_bk.m);
  g_bk.restored = "Restored the backup made " + jstr(man, "created") + " by Play League " + jstr(man, "version");
  if (has_dvr) g_bk.videos_zip = zs;
  KP_LOGI("%s (%zu files%s)", g_bk.restored.c_str(), puts.size(), has_dvr ? ", replay videos to follow" : "");
}
// After the settings are read: a restored DVR folder this computer does not have goes back to the usual one, then
// the replay videos come in (in the background; files already there are left alone)
void restore_videos_start() {
  std::string zs;
  {
    std::lock_guard<std::mutex> l(g_bk.m);
    if (g_bk.restored.empty()) return;
    zs = g_bk.videos_zip;
  }
  std::error_code ec;
  if (!g_settings.dvr_dir.empty() && !std::filesystem::exists(widen(g_settings.dvr_dir), ec)) {
    KP_LOGI("restore: the backup's DVR folder %s is not on this computer: using the usual one", g_settings.dvr_dir.c_str());
    g_settings.dvr_dir.clear();
    save_settings();
  }
  if (zs.empty()) return;
  const std::filesystem::path zip = std::filesystem::path(std::u8string(zs.begin(), zs.end()));
  const std::filesystem::path root = dvr_folder();
  std::vector<arx::zip::Entry> ents;
  std::string err;
  if (!arx::zip::list(zip, ents, err)) return;
  std::vector<arx::zip::Entry> vids;
  uint64_t total = 0;
  for (const auto &e : ents)
    if (e.name.compare(0, 4, "dvr/") == 0 && e.name.size() > 4) vids.push_back(e), total += e.size;
  {
    std::lock_guard<std::mutex> l(g_bk.m);
    g_bk.busy = true, g_bk.what = "Restoring replay videos", g_bk.done = 0, g_bk.total = total;
  }
  std::thread([zip, root, vids] {
    std::string e;
    int n = 0, failed = 0;
    uint64_t done = 0;
    for (const auto &v : vids) {
      const std::string rel = v.name.substr(4);
      const std::filesystem::path to = root / std::filesystem::path(std::u8string(rel.begin(), rel.end()));
      std::error_code ec;
      if (!(std::filesystem::exists(to, ec) && std::filesystem::file_size(to, ec) == v.size)) {
        std::filesystem::create_directories(to.parent_path(), ec);
        std::filesystem::path tmp = to;
        tmp += L".restore";
        if (arx::zip::extract(zip, v, tmp, e)) std::filesystem::rename(tmp, to, ec), n++;
        else std::filesystem::remove(tmp, ec), failed++;
      }
      done += v.size;
      std::lock_guard<std::mutex> l(g_bk.m);
      g_bk.done = done;
    }
    {
      std::lock_guard<std::mutex> l(g_bk.m);
      g_bk.busy = false;
      if (failed) g_bk.error = std::to_string(failed) + " replay videos could not be restored: " + e;
    }
    KP_LOGI("restore: %d replay videos copied in (%d failed)", n, failed);
    emit("backup");
  }).detach();
}
// /api/backup...: GET the state and the backups; POST /api/backup {"videos"}; POST /api/backup/restore {"name"};
// GET /api/backup/videos (their size); POST /api/backup/upload (the body went to a file: see main)
bool backup_api(bool get, bool post, const std::string &path, const std::string &body, std::string &status, std::string &out) {
  std::string err;
  auto fail = [&](const char *code, const std::string &msg) {
    status = code;
    out = "{\"error\":" + q(msg) + "}";
    return true;
  };
  if (get && path == "/api/backup") {
    out = backup_json();
    return true;
  }
  if (get && path == "/api/backup/sizes") {
    out = backup_sizes_json();
    return true;
  }
  if (post && path == "/api/backup") {
    BkParts parts;  // {"parts": ["league", ...]}
    const size_t a = body.find("\"parts\""), b = a == std::string::npos ? a : body.find(']', a);
    for (const std::string &k : kBkAll)
      if (a != std::string::npos && body.find("\"" + k + "\"", a) < b) parts.insert(k);
    if (!backup_start(parts, err)) return fail("409 Conflict", err);
    out = "{\"ok\":true}";
    return true;
  }
  if (post && path == "/api/backup/restore") {
    if (!restore_start(jstr(body, "name"), err)) return fail("409 Conflict", err);
    out = "{\"ok\":true}";
    return true;
  }
  if (post && path == "/api/backup/upload") {  // the server wrote the body to a file: {"complete", "name"}
    const std::string n = jstr(body, "name");
    std::error_code ec;
    if (!bk_name_ok(n)) return fail("400 Bad Request", "The upload could not be saved");
    const std::filesystem::path f = backup_dir() / widen(n);
    if (!jbool(body, "complete")) {
      std::filesystem::remove(f, ec);
      return fail("400 Bad Request", "The upload did not finish");
    }
    std::vector<arx::zip::Entry> ents;
    if (bk_manifest(f, ents, err).empty()) {
      std::filesystem::remove(f, ec);
      return fail("400 Bad Request", err);
    }
    KP_LOGI("backup uploaded: %s", n.c_str());
    out = "{\"name\":" + q(n) + "}";
    return true;
  }
  if (post && path == "/api/backup/remove") {
    const std::string n = jstr(body, "name");
    std::error_code ec;
    if (!bk_name_ok(n) || !std::filesystem::remove(backup_dir() / widen(n), ec)) return fail("404 Not Found", "No such backup");
    KP_LOGI("backup %s deleted", n.c_str());
    out = "{\"ok\":true}";
    return true;
  }
  if (post && path == "/api/backup/open") {  // show the folder (on this computer)
    std::error_code ec;
    std::filesystem::create_directories(backup_dir(), ec);
    ShellExecuteW(nullptr, L"open", backup_dir().wstring().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    out = "{}";
    return true;
  }
  return false;
}
// the upload's file (POST /api/backup/upload?name=...): into the backups folder under its own name, or a new one
std::filesystem::path backup_upload_target(const std::string &full) {
  const size_t p = full.find("name=");
  std::string n;
  for (size_t i = p == std::string::npos ? full.size() : p + 5; i < full.size() && full[i] != '&'; i++) {
    if (full[i] == '%' && i + 2 < full.size()) n += static_cast<char>(std::strtol(full.substr(i + 1, 2).c_str(), nullptr, 16)), i += 2;
    else n += full[i] == '+' ? ' ' : full[i];
  }
  if (!bk_name_ok(n)) n = "PlayLeague-backup-uploaded-" + bk_stamp(true) + ".zip";
  std::error_code ec;
  std::filesystem::create_directories(backup_dir(), ec);
  std::filesystem::path to = backup_dir() / widen(n);
  if (std::filesystem::exists(to, ec)) to = backup_dir() / widen(n.substr(0, n.size() - 4) + "-" + bk_stamp(true) + ".zip");
  return to;
}
// @league-end

bool api(const std::string &method, const std::string &full, const std::string &body, std::string &status,
         std::string &type, std::string &out) {
  const size_t qm = full.find('?');
  const std::string path = full.substr(0, qm), query = qm == std::string::npos ? "" : full.substr(qm + 1);
  auto qnum = [&](const char *key, double def) {
    const std::string k = std::string(key) + "=";
    size_t p = query.find(k);
    while (p != std::string::npos && p > 0 && query[p - 1] != '&') p = query.find(k, p + 1);
    return p == std::string::npos ? def : std::atof(query.c_str() + p + k.size());
  };
  auto slot_of = [&](const char *prefix) {
    const size_t n = std::strlen(prefix);
    if (path.compare(0, n, prefix) != 0) return 0;
    const int v = std::atoi(path.c_str() + n);
    return v >= 1 && v <= kMaxSlots ? v : 0;
  };
  auto ends = [&](const char *suffix) {
    const size_t n = std::strlen(suffix);
    return path.size() >= n && path.compare(path.size() - n, n, suffix) == 0;
  };
  status = "200 OK";
  type = "application/json";
  const bool get = method == "GET", post = method == "POST";
  int n;
  [[maybe_unused]] auto starts = [&](const char *p) { return path.compare(0, std::strlen(p), p) == 0; };
  // @league-begin
  // Play RX has no race start, voice or race control (GET /api/race still answers "no race" for the OBS pages)
  // (nor the league: pilot list, events, heats, race results)
  if (kRx && (starts("/api/flow") || starts("/api/backup") || starts("/api/voice") || (post && starts("/api/race")) || starts("/api/db/") ||
              starts("/api/events") || starts("/api/heat") || starts("/api/result") || starts("/api/leagues") || starts("/api/races") || starts("/api/casual") || starts("/api/rh") || path == "/overlay/board" || path == "/overlay/bracket" ||
              path == "/overlay/auto" || path == "/overlay/grid" || path == "/overlay/custom" || path == "/overlay/editor" || starts("/api/layouts")))
    return false;
  // @league-end

  // ---- pages and design system (web\)
  if (starts("/api/dvr")) return dvr_api(get, post, path, query, body, status, out);
  // @league-begin
  if (path == "/api/replay") {  // the Replay page's OBS output follows this
    static std::mutex m;
    static std::string state = "{}";
    std::lock_guard<std::mutex> l(m);
    if (post) {
      state = body.size() < 65536 ? body : "{}";  // every pilot's footage segments: room for 8
      emit("replay");
    }
    out = state;
    return true;
  }
  if (path == "/api/demo") {  // the OBS demo race (flow_set above)
    if (post) {
      std::ostringstream o;
      o << "{\"on\":" << (jbool(body, "on") ? "true" : "false") << ",\"t0\":" << num(jnum(body, "t0"), 0)
        << ",\"pause\":" << num(jhas(body, "pause") ? jnum(body, "pause") : -1, 2) << "}";
      {
        std::lock_guard<std::mutex> l(g_demo_m);
        g_demo = o.str();
      }
      emit("demo");
    }
    std::lock_guard<std::mutex> l(g_demo_m);
    out = g_demo;
    return true;
  }
  if (get && path == "/replay/out") return serve_file("replay-out.html", type, out);  // OBS: the replay player
  // @league-end
  if (get && (path == "/" || path == "/index.html")) return serve_file("index.html", type, out);
  // @league-begin
  if (get && (path == "/field" || path == "/field/")) return serve_file("field.html", type, out);  // phones: portable mode
  if (get && path == "/api/voice/said") {  // what the voice said, for phones to speak (thread-safe)
    out = g_voice.json(qnum("since", -1));
    return true;
  }
  if (path == "/api/wifi" || path.compare(0, 10, "/api/wifi/") == 0) return wifi_api(get, post, path, body, type, status, out);
  // @league-end
  if (get && slot_of("/pilot/")) return serve_file("pilot.html", type, out);  // OBS: one pilot's video
  // @league-begin
  if (get && path == "/overlay/race") return serve_file("overlay-race.html", type, out);
  if (get && path == "/overlay/board") return serve_file("overlay-board.html", type, out);  // ?event=N | ?league=N
  if (get && path == "/overlay/bracket") return serve_file("overlay-bracket.html", type, out);  // ?event=N
  if (get && path == "/overlay/auto") return serve_file("overlay-auto.html", type, out);  // follows the race; ?only=next|hud|result
  if (get && path == "/overlay/grid") return serve_file("overlay-grid.html", type, out);  // every pilot's video, race day baked in
  if (get && path == "/overlay/custom") return serve_file("overlay-custom.html", type, out);  // ?layout=ID: a layout from the editor
  if (get && path == "/overlay/editor") return serve_file("overlay-editor.html", type, out);  // the visual layout editor
  if (starts("/api/layouts")) return layouts_api(get, post, path, body, status, out);
  if (post && path == "/api/open-editor") {  // the Mac app window can't open a second one: the editor in the default browser
    const std::string id = jstr(body, "layout");
    const std::string url = "http://localhost:" + std::to_string(g_app.port) + "/overlay/editor" + (layout_id_ok(id) ? "?layout=" + id : "");
    ShellExecuteW(nullptr, L"open", widen(url).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    out = "{\"ok\":true}";
    return true;
  }
  // @league-end
  if (get && path.compare(0, 4, "/ui/") == 0) {
    if (serve_file(path.substr(4), type, out)) return true;
    status = "404 Not Found";
    type = "text/plain";
    out = "not found\n";
    return true;
  }

  // ---- timing (thread-safe, no engine call)
  if (get && (n = slot_of("/api/levels/"))) {
    out = g_timing.levels_json(n, qnum("since", 0), static_cast<int>(qnum("max", 2000)));
    return true;
  }
  if (get && (n = slot_of("/api/spectrum/"))) {
    out = g_timing.spectrum_json(n);
    return true;
  }
  if (post && (n = slot_of("/api/gate/")) && ends("/autogain")) {
    // a fixed gain that puts this pilot's strongest recent signal at about -8 dBFS
    arx::GateConfig c = g_timing.config(n);
    c.gain_db = g_timing.suggest_gain(n);
    g_timing.set_config(n, c);
    KP_LOGI("pilot %d: auto gain -> %.0f dB", n, c.gain_db);
    out = g_timing.config_json(n);
    return true;
  }
  // @league-begin
  if ((n = slot_of("/api/gate/")) && (ends("/check") || ends("/apply"))) {
    // what the gate saw since "since" (steady s; 0 = now), and (POST /apply) its suggested enter / exit set
    const double since = qnum("since", jnum(body, "since", 0));
    const int needed = std::clamp(static_cast<int>(qnum("needed", jnum(body, "needed", 3))), 1, 10);
    const double now = arx::now_s();
    bool applied = false;
    if (post && ends("/apply")) {
      applied = since > 0 && g_timing.apply_suggestion(n, since, needed);
      if (applied) KP_LOGI("pilot %d: calibrated gate settings applied", n);
    }
    const arx::GateCheck c = g_timing.check(n, since > 0 ? since : now, needed);
    auto b = [](bool v) { return v ? "true" : "false"; };
    std::ostringstream o;
    o << "{\"now\":" << num(now, 3) << ",\"applied\":" << b(applied) << ",\"check\":{\"passes\":" << c.passes << ",\"peaks\":" << c.peaks
      << ",\"base_db\":" << num(c.base_db) << ",\"peak_db\":" << num(c.peak_db) << ",\"lowest_db\":" << num(c.lowest_db)
      << ",\"saturated\":" << b(c.saturated) << ",\"agc\":" << b(c.agc) << ",\"verdict\":" << q(c.verdict)
      << ",\"can_suggest\":" << b(c.can_suggest) << ",\"sug_enter\":" << num(c.sug_enter) << ",\"sug_exit\":" << num(c.sug_exit)
      << ",\"sug_rise\":" << num(c.sug_rise) << ",\"sug_hyst\":" << num(c.sug_hyst) << ",\"enter_now\":" << num(c.enter_now)
      << ",\"exit_now\":" << num(c.exit_now) << "},\"gain_suggest\":" << num(g_timing.suggest_gain(n), 0)
      << ",\"gate\":" << g_timing.config_json(n) << "}";
    out = o.str();
    return true;
  }
  // @league-end
  if (post && (n = slot_of("/api/gate/")) && ends("/reset")) {  // the enter / exit lines back to the defaults (min lap etc. kept)
    const arx::GateConfig d;
    std::ostringstream j;
    j << "{\"enter_db\":" << d.enter_db << ",\"exit_db\":" << d.exit_db << ",\"rise_db\":" << d.rise_db << ",\"hyst_db\":" << d.hyst_db << "}";
    g_timing.config_from_json(n, j.str());
    KP_LOGI("slot %d: gate lines reset to the defaults", n);
    out = g_timing.config_json(n);
    return true;
  }
  if ((n = slot_of("/api/gate/"))) {
    if (post) g_timing.config_from_json(n, body);
    out = g_timing.config_json(n);
    return true;
  }
  if (get && path == "/api/perf") {  // where the CPU goes: each named thread's share of a core (the Log page)
    out = arx::perf::json();
    return true;
  }
  if (get && path == "/api/uiver") {  // the pages' version: OBS sources reload themselves when it changes (an update)
    long long newest = std::numeric_limits<long long>::min();  // libstdc++'s file clock counts from 2174: times are negative
    std::error_code ec;
    for (const auto &f : std::filesystem::directory_iterator(g_app.web_dir, ec)) {
      const auto t = f.last_write_time(ec);
      if (!ec) newest = std::max<long long>(newest, static_cast<long long>(t.time_since_epoch().count()));
    }
    // + the OBS switch (the pages also hear it at once as an "obs" event; this catches a page that missed it)
    out = std::string("{\"v\":") + q(std::string(kVersion) + "-" + std::to_string(newest)) + ",\"obs\":" + (g_settings.obs_sources ? "true" : "false") + "}";
    return true;
  }
  if (get && path == "/api/log") {
    out = log_json(static_cast<uint64_t>(qnum("since", 0)));
    return true;
  }
  if (get && path == "/api/channels") {
    out = channels_json();
    return true;
  }
  if (get && path == "/api/captures") {  // the video capture devices plugged in (USB video receivers ...)
    auto list = arx::list_capture_devices();
    std::ostringstream o;
    o << "[";
    for (size_t k = 0; k < list.size(); k++) o << (k ? "," : "") << "{\"id\":" << q(list[k].id) << ",\"name\":" << q(list[k].name) << "}";
    // feed nodes: heard on the network, and the ones added by hand (Settings → Feed nodes)
    std::vector<arx::CaptureDevice> nodes;
    for (const auto &n : arx::nodes_heard()) nodes.push_back({n.id, n.name + " (" + n.host + ")"});
    {
      std::lock_guard<std::mutex> l(g_nodes_m);
      std::stringstream ss(g_nodes_manual);
      for (std::string h; std::getline(ss, h, ',');) {
        h.erase(0, h.find_first_not_of(" \t"));
        h.erase(h.find_last_not_of(" \t") + 1);
        if (h.empty()) continue;
        if (h.find(':') == std::string::npos) h += ":8090";
        const std::string id = "net:" + h;
        if (std::none_of(nodes.begin(), nodes.end(), [&](const arx::CaptureDevice &x) { return x.id == id; })) nodes.push_back({id, h});
      }
    }
    std::string js = o.str();  // "[" and the USB devices, still open: the feed nodes follow them
    for (const auto &n : nodes) js += std::string(js.size() > 1 ? "," : "") + "{\"id\":" + q(n.id) + ",\"name\":" + q(n.name) + ",\"net\":true}";
    js += "]";
    list.insert(list.end(), nodes.begin(), nodes.end());
    {
      std::lock_guard<std::mutex> l(g_capdevs_m);
      for (const auto &d : g_capdevs)  // keep names of devices unplugged for now (a slot may still point at one)
        if (std::none_of(list.begin(), list.end(), [&](const arx::CaptureDevice &x) { return x.id == d.id; })) list.push_back(d);
      g_capdevs = list;
    }
    out = js;
    return true;
  }

  // ---- engine (pilots, adapters, scan): on the engine thread
  std::function<void()> fn;
  if (get && path == "/api/state") {
    fn = [&] { out = state_json(); };
  } else if (get && path == "/api/race") {
    // @rx: // no races in Play RX: every slot with no laps (the OBS pages read this)
    // @rx: fn = [&] {
    // @rx:   std::string p;
    // @rx:   for (int i = 1; i <= kMaxSlots; i++) p += (i > 1 ? ",{\"slot\":" : "{\"slot\":") + std::to_string(i) + ",\"laps\":0}";
    // @rx:   out = "{\"id\":0,\"running\":false,\"elapsed_s\":0,\"pilots\":[" + p + "]}";
    // @rx: };
    // @league-begin
    // the race record (with marshalling) once there has been a race; before that the raw timing
    fn = [&] { out = g_rr.id ? rr_json() : g_timing.race_json(); };
  } else if (post && starts("/api/result/")) {
    // confirm | discard | lap/N | pass/N | status/N | penalty/N
    const std::string act = path.substr(12);
    fn = [&, act] {
      std::string err;
      bool ok = true;
      if (act == "confirm") ok = rr_confirm(err);
      else if (act == "discard") rr_discard();
      else {
        const size_t sl = act.find('/');
        const int n = sl == std::string::npos ? 0 : std::atoi(act.c_str() + sl + 1);
        ok = rr_edit(act.substr(0, sl), n, body, err);
      }
      if (!ok) status = "409 Conflict";
      out = ok ? rr_json() : "{\"error\":" + q(err) + "}";
    };
  } else if (starts("/api/rh/levels")) {  // GET ?since=T: RH's gate graph; POST {node, enter, exit}: set a node's levels
    const double since = qnum("since", 0);
    fn = [&, post, since] {
      if (post) rh_set_levels(static_cast<int>(jnum(body, "node", -1)), jnum(body, "enter", -1), jnum(body, "exit", -1));
      out = rh_levels_json(post ? arx::now_s() : since);
    };
  } else if (starts("/api/rh")) {  // GET: RotorHazard's link; POST /api/rh/reconnect
    fn = [&, post] {
      if (post && path == "/api/rh/reconnect") rh_apply();
      out = rh_json();
    };
  } else if ((n = slot_of("/api/quads/"))) {
    // the slot's pilot's quads. GET: {pilot_id, quad, quads: [...]}. POST .../use {quad}: fly that one (its gate onto
    // the slot); .../new {name}: a new quad from the slot's gate now; .../rename {quad, name}; .../delete {quad}
    fn = [&, post, n] {
      const int64_t pid = active(n) ? g_app.slots[n]->pilot_id : 0;
      if (post && pid <= 0) {
        status = "409 Conflict";
        out = "{\"error\":\"Pick the pilot from the pilot list to keep their quads\"}";
        return;
      }
      if (post && g_store.is_open()) {
        const int64_t qid = static_cast<int64_t>(jnum(body, "quad", 0));
        if (ends("/use")) {
          if (g_store.set_active_quad(pid, qid)) quad_load(n, pid);
        } else if (ends("/new")) {  // a new quad of the timing now (it becomes the one flying)
          quad_save(n, true, clean_name(jstr(body, "name")));
        } else if (ends("/save")) {  // the timing now into the quad (a first quad made when there is none)
          quad_save(n, false, "");
        } else if (ends("/rename")) {
          g_store.rename_quad(qid, clean_name(jstr(body, "name")));
          std::string gate;  // the name only: the timing (and any unsaved change to it) stays
          int64_t id = 0;
          if (g_store.active_quad(pid, id, g_qp[n].name, gate)) g_qp[n].quad = id;
        } else if (ends("/delete")) {
          g_store.remove_quad(qid);
          quad_load(n, pid);
        }
      }
      out = "{\"pilot_id\":" + std::to_string(pid) + ",\"quad\":" + std::to_string(g_qp[n].quad) + ",\"quads\":" +
            (pid > 0 && g_store.is_open() ? g_store.quads_json(pid) : std::string("[]")) + ",\"dirty\":" + (quad_dirty(n) ? "true" : "false") +
            ",\"gate\":" + g_timing.config_json(n) + "}";
    };
  } else if (starts("/api/session")) {
    // GET: Unlimited / Elimination / the fun modes; POST {"kind": "unlimited" | "elimination" | koth ... | "", "every_s",
    // "max_lap_s", "laps", "time_s", "team", "target"} and the pilots as Quick race picks them: "count", "p1", "n1", "c1" ...
    fn = [&, post] {
      if (post) {
        const std::string k = jstr(body, "kind");
        if (g_flow.phase != "idle" && g_flow.phase != "finished") {
          status = "409 Conflict";
          out = "{\"error\":" + q(g_flow.phase == "results" ? "Confirm or discard the race in review first" : "A race is in progress") + "}";
          return;
        }
        if (sess_kind_ok(k) && jhas(body, "count")) {  // the pilots into the slots first (nothing changes if one is wrong)
          std::vector<Casual::P> ps;
          std::string err;
          if (!race_pilots(body, std::clamp(static_cast<int>(jnum(body, "count", 1)), 1, kMaxSlots), ps, err)) {
            status = "409 Conflict";
            out = "{\"error\":" + q(err) + "}";
            return;
          }
        }
        g_sess.kind = sess_kind_ok(k) ? k : "";
        if (jhas(body, "every_s")) g_sess.every_s = std::clamp(jnum(body, "every_s", 120), 15.0, 600.0);
        if (jhas(body, "elim_by")) g_sess.elim_by = jstr(body, "elim_by") == "laps" ? "laps" : "time";
        if (jhas(body, "out_every")) g_sess.out_every = std::clamp(static_cast<int>(jnum(body, "out_every", 1)), 1, 5);
        if (jhas(body, "grace")) g_sess.grace = std::clamp(static_cast<int>(jnum(body, "grace", 0)), 0, 3);
        if (jhas(body, "laps")) g_sess.laps = std::clamp(static_cast<int>(jnum(body, "laps", 3)), 1, 20);
        if (jhas(body, "time_s")) g_sess.time_s = std::clamp(jnum(body, "time_s", 180), 30.0, 1800.0);
        if (jhas(body, "rounds")) g_sess.rounds = std::clamp(static_cast<int>(jnum(body, "rounds", 1)), 1, 10);
        // "team": [slot 0 (unused), slot 1, ...] 0..4; "target": the same, seconds
        auto nums = [&](const char *key) {
          std::vector<double> v;
          const std::string s = jlist(body, key);
          for (const char *c = s.c_str(); *c;) {
            char *e;
            const double x = std::strtod(c, &e);
            if (e == c) {
              c++;
              continue;
            }
            v.push_back(x);
            c = e;
          }
          return v;
        };
        if (jhas(body, "team")) {
          const auto v = nums("team");
          for (int i = 0; i <= kMaxSlots; i++) g_sess.team[i] = i < static_cast<int>(v.size()) ? std::clamp(static_cast<int>(v[i]), 0, 4) : 0;
        }
        if (jhas(body, "target")) {
          const auto v = nums("target");
          for (int i = 0; i <= kMaxSlots; i++) g_sess.target[i] = i < static_cast<int>(v.size()) ? std::clamp(v[i], 0.0, 600.0) : 0;
        }
        if (jhas(body, "max_lap_s")) g_sess.max_lap_s = std::clamp(jnum(body, "max_lap_s", 60), 0.0, 600.0);
        if (jhas(body, "limit_s")) g_sess.limit_s = std::clamp(jnum(body, "limit_s", 30), 1.0, 600.0);
        if (jhas(body, "step_s")) g_sess.step_s = std::clamp(jnum(body, "step_s", 1), 0.0, 60.0);
        if (jhas(body, "leader")) g_sess.leader = std::clamp(static_cast<int>(jnum(body, "leader", 1)), 1, kMaxSlots);
        if (jhas(body, "need")) g_sess.need = std::clamp(static_cast<int>(jnum(body, "need", 0)), 0, 20);
        if (g_sess.kind == "gauntlet" && (jhas(body, "count") || jbool(body, "restart") || g_sess.gt.queue.empty())) gauntlet_reset();
        if (!g_sess.kind.empty()) {  // the slots as they are fly: no heat, no quick race
          g_heat.on = false;
          g_cas.on = false;
          emit("heat");
          emit("casual");
        }
        KP_LOGI("session: %s", g_sess.kind.empty() ? "off" : g_sess.kind.c_str());
      }
      out = session_json();
    };
  } else if (starts("/api/casual")) {
    // GET: the session; POST /api/casual: set one up; /api/casual/end; /api/casual/reset (the series score)
    fn = [&, get, post] {
      std::string err;
      if (post && path == "/api/casual") {
        if (!casual_setup(body, err)) {
          status = "409 Conflict";
          out = "{\"error\":" + q(err) + "}";
          return;
        }
      } else if (post && path == "/api/casual/end") {
        g_cas.on = false;
        emit("casual");
      } else if (post && path == "/api/casual/reset") {
        for (auto &p : g_cas.pilots) p.wins = 0;
        g_cas.races = 0;
        g_cas.winner.clear();
        emit("casual");
      } else if (!get) {
        status = "404 Not Found";
      }
      out = casual_json();
    };
  } else if (starts("/api/db/") || starts("/api/events") || starts("/api/heats/") || starts("/api/leagues") || starts("/api/races") || path == "/api/heat/unload") {
    fn = [&, get, post] { league_api(get, post, path, body, status, out); };
  } else if (starts("/api/backup")) {  // the full backup: Settings -> Backup
    fn = [&, get, post] {
      if (!backup_api(get, post, path, body, status, out)) status = "404 Not Found", out = "{\"error\":\"not found\"}";
    };
    // @league-end
  } else if (post && path == "/api/record/open") {  // show the recordings folder (on the race PC)
    fn = [&] {
      std::error_code ec;
      std::filesystem::create_directories(std::filesystem::absolute("rec", ec), ec);
      ShellExecuteW(nullptr, L"open", std::filesystem::absolute("rec", ec).wstring().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
      out = "{}";
    };
  } else if (post && (n = slot_of("/api/record/"))) {
    // the next `seconds` (default 1) of this pilot's raw IQ -> rec\<name>-<time>.cs16 + .json (diagnostics; Slots ->
    // Record signal, so a tester can send us a transmitter the decoder does not understand yet)
    fn = [&, n] {
      Slot *s = g_app.slots[n].get();
      if (!s || !s->rx.radio || s->rx.opening || !s->rx.radio->is_open()) {
        status = "409 Conflict";
        out = "{}";
        return;
      }
      CreateDirectoryW(L"rec", nullptr);
      SYSTEMTIME t;
      GetLocalTime(&t);
      char name[96];
      std::snprintf(name, sizeof name, "rec/pilot%d-%04d%02d%02d-%02d%02d%02d", n, t.wYear, t.wMonth, t.wDay, t.wHour,
                    t.wMinute, t.wSecond);
      const double secs = std::clamp(jnum(body, "seconds", 1), 0.1, 10.0);
      s->rx.radio->record(secs, name);
      KP_LOGI("pilot %d: recording %.1f s of IQ to %s.cs16", n, secs, name);
      std::error_code ec;
      const std::string folder = narrow(std::filesystem::absolute("rec", ec).wstring());
      out = "{\"file\":" + q(std::string(name) + ".cs16") + ",\"folder\":" + q(folder) + ",\"seconds\":" + std::to_string(secs) + "}";
    };
  // @league-begin
  } else if (get && path == "/api/voices") {  // the Windows voices installed on this PC, for Settings
    fn = [&] {
      std::string o = "[";
      for (const auto &v : g_voice.voices()) o += (o.size() > 1 ? "," : "") + std::string("{\"id\":") + q(v.id) + ",\"name\":" + q(v.name) + "}";
      out = o + "]";
    };
  } else if (post && path == "/api/voice/test") {
    fn = [&] {
      // a test plays even with the voice switched off
      g_voice.say("This is the Play League race voice. Pilots, fly through the start gate.", true);
      g_voice.tone(1000, 400);
      out = "{}";
    };
  } else if (get && path == "/api/flow") {
    fn = [&] { out = flow_json(); };
  } else if (post && path.compare(0, 10, "/api/flow/") == 0) {
    // start | next | skip | go | abort | recheck/N | apply/N | apply_all | manual/N {"on":bool}
    const std::string act = path.substr(10);
    fn = [&, act] {
      auto slot_arg = [&](const char *verb) {
        const size_t k = std::strlen(verb);
        if (act.compare(0, k, verb) != 0) return 0;
        const int v = std::atoi(act.c_str() + k);
        return v >= 1 && v <= kMaxSlots && g_app.slots[v] ? v : 0;
      };
      int n;
      if (act == "start") flow_start();
      else if (act == "next") flow_next();
      else if (act == "skip") flow_skip();
      else if (act == "back") flow_back();
      else if (act == "go" && g_flow.phase == "staging") flow_go();
      else if (act == "abort") flow_abort();
      else if ((n = slot_arg("recheck/"))) {
        flow_gate_restart(n);
        g_voice.say(pilot_name(n) + ", fly through the gate again.");
      } else if ((n = slot_arg("apply/"))) {
        if (!g_timing.apply_suggestion(n, g_flow.since[n], g_settings.passes)) status = "409 Conflict";
        else KP_LOGI("pilot %d: suggested gate settings applied", n);
      } else if (act == "apply_all") {
        for (int s : g_flow.slots)
          if (g_app.slots[s] && !g_flow.manual[s]) g_timing.apply_suggestion(s, g_flow.since[s], g_settings.passes);
      } else if ((n = slot_arg("manual/"))) {
        g_flow.manual[n] = jbool(body, "on");
      } else status = "404 Not Found";
      out = flow_json();
    };
    // @league-end
  } else if (post && path == "/api/lowlat") {  // {"slot": n}: show pilot n in the low latency window; 0 closes it
    fn = [&] {
#ifdef _WIN32
      const int n = static_cast<int>(jnum(body, "slot"));
      if (jhas(body, "solo")) {
        g_settings.lowlat_solo = jbool(body, "solo");
        save_settings();
        KP_LOGI("low latency: other feeds %s", g_settings.lowlat_solo ? "paused while it is on" : "keep running");
      }
      if (!jhas(body, "slot")) {  // just the switch
        lowlat_tick();
        out = "{\"slot\":" + std::to_string(g_lowlat.slot()) + "}";
        return;
      }
      if (n >= 1 && n <= kMaxSlots && active(n)) {
        KP_LOGI("low latency: pilot %d (%s)", n, lowlat_title(n).c_str());
        g_lowlat.show(n, lowlat_title(n));
      } else {
        if (g_lowlat.slot()) KP_LOGI("low latency: off");
        g_lowlat.show(0, "");
      }
      out = "{\"slot\":" + std::to_string(g_lowlat.slot()) + "}";
      lowlat_tick();
#else
      status = "404 Not Found";
      out = "{\"error\":\"Low latency mode is Windows only\"}";
#endif
    };
  } else if (path == "/api/settings") {
    fn = [&, post] {
      if (post) apply_settings(body);
      if (post && jhas(body, "one_adapter")) one_adapter_now();  // @league-line
      out = settings_json();
    };
  } else if (post && (path == "/api/node/feed" || path == "/api/node/release")) {  // feed node: a race PC asks for a slot / lets it go
    fn = [&] {
      if (!g_settings.node_mode) {
        status = "403 Forbidden";
        out = "{\"error\":\"That PC is not in feed node mode (Feed node in its side menu)\"}";
        return;
      }
      const std::string key = jstr(body, "key");
      if (path == "/api/node/release") {
        node_release(key);
        out = "{}";
        return;
      }
      const int n = key.empty() ? 0 : node_feed(key, body);
      if (!n) {
        status = "409 Conflict";
        out = "{\"error\":\"The feed node has no free slot\"}";
        return;
      }
      out = "{\"slot\":" + std::to_string(n) + "}";
    };
  } else if (post && path == "/api/pilots") {
    fn = [&] {
      const int s = add_pilot(jstr(body, "name"), jnum(body, "mhz"), jstr(body, "channel"), static_cast<int64_t>(jnum(body, "pilot_id")));
      if (!s) status = "409 Conflict";
      out = "{\"slot\":" + std::to_string(s) + "}";
    };
  } else if (post && (n = slot_of("/api/pilots/")) && ends("/remove")) {
    fn = [&, n] {
      if (!remove_pilot(n)) status = "409 Conflict";
      out = "{}";
    };
  } else if (post && (n = slot_of("/api/pilots/"))) {
    fn = [&, n] {
      if (!update_pilot(n, body)) status = "404 Not Found";
      // @league-begin
      // a channel picked by hand for a pilot from the list: theirs from now on (heats keep it)
      else if (!kRx && jhas(body, "mhz") && g_app.slots[n]->pilot_id > 0 && g_store.is_open() && !g_app.slots[n]->channel.empty()) {
        g_store.set_usual_channel(g_app.slots[n]->pilot_id, g_app.slots[n]->channel);
        KP_LOGI("%s's channel: %s", g_app.slots[n]->name.c_str(), g_app.slots[n]->channel.c_str());
      }
      // @league-end
      out = "{}";
    };
  } else if (post && path == "/api/adapters/name") {  // {"id": USB port, "name": "Gate left" ("" = none)}
    fn = [&] {
      const std::string id = jstr(body, "id");
      std::string nm = clean_name(jstr(body, "name"));
      if (id.empty()) {
        status = "400 Bad Request";
        out = "{}";
        return;
      }
      if (nm.empty()) g_adapter_names.erase(id);
      else g_adapter_names[id] = nm;
      save_adapter_names();
      out = "{}";
    };
  } else if (path == "/api/usb_check") {  // POST {"seconds": 20} starts it; GET: progress and results so far
    fn = [&, post] {
      if (post) usb_check_start(std::clamp(static_cast<int>(jnum(body, "seconds", 20)), 5, 120));
      out = usb_check_json();
    };
  } else if (post && path == "/api/adapters/rescan") {
    fn = [&] {
      refresh_adapters();
      out = "{}";
    };
  } else if (path == "/api/analyser") {
    // GET ?since=seq: what it has found (asking keeps it running); POST {"do": "start", "adapter", "band": check | fpv |
    // 5g | 2g}, {"do": "band", "band"}, {"do": "stop"}
    fn = [&, post] {
      std::string err;
      if (post) {
        const std::string what = jstr(body, "do");
        const auto band = arx::Analyser::band_of(jstr(body, "band"));
        if (what == "start") err = analyser_start(jstr(body, "adapter"), band);
        else if (what == "band") g_an.an->set_band(band);
        else analyser_stop("");
      }
      const size_t p = query.find("since=");
      out = analyser_json(p == std::string::npos ? 0 : std::strtoull(query.c_str() + p + 6, nullptr, 10));
      if (!err.empty()) status = "409 Conflict", out = "{\"error\":" + q(err) + "}";
    };
  } else if (post && path == "/api/scan") {
    fn = [&] {
      start_scan();
      out = "{}";
    };
  } else {
    return false;
  }
  if (!engine_call(fn)) {
    status = "503 Service Unavailable";
    out = "{\"error\":\"busy\"}";
  }
  return true;
}

// ---------------------------------------------------------------- the engine window
LRESULT CALLBACK engine_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  switch (msg) {
  case WM_APP_CALL:
    (*reinterpret_cast<const std::function<void()> *>(lp))();
    return 1;
  case WM_TIMER:
    if (wp == kTimerTiming) {
      feed_timing();
      if (!kRx) {  // Play RX: no race start
        rh_poll();    // @league-line
        flow_tick();  // @league-line
        heat_retune_tick();  // @league-line
        buzz_passes();  // @league-line
        race_state_save();  // a crash loses nothing of the race  // @league-line
      }
    }
    else poll_status();
    return 0;
  case WM_APP_ADAPTERS: {
    if (g_app.usb_thread.joinable()) g_app.usb_thread.join();
    g_app.usb_busy = false;
    std::string log, ids_before, ids_after;
    std::set<std::string> had;
    for (const auto &a : g_app.adapters) ids_before += a.id() + (a.superspeed ? "/3 " : "/2 "), had.insert(a.id());
    bool switched = false;
    {
      std::lock_guard<std::mutex> l(g_app.adapters_m);
      g_app.adapters = g_app.adapters_new;
      log.swap(g_app.adapters_log);
      switched = g_app.adapters_new_switched;
      std::string was, now;
      for (const auto &p : g_app.driver_problems) was += p.port + p.inf + p.service + ";";
      for (const auto &p : g_app.driver_problems_new) now += p.port + p.inf + p.service + ";";
      if (now != was)  // said once, when it starts and when it is fixed
        for (const auto &p : g_app.driver_problems_new)
          KP_LOGW("adapters: port %s \"%s\" is on the %s driver (%s), not WinUSB: Windows Update replaced it. "
                  "Remove %s and run Set up adapters", p.port.c_str(), p.name.c_str(),
                  p.service.empty() ? "no" : p.service.c_str(), p.inf.c_str(), p.inf.c_str());
      if (now != was && now.empty()) KP_LOGI("adapters: every adapter is on WinUSB again");
      g_app.driver_problems = g_app.driver_problems_new;
      g_app.receiver_infs = g_app.receiver_infs_new;
    }
    static bool first_list = true;
    for (const auto &a : g_app.adapters)
      if (!first_list && !switched && !had.count(a.id())) settle_adapter(a.id(), "plugged in");
    first_list = false;
    std::erase_if(g_settle_until, [](const auto &p) { return now_ms() >= p.second; });
    for (const auto &a : g_app.adapters) ids_after += a.id() + (a.superspeed ? "/3 " : "/2 ");
    std::istringstream ls(log);
    for (std::string line; std::getline(ls, line);) KP_LOGI("%s", line.c_str());
    if (ids_after != ids_before)  // the 5 s rescan only speaks up when something changed
      KP_LOGI("adapters: %zu found (%s)", g_app.adapters.size(), ids_after.empty() ? "none" : ids_after.c_str());
    assign_adapters();
    return 0;
  }
  case WM_APP_OPENED: {
    const int n = static_cast<int>(wp);
    Rx *rx = n == 0 ? &g_app.scanner : (g_app.slots[n] ? &g_app.slots[n]->rx : nullptr);
    if (!rx) return 0;
    if (rx->opener.joinable()) rx->opener.join();
    if (!rx->radio || !rx->radio->is_open()) {
#ifndef __linux__  // (the receiver's text is about Linux's udev rule)
      if (rx->error.find("permission denied") != std::string::npos)
        rx->error = "another program is using this adapter (is Play League or Play RX open twice?)";
#endif
      KP_LOGE("%s: could not open adapter %s: %s", n ? ("pilot " + std::to_string(n)).c_str() : "scan",
              rx->adapter.c_str(), rx->error.c_str());
      const std::string err = rx->error;
      release(*rx);
      rx->error = err;
      rx->retry_ms = now_ms() + reopen_delay_ms(rx->reopens++);
      if (n == 0) g_app.scan_running = false;
    } else if (n == 0) {
      rx->radio->scan();
    } else {
      Slot &s = *g_app.slots[n];
      s.gain_applied = g_timing.config(n).gain_db;
      s.cfg_seen = g_timing.config_version(n);
      s.level_t = 0;
      rx->radio->set_gain(s.gain_applied);
      set_antennas(*rx->radio);
      rx->radio->set_offset_tuning(g_settings.offset_tune);
      rx->radio->set_watch_rate(g_settings.msps == 40 ? 1 : 2);
      tune_slot(n);
    }
    return 0;
  }
  }
  return DefWindowProcW(hwnd, msg, wp, lp);
}

// ---------------------------------------------------------------- full screen (bound into the page)
#ifdef _WIN32
struct Fullscreen {
  bool on = false;
  WINDOWPLACEMENT wp{sizeof(WINDOWPLACEMENT)};
  LONG style = 0;
} g_fs;

void toggle_fullscreen(HWND hwnd) {
  if (!g_fs.on) {
    GetWindowPlacement(hwnd, &g_fs.wp);
    g_fs.style = GetWindowLongW(hwnd, GWL_STYLE);
    MONITORINFO mi{sizeof mi};
    GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &mi);
    SetWindowLongW(hwnd, GWL_STYLE, g_fs.style & ~WS_OVERLAPPEDWINDOW);
    SetWindowPos(hwnd, HWND_TOP, mi.rcMonitor.left, mi.rcMonitor.top, mi.rcMonitor.right - mi.rcMonitor.left,
                 mi.rcMonitor.bottom - mi.rcMonitor.top, SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
    g_fs.on = true;
  } else {
    SetWindowLongW(hwnd, GWL_STYLE, g_fs.style);
    SetWindowPlacement(hwnd, &g_fs.wp);
    SetWindowPos(hwnd, nullptr, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
    g_fs.on = false;
  }
}
#endif

std::filesystem::path find_web_dir() {
  // next to the exe (a packaged install), else the project's web\ (two up from build\win)
#ifndef _WIN32
  // the .app bundle: Contents/MacOS/<exe>, web pages in Contents/Resources/web
  if (std::filesystem::exists(std::filesystem::path(exe_dir()) / ".." / "Resources" / "web" / "index.html"))
    return (std::filesystem::path(exe_dir()) / ".." / "Resources" / "web").lexically_normal();
  for (const std::wstring &d : {exe_dir() + L"web", exe_dir() + L"../../web", exe_dir() + L"../web"})
    if (std::filesystem::exists(std::filesystem::path(d) / "index.html")) return std::filesystem::path(d).lexically_normal();
#endif
  for (const std::wstring &d : {exe_dir() + L"web", exe_dir() + L"..\\..\\web", exe_dir() + L"..\\web"})
    if (std::filesystem::exists(std::filesystem::path(d) / "index.html")) return std::filesystem::path(d);
  return std::filesystem::path(exe_dir() + L"web");
}

}  // namespace

#ifdef _WIN32
int WINAPI WinMain(HINSTANCE inst, HINSTANCE, LPSTR, int) {
  SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
#else
int main(int argc_in, char **argv_in) {
  // the same argument handling as Windows' wide command line
  std::vector<std::wstring> wargs;
  for (int i = 0; i < argc_in; i++) wargs.push_back(widen(argv_in[i]));
  std::vector<const wchar_t *> wptrs;
  for (auto &a : wargs) wptrs.push_back(a.c_str());
  auto _wtoi = [](const wchar_t *w) { return std::atoi(narrow(w).c_str()); };
  auto _wtof = [](const wchar_t *w) { return std::atof(narrow(w).c_str()); };
#endif
#ifdef ANALOGRX_SIM
  g_app.sim = true;
#endif
  // this thread: the window (WebView2 host) and, on Windows, the engine (its timers and messages)
#ifdef _WIN32
  arx::perf::name_thread("window + engine");
#else
  arx::perf::name_thread("window");
#endif
#ifdef _WIN32
  int argc = 0;
  LPWSTR *argv = CommandLineToArgvW(GetCommandLineW(), &argc);
#else
  const int argc = static_cast<int>(wptrs.size());
  const wchar_t *const *argv = wptrs.data();
#endif
  for (int i = 1; i < argc; i++) {
    const std::wstring a = argv[i];
    if (a == L"--sim" && i + 1 < argc) g_app.sim_files.push_back(narrow(argv[++i]));
    else if (a == L"--sim-adapters" && i + 1 < argc) g_app.sim_adapters = _wtoi(argv[++i]);
    else if (a == L"--sim-two-antennas") g_app.sim_two = true;
    else if (a == L"--sim-snr" && i + 1 < argc) g_app.sim_snr = _wtof(argv[++i]);
    else if (a == L"--port" && i + 1 < argc) g_app.port = _wtoi(argv[++i]);
    else if (a == L"--lan") g_app.lan = true;
    else if (a == L"--devtools") g_app.devtools = true;
    else if (a == L"-v") kp::set_log_debug(true);
    else if (a == L"--headless") g_app.force_headless = true;
  }
#ifdef __linux__
  {  // the window on a desktop (a display to show it on); headless on a Pi, as the service, over SSH, or when asked
    const char *x = std::getenv("DISPLAY"), *wl = std::getenv("WAYLAND_DISPLAY");
    const bool display = (x && *x) || (wl && *wl);
#ifdef ARX_LINUX_WINDOW
    g_headless = g_app.force_headless || !display;
#else
    (void)display;
#endif
  }
#endif
#ifdef _WIN32
  LocalFree(argv);
#endif
  kp::set_log_sink(log_sink);
  arx::set_fpvd_log([](int l, const char *line) { kp::logf(static_cast<kp::LogLevel>(l), "%s", line); });
#ifdef __linux__
  {
    const auto lf = data_dir() / "log.txt";
    std::error_code ec;
    std::filesystem::rename(lf, data_dir() / "log.prev.txt", ec);
    g_log_file = std::fopen(lf.string().c_str(), "w");
  }
#endif
  g_app.web_dir = find_web_dir();
  if (!kRx) restore_pending_apply();  // a restore asked for (Settings -> Backup): before anything is read  // @league-line
  load_settings();
  if (!kRx) restore_videos_start();  // @league-line
  KP_LOGI("%s %s %s: data in %s", kProduct, kVersion, g_app.sim ? "(simulated)" : "", narrow(data_dir().wstring()).c_str());
#ifdef _WIN32
  g_vcam.start(kProduct);
  vcam_apply();
  if (!g_app.sim) SetCurrentDirectoryW(data_dir().wstring().c_str());  // diagnostics (rec\) land there, not in Program Files
  _putenv_s("ARX_LUMA", g_settings.comb ? "comb" : "classic");
#else
  {  // diagnostics (rec/) land in the data folder, never inside the .app
    std::error_code ec;
    if (!g_app.sim) std::filesystem::current_path(data_dir(), ec);
  }
  setenv("ARX_LUMA", g_settings.comb ? "comb" : "classic", 1);
#endif
  kp::set_repair(g_settings.repair);
  kp::set_adaptive_comb(g_settings.acomb);
  kp::set_smooth_lines(g_settings.smooth_lines);
  kp::set_two_core_decode(g_settings.two_core);
  apply_voice_settings();
  if (g_settings.lan || g_settings.node_mode) g_app.lan = true;  // the setting (a feed node always), or --lan for this run
  {
    std::lock_guard<std::mutex> l(g_nodes_m);
    g_nodes_manual = g_settings.nodes;
  }
#ifdef __linux__
  if (g_headless) g_app.lan = true;  // headless: the browser on another device is the only way in
  KP_LOGI("Linux: %s", g_headless ? "headless" : "app window");
#endif
  if (!kRx) {
    // the pilot list, events and results (Play League)
    const std::string db = narrow((data_dir() / (g_app.sim ? L"league_sim.db" : L"league.db")).wstring());
    if (g_store.open(db, g_store_error)) daily_backup(), KP_LOGI("league database open (p5): %s", db.c_str());  // @league-line
    else KP_LOGE("league database %s: %s", db.c_str(), g_store_error.c_str());  // @league-line
    for (const auto &[pid, node] : g_store.rh_nodes()) g_rh_pref[pid] = node;  // each pilot's RotorHazard node  // @league-line
    rh_apply();  // RotorHazard timing, when it is on  // @league-line
  }

#ifdef ANALOGRX_SIM
  // the test transmitters: rec\sim_*.cs16 in the current folder, else in the project (two up from build\win)
#ifndef _WIN32
  for (const std::filesystem::path &dir : {std::filesystem::path("rec"), std::filesystem::path(exe_dir()) / ".." / ".." / "rec"}) {
    if (!g_app.sim_files.empty()) break;
    std::error_code ec;
    for (std::filesystem::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
      const std::string n = it->path().filename().string();
      if (n.rfind("sim_", 0) == 0 && it->path().extension() == ".cs16") g_app.sim_files.push_back(it->path().string());
    }
  }
#endif
  for (const std::wstring &dir : {std::wstring(L"rec\\"), exe_dir() + L"..\\..\\rec\\", exe_dir() + L"..\\rec\\"}) {
#ifndef _WIN32
    (void)dir;
    break;
#endif
    if (!g_app.sim_files.empty()) break;
#ifdef _WIN32
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((dir + L"sim_*.cs16").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
      do g_app.sim_files.push_back(narrow(dir + fd.cFileName));
      while (FindNextFileW(h, &fd));
      FindClose(h);
    }
#endif
  }
  try {
    arx::sim::configure(g_app.sim_adapters, g_app.sim_files);
    arx::sim::set_two_antennas(g_app.sim_two, g_app.sim_snr);
    KP_LOGI("sim: %d adapters, %zu transmitter recording(s)", g_app.sim_adapters, g_app.sim_files.size());
  } catch (const std::exception &e) {
    KP_LOGE("sim: %s", e.what());
  }
#endif

  // the engine's message-only window (timers, results from worker threads, calls from the HTTP threads)
#ifdef _WIN32
  WNDCLASSEXW wc{sizeof wc};
  wc.lpfnWndProc = engine_proc;
  wc.hInstance = inst;
  wc.lpszClassName = L"AnalogRXEngine";
  RegisterClassExW(&wc);
  g_engine = CreateWindowExW(0, wc.lpszClassName, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, inst, nullptr);
#else
  // macOS: the engine on a thread of its own (the window owns the main thread); everything below that touches
  // engine state runs before the loop starts or through it
  static EngineLoop engine_loop(engine_proc);
  g_engine = &engine_loop;
#endif
  load_adapter_names();
  load_pilots();
  race_state_restore();  // a heat, quick race session or race the app stopped during  // @league-line
  for (int i = 1; i <= kMaxSlots; i++) publish_info(i);
  std::thread([] {  // the capture devices' names (slots that take their video from one)
    auto list = arx::list_capture_devices();
    std::lock_guard<std::mutex> l(g_capdevs_m);
    g_capdevs = list;
  }).detach();
  SetTimer(g_engine, kTimerStatus, 250, nullptr);
  SetTimer(g_engine, kTimerTiming, 50, nullptr);
  refresh_adapters();
#ifndef _WIN32
  engine_loop.start();
#endif

  g_feeds.set_files_root([] { return dvr_folder(); });  // /dvr/<file>: recordings, with byte ranges  // @league-line
  g_feeds.set_backups([] { return backup_dir(); }, [](const std::string &p) {  // @league-line
    return p.compare(0, 18, "/api/backup/upload") == 0 ? backup_upload_target(p) : std::filesystem::path();  // @league-line
  });  // @league-line
  dvr_apply();
  live_apply();
  g_feeds.set_handler(api);
  g_feeds.set_broadcast(g_settings.obs_sources);
  g_feeds.set_sharp(g_settings.sharp_feeds);
  // feed node: each slot's gate levels and status for a race PC streaming it (/node/stream/N)
  g_feeds.set_node(
      [](int slot, double &cursor, std::vector<uint8_t> &out) {
        if (cursor < 0) cursor = arx::now_s() - 0.2;
        const auto v = g_timing.levels_since(slot, cursor);
        for (const auto &p : v) {
          uint8_t b[16];
          std::memcpy(b, &p.t, 8);
          std::memcpy(b + 8, &p.a, 4);
          std::memcpy(b + 12, &p.b, 4);
          out.insert(out.end(), b, b + 16);
        }
        if (!v.empty()) cursor = v.back().t;
      },
      [](int slot) {
        std::lock_guard<std::mutex> l(g_node_stat_m);
        return g_node_stat[slot];
      },
      [] { return arx::now_s(); });
  try {
    g_feeds.start(g_app.port, g_app.lan);
    KP_LOGI("UI and OBS feeds: http://%s:%d/  (web files: %s)", g_app.lan ? "<this-pc>" : "localhost", g_app.port,
            g_app.web_dir.string().c_str());
  } catch (const std::exception &e) {
    g_app.feed_error = e.what();
    KP_LOGE("HTTP server: %s", e.what());
  }
  node_apply();  // feed node mode: announce this PC; race PC: listen for nodes

  // shut down: radios first (their decoder threads push into the feed store), then the server
  auto shut_down = [] {
    static bool done = false;  // (only ever called on this thread)
    if (done) return;
    done = true;
    KillTimer(g_engine, kTimerStatus);
    KillTimer(g_engine, kTimerTiming);
    HWND e = g_engine;
    g_engine = nullptr;  // HTTP threads stop calling in
#ifdef _WIN32
    DestroyWindow(e);
#else
    e->stop();
#endif
    if (g_app.usb_thread.joinable()) g_app.usb_thread.join();
#ifdef _WIN32
    g_lowlat.show(0, "");  // the low latency window
#endif
    for (int i = 1; i <= kMaxSlots; i++)
      if (g_app.slots[i]) release(g_app.slots[i]->rx);
    release(g_app.scanner);
    g_rh.stop();  // @league-line
    g_live.stop();  // the Trackside streams
#ifdef _WIN32
    g_vcam.stop();
#endif
    g_dvr.stop();  // finishes the open recordings
    g_feeds.stop();
  };
#ifdef __APPLE__
  // Quit in the Dock, logging out, or another app's request ends the program at once, without coming back from the
  // window's loop below: shut down there too, or the radio threads run on into the exit and recordings stay unfinished
  mac_on_terminate(shut_down);
#endif

  // the window: the UI in WebView2 (its message loop also runs the engine window)
  int rc = 0;
#ifdef __linux__
  // headless: no window. Run until the service is stopped (SIGTERM) or Ctrl+C (SIGINT), then shut down in order.
  // (Also when the window could not start: the UI is still in a browser.)
  auto run_headless = [] {
    sigset_t set;
    sigemptyset(&set);
    sigaddset(&set, SIGINT);
    sigaddset(&set, SIGTERM);
    (void)g_signals_blocked;
    KP_LOGI("%s %s running headless: open http://<this-device>:%d/ in a browser (Ctrl+C or systemctl stop to quit)",
            kProduct, kVersion, g_app.port);
    // @league-begin
    // the buzzer (field-wifi.sh): 1 short = Play League is up and serving pages; 3 long = its web server failed
    if (!kRx) {
      const std::string b = g_app.feed_error.empty() ? " buzz 1" : " buzz 3 long";
      std::thread([b] { run_out(std::string(kFieldWifi) + b); }).detach();
    }
    // @league-end
    int sig = 0;
    sigwait(&set, &sig);
    KP_LOGI("signal %d: shutting down", sig);
  };
  if (g_headless) g_close_window = [] { kill(getpid(), SIGTERM); };  // a restart (restore)  // @league-line
  if (g_headless) run_headless();
#endif
#if !defined(__linux__) || defined(ARX_LINUX_WINDOW)
#ifdef __linux__
  else
#endif
#ifdef _WIN32
  if (g_app.force_headless) {  // --headless: no window (tests); the engine window's messages still run, until the program is ended
    KP_LOGI("%s %s running headless: http://localhost:%d/", kProduct, kVersion, g_app.port);
    MSG m;
    while (GetMessageW(&m, nullptr, 0, 0) > 0) TranslateMessage(&m), DispatchMessageW(&m);
  } else
#endif
  try {
    webview::webview w(g_app.devtools, nullptr);
    w.set_title(std::string(kProduct) + " " + kVersion + (g_app.sim ? " (simulated adapters)" : ""));
    w.set_size(1440, 900, WEBVIEW_HINT_NONE);
#ifdef _WIN32
    HWND top = static_cast<HWND>(w.window().value());
    w.bind("arxFullscreen", [top](const std::string &) -> std::string {
      toggle_fullscreen(top);
      return g_fs.on ? "true" : "false";
    });
    // the OBS password for scene switching: only the app window can read it (not other devices on the network)
    w.bind("arxObsPassword", [](const std::string &) -> std::string { return q(g_settings.obs_pass); });
#elif defined(__linux__)
    // a Linux desktop: WebKitGTK. Ctrl+C in the terminal or SIGTERM (logging out) closes the window, then the
    // app shuts down in order as on the other systems; closing the window quits.
    GtkWindow *top = GTK_WINDOW(w.window().value());
    gtk_window_set_default_size(top, 1440, 900);
    static std::atomic<webview::webview *> s_w{&w};
    std::thread([] {
      sigset_t set;
      sigemptyset(&set);
      sigaddset(&set, SIGINT);
      sigaddset(&set, SIGTERM);
      int sig = 0;
      sigwait(&set, &sig);
      KP_LOGI("signal %d: closing the window", sig);
      if (webview::webview *p = s_w.load()) p->dispatch([p] { p->terminate(); });
    }).detach();
    w.bind("arxFullscreen", [top](const std::string &) -> std::string {
      static bool on = false;
      on = !on;
      if (on) gtk_window_fullscreen(top);
      else gtk_window_unfullscreen(top);
      return on ? "true" : "false";
    });
    // the OBS password for scene switching: only the app window can read it; settings live on the engine thread
    w.bind("arxObsPassword", [](const std::string &) -> std::string {
      std::string p;
      engine_call([&] { p = g_settings.obs_pass; });
      return q(p);
    });
#else
    void *top = w.window().value();  // the NSWindow
    mac_window_setup(top, kProduct);  // menus (Edit: copy / paste in the page), a sensible minimum size
    if (auto wv = w.widget(); wv.ok()) mac_webview_dialogs(wv.value());  // the page's confirm() / prompt() / alert()
    w.bind("arxFullscreen", [top](const std::string &) -> std::string { return mac_toggle_fullscreen(top) ? "true" : "false"; });
    // the OBS password for scene switching: only the app window can read it; settings live on the engine thread
    w.bind("arxObsPassword", [](const std::string &) -> std::string {
      std::string p;
      engine_call([&] { p = g_settings.obs_pass; });
      return q(p);
    });
#endif
    w.bind("arxOpenExternal", [](const std::string &req) -> std::string {
      // ["http(s)://..."]: open in the system browser (e.g. to copy an OBS URL from there, the Discord link). Web links only.
      const size_t a = req.find('"'), b = req.find('"', a + 1);
      if (a != std::string::npos && b != std::string::npos) {
        const std::string url = req.substr(a + 1, b - a - 1);
        const bool web = url.compare(0, 7, "http://") == 0 || url.compare(0, 8, "https://") == 0;
        if (web && url.find_first_of("\"\\ ") == std::string::npos) ShellExecuteA(nullptr, "open", url.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
      }
      return "null";
    });
    w.navigate("http://localhost:" + std::to_string(g_app.port) + "/");
    g_close_window = [&w] { w.dispatch([&w] { w.terminate(); }); };  // @league-line
    w.run();
    g_close_window = nullptr;  // @league-line
#ifdef __linux__
    s_w = nullptr;
#endif
  } catch (const std::exception &e) {
    KP_LOGE("window: %s", e.what());
#ifdef __linux__
    KP_LOGW("no window: running headless, the UI at http://localhost:%d/ in a browser", g_app.port);
    run_headless();
#elif defined(_WIN32)
    const std::string msg = std::string("The ") + kProduct + " window could not start (" + e.what() +
                            ").\n\nIt needs the Microsoft Edge WebView2 Runtime, which Windows 11 includes. "
                            "The UI is also at http://localhost:" + std::to_string(g_app.port) + "/ in any browser.";
    MessageBoxA(nullptr, msg.c_str(), kProduct, MB_ICONERROR);
#else
    mac_alert(kProduct, std::string("The window could not start (") + e.what() + "). The UI is also at http://localhost:" +
                            std::to_string(g_app.port) + "/ in any browser.");
#endif
    rc = 1;
  }
#endif  // the window

  shut_down();
  // @league-begin
  if (g_restart) {  // a restore (Settings -> Backup): start again; the backup is put in place at the start
    g_store.close();
#ifdef _WIN32
    wchar_t exe[1024];
    const DWORD n = GetModuleFileNameW(nullptr, exe, 1024);
    std::wstring cmd = GetCommandLineW();
    STARTUPINFOW si{};
    si.cb = sizeof si;
    PROCESS_INFORMATION pi{};
    if (n > 0 && n < 1024 && CreateProcessW(exe, cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
      CloseHandle(pi.hThread);
      CloseHandle(pi.hProcess);
    } else {
      KP_LOGE("restart failed (%lu): start the app again to finish the restore", GetLastError());
    }
#else
    std::string exe = argv_in[0];
#ifdef __APPLE__
    char b[4096];
    uint32_t bn = sizeof b;
    if (_NSGetExecutablePath(b, &bn) == 0) exe = b;
#else
    char b[4096];
    const ssize_t bn = readlink("/proc/self/exe", b, sizeof b - 1);
    if (bn > 0) exe.assign(b, static_cast<size_t>(bn));
#endif
    execv(exe.c_str(), argv_in);
    KP_LOGE("restart failed: start the app again to finish the restore");
#endif
  }
  // @league-end
  return rc;
}
