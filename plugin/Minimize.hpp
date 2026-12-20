#pragma once

#include <hyprland/src/desktop/DesktopTypes.hpp>

// Hyprland has no minimize: it ignores an app's own minimize button and only passes a
// taskbar's minimize request on as an event. This hides a minimized window on the special
// workspace "minimized" and brings it back to the workspace it left when a taskbar (palkki)
// unminimizes it.
namespace Minimize {
void init();
void onWindowOpen(PHLWINDOW window); // starts listening for the app's own minimize requests
void minimize(PHLWINDOW window);
void restore(PHLWINDOW window);
} // namespace Minimize
