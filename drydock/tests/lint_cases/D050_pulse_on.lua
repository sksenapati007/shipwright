-- @ship   Idler
-- @api    1
function ship.launch()
  ship.every(500)
end
function ship.pulse()
end
function ship.render(ui)
  ui.heading("Idler")
  ui.para("nothing changes")
end
