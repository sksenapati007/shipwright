-- @ship   List
-- @icon   list
-- @api    1
-- @version 1.0.0
-- A checklist with a value column. Up/down move, OK ticks an item. The list is longer than the screen so the
-- renderer scrolls to keep the selected row visible.

local ITEMS = {
  "Water the plants", "Charge the reader", "Back up the card", "Write to Sam", "Book a dentist",
  "Sort the shelf", "Return library books", "Buy coffee", "Fix the bike light", "Plan the weekend",
  "Read one chapter", "Take a walk",
}
local done = {}   -- a plain list of booleans: saved tables cannot have holes
for i = 1, #ITEMS do done[i] = false end
local sel = 1

function ship.launch()
  local s = ship.restore()
  if s and type(s.done) == "table" and #s.done == #ITEMS then
    done = s.done
    sel = s.sel or 1
  end
end

function ship.press(key)
  if key == "up" then
    sel = (sel - 2) % #ITEMS + 1
  elseif key == "down" then
    sel = sel % #ITEMS + 1
  elseif key == "ok" then
    done[sel] = not done[sel]
    ship.save({ done = done, sel = sel })
  end
end

function ship.render(ui)
  local count = 0
  for i = 1, #ITEMS do
    if done[i] then count = count + 1 end
  end
  ui.status(count .. " of " .. #ITEMS .. " done")
  ui.heading("To do")
  for i, label in ipairs(ITEMS) do
    ui.item(label, { selected = i == sel, value = done[i] and "done" or "" })
  end
  ui.footer("Up/down move   OK tick")
end

function ship.dock()
  ship.save({ done = done, sel = sel })
end
