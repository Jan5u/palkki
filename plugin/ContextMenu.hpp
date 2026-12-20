#pragma once

#include <hyprland/src/desktop/DesktopTypes.hpp>

#include <functional>
#include <string>
#include <vector>

// A small menu the compositor draws itself, above every window, styled like palkki's own
// menus. One is open at a time. A click on a row runs it; a click anywhere else, Escape or
// the window closing dismisses it.
namespace ContextMenu {
struct SItem {
    std::string label;
    std::function<void()> action;
};

// Registers its input and render listeners. Call before any title bar exists: its mouse
// listener has to run before theirs, so a click on the menu never reaches a bar under it.
void init();
void finish();

// Opens the menu at the cursor, for window.
void open(PHLWINDOW window, std::vector<SItem> items);
void close();
} // namespace ContextMenu
