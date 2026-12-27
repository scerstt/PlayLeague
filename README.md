# Play League

**Run your own FPV race day from one computer.** Plug in a cheap USB Wi-Fi adapter for each pilot, and Play League shows their
video, times their laps and runs the race.

### [⬇ Download for Windows](../../releases/latest) · [Mac](docs/INSTALL-MAC.md) · [Linux and Raspberry Pi](docs/INSTALL-LINUX.md) · [Discord](https://discord.gg/CyraVUs38j)

![Four pilots' video on the Live page during a race](docs/img/live.jpg)

## What it does

- **Video and lap timing from the same adapter.** Analog or HDZero, up to 8 pilots, no separate timer needed.
- **Runs the race for you.** Start tones, a voice that calls the laps, and results you can check and correct.
- **Whole events.** Qualifying, brackets, round robin and league tables, or just a quick race with friends.
- **Goes out to the field.** A Raspberry Pi and your phone make a [portable lap timer](#take-it-to-the-field-with-a-raspberry-pi).
- **Ready for OBS.** Overlays for the whole race day, and an editor to design your own.

[See everything it does →](docs/FEATURES.md)

## Take it to the field with a Raspberry Pi

**No laptop, no screen, no internet.** Put a Raspberry Pi and one adapter by the gate, and run timing-only races from your
phone.

<table>
<tr>
<td width="33%"><b>Race.</b> Start it, follow the laps, add one the gate missed.<br><br><img src="docs/img/field-race.jpg" alt="A four-pilot race on the phone page"></td>
<td width="33%"><b>Tune the gate.</b> See every pass, and drag the lines.<br><br><img src="docs/img/field-gate.jpg" alt="The gate signal on the phone page"></td>
<td width="33%"><b>Check the result.</b> Confirm it and it's saved on the Pi.<br><br><img src="docs/img/field-review.jpg" alt="The finished race's lap times on the phone page"></td>
</tr>
</table>

- **Its own Wi-Fi.** Away from home the Pi makes a network. Join it on your phone and open the page: there's no app to install.
- **Up to 4 pilots on one adapter,** on F1, F2, F3 and F4. This is new, so try it before race day.
- **Your phone is the race voice.** It gives the start tones and calls the laps.
- **Fly solo, 1v1 or as a group.** Every race is saved, so you can look back at the results.

**Pack:** a Raspberry Pi 4 or 5, one RTL8812BU adapter, a short USB 3 extension cable (the adapter drowns out the Pi's Wi-Fi if
it sits right next to it), and a power bank that can run the Pi (5 V, 3 A for a Pi 4). There's no video in this mode.

[Set up a Raspberry Pi →](docs/INSTALL-LINUX.md) · [Using it at the field →](docs/INSTALL-LINUX.md#out-at-the-field-raspberry-pi)

## A quick look

**Race control.** Every pilot's video, laps and place on one page.

![The Race page with four pilots' video and lap times](docs/img/race.jpg)

**Brackets.** Results fill in the next heats for you.

![An event's bracket](docs/img/bracket.jpg)

**Lap timing you can see.** Each peak is a quad passing the gate. Drag the lines, or let Auto-tune set them.

![The signal graph with two gate passes](docs/img/timing.jpg)

**On your stream.** One OBS source shows every pilot, with places and lap times.

![The OBS overlay with four pilots](docs/img/overlay.jpg)

<sub>These are real screens from the app, running a simulated race with drawn video and made-up pilots.</sub>

## What you need

- A **Windows 10/11 PC**, an **Apple silicon Mac** or a **Linux PC**.
  Or a [**Raspberry Pi**](#take-it-to-the-field-with-a-raspberry-pi) for timing without video.
- One **RTL8812BU USB adapter** for each pilot (or one for up to 4 if you only time laps), such as the TP-Link Archer T4U **v3** or the Cudy AC1300. Others that look the
  same often have a different chip, so [check the list](docs/HARDWARE.md) before you buy.
- A **USB 3 port** for each adapter.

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
| **Racing at the field with a Raspberry Pi** | [How it works](docs/INSTALL-LINUX.md#out-at-the-field-raspberry-pi) |
| **Which adapter to buy** | [Hardware](docs/HARDWARE.md) |
| **Change the code** | [Build from source](docs/BUILD.md) · [How it works](docs/TECHNICAL.md) |

Only want the video? [Play RX](https://github.com/scerstt/PlayRX) is the same receiver without the racing.

## Thank you

Play League is built on the work of [gilankpam](https://github.com/gilankpam), [snokvist](https://github.com/snokvist),
[OpenIPC](https://github.com/OpenIPC), [Auburn](https://github.com/Auburn), [Uncle-Wade](https://github.com/Uncle-Wade) and
[endymuhardin](https://github.com/endymuhardin). [Full credits](docs/CREDITS.md).

Free software under the [GNU GPL, version 2](LICENSE), with no warranty. Not affiliated with Realtek, TP-Link, Cudy, Apple,
HDZero, OBS, FPV Trackside, RotorHazard or MultiGP.
