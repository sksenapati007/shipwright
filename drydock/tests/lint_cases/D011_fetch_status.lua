-- @ship   Fetcher
-- @api    1
local msg = "idle"
local function load_it()
  local status, data, err = ship.fetch("https://example.com/data.json")
  if err then
    msg = "offline: " .. err
    return
  end
  assert(status == 200, "server answered " .. tostring(status))
  msg = "got " .. #data .. " bytes"
end
function ship.press(key)
  if key == "ok" then ship.later(load_it) end
end
function ship.render(ui)
  ui.heading("Fetcher")
  ui.para(msg)
end
