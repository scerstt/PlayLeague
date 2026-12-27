# Credits and licence

[← Back to the front page](../README.md)

Play League is built on [kepyur](https://github.com/gilankpam/kepyur), which does the radio and the video decoding through
[wifi-sdr](https://github.com/gilankpam/wifi-sdr) and [devourer](https://github.com/OpenIPC/devourer). Its HDZero decoder and
much of its USB 3 recovery come from [fpvDROID](https://github.com/Auburn/fpvDROID) by Auburn.

Thank you to [gilankpam](https://github.com/gilankpam) (kepyur), [snokvist](https://github.com/snokvist) (most of wifi-sdr,
the adapter's raw signal), [OpenIPC](https://github.com/OpenIPC) (devourer), [Auburn](https://github.com/Auburn) (fpvDROID) and
[Uncle-Wade](https://github.com/Uncle-Wade), who brought fpvDROID's steady fields in a weak signal to Play RX.
The fast adapter start, the quicker reconnects and the fewer stream restarts come from Uncle-Wade's own fork, and the macOS build
fixes in 0.9.3.86 from [endymuhardin](https://github.com/endymuhardin).

Play League is free software under the **GNU General Public License, version 2** ([LICENSE](../LICENSE)), as required by
wifi-sdr and devourer, which it is built on. It comes with no warranty. Built with:

| Component | Licence |
|---|---|
| [kepyur](https://github.com/gilankpam/kepyur) (decoder, radio) | GPL-2.0 |
| [wifi-sdr](https://github.com/gilankpam/wifi-sdr) (raw samples from the adapter) | GPL-2.0-only |
| [fpvDROID](https://github.com/Auburn/fpvDROID) (the analog decoder behind the fpvDROID choice, HDZero decoder, USB 3 recovery, antenna alignment, steady fields in a weak signal) | GPL-2.0 |
| [devourer](https://github.com/OpenIPC/devourer) (userspace Realtek USB driver) | GPL-2.0 |
| [libusb](https://libusb.info) | LGPL-2.1 |
| [libwdi](https://github.com/pbatard/libwdi) (driver setup in the Windows installer) | LGPL-3.0 |
| [webview](https://github.com/webview/webview) (the window: Microsoft Edge WebView2 on Windows, WKWebView on macOS) | MIT |
| [SQLite](https://sqlite.org) (pilots, events, results) | Public domain |
| [libjpeg-turbo](https://libjpeg-turbo.org) | IJG / BSD-style |
| winpthreads (MinGW-w64 runtime, Windows) | MIT-style |

devourer contains Realtek's firmware for the RTL8822B chip (as a C array), which ends up inside the Play League
program. That firmware is Realtek's, not covered by the GPL; it is distributed as devourer distributes it. See
[NOTICE.txt](../NOTICE.txt).
