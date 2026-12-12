# gpxcam-t1000e

**GPS for a Panasonic LUMIX camera from a SenseCAP T1000-E card, without a phone.** The card connects to
the camera over Bluetooth by itself, sets its clock and gives it the position for every photo.

[![Firmware](https://img.shields.io/github/v/release/TomaszBojanowski/gpxcam-t1000e?label=firmware&cacheSeconds=3600)](https://github.com/TomaszBojanowski/gpxcam-t1000e/releases/latest)
[![Desktop app](https://img.shields.io/github/v/release/TomaszBojanowski/gpxcam-t1000e?label=desktop%20app&filter=app-v*&cacheSeconds=3600)](app/README.md#install)
[![License: GPL-3.0](https://img.shields.io/badge/license-GPL--3.0-blue)](LICENSE)

<a href="https://gpxcam.bojanowski.me"><img src="https://gpxcam.bojanowski.me/preview/readme.webp" width="640" alt="A pile of photo prints from the gpxcam website, Misia, a young German Shepherd, on top"></a>

Photos, the camera list and getting started: [gpxcam.bojanowski.me](https://gpxcam.bojanowski.me)

<img align="right" width="160" src="docs/images/t1000e-s5ii.jpg" alt="SenseCAP T1000-E next to a LUMIX S5II">

**For** LUMIX owners who want the position in every photo without a phone app running all day.

**You need**
- a Seeed SenseCAP Card Tracker T1000-E (the one sold for Meshtastic);
- a LUMIX camera: the S5II is tested, the S5 works for one user; the others are under [Cameras](#cameras);
- for pairing and settings, a computer with Chrome or Edge, or the desktop app.

**Start here:** [install the firmware](#install-the-release-windows-macos-linux) ·
[pair the card](#pairing-once) · [use it](#normal-use)

<br clear="right">

*LUMIX and Panasonic are trademarks of Panasonic and SenseCAP is a trademark of Seeed; this project is not
affiliated with either.*

## What it does

- When the camera is switched on, the card finds it, connects and sends the position from its GPS: every
  25 s, sooner after 20 m (Normal), or every 5 s, sooner after 5 m (Frequent). The camera writes it into the
  EXIF data of every photo.
- Each time it connects, the card sets the camera's clock and time zone from the GPS; this can be switched off.
- A double click of the card's button can take a photo (off by default, experimental).
- While the camera is off, the card saves power: after 20 minutes its GPS sleeps and it looks for the camera
  less often.
- The card page and the desktop app pair the card, show its state and change its settings over USB. Neither
  sends anything over the internet.
- Meshtastic can go back on the card at any time.

What changed in each version: [Releases](https://github.com/TomaszBojanowski/gpxcam-t1000e/releases).

## Cameras

Which LUMIX cameras work, and how each one pairs:

| Camera | How it pairs | Status |
|---|---|---|
| LUMIX S5II | *Pair* on the card page or in the app | tested |
| Other current bodies: S5IIX, S9, GH7, G9II, S1II, S1RII, S1IIE, L10 | *Pair* on the card page or in the app | same protocol as the S5II, expected to work, not tested yet |
| LUMIX S5II in its older protocol | *Pair as an older camera* in the app (below *Pair*, and when *Pair* does not work), with the Wi-Fi step | tested by the author: pairing, locations with Normal and Frequent |
| LUMIX S5 | *Pair* in the desktop app, with a one-time step over the camera's Wi-Fi; gpxcam 1.7.0 or newer | paired and gave photos their location with gpxcam 1.7.0-beta.1, tested by one user |
| Other cameras of the LUMIX Sync generation: S1, S1R, S1H, GH5, GH5 II, GH5S, GH6, G9, G97, G100, BS1H, BGH1 | *Pair* in the desktop app, with a one-time step over the camera's Wi-Fi | not confirmed |

> [!WARNING]
> **Older cameras (LUMIX Sync generation) are experimental.** Own one and can spare an hour to test it? Say so in
> [issue #2](https://github.com/TomaszBojanowski/gpxcam-t1000e/issues/2). How to pair them:
> [app/README.md](app/README.md#pairing-an-older-camera).

## Install the release (Windows, macOS, Linux)

No tools needed: the card takes the firmware as a file copied to a USB drive.

1. gpxcam replaces Meshtastic. If you may want to go back later, note your Meshtastic settings (channels and
   keys) first.
2. Download `gpxcam-t1000e-<version>.uf2` from
   [Releases](https://github.com/TomaszBojanowski/gpxcam-t1000e/releases).
3. Put the card into flashing mode: hold its button and plug the USB cable in twice quickly. The LED lights
   green and a USB drive named **T1000-E** appears.
4. Open `INFO_UF2.TXT` on that drive. It must show `Board-ID: nRF52840-T1000-E-v1` and
   `SoftDevice: S140 7.3.0`. If it shows something else, stop: this firmware is not for that card.
5. Copy the `.uf2` file onto the drive. The card restarts with gpxcam and the drive disappears. Your computer
   may say the drive was not ejected, or report a copy error at the end: this is normal.
6. [Pair the card](#pairing-once).

The file holds only the application: the bootloader and the SoftDevice stay as they are.

## The card page

[The card page](https://tomaszbojanowski.github.io/gpxcam-t1000e/) shows the card's state, pairs it with the
camera step by step and changes its settings. It talks to the card over USB from Chrome or Edge on Windows,
macOS or Linux; Firefox, Safari and phones cannot. What it does and sends:
[docs/GUIDE.md](docs/GUIDE.md#the-card-page-in-detail).

1. Plug the card into the computer with a USB cable. Close serial monitors that use it.
2. Open [the card page](https://tomaszbojanowski.github.io/gpxcam-t1000e/).
3. Click **Connect** and choose **T1000-E gpxcam**.

## The desktop app

gpxcam card is the card page as an app for Linux, macOS and Windows, for computers without Chrome or Edge.
Like the page, it sends nothing over the internet. It also pairs older LUMIX cameras, which need one step over
the camera's own Wi-Fi. How to install it, and what it looks like: [app/README.md](app/README.md#install).

## Pairing (once)

1. Put the card where the GPS can get a fix (outdoors or near a window): the camera needs the time from the
   GPS.
2. If the camera lists "T1000-E" from an earlier pairing, delete every such entry there first: the camera does
   not pair a card it already knows.
3. Start pairing on the card: click **Pair** on [the card page](#the-card-page). It shows each stage and, if
   pairing fails, why. Or on the card: a short click, and within 0.5 s press again and hold for 3 s (two short
   high beeps). Do not start pairing on the camera yet.
4. The card waits up to 120 s for GPS time, then looks for the camera for up to 120 s. **Only now** start
   pairing in the camera's Bluetooth menu: some cameras stay in pairing mode only about 30 seconds. The card
   page says when (*Start Bluetooth pairing on the camera now*) and counts the 2 minutes down.
5. On success the camera shows "Pairing completed" and lists "T1000-E", and the card plays a rising melody. If
   it gives up, the card plays two clicks. Its GPS then stays on for 10 minutes, so that another try starts at
   once.

A short press cancels pairing. The card pairs with one camera at a time: a new pairing replaces the old one.
An older camera (LUMIX Sync generation) pairs from [the desktop app](#the-desktop-app).

## Normal use

- **On:** hold the button for about 1 s (start melody), or plug in the USB cable. **Off:** hold it for 3 s
  (power-off melody); with the cable plugged in, the card stays on (two clicks). Below 3.40 V the card switches
  itself off to protect the battery.
- Keep the card near the camera. It connects only when its GPS has a fix: the camera needs the exact time. Right
  after installing the firmware the first fix takes up to about 3 minutes; after a break of more than about
  2 hours, about 30–60 s under an open sky and a few minutes indoors.
- When the camera is on, the card connects by itself (two rising beeps), sets the camera's clock, and the
  camera shows its Bluetooth and GPS icons. The card sends the position at once and then, with **Normal**
  location updates, every 25 s – earlier when it moves more than 20 m; with **Frequent** every 5 s – earlier
  when it moves more than 5 m, at most every 2 s.
- When the camera is switched off, the card notices it (two falling beeps) and waits; after a while it saves
  power. It never wakes a camera that is switched off.

## Set the time zone

The card sets the camera's clock at every connection: the time from the GPS and the time zone, Europe/Warsaw
until you set one. A new time zone reaches the camera at the next connection: **switch the camera off and on**
after changing it.

- On [the card page](#the-card-page): under **The camera's clock**, find the zone by country, city or name (the
  computer's own is selected) and click **Save**.
- In a [serial terminal](#with-a-serial-terminal): for example `tz Europe/Warsaw`; all the time zone commands
  are in [docs/GUIDE.md](docs/GUIDE.md#the-time-zone-in-detail).

<a id="leave-the-cameras-clock-alone-130"></a>
The card can also leave the camera's clock alone and send only the position:
[docs/GUIDE.md](docs/GUIDE.md#leave-the-cameras-clock-alone).

### With a serial terminal

Any terminal at **115200 baud** (never 1200: that rate restarts the card into its bootloader):
- Windows: the Serial Monitor of the Arduino IDE (any line ending except "No line ending"), or PuTTY
  (connection type Serial, the card's COM port from the Device Manager, speed 115200);
- macOS: `screen /dev/cu.usbmodem* 115200` (leave it with Ctrl+A, then K and Y);
- Linux: `screen /dev/ttyACM0 115200`, or `pio device monitor` in this repository.

The card does not show what you type: type the command and press Enter. All the commands:
[docs/GUIDE.md](docs/GUIDE.md#serial-console-service).

## User guide

More in [docs/GUIDE.md](docs/GUIDE.md):
- [the shutter on the card's button](docs/GUIDE.md#the-shutter-on-the-cards-button) (experimental, off by
  default);
- [sounds and LED](docs/GUIDE.md#sounds-and-led), and how loud the card is;
- <a id="if-the-card-forgot-its-settings"></a>[if the card forgot its settings](docs/GUIDE.md#if-the-card-forgot-its-settings):
  it works with the defaults, leaves the camera's clock alone, stays paired and says so on the card page;
- [known limitations](docs/GUIDE.md#known-limitations);
- [the serial console](docs/GUIDE.md#serial-console-service).

## Back to Meshtastic

1. Put the card into flashing mode: hold its button and plug the USB cable in twice quickly.
2. Install Meshtastic with the [Meshtastic Web Flasher](https://flasher.meshtastic.org) (device: Seeed SenseCAP
   T1000-E), or copy a Meshtastic `.uf2` file for the T1000-E onto the T1000-E drive.

gpxcam never changes the bootloader or the SoftDevice, so Meshtastic installs as on a new card. Its settings,
and coming back to gpxcam later: [docs/GUIDE.md](docs/GUIDE.md#back-to-meshtastic-and-back).

## Support

- Questions and problems: [Issues](https://github.com/TomaszBojanowski/gpxcam-t1000e/issues). Say which camera,
  which gpxcam version (`v`, or the card page) and what you did.
- An older camera (LUMIX Sync generation): [issue #2](https://github.com/TomaszBojanowski/gpxcam-t1000e/issues/2).
- Logs: *Copy log* and *Scan for cameras* under **Diagnostics** on the card page hide the camera's serial
  number, the Bluetooth addresses and the card's identity. Do not paste `p` or the log from a serial terminal
  without hiding them.

## Documentation

- [docs/GUIDE.md](docs/GUIDE.md) – the user guide in detail.
- [docs/DEVELOPMENT.md](docs/DEVELOPMENT.md) – building from source, flashing safety and the tests on the PC.
- [docs/HARDWARE.md](docs/HARDWARE.md) – the card and how the firmware uses it, with the measurements behind it
  and the differences from Meshtastic.
- [docs/PROTOCOL.md](docs/PROTOCOL.md) – the Bluetooth LE protocol of LUMIX cameras, how the camera takes the
  time zone, and test vectors.
- [app/README.md](app/README.md) – the desktop app: install, pairing an older camera, versions.

## Sources

- Pins, board file and linker script: [Meshtastic](https://github.com/meshtastic/firmware)
  (GPL-3.0), completed from Seeed's T1000-E SDK – details in `docs/HARDWARE.md` and in the code.
- Arduino core: Meshtastic's fork of the Adafruit nRF52 core, pinned in `platformio.ini`.
- Protocol: worked out with gpxcam, the author's own Android app that sends the phone's position to the
  camera (private, not published); this firmware does its job without the phone.

## License

GNU GPL v3.0 – see [LICENSE](LICENSE).
