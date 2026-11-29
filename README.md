# Shipwright OS

Shipwright is custom firmware for the Xteink X4 Classic e-reader (ESP32-S3, 480x800 1-bit e-paper, 16 MB flash,
8 MB PSRAM). It installs next to the original firmware in the second OTA bank. You can go back at any time.

The project also contains host tools, a simulator, a Lua app runtime and a companion web app (Harbor).
Harbor runs at https://sksenapati007.github.io/shipwright-harbor/. Open it in Chrome or Edge to sync with the device
over Bluetooth. Harbor and the Dock are published from the public repository
[sksenapati007/shipwright-harbor](https://github.com/sksenapati007/shipwright-harbor) (see [docs/PUBLISH.md](docs/PUBLISH.md)).

<p>
<img src="firmware/test/golden/lock_ship.png" width="180" alt="Lock screen">
<img src="firmware/test/golden/home.png" width="180" alt="Home">
<img src="firmware/test/golden/nowreading.png" width="180" alt="Now Reading">
<img src="firmware/test/golden/lock_weather_sun_aq.png" width="180" alt="Weather lock screen">
</p>

All 353 screens: [docs/SCREENSHOTS.md](docs/SCREENSHOTS.md).

## Status

| Item | State |
|---|---|
| Phases 0-9 of the v1 plan, plus 9.1 (sunrise, sunset, AQI) | Done. Every phase passed an independent review and the full test suite. |
| Independent safety audit (Opus) | Done. No critical finding. All 11 findings are fixed with tests (Phase 9.2). |
| Installer dry run against the owner's real flash backup | Passed (host only, opt-in test). |
| On-device testing | In progress (session 1, 14 Nov 2026). The full image runs from app1 and passed its boot self-test; CrossPoint stays in app0. Fixes from the device (keys, refresh, reader, Clock) are in. |

Take and verify the backup first, then follow [docs/INSTALL.md](docs/INSTALL.md) and the on-device checklist one
session at a time.

The build log, open questions, decisions and on-device results are in [docs/DEVLOG.md](docs/DEVLOG.md).

## What you get

- **Now Reading.** The home of your current book: the cover, reading time, time left, progress, daily average,
  pages per minute, start and estimated finish dates, your reading streak and your reader type (morning, afternoon,
  evening or night).
- **Reader.** EPUB and TXT. Four text sizes, Serif (default) or Mono, Normal or Roomy spacing, justify,
  bookmarks, chapter jump, in-book search, StarDict dictionary, highlights and notes with Markdown export,
  landscape reading. Latin and Devanagari (Hindi) text.
- **Reading stats.** Sessions, reading time, pages per minute, streak, books read, time of day and day of week.
- **Library and Files.** Fast scan, search by title or author, and a file manager for the SD card.
- **Ships.** Small Lua apps. Built in: Coin, Snake, Blackjack and Blockfall. In the Dock catalogue: Stocks,
  Analytics, GitHub and more. Write your own with Drydock.
- **Dock.** A catalogue of ships. The device installs them over Wi-Fi with a SHA-256 check.
- **Wi-Fi and Browser.** Join networks, read text sites over HTTPS, bookmarks, pages kept on the card.
- **Transfer.** A Wi-Fi transfer page with a PIN, USB drive mode, and Bluetooth sync from Harbor.
- **Harbor.** A web app for your phone or computer. It sends books and ships, sets the time, backs up settings,
  and sends calendar, weather, news, Gmail and Drive snapshots and account data over Bluetooth.
- **Clock, Calendar, Weather.** Three clock faces, a month calendar, a 6-day forecast with sunrise, sunset and
  air quality (US AQI by default; Indian CPCB and European in Settings; sun times follow the 12/24-hour clock
  setting and air quality is fetched at most once an hour). Time zones by city with automatic
  daylight saving time.
- **Timer, Reminders, Focus.** Timers, reminders and Pomodoro sessions (25/5 and 50/10) wake the device from deep
  sleep and show a dialog. The device has no speaker or vibration motor.
- **Connect.** Pages and Messages (end-to-end encrypted over ntfy), Companion inbox, News (RSS), Gmail and Drive
  snapshots, GitHub.
- **Lock screen.** Ship art with a quote (default), to-do list, reminders, GitHub issues, weather, news or the
  current book. Live pages refresh in deep sleep. Quiet hours are on by default (23:00-07:00).
- **Power and memory.** CPU at 80 MHz with a boost to 240 MHz for heavy work, light sleep between key presses,
  radios off when idle, leak tests for every screen, and fixed RAM limits checked at build time.
- **Safety.** Backup before any write. The installer writes only the spare OTA bank and otadata. Boot self-test,
  automatic rollback, safe mode, read-only crash reports, and an on-device update with SHA-256 and image checks.

The UI is 1-bit and built for e-paper: a status bar on top (title, Wi-Fi, battery percent, clock), a four-label
hint bar above the front keys, and a grouped Home list (Reading, Tools, Connect, System, then ships).

## Safety in short

- The installer never writes the bootloader or the partition table.
- It never touches eFuses, secure boot or flash encryption.
- It makes a verified backup before any write. No flag skips it. The first backup is kept as the original and is never
  overwritten; `revert` restores the non-Shipwright firmware from it.
- On-device updates erase the spare bank sector by sector as the image is written (never in one long call), and the
  watchdog stays fed. If USB Drive fails to start, the device hands USB back to the serial/JTAG port and restarts.
- `scripts/safety_gate.sh` checks all of this in every phase gate, including eFuse, raw flash-write, RAM-loader and
  GPIO0 deep-sleep-wake patterns, and has a self-test that plants one violation per rule.
- Hold Back while waking to boot the other firmware.
- If the device does not respond, the installer puts the chip into download mode over USB by itself (verified on
  this unit). If the port is absent, press Power and retry.

Read [docs/RECOVERY.md](docs/RECOVERY.md) before you install.

## Install

1. Read [docs/RECOVERY.md](docs/RECOVERY.md).
2. Follow [docs/INSTALL.md](docs/INSTALL.md).
3. Work through [docs/ON-DEVICE-CHECKLIST.md](docs/ON-DEVICE-CHECKLIST.md), one session at a time.

## Project layout

| Folder | Content |
|---|---|
| `firmware/` | Device firmware (PlatformIO). Envs: `x4c` (device), `native` (tests), `sim` (simulator) |
| `firmware/vendor/freeink-sdk` | FreeInk SDK, pinned submodule. Never edited. |
| `tools/` | Installer (`shipwright_flash.py`), preflight, backup, otadata and partition tools, with tests |
| `drydock/` | Ship simulator CLI, linter, Pages CLI, and the ship-writing skill |
| `dock/` | Ship catalogue, ships and art |
| `harbor/` | Companion web app (Vite 5, Preact, PWA) |
| `scripts/` | `check.sh`, `safety_gate.sh`, `size_gate.py`, `release.sh` and generators |
| `docs/` | Plan, install, recovery, checklist, build facts, protocols, guides, dev log |

## Build setup (macOS, Apple Silicon)

Requires Python 3.12 (`brew install python@3.12`). Do not use the default `python3` if it is newer. PlatformIO
needs 3.12. Harbor needs Node 18 or newer.

```bash
git clone --recurse-submodules <repo-url> shipwright   # or: git submodule update --init
cd shipwright
/opt/homebrew/bin/python3.12 -m venv .venv
source .venv/bin/activate
pip install -r requirements-dev.txt     # platformio, esptool, pyserial, pytest, jsonschema, pillow, fonttools
pio --version
python -m esptool version
```

Installer-only users need only `pip install -r tools/requirements.txt`.

The first `pio pkg install -d firmware -e x4c` downloads the platform and toolchain (over 1 GB). The cache is in
`~/.platformio`.

The setup above is host-only. Anything that touches the device is in `docs/ON-DEVICE-CHECKLIST.md`.

## Test and release

```bash
scripts/check.sh firmware                 # device build, native tests, safety and size gates
scripts/check.sh tools                    # installer tests
scripts/check.sh drydock                  # simulator and linter tests
scripts/check.sh dock                     # catalogue tests
scripts/check.sh harbor                   # Harbor unit, end-to-end and contract tests
scripts/release.sh --dry-run              # build everything into dist/ and check it
```

`size_gate.py` checks the image size (5.77 MB limit), internal DRAM (130,000 bytes) and IRAM (120,000 bytes).

## Write your own ships

Ships are single Lua files. Describe an app to a coding agent, review the generated file, and copy it to `/ships`
on the card (or send it with Harbor).

```bash
drydock/bin/drydock install-skill --claude    # or --codex
drydock/bin/drydock lint my_ship.lua
drydock/bin/drydock shot my_ship.lua -o my_ship.png
```

The API is in `drydock/skill/reference/ship-api.md`.

## More docs

- Screenshots of every screen: [docs/SCREENSHOTS.md](docs/SCREENSHOTS.md)
- Publishing Harbor and the Dock catalogue: [docs/PUBLISH.md](docs/PUBLISH.md)
- Guides (Google client ID, stock data providers): [docs/guides/](docs/guides/)
- Build facts and memory limits: [docs/BUILD-FACTS.md](docs/BUILD-FACTS.md)
- Dev log, questions and decisions: [docs/DEVLOG.md](docs/DEVLOG.md)

## Licences and credits

Shipwright is licensed under the [GNU AGPL v3.0](LICENSE) (AGPL-3.0-only). You can read, run, study, modify and share it. If you
share a modified version, or run one as a service other people use over a network, you must publish your full source under the
same licence. By opening a pull request you agree that your contribution is licensed under AGPL-3.0-only. Versions published
before this change remain available under the MIT License.

Third-party parts keep their own licences, listed in `NOTICE`:

- FreeInk SDK (MIT) and small excerpts from CrossPoint Reader (MIT)
- Lua 5.4 (MIT), HarfBuzz (MIT), qrcodegen (MIT), a public-domain SHA-256, IANA tz data (public domain)
- Noto Serif, Noto Serif Devanagari, Noto Sans and JetBrains Mono fonts (SIL OFL 1.1, subset)
- pixelarticons icons (MIT)
- ZenQuotes (https://zenquotes.io): the online "Thought of the day" quote. It is fetched at most once a day over a Wi-Fi session that is
  already up, and the screen says "Quotes by ZenQuotes" whenever such a quote is shown (their attribution rule)
- The built-in quotes are by authors who died before 1956 (public domain)
- The Sanskrit verses of the "Shloka of the day" lock screen are public-domain texts (Gita, Upanishads, Vedas, Hitopadesha, subhashitas); their English
  meanings are original paraphrases

The coin art, the lock-screen ship art, the Thought of the day pixel-art scenes, the Shloka of the day symbol scenes and meanings, and the Dock ships are original works made for Shipwright.
All licence texts are listed in [licenses/README.md](licenses/README.md).
