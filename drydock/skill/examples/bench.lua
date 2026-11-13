-- @ship   Bench
-- @icon   bench
-- @api    1
-- @version 1.0.0
-- Instruction budget bench. Each pulse runs a fixed loop and the ship logs "iterations/pulse N". OK starts and
-- stops, up/down halve and double the loop (50,000 to 400,000 iterations, about 2 VM instructions each).
-- The screen shows pulses done, seconds elapsed and the average per second, so the on-device speed of the VM
-- can be read off and used to tune budget::LUA_INSTRUCTIONS_PER_CALLBACK.

local MIN, MAX = 50000, 400000
local size = 100000
local running = false
local pulses, started, now, sink = 0, 0, 0, 0

function ship.press(key)
  if key == "ok" then
    running = not running
    if running then
      pulses, started, now = 0, ship.now(), ship.now()
      ship.every(250)
    else
      ship.every(0)
    end
  elseif key == "up" then
    size = math.min(size * 2, MAX)
  elseif key == "down" then
    size = math.max(size // 2, MIN)
  end
end

function ship.pulse()
  local x = sink
  for i = 1, size do
    x = x + i
  end
  sink = x
  pulses = pulses + 1
  now = ship.now()
  ship.log("iterations/pulse " .. size .. " pulse " .. pulses)
end

function ship.render(ui)
  local secs = now - started
  ui.heading("Bench")
  ui.para("Iterations per pulse: " .. size)
  ui.item(running and "Running" or "Stopped", { selected = true, value = "OK" })
  ui.divider()
  ui.para("Pulses: " .. pulses)
  ui.para("Seconds: " .. secs)
  if secs > 0 then
    ui.para("Iterations per second: " .. (pulses * size) // secs)
  end
  ui.footer("Up/down size   OK start/stop")
end
