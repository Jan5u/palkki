#pragma once

// Hyprland draws floating windows that are "allowed over fullscreen" on top of a maximized
// window, but routes clicks by stacking order, where a clicked maximized window is on top.
// The window drawn over it then takes no clicks. When a maximized or fullscreen window gets
// focus, this sends the other floating windows on its workspace behind it, so what is drawn
// on top is also what gets the clicks. Focusing one of them (taskbar, keyboard) brings it back
// and raises it above the maximized window, for clicks as well.
namespace FullscreenFocus {
void init();
} // namespace FullscreenFocus
