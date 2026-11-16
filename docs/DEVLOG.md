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
    **Answer (14 Nov):** Back, OK, Left, Right (keep).
2. **Launcher keys.** On Home, RIGHT pins/unpins an entry and LEFT moves up. Is that comfortable, or should
   LEFT/RIGHT page through the list and pinning move to a long press of OK?
   *Default:* RIGHT = pin, LEFT = up.
    **Answer (14 Nov):** RIGHT pins, LEFT moves up (keep).
3. **Safety audit before first flash.** I proposed an independent Opus audit of the install/boot/recovery code
   plus a dry run of the installer against a fake flash loaded with your real backup image
   (`backup/x4s3-backup-1.bin`, read locally, NVS never printed). May I use the backup for that?
   *Default:* not done; the installer is tested only against a synthetic image.
    **Answer (14 Nov):** Do both: independent Opus audit + installer dry run against the real backup image (local only, NVS never printed). Scheduled in Phase 9.
4. **Panel controller.** Your unit's controller (UC8279, UC8179 or SSD1677) is only known after the Phase 1
   on-device session (`[XTDET] X4C:` line). Fast custom waveforms are possible only on SSD1677 in v1.
   After v1, do you want a measured "fast waveform" project for an UltraChip controller?
   *Default:* factory waveforms (DU fast partial refresh) on UltraChip.
    **Answer (14 Nov):** Factory waveforms in v1; a measured fast-waveform project after v1, with a factory fallback.
5. **On-device update overwrites the fallback (plan R7).** Updating from the SD card or Dock replaces the bank
   that holds CrossPoint. USB updates keep CrossPoint. Keep on-device update (with a warning) or go USB-only?
   *Default:* keep it, behind an explicit warning.
    **Answer (14 Nov):** Keep on-device update, with a clear warning that CrossPoint will be replaced. USB update stays the default.
6. **USB Drive and the USB pins (plan R9).** USB Drive uses CrossPoint's handoff function, which briefly drives
   GPIO19/20 to hand the port back to USB-Serial/JTAG. Accept this one exception, or remove USB Drive?
   *Default:* accepted, confined to `usb_esp32.cpp`.
    **Answer (14 Nov):** Keep USB Drive (the one GPIO19/20 exception in usb_esp32.cpp).
7. **Manual download mode (plan R8).** Holding the upper side key during a hardware reset is UNVERIFIED on this
   board. The Phase 1 checklist has a non-destructive test. Please run it before relying on USB Drive.
   **Tested 14 Nov (session 1):** holding the left (upper) side key during a USB core reset and during a wake from deep
   sleep did NOT enter download mode, because the chip reads GPIO0 only at a full chip reset. Still UNVERIFIED. The
   automatic USB download method is verified and is the recovery path.

### Accounts, services and hosting
    **Answer (14 Nov), CORRECTED the same evening:** first recorded as verified by the user: holding the upper side key during reset and then flashing over USB recovered the device from a non-booting SnailOS to CrossPoint. Remove the UNVERIFIED label from this step.
8. **Where should Dock (the ship catalogue) and Harbor (the companion web app) be hosted?** Plan default is
   GitHub Pages of your repository; the code uses `https://example.invalid/dock/` until you name one.
   *Default:* placeholder; tell me the repo or domain.
    **Answer (14 Nov):** GitHub Pages under user sksenapati007: https://sksenapati007.github.io/shipwright/ (Dock catalogue at .../dock/, Harbor at the site root or .../harbor/). Replace the example.invalid placeholder.
9. **Pages relay.** Agent pages go through ntfy (public `ntfy.sh` or your own server) with a random 128-bit
   topic. The relay operator can read messages. Self-host, or add shared-key encryption of message bodies?
   *Default:* public ntfy.sh, no extra encryption.
    **Answer (14 Nov):** Public ntfy.sh with end-to-end encryption of message bodies using a shared key that Harbor sets up (the relay cannot read the text).
10. **GitHub sign-in.** Primary path is a fine-grained personal access token sent from Harbor. The QR "device
    flow" sign-in needs a GitHub OAuth app client ID that you register. Do you want to register one?
    *Default:* token path only; QR screen says "Add a token in Harbor".
    **Answer (14 Nov):** Token from Harbor only. No GitHub OAuth app; the QR screen says 'Add a token in Harbor'.
11. **Google (Calendar, Gmail, Drive snapshots).** Harbor signs in with Google Identity Services using your own
    Google Cloud client ID. Do you have one, or should Calendar rely on `.ics` import only?
    *Default:* `.ics` import works without Google; Google features wait for your client ID.
    **Answer (14 Nov):** Add a step-by-step guide for creating a Google Cloud OAuth client ID. Harbor asks for the ID the first time a Google feature is used. No ID is committed.
12. **Stocks ship data source.** Free quote APIs usually need a key or rate-limit heavily. Which provider
    (e.g. one with a free key you register), and which tickers by default?
    *Default:* ship built with a configurable provider URL and no default key.
    **Answer (14 Nov):** No default data source; the user sets one later (add a guide with free providers). Default symbols (user): leading Indian stocks on NSE/BSE: indices ^NSEI (NIFTY 50) and ^BSESN (SENSEX) plus large caps RELIANCE.NS, TCS.NS, HDFCBANK.NS, INFY.NS, ICICIBANK.NS. The user may replace them.
13. **Analytics ship.** What should it chart: Plausible, Google Analytics, GitHub repo traffic, or a JSON URL?
    *Default:* generic "chart a JSON URL" ship.
    **Answer (14 Nov):** Generic JSON URL (keep).
14. **News headlines lock screen.** Which RSS/Atom feeds should be preset, if any?
    *Default:* none; you add feeds in Settings or Harbor.

### Product behaviour (defaults chosen during the build)
    **Answer (14 Nov):** Preset feeds: Indian news, world news and tech news (about 3 feeds each, max 10 total; verify each URL works before shipping). The user can edit the list later.
15. **Open Wi-Fi networks are never auto-joined** (protects against fake hotspots with a known name). You can
    still join them by hand. *Default:* keep.
    **Answer (14 Nov):** Never auto-join open networks (keep).
16. **Reader defaults.** Mono font + Roomy spacing (matches the SnailOS look you shared); Serif and Normal in
    Settings. *Default:* Mono + Roomy.
    **Answer (14 Nov):** Serif + Normal is the new default for book text (Noto Serif, normal spacing). Mono and Roomy stay as options.
17. **Languages.** v1 is Latin-script only (fonts subset to Latin + Latin Extended + typographic punctuation;
    saves ~1.2 MB). Greek, Cyrillic or CJK books would show missing-glyph boxes. *Default:* Latin only.
    **Answer (14 Nov):** Add Devanagari (Hindi) for book text. Needs a Noto Devanagari font and complex-script shaping (conjuncts, vowel-sign reordering); plan a shaping step and test with real Hindi EPUBs. Greek/Cyrillic: not requested.
18. **Wi-Fi password field** shows the password in clear while typing (the keyboard widget has no masked mode).
    *Default:* clear text, noted for a later masked mode.
    **Answer (14 Nov):** Mask the password: dots for each letter, the last typed letter shows briefly.
19. **Lock screen live refresh.** GitHub issues / News every 30 min, Weather hourly, skipped below 20 % battery.
    *Default:* as listed; interval adjustable in Settings.
    **Answer (14 Nov):** Quiet hours on by default, 23:00-07:00, with a Settings page to change the start and end times (and to switch them off).
20. **Git identity.** Commits use a repo-local identity "Shubhendu Kumar" with your account email. Change with
    `git config user.name/user.email` in `shipwright/` if you want something else.
    **Answer (14 Nov):** Use name 'catchshubu' and email 12647032+sksenapati007@users.noreply.github.com (set 14 Nov for future commits). Existing unpushed commits keep the old identity unless the user asks for a rewrite.
21. **Greek and Cyrillic in the reader.** The font subset (5.5a) removed Greek and Cyrillic. Adding U+0370-03FF
    and U+0400-04FF costs about 100-150 KB of flash. Do you read books in these scripts?
    *Default:* Latin only.
    **Answer (14 Nov):** Not requested (see Q17: Latin + Devanagari).
22. **Grey patterns that stay.** Text no longer uses dither. These grey (dotted) patterns stay: the keyboard
    backdrop, the Blackjack red suits and the card back. Lua list hairlines become solid in 5.5b.
    *Default:* keep the patterns listed.
    **Answer (14 Nov):** Keep the grey patterns (keyboard backdrop, Blackjack red suits, card back).
23. **Dock catalogue URL.** There is no Settings row to type the Dock URL yet (it needs a keyboard screen). Harbor
    can send it in Phase 6. *Default:* set it from Harbor or in `/data/settings.json`.
    *Answered (6G):* Harbor now has a "Dock catalogue URL" field that writes `/data/backup/patch.json` (only
    `dock_url`), applied at the device's next start.
    **Answer (14 Nov):** Resolved by Q8: the default Dock URL becomes https://sksenapati007.github.io/shipwright/dock/ ; Harbor can still change it.
24. **Status line.** Your shell has no PS1, so the Claude Code status line is not set. Tell me what to show.
    *Recommended:* model · directory · git branch · context % used.
    **Answer (14 Nov):** Status line set up 14 Nov: model · dir (branch) · ctx % · usage left · local time · IST time (~/.claude/statusline-command.sh).
26. **GPIO0 as a light-sleep wake key.** The upper side key (GPIO0, a strap pin) can wake the device from light
    sleep. The chip reads strap pins only at reset, so this should be safe. Please confirm on the device.
    *Default:* GPIO0 is a wake source. *Where to change:* `kKeyPins` in `hal/esp32/power_esp32.cpp`.
    **Answer (14 Nov):** Keep GPIO0 as a wake key; confirm on device that normal restarts are not affected.
27. **Diagnostics Power page.** Hold Right on Diagnostics to open the Power page, hold Left to go back. Do you want
    a visible hint for this? *Default:* no hint.
    **Answer (14 Nov):** Add a visible 'hold → power' hint on the Diagnostics key-hint bar.
28. **Internal fast RAM (IRAM) limit.** IRAM code grew from 83 KB to 105 KB in Phase 6. The limit in
    `scripts/size_gate.py` went from 100 KB to 120 KB. The cause of the growth is not traced yet.
    *Default:* accept 120 KB; I trace the growth in Phase 9.
    **Answer (14 Nov):** Accept the 120 KB IRAM limit now; trace the growth in Phase 9.
29. **Harbor install limits.** Harbor installs only ships from the Dock catalogue (no books or art), and lists only
    the top folder of /books. *Default:* accept for v1.
    **Answer (14 Nov):** Harbor shows /books subfolders and uploads EPUB/TXT into any folder (Dock stays ships only).
30. **Blockfall as a built-in game.** Blockfall is written to /ships on every card, next to Snake and Blackjack.
    *Default:* built in. Say if you prefer it only in the Dock catalogue.
    **Answer (14 Nov):** Keep Blockfall built in.
31. **Home has 14 built-in rows.** Settings and Diagnostics are below the first screen. In Phase 7.5 I group the
    rows (Reading, Tools, System) and give Clock, Timer and Focus different icons. Tell me your preferred order.
    **Answer (14 Nov):** Superseded by Q35 'Home size'.
32. **Landscape reading scope.** Only the book page turns to landscape. The reader menu, search, notes and
    dictionary stay portrait. Word lookup and highlights are not available in landscape, and underlines are not
    drawn there. *Default:* accept for v1.
    **Answer (14 Nov):** Accept for v1: landscape for book pages only.
33. **Landscape key hints.** In landscape the key hints are a legend along the bottom, in key order. They are not
    next to the physical keys. The flipped landscape is only in Settings. Check on the device.
    **Answer (14 Nov):** Keep the bottom legend in landscape.
34. **Internal RAM.** Internal DRAM was 139,980 of 140,000 bytes after Phase 7.5. Phase 8 starts with a task that
    moves buffers to PSRAM to free at least 12 KB. *Default:* keep the 140,000-byte limit.
    **Answer (14 Nov):** Resolved: 8M freed RAM (125.7 KB used). User then chose to LOWER the internal DRAM gate to 130 KB (apply in Phase 8.5, free RAM so the margin stays >= 4 KB under 130 KB).
35. **Home size.** After Phase 8, Home has 20 built-in rows. In Phase 8.5 I plan to keep Reading and Tools on
    Home and move the connected apps (News, Pages, Messages, Companion, Gmail, Drive, GitHub) into one "Connect"
    entry that opens its own list. Pinned entries stay on top. *Default:* as described. Tell me another order.
    **Answer (14 Nov):** Connect folder as planned: Home = pinned, Reading (Now Reading, Library, Browser, Dock), Tools, one 'Connect' entry (News, Pages, Messages, Companion, Gmail, Drive, GitHub), System, then ships.
25. **Safe mode key combination.** Hold the bottom Left and Right keys during boot to start in safe mode.
    Back held at boot still starts the other firmware. Is this combination easy to press on your unit?
    *Default:* Left + Right at boot.
    **Answer (14 Nov):** LEFT + RIGHT at boot (keep).
36. **Old commit identity.** **Answer (14 Nov):** Rewrite the author of all existing commits to catchshubu and the
    GitHub noreply address after Phase 9, before the first push.

37. **AQI scale.** The weather screens will show sunrise, sunset and the air quality index. Which AQI scale is the
    default? *Default:* US AQI. Options in Settings: Indian AQI (CPCB, calculated from pollutant values, an estimate)
    or European AQI.
    **Answer (14 Nov):** US AQI is the default (recommended option). Indian (CPCB estimate) and European stay in Settings.

38. **Tilt to turn the page.** The X4 Classic has a QMI8658 motion sensor (I2C 0x6B) that Shipwright does not use
    yet. Proposed: a quick flick to one side turns forward, to the other side turns back; off by default, on/off and
    sensitivity in Settings; sensor on only while the reader is open (wake-on-motion low-power mode); a clear flick plus
    a short pause to avoid false turns while walking. Thresholds can be tuned only on the real device.
    **Answer (14 Nov):** requested by the user (pasted note). Queued as a follow-up task after the first device sessions.

## On-device sessions

### Session 1 — 14 Nov 2026, about 19:00-19:20 (read-only)

Port: `/dev/cu.usbmodem101` (another USB socket than the docs' `1101`). Nothing was written to the device.

| Step | Command | Result |
|---|---|---|
| 1 | `check` | **Passed** in 56 s. ESP32-S3, 16 MB flash, 8 MB PSRAM, MAC 98:c3:77:be:8c:b4. All 8 security eFuse fields are 0 (the 9.2 fix F1 reads the real espefuse 5.6 output). Partition table MD5 valid, same layout as the backup. otadata seq 5 VALID, live bank app0 = CrossPoint x4c (chip id 9). app1 = the SnailOS C3 image (chip id 5, cannot boot). Board tag confirmed. Chip reset back to CrossPoint. |
| 2 | `backup --verify-existing backup/x4s3-backup-1.bin` | **Passed** in 2 min 16 s. Every region except nvs matches. Kept as the original backup (sha256 978295b0..., in `shipwright/backups/98-c3-77-be-8c-b4/`, git-ignored). |
| 3 | Manual download mode (GPIO0) | **Not reproducible.** First try: "off" in CrossPoint is deep sleep, so pressing Power with the key held only woke CrossPoint (the held key cycled the Home menu). Second try: key held, esptool USB hard reset, then a probe with `--before no-reset`: no download mode, CrossPoint started. The ESP32-S3 reads GPIO0 only at a full chip reset (power-on, brown-out). RECOVERY.md step 4 changed back to UNVERIFIED. |
| — | Automatic USB download | **Verified** five times (check, backup, the reset test). This is the recovery path of RECOVERY.md step 2. |
| 4 | `install` bring-up image (`dist/shipwright-x4c-bringup.bin`, sha256 65fd6e07...) | **Written to app1** with the owner's OK. app0 (CrossPoint) not touched. |
| 5 | First boot of app1 | **Rolled back.** I opened the serial port to capture the log during the 5 s self-test. On macOS this caused a USB chip reset, the bootloader marked seq 6 ABORTED and started CrossPoint. The rollback worked as designed. Log before the reset: UC8279 VER id 0x68, full refresh about 1338 ms, partial about 487 ms, RTC set. |
| 6 | `select app1` (owner's OK), no serial port open | **Passed.** Diagnostics: firmware 0.0.1 board x4c, app1 running, UC8279 id 0x68 ok, battery 100 % 4357 mV charging, RTC 2026-11-14 14:54 UTC ok, SD mounted 14709 MB free, heap free 290 KB (largest 231 KB), PSRAM free 7953 KB, NVS 413 free entries, self-test PASS. All keys work. |
| 7 | Key response | **Slow** (owner report). Cause below. |
| 8 | `install` full image (commit 969e92f, sha256 c3b15ab6...) | **Written to app1** (seq 8 NEW), app0 not touched. The bring-up was VALID (seq 6) before the write. |
| 9 | First boot of the full image | **Rolled back.** Home showed, then the chip reset into CrossPoint (seq 8 ABORTED). Core dump (read-only read of the coredump partition): task watchdog, `loopTask` blocked in `HWCDC::write` from `Diagnostics::logf` ("selftest probe heap"). The USB host was attached but did not read the port, so each log write waited up to 20 x 100 ms. Fix: `Serial.setTxTimeoutMs(0)` in `setup()`, and a `check.sh firmware` step that requires it. |
| 10 | `install` full image (commit f250730, sha256 b5d5814f...) | **Written to app1** (seq 8 NEW over the ABORTED entry), app0 not touched. |
| 11 | First boot of the full image | **Passed.** Home shows and stays: the self-test confirmed the image. Shipwright runs from app1, CrossPoint stays in app0 as the fallback. The keys are faster than the bring-up (owner: "can be more faster"). |
| 12 | Reader, page turn into chapter 24 of an EPUB | **Device restart.** Core dump: `Session::next` -> `enter_chapter(23)` failed, then every later chapter was tried, each with a "Working..." frame, until the task watchdog. Fixed: the walk stops at the failed chapter and the reader shows the error. The failing book is not known yet. |
| 13 | Clock app | **Keys did not respond** (owner). When light sleep was not possible (key down, key window after a wake, USB host), `idle(1000)` from the Clock was a `delay(1000)`, so keys were sampled once a second. Fixed: the fallback delay is at most 10 ms. |
| 14 | Refresh | **Too many refreshes, slow keys** (owner). Found: after the 3 s panel sleep the UC8279 driver forgot its OLD plane, so the next Fast refresh was a full flash. Fixed with `cleanupGrayscaleBuffers(prev)` after wake (controller RAM only). Panel sleep 10 s, Clean every 16, battery redraw at most every 5 min, "Working..." only for chapters >= 32 KB, keys pressed during a shell refresh are kept, draw at 240 MHz, timing log `ui: keys N, key->shown ...`. |
| 15 | Timing log (commit e2eb470) | Key to screen about 0.83-1.0 s: draw 0.20-0.24 s, panel 0.60 s (FastSafe). No full flash after a 15 s pause: the OLD-plane reload after a panel wake works. Next target: the draw time. |
| 16 | "Card error" on the next chapter (log build 28546d1) | Log: `cache write begin /cache/books/<id>/s0001-... failed`. SdFat `mkdir()` fails for an existing folder, so every chapter after the first failed. Fixed in 531bc34 (`hal::fs::mkdirs` uses `SdMan.ensureDirectoryExists`). This was also the cause of the chapter-24 restart. |
| 17 | Diagnostics had no way out | Back was ignored on the self-test-failure page, and a wake restored Diagnostics. Fixed in e66d835 (Back always leaves; never restored). |
| 18 | USB port missing | The Mac saw no USB device at all; another Mac socket worked at once. A socket problem, not the firmware. |
| 19 | Install e66d835 (card fix, Diagnostics fix, Wi-Fi stays on, Phase 9.3 tilt) | **Confirmed.** Home stays; books turn pages into the next chapter. Tilt, Diagnostics Back and Wi-Fi to be checked by the owner. |

Lessons:
- Do not open the serial port while a new image is in its 5 s self-test. On macOS the port open resets the chip, and the bootloader rolls back.
- Slow keys on the bring-up Diagnostics screen. Each key press gives two panel refreshes: one on key-down (the pressed box is drawn), one on key-up (the short press is delivered on release). Each refresh is about 0.5 s on the UC8279, and every 8th refresh is a Clean refresh of about 1.3 s. Key polling stops while the panel refreshes. The full image has one refresh for each press, but it also delivers the short press on release.
- When the port is absent, the device is asleep. Press Power and retry (RECOVERY.md step 3).
- The owner's earlier recovery from SnailOS most likely used the automatic USB method, not the GPIO0 key.

## Decisions taken without you (autonomous run)

- 2026-11-16: Content check of the built-in texts, offline against Wikimedia dumps of 2026-11-01 (the API rate-limited
  this machine). English quotes vs enwikiquote: 284 of 519 confirmed on the author's page or a page of their work;
  23 misattributed, 82 found only on unrelated pages and 130 not found were removed; 101 sourced quotes from the same
  authors' pages were added (385 total, 366 used). Shlokas vs sawikisource: 106 of 126 appear letter for letter in a
  public-domain edition (47 references also confirmed by the verse number); 20 were removed; 'Hitopadesha 2.?' became
  'Hitopadesha 1.36'. The checkers are scripts/check_quotes_wikiquote*.py and scripts/check_shlokas_wikisource.py.
- 2026-11-16: The Phase 9.9 workflow stalled after its implement step (the agent's final result came to the lead after
  a correction message), so the lead ran the gate stage by hand: all checks green and an Opus review with no blocking
  findings.

- 2026-11-14: Opus review of the refresh/keys/reader change: no HIGH finding. Fixed: samples only around the shell's
  own redraw (not during "Working..."/search/quiet frames), samples dropped on a quiet-wake cancel, live key time
  clamped to the last sample, exact 10 ms sample steps, wait for a running sample callback on stop. Accepted risk:
  after a panel busy timeout the frame on the glass can differ from the one the driver keeps until the next Clean
  refresh (at most 16 refreshes).
- 2026-11-14: The flaky native test was test_pages_crypto (a bare "m8" can occur in base64 ciphertext by chance,
  about 1 run in 40). The test now checks for the quoted id.

- 2026-11-14 (session 1, owner asked "fix keys, then install full"): the arrow keys (Left, Right, Prev, Next) give
  their short press on key-down. Back, Ok and Power still act on release, because they have a long-press action. A
  held arrow sends one more `held` event after the key-down press. Calendar, Timer and Reminders reduce their big step
  by one so the total of a hold does not change. The keyboard, Update, Transfer, Timer focus and Reminders field keys
  ignore the extra `held` event. Ships never get `held` for an arrow key (ship-api.md updated).
- 2026-11-14: a screen change now uses a Fast refresh (about 0.5 s on the UC8279), not a Clean one (about 1.3 s). The
  policy still makes every 8th fast refresh a Clean one. The reader, ships, the clock and the exits from the lock
  screen and from the flat-battery screen keep a Clean refresh. An Opus review found no HIGH issue; its 4 fixable
  findings are fixed. Accepted: hold Next in Wi-Fi moves the row and then rescans; in the stopwatch a held Left/Right
  switches to the timer and moves the focus once.
- 2026-11-14: one `check.sh firmware` run had a native test failure that did not repeat in two later runs (1302/1302).
  The log of that run was not kept. Watch for a flaky test.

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
- 2026-11-14 ~19:15: First on-device session (read-only). `check` passed on the real device (preflight ok, eFuses all 0, table MD5 valid, app0 CrossPoint live, app1 SnailOS C3 image). `backup --verify-existing` matched every region except nvs (sha256 978295b0..., kept as the original). GPIO0 manual download mode did NOT work with a USB core reset or a deep-sleep wake (the strap is read only at a full chip reset); RECOVERY.md step 4 is back to UNVERIFIED. The automatic USB download method is verified (5 times). The owner's SnailOS recovery most likely used the USB method. Port on this Mac socket: /dev/cu.usbmodem101.
- 2026-11-14 18:4x: All 17 commits rewritten to author catchshubu <12647032+sksenapati007@users.noreply.github.com> (answer to Q36), before any push. Hashes in this file are the new ones. File contents unchanged.
- 2026-11-14: Sunrise and sunset times follow the 12/24-hour clock setting; AQI is fetched at most once an hour and clamped to 0-999 (Phase 9.1 review, applied in 9.2).
- 2026-11-14: Phase 8 agents 8A, 8B, 8D, 8G, 8L and 8X wrote some code before their tests (test-first order not followed). The tests exist and are not weakened.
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
| 0 | Toolchain, repo, safety gates, vendored code | 8cd17bb |
| 1 | Installer, board HAL, display policy, boot safety, bring-up shell | ba58712 |
| 2 | Core OS (gfx, UI kit, storage, time/sleep, shell, USB Drive) | b3500d0 |
| 3 | Reader | cfd1645 |
| 4 | Lua runtime, ship API, Drydock, launcher, Snake/Blackjack | 419c4d0 |
| 4.5 | Shipwright look (chrome, launcher, icons, fonts, lock screen) | 26fbac1 |
| 5 | Wi-Fi, HTTPS, browser, Dock, transfer, NTP | 44b8b4e |
| 5.5a | Fonts (1-bit Medium), subsetting, alignment, battery %, relative time, invert, remap. Image 4.35 MB → 2.83 MB | e9e8638 |
| 5.5b | Power, CPU 80/240 MHz, light sleep, power log, redirects, factory reset, safe mode, crash reports, low battery, charging screen, SD card screens, leak tests, RAM gate | 30c99f6 |
| 6 | BLE sync, Harbor PWA, settings backup/restore, Dock URL from Harbor | dd7e94d |
| 7 | Clock, calendar, weather, Focus (to-do + Pomodoro), Reminders, Timer, city time zones with DST, Blockfall, Stocks. Image 3.12 MB | a799dec |
| 7.5 | Reader+: library and in-book search, StarDict dictionary, highlights and notes (export), reading stats, landscape reading, file manager, grouped Home. Image 3.17 MB | f3d9b76 |
| 8 | Connections, GitHub ship, Pages over ntfy, Messages, Companion, 7 lock screen options with quiet wake, RSS/News, Gmail/Drive snapshots, Analytics; DRAM freed (127.2 KB). Image 3.24 MB | bbbd7cb |
| 8.5 | Now Reading + Reading Stats redesign, Coin ship (built in), Pages AES-256-GCM end-to-end, hosting on sksenapati007.github.io, Serif default, NSE/BSE symbols, verified preset feeds, guides, Home Connect folder, masked password, quiet hours page, DRAM gate 130 KB (122.6 KB used). Image 3.31 MB | b51b7c8 |
| 9 | On-device update with CrossPoint warning, docs (INSTALL/RECOVERY/README/checklist), release.sh, Hindi (HarfBuzz tiny), IRAM trace (core BLE, nothing to move), real-backup dry run passed. Image 3.83 MB, DRAM 125.4/130 KB | 56ee066 |
| 9.1 | Sunrise/sunset + AQI (US default; Indian CPCB estimate and European in Settings) on Weather and the weather lock screen; README rewritten | b48d6b4 |
| 9.2 | All 11 Opus safety audit findings fixed with tests (F1 preflight parses real espefuse 5.6 output, F2 revert always restores CrossPoint, F3 RTC presence probe, F4 sequential OTA erase, F5-F11); 1298/1298 native tests pass alone; release records the commit | dfa70ad |
