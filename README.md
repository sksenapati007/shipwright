# Shipwright OS

Shipwright is custom firmware for the Xteink X4 Classic e-reader (ESP32-S3, 480x800 e-paper, 16 MB flash, 8 MB PSRAM).
It installs next to the original firmware. You can go back at any time.

It comes with host tools, a simulator, a Lua app runtime and a web app (Harbor).
Harbor runs at https://sksenapati007.github.io/shipwright/. Open it in Chrome or Edge to sync with your device.

## What you get

- **Reader.** EPUB and TXT. Four text sizes, Serif or Mono, justify, bookmarks, chapter jump, in-book search, StarDict dictionary, highlights and notes with export, reading stats, landscape mode. Devanagari text is supported.
- **Library and Files.** Fast scan, filter by title or author, a file manager for the SD card.
- **Ships.** Small Lua apps. Built in: Snake, Blackjack, Blockfall and Coin. More in the Dock catalogue. Write your own with Drydock, the CLI and linter.
- **Dock.** A catalogue of ships and books. The device installs them over Wi-Fi with a sha256 check.
- **Wi-Fi and Browser.** Join networks, read text sites over HTTPS, bookmarks, cached pages.
- **Transfer.** Wi-Fi transfer page (PIN protected), USB drive mode, and Bluetooth sync from Harbor.
- **Harbor.** A web app for your phone or PC. It sends books and ships, sets the time zone, backs up settings, and pushes calendar, weather, news and account data over Bluetooth.
- **Clock, Calendar, Weather, Timer, Reminders, Focus.** Timers and reminders wake the device from deep sleep.
- **Connections.** Pages (end-to-end encrypted messages over ntfy), Messages, Companion, News (RSS), Gmail and Drive snapshots, GitHub.
- **Lock screen.** Ship art, a news page, weather, current book or GitHub issues. Quiet hours are on by default.
- **Safety.** Backup before any write. The installer writes only the spare OTA bank and otadata. Boot self-test, automatic rollback, safe mode, crash reports, and an on-device update with sha256 and image checks.

The UI is 1-bit and built for e-paper: a status bar on top, a four-label hint bar above the front keys, a grouped Home list, and a ship-art sleep screen with a quote.

## Safety in short

- The installer never writes the bootloader or the partition table.
- It never touches eFuses, secure boot or flash encryption.
- It makes a verified backup before any write. No flag skips it.
- Hold Back while waking to boot the other firmware.

Read [docs/RECOVERY.md](docs/RECOVERY.md) before you install.

## Install

Follow [docs/INSTALL.md](docs/INSTALL.md). Then work through [docs/ON-DEVICE-CHECKLIST.md](docs/ON-DEVICE-CHECKLIST.md).

## Build setup (macOS, Apple Silicon)

Requires Python 3.12 (`brew install python@3.12`). Do not use the default
`python3` if it is newer; PlatformIO needs 3.12.

```bash
/opt/homebrew/bin/python3.12 -m venv .venv
source .venv/bin/activate
pip install -r requirements-dev.txt     # platformio, esptool, pyserial, pytest, jsonschema, pillow
pio --version
python -m esptool version
```

Installer-only users need just `pip install -r tools/requirements.txt`.

The first `pio pkg install -d firmware -e x4c` downloads the platform and
toolchain (over 1 GB). The cache lives in `~/.platformio`.

Clone with submodules: `git clone --recurse-submodules ...`
(or `git submodule update --init`).

Setup above is host-only. Anything that touches the device is in `docs/ON-DEVICE-CHECKLIST.md`.

## More docs

Publishing Harbor and the Dock catalogue: [docs/PUBLISH.md](docs/PUBLISH.md). Step-by-step guides: [docs/guides/](docs/guides/).
