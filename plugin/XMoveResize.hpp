#pragma once

// X11 apps that draw their own title bar and edges (Steam) move and resize themselves by
// sending the window manager _NET_WM_MOVERESIZE. Hyprland 0.57 advertises it but ignores
// the message, so such a window can't be dragged or resized once its title bar is hidden.
// This hooks Hyprland's X11 client message handler and starts the same move or resize
// Hyprland does for a Wayland app's xdg_toplevel move/resize request.
namespace XMoveResize {
// false if the hook couldn't be installed
bool init();
} // namespace XMoveResize
