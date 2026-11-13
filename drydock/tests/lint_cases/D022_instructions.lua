-- @ship   Busy
-- @api    1
local total = 0
function ship.press(key)
  if key == "ok" then
    local x = 0
    for i = 1, 520000 do x = x + i % 7 end
    total = x
  end
end
function ship.render(ui)
  ui.heading("Busy")
  ui.para("total: " .. total)
end
