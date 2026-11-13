-- @ship   MidHeap
-- @api    1
local big = string.rep("x", 140000)
function ship.render(ui)
  ui.heading("Mid")
  ui.para("bytes: " .. #big)
end
