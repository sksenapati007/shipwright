# On-device checklist (user-run; agents never touch hardware)

Status: Phase 1 session written. Every item below is deferred to the Phase 1 on-device session and must be run by the user,
from the repo root with the venv active (`source .venv/bin/activate`). Port names below are examples for macOS.

## Phase 1 manual session (run this first)

Paths on the author's Mac: repo `/Users/admin/Documents/snailos-rea/shipwright`, port `/dev/cu.usbmodem1101`, existing backup
`/Users/admin/Documents/snailos-rea/backup/x4s3-backup-1.bin`, venv `.venv`, bring-up image `dist/shipwright-x4c-bringup.bin`.

```
cd /Users/admin/Documents/snailos-rea/shipwright
source .venv/bin/activate
python -m pip install -r tools/requirements.txt
python -m serial.tools.miniterm /dev/cu.usbmodem1101 115200
python tools/shipwright_flash.py --port /dev/cu.usbmodem1101 check
python tools/shipwright_flash.py --port /dev/cu.usbmodem1101 backup --verify-existing /Users/admin/Documents/snailos-rea/backup/x4s3-backup-1.bin
python tools/shipwright_flash.py --port /dev/cu.usbmodem1101 install dist/shipwright-x4c-bringup.bin
python tools/shipwright_flash.py --port /dev/cu.usbmodem1101 status
python tools/shipwright_flash.py --port /dev/cu.usbmodem1101 revert
python tools/shipwright_flash.py --port /dev/cu.usbmodem1101 install dist/shipwright-x4c-bringup.bin
```

Order: (1) miniterm, reboot CrossPoint, note the `[XTDET] X4C:` line (controller id), then quit miniterm (close the port
before running the installer). (2) `check`. (3) `backup --verify-existing`. (4) `install`. (5) `status`. (6) `revert`, then
`install` again. Also do the non-destructive manual download-mode test from `RECOVERY.md` step 4.

### Results to record and send back

- [ ] Controller and VER id (from the `[XTDET] X4C:` line and Diagnostics).
- [ ] All seven keys register in the key tester.
- [ ] Battery percent and charging flag are plausible.
- [ ] RTC time holds across a sleep.
- [ ] SD mounts.
- [ ] Heap internal/PSRAM free and largest, NVS free entries.
- [ ] Busy ms for each refresh tier.
- [ ] A fast refresh after the 3 s controller sleep: full flash or ghosting? (if so set `PANEL_IDLE_SLEEP_MS=0`).
- [ ] Screen is upright (else adjust `UI_ORIENTATION`).
- [ ] Back-held boot returns to CrossPoint.
- [ ] Non-destructive manual download-mode test from S4 step 4 (works / does not work).
- [ ] Serial log: does the bootloader move the new entry from NEW to pending (rollback support)?
- [ ] `check` timing, `backup` timing at the chosen baud, and the exact esptool/espefuse output if the preflight misparses anything.

`budget.h`, `board.h` and `RECOVERY.md` are corrected from these results.

## Phase 1 detailed items


- [ ] Find the port: `ls /dev/cu.usbmodem*` (device awake).
- [ ] Read-only preflight (S3): `python3 tools/shipwright_flash.py --port /dev/cu.usbmodem1101 check`
- [ ] Verified backup before any write (S3): two full reads with equal chunk hashes, stored under `backups/`.
- [ ] Confirm the board tag in the live bank is `CROSSPOINT-BOARD-V1:x4c;` or `SHIPWRIGHT-BOARD-V1:x4c;`.
- [ ] Manual download mode (S4 recovery step 4, UNVERIFIED): hold the upper side key (GPIO0) through a hardware reset, run `check`,
      reset. Confirm or strike this step in `docs/RECOVERY.md`.
- [ ] First install writes only app1; CrossPoint stays in app0 (S5). Boot Shipwright, confirm the self-test passes and the
      otadata state moves NEW to confirmed.
- [ ] Rollback test: Back held at boot selects the other bank; `revert` restores CrossPoint.
- [ ] Heap probe: record free internal heap and PSRAM after core start; update `INTERNAL_HEAP_ASSUMED` in `budget.h`.
- [ ] Measure TLS internal-heap use (`CONFIG_MBEDTLS_EXTERNAL_MEM_ALLOC` is not set, see `docs/BUILD-FACTS.md`).
- [ ] Verify the bootloader's app-rollback behaviour on the device (`CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE` is set in the core's sdkconfig).
- [ ] Verify EPD pin table against the board: BUSY is GPIO18; no Shipwright code touches GPIO19/20.
- [ ] Display bring-up with the SDK's stock waveforms only (S6); no tuning.
- [ ] `setup()` clears the software USB PHY-select bits first (S4; deferred from task 0.3). Check a reset after USB Drive lands on USB-Serial/JTAG.
- [ ] Never hold the upper side key while the device restarts in normal use (S4 step 5).

- [ ] Phase 1 group 1: run `check` on the real device; confirm the preflight parses real esptool output (flash-id, get-security-info, read-mac, eFuse summary). Expect ESP32-S3, 16 MB, PSRAM 8 MB, eFuse fields 0, table MD5 valid, app0 CROSSPOINT x4c, app1 C3 image, live bank app0 seq 5.
- [ ] `backup --verify-existing ~/x4s3-backup-1.bin` (pass or a named region), then `backup` without the flag (double read, resume; default 460800 baud, try 921600).
- [ ] `install shipwright-x4c-bringup.bin`: target app1, 1 MB pieces verified, otadata seq 6 in sector 1 state NEW, hard reset. Then `status`, `revert` (otadata-only, seq 7 sector 0 VALID), install again.
- [ ] Time `check` (reads both banks over serial); if too slow hash only the first and last chunks (ponytail in ptable.inspect_bank).
- [ ] Confirm esptool 5.6 accepts `--after no-reset` between operations and the final `read-mac --after hard-reset` resets into the new firmware.
- [ ] Confirm from the serial log whether the bootloader moves the NEW otadata entry to pending/valid after the self-test (rollback support).
- [ ] Display: VER id and controller name in Diagnostics; fast refresh after the 3 s controller sleep shows no full flash or ghosting (if it does, set `PANEL_IDLE_SLEEP_MS=0`).
- [ ] Display deadline: RST is driven low, device restarts cleanly, `fault_latched()` is true on the next boot (do not force a hang on hardware unless intended).
- [ ] Check each S6 limit in `display/limits.h` against the SSD1677 datasheet and record the page reference; the stricter value wins.
- [ ] Run Calibrate/Diagnostics to learn expected busy ms per controller and tier into NVS `sw_disp`; confirm the [expected/3, expected*3] busy window does not false-trigger.
- [ ] Input: all seven keys register via `InputManager::getState` (Prev=GPIO0 upper side key, Next=GPIO7); Power bit appears on power key press.
- [ ] Battery: percentage, mV and charging flag are plausible; `Batt.ok=false` shows `?` when the gauge does not answer.
- [ ] RTC: BM8563 seeds the system clock at boot, `set()` round-trips across sleep, `rtc_ok()` false when the oscillator-stopped flag is set.
- [ ] SD: `hal::fs` mount/open/list/mkdirs/free_bytes work; `unmount()` allows a later `mount()`.
- [ ] NVS: kv set/get/del/keys round-trip, `free_entries` plausible, `set()` returns false when the 20 KB shared NVS is full.
- [ ] OTA: `hal::ota::banks()` lists app0/app1 with correct running flag; `otadata_read` matches the installer; record `mark_valid()` result.
- [ ] Deep sleep: power key wakes the device, the panel rail latch (GPIO1) holds, no GPIO0 wake source is armed.
- [ ] Back held at boot selects the other bank and returns to CrossPoint.

## Later phases

Items are appended as phases add hardware-dependent behaviour (USB Drive, Wi-Fi, BLE sync, deep sleep, clock drift).

## Phase 1 (group 2: bring-up firmware, 1F)

- [ ] Flash only `dist/shipwright-x4c-bringup.bin` with `tools/shipwright_flash.py` (never `firmware.factory.bin`). Expect target app1, otadata seq 6 state NEW.
- [ ] Diagnostics screen matches reality: Firmware 0.0.1, bank app1 (running), panel controller name and VER id, battery percent and mV, RTC time, SD state, heap and PSRAM free/largest, NVS free entries.
- [ ] Serial log shows 7 `selftest probe` lines (panel, refresh, rtc, gauge, keys, heap, psram), then `selftest probe keys: ok` and `selftest result: PASS` about 5 s after boot.
- [ ] Bootloader moves otadata NEW to valid after mark_valid; rollback behaves if the self-test fails (simulate with Back held at boot, which selects CrossPoint in app0).
- [ ] Key tester: Back, Ok, Left, Right, Prev, Next, Power each light while pressed; Last shows the key; hold Ok 0.6 s runs the tier timing and lists Deep/Clean/FastSafe/Fast busy ms (record them for the display policy).
- [ ] Gauge (0x63) and RTC (0x51) probes pass on the real board (`battery().ok`, `rtc_ok()`); a failing gauge makes the self-test fail and switch banks.
- [ ] USB-Serial/JTAG still enumerates after hard reset and after deep-sleep wake (`usb_boot_restore_serial_jtag` runs first in `setup()`).
- [ ] Hold Power 0.6 s to deep-sleep; press Power to wake; the wake press must not register as a key event.
