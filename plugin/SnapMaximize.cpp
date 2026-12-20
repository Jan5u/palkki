#include "SnapMaximize.hpp"

#include <hyprland/src/config/ConfigValue.hpp>
#include <hyprland/src/config/shared/actions/ConfigActions.hpp>
#include <hyprland/src/config/shared/complex/ComplexDataTypes.hpp>
#include <hyprland/src/desktop/state/FocusState.hpp>
#include <hyprland/src/desktop/view/window/Window.hpp>
#include <hyprland/src/layout/LayoutManager.hpp>
#include <hyprland/src/layout/supplementary/DragController.hpp>
#include <hyprland/src/managers/eventLoop/EventLoopManager.hpp>
#include <hyprland/src/managers/fullscreen/FullscreenController.hpp>
#include <hyprland/src/managers/input/InputManager.hpp>
#include <hyprland/src/render/decorations/DecorationPositioner.hpp>
#include <hyprland/src/state/MonitorState.hpp>

#include <string_view>

extern "C" {
#include <lauxlib.h>
#include <lua.h>
}

#include "Maximize.hpp"
#include "Util.hpp"
#include "globals.hpp"

using SnapMaximize::eSnap;

// How close to a monitor edge the cursor has to be to snap. An outer edge stops the cursor, so
// a couple of px will do; an edge shared with another monitor lets it straight through, so
// it gets a zone wide enough to stop in, on each side of the border.
constexpr double SNAP_DISTANCE = 2;
constexpr double SHARED_EDGE_SNAP_DISTANCE = 32;

// the window being moved, and where it would snap if dropped now
static PHLWINDOWREF s_candidate;
static eSnap s_candidateSnap = eSnap::NONE;

static eSnap snapAtCursor() {
    const auto mouse = g_pInputManager->getMouseCoordsInternal();
    const auto monitor = Util::monitorAt(mouse);
    if (!monitor)
        return eSnap::NONE;

    const auto &pos = monitor->m_position;
    const auto &size = monitor->m_size;
    const double right = pos.x + size.x - 1;

    // an edge is shared where the point just past it, beside the cursor, is on another monitor
    const auto reach = [](const Vector2D &beyond) {
        return Util::monitorAt(beyond) ? SHARED_EDGE_SNAP_DISTANCE : SNAP_DISTANCE;
    };

    if (mouse.y - pos.y <= reach({mouse.x, pos.y - 1}))
        return eSnap::MAXIMIZE;
    if (mouse.x - pos.x <= reach({pos.x - 1, mouse.y}))
        return eSnap::LEFT;
    if (right - mouse.x <= reach({right + 1, mouse.y}))
        return eSnap::RIGHT;
    return eSnap::NONE;
}

// Half of the monitor's usable area (bars excluded), with gaps_out at the monitor edges and
// gaps_in toward the other half, as a tiled pair would get. The window's own decorations
// (border, title bar) go inside that box, so the result is the content box.
static CBox halfBox(PHLWINDOW window, PHLMONITOR monitor, eSnap side) {
    static auto GAPSIN = CConfigValue<Config::IComplexConfigValue>("general:gaps_in");
    static auto GAPSOUT = CConfigValue<Config::IComplexConfigValue>("general:gaps_out");
    const auto *gapsIn = static_cast<Config::CCssGapData *>(GAPSIN.ptr());
    const auto *gapsOut = static_cast<Config::CCssGapData *>(GAPSOUT.ptr());

    const CBox area = monitor->logicalBoxMinusReserved();
    const double half = area.w / 2.0;

    CBox box = {side == eSnap::LEFT ? area.x : area.x + half, area.y, half, area.h};
    box.y += gapsOut->m_top;
    box.h -= gapsOut->m_top + gapsOut->m_bottom;
    if (side == eSnap::LEFT) {
        box.x += gapsOut->m_left;
        box.w -= gapsOut->m_left + gapsIn->m_right;
    } else {
        box.x += gapsIn->m_left;
        box.w -= gapsIn->m_left + gapsOut->m_right;
    }

    // the reserved area covers the border and the title bar; the full extents would also
    // count the shadow, which is meant to spill over the gap
    const auto reserved = g_pDecorationPositioner->getWindowDecorationReserved(window);
    box.x += reserved.topLeft.x;
    box.y += reserved.topLeft.y;
    box.w -= reserved.topLeft.x + reserved.bottomRight.x;
    box.h -= reserved.topLeft.y + reserved.bottomRight.y;
    return box.round();
}

void SnapMaximize::snap(PHLWINDOW window, eSnap where, PHLMONITOR monitor) {
    if (!validMapped(window) || where == eSnap::NONE)
        return;
    if (!monitor)
        monitor = window->m_monitor.lock();
    if (!monitor)
        return;

    auto &fullscreen = *Fullscreen::controller();
    if (fullscreen.isFullscreen(window))
        fullscreen.setFullscreenMode(window, Fullscreen::FSMODE_NONE);
    if (where != eSnap::MAXIMIZE)
        Maximize::forget(window); // placed in half the monitor below

    // A window snapped onto another monitor has to move to that monitor's workspace too, or it
    // would still belong to the old one and vanish when that monitor switches workspace. The
    // move is silent and the focus is a plain one: the non-silent move focuses the window like
    // a key bind does, which warps the cursor to the window's middle.
    if (window->m_monitor.lock() != monitor && monitor->m_activeWorkspace) {
        (void)Config::Actions::moveToWorkspace(monitor->m_activeWorkspace, true, window);
        Desktop::focusState()->fullWindowFocus(window, Desktop::FOCUS_REASON_CLICK);
    }

    if (where == eSnap::MAXIMIZE) {
        Maximize::maximize(window);
        return;
    }

    const auto box = halfBox(window, monitor, where);
    if (box.w < 1 || box.h < 1)
        return;
    window->layoutTarget()->setPositionGlobal(box);
}

static void onDragMotion() {
    s_candidate.reset();
    s_candidateSnap = eSnap::NONE;

    const auto &drag = g_layoutManager->dragController();
    if (!g_state->config.snapMaximize->value() || drag->mode() != MBIND_MOVE)
        return;

    const auto snap = snapAtCursor();
    const auto target = drag->target();
    if (snap == eSnap::NONE || !target)
        return;

    s_candidate = target->window();
    s_candidateSnap = snap;
}

static void onDragEnded() {
    const auto window = s_candidate.lock();
    const auto snap = s_candidateSnap;
    s_candidate.reset();
    s_candidateSnap = eSnap::NONE;

    // the cursor has to still be at that edge when the button comes up
    if (!window || snap == eSnap::NONE || snapAtCursor() != snap)
        return;

    // Snap on the monitor under the cursor, not the one most of the window is on. The layout
    // is still finishing the drag when this fires; snapping now would be undone by the drop
    // that follows.
    const auto monitor = Util::monitorAt(g_pInputManager->getMouseCoordsInternal());
    g_pEventLoopManager->doLater(
        [ref = PHLWINDOWREF{window}, monitorRef = PHLMONITORREF{monitor}, snap] {
            if (const auto w = ref.lock())
                SnapMaximize::snap(w, snap, monitorRef.lock());
        });
}

// hl.plugin.palkki.snap("left" | "right" | "maximize" [, monitor name])
// Snaps the focused window, on the given monitor or else the window's own.
static int luaSnap(lua_State *L) {
    const std::string_view where = luaL_checkstring(L, 1);
    const eSnap snap = where == "left"       ? eSnap::LEFT
                       : where == "right"    ? eSnap::RIGHT
                       : where == "maximize" ? eSnap::MAXIMIZE
                                             : eSnap::NONE;
    if (snap == eSnap::NONE)
        return luaL_error(L, "hl.plugin.palkki.snap: expected \"left\", \"right\" or \"maximize\"");

    PHLMONITOR monitor;
    if (!lua_isnoneornil(L, 2)) {
        const std::string_view name = luaL_checkstring(L, 2);
        for (const auto &m : State::monitorState()->monitors()) {
            if (m->m_name == name)
                monitor = m;
        }
        if (!monitor)
            return luaL_error(L, "hl.plugin.palkki.snap: no monitor named %s", name.data());
    }

    if (const auto window = Desktop::focusState()->window())
        SnapMaximize::snap(window, snap, monitor);
    return 0;
}

void SnapMaximize::init() {
    const auto &drag = g_layoutManager->dragController();
    static auto motionListener = drag->m_events.motion.listen([] { onDragMotion(); });
    static auto endedListener = drag->m_events.ended.listen([] { onDragEnded(); });

    HyprlandAPI::addLuaFunction(PHANDLE, "palkki", "snap", luaSnap);
}
