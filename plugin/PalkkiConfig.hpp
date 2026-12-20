#pragma once

#include <hyprland/src/helpers/Color.hpp>

#include <functional>
#include <optional>

// Title bar colours set in palkki's own config file ($XDG_CONFIG_HOME/palkki/config, default
// ~/.config/palkki/config), the file the bar reads, so one file colours both. Each one set
// there overrides the matching plugin:palkki option; the file is watched and reread when saved.
// Files it `include`s are read in place and watched too, and with `matugen = on` the matugen
// colour file `colors` beside it, read before the config itself.
namespace PalkkiConfig {
    struct SColors {
        std::optional<CHyprColor> bar, barInactive;   // titlebar, titlebar_inactive
        std::optional<CHyprColor> text, textInactive; // titlebar_text, titlebar_text_inactive
        std::optional<CHyprColor> close, maximize, minimize; // titlebar_close, ...
        // the title bar's right-click menu, coloured like palkki's own menus
        std::optional<CHyprColor> menuBackground, menuHover; // background, button_active
        std::optional<CHyprColor> menuText, menuOutline;     // text, button
    };

    const SColors &colors();

    // How the right-click menu looks, from the bar's settings of the same names.
    struct SMenu {
        bool transparency = true; // menu_transparency: background's alpha, else opaque
        bool blur = true;         // blur: blur what is behind it when translucent
        int cornerRadius = 0;     // corner_radius, logical px
        int opacity = -1;         // menu_opacity, percent; -1: background's own alpha
    };

    const SMenu &menu();

    // Reads the file and starts watching its directory; onChange runs after every reread.
    void init(std::function<void()> onChange);
    void finish();
}
