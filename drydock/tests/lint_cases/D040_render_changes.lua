-- @ship   Flicker
-- @api    1
local frame = 0
function ship.render(ui)
  frame = frame + 1
  ui.heading("Flicker")
  ui.para("frame " .. frame)
end
