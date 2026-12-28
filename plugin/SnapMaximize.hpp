#pragma once

#include <hyprland/src/desktop/DesktopTypes.hpp>

// Dropping a window that's being moved (from its title bar or with the move mouse bind) with
// the cursor at a monitor's edge snaps it: top maximizes, left and right fill that half of
// the monitor under the cursor. hl.plugin.palkki.snap("left" | "right" | "maximize" | "restore")
// does the same to the focused window, for key binds, and undoes it.
namespace SnapMaximize {
enum class eSnap { NONE, MAXIMIZE, LEFT, RIGHT };

void init();
// monitor: where to snap; the window's own monitor if null. dropped: at the end of a drag
void snap(PHLWINDOW window, eSnap where, PHLMONITOR monitor = nullptr, bool dropped = false);
// A maximized or snapped window goes back to the box it had before; any other is minimized.
void restore(PHLWINDOW window);
} // namespace SnapMaximize
