-- @ship   Headlines
-- @api    1
-- A clean ship that fetches in ship.later and survives HTTP errors, big bodies and being offline.
local state = { lines = {}, note = "Press OK to load" }

local function load_it()
  local status, data, err = ship.fetch("https://example.com/headlines.json")
  state.lines = {}
  if err then
    state.note = "Cannot load: " .. err
  elseif status ~= 200 then
    state.note = "Server said " .. status
  else
    state.note = "Loaded " .. math.min(#data, 99999) .. " bytes"
    for id in data:gmatch('"id":(%d+)') do
      if #state.lines >= 5 then break end
      state.lines[#state.lines + 1] = "Item " .. id
    end
  end
end

function ship.press(key)
  if key == "ok" then
    state.note = "Loading..."
    ship.later(load_it)
  end
end

function ship.render(ui)
  ui.heading("Headlines")
  ui.note(state.note)
  for i, l in ipairs(state.lines) do
    ui.item(l, { selected = i == 1 })
  end
  ui.footer("OK load")
end
