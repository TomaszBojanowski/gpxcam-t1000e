# gpxcam-t1000e

**GPS for a Panasonic LUMIX camera from a SenseCAP T1000-E card, without a phone.** The card connects to
the camera over Bluetooth by itself, sets its clock and gives it the position for every photo.

[![Firmware](https://img.shields.io/github/v/release/TomaszBojanowski/gpxcam-t1000e?label=firmware&cacheSeconds=3600)](https://github.com/TomaszBojanowski/gpxcam-t1000e/releases/latest)
[![Desktop app](https://img.shields.io/github/v/release/TomaszBojanowski/gpxcam-t1000e?label=desktop%20app&filter=app-v*&cacheSeconds=3600)](app/README.md#install)
[![License: GPL-3.0](https://img.shields.io/badge/license-GPL--3.0-blue)](LICENSE)

<a href="https://gpxcam.bojanowski.me"><img src="https://gpxcam.bojanowski.me/preview/readme.webp" width="640" alt="A pile of photo prints from the gpxcam website: Misia, a young German Shepherd, on top, and the card beside a LUMIX S5II"></a>

Photos, the camera list and getting started: [gpxcam.bojanowski.me](https://gpxcam.bojanowski.me)

<img align="right" width="160" src="docs/images/t1000e-s5ii.jpg" alt="SenseCAP T1000-E next to a LUMIX S5II">

**For** LUMIX owners who want the position in every photo without a phone app running all day.

**You need**
- a Seeed SenseCAP Card Tracker T1000-E (sold for Meshtastic);
- a LUMIX camera: the S5II is tested and an S5 worked for one user; for the others, see [Cameras](#cameras);
- for pairing and settings, a computer with Chrome, Edge or Firefox, or the gpxcam card app.

**Start here:** [install the firmware](#install-the-release-windows-macos-linux) ·
[set the time zone](#set-the-time-zone) · [pair the card](#pairing-once) · [use it](#normal-use)

<br clear="right">

## What it does

- When the camera is switched on, the card finds it, connects and sends the position from its GPS: every
  25 s, sooner after 20 m (Normal), or every 5 s, sooner after 5 m (Frequent). The camera writes it into the
  EXIF data of every photo.
- Each time it connects, the card sets the camera's clock from the GPS, in the time zone you choose (Europe/Warsaw
  until you do); this can be switched off.
- A double click on the card's button can take a photo (off by default, experimental).
- While the camera is off, the card saves power: after 40 minutes its GPS sleeps and it looks for the camera
  less often.
- The card page and the gpxcam card app pair the card, show its state and change its settings over USB. Neither
  sends anything over the internet.
- You can put Meshtastic back on the card at any time.

What changed in each version: [Releases](https://github.com/TomaszBojanowski/gpxcam-t1000e/releases).

## Cameras

Which LUMIX cameras work, and how each one pairs:

| Camera | How it pairs | Status |
|---|---|---|
| LUMIX S5II | *Pair* on the card page or in the app | tested |
| Other current bodies: S5IIX, S9, GH7, G9II, S1II, S1RII, S1IIE, L10 | *Pair* on the card page or in the app | same protocol as the S5II, expected to work, not tested yet |
| LUMIX S5II in its older protocol | *Pair as an older camera* in the app (under *Pair*; use it when *Pair* does not work), with the Wi-Fi step | tested by the author: pairing, and location updates on Normal and Frequent |
| LUMIX S5 | *Pair* in the gpxcam card app, with a one-time step over the camera's Wi-Fi; gpxcam 1.7.0 or newer | paired and gave photos their location with gpxcam 1.7.0-beta.1, tested by one user |
| Other cameras of the LUMIX Sync generation: S1, S1R, S1H, GH5, GH5 II, GH5S, GH6, G9, G97, G100, BS1H, BGH1 | *Pair* in the gpxcam card app, with a one-time step over the camera's Wi-Fi | not confirmed |

Tried gpxcam with your camera? Fill in a
[camera report](https://github.com/TomaszBojanowski/gpxcam-t1000e/issues/new?template=camera_report.yml), whether it
worked or not.

> [!WARNING]
> **Older cameras (S5, S1, GH5, G9, G100… – the LUMIX Sync generation) are experimental.** Own one and can
> spare an hour to test it? Say so in [issue #2](https://github.com/TomaszBojanowski/gpxcam-t1000e/issues/2).
> How to pair them: [app/README.md](app/README.md#pairing-an-older-camera).

## Install the release (Windows, macOS, Linux)

No tools needed: the card shows up as a USB drive, and you copy the firmware file onto it.

1. gpxcam replaces Meshtastic. If you might go back later, write down your Meshtastic settings (channels
   and keys) first.
2. Download `gpxcam-t1000e-<version>.uf2` from
   [Releases](https://github.com/TomaszBojanowski/gpxcam-t1000e/releases).
3. Put the card into flashing mode: hold its button and plug the USB cable in twice quickly. The LED lights
   green and a USB drive named **T1000-E** appears.
4. Open `INFO_UF2.TXT` on that drive. It must show `Board-ID: nRF52840-T1000-E-v1` and
   `SoftDevice: S140 7.3.0`. If it shows something else, stop: this firmware is not for that card.
5. Copy the `.uf2` file onto the drive. The card restarts with gpxcam and the drive disappears. Your computer
   may say the drive was not ejected, or report a copy error at the end: this is normal.
6. [Set the time zone](#set-the-time-zone), then [pair the card](#pairing-once).

## The card page

[The card page](https://tomaszbojanowski.github.io/gpxcam-t1000e/) shows the card's state, pairs it with the
camera step by step and changes its settings. It talks to the card over USB from Chrome, Edge or Firefox (151 or
newer) on Windows, macOS or Linux; Safari and phones cannot. What it does and sends:
[docs/GUIDE.md](docs/GUIDE.md#the-card-page-in-detail).

1. Plug the card into the computer with a USB cable. Close any serial monitor that is using it.
2. Open [the card page](https://tomaszbojanowski.github.io/gpxcam-t1000e/).
3. Click **Connect** and choose **T1000-E gpxcam** (Firefox lists it as **T1000-E_gpxcam**). The first time,
   Firefox asks you to add a site permission add-on for serial ports before the list: click **Add**.

## The desktop app

The gpxcam card app does what the card page does, on Linux, macOS and Windows, without Chrome, Edge or Firefox.
Like the page, it sends nothing over the internet. Older LUMIX cameras pair only in the app: they need one step
over the camera's own Wi-Fi. How to install it, and what it looks like: [app/README.md](app/README.md#install).

## Set the time zone

Choose it before pairing, because pairing sets the camera's clock for the first time. After that the card sets
it at every connection: the time from the GPS, in the time zone you choose (Europe/Warsaw until you do). A new
time zone reaches the camera at the next connection: **switch the camera off and on** after changing it.

- On [the card page](#the-card-page): under **The camera's clock**, find the zone by country, city or name (your
  computer's zone is already selected) and click **Save**.
- In a [serial terminal](docs/GUIDE.md#serial-console-service): for example `tz Europe/Warsaw`; all the time
  zone commands are in [docs/GUIDE.md](docs/GUIDE.md#the-time-zone-in-detail).

<a id="leave-the-cameras-clock-alone-130"></a>
The card can also leave the camera's clock alone and send only the position:
[docs/GUIDE.md](docs/GUIDE.md#leave-the-cameras-clock-alone).

## Pairing (once)

1. Put the card where the GPS can get a fix (outdoors or near a window): the camera needs the time from the
   GPS.
2. If the camera lists "T1000-E" from an earlier pairing, delete every such entry there first: the camera does
   not pair with a card it already knows.
3. Start pairing on the card: click **Pair** on [the card page](#the-card-page). It shows each stage and, if
   pairing fails, why. Or with the card's button: a short click, then within 0.5 s press again and hold for
   3 s (two short high beeps). Do not start pairing on the camera yet.
4. The card waits up to 120 s for GPS time, then looks for the camera for up to 120 s. **Only now** start
   pairing in the camera's Bluetooth menu: some cameras stay in pairing mode for only about 30 seconds. The
   card page says when (*Start Bluetooth pairing on the camera now*) and counts down the 2 minutes.
5. On success the camera shows "Pairing completed" and lists "T1000-E", and the card plays a rising melody. If
   the card gives up, it plays two clicks. Its GPS then stays on for 10 minutes, so another try can start right
   away.

A short press cancels pairing. The card pairs with one camera at a time: a new pairing replaces the old one.
An older camera (LUMIX Sync generation) pairs in [the gpxcam card app](#the-desktop-app).

## Normal use

- **On:** hold the button for about 1 s (three rising notes), or plug in the USB cable. **Off:** hold it for 3 s
  (three falling notes); with the cable plugged in, the card stays on (two clicks). Below 3.40 V the card
  switches itself off to protect the battery.
- Keep the card near the camera. It connects only when its GPS has a fix: the camera needs the exact time. Right
  after installing the firmware the first fix takes up to about 3 minutes; after a break of more than about
  2 hours, about 30–60 s under an open sky and a few minutes indoors.
- When the camera is on, the card connects by itself (two short rising beeps), sets the camera's clock, and the
  camera shows its Bluetooth and GPS icons. The card sends the position at once, then as often as you choose
  under **Location updates** on the card page: **Normal** or **Frequent** (see [What it does](#what-it-does)).
- When the camera is switched off, the card notices it (two short falling beeps) and waits; after a while it
  saves power. It never wakes a camera that is switched off.

## More

In [docs/GUIDE.md](docs/GUIDE.md):
- [the shutter on the card's button](docs/GUIDE.md#the-shutter-on-the-cards-button) (experimental, off by
  default);
- [sounds and LED](docs/GUIDE.md#sounds-and-led), and how loud the card is;
- <a id="if-the-card-forgot-its-settings"></a>[if the card forgot its settings](docs/GUIDE.md#if-the-card-forgot-its-settings):
  it works with the defaults, leaves the camera's clock alone, stays paired and says so on the card page;
- [known limitations](docs/GUIDE.md#known-limitations);
- <a id="with-a-serial-terminal"></a>[the serial console](docs/GUIDE.md#serial-console-service): without Chrome,
  Edge, Firefox or the app, a serial terminal does all of it, and more.

For developers:
- [docs/DEVELOPMENT.md](docs/DEVELOPMENT.md) – building from source, flashing safety and the tests on the PC.
- [docs/HARDWARE.md](docs/HARDWARE.md) – the card and how the firmware uses it, with the measurements behind it
  and the differences from Meshtastic.
- [docs/PROTOCOL.md](docs/PROTOCOL.md) – the Bluetooth LE protocol of LUMIX cameras, how the camera takes the
  time zone, and test vectors.
- [app/README.md](app/README.md) – the gpxcam card app: install, pairing an older camera, versions.

## Back to Meshtastic

1. Put the card into flashing mode: hold its button and plug the USB cable in twice quickly.
2. Install Meshtastic with the [Meshtastic Web Flasher](https://flasher.meshtastic.org) (device: Seeed SenseCAP
   T1000-E), or copy a Meshtastic `.uf2` file for the T1000-E onto the T1000-E drive.

gpxcam never changes the bootloader or the SoftDevice, so Meshtastic installs just as it would on a new card. Its
settings, and coming back to gpxcam later: [docs/GUIDE.md](docs/GUIDE.md#back-to-meshtastic-and-back).

## Support

- Questions and problems: [Issues](https://github.com/TomaszBojanowski/gpxcam-t1000e/issues). Say which camera,
  which gpxcam version (`v`, or the card page) and what you did.
- An older camera (LUMIX Sync generation): [issue #2](https://github.com/TomaszBojanowski/gpxcam-t1000e/issues/2).
- Logs: *Copy log* and *Scan for cameras* under **Diagnostics** on the card page hide the camera's serial
  number, the Bluetooth addresses and the card's identity. Do not paste the output of `p` or a log from a serial
  terminal without hiding them.

## Sources

- Pins, board file and linker script: [Meshtastic](https://github.com/meshtastic/firmware)
  (GPL-3.0), filled in from Seeed's T1000-E SDK – details in `docs/HARDWARE.md` and in the code.
- Arduino core: Meshtastic's fork of the Adafruit nRF52 core, pinned in `platformio.ini`.
- Protocol: worked out with my earlier Android prototype (no longer available) that sent the phone's position to
  the camera; this firmware does its job without the phone.

## License

GNU GPL v3.0 – see [LICENSE](LICENSE).

*LUMIX and Panasonic are trademarks of Panasonic and SenseCAP is a trademark of Seeed; this project is not
affiliated with either.*
