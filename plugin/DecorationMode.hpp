#pragma once

#include <hyprland/src/desktop/DesktopTypes.hpp>

// True if the window left its decorations to the compositor: a Wayland window whose
// xdg-decoration mode is server side, or an X11 window that did not opt out of WM
// decorations. Windows that draw their own title bar (GTK, Firefox, Electron) return false.
bool wantsServerDecorations(PHLWINDOW window);
