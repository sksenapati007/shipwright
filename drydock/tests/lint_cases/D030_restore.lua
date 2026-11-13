-- @ship   Forgetful
-- @api    1
-- The saved state is read back wrongly: every restart shows a different count.
local n = 0
function ship.launch()
  local s = ship.restore()
  if s then n = s.n + 1 end
end
function ship.press(key)
  if key == "ok" then
    n = n + 1
    ship.save({ n = n })
  end
end
function ship.render(ui)
  ui.heading("Forgetful")
  ui.para("n = " .. n)
end
