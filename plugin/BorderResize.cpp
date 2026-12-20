#include <optional>

#include <hyprland/src/desktop/view/window/Window.hpp>
#include <hyprland/src/desktop/view/window/WindowPresentation.hpp>
#include <hyprland/src/layout/LayoutManager.hpp>
#include <hyprland/src/layout/target/Target.hpp>
#include <hyprland/src/managers/input/InputManager.hpp>
#include <hyprland/src/plugins/HookSystem.hpp>

#include "BorderResize.hpp"
#include "Util.hpp"
#include "globals.hpp"

using Layout::eRectCorner;

using BeginDragTarget = void (*)(void *, SP<Layout::ITarget>, eMouseBindMode,
                                 std::optional<eRectCorner>, bool);
static CFunctionHook *s_hook = nullptr;

// The edge at the cursor when it is in the window's border band, by the same rule Hyprland
// picks its hover cursor (CInputManager::setCursorIconOnBorder): within rounding + border +
// 10 px of a corner it is that corner, elsewhere the side. CORNER_NONE inside the window
// (a mouse bind resize), which keeps Hyprland's nearest-corner behaviour.
static eRectCorner edgeAt(PHLWINDOW window, const Vector2D &cursor) {
    const CBox box = window->getWindowMainSurfaceBox();
    const double corner = Util::resizeCornerSize(window);
    uint8_t edge = Layout::CORNER_NONE;

    if (box.containsPoint(cursor)) {
        // inside the box only the cut-off part of a rounded corner counts: always a corner
        if (!window->presentation().isInCurvedCorner(cursor.x, cursor.y))
            return Layout::CORNER_NONE;
        edge = cursor.y < box.y + corner ? Layout::CORNER_TOP : Layout::CORNER_BOTTOM;
        edge |= cursor.x < box.x + corner ? Layout::CORNER_LEFT : Layout::CORNER_RIGHT;
        return sc<eRectCorner>(edge);
    }

    if (cursor.y < box.y + corner)
        edge |= Layout::CORNER_TOP;
    else if (cursor.y > box.y + box.height - corner)
        edge |= Layout::CORNER_BOTTOM;
    if (cursor.x < box.x + corner)
        edge |= Layout::CORNER_LEFT;
    else if (cursor.x > box.x + box.width - corner)
        edge |= Layout::CORNER_RIGHT;
    return sc<eRectCorner>(edge);
}

static void hkBeginDragTarget(void *thisptr, SP<Layout::ITarget> target, eMouseBindMode mode,
                              std::optional<eRectCorner> forcedEdge, bool exclusiveDeviceGrab) {
    // only Hyprland's own border press comes without an edge; the title bar's band and
    // app resize requests pass theirs
    if (mode == MBIND_RESIZE && (!forcedEdge || *forcedEdge == Layout::CORNER_NONE) && target &&
        target->floating()) {
        if (const auto window = target->window()) {
            if (const auto edge = edgeAt(window, g_pInputManager->getMouseCoordsInternal());
                edge != Layout::CORNER_NONE)
                forcedEdge = edge;
        }
    }
    rc<BeginDragTarget>(s_hook->m_original)(thisptr, std::move(target), mode, forcedEdge,
                                            exclusiveDeviceGrab);
}

bool BorderResize::init() {
    s_hook = Util::hookByName("beginDragTarget", "CLayoutManager::beginDragTarget",
                              rc<void *>(&hkBeginDragTarget));
    return s_hook;
}
