-- @ship   Dice in render
-- @api    1
function ship.render(ui)
  ui.heading("Roll " .. ship.random(6))
end
