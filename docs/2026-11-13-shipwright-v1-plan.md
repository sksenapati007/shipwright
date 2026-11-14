# Shipwright OS v1 — Design and Phased Implementation Plan (ESP32-S3 X4 Classic)

Date: 2026-11-13
Target path for this document: `/root/work/snailos-rea/shipwright/docs/2026-11-13-shipwright-v1-plan.md`
Monorepo root: `/root/work/snailos-rea/shipwright` (today contains only `docs/reference/`; not yet a git repo)
Supersedes: `/root/work/snailos-rea/shipwright/docs/reference/c3-draft-plan-superseded.md`

> **User decision 2026-11-13:** all planner's-call defaults in section 7 are accepted as written (incl. R7, R9, R10, R11, R12, R16).

## 0. Status of the facts in this plan

Nothing was built or run for this plan, and no device is attached. Every RAM, timing and size figure is an estimate until the Phase 1 on-device probe.

**Verified by reading local files**

- Pins, peripherals and controller detection: `/root/work/snailos-rea/third_party/freeink-sdk/docs/xteink-x4c-support.md`, the `XTEINK_X4_CLASSIC` profile in `libs/hardware/BoardConfig/include/BoardConfig.h` (line 2030), and `libs/hardware/XteinkDetect/src/XteinkDetect.cpp` (line 447).
- CrossPoint builds for this board with pioarduino `platform-espressif32` 55.03.311, `board = esp32-s3-devkitc1-n16r8`, `board_build.arduino.memory_type = dio_opi`, the **prebuilt** Arduino core (no `custom_sdkconfig`, because the rebuilt core omits TinyUSB), `-DFREEINK_DEVICE_X4CLASSIC=1 -DFREEINK_CAP_USB_MSC=1 -DBOARD_HAS_PSRAM -DUSE_BLOCK_DEVICE_INTERFACE=1`, `ARDUINO_USB_MODE=1`, `ARDUINO_USB_CDC_ON_BOOT=1`.
- CrossPoint's `partitions.csv` equals the device's actual table.
- Read-only parse of `/root/work/snailos-rea/backup/x4s3-backup-1.bin`:
- Partition table MD5 `b32dcdb83b1674af27768c92b1f88a62`; layout nvs 0x9000/0x5000, otadata 0xE000/0x2000, app0 0x10000/0x640000, app1 0x650000/0x640000, spiffs 0xC90000/0x360000, coredump 0xFF0000/0x10000.
- otadata sector 0: seq 5, state 2 (VALID), CRC bytes `cd 0f 21 c8`. Sector 1: seq 4, state 0xFFFFFFFF, CRC bytes `a8 68 9d 70`.
- app0: chip id 9 (ESP32-S3), app descriptor IDF v5.5.5 (arduino-lib-builder), contains the tag `CROSSPOINT-BOARD-V1:x4c;`.
- app1: chip id 5 (ESP32-C3), not bootable on this chip.
- Bootloader banner v5.5.4.
- NVS has no `hw_calib` namespace. It does contain Wi-Fi credentials from earlier firmware, so the backup is sensitive: never commit it and never print NVS contents.
- FreeInk SDK at commit `e637713a533ea7583ba73fa2052967c21cf0335d` ships, MIT-licensed: per-controller drivers (SSD1677 / UC8179 / UC8279-X4), CW2017 gauge with BATINFO upload, BM8563 RTC, native SDMMC block device with the GPIO6 power-cycle and retry, USB-MSC, deep-sleep helper, and three freestanding host-testable libraries: FreeInkUI, FreeInkBook (EPUB + TXT engine) and FreeInkFont.
- Build host: `python3` 3.12, `node` 26, `gcc/g++` present; `pio`, `esptool`, `cmake` absent.

**Inferred, unverified**

- Which panel controller the user's unit carries. With no `hw_calib` key, XteinkDetect's fallback is UC8279, and its comment says every field X4C seen without that key carried an UltraChip part. Recorded in the first on-device step.
- Whether the device bootloader has app rollback enabled. otadata state VALID on seq 5 is consistent with it; it is not proof. The design does not depend on it.
- sdkconfig facts of the prebuilt core (`CONFIG_APP_ROLLBACK_ENABLE`, `CONFIG_SPIRAM_USE_MALLOC`, `CONFIG_MBEDTLS_EXTERNAL_MEM_ALLOC`, BT controller present). Phase 0 task 0.4 reads them from the installed framework and records them.
- Manual download mode by holding the upper side key (GPIO0) during a hardware reset. FreeInk docs only say GPIO0 is a strap pin that must not be held during reset. They mention no reset pinhole at all. Both are marked UNVERIFIED in RECOVERY.md until the user confirms them.
- All display timings, sleep current, BLE throughput.

---

## 1. Intent, goals, non-goals, anti-goals, constraints

### 1.1 Intent

Shipwright is the user's own firmware for their own Xteink X4 Classic (ESP32-S3, FreeInk profile `XTEINK_X4_CLASSIC`). It is a fast, readable e-ink OS whose apps ("ships") are single Lua files that a coding agent can write, lint and screenshot on a PC with no hardware. A companion offline PWA (Harbor) syncs over Web Bluetooth. No Shipwright-operated server exists.

### 1.2 Goals (v1 = all of these)

| # | Goal |
|---|---|
| G1 | Display: runtime controller detection (SSD1677 / UC8179 / UC8279); four refresh tiers; each controller's OTP waveform by default; opt-in tuned fast tier within limits; automatic fallback on any anomaly; controller put to sleep between refreshes |
| G2 | Reader: EPUB + TXT, cover and inline JPEG/PNG, chapters, multiple bookmarks, saved progress, 4 text sizes, justification toggle |
| G3 | Plain-text web browser; every fetched page cached on SD |
| G4 | Wi-Fi scan/join/remember; LAN file-transfer page served by the device; USB Drive mode (SD card as USB mass storage) on explicit user action |
| G5 | Lua ship runtime (`ship.*` API) with hard memory/CPU limits; Dock catalog install over Wi-Fi or via Harbor |
| G6 | Clock (3 faces, BM8563 RTC), Calendar (month to day to event), Weather (6-day) |
| G7 | Snake and Blackjack shipped as ships |
| G8 | Connections (GitHub, calendar, generic token accounts); ships never see credentials; Harbor relays tokens over BLE |
| G9 | Pages: inbox of AI-agent messages answerable with buttons |
| G10 | Safe two-bank install: verified backup, write only the non-fallback bank, boot self-test before commit, one-command revert to CrossPoint |
| G11 | Harbor PWA: offline, installable, Web Bluetooth sync of books, ships, clock, weather, calendar, account tokens, pages config, Wi-Fi credentials |
| G12 | Drydock: Claude Code skill + host linter + 480x800 1-bit simulator, all built from the firmware sources |

### 1.3 Non-goals (v1)

- Phone notification mirroring.
- iOS Web Bluetooth (not in WebKit). Harbor degrades to an explanation panel plus the Wi-Fi transfer hint.
- Other boards (old C3 X4, X3, X4 Pro). The installer refuses them.
- Grayscale / anti-aliased rendering, touch, frontlight, IMU auto-rotate (the QMI8658 is left unpowered-by-software).
- A JavaScript-capable browser; forms beyond one search/URL box.
- Real-time games.
- Raw pixel canvas and trading-card widget in the ship API. Add when a real ship needs one.
- External B/W LUT upload on UC8179/UC8279. Those run OTP waveforms plus windowed partial refresh in v1.
- Firmware image signing. sha256 over TLS is enough for a personal device.
- Waking from deep sleep by keys other than power.

### 1.4 Anti-goals

- Copying SnailOS code, strings, API names or LUT bytes.
- Burning eFuses, replacing the bootloader, writing the partition table.
- A Shipwright cloud service.
- Re-implementing what the pinned FreeInk SDK already does (panel drivers, gauge, RTC, SDMMC, EPUB engine, UI components).
- A second implementation of the Lua API for the simulator. The simulator is the firmware compiled for the host.
- Speculative abstraction: no plugin system, no theming, no interface with one implementation except the frozen HAL (device + host).

### 1.5 Hard constraints

- ESP32-S3 dual-core 240 MHz, 512 KB internal SRAM, 8 MB octal PSRAM, 16 MB quad flash. USB-Serial/JTAG on GPIO19/20.
- Each app bank is 0x640000 (6,553,600 bytes). The existing partition table is used as-is.
- Panel 800x480 native, used as 480x800 portrait, 1 bit per pixel, 48,000 bytes per framebuffer. EPD SPI is write-only (no MISO); controller varies per unit.
- SD is native SDMMC 1-bit with an active-low power enable on GPIO6. It is not on the EPD bus.
- NVS is 20 KB and shared with CrossPoint and stock leftovers (about three of five pages used). Shipwright keeps only small items there.
- GPIO0 (upper side key) and GPIO3 (power key) are strapping pins.
- No device on the build machine. Every phase gate is host-verifiable; hardware checks are listed as "on-device, manual, by user" with macOS commands.
- The prebuilt Arduino core's sdkconfig cannot be changed (TinyUSB requirement).

### 1.6 RAM budget (provisional; one header, `firmware/src/budget.h`)

Placement rule: task stacks, ISR data, radio controllers and anything touched from an ISR stay in internal SRAM. Everything large and app-owned is allocated explicitly with `hal::power::psram_alloc()` (`heap_caps_malloc(MALLOC_CAP_SPIRAM)`). Nothing relies on the default-malloc threshold.

**Internal SRAM** (assumed about 300 KB of heap free after core start; corrected by the Phase 1 probe)

| Consumer | When | Budget | Enforcement |
|---|---|---|---|
| App task stack (Lua + FreeInkUI + layout recursion) | always | 32 KB | `SET_LOOP_TASK_STACK_SIZE(32*1024)` |
| System task stacks (timer, IPC x2, idle x2, event loop) | always | about 24 KB | prebuilt |
| Wi-Fi STA (driver, static RX buffers, lwIP core) | Wi-Fi up | about 60 KB | `sys/radio` refcount |
| BLE controller + NimBLE host task (host pools in PSRAM) | BLE up | about 47 KB (CrossPoint measured 46.5 KB on X4 Pro) | `sys/radio` refcount |
| TLS session | during HTTPS | about 40 KB if mbedTLS uses internal heap; near 0 if `CONFIG_MBEDTLS_EXTERNAL_MEM_ALLOC` (task 0.4 records which) | one HTTPS request at a time |
| TinyUSB MSC + DMA bounce | USB Drive mode only | about 20 KB | radios forced off in USB Drive |
| HTTP server (transfer page) | Transfer screen | about 12 KB | one client |
| SDMMC DMA bounce + SdFat caches | card mounted | about 8 KB | SDK |
| **Worst case: Wi-Fi + BLE + TLS + transfer** | | about 215 KB | **floor: 60 KB free internal, checked before starting a radio** |

**PSRAM** (8 MB)

| Consumer | When | Budget | Enforcement |
|---|---|---|---|
| Framebuffers: write + previous frame | always | 96 KB | `-DFREEINK_FB_PSRAM=1`, dual-buffer mode |
| UI display list + string arena | always | 40 KB | fixed arena |
| Lua heap, one ship at a time | ship running | 1,048,576 B hard cap | counting `lua_Alloc` |
| Ship fetch: response body + JSON document | during `ship.fetch` | 2 MB + 512 KB | size checks, freed before return |
| Reader: book arena / scratch arena / glyph cache / page-index arena | reader or browser open | 512 KB + 512 KB + 512 KB + 64 KB | fixed arenas, allocated on enter, freed on leave |
| Browser raw HTML buffer | page fetch | 1 MB | cap |
| NimBLE host pools | BLE up | about 22 KB | `nimble_psram.h` |
| Wi-Fi/lwIP dynamic buffers that the core places in PSRAM | Wi-Fi up | about 150 KB | prebuilt |
| Sync / transfer / update I/O buffers | transfers | 64 KB each | fixed |
| Dock catalog document | Dock screen | 1 MB | cap |
| **Worst simultaneous set** (ship + fetch + BLE + Wi-Fi; reader closed) | | about 4.0 MB | **floor: 1 MB PSRAM free, checked before a fetch** |

Fonts cost no RAM: the three reader TTFs are embedded in flash and read through the mapped pointer. Both floors are constants in `budget.h`; `Diagnostics` shows internal free/largest, PSRAM free/largest and NVS free entries.

### 1.7 Radios: concurrent

`sys/radio` keeps two independent reference counts, `wifi` and `ble`. Neither tears the other down; the S3 runs software coexistence. Policy:

- **BLE** advertises only while the Harbor screen is open. A setting "Keep Harbor link while awake" (default off) holds it across screens.
- **Wi-Fi** is held by the screen that needs it (Wi-Fi settings, Browser, Dock, Transfer, Weather refresh, Pages poll, ship fetch, NTP, GitHub device flow) and released on exit or after 60 s idle.
- **Reader** does not force radios off. It only releases its own holds.
- **USB Drive** forces both off (the card is detached from the firmware).
- A radio start is refused with "low memory" when internal free heap is under the 60 KB floor.

---

## 2. Architecture

### 2.1 Stack decisions

| Decision | Choice | Why |
|---|---|---|
| Framework | PlatformIO + pioarduino `platform-espressif32` release 55.03.311, Arduino, prebuilt core, exactly as CrossPoint's `x4c` env | The image running on the user's device today was built this way, so bootloader compatibility is known |
| FreeInk SDK | **Depend on it as a pinned library** (git submodule `firmware/vendor/freeink-sdk` at `e637713a`), unmodified | See 2.2 |
| Language | C++ (`-std=gnu++2a`, `-fno-exceptions`) on device; C++17-compatible subset in portable code | SDK requirement |
| BLE | h2zero NimBLE-Arduino 2.5.1, peripheral only, host pools in PSRAM through a force-included header (pattern from CrossPoint `scripts/s3_nimble_psram.h`, MIT) | Proven on the sibling board with the prebuilt core |
| TLS / HTTP | Arduino `HTTPClient` + `NetworkClientSecure` with the built-in CA bundle | Platform feature; PSRAM removes the reason CrossPoint used wolfSSL |
| File I/O | `hal::fs` (10 functions). Device: SDK `SDCardManager` (SdFat over the SDMMC block device). Host: stdio rooted at a directory | The proven SD path is SdFat, which has no VFS; a small HAL is less code than a VFS shim. The same block device feeds USB-MSC |
| EPUB / TXT / images | FreeInkBook (vendors expat, miniz, pngle, tjpgd, libunibreak, stb_truetype) | Complete, arena-bounded, host-tested |
| UI components / drawing | FreeInkUI (`DisplayTarget`, list, header, footer, dialogs, QWERTY keyboard) | Freestanding, host-tested |
| Fonts | Reader: NotoSerif Regular/Italic/Bold TTF (OFL) embedded and rasterised by FreeInkBook `TtfFont`. UI: Noto Sans bitmap headers generated once with FreeInkUI `tools/gen_font.py` and committed | Font files are already local in `third_party/crosspoint-reader/lib/EpdFont/builtinFonts/source/`; no download |
| Lua | Lua 5.4.x vendored, **stock `luaconf.h`** (64-bit integers, doubles) | No config fork; identical semantics on host; correct for Unix times and large API ids. Software doubles are acceptable for turn-based ships |
| JSON | ArduinoJson 7.4.2 with a PSRAM allocator; whole-document parse with a filter | With 8 MB PSRAM a streaming parser is unnecessary |
| QR | nayuki qrcodegen (C) vendored | portable |
| sha256 | one small public-domain C file vendored | needed identically on host and device |
| PNG output (host only) | own stored-block PNG writer, about 40 lines | deterministic goldens, no dependency |
| HTML to text | own tolerant tokenizer | expat cannot parse real-world HTML |
| Simulator / linter | the firmware compiled for PlatformIO `native` with `hal/host/*` | single source of truth |
| Harbor | Vite + TypeScript + Preact + `vite-plugin-pwa` + `idb-keyval`; vitest + Playwright | unchanged from the C3 draft |
| Host tools | Python 3; installer drives a pinned `esptool` 5.x | esptool is Python |

### 2.2 FreeInk SDK dependency (explicit decision)

**Shipwright depends on freeink-sdk as a library.** Used libraries:

| Scope | Libraries | Used from |
|---|---|---|
| Device only | BoardConfig, XteinkDetect, FreeInkDisplay (as `EInkDisplay`), InputManager, BatteryMonitor, Rtc, SDCardManager, UsbMassStorage, PowerManager | `firmware/src/hal/esp32/` only |
| Device + host | FreeInkUI, FreeInkBook, FreeInkFont | anywhere |

Justification:

- It removes the three riskiest pieces of work that cannot be tested without hardware: three panel-controller drivers with half-duplex VER detection, the CW2017 BATINFO upload, and the SDMMC mount sequence (GPIO6 pulse, whole-mount retry, sector-0 validation, DMA bounce).
- It is the code CrossPoint runs on this exact board.
- FreeInkBook replaces the entire hand-written ZIP/OPF/layout/image stack of the C3 draft.

Rules:

- The submodule is never edited. A needed change is a blocking finding for the reviewer and goes to the user.
- Code copied (not linked) from CrossPoint, each with a header comment and a `NOTICE` entry: the NimBLE-in-PSRAM include, the otadata slot-selection logic from `src/network/OtaBootSwitch.cpp`, `handoffUsbOtgToSerialJtag()` from `src/platform/UsbSerialJtagHandoff.cpp`, and the S3 deep-sleep rail-hold sequence from `lib/hal/HalPowerManager.cpp`.
- Not used: CrossPoint's `lib/Epub` (Arduino/SdFat-bound, not host-compilable), wolfSSL, SDK RecoveryBoot, SecureNet, JsonSax.

### 2.3 Repo layout

```
/root/work/snailos-rea/shipwright/
README.md  NOTICE  LICENSE  .gitignore  .gitmodules
scripts/  check.sh  safety_gate.sh  size_gate.py  sdkconfig_facts.py  release.sh
docs/
  2026-11-13-shipwright-v1-plan.md
  reference/                      (existing)
  BUILD-FACTS.md                  (generated by task 0.4)
  protocol/vectors.json           (BLE codec vectors, C++ and TS)
  protocol/otadata-vectors.json   (otadata vectors, C++ and Python)
  INSTALL.md  RECOVERY.md  ON-DEVICE-CHECKLIST.md
firmware/
  platformio.ini                  envs: x4c, native, sim
  partitions_x4c.csv              mirror of the device table; size limit only; never flashed
  vendor/freeink-sdk/             git submodule, pinned
  assets/fonts/                   NotoSerif-{Regular,Italic,Bold}.ttf + OFL.txt, NotoSans sources
  lib/  lua/  qrcodegen/  sha256/
  src/
    main.cpp  budget.h  board.h  version.h
    hal/      display.h input.h power.h clock.h fs.h kv.h net.h ble.h ota.h usb.h
    hal/esp32/*.cpp  nimble_psram.h      hal/host/*.cpp  hal/host/sim_main.cpp  hal/host/lint.cpp
    display/  policy.{h,cpp} lut_check.{h,cpp} limits.h dirty.{h,cpp}
    input/    keys.{h,cpp}
    gfx/      target.{h,cpp} sbm.{h,cpp} qr.cpp png_out.cpp(host) fonts/*.h
    ui/       dl.{h,cpp} dl_render.{h,cpp} screen.{h,cpp} widgets.{h,cpp}
    sys/      fsutil.{h,cpp} settings.{h,cpp} radio.{h,cpp} sleep.{h,cpp} timeutil.{h,cpp}
              secrets.{h,cpp} selftest.{h,cpp} bootcommit.{h,cpp} otadata.{h,cpp} imagecheck.{h,cpp} log.h
    reader/   book_io.{h,cpp} session.{h,cpp} pager.{h,cpp}
    text/     html2text.{h,cpp} entities.{h,cpp}
    lua/      vm.{h,cpp} api.{h,cpp} ship_screen.{h,cpp} ship_meta.{h,cpp} builtin_ships.h
    net/      http_util.{h,cpp} ntfy.{h,cpp} ghdevice.{h,cpp} openmeteo.{h,cpp} dock_client.{h,cpp}
    sync/     codec.{h,cpp} server.{h,cpp}
    apps/     home library reader browser wifi transfer usbdrive dock clock calendar weather
              connections pages harbor settings update diagnostics      (one .cpp each)
  test/       test_<name>/test_main.cpp   fixtures/   golden/*.png
drydock/      bin/drydock  skill/  page/shipwright-page  tests/
dock/         catalog.json  catalog.schema.json  build_catalog.py  ships/*.lua  art/*.sbm  tests/
harbor/       package.json vite.config.ts index.html public/  src/{proto,features,lib}/  tests/  e2e/
tools/        shipwright_flash.py  safe_write.py  preflight.py  ptable.py  otadata.py  requirements.txt  tests/
sdcard/       template card
```

`.gitignore` includes `backups/`, `*.bin` outside `dist/`, `.pio/`, `node_modules/`.

### 2.4 Firmware module map and runtime model

Dependencies point downward only.

```
apps/*
ui/ (display list, renderer, screens)     lua/ (vm, api, ship screen)
reader/   text/   net/   sync/
sys/ (fsutil, settings, radio, sleep, secrets, selftest, bootcommit, otadata, imagecheck)
display/ (policy, lut_check, dirty)   input/ (keys)   gfx/ (target, sbm, qr)
FreeInkUI / FreeInkBook / FreeInkFont          (freestanding SDK libraries)
hal/*.h  ----  hal/esp32/*.cpp (Arduino + SDK hardware libraries)  |  hal/host/*.cpp
```

Portability rule, enforced by grep in `scripts/check.sh`: `Arduino.h`, any ESP-IDF header, and the SDK hardware headers (`BoardConfig.h`, `EInkDisplay.h`, `FreeInkDisplay.h`, `InputManager.h`, `SDCardManager.h`, `BatteryMonitor.h`, `Rtc.h`, `UsbMassStorage.h`, `PowerManager.h`, `XteinkDetect.h`) may be included only under `firmware/src/hal/esp32/` and in `firmware/src/main.cpp`.

Runtime model:

- One app task (Arduino loop task, core 1, 32 KB stack). Radio and USB stacks run in their own system tasks.
- A screen is `struct Screen { void (*enter)(); void (*key)(Key, bool held); void (*tick)(); void (*draw)(); void (*leave)(); }` on a fixed stack of 6.
- Loop: poll keys, dispatch, drain the BLE receive queue into the sync server, if dirty then `draw()` and `display::policy::show(mode)`, then `hal::power::idle()`.
- Blocking operations (HTTP, chapter pagination) run inline after painting a "Working..." frame.
- BLE callbacks never touch the filesystem. They copy frames into a FreeRTOS queue that the loop drains, so all file access is single-threaded.
- The app task is subscribed to the task watchdog (30 s). A hang becomes a panic and a restart.

HAL contracts, frozen in Phase 0:

```cpp
// hal/display.h      framebuffer: 48,000 bytes, native 800x480, MSB first, 1 = white
namespace hal::display {
enum class Mode : uint8_t { Deep, Clean, FastSafe, Fast };
enum class Ctl  : uint8_t { Unknown, SSD1677, UC8179, UC8279 };
struct Info { Ctl ctl; uint8_t ver_id; bool probe_ok; };
bool begin(bool seamless);                   // GPIO1 rail, VER probe, driver select, init; false = fault
Info info();
uint8_t* fb();                               // write buffer
const uint8_t* prev();                       // last displayed frame
bool show(Mode m, uint32_t* busy_ms);        // blocking; false when the deadline fired or init failed
bool show_window(int x, int y, int w, int h, uint32_t* busy_ms);  // native coords, byte-aligned x/w
void sleep();                                // controller deep sleep, rails off; next show() re-inits seamlessly
bool apply_tuning(const uint8_t* blob, size_t n);   // only after display::lut_check accepted the blob
bool fault_latched();                        // previous boot ended in a display deadline
}
// hal/input.h
namespace hal::input { enum Bit : uint8_t { Back=1, Ok=2, Left=4, Right=8, Prev=16, Next=32, Power=64 };
uint8_t raw(); }                             // current pressed mask (active-low handled inside)
// hal/power.h
namespace hal::power {
struct Batt { bool ok; uint8_t pct; uint16_t mv; bool charging; };
Batt battery(); bool usb_host();             // USB host present (SOF seen)
void idle(uint32_t ms);                      // light sleep when no USB host and no radio, else delay
[[noreturn]] void deep_sleep();              // wake: power key only
int wake_reason(); void restart();
uint32_t heap_free(); uint32_t heap_largest(); uint32_t psram_free(); uint32_t psram_largest();
void* psram_alloc(size_t n); void psram_free_block(void* p); }
// hal/clock.h   (system clock seeded from the BM8563 at boot; set() writes both)
namespace hal::clock { int64_t now(); bool set(int64_t unix); bool rtc_ok(); uint32_t millis(); }
// hal/fs.h      (paths are card-absolute, e.g. "/books/a.epub")
namespace hal::fs { struct File;
bool mount(); bool mounted(); void unmount();
File* open(const char* path, const char* mode);          // "r" "w" "a" "r+"
size_t read(File*, void*, size_t); size_t write(File*, const void*, size_t);
bool seek(File*, uint32_t); uint32_t tell(File*); uint32_t size(File*); void close(File*);
bool exists(const char*); bool remove(const char*); bool rename(const char* from, const char* to);
bool mkdirs(const char*);
struct Ent { char name[256]; uint32_t size; bool dir; };
int list(const char* dir, bool (*cb)(void* ctx, const Ent&), void* ctx);
uint64_t free_bytes(); }
// hal/kv.h      (NVS on device, JSON file on host); set() returns false when NVS is full
namespace hal::kv { bool get(const char* ns, const char* key, char* out, size_t cap);
bool set(const char* ns, const char* key, const char* val); bool del(const char* ns, const char* key);
int keys(const char* ns, char out[][16], int max); int free_entries(); }
// hal/net.h
namespace hal::net { struct Ap { char ssid[33]; int8_t rssi; bool open; };
bool wifi_on(); void wifi_off(); int scan(Ap* out, int max);
bool join(const char* ssid, const char* psk, uint32_t timeout_ms); bool joined();
struct Req { const char* method; const char* url; const char* hdr[6]; const uint8_t* body; size_t body_len; };
using Sink = bool (*)(void* ctx, const uint8_t* p, size_t n);          // return false to abort
int http(const Req&, Sink, void* ctx, size_t max_bytes);               // HTTP status or <0 error
bool ntp(uint32_t timeout_ms); }
// hal/ble.h
namespace hal::ble { using Rx = void (*)(const uint8_t* p, size_t n);
bool start(const char* name, uint32_t passkey, Rx rx, void (*conn)(bool up));
bool send(const uint8_t* p, size_t n); int mtu(); void stop(); }
// hal/ota.h
namespace hal::ota { struct Bank { char label[8]; uint32_t offset, size; bool running; };
int banks(Bank out[2]);
bool read(const Bank&, uint32_t off, uint8_t* p, size_t n);
bool begin(const Bank& target); bool write(const uint8_t* p, size_t n); bool end();
bool otadata_read(uint8_t sectors[2][32]);
bool otadata_write(int sector, const uint8_t entry[32]);                // erase, write, read back, compare
bool mark_valid(); }
// hal/usb.h
namespace hal::usb { enum class Msc : uint8_t { Idle, Waiting, Connected, Ejected, Error };
bool msc_start(); Msc msc_state(); bool msc_host_suspended();
[[noreturn]] void msc_stop_and_restart(); }
```

Host implementations: `display` keeps two buffers in memory and records every call (mode, window, timing script); `input` reads a scripted key queue; `power` is scripted; `clock` is settable (`--time`); `fs` is stdio under `--sd <dir>`; `kv` is a JSON file with a configurable entry limit; `net` serves from `fixtures.json` (URL to `{status, file}`), unknown URL is "offline" unless `--live` (shells to `curl`); `ble` is a length-prefixed stdio pipe; `ota` is two files plus a 2-sector otadata file; `usb` is a state script.

### 2.5 Display design

Refresh tiers (`hal::display::Mode`) and their SDK mapping:

| Tier | SDK call | Waveform | Use |
|---|---|---|---|
| `Deep` | `displayBuffer(FULL_REFRESH)` | controller OTP full | "clear ghosting", first frame after install |
| `Clean` | `displayBuffer(HALF_REFRESH)` | OTP, forced-temperature fast full (SSD1677 temp 0x5A; UC parts per driver) | every N-th page (default 8), screen changes |
| `FastSafe` | `displayBuffer(FAST_REFRESH)` | OTP partial / DU, whole panel | default for page turns and lists |
| `Fast` | windowed partial `displayWindow()` over the dirty box when it is under 40 % of the panel, else as `FastSafe`. On SSD1677 only, optionally a tuned LUT via `setCustomLUT()` | OTP DU (all parts) or validated custom LUT (SSD1677) | keystroke-level updates, ships asking `"fast"` |

Mechanics:

- Dual framebuffer in PSRAM (the build does **not** define `EINK_DISPLAY_SINGLE_BUFFER_MODE`; `-DFREEINK_FB_PSRAM=1`). The host always holds the previous frame.
- Because the previous frame is host-held, the controller is put into deep sleep after `PANEL_IDLE_SLEEP_MS` (default 3000; 0 disables) without losing differential refresh: the next `show()` runs `begin()` + `skipInitialResync()` and sends OLD and NEW planes. This is the per-refresh controller sleep the double buffer enables. It is a knob in `board.h` because it needs on-device confirmation.
- `display/dirty.cpp` computes the changed bounding box between `fb()` and `prev()` (byte-aligned in native x). Pure, unit-tested.
- Orientation: FreeInkUI `DisplayTarget` in `Orientation::Portrait`. `board.h` has `UI_ORIENTATION` (Portrait / PortraitInverted) as the mounting knob.

`display/policy.cpp` (pure logic, tested against the recording host HAL):

- `Fast` requested while `disp.fast=0` is served as `FastSafe`.
- A `Clean` is forced after `disp.clean_every` consecutive fast refreshes (default 8, range 1–30).
- After each refresh the busy time is compared with `[expected/3, expected*3]` for that controller and tier (expected values are learned in Diagnostics and stored in NVS `sw_disp`). Out of range: disable tuning (`disp.fast=0`), log the reason, redraw in `FastSafe`.
- `show()` returning false (deadline): one retry after `sleep()` + `begin(false)` in `Deep`; a second failure enters "panel unresponsive": no refresh until the next key press, everything else keeps running.
- `fault_latched()` at boot: tuning disabled, counter `disp.faults` incremented; three consecutive latched faults enter "panel unresponsive" directly.

Bounded drive time (the SDK's UC BUSY wait has no timeout by design): `hal/esp32/display_esp32.cpp` arms a one-shot `esp_timer` before every SDK display call (`Deep` 15 s, others 8 s; constants in `board.h`) and disarms it after. On expiry the callback sets an `RTC_NOINIT` fault flag, drives the panel RST line (GPIO10) low so the controller stops driving, and calls `esp_restart()`.

Tuning (`Fast` beyond OTP) is off by default and enabled only by Settings > Display > "Calibrate fast ink":

- SSD1677: a 112-byte LUT blob built from `FastParams { frames, frame_rate }` with the stock voltage tail.
- UC8179 / UC8279: no blob in v1; the calibration screen only measures and stores expected timings and enables the windowed tier.
- Every blob passes `display/lut_check.cpp` before `apply_tuning()`. Limits are in section 4, S6.

### 2.6 Input, power, time

**Keys**

| Key | GPIO | UI meaning | Ship key |
|---|---|---|---|
| Prev (upper side) | 0 (strap) | previous page / up | `"up"` |
| Next (lower side) | 7 | next page / down | `"down"` |
| Left | 5 | left | `"left"` |
| Right | 2 | right | `"right"` |
| Ok (Confirm) | 8 | select | `"ok"` |
| Back | 9 | back | never delivered to ships |
| Power | 3 (strap) | short: sleep; in sleep: wake | never delivered |

- `hal::input::raw()` wraps SDK `InputManager` (pins come from the board profile). `input/keys.cpp` does debounce (10 ms sampling, 3 equal samples), `held=true` once after 600 ms, no auto-repeat, first-seen key wins on chords.
- GPIO0 is never part of a boot combo and never a deep-sleep wake source.
- Boot escape: holding **Back** while the device wakes or restarts makes `bootcommit` select the other bank if it holds a valid S3 image (returns to CrossPoint without a computer).

**Battery**: SDK `BatteryMonitor` (CW2017 at 0x63; charging from GPIO21). Below 3 % at wake: draw "battery flat" and sleep again. When the gauge does not answer, the status bar shows "?" instead of a percentage.

**Sleep**

- Idle timeout (setting 2/5/10/30 min) draws the sleep screen (book cover or clock face) in `Clean`, then `display::sleep()`, SD shutdown, and `hal::power::deep_sleep()`. Device side follows CrossPoint's S3 sequence: hold the GPIO1 latch, `PowerManager::powerDownRailsForSleep()`, `deepSleepUntilPowerButton()`.
- Never sleep in the first 30 s after boot. With a USB **host** present and the setting "Stay awake on USB" (default on), never auto-sleep, so the serial port stays reachable. A charger without data does not count.
- `hal::power::idle()` uses light sleep only when no USB host and no radio is active (light sleep drops USB-Serial-JTAG).
- Resume state `{screen id, arg}` is kept in `RTC_NOINIT` memory with a magic value.

**Time**

- BM8563 holds UTC. Boot seeds the system clock from it; Harbor TIME and NTP write both.
- Timezone `{offset_min, next_change_unix, next_offset_min}` lives in `/data/settings.json`. Harbor computes the next DST change; manual offset in Settings is the fallback.
- Drift knob: on every sync after 6 h or more, compute ppm error and store it (clamped to plus/minus 500 ppm) in settings; applied when reading. If `rtc_ok()` is false (oscillator stopped), the clock shows "--:--" until set.

**Clock mode**: the face is drawn, the panel controller sleeps, and the MCU light-sleeps until the next minute boundary or a key (`// ponytail: light sleep, about 1-2 mA; move to deep sleep + timer wake with a re-rendered previous frame if battery life in clock mode matters`). Each minute is a `Fast` refresh; `Clean` once per hour. With a USB host present it delays instead of sleeping.

### 2.7 Partitions (device table, unchanged)

| Name | Type | Offset | Size | Shipwright use |
|---|---|---|---|---|
| nvs | data/nvs | 0x009000 | 0x005000 | shared; namespaces `sw` (boot counters), `sw_disp` (display flags/timings), `sw_sec` (secrets) |
| otadata | data/ota | 0x00E000 | 0x002000 | bank selection |
| app0 | app/ota_0 | 0x010000 | 0x640000 | CrossPoint 2.0.0 today: the fallback |
| app1 | app/ota_1 | 0x650000 | 0x640000 | useless C3 image today: Shipwright goes here |
| spiffs | data/spiffs | 0xC90000 | 0x360000 | untouched |
| coredump | data/coredump | 0xFF0000 | 0x010000 | untouched |

`firmware/partitions_x4c.csv` mirrors this so `pio run` enforces the bank size. It is never flashed. The FreeInk doc lists a different layout (app1 at 0x7F0000); the installer therefore always reads the device's table and never assumes offsets.

NVS limits because of the shared 20 KB: at most 6 accounts of 384 bytes and 6 Wi-Fi networks; `WiFi.persistent(false)`; all other settings live on the SD card.

### 2.8 Install, boot, update, rollback

**otadata entry** (32 bytes): `seq u32le | 20 x 0xFF | state u32le | crc u32le`, `crc = crc32_le(0xFFFFFFFF, seq bytes)`. Bank index = `(seq - 1) % 2`. Test vectors from the real device: seq 1 gives `9a 98 43 47`, seq 4 gives `a8 68 9d 70`, seq 5 gives `cd 0f 21 c8`. An entry is live when the CRC matches and state is not INVALID (3) or ABORTED (4). The new entry goes into the sector that does not hold the current maximum.

**Host installer** `tools/shipwright_flash.py` (subprocess calls to `python -m esptool` / `python -m espefuse`; every write goes through `tools/safe_write.py`):

| Command | Behaviour |
|---|---|
| `check` | Read-only preflight (section 4, S3). Prints chip, flash, PSRAM, eFuse fields, partition table, live otadata, what each bank holds (chip id, board tag, version). Exit 1 on any mismatch |
| `backup [--verify-existing FILE]` | Without the flag: read all 16 MB twice in 1 MB chunks (3 retries, resumable), compare chunk hashes, write `backups/<mac>/flash-16mb.bin` + `.sha256` + `otadata-original.bin`. With the flag: one fresh full read, compare region by region with FILE; every region except `nvs` must match, otherwise make a new backup |
| `install IMAGE` | `check`; require a verified backup; choose the target bank; run the three-step write below |
| `revert` | Select the fallback bank if it still holds the backed-up image (hash compare), else rewrite it from the backup first |
| `select app0|app1` | Write otadata only, after validating that bank's image |
| `status` | As `check` without the refusal exit |

Target bank rule: the bank that already holds a Shipwright image, else the bank whose image cannot boot on this chip (chip id not 9, or invalid), else refuse unless `--replace-fallback` is typed out. On the user's device today that is app1.

Three-step write (also covers reinstalling over a running Shipwright without losing CrossPoint):

1. If the target is the live bank, first write otadata selecting the other bank (state VALID) and verify.
2. Write the image to the target bank in 1 MB pieces; read each back and compare sha256.
3. Write otadata selecting the target (state NEW for a Shipwright image, VALID for a restore) and verify by readback. Reset with `--after hard-reset`.

Power loss after any step leaves a bootable selection: before step 3 the fallback is selected; a torn otadata sector fails CRC and the other sector wins.

Image acceptance (host and device share the rules; C++ `sys/imagecheck`, Python via `esptool image-info` plus a marker scan): magic 0xE9, chip id 9, valid checksum and appended sha256, size within the bank, and exactly one `SHIPWRIGHT-BOARD-V1:x4c;` marker (kept in `version.h` with `__attribute__((used))`).

**Boot flow** (`main.cpp`):

1. `BoardConfig::holdPowerRails()` (GPIO1). Restore the USB PHY selection to Serial/JTAG (register-only; inside `hal/esp32/usb_esp32.cpp`). `Serial.begin`.
2. `bootcommit::on_boot()`: read `sw.boot_try`; if Back is held, or `boot_try >= 3`, and the other bank passes `imagecheck` (marker not required), write otadata for the other bank and restart. Otherwise increment `boot_try`.
3. `hal::display::begin()`, first refresh (`Deep` after an install, else seamless).
4. Self-test (`sys/selftest`): panel probe/init succeeded and the first refresh completed inside its deadline with no latched fault; RTC answers at 0x51; gauge answers at 0x63; no key line stuck low for 5 s (Back excluded while it is the escape key); internal heap and PSRAM above floors. SD presence is **not** required.
5. Pass: `hal::ota::mark_valid()` (`esp_ota_mark_app_valid_cancel_rollback()`), clear `boot_try`. The Arduino hook `verifyRollbackLater()` is overridden to return true so the core does not auto-confirm before step 4.
6. Fail: show the reason if the panel works, record it in NVS `sw.last_fail`, then select the other bank (if valid) and restart. If the bootloader supports rollback, simply restarting has the same effect.

This gives two independent safety nets: bootloader rollback when the bootloader supports it (the installer writes state NEW), and the app-level `boot_try` counter when it does not.

**On-device update** (Settings > Update; `/update/shipwright.bin` + `.sha256` on SD, or the Dock `firmware` entry): stream into the other bank through `hal::ota`, verify sha256 and `imagecheck`, then switch otadata. The other bank is the fallback firmware, so a confirm screen says: "This replaces the fallback firmware (CrossPoint). The PC backup and `revert` are the way back. Updating over USB keeps it." Bank writes use `esp_partition_*` directly with our own verification, and the switch uses the verified otadata writer, mirroring what CrossPoint does on this hardware (`// ponytail: bypasses esp_ota_end image verify like CrossPoint; switch to plain esp_ota_* if a device test shows it accepts our image`).

**Note for the user**: CrossPoint's own firmware update writes "the other bank", which is Shipwright. Updating CrossPoint from inside CrossPoint removes Shipwright until the next `install`.

### 2.9 SD card layout

```
/books/                      user EPUB/TXT (any subfolders)
/ships/*.lua                 ships;  /ships/art/*.sbm  ship art
/data/                       durable state (back this up)
settings.json              all settings incl. timezone, drift, dock url
books/<id8>/state.json     progress + bookmarks       (id8 = crc32 of "name|size", hex)
ships/<ship>/state.json    ship.save;  ships/<ship>/stash/<key>
calendar.jsonl  weather.json  place.json
pages/inbox.jsonl
browser/bookmarks.txt  browser/history.txt
/cache/                      safe to delete
books/<id8>/               FreeInkBook page caches (FIBP files named by pageCacheName)
web/<url-hash8>.txt .lnk   web/index.txt
dock/catalog.json
/update/                     shipwright.bin + .sha256 staging
/log.txt                     rolling 256 KB
```

- All writes go through `fsutil::write_atomic()` (write `.tmp`, remove old, rename; loaders fall back to `.tmp`).
- Downloads and BLE uploads land in `<name>.part` and are renamed after size and checksum pass.
- **`.sbm`**: `"SBM1"`, u16 width, u16 height, packed 1-bit rows MSB-first. Ship art, `drydock art` output.
- Positions (progress, bookmarks) are `{spine, char}`: FreeInkBook's layout-independent codepoint offset, so they survive text-size and justification changes.
- Web pages are cached as plain UTF-8 text with inline `[n]` link markers plus a `.lnk` file (one absolute URL per line). TXT books and web pages share the same pager through `ChapterLayout::layoutPlainText`.
- With no card: Home shows "Insert card"; Clock, Settings, Diagnostics, Harbor and Wi-Fi still work with defaults.

### 2.10 USB modes

| Mode | When | Notes |
|---|---|---|
| USB-Serial/JTAG (default) | always, after every reset | logs, esptool auto-reset into download mode |
| USB Drive (MSC) | only from Transfer > "USB drive" after a confirm screen | filesystem unmounted, radios off, card exported through SDK `UsbMassStorage`. The serial port is gone while this screen is open |

Leaving USB Drive: Back key, host eject, host suspended for 180 s, or the 30 s task watchdog. Exit always runs the Serial/JTAG handoff and restarts. Early boot restores the PHY selection unconditionally, so any reset (panic, watchdog, power key) returns to USB-Serial/JTAG. See section 4, S4.

---

## 3. Interface specs

### 3.1 The `ship.*` Lua API (api level 1)

A ship is one `.lua` file of 131,072 bytes or less in `/ships`. Header comment lines, in the first 10 lines:

```lua
-- @ship   Snake            (required, 20 chars or less)
-- @icon   snake            (optional: /ships/art/<icon>.sbm or a built-in glyph)
-- @api    1                (required)
-- @version 1.0.0           (optional)
-- @accounts github         (optional, comma list; shown before first launch)
```

Callbacks (all optional except `render`), fields of the global `ship`:

| Callback | When |
|---|---|
| `ship.launch()` | once after load. No fetch and no drawing here |
| `ship.press(key, held)` | key is `"up" "down" "left" "right" "ok"` (up/down are the side keys). BACK always exits: the OS calls `ship.dock()` and leaves |
| `ship.pulse()` | every `ship.every(ms)` interval |
| `ship.render(ui)` | builds the frame. Must be a pure function of ship state; may run at any time and may run twice |
| `ship.dock()` | on exit; last chance to `ship.save` |

Frame builder `ui` (flow layout, top to bottom, no coordinates; at most 256 entries and 32 KB of strings per frame):

| Call | Draws |
|---|---|
| `ui.heading(text)` | large title |
| `ui.para(text)` | wrapped body text |
| `ui.note(text)` | small text |
| `ui.item(label, {selected=bool, value=string, icon=string})` | list row |
| `ui.divider()` / `ui.space(px)` | rule / vertical gap (0–200) |
| `ui.picture(name)` | `/ships/art/<name>.sbm`, centred |
| `ui.qr(text)` | QR code (300 bytes or less) |
| `ui.align("left"|"center")` | alignment for following entries |
| `ui.grid{cols=,rows=,cells=,banner=}` | tile board up to 32x32. `cells` is a string of length cols*rows: space empty, `#` wall, `o` dot, `@` filled, `*` star, `0`–`9` digit |
| `ui.hand{cards={"AS","10H","??"}, label=}` | playing cards; `"??"` is face down |
| `ui.status(text)` / `ui.footer(text)` | top status line / bottom key hints |

Services:

| Call | Behaviour |
|---|---|
| `ship.save(tbl)` / `ship.restore()` | Persist one table (scalars, strings, nested tables; JSON, 16,384 bytes or less). `save` returns `false, err` on overflow |
| `ship.stash(key [, value])` | Per-ship SD key/value store: 16 keys, values 262,144 bytes or less, 2 MiB per ship; `nil` deletes |
| `ship.every(ms)` | Pulse interval; `0` off; clamped to 250..60000 |
| `ship.later(fn)` | Run `fn` once after the next frame is on the panel. The place for fetches |
| `ship.fetch(url, opts)` returns `status, data, err` | Blocking HTTPS/HTTP GET or POST. Illegal inside `launch` and `render` (raises) |
| `ship.account(name)` returns bool | Whether a connection exists. Ships never receive tokens |
| `ship.link(name)` | In `press`/`later` only: opens the OS Connections screen for that account |
| `ship.refresh("fast"|"clean")` | Waveform hint for the next paint |
| `ship.now()` / `ship.date([t])` | Unix seconds / `{year,month,day,hour,min,sec,wday}` local |
| `ship.log(...)` | Serial log on device; stdout in Drydock |
| `ship.exit()` | Leave the ship |

`ship.fetch` options:

- `method`, `body` (65,536 bytes or less).
- `pick = {"a","b.c"}`: keep only these dotted fields (applied as a JSON filter outside the Lua heap).
- `rows = "items"` plus `each = function(row) ... end`: call once per array element; returning `false` stops.
- `account = "github"`: the engine injects the auth header only if the URL is https and its host is on that account's host list.
- Response cap 2 MiB.
- Errors: `"offline"`, `"low memory"`, `"too large"`, `"not linked"`, `"host not allowed"`, `"bad json"`.

Sandbox: libraries base, `string`, `table`, `math`, `utf8`. Removed: `io os package debug coroutine dofile loadfile load require collectgarbage`. `print` is `ship.log`.

Limits (all in `budget.h`) and why they differ from the reference firmware's 48 KB class:

| Limit | Value | Justification |
|---|---|---|
| Lua heap | 1,048,576 B, in PSRAM | 8 MB PSRAM; the worst co-resident set (section 1.6) still leaves about 4 MB. Large enough for a parsed API response and a few hundred list rows; small enough that a runaway ship fails fast |
| VM instructions per callback | 2,000,000 (count hook; engine C calls not counted) | Target: worst callback under about 250 ms, below one panel refresh. Tuned from the on-device bench in Phase 4 |
| Source size | 131,072 B | one readable file; BLE upload under 10 s |
| Display list | 256 entries, 32 KB strings | a full-screen list plus headers at the smallest row height |
| Save / stash | 16 KB / 16 x 256 KB, 2 MiB per ship | SD-backed; bounded so a ship cannot fill the card |
| Fetch response / body | 2 MiB / 64 KB | fits PSRAM with the 1 MB floor |
| Launcher | 64 ships, scrolling | no slot limit needed |

A violation stops the ship with an error screen showing message and line.

Built-in ships `snake.lua` and `blackjack.lua` are embedded (`lua/builtin_ships.h`, generated from `dock/ships/`) and written to `/ships` on boot if absent.

### 3.2 Harbor sync: BLE GATT and framing

**GATT**

- Service `53484950-0001-4c1d-9e2a-575249474854`.
- `RX` `...-0002-...`: write and write-without-response (Harbor to device).
- `TX` `...-0003-...`: notify (device to Harbor).
- Both require an encrypted, authenticated link: LE Secure Connections, device IO capability DisplayOnly, random 6-digit passkey shown on the Harbor screen, bonding stored.
- Advertising only while the Harbor screen is open (or the keep-link setting is on), name `Shipwright-XXXX` (last 2 MAC bytes). One connection. MTU request 512; frames never exceed `mtu-3`.

**Frame** (one ATT value): `op:u8 | flags:u8 | rid:u16le | payload`.

- Flags: bit0 `MORE`, bit1 `RESP`, bit2 `ERR`.
- Control payloads are compact UTF-8 JSON; data payloads are raw bytes. Reassembled control messages are 4096 bytes or less.
- Error response: `RESP|ERR` with `{"code":"...","msg":"..."}`. Codes: `bad_path no_space too_large crc busy not_found bad_request unsupported`.

| op | Name | Dir | Request payload | Response |
|---|---|---|---|---|
| 0x01 | HELLO | H to D | `{"proto":1,"app":"harbor/1.0"}` | `{"proto":1,"fw":"1.0.0","board":"x4c","panel":"UC8279","id":"<mac>","name":..,"mtu":..,"batt":87,"charging":false,"time":unix,"free_kb":..,"window":65536}` |
| 0x02 | TIME | H to D | `{"unix":..,"off":60,"next":unix,"next_off":120}` | `{}` |
| 0x10 | LIST | H to D | `{"dir":"/books"}` | JSON lines `{"n":name,"s":size,"d":bool}` (multi-frame) |
| 0x11 | PUT_BEGIN | H to D | `{"path":..,"size":..,"crc":u32}` | `{"from":offset}` (resume point if a matching `.part` exists) |
| 0x12 | PUT_DATA | H to D | raw bytes (same rid) | none |
| 0x14 | PUT_ACK | D to H | `off:u32le`, every 32 KB and at end | — |
| 0x13 | PUT_END | H to D | `{}` | `{}` after size + CRC32 verify and rename; `crc` error otherwise |
| 0x15 | GET | H to D | `{"path":..,"from":0}` | stream of 0x16 GET_DATA frames, then 0x17 GET_END `{"size":..,"crc":..}` |
| 0x18 | DELETE | H to D | `{"path":..}` | `{}` |
| 0x20 | SECRET_SET | H to D | `{"name":..,"value":{...}}` | `{}` |
| 0x21 | SECRET_DEL | H to D | `{"name":..}` | `{}` |
| 0x22 | SECRET_LIST | H to D | `{}` | `[{"name":..,"label":..,"hosts":[..],"added":..}]` — never token values |

**Flow control**: Harbor may have at most `window` unacknowledged PUT bytes. The device paces GET notifications on NimBLE send backpressure.

**Trust boundary** (validated in `sync/server.cpp`, unit-tested):

- Paths absolute, 120 bytes or less, no `..`, no control characters, no `\`.
- Paths under `/books /ships /data /cache /update` only.
- Size must fit free space minus 4 MB.
- `.lua` uploads capped at 131,072 bytes.
- Secrets: name pattern `acct.<a-z0-9_>{1,12}`, `wifi.<0-5>`, `pages`; value 384 bytes or less; `hal::kv::set` failure maps to `no_space`.

**Everything except secrets is a file**:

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
                    optional per day: "sr":"06:58","ss":"17:21" (local sunrise / sunset, 24 h text; shown per clock.24h)
                    optional top level: "aq":{"us":42,"eu":25,"pm25":10.4,"pm10":18,"o3":62,"no2":14.2,"so2":3.1,"co":180,"at":unix}
                      (us/eu = AQI 0..999, clamped; others ug/m3; every field optional; "at" = when fetched, the device fetches
                      AQI at most once an hour; the Indian AQI is computed on the device from the pollutants)
                    older files without sr/ss/aq stay valid and show "-"
/data/calendar.jsonl line 1: {"v":1,"synced":unix,"source":"google|ics"}
                   then:   {"s":unix,"e":unix,"all":false,"t":"title","loc":"","d":"500 chars or less"}
                           sorted by s, window -7..+90 days, 2000 or fewer events, recurrences already expanded
/data/books/<id8>/state.json {"v":1,"path":"/books/x.epub","title":..,"spine":3,"char":10422,"pct":41,"updated":unix,
                            "marks":[{"spine":2,"char":120,"pct":20,"label":"...","at":unix}]}
/data/pages/inbox.jsonl      {"id":..,"ts":..,"from":..,"title":..,"body":..,"choices":[..],"answer":null|"..","answered":unix}
secret acct.<name>   {"label":"GitHub","hosts":["api.github.com"],"header":"Authorization","prefix":"Bearer ","token":"..","added":unix}
secret pages         {"base":"https://ntfy.sh","topic":"<32 hex>"}
secret wifi.<n>      {"ssid":"..","psk":".."}
```

`docs/protocol/vectors.json` holds encode/decode vectors (frames, multi-frame split at MTU 23/185/512, an error frame, PUT window behaviour). Both codecs are tested against it.

### 3.3 Dock catalog JSON schema

A static file at the configurable `DOCK_URL` (`/data/settings.json` key `dock_url`; default from a build flag). `dock/catalog.schema.json` is normative.

```json
{
"dock": 1,
"updated": "2026-11-13T00:00:00Z",
"base": "https://sksenapati007.github.io/shipwright/dock/",
"firmware": { "board": "x4c", "version": "1.0.0", "path": "fw/shipwright-x4c-1.0.0.bin",
              "size": 3200000, "sha256": "<64 hex>", "notes": "..." },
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

- `kind` is `ship | book | art`. `path` is relative to `base`; `url` is absolute and used instead for off-site files.
- Destinations: ships to `/ships`, assets to `/ships/art`, books to `/books` (64 MiB or less).
- The catalog file is 1 MiB or less and parsed whole in PSRAM. (The C3 "items must be the last key" rule is gone.)
- `firmware.board` must equal `x4c`; the device also runs `imagecheck` on the download.
- Installs are staged: download to `.part`, verify size + sha256, then rename. `api` greater than 1 is refused.
- `dock/build_catalog.py` regenerates sizes and hashes, validates against the schema, and runs `drydock lint` on every ship.

### 3.4 Drydock CLI and linter rules

`drydock/bin/drydock` runs the firmware `sim` binary (rebuilding when stale):

```
drydock shot  ship.lua [--keys "down,ok,wait:1000"] [-o out.png]
drydock run   ship.lua --keys "..." --out frames/ [--fixtures dir] [--time unix] [--seed n]
drydock lint  ship.lua [--json] [--seed n] [--frames 4000]
drydock art   in.(jpg|png) out.sbm [--width 480]
drydock os    --sd ./sdcard --keys "..." --out frames/      whole OS UI (snapshot tests)
drydock sync  --sd ./sdcard                                  sync server on stdio (Harbor contract tests)
```

Interactive SDL play mode is dropped (`shot`/`run` cover agent and human review).

Linter rules (errors exit 1; every fuzz failure prints the seed and key trail that reproduces it):

| Rule | Level | Check |
|---|---|---|
| D001 | error | Header: `@ship` (1–20 chars) and `@api 1`; file 131,072 bytes or less; valid UTF-8 |
| D002 | error | Compiles; defines `ship.render` |
| D003 | error | Source references a removed global (`io.`, `os.`, `require`, `load`, `dofile`, `collectgarbage`, `debug.`, `coroutine.`) |
| D010 | error | Key fuzz: 4,000 frames of seeded random keys interleaved with pulses when `ship.every` is active, `render` after each. No Lua error, no instruction-budget overrun, no display-list overflow |
| D011 | error | Same fuzz with every `@accounts` entry linked and `ship.fetch` served from canned fixtures (a 64 KB JSON document, HTTP 500, offline) |
| D020 | error | Peak Lua heap over 70 % of the 1 MiB cap unlinked, or over 85 % in the linked/fetch run |
| D021 | warn | Peak Lua heap over 262,144 bytes (unusual for a card app; likely a leak) |
| D022 | warn | Any callback used more than 50 % of the instruction budget |
| D030 | error | Saved-state invariants over 30,000 fuzz steps: after every `ship.save`, kill the VM, start a new one, `restore`, `launch`, `render`. Must not error; the display list must equal the one rendered just before the kill |
| D031 | error | `ship.save` payload over 16,384 bytes or not serialisable |
| D040 | error | `render` impurity: two consecutive `render` calls give different display lists, or `render` calls `save`/`stash`/`fetch`/`every` |
| D041 | error | `ship.fetch` or `ship.link` called from `launch` |
| D050 | warn | Pulse left on: 20 consecutive pulses produce identical frames |
| D051 | warn | An item label or heading is wider than the screen |
| D052 | warn | A referenced `ui.picture`/`@icon` art file is missing next to the ship |

---

## 4. Device safety (hard rules; any violation is a blocking review finding)

`scripts/safety_gate.sh` runs in every phase gate and has a self-test mode that plants one violation per rule in a temp tree and expects a failure.

**S1 — eFuses and security features are never touched.**
- No eFuse burn, no secure boot, no flash encryption, anywhere, ever.
- Gate: fails on `burn[-_ ]?(efuse|key|bit|block|custom)`, `write[-_]protect[-_]efuse`, `read[-_]protect[-_]efuse`, `esp_efuse_write`, `esp_efuse_batch_write`, `esp_efuse_set_`, `esp_flash_encryption_`, `esp_secure_boot`, `CONFIG_SECURE_`, `CONFIG_FLASH_ENCRYPTION` in `firmware/` (excluding `vendor/`), `tools/`, `scripts/`, `drydock/`, `harbor/`, and in `platformio.ini`. The same patterns are reported (not failed) for `firmware/vendor/` so the reviewer sees them.
- `espefuse` may appear only as `espefuse ... summary` inside `tools/preflight.py`.

**S2 — Bootloader and partition table are never written; one write path.**
- Never write 0x0000–0x7FFF. Never write 0x8000–0x8FFF. The device's table is used as-is.
- `tools/safe_write.py::safe_write(port, offset, data, table)` is the only function that invokes `write-flash`. It refuses unless the whole range lies inside the `otadata` partition or one of the two `ota_*` app partitions **as parsed from the table just read from the device**, and unconditionally refuses any offset below 0x9000. After writing it reads the range back and compares sha256.
- A table is "recognised dual-OTA" only if: MD5 line valid; exactly one `otadata` of size 0x2000; exactly two app partitions with subtypes ota_0 and ota_1; no factory or test app; no overlaps; everything inside 16 MB; both banks at least as large as the image. Anything else: refuse with zero writes.
- Gate: `write[-_]flash` appears only in `tools/safe_write.py`; `erase[-_]flash`, `erase[-_]region`, `merge[-_]bin`, `bootloader.bin`, `partitions.bin` appear nowhere in `tools/`, `scripts/`, `docs/*.md` command blocks.
- Firmware: `esp_partition_write`, `esp_partition_erase_range`, `esp_flash_write`, `esp_flash_erase`, `esp_ota_` appear only in `firmware/src/hal/esp32/ota_esp32.cpp`, which resolves targets through `esp_ota_get_next_update_partition` / the otadata partition lookup and asserts type and subtype before every write.
- The `x4c` env sets `upload_protocol = custom` with an `upload_command` that prints "upload disabled: use tools/shipwright_flash.py" and exits 1. Gate checks both lines exist and that no script or doc contains `-t upload`.

**S3 — Read-only preflight, then a verified backup, before any write.**
- `tools/preflight.py` (reads only) requires: chip ESP32-S3; flash size 16 MB; embedded PSRAM 8 MB; `get-security-info` shows secure boot and flash encryption off; `espefuse summary` fields `DIS_DOWNLOAD_MODE=0`, `DIS_USB_SERIAL_JTAG=0`, `DIS_USB_SERIAL_JTAG_DOWNLOAD_MODE=0`, `DIS_FORCE_DOWNLOAD=0`, `SECURE_BOOT_EN=0`, `SPI_BOOT_CRYPT_CNT=0`, `STRAP_JTAG_SEL=0`, `USB_PHY_SEL=0`. Any other value: refuse.
- Board identity: the live bank must contain a board tag `CROSSPOINT-BOARD-V1:x4c;` or `SHIPWRIGHT-BOARD-V1:x4c;`. A tag naming another board: refuse. No tag: refuse unless the user types `--i-confirm-board x4c`. The eFuse user-data string is printed for the record and not used for decisions.
- `install` and `revert` require a backup that is either a fresh double-read (two full reads, chunk hashes equal) or an existing file verified against a fresh read (all regions except `nvs` equal). There is no skip flag.

**S4 — USB recoverability.**
- Shipwright code never drives, reconfigures or reads GPIO19/GPIO20 and never selects a non-default USB PHY, with one exception: `firmware/src/hal/esp32/usb_esp32.cpp` (USB Drive). `board.h` contains `static_assert`s that no Shipwright pin constant is 19 or 20.
- GPIO18 is the EPD BUSY input on this board and is used as such (the C3 draft's ban on GPIO18 was a C3 fact and is removed).
- Gate: outside `usb_esp32.cpp`, fail on `GPIO_NUM_19`, `GPIO_NUM_20`, `USB_INT_PHY0`, `usb_serial_jtag_ll_`, `RTC_CNTL_USB_CONF`, `USB\.begin`, `tud_`, `tinyusb`, `USBMSC`, `UsbMassStorage`, `deinit_usb_hal`, and on `pinMode\(\s*(19|20)\b`, `digitalWrite\(\s*(19|20)\b`, `gpio_[a-z_]+\(\s*(19|20)\b`.
- USB Drive rules: entered only from its own screen after a confirm; the task watchdog stays armed; exit paths listed in 2.10 all end in `handoffUsbOtgToSerialJtag()` (verbatim CrossPoint function, whose only purpose is to restore USB-Serial/JTAG) followed by `esp_restart()`; the first statements of `setup()` clear the software PHY-select bits so every reset lands on USB-Serial/JTAG.
- Light sleep is never entered while a USB host is present.
- Recovery ladder, written into `docs/RECOVERY.md`:
1. Hold Back while waking: boots the other firmware.
2. `python3 tools/shipwright_flash.py --port /dev/cu.usbmodem1101 revert` (esptool auto-resets into download mode over USB-Serial/JTAG; works while any firmware is running or boot-looping).
3. If the port is absent because the device is asleep: press the power key, retry.
4. Manual download mode — **UNVERIFIED on this board**: hold the upper side key (GPIO0) while the chip takes a hardware reset, then run step 2. FreeInk documents GPIO0 as a strap pin but not this procedure, and documents no reset pinhole. The user confirms or strikes this step during the Phase 1 on-device session (non-destructive test: enter the mode, run `check`, reset).
5. Never hold the upper side key while the device restarts in normal use; if the screen stops responding after such a restart, the chip is in download mode: run `python3 tools/shipwright_flash.py --port ... status`, which resets it.

**S5 — Rollback with boot self-test.**
- First install writes only app1 (the bank with the non-bootable C3 image) and leaves CrossPoint in app0.
- New Shipwright selections are written with state NEW; the app confirms only after the self-test in 2.8 passes. Failure, three unconfirmed boots, or Back held at boot selects the other bank when it validates.
- Tests cover every branch with the host `ota` HAL, including a simulated power loss after each installer step.

**S6 — Display waveforms.**
- Default on every controller: the SDK's OTP-based sequences, unmodified.
- Tuning is opt-in, SSD1677 only, and must pass `display/lut_check` (limits in `display/limits.h`): blob length exactly 112; voltage tail no stronger than the stock values already used on this panel family (VGH byte at most 0x17, VSH1 at most 0x41, VSH2 at most 0xA8, VSL byte at most 0x32, VCOM equal to the stock 0x30); rows for unchanged pixels and VCOM all zero; total frames across groups (sum of phase lengths times repeats) at most 64; frame-rate bytes from the set the SDK tables use. Before coding, the implementer checks each limit against the SSD1677 datasheet and records the page reference in `limits.h`; if the datasheet is stricter, the stricter value wins.
- UC8179 / UC8279: no LUT or register tuning in v1. `apply_tuning` rejects any blob for these controllers.
- Bounded drive time: the deadline timer in 2.5. Fallback on timeout: tuning disabled, `FastSafe`. Rails: the controller is deep-slept when idle and before MCU sleep; RST is driven low on a deadline.
- Host tests reject each out-of-limit case and accept the stock table.

**S7 — otadata and mismatch refusal.**
- Every otadata write (host and device) is erase, write, read back, compare; on mismatch the previous live entry is still intact in the other sector and the operation reports failure.
- The installer refuses on chip, flash size, PSRAM, eFuse, board tag, partition layout or image-marker mismatch, with zero writes.

---

## 5. Phased implementation plan

### 5.0 Execution protocol (every phase)

- **Test first.** Each task names the test to write first: write it, watch it fail, implement.
- **File ownership.** A task owns the files it lists. Two tasks in one group never edit the same file. HAL headers are frozen in Phase 0; a change goes through the phase reviewer.
- **Parallel groups.** Tasks in the same group run concurrently (one sonnet agent per task, fanned out by directory); a later group starts when the earlier one is green.
- **Phase gate.** One reviewer agent (diff against this plan; section 4 rules; portability rule; `budget.h` usage; trust-boundary checks; every new or changed golden PNG opened and judged) and one tester agent (runs the commands, pastes outputs). Loop until the reviewer has no blocking findings and the tester is green.
- **Goldens** are PNG files in `firmware/test/golden/`. Tests byte-compare; mismatch writes `<name>.actual.png`; `UPDATE_GOLDEN=1` rewrites.
- **Deliberate shortcuts** carry `// ponytail: <ceiling>, <upgrade path>`.
- **Hardware steps** are never run by agents. They are collected in `docs/ON-DEVICE-CHECKLIST.md` for the user.

Standard commands, from `/root/work/snailos-rea/shipwright`:

```
pio run  -d firmware -e x4c                                   # device compile, bank size limit
python3 scripts/size_gate.py firmware/.pio/build/x4c/firmware.bin    # <= 5,767,168 bytes (bank minus 768 KB headroom)
pio test -d firmware -e native [-f test_<name>]               # unit + snapshot tests
pio run  -d firmware -e sim                                   # drydock binary
python3 -m pytest tools/tests dock/tests drydock/tests
npm --prefix harbor run typecheck && npm --prefix harbor test && npm --prefix harbor run e2e
scripts/safety_gate.sh && scripts/safety_gate.sh --self-test
scripts/check.sh [firmware|tools|drydock|dock|harbor|all]     # the above + portability grep
```

### Phase 0 — Foundations (one agent, sequential)

| Task | Files | Test first | Verify | Acceptance |
|---|---|---|---|---|
| 0.1 Toolchain | `README.md` (setup), `tools/requirements.txt` (esptool 5.x and pyserial, exact versions as resolved today), `requirements-dev.txt` (platformio, pytest, jsonschema, pillow) | — | `pio --version`; `python3 -m esptool version`; `python3 -m esptool --help` lists `read-flash write-flash flash-id chip-id get-security-info image-info`; `python3 -m espefuse --help` lists `summary` | Versions frozen with `==`. First `pio pkg install -d firmware -e x4c` downloads the platform (network, over 1 GB) |
| 0.2 Repo | `git init`; `.gitignore`; `LICENSE` (MIT); `NOTICE` (FreeInk SDK, OpenX4 lineage, CrossPoint excerpts, Lua, qrcodegen, sha256, Noto OFL); `.gitmodules` + `firmware/vendor/freeink-sdk` pinned to `e637713a533ea7583ba73fa2052967c21cf0335d` (clone from GitHub; if offline, from `/root/work/snailos-rea/third_party/freeink-sdk` and fix the URL later) | — | `git -C firmware/vendor/freeink-sdk rev-parse HEAD` | Submodule at the pinned commit, clean |
| 0.3 Scaffold | `firmware/platformio.ini`, `partitions_x4c.csv`, `src/main.cpp`, `src/board.h` (pin table with `static_assert`s, deadlines, `PANEL_IDLE_SLEEP_MS`, `UI_ORIENTATION`), `src/budget.h` (every number from 1.6 and 3.1), `src/version.h` (board marker), all `src/hal/*.h` exactly as in 2.4, stub `hal/esp32/*.cpp`, `hal/esp32/nimble_psram.h`, working `hal/host/*.cpp`, `hal/host/sim_main.cpp` | `test_smoke`: `budget.h` constants; `board.h` pin table has no 19/20 and BUSY is 18; host `kv` and `fs` round-trip; host `ota` otadata read/write | `pio run -d firmware -e x4c`; `pio test -d firmware -e native -f test_smoke`; `pio run -d firmware -e sim` | Env `x4c`: platform URL 55.03.311, `board = esp32-s3-devkitc1-n16r8`, `board_build.mcu = esp32s3`, `board_build.arduino.memory_type = dio_opi`, `flash_mode = dio`, 16 MB, `board_upload.maximum_size = 6553600`, upload disabled (S2), flags `-DARDUINO_USB_MODE=1 -DARDUINO_USB_CDC_ON_BOOT=1 -DBOARD_HAS_PSRAM -DFREEINK_DEVICE_X4CLASSIC=1 -DFREEINK_CAP_USB_MSC=1 -DUSE_BLOCK_DEVICE_INTERFACE=1 -DFREEINK_FB_PSRAM=1 -DUSE_UTF8_LONG_NAMES=1 -DDISABLE_FS_H_WARNING=1 -DDESTRUCTOR_CLOSES_FILE=1 -std=gnu++2a -fno-exceptions -include src/hal/esp32/nimble_psram.h`, no `EINK_DISPLAY_SINGLE_BUFFER_MODE`; `lib_deps` = `symlink://vendor/freeink-sdk/libs/...` for the libraries in 2.2, `greiman/SdFat @ 2.3.1`, `h2zero/NimBLE-Arduino@2.5.1`, `bblanchon/ArduinoJson @ 7.4.2`; `build_src_filter = +<*> -<hal/host/>`. Env `native`: `platform = native`, `test_build_src = yes`, only FreeInkUI/FreeInkBook/FreeInkFont + local libs, filter `-<hal/esp32/> -<main.cpp> -<hal/host/sim_main.cpp>`. Env `sim`: native + `sim_main.cpp`. All three build |
| 0.4 Gates and facts | `scripts/check.sh`, `scripts/safety_gate.sh`, `scripts/size_gate.py`, `scripts/sdkconfig_facts.py`, `docs/BUILD-FACTS.md` | `scripts/safety_gate.sh --self-test` (one planted violation per rule S1/S2/S4 must fail); `size_gate.py --self-test` | `scripts/check.sh firmware` | `BUILD-FACTS.md` records, from the installed framework's esp32s3 `dio_opi` `sdkconfig.h` and the built image: `CONFIG_APP_ROLLBACK_ENABLE`, `CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE`, `CONFIG_SPIRAM_USE_MALLOC`, `CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL`, `CONFIG_MBEDTLS_EXTERNAL_MEM_ALLOC`, `CONFIG_BT_ENABLED`, BT controller mode, TinyUSB MSC enabled, whether `verifyRollbackLater` is a weak symbol in the core, and the app descriptor IDF version (expected v5.5.5, same as the CrossPoint image on the device). A missing rollback config is recorded and makes R6's app-level path the only one; it is not a failure |
| 0.5 Vendored code and fonts | `firmware/lib/{lua,qrcodegen,sha256}/` with `library.json`; `firmware/assets/fonts/*` copied from `third_party/crosspoint-reader/lib/EpdFont/builtinFonts/source/{NotoSerif,NotoSans}/` with `OFL.txt`; `firmware/src/gfx/fonts/*.h` generated with FreeInkUI `tools/gen_font.py` (Noto Sans 14, 20 regular, 20 bold, range U+0020–U+017F; clock digits 120 px, digits and colon) | `test_vendor`: Lua runs `return 1+1`; sha256("abc"); qrcodegen "hi"; FreeInkUI draws a header into a 48,000-byte buffer; FreeInkBook opens a 2-chapter fixture EPUB (built by `test/fixtures/make_fixtures.py` with stdlib `zipfile`, outputs committed) and paginates chapter 1 with the embedded NotoSerif | `pio test -d firmware -e native -f test_vendor`; `pio run -d firmware -e x4c` | Proves the three freestanding SDK libraries and the fonts work in the native env and link for the device. Generated headers are committed; the build needs no Python |

Phase gate: `scripts/check.sh firmware`.

### Phase 1 — Installer and board bring-up (first flash)

The installer comes first so the earliest on-device session can be read-only, and the first image flashed is a small bring-up build.

Group A (parallel): 1A, 1B, 1C, 1D, 1E. Group B: 1F, 1G.

| Task | Files | Test first | Verify | Acceptance |
|---|---|---|---|---|
| 1A Installer | `tools/shipwright_flash.py`, `safe_write.py`, `preflight.py`, `ptable.py`, `otadata.py`, `tools/tests/*`, `docs/protocol/otadata-vectors.json` | pytest with `FakeFlash` (16 MB bytearray + injectable runner replacing esptool/espefuse, able to fail at a given offset), seeded from a synthetic image with the real table bytes: table parse + MD5; each non-recognised layout (factory app present, one bank, overlap, bad MD5, FreeInk-doc layout accepted as recognised) ; `safe_write` refuses offsets below 0x9000, the table, nvs, spiffs, ranges crossing a partition end; otadata vectors (seq 1/4/5 CRC bytes); next-seq and sector choice from the real device state (expect seq 6 in sector 1); each preflight refusal (wrong chip, 8 MB flash, no PSRAM, each eFuse field non-zero, foreign board tag, no tag without the confirm phrase); backup double-read mismatch detected; resume after a failure at 0x818000; `--verify-existing` passes with a changed nvs and fails with a changed bank; target-bank rule in all three cases; three-step write order; power-loss simulation after every step leaves a live selection; image without the marker, wrong chip id, or oversized refused; `revert` in both cases | `python3 -m pytest tools/tests`; `scripts/safety_gate.sh` | Subcommands `check backup install revert select status`; `--port`, `--baud`; no flag skips backup or preflight |
| 1B HAL esp32: board | `hal/esp32/display_esp32.cpp` (rail, `applyXteinkDisplayController()`, `EInkDisplay`, tier mapping, deadline timer, fault flag, sleep/seamless re-begin), `input_esp32.cpp`, `power_esp32.cpp`, `clock_esp32.cpp`, `kv_esp32.cpp`, `fs_esp32.cpp` (SDCardManager), `ota_esp32.cpp` | — (device glue; logic lives in 1C/1D/1E) | `pio run -d firmware -e x4c`; `scripts/safety_gate.sh` | Thin wrappers only; every SDK call sits behind the frozen headers; reviewer compares the init order with CrossPoint `src/main.cpp` `setup()`/`setupDisplayAndFonts()` |
| 1C Display policy | `display/policy.*`, `display/lut_check.*`, `display/limits.h`, `display/dirty.*`, `hal/host/display_host.cpp` | `test_display`: tier downgrade when `disp.fast=0`; forced Clean after `clean_every`; busy-time window triggers tuning-off; deadline path (retry once, then unresponsive, key press retries); latched-fault boot path and the 3-fault rule; dirty box of two frames (none, one pixel, full, byte alignment); window used under 40 % else full; `lut_check` accepts the stock table and rejects wrong length, each voltage byte over limit, non-zero unchanged rows, 65 frames, any blob for UC controllers | `pio test -d firmware -e native -f test_display` | All of 2.5 and S6 covered by tests |
| 1D Boot safety | `sys/otadata.*`, `sys/imagecheck.*`, `sys/bootcommit.*`, `sys/selftest.*`, `hal/host/ota_host.cpp` | `test_boot`: C++ otadata against `otadata-vectors.json`; `imagecheck` on fixture images (good; bad magic; chip id 5; bad checksum; bad appended hash; no marker when required; two markers); `on_boot` decision table (Back held, try counts 0–3, other bank valid/invalid); self-test verdict table (each failing probe; SD absent passes); pass calls `mark_valid` and clears the counter; fail selects the other bank; otadata write readback mismatch reported | `pio test -d firmware -e native -f test_boot` | Pure logic; shares vectors with 1A |
| 1E Keys | `input/keys.*`, `hal/host/input_host.cpp` | `test_keys`: bounce under 30 ms ignored; hold at 600 ms gives `held=true` once; chord gives first-seen key; Power short press vs wake hold | `pio test -d firmware -e native -f test_keys` | No HAL dependency |
| 1F Bring-up shell | `main.cpp` (boot flow 2.8), `gfx/target.*`, `gfx/png_out.cpp`, `apps/diagnostics.cpp` | `test_bringup` through the sim: boot gives golden `diag.png` (controller name and VER id, battery, RTC time, SD state, heap internal/PSRAM free and largest, NVS free entries, firmware version, running bank); key tester highlights each scripted key; "time refresh tiers" runs each tier and lists busy ms; simulated self-test failure shows the reason screen and requests the other bank | `pio test -d firmware -e native -f test_bringup`; `pio run -d firmware -e x4c`; `size_gate.py` | Image boots straight into Diagnostics; serial log prints one line per self-test probe |
| 1G Docs v0 | `docs/INSTALL.md`, `docs/RECOVERY.md`, `docs/ON-DEVICE-CHECKLIST.md` | `scripts/check.sh` doc check: every installer subcommand in the docs exists in `--help` | `scripts/check.sh tools` | RECOVERY.md contains the S4 ladder with the UNVERIFIED labels |

Phase gate: `scripts/check.sh firmware tools`.

On-device, manual, by user (macOS; copy `tools/` and `dist/shipwright-x4c-bringup.bin` to the Mac):

```
python3 -m pip install -r tools/requirements.txt
python3 -m serial.tools.miniterm /dev/cu.usbmodem1101 115200     # 1. reboot CrossPoint, note the "[XTDET] X4C:" line (controller id)
python3 tools/shipwright_flash.py --port /dev/cu.usbmodem1101 check
python3 tools/shipwright_flash.py --port /dev/cu.usbmodem1101 backup --verify-existing ~/x4s3-backup-1.bin
python3 tools/shipwright_flash.py --port /dev/cu.usbmodem1101 install shipwright-x4c-bringup.bin
python3 tools/shipwright_flash.py --port /dev/cu.usbmodem1101 status
python3 tools/shipwright_flash.py --port /dev/cu.usbmodem1101 revert    # then install again
```

Record and send back: controller and VER id; all seven keys register; battery percent and charging flag plausible; RTC time holds across a sleep; SD mounts; heap, PSRAM and NVS numbers; busy ms for each tier; whether a fast refresh after the 3 s controller sleep shows a full flash or ghosting (if so set `PANEL_IDLE_SLEEP_MS=0`); whether the screen is upright (`UI_ORIENTATION`); Back-held boot returns to CrossPoint; the non-destructive manual download-mode test from S4 step 4; whether the serial log shows the bootloader moving the new entry from NEW to pending (rollback support). `budget.h`, `board.h` and RECOVERY.md are corrected from these.

### Phase 2 — Core OS

Group A (parallel): 2A, 2B, 2C, 2D. Group B (parallel): 2E, 2F.

| Task | Files | Test first | Verify | Acceptance |
|---|---|---|---|---|
| 2A gfx | `gfx/sbm.*`, `gfx/qr.cpp`, additions to `gfx/target.*` | `test_gfx`: portrait (x,y) to native bit mapping at the 4 corners for both orientations; sbm round-trip and oversize rejection; goldens `gfx_text_sizes.png`, `gfx_qr.png` | `pio test -d firmware -e native -f test_gfx` | Text goes through FreeInkUI; no own font code |
| 2B UI kit | `ui/dl.*`, `ui/dl_render.*`, `ui/widgets.*` (grid, hand, status/footer, thin wrappers over FreeInkUI list/dialog/QWERTY keyboard), `ui/screen.*` | `test_ui`: display-list overflow at entry 257 and at 32 KB strings returns false; wrapped paragraph line count; selected item scrolls into view; screen stack push/pop calls `leave`/`enter`; keyboard navigation yields the typed string; goldens `ui_list.png`, `ui_keyboard.png`, `ui_dialog.png`, `ui_grid.png`, `ui_hand.png` | `pio test -d firmware -e native -f test_ui` | The display list is the single rendering path for C++ screens and ships |
| 2C sys storage | `sys/fsutil.*`, `sys/settings.*`, `sys/log.h`, `hal/host/fs_host.cpp` | `test_fs`: `write_atomic` leaves no `.tmp`; loader falls back to `.tmp`; `path_ok()` rejects `..`, `\`, control characters, over 120 bytes, roots outside the allowed set; jsonl append and trim-to-N; `id8()` stable; settings defaults with no card, persistence, unknown keys preserved | `pio test -d firmware -e native -f test_fs` | `path_ok` is the single validator reused by sync, transfer and Dock |
| 2D time and sleep | `sys/timeutil.*`, `sys/sleep.*`, `hal/host/{power,clock}_host.cpp` | `test_sys`: tz offset before/after `next_change`; drift ppm clamp and application; idle-timeout decision incl. the 30 s boot guard and USB-host guard; battery-flat path; `rtc_ok=false` shows unset time; resume-state magic check | `pio test -d firmware -e native -f test_sys` | Device side compiles with the CrossPoint-derived sleep sequence |
| 2E Shell | `apps/home.cpp`, `apps/settings.cpp`, extend `apps/diagnostics.cpp` (fast-ink calibration, learned timings), `main.cpp` loop | `test_shell` via `drydock os` code path: boot gives `home.png`; navigation to Settings golden; idle timeout draws the sleep screen and calls deep sleep; missing card gives `home_nocard.png`; calibration "Sharp? no" keeps `disp.fast=0` | `pio test -d firmware -e native -f test_shell`; `pio run -d firmware -e x4c` | Home lists built-in apps; ships appear in Phase 4 |
| 2F USB Drive | `hal/esp32/usb_esp32.cpp`, `hal/host/usb_host.cpp`, `apps/usbdrive.cpp`, `apps/transfer.cpp` (menu shell only) | `test_usbdrive` (scripted host HAL): confirm screen required; radios released and fs unmounted before `msc_start`; Back, eject, 180 s suspend and error each call `msc_stop_and_restart`; start failure remounts and shows an error | `pio test -d firmware -e native -f test_usbdrive`; `pio run -d firmware -e x4c`; `scripts/safety_gate.sh` | The only file matching the S4 patterns is `usb_esp32.cpp`; it contains the early-boot PHY restore and the verbatim handoff with attribution |

Phase gate: `scripts/check.sh firmware`.

On-device, manual, by user: install; Home appears; sleep and wake by power; sleep screen; run fast-ink calibration and record timings; USB Drive: the card mounts in Finder, copy a file both ways, eject, the device restarts and `/dev/cu.usbmodem1101` returns without replugging (if it does not, note it); pull the cable mid-mode and confirm the auto-exit.

### Phase 3 — Reader

Group A (parallel): 3A, 3B. Group B (parallel): 3C, 3D.

| Task | Files | Test first | Verify | Acceptance |
|---|---|---|---|---|
| 3A Book session | `reader/book_io.*` (FreeInkBook `BookSource` / `CacheStorage` over `hal::fs`), `reader/session.*` (arenas from `budget.h`, open, fonts, `LayoutParams` from settings, paginate-on-demand into `/cache/books/<id8>/`, `{spine,char}` to page and back, percent) | `test_session` with fixture EPUBs from `make_fixtures.py` (EPUB3 nav, EPUB2 NCX only, inline PNG + baseline JPEG, a 300 KB chapter, a broken ZIP, an encrypted container): metadata and TOC; page count deterministic; position survives each of the 4 sizes and the justify toggle (same sentence on the page); cache reused on reopen and rebuilt when stale; arena exhaustion returns a clean error; broken and encrypted books give "cannot open" not a crash; TXT file via `layoutPlainText` | `pio test -d firmware -e native -f test_session` | Arenas allocated on open, freed on close (checked with a counting PSRAM stub) |
| 3B Pager view | `reader/pager.*` (render a page into the target, progress footer, chapter title) | `test_pager`: goldens `page_justified.png`, `page_ragged.png`, `page_image.png`, `page_txt.png` at all 4 sizes | `pio test -d firmware -e native -f test_pager` | Reused by the browser in Phase 5 |
| 3C Library | `apps/library.cpp` | `test_library`: scans `/books` recursively (EPUB, TXT), sorted, recent first from `state.json`, 500-book card lists without loading metadata for off-screen rows; golden `library.png` | `pio test -d firmware -e native -f test_library` | — |
| 3D Reader app | `apps/reader.cpp` | `test_reader` (os sim + fixture card): open gives cover then page 1 golden; next/prev across a chapter boundary; menu to chapters jumps; add 2 bookmarks, list, jump, delete; size and justify changes keep position; kill and relaunch resumes at `{spine,char}`; `Clean` every `clean_every` pages (recorded display calls); progress written with `write_atomic` on every page turn | `pio test -d firmware -e native -f test_reader`; `pio run -d firmware -e x4c` | Keys: Next/Right next page, Prev/Left previous, Ok menu, Back library |

Phase gate: `scripts/check.sh firmware`.

On-device, manual, by user: open 3 real EPUBs (one image-heavy, one over 5 MB) and a TXT; time first-open pagination and page turns; judge ghosting at the default `clean_every`.

### Phase 4 — Lua runtime and Drydock

Order: 4A, then 4B, then group (4C, 4D, 4F in parallel), then 4E.

| Task | Files | Test first | Verify | Acceptance |
|---|---|---|---|---|
| 4A VM | `lua/vm.*` | `test_vm`: allocator cap gives Lua "not enough memory" and the host survives; `while true do end` stopped at the instruction budget; removed globals are nil; `print` routed; ship loaded through a streaming `lua_load` reader; peak-heap counter exact; allocations go through `hal::power::psram_alloc` (counting stub) | `pio test -d firmware -e native -f test_vm` | Stock `luaconf.h`, no edits to vendored Lua |
| 4B API | `lua/api.*`, `lua/ship_screen.*` | `test_shipapi`: each `ui.*` call appends the expected entry; entry 257 raises; save/restore nested tables, over 16 KB returns `false, err`; stash key count, value size and quota; `every` clamps; `later` runs after paint; fetch from `launch`/`render` raises; `ship.date` matches tz; callback error gives golden `ship_error.png`; Back calls `dock` then pops; side keys arrive as up/down | `pio test -d firmware -e native -f test_shipapi` | `ship.fetch` bound against `hal::net` with plain JSON only; `pick`/`rows`/`account` come in 5E/8B |
| 4C Drydock CLI | `hal/host/sim_main.cpp` (subcommands), `drydock/bin/drydock`, `drydock/tests/test_cli.py` | pytest: `shot` writes a 480x800 1-bit PNG; `run --keys` writes N frames; `--seed`/`--time` give byte-identical output across runs; `art` converts a JPEG to a valid sbm; a bad ship exits 1 with file:line | `python3 -m pytest drydock/tests/test_cli.py` | — |
| 4D Linter | `hal/host/lint.cpp`, `drydock/tests/lint_cases/*.lua`, `drydock/tests/test_lint.py` | one failing fixture ship per rule D001–D052 plus a clean ship; assert rule id, exit code, `--json` shape, and that the printed seed + key trail reproduce the failure with `drydock run` | `python3 -m pytest drydock/tests/test_lint.py` | A clean ship lints in under 30 s |
| 4F Launcher | `lua/ship_meta.*`, edits to `apps/home.cpp` | `test_shipmeta`: header parsing (missing `@ship`, long name, CRLF, BOM); Home lists `/ships/*.lua` sorted, up to 64, golden `home_ships.png` | `pio test -d firmware -e native -f test_shipmeta` | Built-in ships written to `/ships` when absent |
| 4E Skill and ships | `drydock/skill/SKILL.md`, `skill/reference/ship-api.md`, `skill/examples/{hello,counter,list,bench}.lua`, `dock/ships/{snake,blackjack}.lua`, `lua/builtin_ships.h` (generated), `drydock/tests/test_docs.py` | pytest: SKILL.md frontmatter valid; every fenced `lua` block in `ship-api.md` and every example lints clean; snake and blackjack lint clean; scripted games reach goldens `snake_start.png`, `blackjack_deal.png` with `--seed 1` | `python3 -m pytest drydock/tests`; `pio run -d firmware -e x4c` | SKILL.md workflow: write, `drydock lint`, `drydock shot` and view the PNG, iterate, copy to `/ships` or send with Harbor. `bench.lua` counts loop iterations per pulse for the on-device budget tuning |

Phase gate: `scripts/check.sh firmware drydock`.

On-device, manual, by user: play Snake and Blackjack; exit and re-entry restore state; run `bench.lua` and report the number (sets the instruction budget).

### Phase 5 — Wi-Fi, browser, Dock, transfer

Group A: 5A. Group B (parallel): 5B, 5C, 5D, 5E, 5F, 5G.

| Task | Files | Test first | Verify | Acceptance |
|---|---|---|---|---|
| 5A Net and radio | `sys/radio.*`, `hal/esp32/net_esp32.cpp` (WiFi, `HTTPClient` + `NetworkClientSecure` with the CA bundle, `Accept-Encoding: identity`, up to 5 redirects, streaming sink), `hal/host/net_host.cpp`, `net/http_util.*` | `test_radio`: independent refcounts; BLE and Wi-Fi held together; release after 60 s idle; start refused under the internal-heap floor; USB Drive forces both off. `test_url`: relative resolution (`../a`, `//host`, `?q`, fragments stripped), non-http(s) rejected | `pio test -d firmware -e native -f test_radio -f test_url`; `pio run -d firmware -e x4c` | Certificates validated (no `setInsecure`; gate greps for it). One HTTP request at a time |
| 5B Wi-Fi app | `apps/wifi.cpp`, `sys/secrets.*` (wifi part) | `test_wifi` (fake APs): scan sorted by RSSI, golden; join via keyboard; saved to `sw_sec`; auto-join picks the strongest remembered; forget; max 6 with oldest evicted; `kv` full gives a "storage full" message; non-printable PSK rejected | `pio test -d firmware -e native -f test_wifi` | Passwords never logged |
| 5C Transfer | extend `apps/transfer.cpp` (Arduino `WebServer`, mDNS `shipwright.local`, one embedded HTML page: list/upload/download/delete), `sys/transfer_logic.*` | `test_transfer_logic`: all paths through `path_ok`; the 4-digit PIN shown on screen required on every request, 5-failure lockout; uploads stream to `.part` then rename; names with `/` or `..` rejected | `pio test -d firmware -e native -f test_transfer_logic`; `pio run -d firmware -e x4c` | HTTP glue compiles; logic host-tested |
| 5D Browser | `text/html2text.*`, `text/entities.*`, `apps/browser.cpp` | `test_html2text`: fixture pages to expected text + `.lnk`; script/style/nav dropped; links numbered; unclosed tags; entities (named, decimal, hex); Latin-1 converted; tokens split across 64-byte feeds give identical output; 1 MB cap. `test_browser` (fixtures): bookmarks to page golden; Ok opens the link list; follow; back history; reopening offline serves the cache; `web/index.txt` updated; URL/search entry (search template setting, default DuckDuckGo lite) | `pio test -d firmware -e native -f test_html2text -f test_browser` | Displays through `reader/pager`; no new renderer |
| 5E Fetch options | edits in `lua/api.cpp`, `net/jsonfilter.*` | `test_fetch`: `pick` keeps only listed dotted fields; `rows` + `each` over a 2000-row array keeps Lua heap flat, `return false` stops; over 2 MiB gives "too large"; PSRAM-floor pre-check gives "low memory"; bad JSON; integers above 2^31 survive | `pio test -d firmware -e native -f test_fetch` | Linter D011 fixtures now use the real path |
| 5F Dock | `apps/dock.cpp`, `net/dock_client.*`, `dock/catalog.json`, `dock/catalog.schema.json`, `dock/build_catalog.py`, `dock/tests/test_catalog.py` | `test_dock` (fixtures): 300-item catalog; install verifies size + sha256, leaves no file on mismatch, replaces only after verification; installed-version marker shows "update"; `api` > 1 refused; catalog over 1 MiB refused. pytest: schema validation, hashes match files, every ship lints | `pio test -d firmware -e native -f test_dock`; `python3 -m pytest dock/tests` | Categories by first tag; item detail screen |
| 5G NTP | edits `apps/settings.cpp` (Time page), `sys/timeutil.*` | `test_time`: NTP result sets clock and RTC and updates drift; manual tz offset | `pio test -d firmware -e native -f test_time` | — |

Phase gate: `scripts/check.sh firmware dock drydock`.

On-device, manual, by user: join home Wi-Fi; browse 3 text sites over HTTPS and reopen them offline; install a ship from Dock; upload and download via `http://shipwright.local` from a phone (including iOS Safari); record internal and PSRAM free during a ship HTTPS fetch.

### Phase 6 — BLE sync and Harbor

Group A (parallel): 6A, 6C. Group B (parallel): 6B, 6D. Group C (parallel): 6E, 6F.

| Task | Files | Test first | Verify | Acceptance |
|---|---|---|---|---|
| 6A Protocol (C++) | `sync/codec.*`, `sync/server.*`, `docs/protocol/vectors.json` | `test_sync_codec`: all vectors; reassembly; over-long control message. `test_sync_server` (in-memory transport + temp card): HELLO fields; LIST; PUT with window/acks; resume after a mid-file disconnect; CRC mismatch gives `crc` and no file; GET with offset; DELETE; every `path_ok` rejection; `.lua` cap; secret name/size rules, `kv` full gives `no_space`, SECRET_LIST never echoes tokens; TIME sets clock + tz | `pio test -d firmware -e native -f test_sync_codec -f test_sync_server` | Transport-agnostic (`send` callback + `on_rx`) |
| 6B BLE HAL and screen | `hal/esp32/ble_esp32.cpp` (NimBLE peripheral, service from 3.2, SC + MITM + bonding, passkey display, MTU 512, RX queue), `hal/host/ble_host.cpp`, `apps/harbor.cpp`, `drydock sync` subcommand | `test_harbor_screen`: opening acquires BLE and shows name + passkey golden; transfer progress golden; leaving releases BLE unless keep-link is on; Wi-Fi hold unaffected | `pio test -d firmware -e native -f test_harbor_screen`; `pio run -d firmware -e x4c`; `size_gate.py` | Build flags disable central/observer roles; one connection |
| 6C Harbor shell | `harbor/package.json`, `vite.config.ts`, `index.html`, `public/manifest.webmanifest` + icons, `src/main.tsx`, `src/app.tsx`, `src/lib/store.ts` | vitest: store round-trip (fake-indexeddb). Playwright: shell loads; with `navigator.bluetooth` undefined the "This browser cannot talk to the device over Bluetooth" panel lists supported browsers and the Wi-Fi transfer and USB Drive alternatives; works offline after first load; manifest installable (name, icons 192/512, `display: standalone`) | `npm --prefix harbor run typecheck && npm --prefix harbor test && npm --prefix harbor run e2e` | `npm run build` emits static `dist/`; no backend |
| 6D Protocol (TS) | `harbor/src/proto/{codec,client,transport,webbluetooth,fake,stdio}.ts` | vitest: `vectors.json`; client state machine against `FakeDevice` (window, resume, error mapping, disconnect mid-transfer, timeout) | `npm --prefix harbor test` | `webbluetooth.ts` is the only file touching `navigator.bluetooth` |
| 6E Harbor features | `harbor/src/features/{device,books,ships}/...` | Playwright with `FakeDevice`: connect and auto time sync; add an EPUB with progress, listed; delete; reading progress from `state.json`; browse a fixture Dock catalog, install a ship; upload a local `.lua` (size cap message) | `npm --prefix harbor run e2e` | Dock catalog cached stale-while-revalidate |
| 6F Contract test | `harbor/tests/contract.test.ts` | vitest spawns `drydock sync --sd <tmp>` and drives the real C++ server through `stdio.ts`: HELLO, PUT 300 KB, LIST, GET, compare bytes, resume after killing mid-PUT, DELETE, `..` path gives `bad_path` | `pio run -d firmware -e sim && npm --prefix harbor test` | TS and C++ interoperate without hardware |

Phase gate: `scripts/check.sh all`.

On-device, manual, by user: pair from Android Chrome and desktop Chrome/Edge; send a 2 MB EPUB and record throughput; disconnect mid-transfer and resume; run a Harbor transfer while the browser app is fetching over Wi-Fi (coexistence).

### Phase 7 — Clock, calendar, weather, games

All tasks parallel.

| Task | Files | Test first | Verify | Acceptance |
|---|---|---|---|---|
| 7A Clock | `apps/clock.cpp` | `test_clock`: 3 face goldens at a fixed time (`clock_digital.png`, `clock_analog.png`, `clock_agenda.png`); minute tick requests `Fast` and idles to the next boundary; hourly `Clean`; unset RTC face; left/right switch face, persisted; any other key exits | `pio test -d firmware -e native -f test_clock` | Uses `hal::power::idle` only |
| 7B Calendar | `apps/calendar.cpp`, `sys/calstore.*` | `test_calendar`: month grid for Feb 2028 and a month starting on Sunday; week-start setting; marked days; day list; event detail; all-day and multi-day; 2000-event file read streaming; goldens | `pio test -d firmware -e native -f test_calendar` | Reads `/data/calendar.jsonl` only |
| 7C Weather | `apps/weather.cpp`, `net/openmeteo.*` | `test_weather` (fixtures): Open-Meteo JSON to `weather.json`; 6-day golden; WMO code table; stale banner after 12 h; metric/US; city search to `place.json`; works from a Harbor-pushed file with Wi-Fi off | `pio test -d firmware -e native -f test_weather` | No API key |
| 7D Harbor weather + calendar | `harbor/src/features/{weather,calendar}/...`, `src/lib/{openmeteo,google,ics}.ts` | vitest: Open-Meteo to schema; Google `events.list` fixture (`singleEvents=true`) to jsonl; `.ics` with RRULE (daily/weekly/BYDAY/UNTIL/COUNT, EXDATE, all-day, TZID) expanded to the window; 2000-event cap. Playwright: "Sync weather" and "Import .ics" produce the right PUTs | `npm --prefix harbor test && npm --prefix harbor run e2e` | Google sign-in via Google Identity Services with a user-supplied client ID; the token stays in Harbor memory |
| 7E Games polish | `dock/ships/{snake,blackjack}.lua`, `dock/art/*` | lint clean; scripted full games (`--seed`) reach game-over goldens; state restored mid-game | `python3 -m pytest drydock/tests dock/tests` | Regenerate `lua/builtin_ships.h` |

Phase gate: `scripts/check.sh all`.

On-device, manual, by user: clock for 2 h (minute refresh look, drift); overnight battery drop in clock mode (decides the ponytail note in 2.6).

### Phase 8 — Connections and Pages

Group A: 8A. Group B (parallel): 8B, 8C, 8D, 8E.

| Task | Files | Test first | Verify | Acceptance |
|---|---|---|---|---|
| 8A Connections | `sys/secrets.*` (accounts), `apps/connections.cpp`, `net/ghdevice.*` | `test_secrets`: set/list/delete; 6-account and 384-byte limits; list never returns the token; `kv` full reported. `test_ghdevice` (fixtures): device-code request, QR + user-code golden, polling handles `authorization_pending`, `slow_down` (+5 s), `expired_token`, `access_denied`, success stores `acct.github` with host `api.github.com` | `pio test -d firmware -e native -f test_secrets -f test_ghdevice` | GitHub client ID from build flag `SHIPWRIGHT_GITHUB_CLIENT_ID`; when empty the screen says "Add a token in Harbor" |
| 8B Accounts in ships | edits `lua/api.cpp`, `dock/ships/github.lua` | `test_fetch_account`: header injected only for https and a listed host, else `"host not allowed"`; `ship.account`; `ship.link` pushes Connections; token never present in the Lua heap (heap scan). `github.lua` lints clean with D011 fixtures | `pio test -d firmware -e native -f test_fetch_account`; `python3 -m pytest drydock/tests` | — |
| 8C Pages | `net/ntfy.*`, `apps/pages.cpp` | `test_pages` (fixtures): poll `GET {base}/{topic}/json?poll=1&since=<last id>`, parse NDJSON; JSON body gives a page with up to 4 choices; plain text gives a single "OK"; inbox trimmed to 200; answering POSTs `{"v":1,"re":id,"choice":..,"i":n}` to `{topic}-r` and marks it answered; offline answers queued; goldens `pages_inbox.png`, `pages_detail.png` | `pio test -d firmware -e native -f test_pages` | Optional "check every 15 min while awake", default off |
| 8D Harbor accounts/pages/wifi | `harbor/src/features/{accounts,pages,wifi}/...` | Playwright (FakeDevice): add a GitHub token (label, host preset), SECRET_SET, appears from SECRET_LIST without the token; custom connection validates host and the 384-byte limit; "Set up Pages" generates a 128-bit topic, sends it, shows the agent snippet; send Wi-Fi credentials | `npm --prefix harbor run e2e` | Tokens held in Harbor only until sent unless "remember" is ticked |
| 8E Agent CLI | `drydock/page/shipwright-page`, `drydock/skill/reference/pages.md`, `drydock/tests/test_page_cli.py` | pytest with a local stub HTTP server: `shipwright-page ask "Deploy?" --choices yes,no --wait 600` posts, waits on `{topic}-r`, prints the choice, exit 0; timeout exit 2; `send` does not wait | `python3 -m pytest drydock/tests/test_page_cli.py` | Config via `SHIPWRIGHT_PAGE_BASE` / `SHIPWRIGHT_PAGE_TOPIC` |

Where a server is unavoidable, stated plainly:

- **Pages** need a rendezvous the agent can reach while the device sleeps. Simplest choice: ntfy (public `ntfy.sh` or the user's own instance) with a 128-bit random topic. The relay operator can read messages.
- **Provider OAuth endpoints** (GitHub device flow, Google Identity Services) are the providers' own servers. No Shipwright server sits in between.
- Everything else is device-direct or Harbor-relayed over BLE.

Phase gate: `scripts/check.sh all`.

On-device, manual, by user: push a GitHub token from Harbor and run the GitHub ship; optional QR device-flow sign-in; `shipwright-page ask` from a terminal, answer on the device, the CLI prints the answer.

### Phase 8.5 — Polish, Coin, Pages encryption (added after Phase 8)

Scope: Now Reading and Reading Stats redesign; the Coin toss ship (`ship.random`); every answered DEVLOG item (Dock/Harbor hosting, Pages end-to-end encryption, defaults, Home Connect folder); internal DRAM gate lowered to 130 KB.

Security rules: Pages replies use AES-GCM with a fresh 12-byte nonce from `hal::rng::secure_fill` (device `esp_fill_random`, host OS entropy), never from the seedable `ship.random` generator (`hal::rng::next32`).

Verify:
- `cd firmware && pio test -e native` (includes `test_pages`, `test_pages_crypto`, which asserts nonces differ even after `hal::rng::seed(1)` between replies)
- `scripts/safety_gate.sh`
- `scripts/check.sh all`

On-device, manual, by user: see `docs/ON-DEVICE-CHECKLIST.md`, section "Phase 8.5".

### Phase 9 — On-device update, docs, release

All tasks parallel.

| Task | Files | Test first | Verify | Acceptance |
|---|---|---|---|---|
| 9A On-device update | `apps/update.cpp`, additions to `sys/bootcommit.*` | `test_update` (host ota): sha256 mismatch aborts before any otadata write; `imagecheck` failure aborts; fallback-replacement confirm shown when the other bank lacks the Shipwright marker; successful update writes state NEW to the correct sector; "Boot other firmware" refuses when the other bank is invalid; power loss mid-write leaves the running bank selected | `pio test -d firmware -e native -f test_update`; `scripts/safety_gate.sh` | Sources: `/update/shipwright.bin` and the Dock `firmware` entry |
| 9B Docs | `docs/INSTALL.md`, `docs/RECOVERY.md`, `docs/ON-DEVICE-CHECKLIST.md` (all manual checks, in order, with the recorded results from earlier phases), `README.md` | doc check: every command exists in `--help`; RECOVERY.md has no UNVERIFIED label left unresolved without a note from the user session | `scripts/check.sh tools` | Written in our own words |
| 9C Release | `scripts/release.sh` (build `x4c`, copy `.bin` + sha256, run `imagecheck` equivalent, zip `sdcard/` and `tools/`, build Harbor `dist/`, rebuild the Dock catalog with the firmware entry) | `scripts/release.sh --dry-run` | in the gate | Artifacts in `dist/` |

Final gate: `scripts/check.sh all` green and reviewer sign-off on the whole tree.

On-device, manual, by user: the full `docs/ON-DEVICE-CHECKLIST.md`: verify backup, install over USB, revert to CrossPoint, reinstall, USB reinstall while Shipwright is live (CrossPoint must survive), an SD update (accepting the fallback warning), then `revert` restoring CrossPoint from the backup.

---

## 6. What changed from the C3 draft

| Area | C3 draft | This plan |
|---|---|---|
| MCU / memory | ESP32-C3, about 400 KB, no PSRAM | ESP32-S3 dual-core, 512 KB + 8 MB PSRAM; two-pool budget with floors |
| Hardware layer | Own drivers for SSD1677, ADC ladders, battery ADC, SPI SD | FreeInk SDK as a pinned library: three panel controllers with VER detection, CW2017, BM8563, SDMMC |
| Display | Single framebuffer, SSD1677 only, hand-written LUT builder | Dual framebuffer in PSRAM, per-controller OTP tiers, windowed fast tier, controller sleep between refreshes, opt-in validated tuning on SSD1677 only, deadline timer |
| Pins | EPD on 8/10/21/4/5/6; GPIO18 forbidden (it was USB) | EPD 12/11/13/14/10/18; USB is 19/20; GPIO18 is EPD BUSY |
| Input | Two ADC ladders, calibration, power-only | Seven digital keys incl. two side keys; no calibration; GPIO0 strap rules; Back-at-boot escape |
| Time | Software clock + drift | BM8563 RTC + small drift knob |
| Battery | ADC polynomial | CW2017 gauge + charge STAT |
| Storage | Arduino SD over shared SPI, stdio via VFS | SDMMC via SDK SdFat block device behind `hal::fs`; USB Drive mode |
| Reader | Own ZIP/OPF/tokenizer/flow/layout/decoders, bitmap fonts | FreeInkBook + embedded NotoSerif TTF; hyphenation and progressive JPEG covers come for free |
| Radios | Wi-Fi and BLE time-shared | Concurrent; independent refcounts |
| Lua | `LUA_32BITS`, 48 KB heap, 300k instructions, 32 KB source | Stock Lua 5.4, 1 MiB heap in PSRAM, 2M instructions, 128 KB source, larger save/stash/fetch |
| JSON | Streaming tricks, catalog key order rule | Whole-document parse in PSRAM |
| NVS | All settings and 8+8 secrets | Shared 20 KB: only counters, display flags, 6+6 secrets; settings on SD |
| Partitions | Stock C3 table assumed | Device table read and validated; FreeInk-doc layout differs and is not assumed |
| Install | Inactive bank, stock firmware as fallback, `--skip-backup` existed | Target-bank rule keeps CrossPoint; three-step write; no skip flag; board-tag identification; eFuse preflight |
| Rollback | App counter only | Bootloader rollback when present (state NEW + deferred confirm) plus app counter plus self-test |
| USB quirk | Reset drops USB until power held; `--after no-reset` everywhere | USB-Serial/JTAG after every reset; hard reset at the end of install; MSC handoff rules |
| Phases | Installer last | Installer and a bring-up image first |
| Dropped | miniz/tjpgd/pngle vendoring, mkfont tool, flow format, SDL play mode, ladder calibration UI | — |

---

## 7. Risks and open questions (each default is the planner's call)

| # | Risk / question | Default (planner's call) |
|---|---|---|
| R1 | The unit's panel controller is unknown (likely UC8279 or UC8179). The reference "about 120 ms partial" was achieved with a custom LUT on SSD1677 and may be out of reach on UltraChip parts. | Ship OTP tiers plus windowed partial on all controllers; measure in Phase 1. Custom B/W LUTs for UC parts stay out of v1; revisit only with measured numbers and a datasheet. |
| R2 | Dual-buffer mode and re-`begin()` after controller sleep are less field-tested on this board than CrossPoint's single-buffer mode. | Keep dual buffer (needed for controller sleep and dirty boxes). `PANEL_IDLE_SLEEP_MS=0` disables the sleep; if dual buffer itself misbehaves, define `EINK_DISPLAY_SINGLE_BUFFER_MODE` and drop the windowed tier (one flag, policy tests still hold). |
| R3 | Prebuilt core sdkconfig cannot be changed; memory placement of TLS and Wi-Fi is whatever the core chose. | Task 0.4 records the facts; budgets have floors rather than assumptions. If internal heap proves tight, first drop "keep Harbor link while awake", then lower the TLS concurrency to "no HTTPS while a BLE transfer runs". |
| R4 | Web Bluetooth passkey pairing is inconsistent across OSes; desktop Linux Chrome needs a flag. | Keep encrypted characteristics with a displayed passkey. Fallback: an app-level session key from a 6-digit code typed into Harbor, changing only `ble_esp32.cpp` and `webbluetooth.ts`. |
| R5 | BLE throughput makes large EPUBs slow. | Accept; resume is built in; Harbor suggests Wi-Fi transfer or USB Drive above 10 MB. |
| R6 | Bootloader rollback support is unproven (otadata state VALID is suggestive only). | Design works either way: state NEW + deferred confirm uses it when present; the `boot_try` counter and Back-at-boot cover its absence. The Phase 1 serial log settles it. |
| R7 | On-device update overwrites the fallback firmware bank. | Allowed behind an explicit warning; USB updates keep CrossPoint and are the documented default. Alternative if the user prefers: delete `apps/update.cpp` and stay USB-only. |
| R8 | Manual download mode (GPIO0 + hardware reset) and the existence of a reset pinhole are unverified. | Label UNVERIFIED in RECOVERY.md; the user runs the non-destructive test in Phase 1. USB Drive is not verified on-device before that test passes or the user accepts the risk. |
| R9 | USB Drive needs CrossPoint's handoff function, which briefly drives GPIO19/20 to force re-enumeration. Strictly read, that touches the USB pins. | Use the proven function verbatim, confined to `usb_esp32.cpp`, because its sole effect is to restore USB-Serial/JTAG. Alternative if the user wants zero exceptions: remove USB Drive (delete two files); Wi-Fi transfer, Harbor and a card reader remain. |
| R10 | Pages need a rendezvous server; the relay operator can read messages. | ntfy with a 128-bit random topic, base configurable to a self-hosted instance. Add shared-key payload encryption if agents will send sensitive text. |
| R11 | GitHub OAuth endpoints do not allow browser CORS, so Harbor cannot run that flow. | Primary path: paste a fine-grained personal access token into Harbor, relayed over BLE. Optional: on-device GitHub device flow with a user-registered OAuth app client ID (build flag). |
| R12 | Google device flow has no calendar scopes and browser tokens last about an hour. | Harbor signs in with Google Identity Services (user's own client ID), fetches expanded events and pushes them. `.ics` import is the no-account path. The device never holds a Google token. |
| R13 | Secrets are unencrypted in the shared NVS, readable by any firmware flashed to the device and present in flash backups. | Accept for a personal device; never on the removable card, never exposed to Lua or BLE reads. Document that backups contain credentials. |
| R14 | NVS is small and shared; it may fill. | Caps of 6 + 6 secrets at 384 bytes; `kv::set` failure surfaces as "storage full"; Diagnostics shows free entries; Phase 1 records the real number. |
| R15 | CrossPoint's self-update would overwrite Shipwright. | Document in INSTALL.md; `install` restores it in one command. |
| R16 | Dock and Harbor hosting is undecided. | Any static HTTPS host; default GitHub Pages of the user's repository. Decided: `https://sksenapati007.github.io/shipwright/` (Phase 8.5). |
| R17 | Stock Lua uses software doubles on this chip. | Accept; ships are turn-based. If a ship needs fast float math, revisit with `LUA_FLOAT_FLOAT` only. |
| R18 | The 2M instruction budget and 250 ms pulse floor are guesses. | Tune from `bench.lua` on the device in Phase 4; both are single constants. |
| R19 | The SDK is young and moves fast; the pin may miss later fixes for this board. | Pin `e637713a` for v1. Bump only as its own change with the full gate and an on-device display check. |
| R20 | The image embeds three TTFs (about 1.5 MB) plus radios, TLS, USB and Lua. | Size gate at 5.77 MB. If exceeded, subset the fonts to Latin with `pyftsubset` and commit the subsets. |
| R21 | PlatformIO native builds of the whole `src/` per test directory are slow, and the first device build downloads over 1 GB. | Accept. If the gate exceeds about 15 minutes, merge test directories by area; no second build system. |
| R22 | Light-sleep clock mode may draw too much for multi-day use. | Measure overnight in Phase 7; the deep-sleep variant is the noted upgrade path. |
| R23 | The app image is built from the same platform release as CrossPoint, but the exact core build may differ from the one on the device. | Task 0.4 compares IDF versions; the first flash is the small bring-up image with CrossPoint intact as fallback. |
| R24 | Whether to `git init` the monorepo. | Yes, in task 0.2: the SDK pin is a submodule and the safety gate is meant to run on every commit. |

### Critical Files for Implementation

- `/root/work/snailos-rea/shipwright/firmware/platformio.ini` — the three envs (`x4c` mirroring CrossPoint's proven S3 settings with upload disabled, `native`, `sim`) and the pinned SDK library wiring
- `/root/work/snailos-rea/shipwright/tools/safe_write.py` — the single flash-write allowlist (with `/root/work/snailos-rea/shipwright/tools/shipwright_flash.py` and `/root/work/snailos-rea/shipwright/tools/preflight.py` around it)
- `/root/work/snailos-rea/shipwright/firmware/src/hal/esp32/display_esp32.cpp` — controller detection, tier mapping onto the FreeInk drivers, deadline timer (policy in `/root/work/snailos-rea/shipwright/firmware/src/display/policy.cpp`, limits in `/root/work/snailos-rea/shipwright/firmware/src/display/lut_check.cpp`)
- `/root/work/snailos-rea/shipwright/firmware/src/sys/bootcommit.cpp` — self-test gate, rollback and bank selection (with `/root/work/snailos-rea/shipwright/firmware/src/sys/otadata.cpp` and `/root/work/snailos-rea/shipwright/firmware/src/hal/esp32/ota_esp32.cpp`)
- `/root/work/snailos-rea/shipwright/firmware/src/lua/api.cpp` — the `ship.*` API shared by device, simulator and linter (limits in `/root/work/snailos-rea/shipwright/firmware/src/budget.h`)
- `/root/work/snailos-rea/shipwright/firmware/src/sync/server.cpp` — Harbor sync protocol and its trust boundary (mirrored by `/root/work/snailos-rea/shipwright/harbor/src/proto/client.ts`, pinned by `/root/work/snailos-rea/shipwright/docs/protocol/vectors.json`)
- `/root/work/snailos-rea/shipwright/scripts/safety_gate.sh` — enforcement of S1, S2 and S4 in every phase gate

Reference inputs read for this plan:

- `/root/work/snailos-rea/shipwright/docs/reference/c3-draft-plan-superseded.md`
- `/root/work/snailos-rea/shipwright/docs/reference/snailos-feature-and-app-model.md`
- `/root/work/snailos-rea/third_party/freeink-sdk/docs/xteink-x4c-support.md`, `xteink-x4pro-support.md`, `freeink-book.md`, `freeink-ui.md`, `testing.md`
- `/root/work/snailos-rea/third_party/freeink-sdk/libs/hardware/BoardConfig/include/BoardConfig.h`, `libs/hardware/XteinkDetect/{include,src}`, `libs/display/FreeInkDisplay/{include/FreeInkDisplay.h,src/driver/*.h,src/bus/EpdBus.cpp}`, `libs/hardware/{BatteryMonitor,Rtc,SDCardManager,UsbMassStorage,PowerManager,InputManager}/include`
- `/root/work/snailos-rea/third_party/crosspoint-reader/platformio.ini`, `partitions.csv`, `src/main.cpp`, `src/platform/UsbSerialJtagHandoff.cpp`, `src/platform/skip_efuse_blk_check.c`, `src/network/OtaBootSwitch.{h,cpp}`, `src/network/FirmwareBoardTag.h`, `lib/hal/HalDisplay.cpp`, `lib/hal/HalPowerManager.cpp`, `scripts/s3_nimble_psram.h`
- `/root/work/snailos-rea/backup/x4s3-backup-1.bin` (read-only: partition table, otadata, image headers, NVS key names)
- `/root/.claude/projects/-root-work-snailos-rea/memory/xteink-x4-hardware.md`, `custom-os-v1-plan.md`