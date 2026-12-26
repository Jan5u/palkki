#pragma once

#include <hyprland/src/desktop/DesktopTypes.hpp>

// Remembers where each app's floating window was when it closed, and puts the next window
// of that app back there. Keyed by app id (class), kept in
// $XDG_STATE_HOME/palkki/window-positions (~/.local/state by default).
namespace WindowMemory {
void load();
void onClose(PHLWINDOW window);
// Whether it placed the window; otherwise it stays where Hyprland put it.
bool onOpen(PHLWINDOW window);
} // namespace WindowMemory
