-- @ship   Wide
-- @api    1
function ship.render(ui)
  ui.heading("Wide")
  ui.item(string.rep("WIDE ", 20), { selected = true })
end
