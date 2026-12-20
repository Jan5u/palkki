#pragma once

// Makes the cursor stop at a border between two monitors. A slow movement stops at the edge;
// one faster than plugin:palkki:edge_barrier_speed (px/s) goes through.
namespace EdgeBarrier {
bool init(); // false if Hyprland's motion handler couldn't be hooked
} // namespace EdgeBarrier
