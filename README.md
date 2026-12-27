# Play League

**Run your own FPV race day from one computer.** Plug in a cheap USB Wi-Fi adapter for each pilot, and Play League shows their
video, times their laps and runs the race.

### [⬇ Download for Windows](../../releases/latest) · [Mac](docs/INSTALL-MAC.md) · [Linux and Raspberry Pi](docs/INSTALL-LINUX.md) · [Discord](https://discord.gg/CyraVUs38j)

![Four pilots' video on the Live page during a race](docs/img/live.jpg)

## What it does

- **Video and lap timing from the same adapter.** Analog or HDZero, up to 8 pilots, no separate timer needed.
- **Runs the race for you.** Start tones, a voice that calls the laps, and results you can check and correct.
- **Whole events.** Qualifying, brackets, round robin and league tables, or just a quick race with friends.
- **Ready for OBS.** Overlays for the whole race day, and an editor to design your own.

[See everything it does →](docs/FEATURES.md)

## A quick look

**Race control.** Every pilot's video, laps and place on one page.

![The Race page with three pilots' video and lap times](docs/img/race.jpg)

**Brackets.** Results fill in the next heats for you.

![An event's bracket](docs/img/bracket.jpg)

**Lap timing you can see.** Each peak is a quad passing the gate. Drag the lines, or let Auto-tune set them.

![The signal graph with two gate passes](docs/img/timing.jpg)

<table>
<tr>
<td width="68%"><b>On your stream.</b> One OBS source shows every pilot, with places and lap times.<br><br><img src="docs/img/overlay.jpg" alt="The OBS overlay with four pilots"></td>
<td><b>From your phone.</b> Start and stop races from the start line.<br><br><img src="docs/img/phone.jpg" alt="The phone page during a race"></td>
</tr>
</table>

<sub>These are real screens from the app, running a simulated race with drawn video and made-up pilots.</sub>

## What you need

- A **Windows 10/11 PC**, an **Apple silicon Mac** or a **Linux PC**. A **Raspberry Pi** makes a lap timer for the field.
- One **RTL8812BU USB adapter** for each pilot, such as the TP-Link Archer T4U **v3** or the Cudy AC1300. Others that look the
  same often have a different chip, so [check the list](docs/HARDWARE.md) before you buy.
- A **USB 3 port** for each adapter.

Only timing laps? One adapter can time several pilots at once, without video.

## Your first race

1. **Install it** ([Windows](docs/INSTALL-WINDOWS.md), [Mac](docs/INSTALL-MAC.md), [Linux and Raspberry Pi](docs/INSTALL-LINUX.md)).
   A short guided setup helps you get a picture.
2. **Add your pilots** and give each one a slot and a channel.
3. **Put the adapters near the start gate**, fly each quad through it a few times and press **Auto-tune** on the Timing page.
4. Open **Race → Quick race**, pick a format and press **Start race**.

> **Play League is experimental.** Do a few practice races before you rely on it for an event.

## Help and guides

| | |
|---|---|
| **Something isn't working** | [Troubleshooting](docs/TROUBLESHOOTING.md), or ask on [Discord](https://discord.gg/CyraVUs38j) |
| **An adapter stopped after a Windows update** | [How to fix it](docs/INSTALL-WINDOWS.md#adapter-stopped-working-after-a-windows-update) |
| **What each part does** | [Features](docs/FEATURES.md) |
| **Which adapter to buy** | [Hardware](docs/HARDWARE.md) |
| **Change the code** | [Build from source](docs/BUILD.md) · [How it works](docs/TECHNICAL.md) |

Only want the video? [Play RX](https://github.com/scerstt/PlayRX) is the same receiver without the racing.

## Thank you

Play League is built on the work of [gilankpam](https://github.com/gilankpam), [snokvist](https://github.com/snokvist),
[OpenIPC](https://github.com/OpenIPC), [Auburn](https://github.com/Auburn), [Uncle-Wade](https://github.com/Uncle-Wade) and
[endymuhardin](https://github.com/endymuhardin). [Full credits](docs/CREDITS.md).

Free software under the [GNU GPL, version 2](LICENSE), with no warranty. Not affiliated with Realtek, TP-Link, Cudy, Apple,
HDZero, OBS, FPV Trackside, RotorHazard or MultiGP.
