# Which adapters work

[← Back to the front page](../README.md)

- **Adapters:** RTL8812BU dongles. Known to work: **TP-Link Archer T4U v3** (USB id `2357:0115`), **Cudy AC1300**
  ([Amazon UK](https://www.amazon.co.uk/dp/B084DNWSXK), not an affiliate link), and others with Realtek's own id (`0bda:b812`). **TP-Link Archer T3U Plus** (`2357:0138`) is reported working by a
  user; the T3U (`2357:012d`) and the T5U Plus (`2357:0116`) have the same chip and are set up too, but nobody has reported on them yet. The
  RTL8812AU (T4U v1/v2, many AC1200 sticks), Wi-Fi 6/7 dongles and combo Wi-Fi/Bluetooth dongles do **not** work.
- **USB 3**, one port per adapter. At USB 2 an adapter cannot stream fast enough for video. Each needs up to about
  160 MB/s, so plan on at most about two adapters per USB 3 controller. On a Mac or with a hub, use a good
  USB 3 hub: a marginal one drops the adapter back to USB 2 (a black picture).
- **Antennas:** fit a 5.8 GHz antenna to both connectors of each adapter, as Diversity, Fusion and fpvDROID use both.
