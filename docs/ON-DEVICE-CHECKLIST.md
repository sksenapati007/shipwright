# On-device checklist

You run these checks. Agents never touch the device.

How to use this list:

- Do the sessions in order. Do not skip a session.
- Tick each box. Write a short result next to every item that says "record".
- Run every command from the repo root with the venv active.
- Read `RECOVERY.md` before Session 1. Keep it open.

Paths on the author's Mac:

| What | Path |
|---|---|
| Repo | `/Users/admin/Documents/snailos-rea/shipwright` |
| Serial port | `/dev/cu.usbmodem1101` |
| Existing backup | `/Users/admin/Documents/snailos-rea/backup/x4s3-backup-1.bin` |
| Venv | `.venv` (Python 3.12) |
| Bring-up image | `dist/shipwright-x4c-bringup.bin` |
| Full image | `dist/shipwright-x4c.bin` (made by `scripts/release.sh`) |

Setup for every session:

```
cd /Users/admin/Documents/snailos-rea/shipwright
source .venv/bin/activate
python -m pip install -r tools/requirements.txt
ls /dev/cu.usbmodem*
```

Keep the device awake when you look for the port. Close miniterm before you run the installer.

## Session 1: read-only check, backup, download mode, bring-up install

Goal: prove the installer is safe on your unit. This session installs only the small bring-up image.

### 1.1 Look at CrossPoint first (no write)

```
python -m serial.tools.miniterm /dev/cu.usbmodem1101 115200
```

- [ ] Reboot CrossPoint. Find the line `[XTDET] X4C:`. Record the controller id. Quit miniterm.

### 1.2 Read-only preflight

```
python tools/shipwright_flash.py --port /dev/cu.usbmodem1101 check
```

- [ ] The command exits 0. It writes nothing.
- [ ] Expected values: ESP32-S3, 16 MB flash, 8 MB PSRAM, all eFuse security fields 0, partition table MD5 valid, app0 holds CrossPoint x4c, app1 holds the C3 image, live bank app0.
- [ ] The live bank has the board tag `CROSSPOINT-BOARD-V1:x4c;`.
- [ ] The preflight parses the real esptool output (flash-id, get-security-info, read-mac, eFuse summary). If it misparses, save the exact output.
- [ ] Record how long `check` takes. If it is too slow, hash only the first and last chunks (see the ponytail note in `ptable.inspect_bank`).

### 1.3 Verified backup

```
python tools/shipwright_flash.py --port /dev/cu.usbmodem1101 backup --verify-existing /Users/admin/Documents/snailos-rea/backup/x4s3-backup-1.bin
python tools/shipwright_flash.py --port /dev/cu.usbmodem1101 backup
```

- [ ] The first command passes, or it names the one region that differs. Record which.
- [ ] The second command makes a fresh double read (two reads, equal chunk hashes). It stores the file under `backups/`. Record the time at the default baud (460800). Try 921600 with `--baud`.
- [ ] Copy the new backup to a second place. Keep both files.

### 1.4 Manual download mode (non-destructive re-check)

RECOVERY.md step 4 is already verified by the owner. This is a harmless second look.

- [ ] Hold the upper side key (GPIO0) while the chip takes a hardware reset.
- [ ] Run `python tools/shipwright_flash.py --port /dev/cu.usbmodem1101 check`. It must work.
- [ ] Reset the device. CrossPoint boots normally.
- [ ] Record: works or does not work.

### 1.5 Bring-up install

```
python tools/shipwright_flash.py --port /dev/cu.usbmodem1101 install dist/shipwright-x4c-bringup.bin
python tools/shipwright_flash.py --port /dev/cu.usbmodem1101 status
```

- [ ] The installer targets app1 only. CrossPoint stays in app0.
- [ ] Each 1 MB piece is verified. The installer writes otadata seq 6, sector 1, state NEW, then hard-resets.
- [ ] esptool accepts `--after no-reset` between operations. The last `read-mac --after hard-reset` starts the new firmware.
- [ ] `status` shows the new bank selected.

### 1.6 Bring-up firmware behaviour

- [ ] Diagnostics screen matches reality: Firmware 0.0.1, bank app1 (running), controller name and VER id, battery percent and mV, RTC time, SD state, heap and PSRAM free and largest, NVS free entries. Record all values.
- [ ] Serial log shows 7 `selftest probe` lines (panel, refresh, rtc, gauge, keys, heap, psram). Then `selftest probe keys: ok` and `selftest result: PASS` about 5 s after boot.
- [ ] Record whether the bootloader moves otadata from NEW to valid after the self-test (rollback support).
- [ ] Key tester: Back, Ok, Left, Right, Prev (upper side, GPIO0), Next (GPIO7) and Power each light while pressed. Last shows the key.
- [ ] Hold Ok 0.6 s. The tier timing runs. Record busy ms for Deep, Clean, FastSafe and Fast.
- [ ] A Fast refresh after the 3 s controller sleep shows no full flash and no ghosting. If it does, set `PANEL_IDLE_SLEEP_MS=0`.
- [ ] The screen is upright. If not, adjust `UI_ORIENTATION`.
- [ ] Battery percent, mV and charging flag are plausible. The gauge (0x63) answers.
- [ ] RTC (0x51) answers. The time holds across a sleep.
- [ ] SD mounts. Unmount then mount works.
- [ ] Record heap: free internal heap and PSRAM after start. Update `INTERNAL_HEAP_ASSUMED` in `budget.h`.
- [ ] Record NVS free entries. Check that a full 20 KB shared NVS makes `set()` return false.
- [ ] Hold Power 0.6 s to deep-sleep. Press Power to wake. The wake press does not register as a key.
- [ ] The panel rail latch (GPIO1) holds in deep sleep. No GPIO0 wake source is armed.
- [ ] USB-Serial/JTAG enumerates after a hard reset and after a deep-sleep wake.
- [ ] EPD pin table matches the board. BUSY is GPIO18. No Shipwright code touches GPIO19 or GPIO20.
- [ ] Display uses the stock SDK waveforms only. No tuning.
- [ ] Check each S6 limit in `display/limits.h` against the SSD1677 datasheet. Record the page numbers. The stricter value wins.
- [ ] Measure TLS internal-heap use (`CONFIG_MBEDTLS_EXTERNAL_MEM_ALLOC` is not set; see `BUILD-FACTS.md`).

### 1.7 Rollback, revert and reinstall

```
python tools/shipwright_flash.py --port /dev/cu.usbmodem1101 revert
python tools/shipwright_flash.py --port /dev/cu.usbmodem1101 install dist/shipwright-x4c-bringup.bin
```

- [ ] Wake the device with Back held. The other firmware (CrossPoint) boots.
- [ ] `revert` writes only otadata (seq 7, sector 0, VALID). CrossPoint boots.
- [ ] A second `install` works. Shipwright boots and confirms.
- [ ] Never hold the upper side key while the device restarts in normal use. If the screen is dead after such a restart, run `status`. It resets the chip.

### 1.8 Results to send back after Session 1

- [ ] Controller and VER id.
- [ ] Busy ms for each refresh tier.
- [ ] `check` and `backup` timing and baud.
- [ ] Download-mode re-check result.
- [ ] NEW to valid result from the serial log.
- [ ] Heap and PSRAM numbers.
- [ ] Any exact esptool or espefuse output the preflight misparsed.

`budget.h`, `board.h` and `RECOVERY.md` are corrected from these results.

## Session 2: full install and update paths

Goal: install the full image and test every way to update and go back. Start only after Session 1 is complete.

Build the full image first. Use `scripts/release.sh`. It puts the image and its sha256 in `dist/`.

### 2.1 Full install over USB

```
python tools/shipwright_flash.py --port /dev/cu.usbmodem1101 install dist/shipwright-x4c.bin
```

- [ ] Shipwright boots to Home and passes the self-test. The boot is confirmed. `sw.boot_try` is 0.
- [ ] Home lists Snake, Blackjack, Blockfall and Coin after first boot (built-ins are written to `/ships` when absent).
- [ ] Home with no SD card shows "No SD card". Settings still opens.
- [ ] Hold Back at boot. CrossPoint boots.

### 2.2 Revert and reinstall

- [ ] Run `revert`. CrossPoint boots.
- [ ] Run `install dist/shipwright-x4c.bin` again. Shipwright boots.

### 2.3 USB reinstall while Shipwright is live

- [ ] With Shipwright running, run `install dist/shipwright-x4c.bin` again over USB.
- [ ] The installer writes the spare bank only. CrossPoint survives. Run `revert` to confirm.

### 2.4 SD update

- [ ] Copy `dist/shipwright-x4c.bin` to the card as `/update/shipwright.bin` and `dist/shipwright-x4c.bin.sha256` as `/update/shipwright.bin.sha256` (only the first 64 hex characters are read, so the name inside does not matter).
- [ ] Open the Update app. It checks sha256 and the image before any write.
- [ ] A fallback-replacement confirm appears when the other bank lacks a Shipwright marker. Accept it for this test.
- [ ] The update finishes. The new bank boots with state NEW and then confirms.
- [ ] "Boot other firmware" works when the other bank is valid. It refuses when the other bank is invalid.
- [ ] Corrupt a copy of the file. The Update app refuses it and writes nothing.
- [ ] Pull power in the middle of a write. The running bank stays selected. Shipwright (or CrossPoint) still boots.

### 2.5 Update from Dock

- [ ] Join Wi-Fi. Open Update and choose the Dock `firmware` entry.
- [ ] The download is verified. No `.part` file stays on the card.

### 2.6 Safe mode

- [ ] Power on while you hold Left and Right (the two inner bottom keys). The status line shows "Safe mode: ships and radios off". Display settings are stock (no invert, Fast off). Wi-Fi and BLE are off.
- [ ] Releasing the keys right after the boot logo is enough.
- [ ] Settings > Safe mode > Ok restarts into normal mode.
- [ ] Back held at boot still boots the other firmware, also with Left and Right held.

## Session 3: core OS, display, power, USB drive

### 3.1 Display and UI

- [ ] UI text (1-bit Medium) and reader text at 19 and 22 px look solid, not thin.
- [ ] Chrome: the four hint labels sit under the front keys (Back, Ok, Left, Right). If not, reorder `KEY_SLOTS` and adjust `slot_center_x` in `firmware/src/ui/chrome.cpp`.
- [ ] Status bar: JetBrains 16 and 20 px text is crisp. Wi-Fi bars, battery fill and bolt render at 480 px.
- [ ] 14 px small text, hairline separators, the dimmed background behind a dialog and gray card suits are legible.
- [ ] Tile grids up to 32x32 (14 px) are readable. Digit cells need 16 px or more.
- [ ] QR codes scan from the panel. Ship art (.sbm) renders upright.
- [ ] Keyboard: key size, dither background, 600 ms hold for alternates, hold Delete to clear all. The masked password can be shown and hidden.
- [ ] Home: pin marker, chevrons, inverted selection row, 12-row view and item icons read well. Right pins, Left goes up.
- [ ] Row hairlines in Library and Lua lists are not too heavy.
- [ ] Settings > Invert colours: the whole UI and the sleep screen invert. The first refresh is a full Clean. Fast page turns show no ghosting.
- [ ] Settings > Button layout (default, swap_sides, left_handed): in the reader and a menu, hint labels sit above the keys that trigger them.
- [ ] Settings > Fast ink > Calibrate: record the four tier timings. No keeps `disp.fast` at 0. Yes gives Fast refresh after the next wake and a sharp sample.
- [ ] Learned busy ms per controller and tier are stored in NVS `sw_disp`. The busy window [expected/3, expected*3] does not false-trigger.
- [ ] Display deadline: a stuck refresh drives RST low, the device restarts, and `fault_latched()` is true next boot. Do not force a hang unless you want to.
- [ ] Diagnostics: nothing overlaps the hint bar. Chrome looks right.
- [ ] Settings > Reading: Font and Line spacing persist across a reboot. A fresh install defaults to Serif and Normal. An existing `settings.json` with mono and roomy keeps them.
- [ ] JetBrains Mono renders at reader sizes, including bold.
- [ ] Settings > Time zone: picker scrolls. Keyboard search works.

### 3.2 Sleep and wake

- [ ] Short Power press: sleep screen, panel sleep, SD unmount, deep sleep. Power wakes to Home with no phantom key.
- [ ] Idle timeout sleeps at 2, 5, 10 and 30 min and never within 30 s of boot.
- [ ] With a USB host and "Stay awake on USB" on, the device stays awake. With it off, it sleeps.
- [ ] Resume: sleep from Settings or Diagnostics. The device returns to that screen on wake.
- [ ] Sleep screen (Power, idle, flat battery): art, quote, "just ship it!", time and battery are legible after a Clean refresh. The idle variant says "Idle. Press Power to wake". The flat variant shows art and the charge message only.
- [ ] Boot below 3% battery shows "Battery flat" and sleeps again after the self-test confirms.
- [ ] Charging screen: press Power while charging. It shows a bolt, the percent and "Charging". At 100% it says "Charged". Without USB it is unchanged.
- [ ] Battery low: at 15% or below, not charging, the "Battery low" dialog shows once. At 5% or below the status line reads "Battery very low: radios off" and Wi-Fi and BLE are off. USB lifts it.

### 3.3 Power and light sleep

- [ ] Measure awake-idle current with a USB power meter (or Diagnostics > Power "Drop" over 1 h; hold Right on Diagnostics). Battery, no USB host, radios off, a book open. Record mA or %/h.
- [ ] Every key registers at once in light sleep with no missed or doubled presses. Test the upper side key (GPIO0) and Power in particular.
- [ ] Plug USB while idle. The port enumerates. `status` works. No disconnects.
- [ ] Diagnostics > Power shows "Idle sleep: off: USB host" when plugged and "allowed" when unplugged. USB Drive and Wi-Fi transfer never light-sleep.
- [ ] USB attach during idle sleep (S4): at 100% charge with the charger not charging, and again on battery. Leave idle 1 min. Plug USB. The port enumerates in a few seconds with no key press. `status` works.
- [ ] Recovery step 3: from idle light sleep, Power gives deep sleep and the port disappears. Press Power again. The 5 s boot hold keeps the device awake. Run `status` in that time. Any other key wakes from light sleep with the same hold.
- [ ] No task-watchdog resets over a 1 h idle soak.
- [ ] Back-held rollback and manual download mode still work after the light-sleep build.
- [ ] CPU clock: Diagnostics > Power shows 80 MHz idle. Large EPUB layout, Lua callbacks and HTTPS finish correctly (boost to 240 MHz). Wi-Fi and BLE stay stable at 80 MHz.
- [ ] `/data/power.jsonl` gets one line per hour and one after deep-sleep wake. It stays under 64 KB. The Drop estimate settles in 20 to 30 min on battery and is blank while charging.
- [ ] After a minute without a key, a ship with `ship.every(500)` updates about every 5 s. Any key restores the normal rate.

### 3.4 USB drive

- [ ] `usb_host_present()` is true with a PC and false on a bare power bank.
- [ ] Home > Transfer opens the menu (needs a card). USB drive shows a confirm screen. The panel updates Waiting and Connected.
- [ ] The card mounts on the PC.
- [ ] Eject on the PC: the reader restarts and the serial port comes back.
- [ ] Back, pulled cable (180 s suspend) and I/O error each restart the device and return the port to USB-Serial/JTAG.
- [ ] A failed start (no card) shows the error. The card is usable afterwards.
- [ ] After USB Drive, a reset lands on USB-Serial/JTAG (`setup()` clears the PHY-select bits first).
- [ ] Task watchdog: a temporary test build with `for(;;){}` in the app loop restarts the device in about 30 s. The port returns as USB-Serial/JTAG. Calibrate and Diagnostics tier timing do not trip it.

### 3.5 Reliability

- [ ] Settings > Reset > "Reset settings": defaults return. Saved Wi-Fi and accounts stay. `/books`, `/ships` and `/data/books` are untouched.
- [ ] Settings > Reset > "Erase everything": no Wi-Fi network is remembered. Books and ships stay. Cancel and Back change nothing.
- [ ] Crash report: with an earlier core dump present, exactly one `/data/crash/<yyyymmdd-hhmmss>.txt` appears at the next boot. None on later boots. Settings > Crash reports lists it. Shipwright does not erase or write the dump partition.
- [ ] Settings > Check card with a FAT32 card: size, free space, "FAT32" and "Passed" are right. An exFAT card says "exFAT". No card says "No SD card" and what to do. A nearly full card says "SD card full".
- [ ] Memory: note internal free heap and largest block (Diagnostics) and PSRAM free at Home. Enter and leave Library, Dock, Wi-Fi, Settings, the reader, the browser and a ship about 20 times each. Both numbers return to within a few KiB.
- [ ] After a long session with Wi-Fi and BLE, internal heap stays above the `budget.h` floors. The ELF has 119,884 B static DRAM (ceiling 140,000) and 83,499 B IRAM text (ceiling 100,000).
- [ ] Relative-time text ("updated N min ago") shows after the clock is set. Without an RTC time it falls back to plain "cached" and "6 items".
- [ ] Settings backup: "Back up settings to card" writes `/data/backup/settings-<date>.json` with no Wi-Fi password or token. Change a setting, restore the newest backup, confirm the dialog and restart, and check that the setting is back and Wi-Fi still connects.
- [ ] A restore file with a bad key (for example `wifi.0`) is rejected at boot with a notice. It is renamed `restore-rejected-*` and nothing changes.

## Session 4: reader, library, files

- [ ] Open 3 real EPUBs (one image-heavy, one over 5 MB) and a TXT. First open shows the cover while chapter 1 paginates, then page 1. A second open resumes on the saved page.
- [ ] The three embedded reader fonts load ("Reader fonts missing" never shows). Accents, curly quotes, dashes and f-ligatures render.
- [ ] Time first-open pagination and cached reopen for each book. Note the big one.
- [ ] `/cache/books/<id8>/` is created. A layout change prunes old `s0000-*.fibp` files.
- [ ] Judge footer legibility and the 40 px footer band. Choose the final 4 text sizes (placeholders 16, 19, 22 and 26 px).
- [ ] Image dithering looks right on an image-heavy EPUB.
- [ ] Ghosting is acceptable at the default `clean_every` (8) and after you change it. Pick the final default.
- [ ] Page turns: Next and Right go forward, Prev and Left go back, across chapters. Back returns to Library. Ok opens the menu.
- [ ] Menu: chapter jump (including an anchor entry), 2 bookmarks, bookmark jump. Hold Ok on a bookmark deletes it. The 600 ms hold feels right.
- [ ] Change all 4 sizes and toggle justify. The same sentence stays on the page.
- [ ] `/data/books/<id8>/state.json` has progress and bookmarks and no `.tmp`. Pull power mid-read. The book reopens at the last turned page.
- [ ] A broken or DRM EPUB shows "Cannot open book". Back returns to Library with no crash.
- [ ] Sleep while reading, then wake. The reader returns to the same page. Back goes to Home.
- [ ] Library: scan a card with hundreds of books and time it. A card with 1000+ books shows "Scanning..." and the watchdog does not trip. Rows (2 lines, icon, frame) are legible. Accented titles render.
- [ ] Library filter: hold Ok. The hold time feels right. Type "cafe" and "angstrom". They find accented titles. Back clears the filter first. A 2000-book card filters with no stall.
- [ ] In-book search on a large EPUB (hundreds of chapters, over 1 MB): "Searching chapter N of M" shows, the watchdog never trips, the CPU boosts and drops back. Back stops the search and shows "Search stopped" without leaving the results. Results fit the 2-line row. Ok jumps to the match. Back returns to the keyboard with the query filled.
- [ ] Dictionary: Look up a word. The cursor box sits over the drawn word. Ok shows the definition from a real StarDict dictionary in `/dict`. Left and Right page. Ok cycles dictionaries. The choice survives a reboot (`dict.name`). A large index (tens of MB) opens with no watchdog trip.
- [ ] Select mode shows "back, select, prev, next" and then "cancel, done" once a range extends.
- [ ] Highlights and notes: hold Ok on a word, move, short Ok, choose Highlight or Add note. Underlines show after reopen. Menu > Highlights & notes lists, jumps, edits and deletes. Export writes `/data/books/<id8>/notes.md`. Underlines do not show in Files or another book. No underlines in landscape.
- [ ] Stats: read a few minutes, then open Home > Stats. Time, pages and title are plausible. Day boundaries are right in a non-UTC zone.
- [ ] Now Reading: with a recent book, cover, progress and times show. Left opens Settings > Reading. Back opens the reader menu. Reading Stats panels are legible and aligned.
- [ ] Landscape: menu > Landscape on. Text is upright, nothing clips at 800x480, the bars span the full width. Check "landscape-flip" (`reader.orientation` via Harbor). Right is next page, Left is previous. Decide if the key mapping in `apps/reader.cpp` needs a swap. Switching mid-chapter keeps the sentence. Hint labels sit in key order along the bottom. Other screens stay portrait. "Look up a word" shows "portrait" in landscape and does nothing.
- [ ] Files: open on a real card. Folders and files list with counts. Free space matches the card.
- [ ] Files: delete a folder with files and subfolders. If empty-directory removal fails, the error is "Card error".
- [ ] Files: hold Ok (0.6 s) on a folder for its menu. Delete, rename, move, create folder work. A big delete shows "Working" and does not reset.
- [ ] Files: `/data` shows a lock badge. Deleting a `/data` file asks twice. `/data` itself offers no Delete, Rename or Move. Use a throwaway file. Deleting `/cache` or `/books` shows the "Main folder" confirm. Moving a file out of `/data` into `/ships` shows "Move system item".
- [ ] Files: a folder over 300 entries shows 300 and "N of M+". A name over 111 bytes is cut and offers no actions. Rename to a name with spaces and a dot. A PC reads it back.
- [ ] Open the Wi-Fi password, Browser URL, Reminders, Focus and Settings keyboards in turn. The shared keyboard starts clean each time.

## Session 5: ships and the Lua runtime

- [ ] Run `drydock/skill/examples/bench.lua`: copy it to `/ships`, open Bench, press OK, run 20 pulses at each size (Up doubles: 50,000 / 100,000 / 200,000 / 400,000). Record Seconds, "Iterations per second" and serial `iterations/pulse N`. Use them to tune `budget::LUA_INSTRUCTIONS_PER_CALLBACK` (worst callback under about 250 ms). No error screen at 400,000.
- [ ] Per-object `psram_alloc` is fast enough on real PSRAM.
- [ ] A ship that calls `ship.refresh('clean')` gets a Clean paint. Later paints return to Fast.
- [ ] A ship with `error("x")` shows "Ship stopped" with message and line. Back leaves.
- [ ] Ship chrome: top bar shows the @ship name, battery and clock. Hints sit under the right keys. The `ui.status` line is legible.
- [ ] Snake: OK starts, side keys steer up and down, front keys steer left and right. Eat an apple. Die on a wall. OK restarts. OK pauses and Back leaves. Re-enter and find it paused with the same state. Sleep mid-game: same. Dot grid, hollow head, round apple and 1 px body gaps read at arm's length. 400 ms ticks feel right.
- [ ] Blackjack: bet, deal, hit and stand, result, next hand. Leave mid-hand and re-enter: same cards and chips. The dealer hole card stays down until the hand ends.
- [ ] Blockfall: left and right move, Up turns, Down drops one row, OK hard-drops, hold OK pauses, game over then OK restarts. Back and re-enter gives the same board, paused.
- [ ] Coin: toss on the panel. Fast spin frames leave no ghosting. The Clean landing is crisp. With radios off, tosses look random. The art files exist in `/ships/art` (or install Coin from Dock). The 300x300 art is legible and fits between the bars. It loads at normal speed and frees its buffer on exit.
- [ ] Stocks: it shows the 7 defaults (^NSEI, ^BSESN, RELIANCE.NS, TCS.NS, HDFCBANK.NS, INFY.NS, ICICIBANK.NS) and asks for a data source. Set a source (Harbor, or `SOURCE` in `/ships/stocks.lua`). OK fetches. The chart and "updated N min ago" show. With a working proxy the ^ symbols fetch.
- [ ] Ship pulses and `ship.fetch`: a 2 to 3 hop https redirect works with no watchdog reset.

## Session 6: Wi-Fi, browser, Dock, transfer, time

### 6.1 Wi-Fi

- [ ] Wi-Fi app: scan lists your network with plausible bars. Type the password with the front keys. The prompt "Password: <ssid>" and the rejection message are readable. Status bar bars follow real signal (walk away to see them drop).
- [ ] Reboot. The network shows "saved". Ok joins with no password. Hold Ok to forget it.
- [ ] Save 6 networks and join a 7th. The oldest drops. Nothing crashes.
- [ ] HTTPS validates certificates. A bad or expired certificate fails. The clock must be right first.
- [ ] Record internal and PSRAM free heap during a TLS fetch. The 60 KB internal floor refuses a start when low.
- [ ] Wi-Fi turns off about 60 s after the last screen that held it.
- [ ] After a reboot, or 60 s after the last page, follow a Browser link, refresh Dock, open Wi-Fi transfer and use "Set from internet". Each re-joins the remembered network by itself. "Not connected to Wi-Fi" shows only when none is in range.
- [ ] Slow server (stalls 20 s or more on connect, headers or body) in Browser, Dock and `ship.fetch`: no watchdog reset. A network error shows after the timeout.
- [ ] Modem sleep and 11 dBm TX power keep the transfer page, mDNS and fetches reliable. If not, raise TX power or use `WIFI_PS_NONE` while the transfer server runs.

### 6.2 Browser

- [ ] Home > Browser: open 3 text sites (for example text.npr.org) over HTTPS. Search from the address row (DuckDuckGo lite). Type an address with the keyboard ("." and "/" are on the ?123 layer).
- [ ] Wi-Fi off: reopen visited pages from Recent pages and bookmarks. They show "cached". A new page shows "Not connected to Wi-Fi". The last text line sits above the "cached" line.
- [ ] Status bar shows the title (long titles end in "..."). Ok opens the numbered link list. After a link, Back returns to the same spot.
- [ ] Check Mono and Roomy, and Serif and Normal, at all 4 sizes. Missing glyphs show as blanks. Decide if that is fine.
- [ ] A long Wikipedia article: "Loading" and "Working" show, no watchdog reset, input truncates at 1 MiB. Record heap.
- [ ] Hold Ok on a bookmark deletes it. "Bookmark this page" adds one that survives a reboot.

### 6.3 Dock

- [ ] Dock loads its default catalogue over HTTPS. The catalogue lists the 7 ships. Set another URL in `/data/settings.json` and in Harbor to test the override. Send an empty value. The built-in catalogue returns.
- [ ] Install a ship and a book. The ship runs from Home. The book is in Library.
- [ ] Install over an existing ship: the row shows "update" before and "installed" after.
- [ ] Pull the card or Wi-Fi mid-download. No `.part` file stays.
- [ ] Record heap during a catalogue fetch and an install. The middle dot and the busy frame render.

### 6.4 Wi-Fi transfer

- [ ] Join Wi-Fi. Transfer > Wi-Fi transfer shows a PIN in big digits, "shipwright.local" and "DRIVE  waiting". Without Wi-Fi it says "Not connected to Wi-Fi".
- [ ] From a phone (iOS Safari too) open `http://shipwright.local`. If mDNS fails, use the shown IP. Enter the PIN. Books and Ships list.
- [ ] Upload a book and a ship. The panel says "N files sent". The file shows only after the upload completes (no `.part`). The ship shows in Home.
- [ ] Download a book. Delete a file (two taps).
- [ ] Five wrong PINs: the page says "Locked" and the panel shows "LOCKED". Reopening gives a new PIN.
- [ ] Upload 50 MB or more. No watchdog reset. Back stops the server. The radio turns off about 60 s later.
- [ ] The device does not sleep during an upload.
- [ ] Leave it idle 10 min. It shows "stopped after 10 min idle". The radio goes off. A plain page load counts as activity.

### 6.5 Time

- [ ] Settings > Time > Set from internet changes the clock and RTC. "Now" updates. "Last synced <age>" shows.
- [ ] Clock format switches the top-bar clock and sleep screen between 12 h and 24 h.
- [ ] After two NTP syncs 6 h or more apart, `clock.drift_ppm` in `/data/settings.json` is a small number.
- [ ] Time zone: a DST city (for example London) changes offset by itself across a real DST change (or set the RTC just before one). Harbor TIME sync keeps the clock right. A manual offset clears the city. "Week starts on" and "Weather units" persist across a reboot.
- [ ] The manual offset shows in the status-line clock.

## Session 7: Harbor (BLE and PWA)

- [ ] Build sanity: `pio run -d firmware -e x4c` links with peripheral-only NimBLE (`CONFIG_BT_NIMBLE_MAX_CONNECTIONS=1`). Note the BLE RAM and flash cost in Diagnostics.
- [ ] Home > Harbor shows `Shipwright-XXXX` and a random 6-digit passkey in big digits. The name matches the phone's scan.
- [ ] Pair from Android Chrome and from desktop Chrome or Edge. A wrong passkey fails and exposes no files. After pairing the screen shows "LINKED". Reconnect asks for no passkey. Removing the bond on the phone asks again. Only one phone connects at a time.
- [ ] With nRF Connect, connect without pairing. Writing RX and subscribing to TX are refused. The device drops the link. An unpaired central is dropped after 30 s.
- [ ] Advertising draw is small (interval 1 to 1.2 s). Record mA on the Harbor screen with no link.
- [ ] Leave Harbor with Back. The device leaves the phone's scan in a few seconds. Diagnostics > Power shows no radio reason. Light sleep works again. Waiting 10 min shows "Harbor stopped".
- [ ] Keep-link: press Ok (hint "keep: on"). Back keeps the device discoverable and Harbor still connects from Home. Light sleep stays off. Deep idle sleep drops the link. Ok again, then Back releases BLE. Record battery drop per hour with keep-link on.
- [ ] No BLE in safe mode or at 5% or lower when not charging ("Bluetooth is off" and the reason). At 6% it works. Unplugging at 5% drops the link cleanly.
- [ ] While Harbor holds BLE, light sleep stays off. The shell does not idle-sleep with a client linked. Power still sleeps and drops the link.
- [ ] Coexistence: join Wi-Fi, open Harbor. Wi-Fi stays connected, and its idle timer still turns it off 60 s after its last holder. Run a Harbor transfer while the Browser fetches. Open Wi-Fi transfer during a BLE transfer.
- [ ] Send a 2 MB EPUB. Percent and size update about every 3 s. Record KB/s (also at MTU 247 and 512). Disconnect mid-transfer and send it again. It resumes ("from" greater than 0). It completes and opens in Library.
- [ ] Web Bluetooth: the client adopts the HELLO mtu (reports 23). `writeValueWithoutResponse` frames of mtu-3 bytes are not truncated. Resume starts from the `.part` offset.
- [ ] Harbor install: add Harbor to the home screen on Android Chrome. Check icon, standalone display and offline launch.
- [ ] Harbor at `https://sksenapati007.github.io/shipwright-harbor/` (after you push the repo and run `pages.yml` once): it loads, installs as a PWA and works offline. Its default Dock catalogue lists the 7 ships. The device Dock fetches the same one.
- [ ] Device panel: Connect, pick Shipwright-XXXX, enter the passkey. Firmware, battery and free space show. The clock and time zone set by themselves (also across a DST boundary).
- [ ] Books panel: add a 2 MB EPUB. The bar moves. The book appears in Library. Disconnect mid-upload and send again. It resumes. Read part of a book, refresh Books, and check percent and bookmark count. Delete a book and a ship. They vanish on the device.
- [ ] Books: open a sub-folder. Upload an EPUB into it and into a new sub-folder. The reader finds both.
- [ ] Dock panel: set a CORS-enabled catalogue URL and Load. Install a ship. It runs. Reload with the network off. The saved catalogue shows. A `.lua` over 128 KB is refused with the size message.
- [ ] Settings in Harbor: "Back up" downloads the newest `settings-*.json`. "Restore from file", then a restart, shows "Settings restored" once. `restore.json` becomes `restore-applied-*.json`.
- [ ] iOS Safari shows the "cannot use Bluetooth" panel with Wi-Fi transfer and USB Drive alternatives and no feature panels.

## Session 8: clock, calendar, weather, focus

- [ ] Clock: run 2 hours. Judge the minute refresh and the drift. Overnight in clock mode, read the battery drop (decides the ponytail note in plan 2.6). Left or Right in the minute-idle path switches the face without a long delay. With USB the clock still updates each minute and keys respond. Analog and 12 h faces read well and fit. Hint labels match the keys.
- [ ] Calendar: with a Harbor-synced `/data/calendar.jsonl`, month dots, day list and event detail look right. An all-day event lands on the right day in the device zone. Hold (600 ms) Left or Right jumps a month. Hold Ok returns to today.
- [ ] Harbor Calendar: create a Google OAuth Web client ID with `docs/guides/GOOGLE-CLIENT-ID.md` (origin `https://sksenapati007.github.io`, Calendar, Gmail and Drive APIs on). Paste it in Harbor. "Sign in and sync" on the hosted PWA works. Events reach the device. The `.ics` import works.
- [ ] Weather: city search and forecast over Wi-Fi. "Updating forecast" shows first. The CPU boost works. The temperature is right. The degree sign, middle dot and 48 px icons render. Pushing `weather.json` from Harbor over BLE with Wi-Fi off shows data. The stale banner appears after 12 h. Harbor "Sync weather" works.
- [ ] Timer: start 2 minutes, press Power. At about 2:00 the screen changes to "Time's up". Ok clears it. An unanswered dialog stays through the idle timeout. Power wakes to Home with the dialog back.
- [ ] Measure timer-wake drift with a 60 minute timer against the BM8563. The code wakes delta/64 (max 90 s) early. Widen the margin if the RC oscillator is worse.
- [ ] S5 on a timer wake: the log shows the self-test passed and `boot_try` is 0. With a reminder pending, boot with Back held. It lands in CrossPoint.
- [ ] Reminders: due while awake on Home shows the dialog at the due minute. Snooze 10 min returns 10 min later and names the first time. A reminder or timer due with the card out still shows the dialog. Title keyboard and date picker feel right (held Left or Right steps day 7, hour 6, minute 15). The X4 Classic has no buzzer or vibration. The dialog is the only alert.
- [ ] Timer countdown at 1 Hz: judge Fast ghosting and battery cost. If too high, refresh every 5 s while over 5 min remain.
- [ ] Focus: start 25/5 on a task, close the app, let the device deep-sleep. It wakes at the end with "Focus done: <task> - 25 min. Take a 5 min break?". Confirm starts the break. The session shows under Today and This week. After the break, "Break over. Start the next 25 min focus?" shows. Confirm starts focus. Cancel ends the cycle. The dialog lands within a few seconds of the due time over a full 25 min.
- [ ] Power-cycle with tasks and sessions. `/data/focus_todo.jsonl` and `/data/focus.jsonl` read back. Focus screens are readable (list, minute countdown with one Fast refresh a minute, summary).

## Session 9: connections, pages, messages, news, lock screen

### 9.1 Connections and accounts

- [ ] Without a client ID build, Connections says "Add a token in Harbor".
- [ ] Optional: with `-DSHIPWRIGHT_GITHUB_CLIENT_ID`, "Sign in with GitHub" shows a QR and user code. The QR of `https://github.com/login/device` scans from the panel. Approving on a phone stores `acct.github`.
- [ ] Send a GitHub token from Harbor. It is listed without the token. Copy `github.lua` from Dock to `/ships` and run it. A `ship.link` request opens Connections. Removing an account removes it from Harbor `SECRET_LIST`.
- [ ] Harbor sends Wi-Fi credentials. The device joins. Harbor adds a news feed. News shows it after refresh.
- [ ] Gmail and Drive: create the OAuth client (see Session 8). In Harbor sign in, press Send Gmail and Send Drive. Gmail and Drive on the device show rows (subject or name, sender or type, size, age), detail screens and "N messages · updated N min ago". The device makes no Google connection (works with Wi-Fi off). No token appears in any `/data` file.
- [ ] The Home rows Messages, Companion, Gmail and Drive open with no SD card. Icons look right. Connect folder: pin an item to Home. Back returns to Connect. Each Connect hint bar says "back".

### 9.2 Pages (ntfy) and Messages

- [ ] Harbor > Pages > "Set up Pages" over BLE succeeds. It shows the 43-character key once. After reconnect, `SECRET_LIST` shows Pages with no key.
- [ ] `shipwright-page` (or curl to `{base}/{topic}`) sends a page. Pages > Check now shows it marked new.
- [ ] Answer a choice page. The agent gets `{"v":1,"re":...,"choice":...}` on `{topic}-r`. With Wi-Fi off, answer, then turn Wi-Fi on. Check now delivers it. The status shows "N answers waiting to send" until then.
- [ ] `shipwright-page ask "Test?" --choices yes,no --wait 900`: answer on the device. The CLI prints the answer.
- [ ] Encryption: export the snippet (with `SHIPWRIGHT_PAGE_KEY`) and run `shipwright-page ask "Deploy?" --choices yes,no` against public ntfy.sh. The topic body is only an envelope (`{"v":2,...}`) with no readable title or text. The device shows the decrypted page. The CLI prints the answer. The `<topic>-r` reply is an envelope too.
- [ ] Forged plaintext: `curl -d '{"v":1,"title":"Forged"}' https://ntfy.sh/<topic>`. The device does not show it. A plaintext reply on `<topic>-r` is ignored by a waiting `ask`. Without a key, plaintext pages still work.
- [ ] Auto-check on, device awake 15 min, send a page. The unread count rises. Page turns do not stall while reading. The check runs after you leave the reader.
- [ ] Messages: `shipwright-page ask "Deploy?" --choices yes,no --thread t1`. Messages shows a received bubble. Answer "yes" from quick reply. The CLI prints "yes". With Wi-Fi off, a typed reply says "Saved. Will send when online". Wi-Fi on, press refresh (Left). The agent gets it and "updated just now" shows. Bubbles, side-key scrolling and outlined versus filled boxes look right in portrait.
- [ ] Companion: with a reminder within 24 h, an event today and a cached rain forecast, each shows one row with the right icon. Ok opens the matching app.

### 9.3 News

- [ ] With no `/data/feeds.json`, News shows the 9 preset feeds (3 Indian, 3 world, 3 tech). Headlines fetch over Wi-Fi. Delete all feeds and reboot. The list stays empty.
- [ ] Add a real feed with the keyboard. Refresh. Headlines show source and age. With Wi-Fi off the saved list still shows.
- [ ] Ok opens the article in the Browser. Back returns to the same row.
- [ ] A large HTTPS feed (a few hundred KB) does not trip the watchdog. Internal memory stays above 60 KB. The CPU returns to base.
- [ ] Push `/data/feeds.json` with one bad entry (Harbor or SD). Only valid feeds show.
- [ ] Non-ASCII headlines render in the subset fonts. Note any missing glyphs (including Devanagari).

### 9.4 Lock screen and quiet wake

- [ ] Settings > Lock screen: choose News headlines (add a feed first) and a saved Wi-Fi network. Press Power. The lock page shows the footer "updated ... · NN%".
- [ ] Wait one interval (use 10 min). The screen changes by itself with no launcher flash. `/data/power.jsonl` gains a line with `"wake":"lock"`.
- [ ] Each timed wake of a live page (News, GitHub, Weather) uses a Clean refresh with no ghosting. (Only the Clock page draws Fast after a deep-sleep reboot, see Phase 9.5.)
- [ ] After several quiet wakes, press Power. Home opens. `sw.boot_try` is 0. Hold Back during a quiet wake. The other firmware boots.
- [ ] Press Power during a quiet wake. Normal Home shows. The device does not sleep again at once.
- [ ] Sleep with the reader open, let one quiet wake pass, press Power. The book reopens at the saved page.
- [ ] Pages: GitHub issues appear after a wake (footer says "offline" with Wi-Fi off). Weather shows the current temperature and four days. Current book shows cover, title and progress. `/cache` holds only one `lock_cover_*.sbm`.
- [ ] Battery under 20%: quiet wakes skip the fetch. The footer says "offline". No timer wake is armed overnight. Plugging in resumes wakes.
- [ ] Quiet hours: default On, 23:00 to 07:00, in Settings > Lock screen > Quiet hours. No wake inside the window. Change From and To in 15 min steps. Values persist after restart. The next wake lands at the new end time in the power log. Ship art mode is unchanged.
- [ ] A skipped wake (for example Wi-Fi off) shows the cached page with the offline footer after one refresh.
- [ ] Measure battery over a day with a 30 min live page against Ship art. Compare with Diagnostics > Power.
- [ ] Harbor lock screen panel: pick mode, interval and quiet hours, send, restart. The device applies them. A backup taken afterwards restores in Harbor with no `unknown_key`.
- [ ] Lock screen clock: Settings > Lock screen > Show on lock screen: Clock (it follows Ship art). Press Power. The page shows HH:MM (follows 12-hour or 24-hour in Settings > Time), the weekday and date, the battery percent and the footer. Wait: the time changes on its own at each minute, with no launcher flash and no Wi-Fi icon. `/data/power.jsonl` gains one `"wake":"lock","mode":"clock"` line per wake.
- [ ] Lock screen clock, Update every: Default (15 min), 1 min, 5 min, On wake. Every wake is a Clean flash (no baseline after deep sleep). The change shows on the next sleep. In quiet hours (23:00 to 07:00) an interval under 15 min drops to 15 min and the footer says "quiet hours . every 15 min". Turn Quiet hours Off: the chosen interval all night. Below 20% battery no wake is armed, so the clock stops: note whether that is acceptable.
- [ ] Lock screen clock, refresh type: the shell still shows a Clean refresh on each quiet wake (a deep-sleep reboot has no differential baseline). Note the flash per minute and ghosting. The planned Fast partial with one Clean per hour needs the shell change in the L1 report (`clock_clean_due()` is ready in sys/quietwake).
- [ ] Lock screen clock, battery cost per day (ESTIMATE from measured X4 numbers: Clean 1.34 s, partial 0.49 s, boot plus the 5 s self-test key window; the current draw is ASSUMED, 40 mA awake, 0.02 mA asleep). One wake is about 6.5 s, 0.072 mAh. Every minute with quiet hours on: about 990 wakes, 71 mAh a day, 4.8 percent of a 1500 mAh cell (about 20 days). Every 5 min: about 14 mAh a day (1 percent). Every 15 min: about 7 mAh a day. Measure one full day each at 1 min and 15 min against Ship art and compare with Diagnostics > Power. If 1 min costs more than 6 percent a day, make 5 min the default. The 5 s self-test window is the main cost, not the panel.

## Session 10: Devanagari and release

- [ ] Devanagari text renders in the reader and in News (conjuncts and vowel signs are in the right place). Record any wrong glyph.
- [ ] Run `scripts/release.sh`. Check `dist/` holds the image, its sha256, the `sdcard/` zip, the `tools/` zip, the Harbor build and the Dock catalogue with the firmware entry.
- [ ] Install the released image with `install`. Compare its sha256 with the `.sha256` file first.

## Session 11: final revert from backup

Do this last. It puts CrossPoint back.

```
python tools/shipwright_flash.py --port /dev/cu.usbmodem1101 backup --verify-existing /Users/admin/Documents/snailos-rea/backup/x4s3-backup-1.bin
python tools/shipwright_flash.py --port /dev/cu.usbmodem1101 revert
python tools/shipwright_flash.py --port /dev/cu.usbmodem1101 status
```

- [ ] The backup verifies.
- [ ] `revert` selects the CrossPoint bank. CrossPoint boots.
- [ ] `status` shows app0 selected. Your books and settings on the card are intact.

## Phase 9 (added by the Phase 9 group 1 integration)

### P9.1 Update screen and SD update
- [ ] With a valid /update/shipwright.bin and .sha256 on the card, run Settings > Update > Update from the card; hold Ok on the fallback warning; it should write, verify, show "Update installed", and Ok should restart into the new bank.
- [ ] Time hal::ota::begin(): esp_ota_begin with an unknown size erases the whole 6.4 MB bank in one blocking call, possibly tens of seconds, which could trip the task watchdog; if it does, ota_esp32.cpp needs a chunked or erase-as-you-go begin (HAL change request).
- [ ] Confirm esp_ota_end() accepts our image, the new bank boots with state NEW and the self-test confirms it; check the otadata sector alternation with shipwright_flash.py status.
- [ ] Corrupt one byte of the update file: the update must fail at the checksum step and change nothing.
- [ ] Pull power during the Writing stage: the device must still boot the old bank, and shipwright_flash.py revert must restore CrossPoint.
- [ ] Boot other firmware with CrossPoint in the other bank (should switch and restart) and with an erased bank (should refuse).
- [ ] Update from the Dock over real Wi-Fi once a catalogue carries a firmware entry (fw/shipwright-x4c.bin, version 0.0.1).
- [ ] Confirm the device does not idle-sleep mid-update.

### P9.2 Release artefacts
- [ ] Before the first real install, run `python tools/shipwright_flash.py ... install dist/shipwright-x4c.bin` only after the verified backup, and compare dist/shipwright-x4c.bin.sha256 with SHA256SUMS.
- [ ] Copy dist/sdcard.zip contents to a FAT32 card and confirm the built-in ships and the coin art appear on the device.
- [ ] Deploy dist/harbor to GitHub Pages and dist/dock to the Dock base URL (https://sksenapati007.github.io/shipwright-harbor/dock/ by default, or set SHIPWRIGHT_BASE); confirm the Update screen reads the catalogue firmware entry.
- [ ] Pre-flash host dry run: `SHIPWRIGHT_REAL_BACKUP=<backup file> pytest tools/tests/test_real_backup.py` (passed on 14 Nov).

### P9.3 Hindi reader
- [ ] Open /books/hindi.epub (copy firmware/test/test_deva/hindi.epub to the card). Chapter 1 must show conjuncts and matras like goldens deva_c1_s1 and deva_c1_s3 (ज्ञान, पुत्र, सूक्ष्म, श्री, ि left of its consonant, reph in र्ण, ँ and ं). At 19 px check ज्ञ and thin matras.
- [ ] Check the shirorekha is unbroken across syllable boundaries; record any one-pixel gap.
- [ ] Time the first page of hindi.epub chapter 3 at text size 1 (HarfBuzz once per distinct syllable, cached).
- [ ] After 30 Hindi pages, Home > Diagnostics: expect about 41 KB more PSRAM used while a Hindi book is open and no internal heap change beyond a few hundred bytes.
- [ ] App task stack: check the high-water mark after paging Hindi chapter 3 at the largest text size; real margin required.
- [ ] Select a Hindi word (notes and highlight): underline under the word; Notes export contains real Hindi text.
- [ ] Search the Hindi book for a Latin word (for example Tulsidas): the hit page opens at the right place.
- [ ] Switch to the Mono face and back, change size and justification, close and reopen: identical pages, no PSRAM leak.

## Phase 9.1

- [ ] Weather and lock page: sunrise/sunset glyphs and the "AQI N · Category · Pollutant" line render legibly on the e-paper (Weather app today block, each day row, lock page).
- [ ] Real Wi-Fi refresh stores sr/ss/aq in /data/weather.json and shows live AQI and sun times; with the air-quality host blocked or slow, the weather still shows and AQI shows "-".
- [ ] Settings > Time > Air quality scale cycles US, Indian (est.) and European, and the display follows.
- [ ] Harbor "Sync weather" pushes sr/ss/aq over BLE with Wi-Fi off and the device shows them.
- [ ] Check free heap after a weather refresh (AQI adds one small transient string).

## Phase 9.2

- [ ] Power-cycle a unit whose RTC lost time (VL flag set): expect Shipwright to boot and confirm, Diagnostics RTC row "not set", clock "--:--", no rollback to CrossPoint.
- [ ] Confirm Rtc::begin() still ACKs at 0x51 when the VL flag is set (expected from the vendor code, not hardware-tested).
- [ ] With USB connected and battery under 3%, confirm the device boots into the normal UI rather than sleeping within seconds.
- [ ] With USB connected, confirm a lock-screen timer (quiet) wake does not deep-sleep within seconds.
- [ ] Optionally provoke one display timeout then reboot: the image should stay on Shipwright, with "latched fault ... ignored" in the serial log.
- [ ] Confirm the on-device update erases sector by sector without a watchdog reset, and that a forced USB Drive start failure returns to the serial port.

## Phase 9.3 (tilt input, T1 core)

- [ ] IMU present: QMI8658 answers WHO_AM_I 0x05 at 0x6B on the shared I2C bus (SDA 39 / SCL 38). RTC (0x51) and battery gauge (0x63) still read correctly while the IMU is held and after it is released.
- [ ] IMU sleeps when unheld: compare battery drain over an hour of reading with tilt off against the baseline; expect no change. Release on idle timeout and on the power key (deep sleep) puts it back in standby.
- [ ] Deep-sleep current: measure it with tilt never used since boot, and after a reset (watchdog or restart) while tilt reading was on. Both must match the baseline: shutdown puts the IMU in standby on every deep sleep.
- [ ] Calibrate axes: log the rest pose (lateral and pitch angle) when tilt is enabled, and the lateral angle at each fired gesture. Check that tilting the right edge down fires TiltNext; if the direction is reversed, flip Config.lateral_sign (and pitch_sign for games). Check the mount (imuSwapXY / imuFlipX) gives roll about the long axis on the lateral reading.
- [ ] Calibrate thresholds on the real device: threshold 27 deg, rearm 12 deg, cooldown 600 ms, dead zone 6 deg, full scale 30 deg. Tune so one deliberate wrist tilt gives exactly one page, and a double-turn or a missed tilt is rare.
- [ ] False triggers: walk with the device in hand, ride a bus/train, lie down reading on the side: no stray page turns (or note the posture that fails).
- [ ] Rest re-capture: after a gesture, keep the new posture for 3 s (more than 12 deg but less than 27 deg from the old rest); confirm it becomes the new rest and the next tilt works from there. Holding the full tilt (27 deg or more) does not re-capture.
- [ ] Read-rate: the SDK driver sets the output data rate; confirm 25 Hz polling from the main loop does not starve the UI or the watchdog during e-paper refreshes.

## Phase 9.3 (tilt input, T2 reader and T3 Blockfall)

- [ ] Reader: in the book menu, turn Tilt to turn on. Tilt the device to the right about 30 degrees. It must turn one page forward. Tilt it to the left. It must turn one page back. If the directions are reversed, flip lateral_sign in the tilt config.
- [ ] Reader: turn Tilt to turn on and read with the device held normally. Check that a sleeping hand or a steady posture change does not turn pages by itself.
- [ ] Reader: open the menu, then go back to the page. Tilt must do nothing in the menu and must work again on the page.
- [ ] Reader: turn Tilt to turn on, close the book, and open it again. The option must still be on. Then turn it off and check that the IMU stops (battery drain check).
- [ ] Blockfall: press Up on the start screen to switch tilt ON, press Ok to start, and roll the device left and right. The piece must move toward the roll, one column per step, faster with more angle. If the direction is wrong, the cause is the lateral_sign calibration from T1.
- [ ] Blockfall: check the pause screen shows 'UP TILT ON/OFF'. Check that the sensor sleeps on pause, on game over and on exit.
- [ ] Blockfall: check that gravity still feels like the normal level speed with tilt on, since the pulse is 250 ms.
- [ ] Blockfall: check battery drain with tilt on.

## Phase 9.4 (lock-screen clock + Settings text size, user-approved extra phase; no plan table: the task notes below are the spec)

- [ ] Settings > Reading > Text size: Ok cycles Small, Medium, Large, Extra large. Open a book and confirm the page uses the chosen size.
- [ ] Settings > Lock screen > Clock: sleep the device and check the clock page shows the right time after each timer wake. (Superseded by Phase 9.5: minute updates are no longer Clean.)

## Phase 9.5 (lock-screen clock without flash, low-battery pause, Smart lock page; user-approved extra phase; no plan table: the task notes below are the spec)

C1 clock wake without a full flash and the paused page:

- [ ] Settings > Lock screen > Clock, Update every 1 min. Sleep the device with Power. Watch the panel for 10 minutes: the minute digits change with NO black/white flash. The first update after pressing Power may flash (the sleep draw is Clean). There is one flash per local hour, at the hour change (watch 13:00, 14:00 and so on).
- [ ] Look for ghosting on the clock page after 30 minutes of minute updates. Faint ghosts of old digits that the hourly Clean removes are acceptable. If they build up, note it (the hourly Clean can become every 30 minutes).
- [ ] After a Power wake, use the device, and sleep again. The next clock wake is Fast again with no extra flash. After a normal reboot the same.
- [ ] Change the lock screen mode to Todo list and back to Clock between two wakes. The first clock wake after the change may flash once. Later ones do not.
- [ ] Update every "On wake": sleep. The page says "Updates on wake" and "Went to sleep at HH:MM". The time is not shown as large digits.
- [ ] Battery under 20% and not charging: sleep. The page says "Clock paused: low battery" and "Went to sleep at HH:MM". No timer wake follows. Plug in the charger and sleep again: the clock page is live again and wakes resume.
- [ ] Safe mode (hold Left+Right at boot, then sleep): the page says "Clock paused: safe mode".
- [ ] No Wi-Fi during clock wakes: the power log lines for clock wakes show `"off":0` and the Wi-Fi LED or router never sees the device.
- [ ] Battery over a day with 1 min updates and 23:00 to 07:00 quiet hours. Compare with the estimate in `sys/quietwake.h` (about 4.8% per day, now a little less because only one wake per hour is Clean). Note the real number. A cancelled wake (Power during the wake) must leave the normal UI and no stale clock page.

S1 Smart lock page (Settings > Lock screen > Show on lock screen > Smart, after Clock):

- [ ] Sleep with Smart selected and Update every 1 min. The page shows the big clock, weekday and date, weather with temperature, high/low and AQI, two headlines and (if any) a bell badge with a count. Nothing is clipped. With no data the page says "Weather: no data", "AQI: no data" and "News: no data".
- [ ] Minute updates are Fast (no black/white flash), like the Clock page. A network wake (weather every 60 min, news every 30 min) ends with one Clean refresh of the page. The power log shows `"mode":"smart"`; `"ok":1` only on wakes that fetched. Clock-only wakes show `"off":0` and the router never sees the device.
- [ ] Receive a Pages message while the device is awake, then sleep: the badge shows 1. Open it in Messages, sleep again: the badge is gone. Make a reminder due, sleep: the badge counts it until you mark it done. Note: the count changes only when the device is awake or at the next wake (no Wi-Fi poll in a quiet wake).
- [ ] Battery under 20%: the clock part says "Clock paused: low battery" and weather/news stay as they were. Quiet hours: no fetches, the footer says "quiet hours".

## Phase 9.6 (lock screen "Time & weather"; user-approved extra phase; no plan table: the task notes below are the spec)

W1 Time & weather lock page (Settings > Lock screen > Show on lock screen > Time & weather, after Smart):

- [ ] Choose Time & weather. The "Update every" row says "Default, 1 min" and Ok cycles 5 min, 15 min, On wake, back to default. Sleep the device with Power. The page shows the big clock, weekday and date, then the weather block: place, condition, large temperature, High and Low, rain chance and wind, sunrise and sunset (12 h or 24 h as in Settings > Time), AQI with its category (the scale chosen in Settings > Time > Air quality scale) and today plus the next two days. The footer says "weather updated ... ago" and the battery percent. Nothing is clipped. (The saved forecast has no hourly part, no feels-like and no humidity, so those are not shown.)
- [ ] With no place or no forecast the page says "Weather: no data" and "AQI: no data", and the footer says "weather not updated yet".
- [ ] The minute digits change every minute with NO black/white flash (Fast partial refresh, as the Clock page). One flash per local hour at the hour change is expected, and one after pressing Power. Watch 10 minutes.
- [ ] Weather refreshes once per hour: the power log (`/data/power.jsonl`) shows `"mode":"timeweather"` lines every minute with `"ok":0,"off":0`, and about one line per hour with `"ok":1`. Only that wake uses Wi-Fi: check the router or the Wi-Fi LED, there is no join on minute wakes. After a weather wake the page shows the new temperature and the footer age resets (that refresh is partial too).
- [ ] Quiet hours on (23:00 to 07:00 default): inside the window the time updates every 15 min, the footer says "quiet hours . every 15 min" and the power log shows no `"ok":1` lines. After 07:00 the first minute wake fetches the weather again (the forecast is old).
- [ ] Offline test: switch the router off during a weather wake time. The next page says "offline" in the footer and the device does not retry every minute (one try per hour).
- [ ] Update every "On wake": the page says "Updates on wake" and "Went to sleep at HH:MM". Battery under 20% (not charging): "Clock paused: low battery", no timer wake. Safe mode: "Clock paused: safe mode".
- [ ] Battery over a day with 1 min updates and quiet hours on: expected 7 to 8 % per day (Clock page at 1 min is 4.8 %, plus about 16 hourly Wi-Fi wakes). Note the real number and compare with the estimate in `sys/quietwake.h`.
- [ ] Harbor > Lock screen lists "Time & weather" after Smart and the Refresh list has 1, 5 and 15 min. Write the patch and confirm the device applies it at the next start.

## Phase 9.7 multiple cities and moon

- [ ] Weather app: Left/Right page between the 5 default cities and "n/N · name" is in the top bar. Prev/Next side keys still scroll days. The city on screen is remembered after leaving the app.
- [ ] Hold OK opens the Cities menu (the short press only refreshes). Check the 600 ms hold feels right, and that "hold OK: menu" is readable in the status line.
- [ ] Add city: type a name, Wi-Fi search, "Pick a city" list (name plus region and country), pick one, and its forecast downloads at once. It is refused at 5 cities with "Limit is 5 cities".
- [ ] Remove city: confirm dialog (Cancel is the default); the last city cannot be removed; Move to first reorders and persists after a reboot.
- [ ] Moon phase shown beside the sun and AQI lines (name, percent, icon) matches the real moon for today's date (lit side right when waxing).
- [ ] Lock screen and quiet wake (Smart and Time & weather): the hourly wake fetches all cities, one forecast request and one air-quality request each (10 requests with 5 cities), on one Wi-Fi session. Check the wake time (about 25 s expected), the battery use per day (estimate 8 to 10 % per day with the 1 min page; measure over 2 days) and that the watchdog does not trip. A city whose request fails keeps its old data and the other cities still update (check the logs if one is slow).
- [ ] Time & weather city rotation: with 2 or more cities that have a forecast, the weather block changes city every 15 minutes, on the minute update at :00, :15, :30 and :45 (the label shows the city name and "n/N" at the right edge). The change is a partial refresh with no flash and the power log shows no `"ok":1` line for it (no Wi-Fi). The Clean refresh still happens once per local hour. A city without data is skipped. With one city there is no marker.
- [ ] Moon phase on the Time & weather page (icon, phase name and lit percent between the sun line and AQI) and on Smart (right end of the "Weather" label line). It matches the real moon for today. Nothing is clipped, with a long city name too (for example Bhubaneswar) on Smart.
- [ ] Quiet hours and paused footers show the weather age ("quiet hours · weather 8 hours ago", "paused · 12% · weather 11 hours ago") on Smart and Time & weather.
- [ ] Migration: on a card that has only the old place.json / weather.json (and no cities.json), the old place is city 0 and still shows its forecast. After the first refresh /data/cities.json and /data/wx/*.json exist.
- [ ] Harbor "Sync weather" for a place that is in the device list shows on the device. For a place that is not in the list the device ignores it.
- [ ] Static DRAM margin is 4084 bytes (gate needs 4000). Any later DRAM growth needs a matching cut.

## Phase 9.8 (thought of the day + pixel-art lock screen; city list in backups; user-approved extra phase; no plan table: the task notes below are the spec)

- [ ] Set Settings > Lock screen > Thought of the day, press Power: confirm the pixel-art scene, the serif quote, the author and today's date. Check that nothing is clipped and the e-paper contrast of the dithered skies is acceptable.
- [ ] Leave the device asleep over local midnight (no Wi-Fi involved): confirm the page changes to a new quote, scene and date a few minutes after 00:00, never shows yesterday's date, and that this wake never starts Wi-Fi.
- [ ] With the battery under 20 % and not charging, sleep on the Thought page: confirm the footer says 'paused . low battery' and the date line starts with 'As of'.
- [ ] Time & weather: confirm the 2-line quote block under the forecast rows; confirm the minute updates stay partial with no flash; at midnight the hourly Clean refresh shows the new quote.
- [ ] Use the Wi-Fi app, then sleep on Time & weather or Thought: confirm one request to zenquotes.io per local day at most (check /log.txt or the router), /data/quote.json holds the quote with today's date, and 'Quotes by ZenQuotes' shows for that quote only.
- [ ] Measure battery drain on Thought mode (one wake per day) against Ship art.
- [ ] Back up on a device with 3 custom cities and weather.cur=2. Wipe /data/cities.json, restore the backup, and confirm the Weather app shows the same 3 cities and the same city on screen.
- [ ] Restore an older settings-*.json made before this change (no cities) and confirm the current city list is unchanged.

## Phase 9.9 (Shloka of the day lock screen; user-approved extra phase; no plan table: the task notes below are the spec)

- [ ] Set Settings > Lock screen > Shloka of the day (it follows Thought of the day), press Power: confirm the symbol scene on top, the Devanagari verse in large type with its conjuncts, matras and rephs intact (no boxes, no dotted circles), the source line, the English meaning, the date and the footer 'new shloka at midnight'. Nothing is clipped.
- [ ] Time the page: the sleep-time draw of the longest verse (4 lines, 36 px) was 14 ms on the host with 66 shaping calls; the estimate for the ESP32-S3 is 0.4 to 0.6 s. Check the real time in /log.txt or by eye, and that it stays under 1 s before the panel refresh starts.
- [ ] Judge the e-paper legibility of the Bold Devanagari at the 26 to 40 px sizes (thin shirorekha, small marks such as the anusvara and the nukta) and of the eight symbol scenes (dithered sky, thin lines of the feather barbs and the veena strings). Tell the maintainer if a size or a scene should change.
- [ ] Leave the device asleep over local midnight: the verse, scene and date change a few minutes after 00:00 (one wake a day, no Wi-Fi at any time), and the date is never yesterday's.
- [ ] With the battery under 20 % and not charging, sleep on the Shloka page: the footer says 'paused . low battery' and the date line starts with 'As of'.
- [ ] Verses marked '?' in firmware/assets/shlokas/shlokas.txt were not verified against a public edition: read them against a printed or online text and fix the file (then run scripts/gen_shlokas.py).
- [ ] Harbor > Lock screen lists 'Shloka of the day' after 'Thought of the day'; sending it changes the device at its next start. Restoring a backup that has lock.mode 'shloka' keeps the setting.

## Phase 10 (Smart Home: most used apps at the top; user-approved extra phase; no plan table: the task notes below are the spec)

- [ ] Launch Timer 2 times from Home, then power cycle. Home must show a 'Frequent' section with Timer as the first row, and selection must start on that row.
- [ ] Wake from sleep and resume the reader. Check that /data/usage.json did not change. Only launches from the Home screen count.
- [ ] Turn Settings > Frequent apps off. The Frequent section must go away. Turn it on again and it must come back without new launches.
- [ ] Remove a ship file from /ships on the card. The ship must disappear from Frequent after the next Home entry.
- [ ] Check that /data/usage.json is not in a settings backup file, and that its size stays small, under 3 KB.
- [ ] After Settings > Reset, Frequent must be empty (/data/usage.json is deleted).

## Phase 11 (Leak coverage: every screen and lock screen in test_leaks, fix leaks found, hourly memory log on the device; user-approved; no plan table: the task notes below are the spec)

- [ ] After a few hours of normal use, open /log.txt on the card. Check there is about one 'mem: heap ... psram ... up N' line per awake hour, and that heap, psram and the largest blocks stay flat (no steady fall).
- [ ] After a deep-sleep wake on the Clock lock screen (minute wakes), check /log.txt has at most one 'mem:' line per hour, not one per minute.
- [ ] Optional: leave the device on one screen for a day, then compare the first and last 'mem:' lines (heap free and psram free) to see any slow drift.
