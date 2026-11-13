-- @ship   Hoarder
-- @api    1
local ok_save = true
function ship.press(key)
  if key == "ok" then
    ok_save = ship.save({ blob = string.rep("x", 20000) })
  end
end
function ship.render(ui)
  ui.heading("Hoarder")
  ui.para(ok_save and "saved" or "save failed")
end
