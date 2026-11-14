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

## Phase 5.5b P3 (reliability)

- [ ] Factory reset keeps books: Settings > Reset > "Reset settings" (confirm). The device restarts; Settings are back to defaults, saved Wi-Fi networks and accounts are still there, and /books, /ships and /data/books are untouched.
- [ ] Settings > Reset > "Erase everything" (confirm): after the restart no Wi-Fi network is remembered (Wi-Fi > saved list is empty) and the books and ships on the card are all still there. Cancel and Back on the confirm dialog change nothing.
- [ ] Safe mode: power the device on while holding the two bottom keys Left and Right. Confirm "Safe mode: ships and radios off" on the status line, stock display settings (no invert, Fast off), Wi-Fi/BLE off, and that Settings > Safe mode > Ok restarts into normal mode. Confirm the combination does not interfere with Back held at boot (still boots the other firmware, also with Left+Right pressed as well).
- [ ] Check the safe-mode key combo is reachable on the real keys (the Left/Right bits are the two inner-left and inner-right bottom buttons) and that releasing them right after the boot logo is enough.
- [ ] Crash report path (no deliberate crash needed): with a core dump already in the coredump partition (any earlier panic), confirm exactly one /data/crash/<yyyymmdd-hhmmss>.txt appears after the next boot with the card in, none on later boots, and Settings > Crash reports lists it. Confirm the dump partition was not erased or written by Shipwright (read-only API only).
- [ ] Battery: with the gauge at 15 % or below and not charging, the "Battery low" dialog appears once (OK closes it). At 5 % or below the status line reads "Battery very low: radios off", Wi-Fi and BLE are off; plugging in USB lifts it. The flat-battery sleep at 3 % is unchanged.
- [ ] Charging screen: press Power while charging. The sleep screen shows a bolt, the percent and "Charging"; at 100 % it says "Charged". Without USB the sleep screen is unchanged.
- [ ] Settings > Check card with a real FAT32 card: size, free space, "FAT32" and "Passed" are right (the file system type is read from the boot sector through the raw block device: confirm exFAT cards say "exFAT"). With the card removed: "No SD card" and what to do. Fill the card nearly full: "SD card full".

## Phase 5.5b (P1 power, P2 network, P4 memory)

- [ ] P1 Power: measure awake-idle current with a USB power meter (or the Diagnostics > Power page 'Drop' reading over 1 h, hold Right on the Diagnostics screen) on battery, no USB host, Wi-Fi/BLE off, a book open and the screen static. Record mA (or %/h) with light sleep (default).
- [ ] P1 Keys in light sleep: every key (Back, Ok, Left, Right, upper and lower side keys, Power) registers instantly with no missed or doubled presses while idle on battery. Test the upper side key (GPIO0, armed as a light-sleep wake source) and Power in particular.
- [ ] P1 USB: plug USB while idle; the serial port enumerates, esptool/shipwright_flash status works, no disconnects. Diagnostics > Power shows 'Idle sleep: off: USB host' while plugged in and 'allowed' when unplugged; USB Drive mode and a Wi-Fi transfer never light-sleep.
- [ ] P1 Recovery: Back-held-at-boot rollback and manual download-mode recovery still work after the light-sleep build; no task-watchdog resets over a 1 h idle soak (light sleep chunks are at most 5 s).
- [ ] P1 CPU clock: Diagnostics > Power shows 80 MHz idle; chapter layout of a large EPUB, Lua ship callbacks and HTTPS fetches complete correctly and not much slower than before (boosted to 240 MHz); Wi-Fi and BLE stay stable at 80 MHz when idle.
- [ ] P1 /data/power.jsonl gets one line per hour of awake/sleep time (and one after waking from deep sleep), stays under 64 KB; the Power page 'Drop' estimate settles after 20-30 minutes on battery and is blank while charging.
- [ ] P1 Ship pulses: after a minute without a key press a ship using ship.every(500) (e.g. a clock ship) updates only about every 5 s; any key press restores the normal rate at once.
- [ ] P2 With a real https URL that redirects 2-3 hops (e.g. a shortlink), ship.fetch and the Dock follow it and the 30 s watchdog does not fire.
- [ ] P2 Wi-Fi modem sleep and 11 dBm TX power keep the transfer page, mDNS (shipwright.local) and fetches reliable; if not, raise TX power or use WIFI_PS_NONE while the transfer server is active.
- [ ] P2 Leave Wi-Fi transfer idle for 10 min: it shows 'stopped after 10 min idle', the radio goes off and the device can sleep. A plain page load or file listing (no upload) counts as activity.
- [ ] P4 Memory: note internal free heap and largest block (Diagnostics) and PSRAM free at Home. Enter and leave Library, Dock, Wi-Fi, Settings, the reader, the browser and a ship about 20 times each; both numbers return to within a few KiB of the start.
- [ ] P4 Static RAM ceiling: after a long session with Wi-Fi and BLE used, internal heap free stays well above the budget.h floors (ELF has 119,884 B internal DRAM static, ceiling 140,000; 83,499 B IRAM text, ceiling 100,000).
- [ ] P4 'updated N min ago' text after setting the clock: Browser cached page, Dock catalogue line and the Wi-Fi 'Scanned ...' line. With the RTC unset they fall back to plain 'cached' and '6 items'.
- [ ] P4 Library row hairlines and Lua list row hairlines and scrollbar are now solid 1-bit lines: check they are not too heavy on the e-ink panel.
- [ ] P5 USB attach during idle sleep (S4): run it at 100% charge (charger not charging, which does not mask the case) and again on battery: leave the device idle 1 min (it light-sleeps), plug in USB, and confirm the serial port enumerates within a few seconds without a key press and that `shipwright_flash.py status` works. Then recovery step 3: from idle light sleep, Power puts the device into deep sleep (the port disappears); press Power again to boot it (the boot hold keeps it awake 5 s) and run `shipwright_flash.py status` within that time. Any other key wakes it from light sleep with the same 5 s hold. Policy (sys/sleep_gate.h): after 3 s of sleep the device stays awake 1 s for USB detection, 2 s after a host/charger/radio was seen, 5 s after any key, key wake or boot.

## Phase 6

- [ ] Harbor BLE sync (6B): pair from Android Chrome and from desktop Chrome/Edge (passkey shown on the device). Send a 2 MB EPUB and record the throughput; disconnect mid-transfer and confirm the transfer resumes from where it stopped.
- [ ] Harbor BLE sync (6B): while the Harbor screen holds BLE, confirm light sleep stays off (Diagnostics > Power shows a radio reason); leaving the screen releases it.
- [ ] Coexistence: run a Harbor transfer while the browser app is fetching over Wi-Fi.
- [ ] Harbor PWA (6C): install Harbor to the home screen on Android Chrome and confirm the app icon, standalone display and offline launch (only the manifest is checked on the host).

### 6B Harbor screen and BLE HAL (hardware steps)

- [ ] 6B Build sanity: `pio run -d firmware -e x4c` links with NimBLE reduced to peripheral-only (central and observer roles undefined in `hal/esp32/nimble_psram.h`, `CONFIG_BT_NIMBLE_MAX_CONNECTIONS=1`). If the link fails or the NimBLE sources complain about the role macros, the force-included header is the place to look. Note the internal-RAM and flash cost of BLE with `Diagnostics`.
- [ ] 6B Open Home > Harbor (anchor icon). The screen shows `Shipwright-XXXX` (last two bytes of the Bluetooth MAC) and a random 6-digit passkey in big digits. The name matches what the phone's Bluetooth scan or Harbor's chooser lists.
- [ ] 6B Pairing: from Android Chrome and from desktop Chrome or Edge, connect and type the passkey. A wrong passkey must fail without exposing the files. After pairing, the screen changes to "LINKED". Reconnecting later does not ask for the passkey again (bond kept); remove the bond on the phone and confirm the passkey is asked again. Only one phone can connect at a time.
- [ ] 6B Unauthenticated access: with a generic BLE app (nRF Connect) connect without pairing, try to write to the RX characteristic and subscribe to TX: both must be refused (encryption and authentication required). Confirm the device drops an unauthenticated link.
- [ ] 6B Advertising power: with a USB power meter or the `Diagnostics > Power` drop estimate, confirm the advertising draw is small (advertising interval 1 to 1.2 s). Record mA while waiting on the Harbor screen with no link.
- [ ] 6B BLE lifetime: leave the Harbor screen with Back and confirm the device disappears from the phone's scan within a few seconds and `Diagnostics > Power` shows no radio reason; light sleep works again. Leave Harbor waiting for 10 minutes: "Harbor stopped" appears and BLE is off.
- [ ] 6B Keep-link: on the Harbor screen press Ok (hint shows `keep: on`). Press Back: the device stays discoverable and a Harbor connection still works from Home; light sleep stays off; idle sleep (deep) drops BLE and the link. Turn it off again with Ok and confirm Back then releases BLE. Record the battery drop per hour with keep-link on.
- [ ] 6B BLE never starts in safe mode or at 5 % battery or less (not charging): Harbor shows "Bluetooth is off" and the reason. At 6 % it works. Unplug the charger mid-session at 5 % and confirm the link drops cleanly.
- [ ] 6B Coexistence: join Wi-Fi, open Harbor, and confirm Wi-Fi stays connected while BLE is up (and the Wi-Fi idle timer still turns it off 60 s after its last holder). Open Wi-Fi transfer in the browser while a BLE transfer runs.
- [ ] 6B Throughput and screen: send a 2 MB EPUB; the percentage and size update about every 3 s (not on every packet) and the transfer is not slower than the same transfer with the screen showing "LINKED". Record KB/s at 247 and 512 MTU if the phone allows it.
- [ ] 6B Disconnect mid-transfer (turn off phone Bluetooth, or walk away), reconnect and PUT the same file again: it resumes from the received offset ("from" greater than 0), the file completes and opens in Library.
- [ ] 6B Sleep during a transfer: the idle timer does not put the device to sleep while a Harbor client is linked (shell hook), and the Power key still sleeps it and drops the link.

### Settings backup and restore (6G)

- [ ] 6G Settings > Backup & restore > Back up settings to card: `/data/backup/settings-<date>.json` appears on the card and contains no Wi-Fi password or account token.
- [ ] 6G Change a setting, then Restore from card (newest backup): check the confirm dialog, the restart, that the setting is back and saved Wi-Fi networks still connect.
- [ ] 6G Harbor (Android Chrome / desktop Chrome, connected): press Back up and confirm the browser downloads the newest `settings-*.json`.
- [ ] 6G Harbor: Restore from file with a backup JSON, restart the device, confirm it shows "Settings restored" once and `/data/backup/restore.json` was renamed to `restore-applied-*.json`.
- [ ] 6G Harbor: enter a Dock catalogue URL and Send, restart, confirm the Dock uses it; Send an empty value and confirm the built-in catalogue returns.
- [ ] 6G Upload a deliberately bad restore file (for example one with a `wifi.0` key): the device rejects it at boot, shows the rejected notice, renames it to `restore-rejected-*`, and changes nothing.

### Phase 6 (6D Web Bluetooth)

- [ ] 6D Web Bluetooth: pair from Android Chrome and desktop Chrome/Edge; confirm the client adopts the HELLO mtu (WebBluetoothTransport reports 23 because Web Bluetooth does not expose the MTU) and that writeValueWithoutResponse of mtu-3 byte frames is not truncated.
- [ ] 6D Send a 2 MB EPUB over Web Bluetooth and record throughput; disconnect mid-transfer and confirm resume starts from the `.part` offset.

### Phase 6 (6E Harbor feature panels)

- [ ] 6E From Android Chrome and desktop Chrome/Edge, press Connect in the Device panel, pick Shipwright-XXXX and enter the passkey; confirm the panel shows firmware, battery and free space.
- [ ] 6E Confirm the device clock and timezone were set automatically on connect (check the Clock app), including across a DST boundary if one is near.
- [ ] 6E Add a 2 MB EPUB from the Books panel; confirm the progress bar moves, the book appears on the device Library, and the throughput is acceptable.
- [ ] 6E Disconnect mid-upload, connect again and send the same file; confirm it resumes rather than restarting.
- [ ] 6E Read a book part-way on the device, then refresh Books in Harbor; confirm it shows the right percent and bookmark count.
- [ ] 6E Delete a book and a ship from Harbor; confirm they disappear from the device.
- [ ] 6E Set a real Dock catalogue URL (CORS-enabled static host), Load, and install a ship; confirm it runs on the device. Reload with the network off and confirm the saved catalogue still shows.
- [ ] 6E Upload a .lua over 128 KB and confirm Harbor refuses it with the size message.
- [ ] 6E On iOS Safari confirm the 'cannot use Bluetooth' panel appears with the Wi-Fi transfer and USB Drive alternatives and no feature panels.

## Phase 7

### 7A Clock
- [ ] Run the clock for 2 hours: check the look of the minute refresh and the drift.
- [ ] Leave it on overnight in clock mode and read the battery drop (decides the ponytail note in plan 2.6).
- [ ] Light sleep key wake on the minute-idle path: press Left or Right while it idles; the face switches without a long delay.
- [ ] With USB attached the clock still updates every minute and keys respond.
- [ ] The analog face and the 12-hour digital face read well on the panel and the digits fit.
- [ ] The Left and Right hint labels match the physical key layout.

### 7B Calendar
- [ ] With a Harbor-synced /data/calendar.jsonl, open Calendar: month dots, day list and event detail look right on the panel.
- [ ] An all-day event from Harbor lands on the right day in the device timezone.
- [ ] Hold behaviour (600 ms): Left/Right month jump, Ok back to today.

### 7C Weather
- [ ] Weather refresh over real Wi-Fi: city search, then forecast. The "Updating forecast" frame shows first, the CPU boost works during the parse, the temperature reads correctly.
- [ ] The degree sign and middle dot render in the real fonts; the 48 px weather icons are legible on the panel.
- [ ] Push weather.json from Harbor over BLE with Wi-Fi off, open Weather and confirm it shows; the stale banner appears after 12 h.

### 7D Harbor calendar and weather
- [ ] Create a Google Cloud OAuth Web client ID (authorized JavaScript origin = Harbor's hosted origin, Calendar API enabled), paste it into Harbor's Calendar panel, run "Sign in and sync" from the real hosted PWA over HTTPS and confirm events reach the device.
- [ ] Run Weather "Sync weather" and Calendar ".ics import" against the real device over BLE; the device apps show the data from /data/weather.json, /data/place.json and /data/calendar.jsonl.

### 7E Blockfall and Stocks
- [ ] Play Blockfall: left/right move, Up turns, Down drops one row, OK hard-drops, hold OK pauses, game over then OK restarts, Back and re-enter returns paused with the same board.
- [ ] Stocks: set a source (edit SOURCE in /ships/stocks.lua, or stash key src), press OK to fetch, check the chart and the "updated N min ago" line.

### 7F Timer and Reminders
- [ ] Timer wake end to end: start a 2-minute timer, press Power to sleep. At about 2:00 the screen changes by itself to "Time's up". Ok clears it; an unanswered dialog is still on screen after the idle timeout; Power wakes to Home with the dialog back.
- [ ] Measure timer-wake drift with a 60-minute timer or reminder against the BM8563 time. The code wakes delta/64 (max 90 s) early; widen the margin or calibrate if the RC oscillator is worse.
- [ ] S5 on a timer wake: Serial log or Diagnostics shows the self-test passed and boot_try back at 0. With a reminder pending, boot with Back held and confirm it still lands in CrossPoint.
- [ ] A reminder due while awake on Home shows the dialog at the due minute. Snooze 10 min returns 10 minutes later and names the original time.
- [ ] A reminder or timer due while the SD card is out: the dialog still shows and OK/Snooze work.
- [ ] Timer countdown refresh at 1 Hz: judge Fast ghosting and battery cost; if too much, refresh every 5 s while more than 5 min remain.
- [ ] Reminders title keyboard and date picker feel: held Left/Right steps (day +-7, hour +-6, minute +-15), 12 h and 24 h display.
- [ ] Confirm the X4 Classic has no audible or vibration alert, so the dialog is the only notification.

### 7G Focus
- [ ] Start a 25/5 Focus session on a task, close the app, let the device deep-sleep, and confirm it wakes at the end of the focus phase with the dialog 'Focus done: <task> - 25 min. Take a 5 min break?'. Confirm should start the break, and the session should show under Today and This week.
- [ ] After the break wakes the device, check that the 'Break over. Start the next 25 min focus?' dialog appears; Confirm starts a new focus phase, Cancel ends the cycle.
- [ ] Measure the real timer-wake drift over a full 25 min session (7F wakes up to 90 s early and re-arms; confirm the dialog lands within a few seconds of the due time).
- [ ] Power-cycle with a task list and a few logged sessions on the card, and check that /data/focus_todo.jsonl and /data/focus.jsonl read back in the Focus list and the summary.
- [ ] Check the Focus screens on the real panel for readability and refresh behaviour: the list, the minute-granularity countdown (one Fast refresh a minute) and the summary.

### 7H Time zone and settings
- [ ] Settings > Time > Time zone: the picker scrolls and on-screen keyboard search works with the real keys.
- [ ] Pick a DST city (for example London) and confirm the offset changes by itself across a real DST change (or set the RTC just before a transition).
- [ ] After choosing a city run Harbor TIME sync and confirm the clock is still correct.
- [ ] Set the manual offset fallback and confirm it clears the city.
- [ ] "Week starts on" and "Weather units" rows persist across a reboot.

### 7Z BLE
- [ ] An unpaired central is dropped after 30 s (BLE auth timeout).

## Phase 7.5
### R1 Search and library filter
- [ ] Search a large real EPUB (hundreds of chapters, over 1 MB) from the reader menu: the 'Searching chapter N of M' frames appear, the 30 s task watchdog never trips, the CPU boosts and drops back to base, and the first search on an uncached book finishes in acceptable time.
- [ ] Library: hold Ok and confirm the hold time feels right and the on-screen keyboard is readable. Type 'cafe' and 'angstrom' and confirm they find books with accented titles or authors. Back clears the filter before leaving; a 2000-book card filters without a visible stall.
- [ ] Results list: the snippet fits the two-line row, Ok jumps to the page with the match, Back returns to the keyboard with the query prefilled.
- [ ] A running search cannot be cancelled (blocking loop): note whether long searches need an abort key.
- [ ] Panel ghosting after the search Working frame and after the jump to the result page.

### R2 Dictionary and word select
- [ ] Reader menu > Look up a word: the cursor box sits exactly over the drawn word on the real panel; Ok on a word shows its definition from a real StarDict dictionary on the card (/dict).
- [ ] Dictionary screen: paging with Left/Right is readable, Ok cycles dictionaries when two are installed, and the choice survives a reboot (key dict.name).
- [ ] A large StarDict index (tens of MB) opens without a watchdog trip and the first lookup finishes in acceptable time.

### R4 Reading stats
- [ ] Read for a few minutes, leave the book, open Home > Stats and check the session time, pages and book title are plausible. Check the day boundaries with a non-UTC time zone.

### R5 Landscape reading
- [ ] Reader menu > Landscape on: the text is upright, nothing is clipped at the 800x480 edges, and the top and hint bars span the full width. Check the 'landscape-flip' variant (set reader.orientation via Harbor settings) is upright with the device held the other way up and suits left-handed holding.
- [ ] In landscape, Right moves to the next page and Left to the previous one; decide which button edge feels natural and swap the key mapping in apps/reader.cpp if not.
- [ ] Switch orientation mid-chapter and check the same sentence stays on screen, and again when switching back.
- [ ] Check the hint-bar legend in landscape (labels sit in key order along the bottom, not above the physical buttons) and decide if acceptable.
- [ ] Every other screen (home, library, settings, etc.) stays portrait after leaving the reader in landscape.
- [ ] Look up a word is portrait only: confirm the menu row shows 'portrait' in landscape and does nothing.

### R6 Files
- [ ] Files: open from Home on a real card. Folders and files list, item counts show, and the free space in the status line matches the card.
- [ ] Delete a folder with files and subfolders on the real card. Confirm hal::fs::remove removes empty directories on the device (SdMan.remove); if not, folder delete fails with 'Card error'.
- [ ] Hold Ok (about 0.6 s) on a folder opens its menu. Delete, rename and move a file, create a folder. The Working frame appears for a big folder delete and the device does not reset.
- [ ] Browse /data and confirm the lock badge. Deleting a /data file asks twice; /data itself offers no Delete, Rename or Move. Use a throwaway file, not real settings.
- [ ] A folder with more than 300 entries shows the first 300 and the status line shows 'N of M+'. A long file name (over 111 bytes) is shown cut and offers no actions.
- [ ] Rename with the on-screen keyboard to a name with spaces and a dot; the card reads back on a PC.


### R3 Highlights and notes
- [ ] Highlights: in a book, menu > Look up a word, hold Ok on a word, move, short Ok; choose Highlight or Add note. Page shows underlines after reopen.
- [ ] Menu > Highlights & notes: list shows count, jump-to lands on the right page, edit and delete work, export writes /data/books/<id8>/notes.md (check it over USB or Dock).
- [ ] Underline overlay does not appear in the file browser or another book after leaving the reader.
- [ ] Landscape: selection is portrait only; confirm no underlines show in landscape.

## Phase 8
- [ ] On a book with many chapters, press Back during an in-book search and confirm the results show 'Search stopped' and that Back does not also leave the results.
- [ ] In Files, deleting /cache or /books should show the extra 'Main folder' confirm. Moving a file out of /data into /ships should show the 'Move system item' confirm.
- [ ] Select mode (menu, Look up a word) should show the 'back, select, prev, next' hints, and 'cancel, done' once a range is extending.
- [ ] Open the Wi-Fi password, Browser URL, Reminders, Focus and Settings keyboards in turn and confirm the shared keyboard starts clean each time.
- [ ] 8A: With a GitHub OAuth app client ID built in (-DSHIPWRIGHT_GITHUB_CLIENT_ID): Settings > Connections > Sign in with GitHub shows the QR and user code; approving on a phone stores acct.github and the row appears (optional path; Harbor token push is the primary path).
- [ ] 8A: Confirm the QR code of https://github.com/login/device scans from the e-ink screen at normal viewing distance.
- [ ] 8A: Remove an account from Connections and confirm SECRET_LIST in Harbor no longer lists it.
- [ ] 8A: Without a client ID build, the Connections screen reads 'Add a token in Harbor'.
- [ ] 8C: Send a page from a terminal with shipwright-page (or curl to {base}/{topic}), then open Pages > Check now. The page should appear, marked new.
- [ ] 8C: Answer a choice page on the device and confirm the agent receives {"v":1,"re":...,"choice":...} on {topic}-r.
- [ ] 8C: Switch Wi-Fi off, answer a page, then turn Wi-Fi on. Check now should deliver the queued answer (status shows 'N answers waiting to send' until then).
- [ ] 8C: Turn Auto-check on, leave the device awake for 15 minutes, send a page, and confirm the unread count goes up (shell background_tick hook).
- [ ] 8E: Export the topic from Harbor, then run `shipwright-page ask "Test?" --choices yes,no --wait 900` from a terminal, answer on the device, and confirm the CLI prints the answer.
- [ ] 8R: News: add a real feed from Manage feeds with the keyboard (Home > News or Settings > News feeds), then Refresh over Wi-Fi. Confirm headlines appear with source and age, and that Wi-Fi off still shows the saved list.
- [ ] 8R: Open a headline with Ok and confirm the Browser loads the article, and that Back returns to the News list with the same row selected.
- [ ] 8R: Try an HTTPS feed with a large body (a few hundred KB) and confirm the refresh does not trip the watchdog, internal memory stays above the 60 KB floor, and the CPU returns to base clock after.
- [ ] 8R: Push /data/feeds.json from Harbor (or by SD card) including one bad entry, and confirm only the valid feeds appear in Manage feeds.
- [ ] 8R: Check that non-ASCII headlines (accents, curly quotes) render legibly in the subset reader fonts, and note any missing glyphs.
- [ ] 8B/8D: Send a GitHub token from Harbor, confirm it is listed without the token, and run the GitHub ship (copy github.lua from the Dock catalog to /ships first). Confirm a ship.link request opens Connections.
- [ ] 8D: Run Set up Pages in Harbor, copy the snippet, run `shipwright-page ask` from a terminal, answer on the device.
- [ ] 8D: Send Wi-Fi credentials from Harbor and join that network on the device.
- [ ] 8D: Add a news feed in Harbor, open News on the device and refresh.
- [ ] 8D: Change the lock screen preferences in Harbor, restart the device and see them applied (the panel sends lock.mode, lock.every and lock.quiet, the keys apps/lockscreen.cpp and sys/quietwake.cpp read).
- [ ] 8X: Send a page with `shipwright-page ask "Deploy?" --choices yes,no --thread t1`, open Messages, confirm it shows as a received bubble, answer 'yes' from the quick-reply list, and confirm the CLI prints 'yes'.
- [ ] 8X: Messages with Wi-Fi off: type a reply, confirm 'Saved. Will send when online'. Turn Wi-Fi on, press refresh (Left), confirm the reply reaches the agent and 'updated just now' shows.
- [ ] 8X: Companion: with a reminder due within 24 hours, an event today and a cached forecast with rain, confirm each shows one row with the right icon and that Ok opens the matching app.
- [ ] 8X: Check that Messages bubbles, side-key scrolling, and the outlined versus filled boxes look right on the real panel, in portrait.
- [ ] 8G: In Harbor, create a Google OAuth web client ID with the Gmail API and Drive API enabled and Harbor's page address as an authorized JavaScript origin. Open the "Gmail and Drive" panel, sign in, press Send Gmail and Send Drive, then open Gmail and Drive on the device. Check the rows (subject or name, then sender or type, size and age), the detail screens and the status line "N messages · updated N min ago".
- [ ] 8G: Confirm the device made no connection to Google (Gmail and Drive work with Wi-Fi off) and that no token appears in any /data file.
- [ ] Integrator: confirm the new Home rows (Messages, Companion, Gmail, Drive) open without an SD card and their icons look right.
- [ ] 8L: Settings > Lock screen: pick News headlines (add a feed first) and a saved Wi-Fi network, press Power to sleep, and confirm the lock page appears with the footer 'updated ... · NN%'.
- [ ] 8L: Wait one interval (use 10 min) and confirm the screen changes by itself with no launcher flash. Check that /data/power.jsonl gained a line with "wake":"lock".
- [ ] 8L: Quiet-wake refresh type: confirm the refresh on each timed wake is a clean (full-flash) refresh with no ghosting. Fast cannot be used after a deep-sleep reboot until the display HAL keeps its baseline.
- [ ] 8L: S5 on device: after several quiet wakes, press Power and confirm Home opens normally and the boot count (sw.boot_try) is 0. Hold Back while a quiet wake happens and confirm the other firmware boots.
- [ ] 8L: Press Power during a quiet wake (while the screen is refreshing or fetching) and confirm the normal Home appears and the device does not go straight back to sleep.
- [ ] 8L: Sleep with the reader open, let one quiet wake pass, then press Power. Confirm the book reopens at the saved page (resume slot intact).
- [ ] 8L: GitHub page: link GitHub (Connections or a token pushed from Harbor), pick GitHub issues, and confirm the issues appear after a wake. Confirm the footer says 'offline' with Wi-Fi switched off.
- [ ] 8L: Weather page: set a place in the Weather app and confirm the page shows the current temperature and four days after a wake (hourly by default).
- [ ] 8L: Current book page: read a book that has a cover, sleep, and confirm the cover, title and progress bar show. Check that /cache holds only one lock_cover_*.sbm.
- [ ] 8L: Battery under 20 %: confirm quiet wakes skip the fetch and the footer says 'offline'. Enable Quiet hours, check there is no wake-up fetch between 22:00 and 07:00, and that Ship art mode behaves exactly as before.
- [ ] 8L: Measure battery life with a 30 min live page against Ship art over a day, and compare with Diagnostics > Power.
- [ ] 8L: Harbor lock screen panel: choose a mode, interval and quiet hours, send, restart, and confirm the device applies them (a backup taken afterwards must also restore in Harbor without unknown_key).

## Phase 8.5

- [ ] N2 Coin: toss on the real panel. The Fast-refresh spin frames must not leave ghosting, and the Clean refresh on landing must leave the result face crisp.
- [ ] N2 Coin: esp_random is only a true RNG while Wi-Fi or BT runs. Check that consecutive tosses look random with radios off (the microsecond timer is mixed in).
- [ ] N2 Coin: the built-in Coin ship's art is written to /ships/art by Home on first scan. Confirm the art files exist, or install Coin from Dock.
- [ ] N2 Coin: check the 300x300 coin art is legible and fits the content area between the chrome bars.
- [ ] N2 Coin: confirm the picture loader reads /ships/art/<name>.sbm from the SD card at normal speed and frees its buffer when leaving the ship.
- [ ] N4 Pages: Harbor > Pages > Set up Pages over BLE on the real device. It must succeed and show the 43-character key once. Reconnect and confirm SECRET_LIST shows Pages without any key.
- [ ] N4 Pages: export the snippet (with SHIPWRIGHT_PAGE_KEY) and run `shipwright-page ask "Deploy?" --choices yes,no` against public ntfy.sh. Open the topic in a browser or the ntfy app and confirm the body is only an envelope ({"v":2,...}) with no readable title or text. The device shows the decrypted page and the CLI prints the answer. Open the `<topic>-r` topic and confirm the reply is an envelope too.
- [ ] N4 Pages: run `curl -d '{"v":1,"title":"Forged"}' https://ntfy.sh/<topic>` from a second terminal. The device must not show it (plaintext refused when a key is set). Post a plaintext reply to `<topic>-r` while an `ask` waits; the CLI must ignore it.
- [ ] N4 Pages: set up Pages without a key (older Harbor or a hand-made secret) and confirm plaintext pages still work.
- [ ] N4/N6 Quiet hours: the default shows On, 23:00 to 07:00 in Settings > Lock screen > Quiet hours, and no wake happens inside the window. Edit the times, sleep, and check on the power log that the next wake lands at the edited end time.
- [ ] N4 Low battery: with the battery below 20 % (unplugged) and a live lock screen mode, after sleeping confirm no timer wake is armed (no wake overnight). Plug in, sleep again, confirm wakes resume.
- [ ] N4 Skipped wake (for example Wi-Fi off) with a live lock screen mode: the panel shows the cached page with the offline footer after a single refresh.
- [ ] N4 Pages auto-check on: keep reading while the 15 minutes pass. Page turns must not stall, and the check runs after you leave the reader.
- [ ] N5 Fresh install without /data/settings.json: the reader opens in Serif with Normal line spacing and Settings shows Font Serif and Line spacing Normal; an existing settings.json with mono/roomy keeps them.
- [ ] N5 Card with no /data/feeds.json: News shows the 9 preset feeds (3 Indian, 3 world, 3 tech) and a headline fetch over Wi-Fi works; delete all feeds, reboot, and the list stays empty.
- [ ] N5 Stocks shows the 7 default symbols (^NSEI, ^BSESN, RELIANCE.NS, TCS.NS, HDFCBANK.NS, INFY.NS, ICICIBANK.NS) and says to set a data source until one is stored; with a working proxy URL the ^ symbols fetch correctly.
- [ ] N5 After pushing the repo and running pages.yml once: Harbor loads at https://sksenapati007.github.io/shipwright/, installs as a PWA, works offline, and its default Dock catalogue lists the 6 ships; the device Dock default URL fetches the same catalogue.
- [ ] N5 Harbor Books against a real device: open a sub-folder, upload an EPUB into it and into a new sub-folder, and confirm the reader finds those books.
- [ ] N5 Create the Google OAuth client ID with docs/guides/GOOGLE-CLIENT-ID.md using the GitHub Pages origin and confirm Calendar, Gmail and Drive sign-in work.
- [ ] N6 Wi-Fi password entry: the masked password can be revealed and hidden again, and the keyboard feels right on the panel.
- [ ] N6 Quiet hours picker: open Settings > Lock screen > Quiet hours, change From and To in 15 minute steps, and confirm the values persist after a restart.
- [ ] N6 Connect folder: pin an item from Connect to Home, confirm Back returns to Connect, and that each Connect screen's hint bar says 'back'.
- [ ] N6 Diagnostics: confirm the hint bar and chrome look right on the real panel.
- [ ] N6 Quiet hours default: a fresh install shows Quiet hours On.
- [ ] N1 Now Reading: with a book open recently, check the cover, progress and times on the panel; Left opens Settings on the Reading group; Back opens the reader menu.
- [ ] N1 Reading Stats: boxed All Books, Time of Day and Day of Week panels are legible and aligned on the real panel.
