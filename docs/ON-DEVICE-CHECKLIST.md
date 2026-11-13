# On-device checklist (user-run; agents never touch hardware)

Status: stub created in Phase 0. Every item below is deferred to the Phase 1 on-device session and must be run by the user,
from the repo root with the venv active (`source .venv/bin/activate`). Port names below are examples for macOS.

## Phase 1 (first flash)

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

## Later phases

Items are appended as phases add hardware-dependent behaviour (USB Drive, Wi-Fi, BLE sync, deep sleep, clock drift).
