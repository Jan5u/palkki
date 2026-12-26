// palkki-titlebars: a Hyprland plugin that gives a title bar to every window that asked the
// compositor to decorate it, and none to windows that draw their own.

#include <hyprland/src/desktop/state/WindowState.hpp>
#include <hyprland/src/desktop/view/window/Window.hpp>
#include <hyprland/src/desktop/view/window/WindowPresentation.hpp>
#include <hyprland/src/event/EventBus.hpp>
#include <hyprland/src/render/Renderer.hpp>
#include <hyprland/src/state/MonitorState.hpp>

#include <algorithm>

#include "BorderResize.hpp"
#include "ContextMenu.hpp"
#include "EdgeBarrier.hpp"
#include "FullscreenFocus.hpp"
#include "HiddenBars.hpp"
#include "KeepClear.hpp"
#include "Maximize.hpp"
#include "Minimize.hpp"
#include "PalkkiConfig.hpp"
#include "SnapMaximize.hpp"
#include "TitleBar.hpp"
#include "WindowMemory.hpp"
#include "XMoveResize.hpp"
#include "globals.hpp"

using namespace Config::Values;

// Do NOT change this function.
APICALL EXPORT std::string PLUGIN_API_VERSION() { return HYPRLAND_API_VERSION; }

static CTitleBar *barFor(PHLWINDOW window) {
    for (const auto &bar : g_state->bars) {
        if (bar && bar->owner() == window)
            return bar.get();
    }
    return nullptr;
}

static void onWindowOpen(PHLWINDOW window) {
    if (barFor(window))
        return;

    auto bar = makeShared<CTitleBar>(window);
    bar->m_self = bar;
    g_state->bars.emplace_back(bar);
    HyprlandAPI::addWindowDecoration(PHANDLE, window, std::move(bar));
}

static void damageAllBars() {
    CTitleBar::forEach([](CTitleBar &bar) { bar.damageEntire(); });
}

// A feature that couldn't start: the plugin goes on without it.
static void warn(const std::string &message) {
    HyprlandAPI::addNotification(PHANDLE, "[palkki-titlebars] " + message,
                                 CHyprColor{1.0, 0.6, 0.2, 1.0}, 8000);
}

template <typename T, typename... Args> static SP<T> addOption(Args &&...args) {
    auto value = makeShared<T>(std::forward<Args>(args)...);
    HyprlandAPI::addConfigValueV2(PHANDLE, value);
    return value;
}

APICALL EXPORT PLUGIN_DESCRIPTION_INFO PLUGIN_INIT(HANDLE handle) {
    PHANDLE = handle;

    if (std::string{__hyprland_api_get_hash()} != std::string{__hyprland_api_get_client_hash()}) {
        HyprlandAPI::addNotification(
            PHANDLE,
            "[palkki-titlebars] built for a different Hyprland, rebuild it: ninja -C build",
            CHyprColor{1.0, 0.2, 0.2, 1.0}, 8000);
        throw std::runtime_error("[palkki-titlebars] version mismatch");
    }

    g_state = makeUnique<SGlobalState>();

    // colours default to palkki's own palette: black bars like palkki's, Catppuccin Mocha text
    // and buttons
    auto &cfg = g_state->config;
    cfg.enabled = addOption<CBoolValue>("plugin:palkki:enabled", "Whether title bars are drawn", true);
    cfg.height = addOption<CIntValue>("plugin:palkki:height", "Title bar height", 28);
    cfg.textSize = addOption<CIntValue>("plugin:palkki:text_size", "Title font size", 11);
    cfg.padding = addOption<CIntValue>("plugin:palkki:padding",
                                    "Space at the bar's ends and between buttons", 10);
    cfg.buttonSize = addOption<CIntValue>("plugin:palkki:button_size", "Diameter of the buttons", 12);
    cfg.font = addOption<CStringValue>("plugin:palkki:font", "Title font", "sans-serif");
    cfg.barColor =
        addOption<CColorValue>("plugin:palkki:bar_color", "Bar of the focused window", 0xff000000);
    cfg.barColorInactive =
        addOption<CColorValue>("plugin:palkki:bar_color_inactive", "Bar of other windows", 0xff141414);
    cfg.textColor =
        addOption<CColorValue>("plugin:palkki:text_color", "Title of the focused window", 0xffcdd6f4);
    cfg.textColorInactive = addOption<CColorValue>("plugin:palkki:text_color_inactive",
                                                "Title and buttons of other windows", 0xff7f849c);
    cfg.closeColor = addOption<CColorValue>("plugin:palkki:close_color", "Close button", 0xfff38ba8);
    cfg.maximizeColor =
        addOption<CColorValue>("plugin:palkki:maximize_color", "Maximize button", 0xfff9e2af);
    cfg.minimizeColor =
        addOption<CColorValue>("plugin:palkki:minimize_color", "Minimize button", 0xffa6e3a1);
    cfg.rememberPositions =
        addOption<CBoolValue>("plugin:palkki:remember_positions",
                           "Reopen floating windows where that app's last window closed", true);

    cfg.snapMaximize = addOption<CBoolValue>(
        "plugin:palkki:snap_maximize",
        "Snap a window dropped at a monitor edge: top maximizes, sides fill that half", true);
    SnapMaximize::init();
    cfg.minimizeAnimation = addOption<CBoolValue>(
        "plugin:palkki:minimize_animation",
        "Minimized windows drop down toward the bar and rise back from it; off, they vanish and return at once", true);
    cfg.minimizeDuration = addOption<CIntValue>(
        "plugin:palkki:minimize_duration", "How long the minimize drop takes, in ms", 250);
    cfg.unminimizeDuration = addOption<CIntValue>(
        "plugin:palkki:unminimize_duration", "How long a restored window's rise takes, in ms", 250);
    Minimize::init();
    FullscreenFocus::init();

    cfg.edgeBarrierSpeed = addOption<CIntValue>(
        "plugin:palkki:edge_barrier_speed",
        "Speed (px/s) at which a dragged window goes through a border between monitors; 0 turns it off", 1500);
    if (!EdgeBarrier::init())
        warn("couldn't hook mouse motion: the monitor border barrier is off");
    if (!Maximize::init())
        warn("couldn't hook maximize: only one window per workspace stays maximized");
    if (!XMoveResize::init())
        warn("couldn't hook X11 move/resize requests: X11 apps without a title bar can't be "
             "dragged");
    if (!BorderResize::init())
        warn("couldn't hook resize on border: sides resize diagonally");

    WindowMemory::load();
    KeepClear::init();
    HiddenBars::load();
    ContextMenu::init(); // before any bar: see its comment
    static auto closeListener =
        Event::bus()->m_events.window.close.listen([](PHLWINDOW w) {
        // Hyprland redraws all of a closing window's monitor (its fade-out damages that one),
        // but on another monitor the window showed on, only its bounding box, which leaves
        // out the shadow: the shadow stayed there until something else redrew that spot.
        // Each decoration damages its own area, shadow included, while the window is still
        // mapped and counts as shown on those monitors.
        for (const auto &deco : w->presentation().decorations())
            deco->damageEntire();
        WindowMemory::onClose(w);
        KeepClear::onWindowClose(w);
        Maximize::onWindowClose(w);
    });
    // openLate: after Hyprland has placed the window, so this placement wins
    static auto openEarlyListener = Event::bus()->m_events.window.openEarly.listen(
        [](PHLWINDOW w) { KeepClear::onWindowOpenEarly(w); });
    static auto openLateListener =
        Event::bus()->m_events.window.openLate.listen([](PHLWINDOW w) {
        // a remembered place is the user's own choice, even hanging off the screen
        if (!WindowMemory::onOpen(w))
            KeepClear::fitOnOpen(w);
        KeepClear::onWindowOpen(w);
        Maximize::onWindowOpenLate(w);
    });

    static auto openListener = Event::bus()->m_events.window.open.listen([](PHLWINDOW w) {
        onWindowOpen(w);
        Minimize::onWindowOpen(w);
    });
    static auto rulesListener = Event::bus()->m_events.window.updateRules.listen([](PHLWINDOW w) {
        if (auto bar = barFor(w))
            bar->refreshVisibility();
    });
    static auto titleListener = Event::bus()->m_events.window.title.listen([](PHLWINDOW w) {
        if (auto bar = barFor(w))
            bar->damageEntire();
    });
    // focus changes recolour two bars: the one gaining focus and the one losing it
    static auto activeListener = Event::bus()->m_events.window.active.listen(
        [](PHLWINDOW, Desktop::eFocusReason) { damageAllBars(); });
    static auto reloadListener = Event::bus()->m_events.config.reloaded.listen([] {
        HiddenBars::load(); // picks up lines removed from the file by hand
        CTitleBar::forEach([](CTitleBar &bar) { bar.onConfigReloaded(); });
    });

    // title bar colours from palkki's config file, which override the ones above
    PalkkiConfig::init(damageAllBars);

    // windows that were open before the plugin loaded
    for (const auto &window : Desktop::windowState()->windows()) {
        if (!window->isHidden() && validMapped(window))
            onWindowOpen(window);
    }

    HyprlandAPI::reloadConfig();

    return {"palkki-titlebars", "Title bars for windows that don't draw their own", "palkki",
            "0.1.0"};
}

APICALL EXPORT void PLUGIN_EXIT() {
    ContextMenu::finish();
    PalkkiConfig::finish();

    for (auto &monitor : State::monitorState()->monitors())
        monitor->m_scheduledRecalc = true;

    g_pHyprRenderer->context().m_pass.removeAllOfType("CTitleBarPassElement");
}
