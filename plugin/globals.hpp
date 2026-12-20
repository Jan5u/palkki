#pragma once

#include <hyprland/src/config/values/types/BoolValue.hpp>
#include <hyprland/src/config/values/types/ColorValue.hpp>
#include <hyprland/src/config/values/types/IntValue.hpp>
#include <hyprland/src/config/values/types/StringValue.hpp>
#include <hyprland/src/plugins/PluginAPI.hpp>

#include <vector>

inline HANDLE PHANDLE = nullptr;

class CTitleBar;

// Options live under plugin:palkki, set from Lua with
// hl.config({ plugin = { palkki = { height = 28, ... } } }).
struct SGlobalState {
    std::vector<WP<CTitleBar>> bars;

    struct {
        SP<Config::Values::CBoolValue> enabled;
        SP<Config::Values::CIntValue> height;
        SP<Config::Values::CIntValue> textSize;
        SP<Config::Values::CIntValue> padding;
        SP<Config::Values::CIntValue> buttonSize;
        SP<Config::Values::CStringValue> font;
        SP<Config::Values::CColorValue> barColor, barColorInactive;
        SP<Config::Values::CColorValue> textColor, textColorInactive;
        SP<Config::Values::CColorValue> closeColor, maximizeColor, minimizeColor;
        SP<Config::Values::CBoolValue> rememberPositions;
        SP<Config::Values::CBoolValue> snapMaximize;
        SP<Config::Values::CBoolValue> minimizeAnimation;
        SP<Config::Values::CIntValue> minimizeDuration;
        SP<Config::Values::CIntValue> unminimizeDuration;
        SP<Config::Values::CIntValue> edgeBarrierSpeed;
    } config;
};

inline UP<SGlobalState> g_state;
