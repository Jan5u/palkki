#include "KeepClear.hpp"

#include <hyprland/src/config/ConfigValue.hpp>
#include <hyprland/src/desktop/view/window/Window.hpp>
#include <hyprland/src/event/EventBus.hpp>
#include <hyprland/src/managers/eventLoop/EventLoopManager.hpp>
#include <hyprland/src/xwayland/XWM.hpp>
#include <hyprland/src/xwayland/XWayland.hpp>
#include <hyprland/src/layout/LayoutManager.hpp>
#include <hyprland/src/layout/supplementary/DragController.hpp>
#include <hyprland/src/layout/target/Target.hpp>
#include <hyprland/src/managers/fullscreen/FullscreenController.hpp>
#include <hyprland/src/output/Monitor.hpp>
#include <hyprland/src/render/Renderer.hpp>
#include <hyprland/src/state/MonitorState.hpp>

#include <algorithm>
#include <vector>

#include "DecorationMode.hpp"
#include "Maximize.hpp"
#include "Util.hpp"
#include "globals.hpp"

struct SWatched {
    PHLWINDOWREF window;
    CHyprSignalListener configureListener; // a managed window asking to move
    CHyprSignalListener geometryListener;  // an override-redirect one that moved itself
    // corrections in the current second: an app that puts its window straight back after
    // each one would otherwise keep both sides at it forever
    Time::steady_tp windowStart = Time::steadyNow();
    int corrections = 0;

};
constexpr int MAX_CORRECTIONS_PER_SECOND = 120; // a toast sliding in moves every frame
static std::vector<SWatched> s_watched;

// The monitor the box is mostly on; one below or beside the screen (a toast sliding in
// from under it) goes to the monitor whose columns hold its middle.
static PHLMONITOR monitorFor(const CBox &box) {
    PHLMONITOR best;
    double bestArea = 0;
    for (const auto &monitor : State::monitorState()->monitors()) {
        const auto overlap = box.intersection(CBox{monitor->m_position, monitor->m_size});
        if (overlap.w * overlap.h > bestArea) {
            bestArea = overlap.w * overlap.h;
            best = monitor;
        }
    }
    if (best)
        return best;
    const double middle = box.x + box.w / 2.0;
    for (const auto &monitor : State::monitorState()->monitors()) {
        if (middle >= monitor->m_position.x && middle < monitor->m_position.x + monitor->m_size.x)
            return monitor;
    }
    return nullptr;
}

static SWatched *watchedFor(PHLWINDOW window) {
    for (auto &watched : s_watched) {
        if (watched.window.lock() == window)
            return &watched;
    }
    return nullptr;
}

static bool allowCorrection(SWatched &watched) {
    const auto now = Time::steadyNow();
    if (now - watched.windowStart > std::chrono::seconds(1)) {
        watched.windowStart = now;
        watched.corrections = 0;
    }
    return ++watched.corrections <= MAX_CORRECTIONS_PER_SECOND;
}


// An override-redirect window (Steam's toasts) places itself; Hyprland only follows the X
// window. Steam slides a toast up from where it starts: just under the bar's top edge when
// it knows where the bar is (_NET_WORKAREA when it started), so the toast rolls out from
// behind palkki by itself and needs nothing; or from below the screen when it doesn't,
// so it would rest on the screen's edge, behind palkki. Only a window that starts below
// the screen is shifted, for its whole life, by the bar's height: still rolling out from
// under palkki, resting on top of it.
struct SSelfPlaced {
    PHLWINDOWREF window;
    CBox start;       // where the app put it, before Hyprland placed it
    double shift = 0; // added to its y wherever it goes
};
static std::vector<SSelfPlaced> s_selfPlaced;

static SSelfPlaced *selfPlacedFor(PHLWINDOW window) {
    for (auto &entry : s_selfPlaced) {
        if (entry.window.lock() == window)
            return &entry;
    }
    return nullptr;
}

// Only where Hyprland shows it changes: the X window stays where the app put it. Moving
// the X window made the toast stutter, shown at the app's position and then at the
// corrected one on every frame of its slide. Input follows what Hyprland shows.
static void showAt(PHLWINDOW window, const CBox &box) {
    if (box == window->layoutTarget()->position())
        return;
    g_pHyprRenderer->damageWindow(window);
    window->layoutTarget()->setPositionGlobal(box, Layout::TARGET_UPDATE_NO_CLIENT_CONFIGURE);
    window->layoutTarget()->warpPositionSize();
    g_pHyprRenderer->damageWindow(window);
}

static void onSelfPlacedMoved(PHLWINDOW window, const CBox &box) {
    const auto entry = selfPlacedFor(window);
    if (!entry || entry->shift == 0 || !validMapped(window) || !window->isFloating())
        return;
    showAt(window, box.copy().translate({0.0, entry->shift}));
}

static void keepClear(PHLWINDOW window) {
    if (!validMapped(window) || !window->backend().isX11() || !window->isFloating() ||
        Fullscreen::controller()->isFullscreen(window) || Maximize::isMaximized(window))
        return;
    if (const auto target = g_layoutManager->dragController()->target();
        target && target->window() == window)
        return;

    const auto watched = watchedFor(window);
    const CBox box = window->layoutTarget()->position();
    const auto monitor = monitorFor(box);
    if (!watched || !monitor || box.w < 1 || box.h < 1 ||
        window->backend().traits().overrideRedirect)
        return;

    // only a window that fits there; a bigger one would just be pushed somewhere else
    const auto free = monitor->logicalBoxMinusReserved();
    if (box.w > free.w || box.h > free.h)
        return;

    const CBox clamped = Util::clampInto(box, free);
    if (clamped.x == box.x && clamped.y == box.y)
        return;
    if (!allowCorrection(*watched))
        return;

    // as Hyprland applies an X11 configure request, with the corrected box
    window->layoutTarget()->setPositionGlobal(clamped);
    window->layoutTarget()->warpPositionSize();
    window->backend().configure(clamped, monitor);
}

// EWMH has one work area for the whole X screen, so with several monitors it's the box
// around all their free areas: exact for a bar along an edge they share (palkki's along
// the bottom of the tallest monitor); the others' bars aren't covered by it.
static void publishWorkArea() {
    static const auto FORCEZEROSCALING = CConfigValue<Config::INTEGER>("xwayland:force_zero_scaling");

    const auto &monitors = State::monitorState()->monitors();
    // Hyprland publishes it itself for a single monitor
    if (monitors.size() < 2 || !g_pXWayland || !g_pXWayland->m_wm)
        return;

    std::optional<CBox> area;
    for (const auto &monitor : monitors) {
        if (monitor->m_xwaylandPosition == Vector2D{-1, -1})
            return; // not laid out for X yet
        CBox free = monitor->logicalBoxMinusReserved().translate(-monitor->m_position);
        if (*FORCEZEROSCALING)
            free.scale(monitor->m_scale);
        free.translate(monitor->m_xwaylandPosition);

        if (!area) {
            area = free;
            continue;
        }
        const double x1 = std::min(area->x, free.x), y1 = std::min(area->y, free.y);
        const double x2 = std::max(area->x + area->w, free.x + free.w);
        const double y2 = std::max(area->y + area->h, free.y + free.h);
        area = CBox{x1, y1, x2 - x1, y2 - y1};
    }
    if (!area || area->w < 1 || area->h < 1)
        return;

    g_pXWayland->m_wm->updateWorkArea(std::round(area->x), std::round(area->y),
                                      std::round(area->w), std::round(area->h));
}

// After Hyprland's own pass: on a monitor change it deletes the property for more than
// one monitor once its listeners have run.
static void publishSoon() { g_pEventLoopManager->doLater(publishWorkArea); }

void KeepClear::init() {
    static auto layoutListener =
        Event::bus()->m_events.monitor.layoutChanged.listen([] { publishSoon(); });
    // a bar appearing or going changes the free areas
    static auto layerOpenListener =
        Event::bus()->m_events.layer.opened.listen([](PHLLS) { publishSoon(); });
    static auto layerCloseListener =
        Event::bus()->m_events.layer.closed.listen([](PHLLS) { publishSoon(); });
    publishSoon();
}

void KeepClear::onWindowOpenEarly(PHLWINDOW window) {
    if (!window || !window->backend().isX11() || !window->backend().traits().overrideRedirect)
        return;

    // before Hyprland places it: still where the app put it
    const CBox start =
        window->backend().clientToLogical(window->backend().geometry().box, window->m_monitor.lock());
    SSelfPlaced entry = {.window = window, .start = start};
    if (const auto monitor = monitorFor(start)) {
        const auto free = monitor->logicalBoxMinusReserved();
        const CBox area = {monitor->m_position, monitor->m_size};
        const double bottomBar = area.y + area.h - (free.y + free.h);
        const double topBar = free.y - area.y;
        if (bottomBar > 0 && start.y >= area.y + area.h - 1)
            entry.shift = -bottomBar; // below the screen
        else if (topBar > 0 && start.y + start.h <= area.y + 1)
            entry.shift = topBar; // above it, for a bar along the top
    }
    std::erase_if(s_selfPlaced, [](const SSelfPlaced &e) { return e.window.expired(); });
    s_selfPlaced.push_back(entry);
}

void KeepClear::onWindowOpen(PHLWINDOW window) {
    if (!window || !window->backend().isX11())
        return;

    // XWayland starts with the first X11 app, after the events above
    publishSoon();

    std::erase_if(s_watched, [](const SWatched &w) { return w.window.expired(); });
    // Hyprland's own listener was added with the window, so this one runs after it has
    // moved the window where the app asked
    const auto check = [ref = PHLWINDOWREF{window}](const CBox &) {
        if (const auto w = ref.lock())
            keepClear(w);
    };
    s_watched.push_back({.window = window,
                         .configureListener =
                             window->backend().m_events.configureRequest.listen(check),
                         // the box the X window moved to, as Hyprland just applied it
                         .geometryListener = window->backend().m_events.geometryChanged.listen(
                             [ref = PHLWINDOWREF{window}](const CBox &box) {
                                 if (const auto w = ref.lock())
                                     onSelfPlacedMoved(w, box);
                             })});
    keepClear(window);

    // Hyprland pulls a window that maps past the screen's bottom edge onto the screen, X
    // window and all: a toast about to roll in from below showed at its resting place
    // first. Put it back where the app put it, once.
    const auto entry = selfPlacedFor(window);
    if (entry && window->isFloating()) {
        const auto monitor = monitorFor(entry->start);
        if (monitor && entry->start.y + entry->start.h > monitor->m_position.y + monitor->m_size.y &&
            entry->start != window->layoutTarget()->position()) {
            window->backend().configure(entry->start, monitor, true);
            showAt(window, entry->start.copy().translate({0.0, entry->shift}));
        }
    }
}

// Hyprland centres a new floating window in the free area at the size the app picked. Blender's
// first window is as big as the screen, so its top ended up above the screen, and its title
// bar, which goes around the window's box, further still: nothing left to drag it by.
void KeepClear::fitOnOpen(PHLWINDOW window) {
    if (!validMapped(window) || !window->isFloating() ||
        Fullscreen::controller()->isFullscreen(window) || Maximize::isMaximized(window))
        return;
    // an X11 window without decorations that covers the screen means to (a borderless game),
    // and an override-redirect one places itself
    if (window->backend().isX11() &&
        (window->backend().traits().overrideRedirect || !wantsServerDecorations(window)))
        return;
    const auto monitor = window->m_monitor.lock();
    if (!monitor)
        return;

    // the window's box is its content; the title bar and border go around it
    const auto reserved = window->getFullWindowReservedArea();
    const CBox free = monitor->logicalBoxMinusReserved();
    const CBox area = {free.pos() + reserved.topLeft,
                       free.size() - (reserved.topLeft + reserved.bottomRight)};
    const CBox box = window->layoutTarget()->position();
    if (area.w < 1 || area.h < 1 || box.w < 1 || box.h < 1)
        return;
    // one that fits stays where it is, unless its title bar is cut off at the top
    if (box.w <= area.w && box.h <= area.h && box.y >= area.y)
        return;

    CBox fitted = box;
    fitted.w = std::min(box.w, area.w);
    fitted.h = std::min(box.h, area.h);
    window->layoutTarget()->setPositionGlobal(Util::clampInto(fitted, area).round());
}

void KeepClear::onWindowClose(PHLWINDOW window) {
    std::erase_if(s_watched, [&](const SWatched &w) {
        return w.window.expired() || w.window.lock() == window;
    });
    std::erase_if(s_selfPlaced, [&](const SSelfPlaced &e) {
        return e.window.expired() || e.window.lock() == window;
    });
}
