-- @ship   EagerFetch
-- @api    1
local msg = "none"
function ship.launch()
  local status = ship.fetch("https://example.com/hello.json")
  msg = tostring(status)
end
function ship.render(ui)
  ui.heading("Eager")
  ui.para(msg)
end
