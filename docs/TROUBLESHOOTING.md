# Troubleshooting

[← Back to the front page](../README.md)

Find what you see, then do the steps in order. Stop as soon as it works.

- [No adapter is listed](#no-adapter-is-listed)
- [USB 2 · too slow, or a black picture](#usb-2--too-slow-or-a-black-picture)
- [Wrong driver, or it stopped working after a Windows update](INSTALL-WINDOWS.md#adapter-stopped-working-after-a-windows-update)
- [No signal, but the quad is on](#no-signal-but-the-quad-is-on)
- [The picture stutters or breaks up](#the-picture-stutters-or-breaks-up)
- [Laps are missed, or counted twice](#laps-are-missed-or-counted-twice)
- [Windows or an antivirus program warns about the installer](#windows-or-an-antivirus-program-warns-about-the-installer)

These are for Windows. The [Linux](INSTALL-LINUX.md#troubleshooting) and [macOS](INSTALL-MAC.md#troubleshooting)
guides have their own.

## No adapter is listed

1. Plug the adapter straight into a **USB 3** port (usually blue), not through a hub.
2. Close Play League.
3. Open the **Start** menu, type **Set up adapters** and open **Play League - Set up adapters**. Click **Yes** when Windows
   asks.
4. It lists the adapters it found. Press **Y**. If it warns that one looks like this PC's own Wi-Fi, press **Enter** to
   leave everything as it is.
5. When it says **Done**, unplug the adapter, plug it back in and start Play League.
6. If the tool found **none**, try another USB port. Still none: the adapter probably has another chip. Only **RTL8812BU**
   works, see [Hardware](HARDWARE.md).

## USB 2 · too slow, or a black picture

1. Plug the adapter straight into a **USB 3** port (usually blue): no hub, no long cable.
2. Open **Adapters & scan**, press **Rescan USB** and look at the **Link** column.
3. Still **USB 2**? Try every other USB 3 port, one at a time, and rescan after each.
4. **USB 2** in every port? Windows may have changed the driver: do
   [these steps](INSTALL-WINDOWS.md#adapter-stopped-working-after-a-windows-update).

## No signal, but the quad is on

1. Check that the quad's video transmitter is on, with its antenna fitted, and not in pit mode.
2. Check that both antennas on the adapter are screwed on, and are for 5.8 GHz.
3. Check that the pilot is on the same channel as the quad. Not sure? With a spare adapter, open **Adapters & scan** and
   press **Scan the bands** to find it.
4. On the **Slots** page, check the pilot's **System**: analog or HDZero.
5. Bring the quad within a few metres, but not closer than 2 m. A picture now means the signal was too weak.

## The picture stutters or breaks up

1. Bring the quad closer. If the picture is clean now, it was the signal, not the PC.
2. On a laptop, plug in the charger and set Windows **Power mode** to **Best performance**.
3. In **Settings → Receivers**, turn on **Spread decoding over more cores** and turn off **HD**.
4. With several adapters, spread them over more USB ports: at most two per USB controller.
5. Still not good: see [Slower PCs](#slower-pcs-intel-n100-celeron-older-laptops).

## Laps are missed, or counted twice

1. On the **Timing** page, give the slot a **fixed gain**. With automatic gain the peaks are flattened.
2. Fly through the gate and look at the graph. Each pass should rise well above the **enter** line and drop below **exit** in
   between. Run **Auto-tune**, or drag the lines.
3. Peaks cut off flat at the top: lower the gain, or move the adapter further from the gate.
4. Laps counted away from the gate: raise **enter**, or move the adapter so the track passes near it only once.
5. Another pilot's pass counted: put those two pilots on channels further apart.

## Windows or an antivirus program warns about the installer

1. Check that you downloaded it from this page's [Releases](https://github.com/scerstt/PlayLeague/releases). If not, delete it and download it there.
2. The installer isn't code-signed, so a warning is possible. In the blue **Windows protected your PC** window, click
   **More info → Run anyway**.
3. Don't want to run it? You can [build it yourself](BUILD.md).

Still stuck? Ask on the [Discord](https://discord.gg/CyraVUs38j) or open an [issue](https://github.com/scerstt/PlayLeague/issues), with the text of the
**Log** page and your Play League version.

## Slower PCs (Intel N100, Celeron, older laptops)

Each feed's video is decoded live, and that takes a good share of a processor core. If the picture stutters, breaks
up or the log shows `decode` near 100%:

- **Settings → Receivers → Spread decoding over more cores:** each feed's work shared across more of the
  processor's cores instead of one doing most of it. The same picture.
- A laptop: keep it on its **charger**, and set Windows **Power mode** to **Best performance**.
- Turn off **HD**, then change **Fusion** to **fpvDROID** (the lightest for analog) or **Diversity**, if it still struggles (each takes processor time). HDZero feeds take the most: about
  a core each.
- **The processor's power limit.** Many small PCs and laptops let the processor boost for the first half minute
  or so, then hold it to a low long-term power limit: an Intel N100 mini PC, for example, drops from 15 W to 9 W
  and its cores to well under half speed. If the picture is fine at first and **breaks up after about 30 seconds**,
  this is the likely cause. Consider raising the long-term limit in the PC's **BIOS / UEFI setup** (look for
  *PL1*, *Power Limit 1* or *Long Duration Power Limit*), for example to the short-term limit (*PL2*). Only if the
  PC's cooling can take it: it runs warmer. Play League doesn't change this itself. On Linux it can also be raised
  until the next restart without the BIOS: see [docs/INSTALL-LINUX.md](INSTALL-LINUX.md#the-picture-breaks-up-after-about-30-seconds-a-small-intel-pc).
