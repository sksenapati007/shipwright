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

## Decisions taken without you (autonomous run)

- 2026-11-14: Phase 5.5 split into 5.5a (fonts, size, alignment, status bar, relative time, invert, remap) and
  5.5b (power, CPU, idle, memory, reset, safe mode, crash reports, battery/charging, SD errors, redirects).
- 2026-11-14: HTTP redirects on the device will follow up to 5 hops with the watchdog fed between hops (5.5b).
- 2026-11-14: Wi-Fi transfer stops after 10 min without requests (5.5b).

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
| 5.5a | Fonts (1-bit Medium), subsetting, alignment, battery %, relative time, invert, remap | running |
