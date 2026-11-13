# Shipwright ships (Codex / AGENTS.md entry point)

When asked to make, fix or preview a Shipwright ship (a single-file Lua app for the Xteink X4 e-reader), follow
`SKILL.md` in this directory. It is the same skill Claude Code loads; this file only points Codex at it.

- Read `SKILL.md`, then `reference/ship-api.md` before writing any code. Start from `examples/*.lua`.
- Loop: write the ship, run `drydock lint ship.lua` until clean, run `drydock shot ship.lua --keys "down,ok" -o out.png`
  and look at the PNG, iterate.
- Finish by showing the user the Lua file for review. Only after they approve, copy it to `/ships` on the microSD
  card (or send it from Harbor). Never copy to the card unreviewed.
- A ship is one Lua file of 131,072 bytes or less. No `io`, `os`, `require`, `load` or `coroutine`.

If this skill was installed as a section of an AGENTS.md rather than as a skill directory, the files live in
`~/.codex/skills/shipwright-ships/` (or `.codex/skills/shipwright-ships/` in the project); install them with
`drydock install-skill --codex`.
