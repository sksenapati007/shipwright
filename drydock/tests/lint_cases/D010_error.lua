-- @ship   Boom
-- @api    1
local n = 0
function ship.press(key)
  if key == "ok" then n = n + 1 end
  if n >= 2 then error("boom after two ok presses") end
end
function ship.render(ui)
  ui.heading("Boom")
  ui.para("presses: " .. n)
end
