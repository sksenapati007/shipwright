// The screen that runs a ship (plan 2.4, 3.1, Phase 4 task 4B). Home (4F) calls set_ship(path) and pushes `screen`.
//  enter()  opens the ship (first entry only), launches it.
//  key()    Back: ship.dock() then pop. Prev/Next arrive as "up"/"down"; Left/Right/Ok as themselves.
//  tick()   runs ship.later() functions once the frame is on the panel, and ship.pulse() on its interval.
//  draw()   ship.render(ui) into a display list, drawn with ui::render, then the chrome: top bar (@ship title, battery,
//           clock), hint bar (ui.hints slots Back/Ok/Left/Right, or a plain ui.footer line), ui.status as the status line.
//           A ship error draws the error screen instead (message with chunk name and line); Back or Ok leaves.
// Portable: apps/shell services and hal/* only.
#pragma once
#include "lua/api.h"
#include "ui/screen.h"

namespace lua::ship_screen {

extern const ui::Screen screen;

// The ship the next enter() opens (card path such as "/ships/snake.lua").
void set_ship(const char* path);
// Dock if needed, close the VM, free the display list (tests, shell reset).
void reset();
// Sleep is an exit: dock a live, unfailed ship and close the VM (the screen stays on the stack; Home is the resume target).
void dock_for_sleep();
bool active();
// ship.refresh hint for the paint that follows; the shell reads it when choosing the waveform. Resets to None.
api::Refresh take_refresh();

}  // namespace lua::ship_screen
