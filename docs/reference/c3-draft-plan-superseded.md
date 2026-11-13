# Shipwright OS v1 — Design and Phased Implementation Plan

Date: 2026-11-13
Target path for this document: `/root/work/snailos-rea/shipwright/docs/2026-11-13-shipwright-v1-plan.md`
Monorepo root: `/root/work/snailos-rea/shipwright` (currently contains only `docs/reference/`)

Status of the facts in this plan:

- **Read from local files:** pin map, stock X4 partition layout, otadata/two-bank flow, USB power quirk (SnailOS installer and `RECOVERY.md`, used as behaviour hints only).
- **Fetched from the CrossPoint / open-x4 community SDK (MIT):** ADC ladder values, SSD1677 init values, battery polynomial. Reuse is allowed with attribution in `NOTICE`.
- **Estimates, not measured:** every RAM figure, and all waveform timing. Nothing was built or run; no device is attached.
- **Host toolchain gap:** `pio` and `esptool` are not installed on the build machine (`node`, `npm`, `python3` are). Phase 0 installs them.

---

## 1. Intent, goals, non-goals, anti-goals, constraints

### 1.1 Intent

Shipwright is the user's own firmware for their own Xteink X4 Classic. It is a fast, readable e-ink OS whose apps ("ships") are single Lua files that a coding agent can write, lint and screenshot on a PC with no hardware. A companion offline PWA (Harbor) syncs over Web Bluetooth. No Shipwright-operated server exists.

### 1.2 Goals (v1 = everything below)

| # | Goal |
|---|---|
| G1 | Own SSD1677 driver: custom fast waveform (target about 120 ms partial), fast "clean" refresh (target about 1.7 s), automatic fallback to factory OTP waveforms on any anomaly |
| G2 | Reader: EPUB + TXT, cover and inline JPEG/PNG, chapters, multiple bookmarks, saved progress, 4 text sizes, justification toggle |
| G3 | Plain-text web browser; every fetched page cached on SD |
| G4 | Wi-Fi scan/join/remember; LAN file transfer page served by the device |
| G5 | Lua ship runtime (`ship.*` API) with hard memory/CPU limits; Dock catalog install over Wi-Fi or via Harbor |
| G6 | Clock (3 faces), Calendar (month to day to event), Weather (6-day) |
| G7 | Snake and Blackjack shipped as ships |
| G8 | Connections (GitHub, calendar, generic token accounts); ships never see credentials |
| G9 | Pages: inbox of AI-agent messages answerable with buttons |
| G10 | Safe install into the inactive bank, full original-firmware backup, one-command revert |
| G11 | Harbor PWA: offline, installable, Web Bluetooth sync of books, ships, clock, weather, calendar, account tokens, pages config, Wi-Fi credentials |
| G12 | Drydock: Claude Code skill + host linter + 480x800 1-bit simulator, all built from the firmware sources |

### 1.3 Non-goals (v1)

- Phone notification mirroring.
- iOS Web Bluetooth (not available in WebKit).
- X3 and X4 Pro support.
- CJK/RTL text, hyphenation, CSS styling, EPUB DRM, progressive JPEG.
- A JavaScript-capable browser; forms beyond one search/URL box.
- Real-time games (panel is turn-based).
- Trading-card widget and raw pixel canvas in the ship API. Add when a real ship needs one.
- Firmware image signing. sha256 over TLS is enough for a personal device.

### 1.4 Anti-goals

- Copying SnailOS code, strings, API names or LUT bytes. The reference doc is a feature list only.
- Replacing the bootloader or partition table. The stock X4 table already has two 6400 KB banks; we never write `0x0000` to `0xDFFF`.
- A Shipwright cloud service.
- Speculative abstraction: no interface with one implementation, no plugin system, no theming.
- Wi-Fi and BLE on at the same time.
- A second implementation of the Lua API for the simulator. The simulator is the firmware compiled for the host.

### 1.5 Hard constraints

- ESP32-C3, single core 160 MHz, about 400 KB SRAM, no PSRAM, 16 MB flash.
- Each app bank is 0x640000 (6.4 MB).
- Panel 800x480 native, used as 480x800 portrait, 1 bit per pixel, 48,000-byte framebuffer.
- EPD and SD share one SPI bus (SCK 8, MOSI 10, MISO 7; EPD CS 21, SD CS 12).
- Only the power button (GPIO3, active low) can wake from deep sleep. The ADC ladders idle near Vcc and most keys do not reach logic low.
- Any reset drops the device off USB until the power button is held about 3 s. All esptool calls use `--after no-reset`.
- No device on the build machine. Every phase gate is host-verifiable; hardware checks are listed separately as "on-device, manual, by user".

### 1.6 RAM budget (provisional)

All numbers live in one header, `firmware/src/budget.h`, and are enforced by allocator caps and the size gate. The user corrects them once from the Phase 1 on-device memory probe.

Assumed DRAM available to the app under Arduino-ESP32 3.x: about 320 KB.

| Consumer | When | Budget | Enforcement |
|---|---|---|---|
| Framebuffer (static `.bss`) | always | 48 KB | static array |
| Other static `.data`/`.bss` (IDF, Arduino, linked radio libs) | always | 52 KB or less | `scripts/size_gate.py`: total `.data+.bss` 100 KB or less |
| Task stacks (loop task 16 KB, system tasks) | always | about 28 KB | `SET_LOOP_TASK_STACK_SIZE(16*1024)` |
| UI arena + display list + screen state | always | 12 KB | fixed arena |
| **Baseline free heap** | | **about 180 KB** | boot log line `heap free/largest` |
| Wi-Fi STA connected | radio = WIFI | about 60 KB | radio manager |
| One TLS session (mbedTLS, 16 KB in / 4 KB out) | during HTTPS | about 45 KB | one HTTP request at a time, global |
| NimBLE peripheral, 1 connection, MTU 512 | radio = BLE | about 55 KB | radio manager |
| Lua heap per ship (one ship at a time) | ship running | 48 KB hard cap | custom `lua_Alloc` |
| JSON filter document for `ship.fetch` | during fetch | 8 KB | ArduinoJson capacity check |
| EPUB inflate (32 KB window + about 11 KB state) | chapter build | 43 KB | radio forced OFF in reader |
| PNG decode (32 KB window + line buffers) / JPEG (about 4 KB + 2 dither rows) | image build | 40 KB or less | transient, freed before layout |
| Layout paragraph buffer + page index | reader/browser | 16 KB | fixed |
| stdio file buffers (up to 3 open files at 4 KB) | file I/O | 12 KB | max 3 open files rule |

Worst-case combinations against the 180 KB baseline:

| Mode | Sum | Headroom |
|---|---|---|
| Reader, building a chapter with a PNG | 43+40+16+12 = 111 KB | 69 KB |
| Browser fetch over HTTPS | 60+45+16+12 = 133 KB | 47 KB |
| Ship doing an HTTPS fetch | 60+45+48+8+4 = 165 KB | 15 KB (tight) |
| Harbor BLE sync | 55+12+4 = 71 KB | 109 KB |
| Wi-Fi + TLS + BLE together | 160 KB before any app | rejected |

The ship-fetch case gets a pre-flight check: `ship.fetch` runs a full Lua GC first, then refuses with `"low memory"` if the largest free block is under 50 KB.

### 1.7 BLE and Wi-Fi: time-shared, never coexisting

`radio::acquire(Mode)` with `Mode { Off, Wifi, Ble }` is the only code allowed to start a radio. Switching tears the other one down first (`WiFi.mode(WIFI_OFF)` / `NimBLEDevice::deinit(true)`).

- **BLE** is on only while the Harbor screen is open.
- **Wi-Fi** is on only while a screen that needs it holds it: Wi-Fi settings, Browser, Dock, Transfer, Weather refresh, Pages poll, ship fetch, NTP. It is released on screen exit or after 60 s idle.
- **Reader** forces `Off`.

Because Harbor can install ships and push weather, calendar, time, tokens and Wi-Fi credentials over BLE, a user never needs both radios in one session.

---

## 2. Architecture

### 2.1 Stack decisions

| Decision | Choice | Why |
|---|---|---|
| Framework | PlatformIO + pioarduino `platform-espressif32` (Arduino-ESP32 3.x / IDF 5.x), pinned in Phase 0 | Arduino gives SD/VFS, WebServer, HTTPClient, Update and NVS for free. If prebuilt sdkconfig limits bite (TLS buffer size, BT memory), use pioarduino `custom_sdkconfig` hybrid compile; do not port to raw IDF. |
| Language | C++17, `-fno-exceptions -fno-rtti` | lean |
| BLE | h2zero NimBLE-Arduino 2.x, `lib_ignore = BLE` | smallest RAM |
| File I/O | Arduino `SD` mounted in VFS at `/sd`; all code uses plain `fopen`/`opendir` through `fs::path()` | stdlib does it; the same code runs on host with a directory as the card. No filesystem HAL. |
| Lua | Lua 5.4.x vendored, `LUA_32BITS` | int32 + float, about 20 KB base state |
| Inflate | miniz vendored (tinfl on device; full on host for PNG output) | one library for EPUB, PNG and the simulator PNG writer |
| ZIP | own central-directory reader, about 120 lines | miniz's archive API holds the whole directory in heap |
| JPEG / PNG | ChaN TJpgDec / pngle | portable C, tiny RAM, compile identically on host |
| HTML/XHTML/OPF/NCX | one hand-written tolerant tag tokenizer | expat cannot parse real-world HTML; one tokenizer serves EPUB and browser |
| JSON | ArduinoJson 7 (header-only, works native) | filter + stream-array pattern |
| QR | nayuki qrcodegen (C) vendored | portable |
| Fonts | 1-bit bitmap fonts generated by `firmware/tools/mkfont.py` into committed headers | no runtime rasteriser, deterministic snapshots |
| Simulator/linter | the firmware compiled for PlatformIO `native`, with `hal/host/*` | single source of truth |
| Harbor | Vite + TypeScript + Preact + `vite-plugin-pwa` + `idb-keyval`; vitest + Playwright | small, familiar to agents |
| Host tools | Python 3 (installer drives esptool; pytest) | esptool is Python |

Portability rule (checked by `scripts/check.sh` with grep): `#include <Arduino.h>` and any ESP/Arduino header may appear only under `firmware/src/hal/esp32/` and in `firmware/src/main.cpp`.

### 2.2 Repo layout

```
/root/work/snailos-rea/shipwright/
README.md  NOTICE  LICENSE  .gitignore
scripts/check.sh            # one entry point: check.sh [firmware|harbor|drydock|dock|tools|all]
scripts/size_gate.py
docs/
  2026-11-13-shipwright-v1-plan.md
  reference/                # existing
  protocol/vectors.json     # shared BLE codec test vectors (C++ and TS both consume)
  INSTALL.md  RECOVERY.md  ON-DEVICE-CHECKLIST.md
firmware/
  platformio.ini            # envs: x4 (esp32c3), native (unit tests), sim (drydock binary)
  partitions_x4.csv         # mirrors the stock table; for size checks only, never flashed
  tools/mkfont.py  tools/fonts/*.ttf (OFL)
  lib/ lua/ miniz/ tjpgd/ pngle/ qrcodegen/ sha256/
  src/
    main.cpp  budget.h  board.h  version.h
    hal/      epd_bus.h input_raw.h power.h kv.h net.h ble.h clock.h ota.h
    hal/esp32/*.cpp          hal/host/*.cpp  hal/host/sim_main.cpp
    gfx/      fb.{h,cpp} font.{h,cpp} fonts/*.h draw.{h,cpp} sbm.{h,cpp} qr.cpp png_out.cpp(host)
    display/  ssd1677.{h,cpp} lut.{h,cpp}
    input/    ladder.{h,cpp} keys.{h,cpp}
    sys/      fs.{h,cpp} settings.{h,cpp} radio.{h,cpp} sleep.{h,cpp} timeutil.{h,cpp} secrets.{h,cpp} log.h
    ui/       dl.{h,cpp} widgets.{h,cpp} screen.{h,cpp} keyboard.{h,cpp} dialogs.{h,cpp}
    text/     utf8.{h,cpp} tok.{h,cpp} entities.{h,cpp} flow.{h,cpp} layout.{h,cpp} html2flow.{h,cpp}
    epub/     zip.{h,cpp} opf.{h,cpp} book.{h,cpp}
    img/      decode.{h,cpp} dither.{h,cpp}
    lua/      vm.{h,cpp} api.{h,cpp} ship_screen.{h,cpp} ship_meta.{h,cpp} builtin_ships.h
    net/      http_util.{h,cpp} jsonstream.{h,cpp} ntfy.{h,cpp} ghdevice.{h,cpp} openmeteo.{h,cpp}
    sync/     codec.{h,cpp} server.{h,cpp}
    apps/     home library reader browser wifi transfer dock clock calendar weather
              connections pages harbor settings update diagnostics   (one .cpp each)
  test/       test_<name>/test_main.cpp   fixtures/   golden/*.png
drydock/
  bin/drydock               # wrapper: builds env sim if stale, execs the binary
  skill/SKILL.md  skill/reference/ship-api.md  skill/examples/*.lua
  page/shipwright-page      # agent-side CLI for Pages (bash + curl)
  tests/                    # pytest: CLI behaviour, doc examples lint clean
dock/
  catalog.json  catalog.schema.json  build_catalog.py
  ships/*.lua  art/*.sbm  tests/
harbor/
  package.json vite.config.ts index.html public/manifest.webmanifest
  src/ main.tsx app.tsx
       proto/{codec.ts,client.ts,transport.ts,webbluetooth.ts,fake.ts,stdio.ts}
       features/{device,books,ships,weather,calendar,accounts,pages,wifi}/...
       lib/{store.ts,openmeteo.ts,google.ts,ics.ts}
  tests/ (vitest)   e2e/ (playwright)
tools/
  shipwright_flash.py  ptable.py  otadata.py  tests/
sdcard/                     # template card: /books/welcome.txt, /ships/, /data/browser/bookmarks.txt
```

### 2.3 Firmware module map

Dependencies only point downward.

```
apps/*  ---------------------------------------------------------------
|  uses
ui/ (display list, widgets, screens)      lua/ (vm, ship api, ship screen)
text/ (tok, flow, layout)   epub/   img/   net/   sync/
sys/ (fs, settings, radio, sleep, secrets, time)
gfx/ (fb, fonts, draw, sbm, qr)   display/ (ssd1677 logic, LUT)   input/ (ladder, keys)
hal/*.h  ----  hal/esp32/*.cpp  |  hal/host/*.cpp
```

Runtime model:

- One loop task; no extra app tasks.
- A screen is a plain struct `Screen { void (*enter)(); void (*key)(Key, bool held); void (*tick)(); void (*draw)(); void (*leave)(); }` on a fixed stack of 6.
- Loop: poll keys, dispatch, if dirty then `draw()` into the framebuffer and `display::show(mode)`, then idle (light sleep when no radio and no USB).
- Blocking operations (HTTP, chapter build) run inline after painting a "Working..." frame.

HAL contracts are frozen in Phase 0 so parallel agents share them:

```cpp
// hal/epd_bus.h
namespace hal::epd { void init(); void reset(); void cmd(uint8_t c);
void data(const uint8_t* p, size_t n); bool wait_idle(uint32_t timeout_ms, uint32_t* waited_ms); }
// hal/input_raw.h
namespace hal::input { int adc1(); int adc2(); bool power_down(); }      // raw 12-bit, 11 dB
// hal/power.h
namespace hal::power { int battery_mv(); bool usb(); void light_sleep(uint32_t ms);
[[noreturn]] void deep_sleep(uint32_t timer_s /*0 = button only*/); int wake_reason();
uint32_t heap_free(); uint32_t heap_largest(); void restart(); }
// hal/kv.h   (NVS on device, JSON file on host)
namespace hal::kv { bool get(const char* ns, const char* key, char* out, size_t cap);
bool set(const char* ns, const char* key, const char* val); bool del(const char* ns, const char* key);
int keys(const char* ns, char out[][16], int max); }
// hal/clock.h
namespace hal::clock { int64_t now(); void set(int64_t unix); uint32_t millis(); }
// hal/net.h
namespace hal::net { struct Ap { char ssid[33]; int8_t rssi; bool open; };
bool wifi_on(); void wifi_off(); int scan(Ap* out, int max);
bool join(const char* ssid, const char* psk, uint32_t timeout_ms); bool joined();
struct Req { const char* method; const char* url; const char* hdr[6]; const uint8_t* body; size_t body_len; };
using Sink = bool (*)(void* ctx, const uint8_t* p, size_t n);            // return false to abort
int http(const Req&, Sink, void* ctx, size_t max_bytes);                  // HTTP status or <0 error
bool ntp(uint32_t timeout_ms); }
// hal/ble.h
namespace hal::ble { using Rx = void (*)(const uint8_t* p, size_t n);
bool start(const char* name, uint32_t passkey, Rx rx, void (*conn)(bool up));
bool send(const uint8_t* p, size_t n); int mtu(); void stop(); }
// hal/ota.h
namespace hal::ota { bool begin(size_t size); bool write(const uint8_t* p, size_t n);
bool finish_and_select(); bool other_bank_valid(); bool boot_other(); const char* running_label(); }
```

Host implementations:

- `epd` writes the framebuffer to memory or PNG.
- `input` reads a scripted key queue.
- `net` serves from a fixtures directory (`fixtures.json`: URL to `{status, file}`); an unknown URL returns "offline" unless `--live`, which shells out to `curl`.
- `ble` is a length-prefixed stdio pipe.
- `kv` is a JSON file.
- `clock` is settable (`--time`).
- `ota` writes a file.

### 2.4 Display driver design

The driver logic in `display/` is portable: it talks only to `hal::epd`, so native tests assert against a recorded command trace.

| Mode | Mechanism | Target | Use |
|---|---|---|---|
| `Deep` | factory OTP full waveform | about 3.8 s | manual "clear ghosting"; first frame after install |
| `Clean` | factory OTP waveform selected via temperature-register override (0x1A = 0x5A), 0x22 = 0xD4 | about 1.7 s | every N-th page (setting, default 8), screen changes |
| `FastSafe` | factory OTP partial, 0x22 = 0x1C, 0x21 = 0x00 | about 500 ms | fallback |
| `Fast` | own LUT through 0x32, 0x22 = 0x0C | about 120 ms | page turns, lists, ships asking `"fast"` |

Init sequence (start values; verify on device):

- `0x12` SWRESET, wait.
- `0x18` = `0x80` (internal temperature sensor).
- `0x0C` = `AE C7 C3 C0 40` (booster soft start).
- `0x01` = `(H-1)&FF, (H-1)>>8, 0x02` (driver output).
- `0x3C` = `0x01` (border).
- `0x11` = `0x01` (data entry), then RAM window `0x44`/`0x45`, counters `0x4E`/`0x4F`.

Bus and panel details:

- SPI mode 0, 40 MHz. BUSY is active high.
- Panel deep sleep is `0x10` = `0x01`.
- Single framebuffer. The controller's RED RAM (0x26) holds the previous frame: every refresh writes the new frame to 0x24, activates, then writes the same frame to 0x26.
- No dirty-rectangle tracking; a full 48 KB RAM write costs about 10–20 ms. Add windowing only if measured slow.

`lut::build_fast(const FastParams&)` returns a 112-byte SSD1677 LUT: 50 bytes of VS for LUT0–4, 50 bytes of 10 timing groups, 5 frame-rate bytes, 5 voltage bytes, 2 reserved. It uses one drive group:

- black to white = VSL
- white to black = VSH1
- unchanged pixels and VCOM = VSS

`FastParams { frames, frame_rate, vgh, vsh1, vsh2, vsl, vcom }` are the calibration knobs, persisted in NVS. Start values: 8, 0x88, 0x17, 0x41, 0xA8, 0x32, 0x30.

Factory fallback policy (pure logic, unit-tested):

- After each `Fast` refresh, compare the BUSY duration to `[expected/2, expected*3]`.
- An out-of-range duration or a BUSY timeout triggers `reset()`, re-init, a redraw in `FastSafe`, and sets NVS `disp.fast=0` with a logged reason.
- A BUSY timeout in a factory mode triggers reset and one retry, then the "panel unresponsive" state. Updates are suspended and retried on the next key.
- `Fast` is used only if `disp.fast=1`. That flag is set only when the user passes Settings > Display > "Calibrate fast ink" (shows a test pattern in Fast mode and asks "Sharp? yes/no", with a strength slider that changes `frames`).
- Factory default is `FastSafe`.
- A `Clean` is forced after `disp.clean_every` consecutive fast refreshes, to bound DC imbalance and ghosting.

### 2.5 Input, power, time

**Ladders** (raw 12-bit, 11 dB attenuation; from the community SDK):

- GPIO1: Back 3100 < v <= 3900; OK 2090 < v <= 3100; Left 750 < v <= 2090; Right v <= 750.
- GPIO2: Up 1120 < v <= 3900; Down v <= 1120.
- Above 3900 means no key.
- Recorded centres: 3512 / 2694 / 1493 / 5 and 2242 / 5.
- Thresholds are midpoints computed from six centre values stored in NVS (defaults above). Settings > Diagnostics > "Buttons" shows raw values and runs a guided recalibration.

**Key events:**

- Debounce: 10 ms sampling, 3 equal samples.
- `held=true` after 600 ms; no auto-repeat.
- Power short press: sleep. From sleep, power must be held 800 ms to wake (pocket guard).

**Battery:**

- GPIO0, `analogReadMilliVolts` x `BATTERY_DIVIDER` (2.0 in `board.h`; verify on device).
- Percent from the cubic `-144.9390 v^3 + 1655.8629 v^2 - 6158.8520 v + 7501.3202`, clamped 0–100.
- Below 3 % at wake: draw "battery flat" and sleep again.

**Sleep:**

- Idle timeout (setting: 2/5/10/30 min) draws the sleep screen (current book cover or clock face) in `Clean`, puts the panel into deep sleep, then MCU deep sleep with GPIO3 wake.
- Resume state `{screen id, arg}` is kept in `RTC_DATA_ATTR`.
- No light sleep while USB is present, because it kills USB-JTAG serial.

**Time:**

- Set by Harbor (TIME op) or NTP; survives deep sleep through the RTC timer.
- Timezone is stored as `{offset_min, next_change_unix, next_offset_min}`. Harbor computes the next DST transition; the fallback is a manual offset in Settings.
- Drift knob: on every sync after 6 h or more, compute ppm error versus the RTC and store it in NVS, clamped to plus/minus 20000 ppm. It is applied when reading the time after sleep.

**Clock mode:**

- Draw the face, deep-sleep with a timer to the next minute boundary.
- On timer wake, render the previous minute into RED RAM and the current minute into BW RAM, then refresh with `Fast`/`FastSafe`.
- `Clean` once per hour.

### 2.6 Partition table (unchanged stock X4 layout)

| Name | Type | Offset | Size |
|---|---|---|---|
| nvs | data/nvs | 0x009000 | 0x005000 |
| otadata | data/ota | 0x00E000 | 0x002000 |
| app0 | app/ota_0 | 0x010000 | 0x640000 |
| app1 | app/ota_1 | 0x650000 | 0x640000 |
| spiffs | data/spiffs | 0xC90000 | 0x360000 (unused by Shipwright) |
| coredump | data/coredump | 0xFF0000 | 0x010000 |

`firmware/partitions_x4.csv` mirrors this so `pio run` enforces the 6.4 MB app limit. The installer never writes the bootloader or table. NVS is shared with the stock firmware; Shipwright uses its own namespaces (`sw`, `sw_sec`, `sw_wifi`, `sw_disp`).

### 2.7 Install, update, rollback flow

Installer: `tools/shipwright_flash.py`, a Python script that subprocess-calls `python -m esptool --chip esp32c3 --after no-reset ...`.

**`install`**

1. `check`: chip is ESP32-C3, flash is 16 MB, table at 0x8000 parses and equals the stock X4 layout. Otherwise refuse and write nothing. The image must carry the marker `SHIPWRIGHT-X4C` in its first 64 KB.
2. `backup`: read all 16 MB in 1 MB chunks into `backups/<mac>/chunk-NN.bin`, with 3 retries per chunk. It is resumable, and stitches to `stock-16mb.bin` plus `.sha256`. It is mandatory on first install and never overwritten once complete. Also saves `otadata-original.bin`.
3. Read otadata and compute the active bank. Write Shipwright to the **inactive** bank and verify it. The stock firmware stays bootable in the other bank.
4. Write a new otadata entry: `seq = max_valid_seq + 1`, adjusted so `(seq-1) % 2 == target bank`; CRC = `crc32(seq_le, init 0xFFFFFFFF)`. Seq 1 must give bytes `9a 98 43 47`. Write it into the sector not holding the current maximum, and verify.
5. Print "hold the power button 3 s".

**`revert`**

- If the other bank still holds the stock image (compare against the backup's bank hash), write the saved otadata. This is instant.
- Otherwise rewrite the stock bank from `stock-16mb.bin` at the bank offset, verify, then restore otadata.

**`status`** prints the table, the active bank, and which bank holds which image.

**On-device update** (Settings > Update; from `/update/shipwright.bin` + `.sha256` on SD, or from the Dock `firmware` entry)

- Stream into the inactive bank through `hal::ota`. Verify sha256, marker and size, then select and reboot.
- If the inactive bank does not carry the Shipwright marker, show a confirm screen first: "This replaces the factory firmware bank. Your PC backup is the way back."

**Boot-commit** (does not rely on the unknown stock bootloader's rollback support)

- NVS `sw.boot_try` is incremented in early `setup()` and cleared once Home has painted and a key poll has succeeded.
- If `boot_try >= 3` and the other bank verifies, `hal::ota::boot_other()` and restart.
- Settings > Update > "Boot previous firmware" does the same manually. Before any on-device update, this boots the stock firmware.

**Unbrickable floor:** the C3 ROM download mode over USB is always reachable; `install` and `revert` are re-runnable.

### 2.8 SD card layout

```
/books/                      user EPUB/TXT (any subfolders)
/ships/*.lua                 ships;  /ships/art/*.sbm  ship art
/data/                       durable state (back this up)
books/<id8>/state.json     progress + bookmarks       (id8 = crc32 of "name|size", hex)
ships/<ship>/state.json    ship.save (2048 B max);  ships/<ship>/stash/<key>
calendar.jsonl  weather.json  place.json
pages/inbox.jsonl
browser/bookmarks.txt  browser/history.txt
/cache/                      safe to delete
books/<id8>/meta.json cover.sbm cNNN.flow cNNN.s<size>.idx img/NNNN.sbm
web/<url-hash8>.flow .lnk   web/index.txt
dock/catalog.json
/update/                     shipwright.bin + .sha256 staging
/log.txt                     rolling 64 KB
```

- All writes go through `fs::write_atomic()` (write `.tmp`, remove old, rename; the loader falls back to `.tmp`).
- Downloads and BLE uploads land in `<name>.part` and are renamed after size and checksum pass.
- **`.sbm` (Shipwright bitmap):** `"SBM1"`, u16 width, u16 height, then packed 1-bit rows MSB-first. Used for covers, inline images, ship art and `drydock art` output.
- **Flow format** (one format for EPUB chapters, TXT and web pages): UTF-8 text with `\n` as paragraph end, plus these control bytes:

| Byte | Meaning |
|---|---|
| `0x01` / `0x02` | bold on / off |
| `0x03` / `0x04` | italic on / off |
| `0x05 <'1'..'3'>` | heading until `\n` |
| `0x06 <4 hex>` | image id |
| `0x07 <decimal> 0x1F` | link start |
| `0x08` | link end |
| `0x0B` | rule |
| `0x0C` | page break |
| `0x0E` | block-quote paragraph |
| `0x0F` | bullet paragraph |

A plain TXT file is a valid flow when read in "plain" mode, where other control bytes are treated as spaces.
- Positions (progress, bookmarks) are `{chapter, flow byte offset}`, so they survive text-size changes.
- Book percent uses compressed spine sizes from the ZIP directory.

---

## 3. Key interface specs

### 3.1 The `ship.*` Lua API (api level 1)

A ship is one `.lua` file of 32,768 bytes or less in `/ships`. Header comment lines, in the first 10 lines:

```lua
-- @ship   Snake            (required, 20 chars or less)
-- @icon   snake            (optional: name of /ships/art/<icon>.sbm or a built-in glyph)
-- @api    1                (required)
-- @version 1.0.0           (optional)
-- @accounts github         (optional, comma list; shown before first launch)
```

Callbacks (all optional except `render`), defined as fields of the global `ship`:

| Callback | When |
|---|---|
| `ship.launch()` | once after load. No fetch and no drawing here. |
| `ship.press(key, held)` | key is `"up" "down" "left" "right" "ok"`. BACK always exits and is never delivered; the OS calls `ship.dock()` and leaves. |
| `ship.pulse()` | every `ship.every(ms)` interval |
| `ship.render(ui)` | builds the frame. Must be a pure function of ship state; it can run at any time and may run twice. |
| `ship.dock()` | on exit; the last chance to `ship.save`. |

Frame builder `ui` (flow layout, top to bottom, no coordinates; at most 128 entries and 8 KB of strings per frame):

| Call | Draws |
|---|---|
| `ui.heading(text)` | large title |
| `ui.para(text)` | wrapped body text |
| `ui.note(text)` | small text |
| `ui.item(label, {selected=bool, value=string, icon=string})` | list row |
| `ui.divider()` / `ui.space(px)` | rule / vertical gap (px clamped 0–200) |
| `ui.picture(name)` | `/ships/art/<name>.sbm`, centred |
| `ui.qr(text)` | QR code (300 bytes or less) |
| `ui.align("left"|"center")` | alignment for following entries |
| `ui.grid{cols=,rows=,cells=,banner=}` | tile board up to 32x32. `cells` is a string of length cols*rows: space = empty, `#` = wall, `o` = dot, `@` = filled, `*` = star, `0`–`9` = digit. |
| `ui.hand{cards={"AS","10H","??"}, label=}` | playing cards; `"??"` is face down |
| `ui.status(text)` / `ui.footer(text)` | top status line / bottom key hints |

Services:

| Call | Behaviour |
|---|---|
| `ship.save(tbl)` / `ship.restore()` | Persist one table (scalars, strings, nested tables; JSON-encoded by the engine, 2048 bytes or less). `save` returns `false, err` on overflow. |
| `ship.stash(key [, value])` | Per-ship SD key/value store: 8 keys, values 32 KB or less; `nil` deletes. |
| `ship.every(ms)` | Pulse interval; `0` turns it off; clamped to 500..60000. Leave it off when idle to save battery. |
| `ship.later(fn)` | Run `fn` once after the next frame is on the panel. This is the place for fetches. |
| `ship.fetch(url, opts)` returns `status, data, err` | Blocking HTTPS/HTTP GET or POST. Illegal inside `launch` and `render` (raises). See options below. |
| `ship.account(name)` returns bool | Whether a connection exists. Ships never receive tokens. |
| `ship.link(name)` | In `press`/`later` only: opens the OS Connections screen for that account; the ship is re-rendered on return. |
| `ship.refresh("fast"|"clean")` | Waveform hint for the next paint. |
| `ship.now()` / `ship.date([t])` | Unix seconds / `{year,month,day,hour,min,sec,wday}` in local time. |
| `ship.log(...)` | Serial log on device; stdout in Drydock. |
| `ship.exit()` | Leave the ship. |

`ship.fetch` options:

- `method`, `body` (4 KB or less).
- `pick = {"a","b.c"}`: keep only these dotted fields. The engine parses JSON outside the Lua heap.
- `rows = "items"` plus `each = function(row) ... end`: stream an array one row at a time; returning `false` stops.
- `account = "github"`: the engine injects the auth header only if the URL host is on that account's host list.
- Response cap is 256 KB.
- Errors: `"offline"`, `"low memory"`, `"too large"`, `"not linked"`, `"host not allowed"`, `"bad json"`.

Sandbox:

- Libraries: base, `string`, `table`, `math`, `utf8`.
- Removed: `io os package debug coroutine dofile loadfile load require collectgarbage`.
- `print` is `ship.log`.

Limits (in `budget.h`):

- Lua heap 48 KB (the allocator returns NULL beyond it, giving a Lua memory error).
- 300,000 VM instructions per callback (count hook; not counted while inside engine C calls).
- A violation stops the ship with an error screen showing the message and line.
- The launcher shows at most 24 ships.

Built-in ships `snake.lua` and `blackjack.lua` are embedded in the firmware (`lua/builtin_ships.h`, generated from `dock/ships/`) and written to `/ships` on boot if absent.

### 3.2 Harbor sync: BLE GATT and framing

**GATT**

- Service: `53484950-0001-4c1d-9e2a-575249474854`.
- `RX` `...-0002-...`: write and write-without-response (Harbor to device).
- `TX` `...-0003-...`: notify (device to Harbor).
- Both characteristics require an encrypted, authenticated link: LE Secure Connections, device IO capability DisplayOnly, a random 6-digit passkey shown on the Harbor screen, bonding stored.
- Advertising only while the Harbor screen is open, with name `Shipwright-XXXX` (last 2 MAC bytes).
- One connection. MTU request 512; frames are never longer than `mtu-3`.

**Frame** (one ATT value): `op:u8 | flags:u8 | rid:u16le | payload`.

- Flags: bit0 `MORE` (message continues in the next frame with the same rid), bit1 `RESP`, bit2 `ERR`.
- Control payloads are compact UTF-8 JSON; data payloads are raw bytes.
- Reassembled control messages are 4096 bytes or less.
- An error response is `RESP|ERR` with `{"code":"...","msg":"..."}`.
- Error codes: `bad_path no_space too_large crc busy not_found bad_request unsupported`.

| op | Name | Dir | Request payload | Response |
|---|---|---|---|---|
| 0x01 | HELLO | H to D | `{"proto":1,"app":"harbor/1.0"}` | `{"proto":1,"fw":"1.0.0","id":"<mac>","name":..,"mtu":..,"batt":87,"time":unix,"free_kb":..,"window":32768}` |
| 0x02 | TIME | H to D | `{"unix":..,"off":60,"next":unix,"next_off":120}` | `{}` |
| 0x10 | LIST | H to D | `{"dir":"/books"}` | JSON lines `{"n":name,"s":size,"d":bool}` (multi-frame) |
| 0x11 | PUT_BEGIN | H to D | `{"path":..,"size":..,"crc":u32}` | `{"from":offset}` (resume point if a matching `.part` exists) |
| 0x12 | PUT_DATA | H to D | raw bytes (same rid as PUT_BEGIN) | none |
| 0x14 | PUT_ACK | D to H | `off:u32le`, sent every 16 KB and at end | — |
| 0x13 | PUT_END | H to D | `{}` | `{}` after size + CRC32 verify and rename; `crc` error otherwise |
| 0x15 | GET | H to D | `{"path":..,"from":0}` | stream of 0x16 GET_DATA raw frames, then 0x17 GET_END `{"size":..,"crc":..}` |
| 0x18 | DELETE | H to D | `{"path":..}` | `{}` |
| 0x20 | SECRET_SET | H to D | `{"name":..,"value":{...}}` | `{}` |
| 0x21 | SECRET_DEL | H to D | `{"name":..}` | `{}` |
| 0x22 | SECRET_LIST | H to D | `{}` | `[{"name":..,"label":..,"hosts":[..],"added":..}]` — never token values |

**Flow control:** Harbor may have at most `window` (32 KB) unacknowledged PUT bytes. The device paces GET notifications on NimBLE send backpressure.

**Trust boundary** (validated in `sync/server.cpp`, unit-tested):

- Paths must be absolute, 120 bytes or less, with no `..`, no control characters, no `\`.
- Paths must be under `/books /ships /data /cache /update`.
- Size must fit free space minus 1 MB.
- `.lua` uploads are capped at 32,768 bytes.

**Everything except secrets is a file**, so sync features are just paths:

| Feature | Mechanism |
|---|---|
| Books | PUT `/books/<name>`; progress via GET `/data/books/<id8>/state.json`; library via LIST |
| Ships | PUT `/ships/<name>.lua` (+ `/ships/art/*.sbm`) |
| Clock | TIME on every connect |
| Weather | PUT `/data/weather.json`, `/data/place.json` |
| Calendar | PUT `/data/calendar.jsonl` |
| Accounts | SECRET_SET `acct.<name>` |
| Pages config | SECRET_SET `pages` |
| Wi-Fi credentials | SECRET_SET `wifi.<n>` |

**Data schemas**

```
/data/weather.json   {"v":1,"place":"Lisbon","lat":38.72,"lon":-9.14,"fetched":unix,"units":"metric",
                    "now":{"t":18.2,"code":3},
                    "days":[{"d":"2026-11-13","code":61,"hi":19,"lo":12,"pop":70,"wind":22} x6]}   // code = WMO
/data/calendar.jsonl line 1: {"v":1,"synced":unix,"source":"google|ics"}
                   then:   {"s":unix,"e":unix,"all":false,"t":"title","loc":"","d":"500 chars or less"}
                           sorted by s, window -7..+90 days, 500 or fewer events, recurrences already expanded
/data/books/<id8>/state.json {"v":1,"path":"/books/x.epub","title":..,"ch":3,"off":10422,"pct":41,"updated":unix,
                            "marks":[{"ch":2,"off":120,"pct":20,"label":"...","at":unix}]}
/data/pages/inbox.jsonl      {"id":..,"ts":..,"from":..,"title":..,"body":..,"choices":[..],"answer":null|"..","answered":unix}
secret acct.<name>   {"label":"GitHub","hosts":["api.github.com"],"header":"Authorization","prefix":"Bearer ","token":"..","added":unix}
secret pages         {"base":"https://ntfy.sh","topic":"<32 hex>"}
secret wifi.<n>      {"ssid":"..","psk":".."}
```

Secrets live in NVS namespace `sw_sec` (internal flash, not the removable card): at most 8 accounts, 8 Wi-Fi networks, 512 bytes each.

`docs/protocol/vectors.json` holds encode/decode vectors (frames, multi-frame split at MTU 23/185/512, an error frame, PUT window behaviour). The C++ and TS codecs are both tested against it.

### 3.3 Dock catalog JSON schema

A static file at the configurable `DOCK_URL` (NVS `sw.dock_url`; default set by build flag). `catalog.schema.json` is the normative JSON Schema.

```json
{
"dock": 1,
"updated": "2026-11-13T00:00:00Z",
"base": "https://example.invalid/dock/",
"firmware": { "version": "1.0.0", "path": "fw/shipwright-1.0.0.bin", "size": 1843200, "sha256": "<64 hex>", "notes": "..." },
"items": [
  { "id": "snake", "kind": "ship", "title": "Snake", "summary": "100 chars or less", "author": "...",
    "version": "1.0.0", "api": 1, "tags": ["game"], "accounts": [],
    "path": "ships/snake.lua", "size": 4211, "sha256": "<64 hex>",
    "assets": [ { "path": "art/snake.sbm", "size": 902, "sha256": "..." } ] },
  { "id": "pg1342", "kind": "book", "title": "Pride and Prejudice", "summary": "...", "author": "Jane Austen",
    "version": "1", "url": "https://.../pg1342.epub", "size": 512000, "sha256": "..." }
]
}
```

Rules:

- `kind` is one of `ship | book | art`.
- `path` is relative to `base`; `url` is absolute and used instead for off-site files.
- Destinations: ships to `/ships`, assets to `/ships/art`, books to `/books` (32 MiB or less).
- `items` must be the last key of the root object. The device stream-parses one item object at a time (find `"items":[`, then `deserializeJson` per element), so the catalog size is unbounded.
- Installs are staged: download to `.part`, verify size + sha256, then rename.
- `dock/build_catalog.py` regenerates sizes and hashes, validates against the schema, and runs `drydock lint` on every ship.

### 3.4 Drydock CLI and linter rules

`drydock/bin/drydock` runs the firmware `sim` binary:

```
drydock shot  ship.lua [--keys "down,ok,wait:1000"] [-o out.png]      one frame after the key script
drydock run   ship.lua --keys "..." --out frames/ [--fixtures dir] [--time unix] [--seed n]
drydock play  ship.lua            interactive SDL2 window (only if built with -DSIM_SDL; optional)
drydock lint  ship.lua [--json] [--seed n] [--frames 4000]
drydock art   in.(jpg|png) out.sbm [--width 480]
drydock os    --sd ./sdcard --keys "..." --out frames/     whole OS UI (used by snapshot tests)
drydock sync  --sd ./sdcard                                 sync server on stdio (Harbor contract tests)
```

Linter rules (errors fail with exit 1; every fuzz failure prints the seed and the key trail that reproduces it):

| Rule | Level | Check |
|---|---|---|
| D001 | error | Header: `@ship` (1–20 chars) and `@api 1` present; file 32,768 bytes or less; valid UTF-8 |
| D002 | error | Compiles; defines `ship.render` |
| D003 | error | Source references a removed global (`io.`, `os.`, `require`, `load`, `dofile`, `collectgarbage`, `debug.`, `coroutine.`) — a friendly static message before the fuzz finds it |
| D010 | error | Key fuzz: 4,000 frames of random keys (seeded) interleaved with pulses when `ship.every` is active, `render` after each. No Lua error, no instruction-budget overrun, no display-list overflow. |
| D011 | error | Same fuzz with every `@accounts` entry linked and `ship.fetch` served from canned fixtures (including a 12 KB JSON document, HTTP 500, offline) |
| D020 | error | Peak Lua heap over 70 % of cap unlinked, or over 85 % in the linked/fetch run |
| D030 | error | Saved-state invariants over 30,000 fuzz steps: after every `ship.save`, kill the VM, start a new one, `restore`, `launch`, `render`. Must not error, and the display list must equal the one rendered just before the kill. |
| D031 | error | `ship.save` payload over 2,048 bytes or not serialisable |
| D040 | error | `render` impurity: two consecutive `render` calls give different display lists, or `render` calls `save`/`stash`/`fetch`/`every` |
| D041 | error | `ship.fetch` or `ship.link` called from `launch` |
| D050 | warn | Pulse left on: 20 consecutive pulses produce identical frames |
| D051 | warn | An item label or heading is wider than the screen (truncated) |
| D052 | warn | A referenced `ui.picture`/`@icon` art file is missing next to the ship |

---

## 4. Phased implementation plan

### 4.0 Execution protocol (applies to every phase)

- **Test first.** Each task names the test to write first; write it, watch it fail, then implement.
- **File ownership.** A task owns the files it lists. Two tasks never edit the same file in one phase; shared headers were frozen in Phase 0. If a task needs a HAL change, it goes through the phase reviewer.
- **Parallel groups.** Tasks in the same group (A, B, ...) run concurrently; a later group starts when the earlier one is green.
- **Phase gate.** One reviewer (reads the diff against this plan, the portability rule, the budget rule, the trust-boundary checks) and one tester (runs the commands). Loop until the reviewer has no blocking findings and the tester is green.
- **Snapshot goldens** are PNG files in `firmware/test/golden/`. Tests byte-compare a deterministic PNG encoding and write `<name>.actual.png` on mismatch; `UPDATE_GOLDEN=1` rewrites. The reviewer must open every new or changed golden PNG and confirm it looks right; an unviewed golden is a blocking finding.
- **Deliberate shortcuts** are marked `// ponytail: <ceiling>, <upgrade path>`.

Standard commands, run from `/root/work/snailos-rea/shipwright`:

```
pio run  -d firmware -e x4                         # device compile + 6.4 MB limit
python3 scripts/size_gate.py firmware/.pio/build/x4/firmware.elf   # .data+.bss <= 100 KB, .bin <= 4 MB
pio test -d firmware -e native [-f test_<name>]    # unit + snapshot tests
pio run  -d firmware -e sim                        # drydock binary
python3 -m pytest tools/tests dock/tests drydock/tests
npm --prefix harbor run typecheck && npm --prefix harbor test && npm --prefix harbor run e2e
scripts/check.sh all                               # everything above + portability grep
```

### Phase 0 — Foundations (one agent, sequential)

| Task | Files | Test first | Acceptance |
|---|---|---|---|
| 0.1 Toolchain | `README.md` (setup section) | — | `python3 -m pip install platformio esptool pytest jsonschema`; `pio --version` works. The first `pio run` downloads the ESP32 platform (network, about 1 GB). Optional `libsdl2-dev`. |
| 0.2 Scaffold | `firmware/platformio.ini`, `partitions_x4.csv`, `src/main.cpp`, `src/board.h` (pins, `BATTERY_DIVIDER`, ladder defaults), `src/budget.h`, `src/version.h` (with the `SHIPWRIGHT-X4C` marker string kept by `__attribute__((used))`), all `src/hal/*.h` exactly as in section 2.3, stub `hal/esp32/*.cpp` and `hal/host/*.cpp`, `hal/host/sim_main.cpp`, `.gitignore`, `LICENSE`, `NOTICE` | `firmware/test/test_smoke/test_main.cpp` (asserts `budget.h` constants and that the host kv set/get round-trips) | Envs: `x4` (`board = esp32-c3-devkitm-1`, 16 MB, DIO, `ARDUINO_USB_MODE=1`, `ARDUINO_USB_CDC_ON_BOOT=1`, `-fno-exceptions`, `build_src_filter = +<*> -<hal/host/>`), `native` (`platform = native`, `test_build_src = yes`, filter `-<hal/esp32/> -<main.cpp> -<hal/host/sim_main.cpp>`), `sim` (native + `sim_main.cpp`). All three build; the smoke test passes. |
| 0.3 Gates | `scripts/check.sh`, `scripts/size_gate.py` | `scripts/` self-test: `size_gate.py --self-test` | `scripts/check.sh firmware` is green; the portability grep fails if `Arduino.h` is included outside the allowed paths (prove with a temporary violation in the test). |
| 0.4 Vendored libs | `firmware/lib/{lua,miniz,tjpgd,pngle,qrcodegen,sha256}/` with `library.json` each; `NOTICE` entries | `test_vendor/test_main.cpp`: `luaL_newstate` runs `return 1+1`; tinfl inflates a fixed deflate blob; sha256("abc") known answer; qrcodegen encodes "hi" | Passes on native; `x4` still links. |

Phase gate: `scripts/check.sh firmware`. The orchestrator decides on `git init` at the monorepo root.

### Phase 1 — Firmware core

Group A (parallel): 1A, 1B, 1C, 1D, 1E. Group B (after A): 1F, 1G. **Also start task 8A now** (no dependencies), so on-device checks are possible from this phase on.

| Task | Files | Test first | Acceptance |
|---|---|---|---|
| 1A gfx | `gfx/fb.*`, `gfx/font.*`, `gfx/draw.*`, `gfx/sbm.*`, `gfx/qr.cpp`, `gfx/png_out.cpp`, `gfx/fonts/*.h`, `firmware/tools/mkfont.py`, `tools/fonts/*.ttf` | `test_gfx`: portrait (x,y) to native bit mapping at the 4 corners; `text_width("Hello")` equals the sum of advances; UTF-8 decoding of 2/3-byte sequences and invalid bytes gives U+FFFD; sbm round-trip; golden `gfx_text_sizes.png`, `gfx_qr.png` | Fonts: reader serif in 4 sizes x regular/bold/italic, UI sans 20 regular/bold + 14, clock digits 120 px. Glyph set U+0020–017F, U+2010–2026, U+20AC, plus a fallback box. Font headers are committed; the build needs no Python. Glyph lookup is a binary search with no heap. |
| 1B display | `display/ssd1677.*`, `display/lut.*`, `hal/host/epd_host.cpp`, `hal/esp32/epd_esp32.cpp` | `test_display` with a recording `hal::epd` fake: exact init trace from 2.4; `show(Clean)` writes 0x24 then 0x1A=0x5A, 0x22=0xD4, 0x20, then 0x26; `show(Fast)` loads 105 LUT bytes through 0x32 + 0x03/0x04/0x2C; `build_fast` output is 112 bytes and unchanged-pixel LUTs are all zero; a BUSY duration out of window triggers reset + re-init + `disp.fast=0`; Clean is forced after `clean_every` fast frames; `Fast` requested with `disp.fast=0` gives FastSafe | All policies from 2.4 are covered by tests; `x4` compiles. |
| 1C input | `input/ladder.*`, `input/keys.*`, `hal/esp32/input_esp32.cpp`, `hal/host/input_host.cpp` | `test_ladder`: each recorded centre decodes to its key; values at threshold plus/minus 1; `>3900` gives none; thresholds recomputed from custom centres. `test_keys`: bounce shorter than 30 ms is ignored; hold at 600 ms gives `held=true` once; two ladders pressed together gives the first-seen key only | Pure logic has no HAL dependency. |
| 1D power/kv/clock | `sys/sleep.*`, `sys/timeutil.*`, `sys/settings.*`, `hal/esp32/{power,kv,clock}_esp32.cpp`, `hal/host/{power,kv,clock}_host.cpp` | `test_sys`: battery mV to percent table (4.20 V to 100, 3.70 V within 40–60, 3.30 V to 0); idle-timeout decision function; tz offset applied before/after `next_change`; drift ppm clamped and applied; settings defaults + persistence through host kv | `x4` compiles using `Preferences`, `esp_sleep`, `analogReadMilliVolts`. |
| 1E storage | `sys/fs.*`, `sys/log.h`, `hal/esp32/sd_esp32.cpp` (mount SD at `/sd`, shared SPI) | `test_fs` (host temp dir): `write_atomic` leaves no `.tmp`; the loader falls back to `.tmp` when the main file is missing; `path_ok()` rejects `..`, `\`, control characters, paths over 120 bytes, and roots outside the allowed set; jsonl append/trim-to-N; `id8()` is stable | `path_ok` is the single validator reused by the sync server and the transfer server. |
| 1F UI kit | `ui/dl.*`, `ui/widgets.*`, `ui/screen.*`, `ui/keyboard.*`, `ui/dialogs.*` | `test_ui`: display-list overflow at 129 entries returns false; string arena overflow; wrapped paragraph line count; selected item scrolls into view; screen stack push/pop calls `leave`/`enter`; keyboard navigation yields the typed string (3 layers); goldens `ui_list.png`, `ui_keyboard.png`, `ui_dialog.png`, `ui_grid.png`, `ui_hand.png` | The display list is the single rendering path for C++ screens and (later) ships. |
| 1G shell | `main.cpp` loop, `apps/home.cpp`, `apps/settings.cpp`, `apps/diagnostics.cpp` (raw ADC view + button recalibration, battery mV, heap free/largest, fast-ink calibration screen) | `test_shell` through the `drydock os` code path: boot gives the home golden `home.png`; down,down,ok opens Settings golden; the idle timeout calls deep sleep (host records it) | `drydock os --sd sdcard --keys "down,ok" --out /tmp/...` writes PNGs; missing SD shows the "Insert card" screen golden. |

Phase gate: `scripts/check.sh firmware`.

On-device, manual, by user (needs 8A):

1. Flash; home appears in portrait.
2. All 6 keys + power register in Diagnostics; record raw ADC centres.
3. Battery voltage is within 0.1 V of a multimeter (tune `BATTERY_DIVIDER`).
4. Time `Deep`/`Clean`/`FastSafe`; run fast-ink calibration and record the working `frames` value and Fast duration.
5. Record heap free/largest at home and feed it into `budget.h`.
6. Deep sleep and wake by power; SD mounts.

### Phase 2 — Reader

Group A (parallel): 2A, 2B, 2C. Group B (parallel): 2D, 2E. Group C: 2F.

| Task | Files | Test first | Acceptance |
|---|---|---|---|
| 2A text core | `text/utf8.*`, `text/tok.*`, `text/entities.*`, `text/flow.*` | `test_tok`: well-formed XHTML; unclosed tags; attributes with both quote styles and unquoted; comments/CDATA/doctype skipped; `<script>`/`<style>` content skipped; tokens split across 64-byte feed boundaries give the same output. Entities: named (about 40), decimal, hex, unknown passes through. Flow writer/reader round-trip of every control code; plain mode neutralises control bytes | Streaming: `feed(bytes)` API, 2 KB or less of state, no whole-document buffer. |
| 2B zip | `epub/zip.*` | `test_zip` with fixtures from `test/fixtures/make_fixtures.py` (stdlib `zipfile`; outputs committed): find by name; stored + deflated entries; streamed extract to sink matches CRC; 500-entry archive uses constant RAM; truncated file gives an error, not a crash; zip64/encrypted give a clean "unsupported" | Peak heap in test 48 KB or less (tracked with a counting allocator). |
| 2C images | `img/decode.*`, `img/dither.*` | `test_img`: baseline JPEG and 8-bit RGB/RGBA/palette/gray PNG fixtures to sbm at fit-width 480; aspect kept; a 2000x3000 image is downscaled while decoding (never a full RGB buffer); progressive JPEG / 16-bit PNG give "unsupported" with a placeholder box; goldens `img_photo.png`, `img_lineart.png` | Floyd–Steinberg with a 2-row buffer; decoder objects freed before return. |
| 2D epub | `epub/opf.*`, `epub/book.*` | `test_epub`: container to OPF path; title/author; spine order; cover via `meta name=cover` and via `properties=cover-image`; TOC from EPUB3 nav and from EPUB2 NCX, fallback "Chapter N"; chapter XHTML to flow (p, br, h1–3, b/i, blockquote, li, hr, img, svg `image`, tables to ` | ` rows); relative image paths resolved; broken EPUB gives "not a readable EPUB" | The cache is built lazily: meta + cover + requested chapter only. |
| 2E layout | `text/layout.*` | `test_layout`: greedy line breaking at spaces; a word longer than the line is hard-split; justify distributes the remainder except on the last line of a paragraph; paginate gives page offsets, deterministic and strictly increasing; the page containing offset X is found after a text-size change; image taller than the remaining space moves to the next page; heading not left as the last line of a page; goldens `page_justified.png`, `page_ragged.png`, `page_image.png` for all 4 sizes | Index cached as `cNNN.s<size>.idx`; rendering a page reads only that page's bytes. |
| 2F apps | `apps/library.cpp`, `apps/reader.cpp` | `test_reader` (os sim + fixture card): open book gives cover then page 1 golden; next/prev across a chapter boundary; menu to chapters jumps; add 2 bookmarks, listed, jump; change size keeps the position (same paragraph visible); kill + relaunch resumes at the saved `{ch, off}`; TXT file opens; the reader forces the radio Off | Keys: right/down next, left/up previous, OK menu, BACK library. `Clean` every `clean_every` pages. Progress is saved on every page turn with `write_atomic`. |

Phase gate: `scripts/check.sh firmware`.

On-device, manual, by user:

- Open 3 real EPUBs (one image-heavy, one 5 MB or larger) and one TXT.
- Measure chapter-build time and page-turn time.
- Check ghosting at the default `clean_every`.

### Phase 3 — Lua runtime + Drydock

Order: 3A, then 3B, then group (3C, 3D, 3F in parallel), then 3E.

| Task | Files | Test first | Acceptance |
|---|---|---|---|
| 3A VM | `lua/vm.*`, `firmware/lib/lua/luaconf.h` (`LUA_32BITS`) | `test_vm`: the allocator cap gives a Lua "not enough memory" error and the host survives; `while true do end` is stopped by the count hook at the budget; removed globals are nil; `print` is routed; a ship loaded through a streaming `lua_load` reader from file; peak-heap counter is correct | An empty state uses 24 KB or less (asserted). |
| 3B API | `lua/api.*`, `lua/ship_screen.*` | `test_shipapi`: every `ui.*` call appends the expected display-list entry; 129th entry raises; save/restore round-trips nested tables, >2048 bytes returns `false, err`; stash 8-key and 32 KB limits; `every` clamps; `later` runs after paint; fetch from `launch`/`render` raises; `ship.date` matches the tz; an error in a callback gives the error-screen golden `ship_error.png`; BACK calls `dock` then pops | `ship.fetch` is bound here against `hal::net` with host fixtures (plain JSON to table only; `pick`/`rows`/`account` come in 4E/7B). |
| 3C Drydock CLI | `hal/host/sim_main.cpp` (subcommands), `drydock/bin/drydock`, `drydock/tests/test_cli.py` | pytest: `shot` writes a 480x800 1-bit PNG; `run --keys` writes N frames; `--seed`/`--time` make the output byte-identical across runs; `art` converts a JPEG to a valid sbm; a bad ship exits 1 with file:line | Optional `-DSIM_SDL` `play` mode compiles when SDL2 is present and is skipped otherwise (not part of the gate). |
| 3D Linter | `hal/host/lint.cpp`, `drydock/tests/lint_cases/*.lua`, `drydock/tests/test_lint.py` | One failing fixture ship per rule D001–D052 plus one clean ship; pytest asserts the rule id, exit code, `--json` shape, and that the printed seed + key trail reproduce the failure with `drydock run` | All rules in 3.4 are implemented; a clean ship lints in under 10 s. |
| 3F Launcher | `lua/ship_meta.*`, edits to `apps/home.cpp` | `test_shipmeta`: header parsing (missing `@ship`, long name, CRLF, BOM); home lists `/ships/*.lua` sorted, max 24, golden `home_ships.png` | Built-in ships are written to `/ships` when absent. |
| 3E Skill + ships | `drydock/skill/SKILL.md`, `skill/reference/ship-api.md`, `skill/examples/{hello,counter,list}.lua`, `dock/ships/snake.lua`, `dock/ships/blackjack.lua`, `lua/builtin_ships.h` (generated), `drydock/tests/test_docs.py` | pytest: SKILL.md frontmatter (`name`, `description`) is valid; every fenced `lua` block in `ship-api.md` and every example passes `drydock lint`; snake and blackjack lint clean; scripted games reach expected goldens (`snake_start.png`, `blackjack_deal.png` with `--seed 1`) | SKILL.md workflow: write the ship, `drydock lint`, `drydock shot` and view the PNG, iterate, then copy to `/ships` on SD or send with Harbor. Snake is turn-paced through `ship.every(500)` and turns the pulse off on game over. |

Phase gate: `scripts/check.sh firmware drydock`.

On-device, manual, by user: launch Snake and Blackjack; confirm the pulse cadence is playable and that exit and re-entry restore state.

### Phase 4 — Wi-Fi, browser, Dock

Group A: 4A. Group B (parallel): 4B, 4C, 4D, 4E, 4F, 4G.

| Task | Files | Test first | Acceptance |
|---|---|---|---|
| 4A net + radio | `sys/radio.*`, `hal/esp32/net_esp32.cpp` (WiFi, `HTTPClient` + `WiFiClientSecure` with the CA bundle, `Accept-Encoding: identity`, up to 5 redirects, streaming sink), `hal/host/net_host.cpp` (fixtures / `--live` curl), `net/http_util.*` (URL parse/join/normalise, hash) | `test_radio`: acquiring Ble while Wifi is held tears Wifi down first; release after 60 s idle; reader acquire(Off). `test_url`: relative link resolution (`../a`, `//host`, `?q`, fragments stripped), scheme validation rejects non-http(s) | TLS certificates are validated (no `setInsecure`). One HTTP request at a time. |
| 4B Wi-Fi app | `apps/wifi.cpp`, `sys/secrets.*` (wifi part) | `test_wifi` (host fake APs): scan list sorted by RSSI, golden; join with the keyboard; saved to `sw_sec`; auto-join picks the strongest remembered; forget; max 8 with oldest evicted; non-printable-ASCII PSK rejected | Passwords are never logged. |
| 4C Transfer | `apps/transfer.cpp` (device: Arduino `WebServer`, mDNS `shipwright.local`, single embedded HTML page: list/upload/download/delete), `sys/transfer_logic.*` | `test_transfer_logic`: all paths go through `fs::path_ok`; the 4-digit PIN shown on screen is required on every request, with a 5-failure lockout; uploads stream to `.part` then rename; a filename with `/` or `..` is rejected | The HTTP glue compiles for `x4`; logic is tested on host. On-device check listed below. |
| 4D Browser | `text/html2flow.*`, `apps/browser.cpp` | `test_html2flow`: fixture pages to expected flow + `.lnk` list; nav/script/style dropped; links numbered; Latin-1 charset converted; 512 KB cap. `test_browser` (fixtures): bookmarks to page golden; OK opens the link list for the current page; follow; back history; reopening a URL offline serves the SD cache; `web/index.txt` updated; URL/search entry via keyboard (search template setting, default DuckDuckGo lite) | Reuses `text/layout` for display; no new renderer. |
| 4E fetch | `net/jsonstream.*`, edits in `lua/api.cpp` (fetch options) | `test_fetch`: `pick` keeps only the listed dotted fields; `rows` + `each` streams a 200-row array with flat Lua heap, `return false` stops; a 12 KB document within budget; response over 256 KB gives "too large"; the low-memory pre-flight path; bad JSON | The D011 fixtures in the linter now use the real `pick`/`rows` path. |
| 4F Dock | `apps/dock.cpp`, `net/dock_client.*`, `dock/catalog.json`, `dock/catalog.schema.json`, `dock/build_catalog.py`, `dock/tests/test_catalog.py` | `test_dock` (fixtures): stream-parse a 300-item catalog with 8 KB or less of JSON memory; install verifies size + sha256, leaves no file on mismatch, replaces only after verification; an installed-version marker shows "update"; `api` > 1 is refused. pytest: schema validation, hashes match files, every ship lints | Categories by first tag; item detail screen; books go to `/books`. |
| 4G NTP | edits `apps/settings.cpp` (Time page), `sys/timeutil.*` | `test_time`: an NTP result sets the clock and updates drift; manual tz offset | Uses `hal::net::ntp`. |

Phase gate: `scripts/check.sh firmware dock drydock`.

On-device, manual, by user:

- Join home Wi-Fi; browse 3 text sites over HTTPS; reopen offline.
- Install a ship from Dock.
- Upload and download a file via `http://shipwright.local` from a phone (including iOS Safari).
- Record free heap during an HTTPS fetch from a ship.

### Phase 5 — BLE sync + Harbor

Group A (parallel): 5A, 5C. Group B (parallel): 5B, 5D. Group C (parallel): 5E, 5F.

| Task | Files | Test first | Acceptance |
|---|---|---|---|
| 5A Protocol (C++) | `sync/codec.*`, `sync/server.*`, `docs/protocol/vectors.json` | `test_sync_codec`: all vectors; reassembly; over-long control message gives an error. `test_sync_server` (in-memory transport + temp card): HELLO; LIST; PUT with window/acks; PUT resume after a mid-file disconnect; CRC mismatch gives `crc` and no file; GET with offset; DELETE; every `path_ok` rejection; `.lua` size cap; SECRET_SET/LIST never echoes tokens; TIME sets the clock + tz | The server is transport-agnostic (`send` callback + `on_rx`). |
| 5B BLE HAL + screen | `hal/esp32/ble_esp32.cpp` (NimBLE: service/characteristics from 3.2, SC + MITM + bonding, passkey display, MTU 512), `hal/host/ble_host.cpp` (stdio frames), `apps/harbor.cpp`, `drydock sync` subcommand | `test_harbor_screen`: opening acquires the Ble radio and shows the name + passkey golden; transfer progress golden; leaving stops BLE | `x4` compiles and links with NimBLE; the size gate is still green. |
| 5C Harbor shell | `harbor/package.json`, `vite.config.ts`, `index.html`, `public/manifest.webmanifest` + icons, `src/main.tsx`, `src/app.tsx`, `src/lib/store.ts` | vitest: store round-trip (fake-indexeddb). Playwright: the app shell loads; with `navigator.bluetooth` undefined the "This browser cannot talk to the device" panel shows the supported-browser list and the Wi-Fi transfer hint; after first load the app works with the network offline (service-worker precache); manifest is installable (name, icons 192/512, `display: standalone`) | `npm run build` emits a static `dist/`; no backend. |
| 5D Protocol (TS) | `harbor/src/proto/{codec,client,transport,webbluetooth,fake,stdio}.ts` | vitest: `vectors.json`; the client state machine against `FakeDevice` (put window, resume, error mapping, disconnect mid-transfer, request timeout) | `webbluetooth.ts` is the only file touching `navigator.bluetooth`; write-without-response for PUT_DATA, serialised GATT writes. |
| 5E Harbor features | `harbor/src/features/{device,books,ships}/...` | Playwright with `FakeDevice`: connect and auto time sync; add an EPUB, progress bar, appears in the list; delete; reading progress shown from `state.json`; browse the Dock catalog (fixture), install a ship, PUT to `/ships`; upload a local `.lua` (size cap message) | The Dock catalog is cached stale-while-revalidate for offline browsing. |
| 5F Contract test | `harbor/tests/contract.test.ts` | vitest spawns `drydock sync --sd <tmp>` and drives the real C++ server through `stdio.ts`: HELLO, PUT 300 KB, LIST, GET, compare bytes, resume after killing mid-PUT, DELETE, a `..` path gives `bad_path` | Proves the TS and C++ implementations interoperate without hardware. |

Phase gate: `scripts/check.sh all`.

On-device, manual, by user:

- Pair from Android Chrome and from desktop Chrome/Edge (passkey prompt).
- Send a 2 MB EPUB; record throughput.
- Disconnect mid-transfer and resume.
- Confirm Wi-Fi works again after leaving the Harbor screen.

### Phase 6 — Clock, calendar, weather, games

All tasks parallel.

| Task | Files | Test first | Acceptance |
|---|---|---|---|
| 6A Clock | `apps/clock.cpp` | `test_clock`: 3 face goldens at a fixed time (`clock_digital.png`, `clock_analog.png`, `clock_agenda.png` — digital + date + next event + today's weather); minute-wake path: the previous-minute frame goes to RED RAM and the current to BW (recorded trace); hourly Clean; left/right switch face, persisted | Deep-sleep timer to the next minute boundary; any key press exits to home. |
| 6B Calendar | `apps/calendar.cpp`, `sys/calstore.*` | `test_calendar`: month grid for Feb 2028 (leap) and a month starting on Sunday; week-start setting; days with events marked; day list; event detail; all-day and multi-day events; jsonl reader streams (500 events, 4 KB or less of RAM); goldens | Reads `/data/calendar.jsonl` only. |
| 6C Weather | `apps/weather.cpp`, `net/openmeteo.*` | `test_weather` (fixtures): Open-Meteo forecast JSON to `weather.json`; 6-day golden; WMO code to icon/label table; stale banner after 12 h; metric/US units; city search via the geocoding fixture to `place.json`; works from a Harbor-pushed file with Wi-Fi off | No API key. |
| 6D Harbor weather + calendar | `harbor/src/features/{weather,calendar}/...`, `src/lib/{openmeteo,google,ics}.ts` | vitest: Open-Meteo response to `weather.json` schema; Google `events.list` fixture (`singleEvents=true`) to jsonl; `.ics` import with RRULE (daily/weekly/BYDAY/UNTIL/COUNT, EXDATE, all-day, TZID) expanded to the window; 500-event cap. Playwright (FakeDevice): "Sync weather" and "Import .ics" produce the right PUTs | Google sign-in uses the Google Identity Services token client with a user-supplied client ID; the access token stays in Harbor memory only. |
| 6E Games polish | `dock/ships/{snake,blackjack}.lua`, `dock/art/*` | Lint clean under the Phase 4 linter; scripted full games (`--seed`) reach the game-over goldens; saved state is restored mid-game | Regenerate `lua/builtin_ships.h`. |

Phase gate: `scripts/check.sh all`.

On-device, manual, by user:

- Leave the clock running 2 h; check drift and the minute refresh look.
- Check battery draw overnight in clock mode.

### Phase 7 — Connections + Pages

Group A: 7A. Group B (parallel): 7B, 7C, 7D, 7E.

| Task | Files | Test first | Acceptance |
|---|---|---|---|
| 7A Connections | `sys/secrets.*` (accounts), `apps/connections.cpp`, `net/ghdevice.*` | `test_secrets`: set/list/delete; 8-account and 512-byte limits; list never returns the token. `test_ghdevice` (fixtures): device-code request, QR + user-code screen golden, polling handles `authorization_pending`, `slow_down` (interval +5 s), `expired_token`, `access_denied`, success stores `acct.github` with host `api.github.com` | The GitHub client ID comes from the build flag `SHIPWRIGHT_GITHUB_CLIENT_ID`; if empty, the screen says "Add a token in Harbor". The screen lists accounts and removes them. |
| 7B Accounts in ships | edits `lua/api.cpp`, `dock/ships/github.lua` | `test_fetch_account`: the header is injected only when the URL host is in `hosts`, otherwise `"host not allowed"`; an http (non-TLS) URL with an account is refused; `ship.account`; `ship.link` pushes the Connections screen. `github.lua` lints clean with D011 fixtures (notifications + assigned issues) | The token never enters the Lua state (asserted by scanning the Lua heap in the test). |
| 7C Pages | `net/ntfy.*`, `apps/pages.cpp` | `test_pages` (fixtures): poll `GET {base}/{topic}/json?poll=1&since=<last id>`, parse NDJSON; a JSON body gives a page with up to 4 choices; a plain-text body gives a page with a single "OK"; inbox trimmed to 50; choosing an answer `POST`s `{"v":1,"re":id,"choice":..,"i":n}` to `{topic}-r` and marks it answered; the offline answer is queued and sent on the next poll; goldens `pages_inbox.png`, `pages_detail.png` | Optional "check every 15 min while awake" setting, default off. |
| 7D Harbor accounts/pages/wifi | `harbor/src/features/{accounts,pages,wifi}/...` | Playwright (FakeDevice): add a GitHub token (label, host preset), SECRET_SET, and it appears from SECRET_LIST without the token; custom connection form validates the host; "Set up Pages" generates a 128-bit topic, sends it, and shows the agent snippet; send Wi-Fi credentials | Tokens are held in Harbor only until sent, unless "remember" is ticked. |
| 7E Agent CLI | `drydock/page/shipwright-page`, `drydock/skill/reference/pages.md`, `drydock/tests/test_page_cli.py` | pytest with a local stub HTTP server: `shipwright-page ask "Deploy?" --choices yes,no --wait 600` posts the JSON page, waits on `{topic}-r`, prints the choice, exits 0; timeout gives exit 2; `send` does not wait | Config through `SHIPWRIGHT_PAGE_BASE` / `SHIPWRIGHT_PAGE_TOPIC`. |

Phase gate: `scripts/check.sh all`.

On-device, manual, by user:

- GitHub device-flow sign-in by scanning the QR.
- Run the GitHub ship.
- Send a page with `shipwright-page ask` from a terminal, answer it on the device, and confirm the CLI prints the answer.

### Phase 8 — Install and update tooling

8A starts during Phase 1; 8B–8D run here in parallel.

| Task | Files | Test first | Acceptance |
|---|---|---|---|
| 8A Installer | `tools/shipwright_flash.py`, `tools/ptable.py`, `tools/otadata.py`, `tools/tests/*` | pytest with a `FakeFlash` (16 MB bytearray + injectable runner replacing esptool, able to fail at a given offset): table parse + MD5; non-stock layout refused with zero writes; otadata seq 1 CRC bytes `9a 98 43 47`; next-seq selection for both banks and for corrupt/blank sectors; install writes only the inactive bank + one otadata sector; image without the marker refused; chunked backup resumes after a simulated failure at 0x818000 and the final sha256 matches; `revert` in both cases (stock still present / stock overwritten); power-loss simulation after each step leaves a bootable selection | Subcommands `check backup install revert status`; `--port`, `--baud`, `--yes`; every esptool call uses `--after no-reset`; "hold the power button 3 s" guidance when the port vanishes. |
| 8B On-device update | `apps/update.cpp`, `hal/esp32/ota_esp32.cpp`, `hal/host/ota_host.cpp`, `sys/bootcommit.*` | `test_update` (host ota): sha256 mismatch aborts before select; marker missing aborts; factory-bank warning shown when the other bank lacks the marker; boot-commit: 3 uncommitted boots + valid other bank gives `boot_other`; committed boot clears the counter; "Boot previous firmware" refuses when the other bank is invalid | Sources: `/update/shipwright.bin` and the Dock `firmware` entry. |
| 8C Docs | `docs/INSTALL.md`, `docs/RECOVERY.md`, `docs/ON-DEVICE-CHECKLIST.md` (all manual checks from every phase, in order), `README.md` | `scripts/check.sh` doc check: every command in INSTALL/RECOVERY exists in `shipwright_flash.py --help` | Written in our own words. |
| 8D Release | `scripts/release.sh` (build `x4`, copy the `.bin` + sha256, zip `sdcard/`, build Harbor `dist/`, rebuild the Dock catalog with the firmware entry) | `scripts/release.sh --dry-run` in the gate | Artifacts land in `dist/`. |

Final gate: `scripts/check.sh all` green + reviewer sign-off on the whole tree.

On-device, manual, by user: the full `docs/ON-DEVICE-CHECKLIST.md`, including backup, install, revert to stock, reinstall, an SD update, and "Boot previous firmware".

---

## 5. Risks and open questions (each default is the planner's call)

| # | Risk / question | Default (planner's call) |
|---|---|---|
| R1 | The custom fast waveform cannot be validated without the panel; a wrong LUT gives ghosting or long-term DC bias. | Ship with factory `FastSafe` as the default; `Fast` is enabled only after the user passes the on-device calibration screen. Timing-anomaly auto-fallback and forced periodic `Clean` are unit-tested. LUT parameters are NVS knobs, not constants. |
| R2 | The "1.7 s clean" relies on the temperature-override trick selecting a faster OTP waveform; the real duration is unknown until measured. | Implement as specified; if it measures slower or looks worse, `Clean` aliases to `Deep` through one constant. |
| R3 | RAM numbers are estimates; the Arduino prebuilt sdkconfig fixes TLS and BT buffer sizes. | Phase 1 on-device probe corrects `budget.h`. If ship-plus-HTTPS headroom is under 10 KB: first lower the Lua cap to 40 KB, then use pioarduino `custom_sdkconfig` (asymmetric/dynamic mbedTLS buffers). Do not port to raw IDF. |
| R4 | Web Bluetooth pairing with a passkey is inconsistent across OSes, and desktop Linux Chrome needs a flag. | Keep encrypted characteristics with a displayed passkey. If pairing proves unusable on the user's phone, fall back to an app-level session key derived from a 6-digit code typed into Harbor, replacing only the security setup in `ble_esp32.cpp` and `webbluetooth.ts`. |
| R5 | BLE throughput (roughly 20–50 KB/s) makes large EPUBs slow. | Accept; resume is built in; Harbor suggests Wi-Fi transfer or the SD card above 10 MB. |
| R6 | It is unknown whether the stock bootloader supports rollback, and whether it boots an IDF 5.x app (two other community firmwares do the same thing, so it is likely fine). | Do not depend on bootloader rollback; app-level boot-commit + USB recovery. First install keeps stock bootable in the other bank, so a non-booting image is a one-command revert. |
| R7 | The first on-device update overwrites the stock firmware bank. | Allowed, behind an explicit warning screen; the mandatory resumable 16 MB PC backup is the way back. Alternative if the user prefers: USB-only updates, which keep stock forever (delete `apps/update.cpp`). |
| R8 | Some units reportedly cannot stream a full 16 MB read over USB. | Chunked, retried, resumable backup at 1 MB granularity; `--baud 115200` hint. `--skip-backup` exists but requires typing a confirmation phrase. |
| R9 | Pages need a rendezvous server; messages are readable by the relay operator. | Use ntfy with a 128-bit random topic. Default base `https://ntfy.sh`, configurable to a self-hosted ntfy. Documented plainly. Add shared-key payload encryption if agents will send sensitive text. |
| R10 | GitHub's OAuth endpoints do not allow browser CORS, so Harbor cannot run the flow. | The device runs GitHub device flow itself over Wi-Fi with a user-registered OAuth app client ID (build flag). The always-available alternative is pasting a fine-grained personal access token into Harbor. |
| R11 | Google device flow does not offer calendar scopes. | Harbor signs in with Google Identity Services (the user's own Google Cloud client ID), fetches expanded events and pushes them. The device never holds a Google token. `.ics` file import is the no-account path. No on-device calendar fetching in v1. |
| R12 | Secrets are stored unencrypted in NVS (internal flash). | Accept for a personal device: they are not on the removable card and are never exposed to Lua or to BLE reads. Add NVS encryption only if the threat model changes. |
| R13 | Dock and Harbor hosting location is undecided. | Any static HTTPS host; default GitHub Pages of the user's repository. `DOCK_URL` is a build flag and an NVS setting. Placeholder `example.invalid` until the user names the host. |
| R14 | Font choice and licensing. | Literata (reader) and Inter (UI), both OFL, with licence files in `firmware/tools/fonts/`. Latin + Latin Extended-A only. |
| R15 | No hyphenation: justified text can show wide gaps at the largest size. | Accept in v1; justification is a toggle. Add a hyphenation dictionary only if the user finds it objectionable. |
| R16 | Ladder thresholds and the battery divider come from another project's measurements. | Defaults from the community SDK plus on-device recalibration (buttons) and a `board.h` constant (divider), verified in the Phase 1 manual checks. |
| R17 | The ladders cannot wake the device; only the power button can. | Wake by power button only (800 ms hold). Clock mode uses timer wakes. |
| R18 | TJpgDec has no progressive JPEG support; some EPUB covers are progressive. | Show a placeholder box with the title text. Revisit with a different decoder only if the user's library hits this often. |
| R19 | The linter and simulator use the host libc and allocator, so the measured Lua heap can differ slightly from the device. | Heap is measured at the `lua_Alloc` boundary (identical accounting on both); the 70 %/85 % rule gives margin. |
| R20 | PlatformIO native builds of the whole `src/` per test directory are slow. | Accept. If the gate exceeds about 10 minutes, merge test directories by area; do not add a second build system. |
| R21 | The X4 Pro is a different board; flashing it could soft-brick. | The installer refuses unless the chip is ESP32-C3, flash is 16 MB, and the partition table equals the stock X4 Classic layout. |
| R22 | The ship API omits a raw canvas and the trading-card widget. | Omitted on purpose; `ui.grid` and `ui.hand` cover Snake and Blackjack. Add a widget when a concrete ship needs it, with a bump to `@api 2`. |

### Critical Files for Implementation

- `/root/work/snailos-rea/shipwright/firmware/platformio.ini` — the three envs (`x4`, `native`, `sim`) that make every phase host-verifiable
- `/root/work/snailos-rea/shipwright/firmware/src/budget.h` — the single place for RAM and limit numbers (with the frozen `/root/work/snailos-rea/shipwright/firmware/src/hal/*.h` contracts beside it)
- `/root/work/snailos-rea/shipwright/firmware/src/display/ssd1677.cpp` — waveform modes and factory-fallback policy (with `/root/work/snailos-rea/shipwright/firmware/src/display/lut.cpp`)
- `/root/work/snailos-rea/shipwright/firmware/src/lua/api.cpp` — the `ship.*` API shared by device, simulator and linter
- `/root/work/snailos-rea/shipwright/firmware/src/sync/server.cpp` — Harbor sync protocol and its trust boundary (mirrored by `/root/work/snailos-rea/shipwright/harbor/src/proto/client.ts`, pinned by `/root/work/snailos-rea/shipwright/docs/protocol/vectors.json`)
- `/root/work/snailos-rea/shipwright/tools/shipwright_flash.py` — backup, inactive-bank install and revert

Reference inputs read for this plan:

- `/root/work/snailos-rea/shipwright/docs/reference/snailos-feature-and-app-model.md`
- `/root/.claude/projects/-root-work-snailos-rea/memory/xteink-x4-hardware.md`
- `/root/work/snailos-rea/snail-os-2.2.1-x3-x4/Snail OS X4/install.sh`
- `/root/work/snailos-rea/snail-os-2.2.1-x3-x4/Snail OS X4/tools/make_snail_ota_table.py`
- `/root/work/snailos-rea/snail-os-2.2.1-x3-x4/Snail OS X4/RECOVERY.md`
- `/tmp/claude-0/-root-work-snailos-rea/21c79e3b-64fd-42e3-b029-74ddc11e7d25/scratchpad/re2/strings_drom.txt`