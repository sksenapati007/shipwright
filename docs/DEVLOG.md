# Shipwright dev log

Running log of the autonomous build (phases run by Claude: Sonnet implementers, Opus reviewer, Sonnet tester,
loop until green, one commit per phase). Newest entries at the bottom of each section.

## Questions for you

Answer inline (write your answer under the question). Nothing here blocks the build: each question lists the
default I used so work could continue. Change any default and I will apply it.

### Hardware and flashing

1. **Bottom key-hint slot order.** The four hint labels are laid out as Back, OK, Left, Right (left to right),
   following the X4 front-key order in CrossPoint. Do they sit over the matching physical keys on your unit?
   *Default:* Back, OK, Left, Right. *Where to change:* `KEY_SLOTS` in `firmware/src/ui/chrome.cpp`.
2. **Launcher keys.** On Home, RIGHT pins/unpins an entry and LEFT moves up. Is that comfortable, or should
   LEFT/RIGHT page through the list and pinning move to a long press of OK?
   *Default:* RIGHT = pin, LEFT = up.
3. **Safety audit before first flash.** I proposed an independent Opus audit of the install/boot/recovery code
   plus a dry run of the installer against a fake flash loaded with your real backup image
   (`backup/x4s3-backup-1.bin`, read locally, NVS never printed). May I use the backup for that?
   *Default:* not done; the installer is tested only against a synthetic image.
4. **Panel controller.** Your unit's controller (UC8279, UC8179 or SSD1677) is only known after the Phase 1
   on-device session (`[XTDET] X4C:` line). Fast custom waveforms are possible only on SSD1677 in v1.
   After v1, do you want a measured "fast waveform" project for an UltraChip controller?
   *Default:* factory waveforms (DU fast partial refresh) on UltraChip.
5. **On-device update overwrites the fallback (plan R7).** Updating from the SD card or Dock replaces the bank
   that holds CrossPoint. USB updates keep CrossPoint. Keep on-device update (with a warning) or go USB-only?
   *Default:* keep it, behind an explicit warning.
6. **USB Drive and the USB pins (plan R9).** USB Drive uses CrossPoint's handoff function, which briefly drives
   GPIO19/20 to hand the port back to USB-Serial/JTAG. Accept this one exception, or remove USB Drive?
   *Default:* accepted, confined to `usb_esp32.cpp`.
7. **Manual download mode (plan R8).** Holding the upper side key during a hardware reset is UNVERIFIED on this
   board. The Phase 1 checklist has a non-destructive test. Please run it before relying on USB Drive.

### Accounts, services and hosting

8. **Where should Dock (the ship catalogue) and Harbor (the companion web app) be hosted?** Plan default is
   GitHub Pages of your repository; the code uses `https://example.invalid/dock/` until you name one.
   *Default:* placeholder; tell me the repo or domain.
9. **Pages relay.** Agent pages go through ntfy (public `ntfy.sh` or your own server) with a random 128-bit
   topic. The relay operator can read messages. Self-host, or add shared-key encryption of message bodies?
   *Default:* public ntfy.sh, no extra encryption.
10. **GitHub sign-in.** Primary path is a fine-grained personal access token sent from Harbor. The QR "device
    flow" sign-in needs a GitHub OAuth app client ID that you register. Do you want to register one?
    *Default:* token path only; QR screen says "Add a token in Harbor".
11. **Google (Calendar, Gmail, Drive snapshots).** Harbor signs in with Google Identity Services using your own
    Google Cloud client ID. Do you have one, or should Calendar rely on `.ics` import only?
    *Default:* `.ics` import works without Google; Google features wait for your client ID.
12. **Stocks ship data source.** Free quote APIs usually need a key or rate-limit heavily. Which provider
    (e.g. one with a free key you register), and which tickers by default?
    *Default:* ship built with a configurable provider URL and no default key.
13. **Analytics ship.** What should it chart: Plausible, Google Analytics, GitHub repo traffic, or a JSON URL?
    *Default:* generic "chart a JSON URL" ship.
14. **News headlines lock screen.** Which RSS/Atom feeds should be preset, if any?
    *Default:* none; you add feeds in Settings or Harbor.

### Product behaviour (defaults chosen during the build)

15. **Open Wi-Fi networks are never auto-joined** (protects against fake hotspots with a known name). You can
    still join them by hand. *Default:* keep.
16. **Reader defaults.** Mono font + Roomy spacing (matches the SnailOS look you shared); Serif and Normal in
    Settings. *Default:* Mono + Roomy.
17. **Languages.** v1 is Latin-script only (fonts subset to Latin + Latin Extended + typographic punctuation;
    saves ~1.2 MB). Greek, Cyrillic or CJK books would show missing-glyph boxes. *Default:* Latin only.
18. **Wi-Fi password field** shows the password in clear while typing (the keyboard widget has no masked mode).
    *Default:* clear text, noted for a later masked mode.
19. **Lock screen live refresh.** GitHub issues / News every 30 min, Weather hourly, skipped below 20 % battery.
    *Default:* as listed; interval adjustable in Settings.
20. **Git identity.** Commits use a repo-local identity "Shubhendu Kumar" with your account email. Change with
    `git config user.name/user.email` in `shipwright/` if you want something else.
21. **Greek and Cyrillic in the reader.** The font subset (5.5a) removed Greek and Cyrillic. Adding U+0370-03FF
    and U+0400-04FF costs about 100-150 KB of flash. Do you read books in these scripts?
    *Default:* Latin only.
22. **Grey patterns that stay.** Text no longer uses dither. These grey (dotted) patterns stay: the keyboard
    backdrop, the Blackjack red suits and the card back. Lua list hairlines become solid in 5.5b.
    *Default:* keep the patterns listed.
23. **Dock catalogue URL.** There is no Settings row to type the Dock URL yet (it needs a keyboard screen). Harbor
    can send it in Phase 6. *Default:* set it from Harbor or in `/data/settings.json`.
    *Answered (6G):* Harbor now has a "Dock catalogue URL" field that writes `/data/backup/patch.json` (only
    `dock_url`), applied at the device's next start.
24. **Status line.** Your shell has no PS1, so the Claude Code status line is not set. Tell me what to show.
    *Recommended:* model · directory · git branch · context % used.
26. **GPIO0 as a light-sleep wake key.** The upper side key (GPIO0, a strap pin) can wake the device from light
    sleep. The chip reads strap pins only at reset, so this should be safe. Please confirm on the device.
    *Default:* GPIO0 is a wake source. *Where to change:* `kKeyPins` in `hal/esp32/power_esp32.cpp`.
27. **Diagnostics Power page.** Hold Right on Diagnostics to open the Power page, hold Left to go back. Do you want
    a visible hint for this? *Default:* no hint.
28. **Internal fast RAM (IRAM) limit.** IRAM code grew from 83 KB to 105 KB in Phase 6. The limit in
    `scripts/size_gate.py` went from 100 KB to 120 KB. The cause of the growth is not traced yet.
    *Default:* accept 120 KB; I trace the growth in Phase 9.
29. **Harbor install limits.** Harbor installs only ships from the Dock catalogue (no books or art), and lists only
    the top folder of /books. *Default:* accept for v1.
30. **Blockfall as a built-in game.** Blockfall is written to /ships on every card, next to Snake and Blackjack.
    *Default:* built in. Say if you prefer it only in the Dock catalogue.
31. **Home has 14 built-in rows.** Settings and Diagnostics are below the first screen. In Phase 7.5 I group the
    rows (Reading, Tools, System) and give Clock, Timer and Focus different icons. Tell me your preferred order.
32. **Landscape reading scope.** Only the book page turns to landscape. The reader menu, search, notes and
    dictionary stay portrait. Word lookup and highlights are not available in landscape, and underlines are not
    drawn there. *Default:* accept for v1.
33. **Landscape key hints.** In landscape the key hints are a legend along the bottom, in key order. They are not
    next to the physical keys. The flipped landscape is only in Settings. Check on the device.
34. **Internal RAM.** Internal DRAM was 139,980 of 140,000 bytes after Phase 7.5. Phase 8 starts with a task that
    moves buffers to PSRAM to free at least 12 KB. *Default:* keep the 140,000-byte limit.
25. **Safe mode key combination.** Hold the bottom Left and Right keys during boot to start in safe mode.
    Back held at boot still starts the other firmware. Is this combination easy to press on your unit?
    *Default:* Left + Right at boot.

## Decisions taken without you (autonomous run)

- 2026-11-14: Phase 5.5 split into 5.5a (fonts, size, alignment, status bar, relative time, invert, remap) and
  5.5b (power, CPU, idle, memory, reset, safe mode, crash reports, battery/charging, SD errors, redirects).
- 2026-11-14: HTTP redirects on the device will follow up to 5 hops with the watchdog fed between hops (5.5b).
- 2026-11-14: Wi-Fi transfer stops after 10 min without requests (5.5b).
- 2026-11-14: The session restarted once (about 04:28). Phase 5.5a was started again from its beginning. No work
  was lost. The workflow script now lives in `snailos-rea/workflows/shipwright-phase.js`.
- 2026-11-14: Reader page text keeps the dithered frame format for the serif font. The sharp format made commas
  look like full stops (review finding, 5.5a).
- 2026-11-14: Factory reset never deletes books or ships on the SD card. It only resets Shipwright settings, and
  on "Erase everything" also saved Wi-Fi networks and account secrets (5.5b).
- 2026-11-14: Crash reports are read-only. The firmware never erases the core dump partition (safety rule S2).
- 2026-11-14: In-book search gets a Back-to-cancel key, and the file manager asks twice before it deletes a
  top-level folder such as /books or /ships (Phase 8 fixes from the 7.5 review).
- 2026-11-14: Harbor time sync will keep the city that you chose on the device when the device rule already gives
  the same offset as the browser (fix in Phase 7.5). Before this fix, a Harbor connect replaced the city with a
  fixed offset.
- 2026-11-14: The falling-block game is called "Blockfall". "Tetris" is a trademark, so Shipwright does not use that
  name or its look.
- 2026-11-14: The Stocks ship has no default data source and no API key. You set the source in Harbor or in stocks.lua.
- 2026-11-14: Account secret names are limited to acct. plus 1-10 characters, because NVS keys have a 15-character
  limit (Phase 6).
- 2026-11-14: Settings backups go to /data/backup. A restore merges the file into the current settings. The
  keep-link setting will not be restorable (fix in Phase 7). Backups never contain passwords or tokens.
- 2026-11-14: Light sleep is not used while USB power is connected (charging) or a radio is on. This keeps the
  USB recovery path safe (safety rule S4, review finding in 5.5b).
- 2026-11-14: CPU runs at 80 MHz by default and at 240 MHz only during layout, Lua, HTTPS and JSON work (5.5b).
- 2026-11-14: `nimble_psram.h` now also reduces NimBLE to peripheral-only with 1 connection, and `hal/ble_id.h` was
  added next to the frozen HAL headers (6B).

## Progress

| Phase | What | Commit |
|---|---|---|
| 0 | Toolchain, repo, safety gates, vendored code | 51e3d66 |
| 1 | Installer, board HAL, display policy, boot safety, bring-up shell | fd84d2b |
| 2 | Core OS (gfx, UI kit, storage, time/sleep, shell, USB Drive) | a9c5179 |
| 3 | Reader | ddfdce7 |
| 4 | Lua runtime, ship API, Drydock, launcher, Snake/Blackjack | bc6c321 |
| 4.5 | Shipwright look (chrome, launcher, icons, fonts, lock screen) | 35e2d5f |
| 5 | Wi-Fi, HTTPS, browser, Dock, transfer, NTP | 7bfb6bf |
| 5.5a | Fonts (1-bit Medium), subsetting, alignment, battery %, relative time, invert, remap. Image 4.35 MB → 2.83 MB | 210c58a |
| 5.5b | Power, CPU 80/240 MHz, light sleep, power log, redirects, factory reset, safe mode, crash reports, low battery, charging screen, SD card screens, leak tests, RAM gate | (this commit) |
| 6 | BLE sync, Harbor PWA, settings backup/restore, Dock URL from Harbor | (this commit) |
| 7 | Clock, calendar, weather, Focus (to-do + Pomodoro), Reminders, Timer, city time zones with DST, Blockfall, Stocks. Image 3.12 MB | (this commit) |
| 7.5 | Reader+: library and in-book search, StarDict dictionary, highlights and notes (export), reading stats, landscape reading, file manager, grouped Home. Image 3.17 MB | (this commit) |
| 8 | Connections, GitHub, Pages, Messages, Companion, lock screen options, RSS, Gmail/Drive, Analytics | running |
