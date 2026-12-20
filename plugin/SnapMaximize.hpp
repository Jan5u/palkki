#pragma once

#include <hyprland/src/desktop/DesktopTypes.hpp>

// Dropping a window that's being moved (from its title bar or with the move mouse bind) with
// the cursor at a monitor's edge snaps it: top maximizes, left and right fill that half of
// the monitor under the cursor. hl.plugin.palkki.snap("left" | "right" | "maximize") does the
// same to the focused window, for key binds.
namespace SnapMaximize {
enum class eSnap { NONE, MAXIMIZE, LEFT, RIGHT };

void init();
// monitor: where to snap; the window's own monitor if null
void snap(PHLWINDOW window, eSnap where, PHLMONITOR monitor = nullptr);
} // namespace SnapMaximize
