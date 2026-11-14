---
name: shipwright-ships
description: Write, lint, preview and install ships (single-file Lua apps) for the Shipwright e-reader firmware. Use when asked to make or fix a Shipwright ship, an e-reader Lua app, a game or widget for the Xteink X4, or to use drydock.
---

# Writing Shipwright ships

This skill works in Claude Code and in Codex (`AGENTS.md` here is the Codex entry point; it points back at this
file). Install it with `drydock install-skill --claude` or `drydock install-skill --codex` (add `--project DIR` to
install into one project instead of your home directory, `--force` to overwrite, `--dry-run` to preview).

A ship is one Lua file (131,072 bytes or less) that draws a screen with `ui.*` calls and reacts to five keys. The
OS owns the e-ink panel; you only describe the frame. Read `reference/ship-api.md` before writing: it lists every
call, limit and lint rule. To page the user from a session (ask a question, wait for the answer, continue a thread), read
`reference/pages.md` and use `drydock/page/shipwright-page` (run it from the repo path).
Start from an example:

- `examples/hello.lua`: smallest ship, one `render` function.
- `examples/counter.lua`: keys, a selection, save and restore.
- `examples/list.lua`: a scrolling checklist with values.
- `examples/bench.lua`: loop speed bench for tuning the instruction budget on a real device.

Finished games to copy patterns from are `dock/ships/snake.lua` (a pulse-driven grid game) and
`dock/ships/blackjack.lua` (cards and a menu).

## Workflow

1. **Write** the ship. Start with the header (`@ship`, `@api 1`), keep every value `render` shows in local state,
   and make `render` a pure function of that state.
2. **Lint**: `drydock lint ship.lua`. Fix every error and every warning. A failure prints a `seed:` and a `keys:`
   trail and a `reproduce:` command that replays it.
3. **Shot**: `drydock shot ship.lua --keys "down,ok" -o out.png`, then open the PNG and look at it. The device
   panel is 480 x 800, one bit per pixel. Check text fits, the selected row is visible, nothing is cut off.
   For timed behaviour use `--keys "ok,wait:2000"`; `--seed 1` makes `math.random` and `ship.random` repeatable. Use `ship.random(n)` (1..n) when the result must be properly random on the device (it uses the hardware RNG).
4. **Iterate** until the lint is clean and the screenshots look right for the first screen, a mid-game screen and
   the error or end screen.
5. **Review, then install**: show the user the finished Lua file and let them read it. Only once they approve,
   copy it to `/ships` on the microSD card, or send it from Harbor (the Shipwright PWA) over Bluetooth. Never
   copy an unreviewed file to the card. It appears on the Home screen, sorted by name. Art goes in `/ships/art/`.

## Rules of thumb

- Back always leaves the ship; do not try to handle it. `ship.dock()` runs first, so save there.
- Call `ship.save` only from `press`, `pulse`, `later` or `dock`, never from `render`. Saved tables are plain
  data: strings, numbers, booleans, nested tables. Lists must have no holes.
- Network requests go in `ship.later` or `ship.press`. Always handle `nil` (offline) and `status ~= 200`.
- Turn pulses off (`ship.every(0)`) when nothing is changing; the panel redraws on every pulse.
- Pictures are `.sbm` files (format in the reference). Make them with `drydock art in.png out.sbm`.
- There is no `io`, `os`, `require`, `load` or `coroutine`. Use `ship.now()` and `ship.date()` for time.
