# Shipwright ship API reference (api level 1)

A ship is one Lua 5.4 file of at most 131,072 bytes in `/ships` on the SD card. The OS loads it, calls the
callbacks you define on the global `ship`, and draws what `ship.render` builds. You never touch pixels or
coordinates: `ui.*` calls append rows to a flow layout.

## File header

The first 10 lines hold `-- @key value` comments:

```text
-- @ship   Snake            required, 20 characters or less
-- @icon   snake            optional: a built-in glyph name, or /ships/art/<icon>.sbm
-- @api    1                required
-- @version 1.0.0           optional
-- @accounts github         optional, comma list, shown before first launch
```

Built-in icon glyphs: snake, blackjack, book, clock, calendar, weather, cloud, game, list, settings, wifi, note,
counter, hello, bench, star, heart. Any other `@icon` needs `art/<icon>.sbm` next to the ship (see Art below).

## Lifecycle

`ship.render` is the only required callback.

```lua
-- @ship   Lifecycle
-- @api    1
local taps = 0

function ship.launch()           -- once, after the file loads. No fetch, no drawing.
  local saved = ship.restore()
  if saved then taps = saved.taps or 0 end
end

function ship.press(key, held)   -- "up" "down" "left" "right" "ok"; Back never arrives, it leaves the ship
  if key == "ok" then
    taps = taps + 1
    ship.save({ taps = taps })
  end
end

function ship.pulse()            -- every ship.every(ms) interval
  taps = taps + 0
end

function ship.render(ui)         -- builds the frame; keep it a pure function of your state
  ui.heading("Taps")
  ui.para(tostring(taps))
end

function ship.dock()             -- on exit; the last chance to save
  ship.save({ taps = taps })
end
```

- `up` and `down` are the two side keys, `left` and `right` the front buttons. `held` is true for a long press of `ok`. The arrow keys arrive when the key goes down, and a hold sends nothing more.
- A Lua error, or a callback that runs past its instruction budget, stops the ship and shows an error screen with
  the message and line. The ship is not called again.
- `render` may run at any time and more than once. It must not call `ship.save`, `ship.stash`, `ship.every`,
  `ship.fetch` or `ship.random`, and two renders in a row must give the same frame. `drydock lint` checks this (D040).
- Each callback gets a fresh budget of 2,000,000 VM instructions (about a quarter of a second or less). Do heavy
  work in small steps across pulses.

## Frame builder `ui`

Only valid inside `ship.render`. Entries flow top to bottom. A frame holds at most 256 entries and 32 KB of text;
the 257th entry raises "display list full".

| Call | Draws |
|---|---|
| `ui.heading(text)` | large title |
| `ui.para(text)` | wrapped body text |
| `ui.note(text)` | small text |
| `ui.item(label, {selected=bool, value=string, icon=string})` | list row; the selected row is inverted; `value` sits at the right |
| `ui.divider()` | horizontal rule |
| `ui.space(px)` | vertical gap, 0 to 200 |
| `ui.picture(name)` | `/ships/art/<name>.sbm`, centred |
| `ui.qr(text)` | QR code, 300 bytes of text or less |
| `ui.align("left" or "center")` | alignment of the entries that follow |
| `ui.grid{cols=, rows=, cells=, banner=}` | tile board up to 32 x 32 |
| `ui.hand{cards={...}, label=}` | playing cards, 1 to 64 |
| `ui.status(text)` | one bold status line pinned just above the key-hint bar |
| `ui.hints{back, ok, left, right}` | labels for the four bottom keys, left to right; `nil` or `false` leaves a slot blank |
| `ui.footer(text)` | older form of the hint bar: one centred line of text; `ui.hints` is better |

The OS draws the chrome around your frame: a top bar with the ship's `@ship` name, the battery and the clock, and a
bottom hint bar. You do not call anything for the top bar. Hint labels sit under the matching physical keys, so write
them as short lowercase verbs (`ui.hints{"menu", "pause"}` labels Back and OK, and leaves Left and Right blank). If a
frame has several `ui.status` or `ui.hints`/`ui.footer` calls, the last one wins.

On the `ui.grid` board, `cells` characters are: `#` solid square, `@` inset square, `o` small dot square, `*` cross,
`.` small dot (an empty cell on a dot-grid board), `H` solid square with a hollow centre, `O` round disc, digits `0`
to `9` as numerals; anything else is blank.

A list that is longer than the screen scrolls to keep the selected `ui.item` visible.

```lua
-- @ship   Frame demo
-- @api    1
function ship.render(ui)
  ui.status("Status line")
  ui.heading("Heading")
  ui.para("Body text wraps to the screen width and keeps flowing down the page.")
  ui.note("A small note")
  ui.divider()
  ui.item("First", { selected = true, value = "on" })
  ui.item("Second", { value = "off" })
  ui.space(24)
  ui.align("center")
  ui.qr("https://example.com")
  ui.footer("Back leave")
end
```

### Grid

`cells` is a string of exactly `cols * rows` characters, row by row. A space is empty, `#` a solid block, `o` a dot,
`@` a filled square, `*` a star, `0` to `9` a digit. `banner` is optional text above the board. The tile size is
chosen to fit.

```lua
-- @ship   Grid demo
-- @api    1
function ship.render(ui)
  local cells = {}
  for i = 1, 8 * 6 do cells[i] = " " end
  cells[1], cells[8], cells[41], cells[48] = "#", "#", "#", "#"
  cells[20], cells[21] = "@", "*"
  ui.grid{ cols = 8, rows = 6, cells = table.concat(cells), banner = "Board" }
end
```

### Cards

Cards are strings: rank `A 2..10 J Q K` followed by suit `S H D C`. `"??"` is a face-down card.

```lua
-- @ship   Hand demo
-- @api    1
function ship.render(ui)
  ui.align("center")
  ui.hand{ cards = { "AS", "10H", "??" }, label = "Dealer" }
end
```

## Services

| Call | Behaviour |
|---|---|
| `ship.save(tbl)` / `ship.restore()` | Persist one table. `save` returns `false, err` for more than 16,384 bytes of JSON, functions, cycles, NaN, or tables that are neither a plain list nor all-string-keyed (a list with holes is rejected). `restore` returns the table or `nil` |
| `ship.stash(key [, value])` | Per-ship SD store: up to 16 keys of `[A-Za-z0-9_-]`, 1 to 32 characters; values up to 262,144 bytes; 2 MiB per ship. `nil` deletes. Read with `ship.stash(key)` |
| `ship.every(ms)` | Pulse interval, clamped to 250..60000; `0` turns pulses off |
| `ship.later(fn)` | Run `fn` once after the next frame is on the panel. The place for fetches |
| `ship.fetch(url, opts)` | Blocking HTTP or HTTPS request, returns `status, data, err`. Raises inside `launch` and `render` |
| `ship.account(name)` | `true` when that account is linked. Accepts `"github"` or `"acct.github"`. Ships never see tokens |
| `ship.link(name)` | In `press` or `later` only: opens the Connections screen for that account |
| `ship.refresh("fast" or "clean")` | Waveform hint for the next paint |
| `ship.now()` | Unix seconds |
| `ship.random(n)` | Integer from 1 to `n` (1..2147483647, anything else raises), every value equally likely. Backed by the hardware random number generator on the device and by a seeded generator in Drydock, so `--seed N` repeats a run exactly. Call it from `press`, `pulse` or `later`, never from `render` (D040) |
| `ship.tilt_enable(on)` | `true` asks the OS to power the tilt sensor (IMU) for this ship, `false` releases it. Returns whether the ship now holds it: `false` on a board without a sensor. The OS also releases it when the ship exits, on sleep and on error. Leave it off unless the ship steers by tilt: the sensor drains the battery |
| `ship.tilt()` | `x, y`, each from -1 to 1: `x` is the roll left (-1) to right (1), `y` the pitch, back to forward. A small dead zone around the pose you held when you enabled it reads 0, and full scale is about 30 degrees. Returns `nil, nil` when the ship has not enabled tilt or the board has no sensor, so always test for `nil`. Poll it from `pulse` (250 ms floor), not from `render` |
| `ship.date([t])` | `{year, month, day, hour, min, sec, wday}` in local time; `wday` is 1..7 with Sunday = 1 |
| `ship.log(...)` | Serial log on the device, stderr in Drydock. `print` does the same |
| `ship.exit()` | Leave the ship (calls `ship.dock` first) |

A saved table survives leaving the ship and a reboot. Use it for the state `render` shows; use the stash for
bigger blobs such as a cached response.

```lua
-- @ship   Save demo
-- @api    1
local score = 0

function ship.launch()
  local s = ship.restore()
  score = s and s.score or 0
end

function ship.press(key)
  if key == "ok" then
    score = score + 1
    local ok, err = ship.save({ score = score })
    if not ok then ship.log("save failed: " .. tostring(err)) end
  end
end

function ship.render(ui)
  ui.heading("Score " .. score)
end
```

```lua
-- @ship   Pulse demo
-- @api    1
local seconds, running = 0, false

function ship.press(key)
  if key == "ok" then
    running = not running
    ship.every(running and 1000 or 0)
  end
end

function ship.pulse()
  seconds = seconds + 1
end

function ship.render(ui)
  ui.heading(running and "Running" or "Stopped")
  ui.para(seconds .. " s")
end
```

A pulse that leaves the screen unchanged for 20 pulses in a row is a lint warning (D050): turn it off when idle.

### Fetch

Fetches must happen outside `launch` and `render`: put them in `ship.later` (or `ship.press`). The screen is on the
panel before the request starts, so the user sees "Loading" while it runs.

```lua
-- @ship   Fetch demo
-- @api    1
local text = "Loading..."

local function load()
  local status, data, err = ship.fetch("https://example.com/api/today")
  if not status then
    text = "Offline: " .. tostring(err)
  elseif status ~= 200 then
    text = "Server said " .. status
  else
    text = "Got " .. #data .. " bytes"
  end
end

function ship.launch()
  ship.later(load)
end

function ship.render(ui)
  ui.heading("Today")
  ui.para(text)
end
```

- `status, data, nil` for any HTTP status (check `status`); `nil, nil, err` when the request itself failed.
- Options: `method` (`"GET"` or `"POST"`), `body` (65,536 bytes or less). The response is capped at 2 MiB, and a
  response that does not fit the 1 MiB Lua heap returns `"low memory"`.
- Errors: `"offline"`, `"low memory"`, `"too large"`, `"not linked"`, `"host not allowed"`, `"bad json"`.
- Coming in a later release (they raise "not available yet" now): `pick = {"a", "b.c"}` keeps only those dotted
  JSON fields; `rows = "items"` with `each = function(row) ... end` streams an array and stops on `return false`.
- `account = "github"` (or `"acct.github"`) adds the user's credentials for hosts on that account's list. The error is
  `"not linked"` when the account is missing or unusable, and `"host not allowed"` when the URL is not https or its host
  is not on the account's list. Credentials are sent only to the requested host, never to a host a redirect points at.
- `drydock lint` serves canned fixtures for every literal URL: a 64 KB JSON document, HTTP 500, and offline (D011).
  Always handle `status ~= 200` and `nil`.

## Sandbox

Libraries: base, `string`, `table`, `math`, `utf8`. Not available (nil): `io os package debug coroutine dofile
loadfile load require collectgarbage` and `string.dump`. `print` is `ship.log`. A ship that looks like it uses
one of the removed names fails lint rule D003.

| Limit | Value |
|---|---|
| Lua heap | 1,048,576 bytes |
| Instructions per callback | 2,000,000 |
| Source size | 131,072 bytes |
| Display list | 256 entries, 32 KB of text |
| Save | 16,384 bytes |
| Stash | 16 keys, 256 KB each, 2 MiB per ship |
| Fetch body / response | 64 KB / 2 MiB |
| Launcher | 64 ships, scrolling |

## Art: the `.sbm` format

`ui.picture(name)` and `@icon` use 1-bit bitmaps stored as `/ships/art/<name>.sbm`. The file is:

| Offset | Size | Content |
|---|---|---|
| 0 | 4 | the ASCII bytes `SBM1` |
| 4 | 2 | width in pixels, unsigned 16-bit little-endian, 1 to 480 |
| 6 | 2 | height in pixels, unsigned 16-bit little-endian, 1 to 800 |
| 8 | rows | `height` rows of `ceil(width / 8)` bytes, most significant bit first, each row padded to a whole byte |

A bit set = white, a bit clear = black. The largest picture is 480 x 800 pixels. Convert any JPEG or PNG with
Drydock (Floyd-Steinberg dithering, alpha composited on white, height capped at 800):

```text
drydock art logo.png ships/art/logo.sbm --width 240
```

In a ship, `ui.picture("logo")` then draws `/ships/art/logo.sbm`. A missing file is lint warning D052.

## Drydock

```text
drydock lint  ship.lua [--json] [--seed n] [--frames 4000]
drydock shot  ship.lua [--keys "down,ok,wait:1000"] [-o out.png] [--seed n] [--time unix]
drydock run   ship.lua --keys "..." --out frames/ [--fixtures dir] [--time unix] [--seed n]
drydock art   in.(jpg|png) out.sbm [--width 480]
```

Keys: `up down left right ok back power`, `hold:KEY`, `wait:MS`, `tilt:ROLL[/PITCH]`, comma separated. `tilt:` sets the
scripted device pose in degrees (`tilt:30` rolls right, `tilt:-30` left, `tilt:0/30` pitches) and waits 600 ms for the
filter; a ship sees it through `ship.tilt()` once it called `ship.tilt_enable(true)`. `shot` and `run` are
deterministic for a given `--seed` and `--time`.

Lint rules (errors exit 1):

| Rule | Level | Check |
|---|---|---|
| D001 | error | header: `@ship` (1 to 20 characters) and `@api 1`; size; valid UTF-8, no leading BOM |
| D002 | error | compiles and defines `ship.render` |
| D003 | error | uses a removed global |
| D010 | error | key and pulse fuzz: no Lua error, no budget overrun, no display-list overflow |
| D011 | error | the same fuzz with `ship.fetch` served from fixtures |
| D020 | error | peak Lua heap over 70 % of the cap |
| D021 | warn | peak Lua heap over 262,144 bytes |
| D022 | warn | a callback used more than half of its instruction budget |
| D030 | error | state does not survive save, kill, restore, launch, render |
| D031 | error | `ship.save` payload over 16,384 bytes or not serialisable |
| D040 | error | `render` is impure: it changes between calls or calls save, stash, fetch, every or random |
| D041 | error | `ship.fetch` or `ship.link` called from `launch` |
| D050 | warn | pulse left on with identical frames |
| D051 | warn | an item label or heading is wider than the screen |
| D052 | warn | referenced art file is missing |

Every fuzz failure prints a `seed:` and a `keys:` trail and a `reproduce:` line to replay it with `drydock run`.
