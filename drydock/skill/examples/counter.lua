-- @ship   Counter
-- @icon   counter
-- @api    1
-- @version 1.0.0
-- Keys, state, save and restore. Up/down move the selection, OK acts. Everything the screen shows lives in
-- `state`, so render is a pure function of it and the saved copy restores the same screen.

local state = { n = 0, sel = 1 }
local ACTIONS = { "Add one", "Add ten", "Reset" }

function ship.launch()
  local s = ship.restore()
  if s then
    state.n = s.n or 0
    state.sel = s.sel or 1
  end
end

function ship.press(key)
  if key == "up" then
    state.sel = (state.sel - 2) % #ACTIONS + 1
  elseif key == "down" then
    state.sel = state.sel % #ACTIONS + 1
  elseif key == "ok" then
    if state.sel == 1 then
      state.n = state.n + 1
    elseif state.sel == 2 then
      state.n = state.n + 10
    else
      state.n = 0
    end
    ship.save(state)
  end
end

function ship.render(ui)
  ui.heading("Counter")
  ui.para("Count: " .. state.n)
  ui.divider()
  for i, label in ipairs(ACTIONS) do
    ui.item(label, { selected = i == state.sel })
  end
  ui.footer("Up/down choose   OK act")
end

function ship.dock()
  ship.save(state)
end
