-- @ship   Hello
-- @icon   hello
-- @api    1
-- @version 1.0.0
-- The smallest useful ship: a heading, some text and today's date. Only ship.render is required.

function ship.render(ui)
  local d = ship.date()
  ui.heading("Hello")
  ui.para("This page was drawn by a Lua ship.")
  ui.divider()
  ui.note(string.format("%04d-%02d-%02d  %02d:%02d", d.year, d.month, d.day, d.hour, d.min))
  ui.footer("Back leave")
end
