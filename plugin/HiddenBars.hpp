#pragma once

#include <string>

// App ids whose windows never get a title bar, chosen from the bar's right-click menu
// ("Always hide for <app>"). Kept one per line in $XDG_STATE_HOME/palkki/hidden-titlebars
// (~/.local/state by default); delete a line and reload Hyprland to bring that app's bar back.
namespace HiddenBars {
void load();
bool contains(const std::string &appID);
void add(const std::string &appID);
} // namespace HiddenBars
