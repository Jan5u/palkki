#include "FullscreenFocus.hpp"

#include <hyprland/src/animation/WorkspaceAnimationController.hpp>
#include <hyprland/src/config/shared/actions/ConfigActions.hpp>
#include <hyprland/src/desktop/state/FocusState.hpp>
#include <hyprland/src/desktop/state/WindowState.hpp>
#include <hyprland/src/desktop/view/window/Window.hpp>
#include <hyprland/src/desktop/view/window/WindowBackend.hpp>
#include <hyprland/src/desktop/view/window/WindowFullscreenPolicy.hpp>
#include <hyprland/src/event/EventBus.hpp>
#include <hyprland/src/desktop/view/WLSurface.hpp>
#include <hyprland/src/layout/LayoutManager.hpp>
#include <hyprland/src/layout/supplementary/DragController.hpp>
#include <hyprland/src/managers/SeatManager.hpp>
#include <hyprland/src/managers/eventLoop/EventLoopManager.hpp>
#include <hyprland/src/managers/fullscreen/FullscreenController.hpp>
#include <hyprland/src/output/Monitor.hpp>
#include <hyprland/src/render/Renderer.hpp>
#include <hyprland/src/state/MonitorState.hpp>

#include "globals.hpp"

// w is a dialog (or a dialog's dialog) of owner: it stays in front of it
static bool ownedBy(PHLWINDOW w, PHLWINDOW owner) {
    for (int depth = 0; w && depth < 8; depth++) {
        w = w->backend().parent();
        if (w == owner)
            return true;
    }
    return false;
}

static void sendOthersBehind(PHLWINDOW window) {
    if (!validMapped(window) || !window->m_workspace)
        return;
    const auto workspace = window->m_workspace;
    const auto fullscreen = Fullscreen::controller()->getFullscreenWindow(workspace);
    if (!fullscreen)
        return;
    if (fullscreen != window) {
        // A floating window focused over it is drawn on top again, but stays below it in the
        // stacking order clicks go by (where the click that focused the maximized window put
        // it): raise it there too. Hyprland's own raise is what a click on a window does.
        if (window->isFloating())
            Desktop::windowState()->raise(window);
        return;
    }

    for (const auto &w : Desktop::windowState()->windows()) {
        if (w == window || w->m_workspace != workspace || !validMapped(w) || !w->isFloating() ||
            (w->m_state & Desktop::View::WINDOW_STATE_PINNED) ||
            !w->fullscreenPolicy().allowedOverFullscreen() || ownedBy(w, window))
            continue;
        w->fullscreenPolicy().setAllowedOverFullscreen(false);
        Animation::Workspace::setFullscreenFloatingFade(w, 0.F); // also blocks its input
        g_pHyprRenderer->damageWindow(w);
    }
}

// A window being dragged belongs to the monitor its middle is on. Until the middle crosses,
// Hyprland draws the part already on the next monitor under that monitor's maximized window.
// Pinned windows are drawn above everything on every monitor, so it is pinned for the rest of
// the drag once it reaches such a monitor.
static PHLWINDOWREF s_dragPinned;

static PHLWORKSPACE shownWorkspace(PHLMONITOR monitor) {
    if (!monitor)
        return nullptr;
    return monitor->m_activeSpecialWorkspace ? monitor->m_activeSpecialWorkspace
                                             : monitor->m_activeWorkspace;
}

// The shown workspace with a maximized or fullscreen window, on a monitor other than the
// window's own, that the window overlaps the most; nullptr if it overlaps none.
static PHLWORKSPACE overlappedFullscreenWorkspace(PHLWINDOW window) {
    const auto box = window->getFullWindowBoundingBox();
    const auto own = window->m_monitor.lock();
    PHLWORKSPACE best;
    double bestArea = 0;
    for (const auto &monitor : State::monitorState()->monitors()) {
        const CBox area{monitor->m_position, monitor->m_size};
        if (monitor == own || !area.overlaps(box))
            continue;
        const auto workspace = shownWorkspace(monitor);
        if (!workspace || !Fullscreen::controller()->hasFullscreen(workspace))
            continue;
        const auto overlap = area.intersection(box);
        if (overlap.w * overlap.h > bestArea) {
            bestArea = overlap.w * overlap.h;
            best = workspace;
        }
    }
    return best;
}

static void onDragMotion() {
    const auto &drag = g_layoutManager->dragController();
    const auto target = drag->target();
    if (drag->mode() != MBIND_MOVE || !target || s_dragPinned.lock())
        return;
    const auto window = target->window();
    if (!validMapped(window) || !window->isFloating() ||
        (window->m_state & Desktop::View::WINDOW_STATE_PINNED) ||
        Fullscreen::controller()->isFullscreen(window) || !overlappedFullscreenWorkspace(window))
        return;
    if (Config::Actions::pinWindow(Config::Actions::TOGGLE_ACTION_ENABLE, window))
        s_dragPinned = window;
}

static void onDragEnded() {
    const auto window = s_dragPinned.lock();
    s_dragPinned.reset();
    if (!validMapped(window))
        return;
    // dropped over a maximized window: it stays in front of it. Raised while still pinned, so
    // it never counts as behind the maximized window and doesn't fade.
    Desktop::windowState()->raise(window);
    (void)Config::Actions::pinWindow(Config::Actions::TOGGLE_ACTION_DISABLE, window);

    // Dropped with its middle on another monitor but partly over a maximized window: it would
    // belong to the monitor its middle is on, and the part over the maximized window would go
    // under it. It moves to the maximized window's workspace instead, where it is drawn on top;
    // the rest of it still shows on its first monitor, unless that one has a maximized window
    // too (then it stays where Hyprland put it).
    if (Fullscreen::controller()->hasFullscreen(shownWorkspace(window->m_monitor.lock())))
        return;
    const auto workspace = overlappedFullscreenWorkspace(window);
    const auto target = window->layoutTarget();
    if (!workspace || !workspace->space() || !target)
        return;
    // moving to another monitor's space keeps a floating window's place relative to the
    // monitor, which would shift it by the offset between the two; it stays where it was dropped
    const auto box = target->position();
    target->assignToSpace(workspace->space());
    target->setPositionGlobal(box);
    target->warpPositionSize();
    Desktop::windowState()->raise(window);
}

void FullscreenFocus::init() {
    const auto &drag = g_layoutManager->dragController();
    static auto dragMotionListener = drag->m_events.motion.listen([] { onDragMotion(); });
    static auto dragEndedListener = drag->m_events.ended.listen([] { onDragEnded(); });

    // focus moving to the maximized window (click, keyboard, taskbar)
    static auto activeListener = Event::bus()->m_events.window.active.listen(
        [](PHLWINDOW window, Desktop::eFocusReason) { sendOthersBehind(window); });

    // a click on a maximized window that already had focus, with another window opened over it
    static auto buttonListener = Event::bus()->m_events.input.mouse.button.listen(
        [](IPointer::SButtonEvent e, Event::SCallbackInfo &) {
            if (e.state != WL_POINTER_BUTTON_STATE_PRESSED)
                return;
            // not a click on a bar, notification or menu: only one on a window (or its title bar)
            if (const auto surface = g_pSeatManager->m_state.pointerFocus.lock()) {
                const auto wl = Desktop::View::CWLSurface::fromResource(surface);
                const auto view = wl ? wl->view() : nullptr;
                if (view && view->type() != Desktop::View::VIEW_TYPE_WINDOW &&
                    view->type() != Desktop::View::VIEW_TYPE_SUBSURFACE)
                    return;
            }
            // after Hyprland has handled the click and moved the focus
            g_pEventLoopManager->doLater(
                [] { sendOthersBehind(Desktop::focusState()->window()); });
        });
}
