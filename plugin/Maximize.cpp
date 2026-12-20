#include "Maximize.hpp"

#include <hyprland/src/workspace/AbstractWorkspace.hpp>
#include <hyprland/src/desktop/rule/windowRule/WindowRuleApplicator.hpp>
#include <hyprland/src/desktop/view/window/Window.hpp>
#include <hyprland/src/desktop/view/window/WindowBackend.hpp>
#include <hyprland/src/desktop/view/window/WindowPresentation.hpp>
#include <hyprland/src/event/EventBus.hpp>
#include <hyprland/src/layout/LayoutManager.hpp>
#include <hyprland/src/layout/algorithm/Algorithm.hpp>
#include <hyprland/src/layout/algorithm/FloatingAlgorithm.hpp>
#include <hyprland/src/layout/space/Space.hpp>
#include <hyprland/src/layout/supplementary/DragController.hpp>
#include <hyprland/src/layout/target/Target.hpp>
#include <hyprland/src/layout/target/WindowTarget.hpp>
#include <hyprland/src/managers/eventLoop/EventLoopManager.hpp>
#include <hyprland/src/managers/fullscreen/FullscreenController.hpp>
#include <hyprland/src/managers/fullscreen/handler/FullscreenHandler.hpp>
#include <hyprland/src/managers/input/InputManager.hpp>
#include <hyprland/src/plugins/HookSystem.hpp>
#include <hyprland/src/render/Renderer.hpp>

#include <algorithm>
#include <vector>

#include "Util.hpp"
#include "globals.hpp"

using Fullscreen::eFullscreenMode;
using Fullscreen::eFullscreenMutationContext;

struct SMaximized {
    PHLWINDOWREF window;
    CBox saved;     // the window's box before maximizing
    CBox savedArea; // the work area it was maximized in, to carry the box to another monitor
};
static std::vector<SMaximized> s_maximized;

static SMaximized *find(PHLWINDOW window) {
    for (auto &m : s_maximized) {
        if (m.window.lock() == window)
            return &m;
    }
    return nullptr;
}

static void erase(PHLWINDOW window) {
    std::erase_if(s_maximized, [&](const SMaximized &m) {
        const auto w = m.window.lock();
        return !w || w == window;
    });
}

// the box Hyprland's maximize uses: the floating work area of the window's workspace (the
// monitor minus bars), with no gaps
static CBox workArea(PHLWINDOW window) {
    const auto workspace = window->m_workspace;
    if (!workspace || !workspace->space())
        return {};
    return workspace->space()->workArea(true).copy().round();
}

// A floating window's box is its content; the title bar and border go around it, inside
// the work area.
static void fill(PHLWINDOW window) {
    const auto area = workArea(window);
    if (area.w < 1 || area.h < 1)
        return;
    const auto reserved = window->getFullWindowReservedArea();
    const CBox box = {area.pos() + reserved.topLeft,
                      area.size() - (reserved.topLeft + reserved.bottomRight)};
    if (window->layoutTarget()->position() != box)
        window->layoutTarget()->setPositionGlobal(box);
}

// Square corners and no shadow while maximized: a maximized window's shadow spills onto
// the next monitor. Set at setprop priority, above window rules, which re-applying rules
// would otherwise wipe. The title bar and border follow the rounding.
static void setSquare(PHLWINDOW window, bool square) {
    auto &rounding = window->m_ruleApplicator->rounding();
    auto &noShadow = window->m_ruleApplicator->noShadow();
    if (square) {
        rounding.set(0, Desktop::Types::PRIORITY_SET_PROP);
        noShadow.set(true, Desktop::Types::PRIORITY_SET_PROP);
    } else {
        rounding.unset(Desktop::Types::PRIORITY_SET_PROP);
        noShadow.unset(Desktop::Types::PRIORITY_SET_PROP);
    }
    g_pHyprRenderer->damageWindow(window, true);
    // damageWindow leaves out the shadow: each decoration damages its own area, so a
    // shadow already drawn (on another monitor too) is cleared
    for (const auto &deco : window->presentation().decorations())
        deco->damageEntire();
}

// What the window's fullscreen handler records as the app's own (client) mode. Hyprland
// passes an X11 app's "unmaximize" on only while it says maximized; nothing else reads it
// while Hyprland's own (internal) mode is none.
static void setClientMode(PHLWINDOW window, eFullscreenMode mode) {
    const auto workspace = window->m_workspace;
    const auto algorithm = workspace && workspace->space() ? workspace->space()->algorithm() : nullptr;
    if (!algorithm || !algorithm->floatingAlgo())
        return;
    // the algorithm owns its handler (a unique pointer): the weak one can't be locked
    if (const auto handler = algorithm->floatingAlgo()->getFSHandler(); handler)
        handler->setTargetFullscreenModeClient(window->windowTarget(), mode);
}

// ---------- hooks ----------

using SetFullscreenMode = void (*)(void *, PHLWINDOW, std::optional<eFullscreenMode>,
                                   std::optional<eFullscreenMode>, std::optional<bool>,
                                   eFullscreenMutationContext);
using UpdateDragWindow = bool (*)(void *);
static CFunctionHook *s_fullscreenHook = nullptr;
static CFunctionHook *s_dragHook = nullptr;

static void hyprlandSetMode(PHLWINDOW window, std::optional<eFullscreenMode> internal,
                            std::optional<eFullscreenMode> client = std::nullopt) {
    if (!s_fullscreenHook) // not hooked: the controller is Hyprland's own
        return Fullscreen::controller()->setFullscreenMode(window, internal, client);
    rc<SetFullscreenMode>(s_fullscreenHook->m_original)(Fullscreen::controller().get(), window,
                                                        internal, client, std::nullopt,
                                                        Fullscreen::FULLSCREEN_MUTATION_NORMAL);
}

// Hyprland's maximize requests for floating windows end up here instead.
// internal: Hyprland's own request (a key bind, a window rule), client: the app's.
static void hkSetFullscreenMode(void *thisptr, PHLWINDOW window,
                                std::optional<eFullscreenMode> internal,
                                std::optional<eFullscreenMode> client,
                                std::optional<bool> layoutAware,
                                eFullscreenMutationContext context) {
    const auto original = [&] {
        rc<SetFullscreenMode>(s_fullscreenHook->m_original)(thisptr, window, internal, client,
                                                            layoutAware, context);
    };
    const auto mode = internal ? internal : client;
    if (!window || !mode || context != Fullscreen::FULLSCREEN_MUTATION_NORMAL ||
        !validMapped(window) || !window->isFloating())
        return original();

    const bool fullscreen = Fullscreen::controller()->isFullscreen(window);

    if (*mode == Fullscreen::FSMODE_MAXIMIZED) {
        // Hyprland's maximize dispatcher and a Wayland app's maximize button both ask to
        // maximize a window that's already maximized here (neither knows): they toggle. An X11
        // app says which it wants.
        if (Maximize::isMaximized(window) && !fullscreen) {
            if (!internal && window->backend().isX11())
                return;
            Maximize::restore(window);
            return;
        }
        Maximize::maximize(window);
        return;
    }

    if (*mode == Fullscreen::FSMODE_NONE) {
        if (fullscreen) {
            // leaving fullscreen: a window maximized before goes back to maximized
            original();
            if (Maximize::isMaximized(window)) {
                fill(window);
                setClientMode(window, Fullscreen::FSMODE_MAXIMIZED);
            }
            return;
        }
        if (Maximize::isMaximized(window))
            Maximize::restore(window);
        else
            original();
        return;
    }

    original(); // fullscreen
}

// Dragging a maximized window (by its title bar, its own header or a mouse bind) restores it
// under the cursor: as far across it, proportionally, and as far down it as where the
// maximized window was grabbed. Hyprland does the same with its own maximized windows.
// A resize just leaves it no longer maximized.
static bool hkUpdateDragWindow(void *thisptr) {
    const auto &drag = g_layoutManager->dragController();
    const auto target = drag->target();
    const auto window = target ? target->window() : nullptr;
    if (drag->dragThresholdReached() && window && Maximize::isMaximized(window)) {
        if (drag->mode() == MBIND_MOVE) {
            const auto *m = find(window);
            const auto old = target->position();
            const auto size = m->saved.size();
            const auto mouse = g_pInputManager->getMouseCoordsInternal();
            const double across = old.w > 0 ? std::clamp((mouse.x - old.x) / old.w, 0.0, 1.0) : 0.5;
            const auto reserved = window->getFullWindowReservedArea();
            // above the content is the title bar: grabbed there, the cursor stays on it
            const double down = std::clamp(mouse.y - old.y, -reserved.topLeft.y, size.y);
            Maximize::forget(window);
            target->setPositionGlobal({mouse.x - across * size.x, mouse.y - down, size.x, size.y});
        } else
            Maximize::forget(window);
    }
    return rc<UpdateDragWindow>(s_dragHook->m_original)(thisptr);
}

// ---------- the module ----------

bool Maximize::isMaximized(PHLWINDOW window) { return window && find(window); }

void Maximize::maximize(PHLWINDOW window) {
    if (!validMapped(window))
        return;
    if (!window->isFloating()) { // a tiled window: Hyprland's maximize (passed straight on)
        Fullscreen::controller()->setFullscreenMode(window, Fullscreen::FSMODE_MAXIMIZED);
        return;
    }
    if (isMaximized(window)) {
        fill(window);
        return;
    }
    if (Fullscreen::controller()->isFullscreen(window))
        hyprlandSetMode(window, Fullscreen::FSMODE_NONE, Fullscreen::FSMODE_NONE);

    const auto area = workArea(window);
    if (area.w < 1 || area.h < 1)
        return;
    s_maximized.push_back({window, window->layoutTarget()->position(), area});
    fill(window);
    setClientMode(window, Fullscreen::FSMODE_MAXIMIZED);
    window->backend().setMaximized(true);
    setSquare(window, true);
}

void Maximize::forget(PHLWINDOW window) {
    if (!isMaximized(window))
        return;
    erase(window);
    setClientMode(window, Fullscreen::FSMODE_NONE);
    window->backend().setMaximized(false);
    setSquare(window, false);
}

void Maximize::restore(PHLWINDOW window) {
    const auto *m = find(window);
    if (!m)
        return;
    CBox box = m->saved;
    const auto savedArea = m->savedArea;
    forget(window);

    // maximized on one monitor and restored on another: the same place on the new one
    const auto area = workArea(window);
    if (area.w >= 1 && area.h >= 1 && area != savedArea) {
        box.translate(area.pos() - savedArea.pos());
        box.w = std::min(box.w, area.w);
        box.h = std::min(box.h, area.h);
        box = Util::clampInto(box, area);
    }
    window->layoutTarget()->setPositionGlobal(box);
}

void Maximize::toggle(PHLWINDOW window) {
    if (!validMapped(window))
        return;
    if (!window->isFloating()) {
        const bool maximized =
            Fullscreen::controller()->isFullscreen(window, Fullscreen::FSMODE_MAXIMIZED);
        Fullscreen::controller()->setFullscreenMode(
            window, maximized ? Fullscreen::FSMODE_NONE : Fullscreen::FSMODE_MAXIMIZED);
        return;
    }
    if (isMaximized(window))
        restore(window);
    else
        maximize(window);
}

// Hyprland may still place a window that opened maximized (window rule, app request)
void Maximize::onWindowOpenLate(PHLWINDOW window) {
    if (isMaximized(window))
        fill(window);
}

void Maximize::onWindowClose(PHLWINDOW window) { erase(window); }

// The work area changes with monitors and bars; a window moves to another monitor's workspace
static void refillSoon() {
    g_pEventLoopManager->doLater([] {
        erase(nullptr); // drops windows that are gone
        for (const auto &m : s_maximized) {
            if (const auto window = m.window.lock();
                validMapped(window) && !Fullscreen::controller()->isFullscreen(window))
                fill(window);
        }
    });
}

bool Maximize::init() {
    static auto layoutListener =
        Event::bus()->m_events.monitor.layoutChanged.listen([] { refillSoon(); });
    static auto layerOpenListener =
        Event::bus()->m_events.layer.opened.listen([](PHLLS) { refillSoon(); });
    static auto layerCloseListener =
        Event::bus()->m_events.layer.closed.listen([](PHLLS) { refillSoon(); });
    static auto moveListener = Event::bus()->m_events.window.moveToWorkspace.listen(
        [](PHLWINDOW window, PHLWORKSPACE) {
            if (Maximize::isMaximized(window))
                refillSoon();
        });

    s_fullscreenHook = Util::hookByName("setFullscreenMode", "CFullscreenController::setFullscreenMode(",
                                  rc<void *>(&hkSetFullscreenMode));
    s_dragHook = Util::hookByName("updateDragWindow", "CDragStateController::updateDragWindow(",
                            rc<void *>(&hkUpdateDragWindow));
    return s_fullscreenHook && s_dragHook;
}
