-- @ship   BigHeap
-- @api    1
-- Holds a 390 KB string; building it transiently needs about twice that.
local big = string.rep("x", 390000)
function ship.render(ui)
  ui.heading("Big")
  ui.para("bytes: " .. #big)
end
