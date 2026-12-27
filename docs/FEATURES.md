# Everything Play League does

[← Back to the front page](../README.md)

## Lap timing

- A lap is the moment the quad's signal peaks as it passes the gate. The **Timing** page shows the live signal with the enter
  and exit levels to drag, a spectrum and an auto-tune.
- **Timing only** (Settings → Receivers) turns the video off. One adapter then times 2 or 3 pilots on neighbouring channels,
  or up to 4 with **Everyone on one adapter**, on F1, F2, F3 and F4. Four on one adapter is new: try it before race day.
- Missed or extra passes can be fixed during the race and in review: strike a pass, add a lap, DNF, DQ or a penalty. The
  near misses at the gate are kept, so a missed lap is one click.
- **RotorHazard:** Play League can take the laps from a RotorHazard timer on your network instead, and sets its nodes to the
  pilots' channels.

## Races and events

- **Race formats:** first to N laps, fastest 3 laps in a row, most laps in a time, and practice.
- **More ways to race:** Unlimited, Elimination, King of the hill, Target time, Consistency, Team relay, Team pursuit, Streak,
  Mirror, Gauntlet, Pit stop and Beat the clock.
- **Events:** qualifying then a bracket (MultiGP-style double elimination, or single), round robin with points, or 1v1 duels.
  Heats and channels are planned for you.
- **Leagues:** a season of events with a points table you can edit.
- Pilot profiles, CSV import and export, printed reports, and a **Backup** of everything in one file.

## Video

- **Live:** every pilot's picture at once, analog or HDZero, 4:3 or 16:9, with both antennas of each adapter combined
  (**Diversity**, **Fusion** or **fpvDROID**).
- **Recording and Replay:** every pilot as an MP4. **Replay** plays them in step with the race clock, in slow motion too, and
  can go on air in OBS.
- **Feed node:** a second computer can receive some of the pilots and send their pictures over the network.
- **Low latency mode** (Windows): one pilot in a window of its own, each line drawn the moment it arrives.

## On screen

- **OBS:** the OBS page has an address for every pilot and overlay, with copy buttons and previews. **Race day** is one source for
  the whole day: up next, countdown, live positions, then the result. There are also a video grid of all pilots, a bracket
  and a leaderboard.
- **Layout editor:** design your own overlays, with your fonts and sponsors.
- Play League can switch your **OBS scenes** by itself as the race goes on.
- **FPV Trackside:** each pilot as an RTMP stream. **Webcams** (Windows): each pilot as a camera for other programs.
- Phones, tablets and other computers can open the same pages with **Settings → Network** on. Anyone on that network can
  then use them, so do this on a network you trust.

## Finding your way

- **Guided setup** checks the adapter and helps you get a first picture. **Settings → Guided setup** opens it again.
- **Analyser** listens for what else is on the air and says which channels are clear.
- **What's new** lists what changed in each version, and **Log** shows what the receivers are doing.

## What works where

| | Windows | macOS | Linux |
|---|---|---|---|
| Lap timing, race control, events, OBS pages | ✓ | ✓ | ✓ |
| Race voice and tones | ✓ | ✓ | ✓ (`espeak-ng`) |
| Live video, HDZero, feed node | ✓ | ✓ | ✓ |
| Recording and Replay | ✓ | ✓ (little tested) | ✓ (little tested) |
| FPV Trackside (RTMP) | ✓ | ✓ (little tested) | ✓ (little tested) |
| Low latency mode | ✓ | – | – |
| Pilots as webcams for other programs | ✓ | – | – |
| USB video receivers / capture cards | ✓ | – | – |
| Its own Wi-Fi at the field | – | – | Raspberry Pi |
