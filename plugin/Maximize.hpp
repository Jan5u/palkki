#pragma once

#include <hyprland/src/desktop/DesktopTypes.hpp>

// Maximize for floating windows, kept by the plugin instead of Hyprland. Hyprland allows one
// maximized window per workspace: maximizing a second one restores the first. Here a
// maximized window is an ordinary floating window that fills its monitor's work area, so any
// number of them can stay maximized, stacked like any other windows.
//
// Every request goes through here: the title bar, snapping, key binds (Hyprland's maximize
// dispatcher is hooked) and apps' own maximize buttons. Fullscreen stays Hyprland's.
namespace Maximize {
bool init();

bool isMaximized(PHLWINDOW window);
void maximize(PHLWINDOW window);
// back to the box it had before maximizing
void restore(PHLWINDOW window);
void toggle(PHLWINDOW window);
// no longer maximized, but left where and as big as it is (it's about to be placed elsewhere)
void forget(PHLWINDOW window);

void onWindowOpenLate(PHLWINDOW window);
void onWindowClose(PHLWINDOW window);
} // namespace Maximize
