# Reference: SnailOS feature set and app model (prior art, for design inspiration only)

Do NOT copy SnailOS code, text or exact API names. Shipwright designs its own API (`ship.*`).

## Feature table (SnailOS column, user wants all of it in Shipwright v1; pricing/support excluded)
- Display driver: own driver + factory-waveform fallback. Partial refresh 123 ms (own) vs 499 ms (factory). Full refresh ~1.7 s (stock ~3.8 s).
- Reader: EPUB + plain text, cover and inline JPEG/PNG art, chapter navigation, multiple bookmarks, saved progress, text size and justification settings.
- Web browser: plain-text browser; every page kept on the SD card.
- App store: installs card apps over Wi-Fi from a published catalogue. App = one Lua file, readable/editable.
- Create your own apps: ships Claude Code / Codex skills. Describe an app to a coding agent, review and copy the Lua file to microSD.
- Connect: GitHub, Analytics, Search Console, Calendar, Congress; sign in by scanning a QR code; device holds a revocable token with approved permissions.
- Companion: free Bluetooth sync with phone. (Shipwright: Harbor PWA instead; notification mirroring OUT of scope.)
- Page: receive and answer messages from your AI agents with the buttons; inbox cached on the card.
- Wi-Fi: scan, join, remember; Drive moves files on/off the card; Store, Weather, Browser, Connect, Page use it.
- Clock (three faces), Calendar (month grid -> day -> event), Weather (six-day forecast).
- Games: Snake, Blackjack, plus store apps.
- Original firmware: backed up before two-bank layout is installed.

## App model (SnailOS Lua card apps)
- One `.lua` file in `/apps`. Header comments `--!name`, `--!icon`.
- Callbacks: `start()` once; `key(k)` with up/down/left/right/ok/top (BACK reserved by OS); `tick()` while a tick interval is active; `draw()` pure function of state, may run any time.
- Drawing is a display list, no coordinates: title, text, small, row(label, selected, icon), rule, gap, image(name), qr(text), center(on).
- High-level widgets: cards(spec) playing cards; board(spec,size,banner) tile grid up to 32x32 with cell codes (# o @ * . {n}); card{sprite,name,num,types,stats,info} full trading card.
- Other: status, hint, save(s) (<=1024 B), load(), cache(key[,value]) (8 entries, 24576 B values, 131072 B quota, LRU), fetch(url[, "a,b,c", sink]) (engine parses JSON outside Lua budget, sink per row, return false stops), tick(ms) granted 450-60000 ms (turn off when idle: ticking keeps panel rails up, ~20 mA), after(fn) runs after first frame painted (never fetch in start()), ink("fast") short waveform.
- Accounts: paired(), connect(name) in draw, connectkey(k) in key -> idle/waiting/done/cancel/denied/expired/error. Engine draws login and holds tokens; app never sees credentials.
- Limits: 24576 source bytes, 49152 live Lua bytes, 200000 VM instructions per handler, 96 display entries, 16 launcher slots. io/os/package/debug not opened; dofile/loadfile/collectgarbage removed.
- Dev loop: write file -> lint tool (4000 random-key frames unpaired, 4000 paired with 12288-byte document, 30000 steps checking saved state invariants; fail if peak memory >70% unpaired / >85% paired) -> art conversion tool (photo -> 1-bit).
- Store: device fetches a JSON index; flat entries name,file,desc,category,also,author,version,size,soon; files served from a static host; Lua+art to /apps, EPUB to /books (<=32 MiB); staged download before replace.
- Panel: X4 is 480 x 800 portrait, monochrome; redraw ~500 ms, so turn-based apps only.
