#include "Minimize.hpp"

#include <hyprland/src/config/shared/actions/ConfigActions.hpp>
#include <hyprland/src/config/shared/animation/AnimationTree.hpp>
#include <hyprland/src/desktop/state/FocusState.hpp>
#include <hyprland/src/desktop/state/WindowState.hpp>
#include <hyprland/src/desktop/view/window/Window.hpp>
#include <hyprland/src/desktop/view/window/WindowBackend.hpp>
#include <hyprland/src/desktop/view/window/WindowPresentation.hpp>
#include <hyprland/src/event/EventBus.hpp>
#include <hyprland/src/output/Monitor.hpp>
#include <hyprland/src/workspace/HLWorkspace.hpp>

#include <algorithm>
#include <vector>

#include "globals.hpp"

constexpr char MINIMIZED_WORKSPACE[] = "special:minimized";

struct SMinimized {
    PHLWINDOWREF window;
    PHLWORKSPACEREF from; // where it goes back to
    PHLWORKSPACEREF into; // the minimized workspace it was moved to
};

static std::vector<SMinimized> s_minimized;

// The minimize drop and restore rise's own animation settings, timed by minimize_duration and
// unminimize_duration instead of Hyprland's windowsMove, fadeOut and fadeIn. Animated variables
// only keep weak pointers: these live as long as the plugin.
using SAnimConfig = Hyprutils::Animation::SAnimationPropertyConfig;
static SP<SAnimConfig> animConfig(SP<SAnimConfig> &config, const char *bezier, int64_t ms) {
    if (!config) {
        config = makeShared<SAnimConfig>();
        config->overridden = true;
        config->internalEnabled = 1;
        config->internalBezier = bezier;
        config->pValues = config;
        config->pParentAnimation = config;
    }
    // speed is in tenths of a second
    config->internalSpeed = std::max<float>(1, ms) / 100.F;
    return config;
}
static SP<SAnimConfig> s_dropConfig, s_fadeConfig, s_riseConfig, s_fadeInConfig;

// puts Hyprland's own settings back once the plugin's minimize/restore animation is over
static void resetAnimConfigs(PHLWINDOW window) {
    using namespace Desktop::View;
    const auto &tree = Config::animationTree();
    window->presentation()
        .alpha(WINDOW_ALPHA_MOVE_TO_WORKSPACE)
        ->setConfig(tree->getAnimationPropertyConfig("fadeOut"));
    window->presentation()
        .alpha(WINDOW_ALPHA_MOVE_FROM_WORKSPACE)
        ->setConfig(tree->getAnimationPropertyConfig("fadeIn"));
    window->presentation().setAnimationsToMove();
}

// one listener per window, on its backend's state requests (where xdg set_minimized lands)
static std::vector<std::pair<PHLWINDOWREF, CHyprSignalListener>> s_stateListeners;

void Minimize::minimize(PHLWINDOW window) {
    if (!validMapped(window))
        return;
    if (std::ranges::any_of(s_minimized, [&](const auto &m) { return m.window == window; }))
        return;

    const PHLWORKSPACEREF from = window->m_workspace;
    const auto monitor = window->m_monitor.lock();
    const Vector2D oldPos = window->positionAnimation()->value();
    const Vector2D oldSize = window->sizeAnimation()->value();

    (void)Config::Actions::moveToWorkspace(MINIMIZED_WORKSPACE, true, window);
    s_minimized.push_back({window, from, window->m_workspace});

    if (!monitor || window->m_workspace == from)
        return;

    // Hyprland keeps drawing the window while it fades out, sliding it to where the hidden
    // workspace's layout puts it (off to the right). Off: end that fade at once, so the window
    // vanishes where it was (moveToWorkspace already damaged that area).
    if (!g_state->config.minimizeAnimation->value()) {
        window->presentation().alpha(Desktop::View::WINDOW_ALPHA_MOVE_TO_WORKSPACE)->warp();
        window->positionAnimation()->warp();
        window->sizeAnimation()->warp();
        return;
    }

    // On: drop it down toward the bar instead, then put it back where the layout wants it
    // once it's out of sight.
    const Vector2D layoutPos = window->positionAnimation()->goal();
    const Vector2D layoutSize = window->sizeAnimation()->goal();
    const Vector2D downPos = {oldPos.x, monitor->m_position.y + monitor->m_size.y};

    window->sizeAnimation()->setValueAndWarp(oldSize);
    window->positionAnimation()->setValueAndWarp(oldPos);
    window->positionAnimation()->setConfig(
        animConfig(s_dropConfig, "default", g_state->config.minimizeDuration->value()));
    *window->positionAnimation() = downPos;
    // the fade started this frame: a new config retimes it (the drop's end puts fadeOut back)
    window->presentation()
        .alpha(Desktop::View::WINDOW_ALPHA_MOVE_TO_WORKSPACE)
        ->setConfig(animConfig(s_fadeConfig, "linear", g_state->config.minimizeDuration->value()));
    window->positionAnimation()->setCallbackOnEnd(
        [ref = PHLWINDOWREF{window}, layoutPos, layoutSize, downPos](auto) {
            const auto w = ref.lock();
            if (!w)
                return;
            resetAnimConfigs(w);
            if (w->positionAnimation()->goal() != downPos)
                return;
            w->positionAnimation()->setValueAndWarp(layoutPos);
            w->sizeAnimation()->setValueAndWarp(layoutSize);
        });
}

// A taskbar unminimizes a window right before activating it. Activating a window on a
// workspace that isn't on screen would switch its monitor to that workspace, hiding everything
// else there; a taskbar click should only bring that one window up, as on Windows. So the
// window moves to the workspace its monitor is showing, and the activation finds it there.
static void bringToVisibleWorkspace(PHLWINDOW window) {
    if (!validMapped(window) || !window->m_workspace || window->m_workspace->visible())
        return;

    const auto monitor = window->m_monitor.lock();
    if (monitor && monitor->m_activeWorkspace)
        (void)Config::Actions::moveToWorkspace(monitor->m_activeWorkspace, true, window);
}

// Back on a shown workspace, Hyprland fades the window in where it goes (sliding it over from
// the hidden workspace's monitor if that's another one). Rise it from the bar instead, the
// reverse of minimize's drop; with minimize_animation off it's just there.
static void riseFromBar(PHLWINDOW window) {
    using namespace Desktop::View;
    auto &fadeIn = window->presentation().alpha(WINDOW_ALPHA_MOVE_FROM_WORKSPACE);
    const auto monitor = window->m_monitor.lock();
    if (!g_state->config.minimizeAnimation->value() || !monitor) {
        fadeIn->warp();
        window->positionAnimation()->warp();
        window->sizeAnimation()->warp();
        return;
    }

    const Vector2D target = window->positionAnimation()->goal();
    window->sizeAnimation()->warp();
    window->positionAnimation()->setValueAndWarp(
        {target.x, monitor->m_position.y + monitor->m_size.y});
    window->positionAnimation()->setConfig(
        animConfig(s_riseConfig, "default", g_state->config.unminimizeDuration->value()));
    *window->positionAnimation() = target;
    // the fade-in started this frame: a new config retimes it
    fadeIn->setConfig(
        animConfig(s_fadeInConfig, "linear", g_state->config.unminimizeDuration->value()));
    window->positionAnimation()->setCallbackOnEnd([ref = PHLWINDOWREF{window}](auto) {
        if (const auto w = ref.lock())
            resetAnimConfigs(w);
    });
}

void Minimize::restore(PHLWINDOW window) {
    const auto it =
        std::ranges::find_if(s_minimized, [&](const auto &m) { return m.window == window; });
    if (it == s_minimized.end()) {
        bringToVisibleWorkspace(window);
        return;
    }

    auto from = it->from.lock();
    const auto into = it->into.lock();
    s_minimized.erase(it);
    if (!validMapped(window))
        return;

    // only if it's still where minimize put it: moved out by hand, it stays where it was put
    if (into && window->m_workspace == into) {
        // still dropping out of sight: finish it, which puts it back where the layout wants it
        window->positionAnimation()->warp();
        // the workspace it left may be gone (emptied and destroyed); then the focused one
        if (!from || !from->m_monitor) {
            const auto monitor = Desktop::focusState()->monitor();
            from = monitor ? monitor->m_activeWorkspace : nullptr;
        }
        if (from) {
            (void)Config::Actions::moveToWorkspace(from, true, window);
            if (window->m_workspace == from)
                riseFromBar(window);
        }
    }

    // Focusing doesn't raise a floating window, and the taskbar's activate that follows does
    // nothing to a window that's already focused: without this it comes back under the others
    if (window->isFloating())
        Desktop::windowState()->raise(window);
    Desktop::focusState()->fullWindowFocus(window, Desktop::FOCUS_REASON_CLICK);
}

void Minimize::onWindowOpen(PHLWINDOW window) {
    std::erase_if(s_stateListeners, [](const auto &entry) { return !entry.first.lock(); });
    if (std::ranges::any_of(s_stateListeners, [&](const auto &e) { return e.first == window; }))
        return;

    // Hyprland reads fullscreen and maximize out of these requests and drops minimize
    auto listener = window->backend().m_events.stateRequest.listen(
        [ref = PHLWINDOWREF{window}](const Desktop::View::SBackendStateRequest &request) {
            if (request.minimized.value_or(false))
                Minimize::minimize(ref.lock());
        });
    s_stateListeners.emplace_back(window, std::move(listener));
}

void Minimize::init() {
    // a taskbar's set_minimized / unset_minimized (wlr-foreign-toplevel)
    static auto minimizeListener =
        Event::bus()->m_events.window.minimize.listen([](PHLWINDOW window, bool minimized) {
            if (minimized)
                Minimize::minimize(window);
            else
                Minimize::restore(window);
        });

    // An app asking to be activated (its tray icon, its tray menu's "Open"): Hyprland passes
    // that on only as "urgent", and with misc.focus_on_activate off it just marks the window
    static auto urgentListener = Event::bus()->m_events.window.urgent.listen([](PHLWINDOW window) {
        if (std::ranges::any_of(s_minimized, [&](const auto &m) { return m.window == window; }))
            Minimize::restore(window);
    });

    static auto closeListener = Event::bus()->m_events.window.close.listen([](PHLWINDOW window) {
        std::erase_if(s_minimized, [&](const auto &m) { return m.window == window || !m.window; });
    });

    for (const auto &window : Desktop::windowState()->windows()) {
        if (validMapped(window))
            Minimize::onWindowOpen(window);
    }
}
