#include <optional>

#include <hyprland/src/desktop/state/WindowState.hpp>
#include <hyprland/src/desktop/view/window/Window.hpp>
#include <hyprland/src/desktop/view/window/WindowBackend.hpp>
#include <hyprland/src/desktop/view/types/ClientMappable.hpp>
#include <hyprland/src/layout/LayoutManager.hpp>
#include <hyprland/src/layout/supplementary/DragController.hpp>
#include <hyprland/src/managers/input/InputManager.hpp>
#include <hyprland/src/plugins/HookSystem.hpp>
#include <hyprland/src/xwayland/XSurface.hpp>
#include <hyprland/src/xwayland/XWM.hpp>
#include <hyprland/src/xwayland/XWayland.hpp>

// the backend keeps its X surface private; only this include gets private access
#define private public
#include <hyprland/src/desktop/view/window/X11Backend.hpp>
#undef private

#include "Util.hpp"
#include "XMoveResize.hpp"
#include "globals.hpp"

using Desktop::View::eBackendResizeEdge;

// _NET_WM_MOVERESIZE directions (EWMH)
enum : uint32_t {
    SIZE_TOPLEFT = 0,
    SIZE_TOP,
    SIZE_TOPRIGHT,
    SIZE_RIGHT,
    SIZE_BOTTOMRIGHT,
    SIZE_BOTTOM,
    SIZE_BOTTOMLEFT,
    SIZE_LEFT,
    MOVE,
    SIZE_KEYBOARD,
    MOVE_KEYBOARD,
    CANCEL,
};

using HandleClientMessage = void (*)(void *, xcb_client_message_event_t *);
static CFunctionHook *s_hook = nullptr;

static PHLWINDOW windowForXID(uint32_t xid) {
    for (const auto &window : Desktop::windowState()->windows()) {
        if (!window->backend().isX11())
            continue;
        const auto backend = dynamic_cast<Desktop::View::CX11Backend *>(&window->backend());
        const auto surface = backend ? backend->m_xwaylandSurface.lock() : nullptr;
        if (surface && surface->m_xID == xid)
            return window;
    }
    return nullptr;
}

static std::optional<eBackendResizeEdge> resizeEdge(uint32_t direction) {
    switch (direction) {
    case SIZE_TOPLEFT: return eBackendResizeEdge::BACKEND_RESIZE_EDGE_TOP_LEFT;
    case SIZE_TOP: return eBackendResizeEdge::BACKEND_RESIZE_EDGE_TOP;
    case SIZE_TOPRIGHT: return eBackendResizeEdge::BACKEND_RESIZE_EDGE_TOP_RIGHT;
    case SIZE_RIGHT: return eBackendResizeEdge::BACKEND_RESIZE_EDGE_RIGHT;
    case SIZE_BOTTOMRIGHT: return eBackendResizeEdge::BACKEND_RESIZE_EDGE_BOTTOM_RIGHT;
    case SIZE_BOTTOM: return eBackendResizeEdge::BACKEND_RESIZE_EDGE_BOTTOM;
    case SIZE_BOTTOMLEFT: return eBackendResizeEdge::BACKEND_RESIZE_EDGE_BOTTOM_LEFT;
    case SIZE_LEFT: return eBackendResizeEdge::BACKEND_RESIZE_EDGE_LEFT;
    default: return std::nullopt;
    }
}

static void onMoveResize(const xcb_client_message_event_t *e) {
    const auto window = windowForXID(e->window);
    if (!window || !validMapped(window))
        return;

    const uint32_t direction = e->data.data32[2];
    auto &backend = window->backend();

    if (direction == CANCEL) {
        const auto target = g_layoutManager->dragController()->target();
        if (target && target->window() == window)
            g_layoutManager->endDragTarget();
        return;
    }

    // The app sends this on a button press, but it can arrive after the release of a quick
    // click; a drag started then would follow the cursor until the next click.
    if (!g_pInputManager->hasHeldButtons())
        return;

    // Hyprland's own handlers for a Wayland app's request; they respect no_xdg_drags.
    // The drag ends on the button's release, as theirs does.
    if (direction == MOVE)
        backend.m_events.moveRequest.emit();
    else if (const auto edge = resizeEdge(direction))
        backend.m_events.resizeRequest.emit(*edge);
    // keyboard moves and resizes aren't supported
}

static void hkHandleClientMessage(void *thisptr, xcb_client_message_event_t *e) {
    rc<HandleClientMessage>(s_hook->m_original)(thisptr, e);

    if (e->format == 32 && e->type == HYPRATOMS["_NET_WM_MOVERESIZE"])
        onMoveResize(e);
}

bool XMoveResize::init() {
    s_hook = Util::hookByName("handleClientMessage", "CXWM::handleClientMessage",
                              rc<void *>(&hkHandleClientMessage));
    return s_hook;
}
