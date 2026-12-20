// Hyprland keeps the xdg-decoration objects in a private map, so this file, and only
// this file, reads it with private access. Every header that XDGDecoration.hpp pulls in
// is included first, so the #define below touches nothing but CXDGDecorationProtocol.
#include <unordered_map>
#include <vector>

#include <hyprland/protocols/xdg-decoration-unstable-v1.hpp>
#include <hyprland/src/desktop/view/window/Window.hpp>
#include <hyprland/src/desktop/view/window/WindowBackend.hpp>
#include <hyprland/src/protocols/WaylandProtocol.hpp>
#include <hyprland/src/protocols/XDGShell.hpp>

#define private public
#include <hyprland/src/protocols/XDGDecoration.hpp>
#undef private

#include "DecorationMode.hpp"

using Desktop::View::eBackendType;

bool wantsServerDecorations(PHLWINDOW window) {
    if (!window)
        return false;

    auto &backend = window->backend();

    if (backend.type() == eBackendType::WINDOW_BACKEND_X11) {
        // X11 has no negotiation: apps expect the WM to decorate them unless they set
        // Motif hints, which Hyprland reports as suggestsNoBorder.
        const auto traits = backend.traits();
        return !traits.overrideRedirect && !traits.suggestsNoBorder;
    }

    const auto surface = backend.surface();
    if (!surface || !PROTO::xdgDecoration)
        return false;

    // A client that never created a decoration object (GTK, for one) draws its own.
    for (const auto &[toplevelResource, decoration] : PROTO::xdgDecoration->m_decorations) {
        if (!decoration)
            continue;

        const auto toplevel = CXDGToplevelResource::fromResource(toplevelResource);
        if (!toplevel)
            continue;

        const auto xdgSurface = toplevel->m_owner.lock();
        if (!xdgSurface || xdgSurface->m_surface.lock() != surface)
            continue;

        return decoration->mostRecentlySent == ZXDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE;
    }

    return false;
}
