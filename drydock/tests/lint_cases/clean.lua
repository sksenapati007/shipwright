-- @ship   Counter
-- @icon   counter
-- @api    1
-- @version 1.0.0
-- A clean ship: list, save and restore, a pulse that stops itself, a fetch in later.
local state = { n = 0, sel = 1, msg = "" }
local items = { "Add one", "Reset", "Slow tick" }

function ship.launch()
  local s = ship.restore()
  if s then
    state.n = s.n or 0
    state.sel = s.sel or 1
  end
end

function ship.press(key)
  if key == "up" then
    state.sel = (state.sel - 2) % #items + 1
  elseif key == "down" then
    state.sel = state.sel % #items + 1
  elseif key == "ok" then
    if state.sel == 1 then
      state.n = state.n + 1
    elseif state.sel == 2 then
      state.n = 0
    else
      ship.every(1000)
    end
    ship.save({ n = state.n, sel = state.sel })
  end
end

function ship.pulse()
  state.n = state.n + 1
  if state.n % 5 == 0 then ship.every(0) end
end

function ship.render(ui)
  ui.heading("Counter")
  ui.para("Count: " .. state.n)
  for i, label in ipairs(items) do
    ui.item(label, { selected = (i == state.sel) })
  end
  ui.footer("Back leave")
end

function ship.dock()
  ship.save({ n = state.n, sel = state.sel })
end
