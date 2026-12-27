# How Play League works inside

For people who want to change it. Installing and using it: the [README](../README.md).

Built on [kepyur](https://github.com/gilankpam/kepyur), which does the radio and video decoding through
[wifi-sdr](https://github.com/snokvist/wifi-sdr) and [devourer](https://github.com/OpenIPC/devourer).

Two apps come from one codebase (`src/app/main.cpp` + `web`), sharing the receivers, the decoder and the OBS feeds:

- **Play League** (`PlayLeague.exe`): the receivers plus racing. This repository is its home.
- **Play RX** (`PlayRX.exe`, `ARX_EDITION_RX`): the receivers only. It is released from
  [its own repository](https://github.com/scerstt/PlayRX), made from this source without the parts between
  `@league-begin` and `@league-end` (and lines marked `@league-line`). Keep those markers in place when you change code.

They keep separate settings and cannot run at the same time (both use the adapters and port 8090). "Next to the exe" below
means the data folder: `%APPDATA%\Play League`, `~/Library/Application Support/Play League` or `~/.local/share/play-league`
(the simulated builds do keep theirs next to the exe).

## Use

- `PlayRX.exe` — Live, Feeds, Adapters & scan, Settings, Log. `PlayLeague.exe` adds Timing (gate tuning,
  spectrum), Race start and Race. **F11** is full-screen video. The same UI is at `http://localhost:8090/`
  in any browser; with `--lan` other PCs and tablets can use it too.
- `PlayRX_sim.exe` / `PlayLeague_sim.exe [--sim-adapters N] [--sim FILE.cs16 ...]` — the same app with simulated adapters and
  transmitters (default: every `rec/sim_*.cs16`, made by `scripts/build.sh`). Use it without hardware.
- `gen_testsignal.exe OUT [--mhz 5769] [--label R4] [--pal] [--cnr 25]` — a synthetic analog transmitter
  (colour bars, a channel label, a moving box) as raw IQ.
- kepyur's tools: `kepyur/kp_replay.exe REC.cs16` (decoder numbers), `kepyur/kp_live.exe --test 1 60`
  (60 s USB stream test at 40 MS/s, the first thing to run on new hardware).

## Pilots, OBS and lap timing

- **Settings:** which channel bands the pickers offer (Raceband only by default; Fatshark, Boscam A/B/E and
  Lowband can be turned on) and network access for tablets. Saved in `settings.cfg` next to the exe.
- **Slots:** who flies in slots 1–8 right now, each with a free adapter of its own; slots and their gate
  settings are saved in `pilots.cfg` next to the exe. Loading a heat fills them; a name can also be typed in.
  Adapters stay open: a slot a smaller heat doesn't use (or a removed pilot's) is parked with its radio
  running, and every adapter without a pilot runs as a warm spare, so the next pilot starts in a second or two
  instead of waiting for an adapter bring-up. The scanner borrows a spare's adapter and gives it back.
- **Pilots and events (Play League):** the pilot list (name, callsign, club, the bands their transmitter can
  do), events (pilots per heat, formats), heats and confirmed results live in `league.db` (SQLite) next to
  the exe. *Generate qualifying round* splits the entrants into heats with channels: each pilot keeps their
  own channel (the one last picked for them on the Slots page) unless it clashes with another pilot's, and the
  rest are well spaced (Raceband R1/R3/R6/R8 for four with none set). *Load heat* puts its pilots in the slots,
  which retune. Changing a pilot's channel on a heat (event or bracket page) makes it their channel: their other
  heats not yet raced follow (a pilot it clashes with there is planned again), and a loaded heat retunes at once
  (after the race, if one is on). Raced heats keep their channels. A raced heat's **Laps** button shows the race lap by lap
  (time to the gate, every lap, who led each lap, fastest lap), as on the OBS result. The race cameras and the
  standings show each pilot's gate time (start tone to the first gate pass). OBS pages reload themselves when
  Play League's pages change, so an update shows without refreshing the sources in OBS. Formats: first to N laps by default (qualifying and mains); also fastest 3 consecutive laps in a
  time window (the lap at the horn counts), most laps in a time, and practice. A race ends by itself when everyone has finished,
  then goes to **review** on the Race page: strike out a pass, add a missed lap, DNF/DQ, penalties, then
  **Confirm result**. `+ Lap` during the race enters a lap the gate missed. Each event shows its qualifying
  ranking and a practice board (fastest laps). Settings → *Races without a heat* sets the format of a quick
  race run on whoever is in the slots.
- **Export, reports, backups (Play League):** *Export CSV* on the Pilots, event, league and pilot pages (opens in
  Excel); *Print report* on event and league pages (the print dialog offers Save as PDF). *Import CSV* on the
  Pilots page adds pilots from a file (name, callsign, club, bands columns; names already listed are skipped).
  Each pilot has a profile (results, wins, podiums, best laps, event finishes). `league.db` is copied to
  `backups\` each day the app starts (30 kept) and on *Back up now* (Settings → League data).
- **Broadcast (Play League):** `/overlay/auto` is one OBS source for the whole day (1920×1080, transparent): the
  loaded heat as *up next* / *on the start*, the countdown, a live timing tower (positions, laps, gap to the
  leader, a flash on each gate pass), then the result lap by lap (gate time, every lap, best, best 3, time, gap;
  green: leading after that lap, purple: fastest lap; provisional in review), then up next for the following
  heat. `?only=next|countdown|hud|result` shows one part alone.
- **Race day with video (Play League):** `/overlay/grid` is every pilot's video in one source (1920×1080, not
  transparent), laid out by how many fly, with the race day on it: up next over the feeds (blurred), the
  countdown, each tile's position, lap, lap timer, last / best / gap, then the final places stamped, then the
  result lap by lap (as on the Race day overlay). Tiles follow
  race position and slide when it changes (▲ / ▼ for a few seconds); P1 glows. `?order=slot` keeps slot order,
  `?blur=0` leaves the feeds sharp under up next.
- **OBS scene switching (Play League):** Settings → OBS. Turn on OBS's WebSocket server (Tools → WebSocket
  Server Settings), enter its address and password, *Connect*, then pick a scene for pre-race (video check to
  countdown), race (from the start tone) and results. The Play League window on the race PC does the
  switching; the password is saved in `settings.cfg` on this PC and only that window can read it.
- **OBS page:** every source the app offers with what it is, the size to set, a copy button and a live preview
  (pilot feeds, overlays, raw video), and the OBS scenes as buttons (click to put one on air). The bracket and
  leaderboard overlays take `?event=current` / `?league=current` to follow the loaded event, so one source does
  every race day.
- **DVR (Settings → Recording):** every slot recorded all the time as H.264 MP4 (Windows' own encoder, on the GPU
  when there is one; fragmented MP4, so a file plays while it is written and survives a crash), 5-minute files,
  one folder per day, `<time>_slot<N>_<pilot>.mp4` with a `.mp4.json` beside it (pilot, start / end in ms).
  **Record** on the Live page starts and stops it for every feed and shows the time recorded; it is on by default.
  Default folder Videos\Play League (changeable); disk limit 100 GB (changeable): oldest deleted first, footage
  marked Keep never. *When a feed is lost* sets how long its recording
  waits for it, in the same file (0 to 60 s, 10 by default); then the file is finished, the Live page says recording is
  paused for that feed (`dvr.waiting` in the state), and a new file starts by itself when it is back. *Record no signal / static* (off by default) goes on recording a feed with no signal: analog static,
  else black. Quality: Small 2, Standard 4, High 8, Best 15 Mbit/s for an analog picture (0.9 / 1.8 / 3.7 / 6.9
  GB per pilot per hour; HDZero about 1.7 times that), or a custom bitrate. Live video never waits on it. Served at `/dvr/<file>` with byte
  ranges (seeking).
- **Replay page:** the races (the live one too), each pilot's footage in step with the race clock, every pass on
  a timeline and as lap chips; play, frame step, slow motion, scrub. Void a lap or DQ from here, with what it
  changes spelled out first; a confirmed result is reopened (Edit this result) and saved again. Races record their
  start to the millisecond for this. *OBS* sends what you watch to the `/replay/out` source (1440×1080); *On air*
  cuts OBS to the replay scene (Settings → OBS → Replay). `dvr_test REC.cs16 OUT.mp4` checks the encoder.
- **Event types (Play League):** *Qualifying + bracket* (MultiGP, below); *Round robin*: each *Generate round*
  reshuffles the heats so pilots meet as many rivals as possible, every heat is first to N laps and scores points
  by place (default 4, 3, 2, 1; editable), most points wins; *1v1 duels*: qualifying seeds a bracket of
  head-to-head duels (single or double elimination, 2 to 32 pilots, optional best of 3), byes go through.
- **RotorHazard timing (Play League):** Settings → RotorHazard timing. Play League stays the host (events, heats,
  brackets, OBS, video) and takes lap times from a RotorHazard timer on the network (Socket.IO, port 5000). With
  RotorHazard's admin login it puts the pilots on RotorHazard's nodes in slot order (slots 2 and 5 in use: nodes
  1 and 2), sets each node to its pilot's channel (again whenever pilots or channels change), and starts
  RotorHazard's race on Play League's start tone, stopping it with ours. *RotorHazard laps* mode uses
  RotorHazard's own laps (select a heat in RotorHazard with a pilot on each node in use); *Gate crossings* mode
  times RotorHazard's raw crossings itself, no RotorHazard race needed. Marshalling, results and points work as
  with the adapters' timing; the gate check is skipped. The Timing page then shows RotorHazard's gate: each
  node's live RSSI, crossings and passes, with its enter / exit levels to drag or type (set on RotorHazard).
- **Quick race (Play League):** no event needed. *Solo*: one pilot against the clock, personal bests shown and
  called out when beaten. *1v1*: two pilots (from the list or guests) head to head, one race or best of 3 / 5
  with the series score kept. Pick the format (first to N laps, fastest 3 laps, most laps in a time, practice),
  *Put in the slots*, then *Start race*. Results are saved like any race (pilot profiles show them); the auto
  OBS overlay announces the matchup.
- **Marshalling:** during the race and in review: strike or restore passes, + Lap, OK / DNF / DNS / DQ;
  in review also penalties and laps at a given time. *Edit result* on a heat reopens its confirmed result;
  *Save changes* updates it, and the bracket and points follow. Click a pilot under the event's Entrants to
  disqualify them from the whole event (bracket heats not yet raced, final order and league points).
- **Brackets (Play League):** after qualifying, *Make bracket* on the event builds the mains, seeded from the
  qualifying ranking: MultiGP double elimination (8 or 16 pilots) or single elimination, heats of 4 with the
  top 2 going through, and optionally a chase-the-ace final (flown again until a pilot has won it twice).
  Each heat fills in, with channels, as the heats before it are confirmed; the bracket's final places become
  the event's result for league points. OBS: `/overlay/bracket?event=N` (1920×1080, transparent).
- **Leagues (Play League):** a season of events. Pick the league on each event. Pilots earn points for where
  they finish each event (or each heat: the league's choice) from an editable table (default 10, 8, 6, 4, 3,
  2, 1), plus a bonus for the fastest lap. Brackets never use points. OBS leaderboard: `/overlay/board?league=N`
  (the league table) or `/overlay/board?event=N` (qualifying), 1920×1080, transparent; `&top=N` to limit.
- **OBS:** every slot has a fixed Browser Source URL, `http://localhost:8090/pilot/N` (1440×1080): the
  video with name tag and lap counter (`?name=0` / `?laps=0` hide them; `?slot=1` adds the slot number to the
  name tag, off by default so it isn't read as a race position). `/overlay/race` (1920×1080, transparent) is
  the live standings.
  Video goes over WebSockets, so any number of sources can run at once.
- **Guided race start** (Settings, on by default): Start race walks through a video check, a gate check
  (each pilot flies through the start gate; verdicts and suggested enter/exit from their own passes; **Skip**
  goes straight to staging), a review, staging, then a random-delay start tone. Spoken instructions and lap
  callouts use Windows speech on the race PC, whichever device is driving the race.
- **Lap timing (experimental):** path A (the video antenna) gives the picture; path B can be a gate
  antenna. A lap is the peak of each rise above *enter* that ends below *exit*, as RotorHazard does. Tune
  it on the Timing page: signal graph with draggable lines, gain, live spectrum and waterfall. Use a
  **fixed gain** for timing; the chip's automatic gain flattens the peaks.
- **Two-antenna video (experimental):** with two video antennas on an adapter, set the slot's *Video
  antennas* to **A + B combined** (Slots page). Paths A and B come from one chip in step, so they are added
  together before demodulation (maximal-ratio combining, src/radio/combine.cpp): when one antenna fades the
  other carries the picture. The Slots page shows B's share and the gain. B is then a video antenna, not a
  gate antenna, so timing uses *Best of A/B*; keep the adapters near the start gate. Costs ~10% of a core
  per adapter. Measure it: Record saves both paths (PREFIX.cs16 + PREFIX_b.cs16), then
  `ab_test PREFIX.cs16` compares A only, B only, goggle-style switching and combined; `ab_test REC.cs16 --synth`
  does the same with two fading antennas made from a one-path recording. Simulator: `--sim-two-antennas
  [--sim-snr DB]`. Diversity, Fusion or one antenna is chosen on the Live page or in Settings → Receivers.
- **fpvDROID (src/radio/fpvd.*, third_party/fpvdroid):** a third choice, analog only: the fpvDROID app's decoder and antenna
  combining (by Auburn, GPL-2.0) in place of ours, built with its namespace renamed. Its switches (`fd_recover`, `fd_noise`,
  `fd_hold`, `fd_levels`) are in Settings → Picture. On our weak recordings: 96 % of lines held where Diversity breaks up,
  at about a third of Fusion's processor time.
- **Fusion (src/radio/fuse.*):** a 5-sample filter per antenna instead of one weight, set every block from the FM
  carrier's constant strength. For weak signals and reflections; fades to Diversity's weights on a clean signal and to
  nothing special without one. Adds 0.1 us. `ab_test` compares it too.
- **Tune beside the channel (Settings → Receivers, on by default):** the 8812BU tunes to the 5 MHz Wi-Fi grid,
  which puts every analog channel within 2.5 MHz of the chip's DC point, inside the video's swing (R5 5806 on
  5805: the black level sat on it). The chip's DC filter eats whatever dwells there and rings when the picture
  moves off it: stripes at the left edge and ghost outlines that goggles don't show. Watching, the hardware
  centre is put ~4 MHz (20 MS/s) / ~6 MHz (40 MS/s) to one side instead (patches/wifi-sdr-0002-centre-hint.patch).
  `eq_test REC.cs16 --step` shows the effect in a recording: the signal sagging through blanking and ringing at
  the start of the picture.
- **Picture shape and OBS size:** analog video is 4:3; the decoder's 720×480 has non-square pixels. The app and the
  `/pilot/N` OBS page draw it 4:3 at about the size it is shown (480 lines for tiles, up to 1440×1080 for an OBS
  1080p Browser Source) with high-quality scaling. The raw `/feed/N.mjpg` and `/snapshot/N.jpg` stay 720×480:
  in OBS, stretch those to 4:3 (Transform → Edit Transform → Bounding Box 4:3, Stretch to bounds).
- **Smooth lines (Settings → Receivers, on by default):** each field's lines go in their own place (field B is the
  upper one, measured: `eq_test REC.cs16 --jitter`) and the lines between are interpolated along edges, instead of
  every line shown twice. No stair-steps, no up-and-down shimmer, no delay; ~9% of a core per adapter
  (patches/kepyur-0004-smooth-lines.patch).
- **Clean OSD edges (Settings → Receivers, on by default):** an adaptive comb (NTSC, comb filter on). Where the
  line before clearly differs (OSD text, horizons) brightness falls back to the notch and colour is faded; colour is
  also combed line against line, which cancels the rainbow fringes on character strokes. On the 11 Nov recording:
  false colour on the OSD halved, around it -57% (patches/kepyur-0003-adaptive-comb.patch). No delay.
- **Sparkle repair (Settings → Receivers):** the sparkles of a weak picture are FM clicks, where the carrier's
  envelope collapses. The front end marks those instants; the decoder, which draws each line about a line after
  it arrives, patches the picture over each mark and keeps a badly broken line from the last field (up to ~67 ms
  old). Sync is untouched and nothing is held back, so it adds no latency (patches/kepyur-0002-sparkle-repair.patch).
  `ab_test REC.cs16 --synth --dump DIR` shows it: picture error and frames with and without it.

### Guided setup

`#/setup` (views.setup in `web/app.js`): opens at the start of a new installation until it is finished or closed
(`setup_done` in the settings; settings from before it existed count as done), and from Settings → Guided setup. It has no
settings of its own: every step changes the same feeds and settings as the page it stands in for.

### What's new

`web/changelog.js` lists every version and what changed in it: the What's new page (side menu, or a click on the version
number) and the note shown after an update until it is closed (`seen_version` in the settings; a new install starts
without it). Every version needs its entry on top: `scripts/check-changelog.js` stops `stage-win.sh` and
`export-rx.js` otherwise. Changes that are only in Play League end with `'league'],  // @league-line`.

## Build

See the README, *Build from source*. `scripts/build.sh` does the build again afterwards, test transmitters included.

kepyur is a git submodule and is used unchanged; Windows differences live in `src/platform/` and the
top-level `CMakeLists.txt`, and changes to it in `patches/`.

## Packages

```sh
scripts/build-libwdi.sh   # once: build/wdi/wdi-simple.exe, the WinUSB driver tool (needs build/libwdi-src and build/wdk8, see the script)
scripts/package.sh        # -> dist/PlayLeague-Setup-<VERSION>.exe (NSIS)
scripts/make-source.sh    # -> dist/playleague-source-<VERSION>.tar.gz: what the Mac and Linux installs build from
```

The installer is for all users, into Program Files (64-bit): the app, its DLLs, the web UI, the licences, Start menu and
desktop shortcuts and an uninstaller, and it checks for the WebView2 runtime. Uninstalling leaves the data folder. With the
driver tool built, setup also lists the RTL8812BU adapters plugged in and, after a yes, sets the WinUSB driver on them. The
installer is not code-signed yet: Windows warns about it, and PCs with Smart App Control on may block it.

## Layout

- `src/app/` — the engine (adapters, a kepyur radio per pilot, scan, timing) and the WebView2 window.
- `web/` — the UI and its design system (`arx.css` tokens and components, `arx.js` helpers): the app
  (`index.html`, `app.js`) and the OBS pages (`pilot.html`, `overlay-race.html`). Served from disk, so UI
  changes need no rebuild.
- `src/feeds/` — HTTP + WebSocket server (video at `/ws/feed`, live events at `/ws/events`), JPEG encoding
  (Windows WIC). `src/timing/` — lap detection.
- `src/rh/` — the RotorHazard link (Socket.IO client).
- `src/league/` — the pilot list, events, heats and results (SQLite), race scoring, channel planning;
  `tools/league_test.cpp` checks the scoring.
- `src/radio/` — kepyur's radio with adapter selection, signal levels and spectrum; adapter listing.
- `src/sim/` — simulated adapters and gate passes. `src/platform/` — POSIX stand-ins for kepyur.
- `tools/` — `gen_testsignal`. `third_party/kepyur` — radio, decoder, tools (wifi-sdr and devourer inside).

## License

GPL-2.0, see [LICENSE](../LICENSE) and [NOTICE.txt](../NOTICE.txt).
