#pragma once

#include <hyprland/src/desktop/DesktopTypes.hpp>
#include <hyprland/src/helpers/math/Math.hpp>

#include <filesystem>
#include <string>

class CFunctionHook;

// Small helpers shared by the plugin's modules.
namespace Util {
// Hooks the Hyprland function found by name whose demangled signature contains `demangled`
// (e.g. "CInputManager::onMouseMoved"). nullptr if it isn't there or couldn't be hooked.
CFunctionHook *hookByName(const std::string &name, const std::string &demangled,
                          void *destination);

// The monitor whose area holds point, or nullptr if none does.
PHLMONITOR monitorAt(const Vector2D &point);

// $XDG_STATE_HOME/palkki/<name> (~/.local/state by default), as the bar keeps its state.
// Empty if neither XDG_STATE_HOME (absolute) nor HOME is set.
std::filesystem::path stateFile(const std::string &name);

// box moved (not resized) as little as it takes to lie inside area, where it fits.
CBox clampInto(CBox box, const CBox &area);

// How far from a corner Hyprland's resize-on-border still picks that corner: rounding,
// border and 10 px, as CInputManager::setCursorIconOnBorder measures it.
double resizeCornerSize(PHLWINDOW window);
} // namespace Util
