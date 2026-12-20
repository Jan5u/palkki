#pragma once

// Hyprland 0.57 starts a resize-on-border drag from the window corner nearest the cursor, so
// pulling a side also moves the top or bottom edge with it. This hooks the start of the drag
// and gives it the edge under the cursor, the one the hover cursor shows: a side resizes
// only that way, a corner both.
namespace BorderResize {
// false if the hook couldn't be installed
bool init();
} // namespace BorderResize
