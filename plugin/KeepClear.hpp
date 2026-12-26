#pragma once

#include <hyprland/src/desktop/DesktopTypes.hpp>

// X11 apps place their own popups, and with more than one monitor Hyprland gives them no
// _NET_WORKAREA, so they don't know where the bars are: Steam's notification toasts slide
// in at the bottom of the screen, under palkki. Hyprland follows a floating X11 window's
// own moves (requests from managed windows, X moves of override-redirect ones such as
// Steam's toasts); after each one this pulls the window back inside its monitor's free
// area (the monitor minus what bars reserve). Drags by the user aren't touched.
//
// It also fits a new window that opens too big for that area, X11 or Wayland (fitOnOpen).
namespace KeepClear {
// Also publishes _NET_WORKAREA for X11 apps when Hyprland doesn't (more than one monitor):
// the bounding box of every monitor's free area, so apps that place their own popups
// (Steam's toasts, Chromium-based apps) keep them clear of the bars.
void init();
// before Hyprland places the window, to see where the app put it
void onWindowOpenEarly(PHLWINDOW window);
void onWindowOpen(PHLWINDOW window);
// Shrinks a new floating window that's bigger than its monitor's free area, title bar and
// border included, and moves it inside, so its title bar can be reached.
void fitOnOpen(PHLWINDOW window);
void onWindowClose(PHLWINDOW window);
} // namespace KeepClear
