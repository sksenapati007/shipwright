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

## Phase 2

- [ ] gfx: QR codes scan from the physical panel (module size, quiet zone) and ship art (.sbm) renders upright.
- [ ] UI kit: 14 px small text, hairline row separators, the dither-dimmed background behind a dialog, and gray hearts and diamonds on cards are legible on the real panel.
- [ ] UI kit: tile grids up to 32x32 (14 px tiles) are readable; digit cells need a tile of at least 16 px.
- [ ] UI kit: keyboard key size and dither background are fine, and the 600 ms hold for alternate characters and clear-all on Delete feels right.

## Phase 2 (group 2: shell, 2E)

- [ ] Short Power press: sleep screen, panel sleep, SD unmount, deep sleep. Power wakes the device to Home without a phantom key press.
- [ ] Idle timeout sleeps after 2/5/10/30 min and never within 30 s of boot. With a USB host and 'Stay awake on USB' on it stays awake, and with it off it sleeps.
- [ ] Resume: sleep from Settings or Diagnostics and confirm the device returns to that screen on wake.
- [ ] Boot at under 3% battery shows 'Battery flat' and sleeps again after the self-test confirms (check the real gauge).
- [ ] Settings > Fast ink > Calibrate: record the four tier timings. Answer No and confirm disp.fast stays 0. Answer Yes and confirm fast refresh after the next wake and a sharp sample.
- [ ] Time zone manual offset shows correctly in the status line clock.
- [ ] Home with the card removed shows the 'No SD card' notice and Settings still opens.

## Phase 2 (group 2: USB, 2F)

- [ ] usb_host_present() is true with a PC attached and false on a bare power bank.
- [ ] Transfer > USB drive > confirm: card mounts on the PC.
- [ ] Eject on the PC: reader restarts and the serial port reappears.
- [ ] Back, pulled cable (180 s suspend) and I/O error each restart and return the port to Serial/JTAG.
- [ ] Failed start (for example no card) shows the error and the card is usable afterwards.
- [ ] Home > Transfer opens the Transfer menu (needs a card), USB drive shows the confirm screen, and the panel updates Waiting/Connected.
- [ ] Task watchdog: a deliberate hang in the app task (temporary test build with `for(;;){}` in loop()) restarts the device after about 30 s and the serial port comes back as USB-Serial/JTAG. Calibrate and Diagnostics tier timing must not trip it.

## Phase 3

- [ ] Open a real EPUB and confirm reader::builtin_fonts() finds the three embedded NotoSerif faces (no 'Reader fonts missing').
- [ ] Time first-open pagination of a large chapter (the 5 MB image-heavy book) and cached reopen. 3A builds a chapter cache blockingly on first access; confirm this is acceptable.
- [ ] Confirm /cache/books/<id8>/ is created on the card, and that a layout change (text size or justify) prunes old s0000-*.fibp generation files rather than filling the card.
- [ ] Judge footer legibility and the 40 px footer band on the real panel.
- [ ] Check image dithering on a real image-heavy EPUB.
- [ ] Choose the final 4 text sizes (placeholders are 16, 19, 22 and 26 px).
- [ ] Library: time the scan on a real card with hundreds of books and judge the list row legibility.
- [ ] Open 3 real EPUBs (one image-heavy, one over 5 MB) and a TXT: first open shows the cover while the first chapter paginates, then page 1; a second open resumes on the saved page without the cover.
- [ ] Time first-open pagination and page turns (cache reuse on reopen) on each book; note the big one.
- [ ] Judge ghosting at the default clean_every (8) and after changing it in Settings, then opening a book (applies without a reboot); pick the final default.
- [ ] Page turns: Next/Right forward, Prev/Left back, across a chapter boundary; Back returns to Library; Ok opens the menu.
- [ ] Menu: chapter list jump (including an entry with an anchor fragment), add 2 bookmarks, bookmark list jump, long-press Ok deletes a bookmark; check the 600 ms hold feels right.
- [ ] Change text size through all 4 sizes and toggle justify: the same sentence stays on the page; judge the final sizes (sizes 16/19/22/26 px, one list shared by the pager and the session) and the 40 px footer band.
- [ ] Check /data/books/<id8>/state.json on the card after reading (progress, bookmarks, no .tmp left); pull power mid-read and confirm the book reopens at the last turned page.
- [ ] Open a broken or DRM EPUB: the Cannot open book screen appears and Back returns to Library without a crash.

## Phase 4

- [ ] Run bench.lua (task 4E) on the device and report iterations per pulse to tune LUA_INSTRUCTIONS_PER_CALLBACK; check Lua allocator speed with per-object psram_alloc on real PSRAM.
- [ ] Run a ship that calls ship.refresh('clean') (task 4B): the next paint uses the Clean waveform (ghosting cleared) and later paints return to Fast.
- [ ] Sleep (Power) while reading a book, then wake: the reader should return to the same book and page, and Back should go to Home.
- [ ] Scan a very large /books tree (about 1000+ books): confirm the Scanning... frame appears and the task watchdog does not reset the device.
- [ ] Settings, Transfer and USB Drive screens: eyeball the new display-list layout on the panel.
- [ ] Home lists Blackjack and Snake after first boot (built-ins are written to /ships when absent; copy nothing by hand).
- [ ] Play Snake: OK starts, arrows steer (side keys up/down, front keys left/right), eat an apple, die on a wall, OK restarts; OK pauses, Back leaves, re-enter and confirm it returns paused with the same snake, apple and score; sleep mid-game and confirm the same.
- [ ] Play Blackjack: bet with up/down, OK deals, Hit/Stand, result screen, next hand; leave mid-hand with Back, re-enter and confirm the same cards and chips; the dealer hole card stays face down until the hand ends.
- [ ] Copy drydock/skill/examples/bench.lua to /ships, open Bench, press OK, run 20 pulses at each size (up doubles the loop: 50,000 / 100,000 / 200,000 / 400,000 iterations); record 'Seconds' after 20 pulses, the 'Iterations per second' line, and serial 'iterations/pulse N' lines if attached. Report them to tune budget::LUA_INSTRUCTIONS_PER_CALLBACK (target worst callback under about 250 ms, about 2 VM instructions per loop iteration). Confirm no ship error screen at 400,000.
- [ ] Put a ship containing error("x") in /ships: the Ship stopped screen shows message and line, and Back leaves.

## Phase 4.5

- [ ] Chrome: the four bottom hint labels sit under the matching physical front keys (Back, Ok, Left, Right left to right); if not, reorder KEY_SLOTS and adjust slot_center_x in firmware/src/ui/chrome.cpp.
- [ ] Status bar legibility: JetBrains 16/20 px text is crisp; Wi-Fi bars, battery fill and charging bolt render correctly at 480 px.
- [ ] Check the lock/sleep screen ship art on the real e-ink panel at arm's length, once L6c composes the sleep screen (sails, rigging lines and dithered sea should stay legible).
- [ ] Home list item icons (pixelarticons 24 px badges) look right on the panel, selected and unselected.
- [ ] Ship chrome (Snake, Blackjack): top bar shows the @ship name, battery and clock; the hint bar labels sit under the matching keys (menu on Back, pause/deal/confirm on OK, hit/stand or less/more on Left/Right); the ui.status line above the hint bar is legible.
- [ ] Snake restyle: dot grid, hollow-centre head and round apple read clearly at arm's length; body squares have a visible 1 px gap; 400 ms ticks still feel right.
- [ ] Sleep screen (Power press, idle timeout, battery flat): ship art, quote with its dash rule, "just ship it!" and the time/battery line are all legible on the real panel after a Clean refresh; the idle variant says "Idle. Press Power to wake"; the flat variant shows only the art and the charge message.
- [ ] Home launcher: pin marker, chevrons, inverted selection row and the 12-row view are readable on the panel; Right = pin / Left = up feel right with the physical key positions (slot order Back, Ok, Left, Right).
- [ ] Settings: Reading > Font and Line spacing persist across a reboot (reader.font, reader.spacing; defaults mono / roomy).
- [ ] USB Drive and Transfer screens: legible in the new chrome layout; Diagnostics page: nothing overlaps the hint bar.
- [ ] Reader, mono and roomy: open a book and check it reads comfortably at arm's length at all four text sizes; the hint bar labels (shelf, page / total, prev, next) sit above the matching physical keys.
- [ ] Library: 2-line rows, book icon and selection frame are legible; titles with accented characters render.
- [ ] JetBrains Mono renders properly at the reader sizes, including the bold weight.

## Phase 5

- [ ] With Wi-Fi joined, the status-bar bars follow real signal: walk away from the AP and confirm they drop.
- [ ] HTTPS GET to a public site validates the certificate. A host with a bad or expired certificate must fail, and the device clock must be correct first.
- [ ] Record internal and PSRAM free heap during a TLS fetch. Confirm the 60 KB internal floor refuses a start when low.
- [ ] Confirm Wi-Fi turns off about 60 s after leaving the last screen that held it.

## Phase 5C: Wi-Fi transfer

- [ ] Join home Wi-Fi, then Transfer > Wi-Fi transfer: PIN in big digits, "shipwright.local", status line "DRIVE  waiting". Without a joined link the screen says "Not connected to Wi-Fi".
- [ ] From a phone (including iOS Safari) open http://shipwright.local (if mDNS fails, use the IP shown under the URL). Enter the PIN; Books and Ships list.
- [ ] Upload a book and a ship from the phone: the panel line becomes "N files sent"; the file appears only after the upload completes (no `.part` left); a ship shows up in Home after leaving the screen.
- [ ] Download a book, delete a file (two taps). Five wrong PINs: page reports "Locked", the panel shows "LOCKED"; reopening the screen gives a new PIN.
- [ ] Upload a large file (50 MB+): no watchdog reset, transfer completes. Back stops the server; radio turns off about 60 s later.
- [ ] Note: the shell idle timeout is not yet suppressed while transferring (see request on shell.cpp), check it does not sleep mid-upload.

## Phase 5 group 2 (5B Wi-Fi, 5D Browser, 5F Dock, 5G Time)

- [ ] Wi-Fi app: open it from Home, confirm the scan lists your home network with plausible signal bars, join it by typing the password with the front keys, and confirm the status bar shows the Wi-Fi bars.
- [ ] Reboot, open the Wi-Fi app, and confirm the network shows "saved". Confirm Ok joins without asking for the password again.
- [ ] Hold Ok on the saved network, confirm the forget prompt, and confirm it no longer shows "saved".
- [ ] Keyboard screen on the e-paper: the "Password: <ssid>" prompt is readable and the rejection message under the text field is visible.
- [ ] Save 6 networks and join a 7th. Confirm the oldest is dropped and nothing crashes.
- [ ] Browser: with Wi-Fi joined, open Home > Browser, pick a bookmark (for example text.npr.org) and confirm the page loads over HTTPS. Repeat for 3 text sites, including a search through the address row (default DuckDuckGo lite).
- [ ] Browser: turn Wi-Fi off, reopen each visited page from Recent pages and its bookmark: it opens with "cached" on the status line; a never-visited page shows "Not connected to Wi-Fi".
- [ ] Browser: status bar shows the page title (long titles end in ...), hint bar labels sit above the matching keys, Ok opens the numbered link list, following a link and pressing Back returns to the same spot. Check the "cached" status line is legible and that it clipping the last text line's bottom edge is acceptable.
- [ ] Browser: check pages with the Reader font and line-spacing settings (Mono / Roomy and Serif / Normal) and all four text sizes. Glyphs missing from the reader fonts show as blanks; confirm that is acceptable.
- [ ] Browser: fetch a large page (a long Wikipedia article): Loading and Working frames appear, no watchdog reset, the 1 MiB input cap just truncates. Record internal and PSRAM free during the HTTPS fetch.
- [ ] Browser: type an address with the on-screen keyboard ("." and "/" are on the ?123 layer) and a search phrase; both load. Hold Ok on a bookmark deletes it; "Bookmark this page" in the Links list adds it and it survives a reboot.
- [ ] Dock: join Wi-Fi, set a real catalogue URL and confirm the catalogue loads over HTTPS (note: no Settings row for dock_url yet, set it in /data/settings.json).
- [ ] Dock: install a ship and a book; the ship appears on Home and runs, the book appears in Library.
- [ ] Dock: install over an existing ship; the row shows update before and installed after.
- [ ] Dock: pull the card or Wi-Fi mid-download and confirm no .part file is left.
- [ ] Dock: record internal and PSRAM free heap during a catalogue fetch and an install.
- [ ] Dock: check the middle dot and the busy frame render correctly on the real panel.
- [ ] Settings > Time > Set from internet: with Wi-Fi joined, the clock and RTC change to network time and the "Now" line updates.
- [ ] Settings > Time > Clock format: the top-bar clock and the sleep screen time line switch between 12-hour and 24-hour.
- [ ] After two NTP syncs at least 6 h apart, clock.drift_ppm in /data/settings.json is a plausible small number.
- [ ] Slow server: fetch from a deliberately slow HTTPS host (stalls for 20+ s on connect, headers or body) in Browser, Dock and ship.fetch. The device must not reset on the task watchdog; it should show a network error after the timeout. (Device redirect limit is 3 hops so connect plus headers stay under 30 s.)
- [ ] After a reboot, or 60+ s after the last page, follow a link in the Browser, refresh Dock, open Wi-Fi transfer and use Settings > Time > Set from internet with no manual join: each re-joins the remembered network by itself (a short pause) and only says "Not connected to Wi-Fi" when no remembered network is in range.

## Phase 5.5a

- [ ] Check on the e-ink panel that UI text (Medium 1-bit, threshold 128) and reader text at 19/22 px with the Dithered frame format look solid and not too light or thin.
- [ ] Confirm the reader opens with the subset TTFs embedded (Serif and Mono), including accents, curly quotes, dashes and f-ligatures.
- [ ] Reader: open a book, press Ok for the menu, then Chapters and Bookmarks. Check the book title in the status bar, row spacing and the key-hint labels (book/select/up/down). Hold Ok on a bookmark to delete it.
- [ ] Browser: open a page from cache (offline) and confirm the last text line sits fully above the 'cached' status line.
- [ ] Check that ship screens (Snake, Blackjack, a Lua error screen) and the Wi-Fi password keyboard are readable in JetBrains Mono at 16/20 px.
- [ ] Toggle Settings > Invert colours and check that the whole UI, including the sleep screen, is inverted and the first refresh after the toggle is a full Clean. Check that Fast page turns still work while inverted (no ghosting from a stale prev frame).
- [ ] With each Settings > Button layout (default, swap_sides, left_handed), press every side and bottom button in the reader and a menu. Check that the hint-bar labels sit above the buttons that actually trigger them.
- [ ] Settings > Time shows a "Last synced <age>" line after a sync; system screens redraw the battery percent when it changes (not more than every 30 s).
