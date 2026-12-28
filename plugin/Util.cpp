#include "Util.hpp"

#include <hyprland/src/desktop/view/window/Window.hpp>
#include <hyprland/src/desktop/view/window/WindowPresentation.hpp>
#include <hyprland/src/layout/LayoutManager.hpp>
#include <hyprland/src/output/Monitor.hpp>
#include <hyprland/src/plugins/HookSystem.hpp>
#include <hyprland/src/state/MonitorState.hpp>

#include <algorithm>
#include <cstdlib>

#include "globals.hpp"

CFunctionHook *Util::hookByName(const std::string &name, const std::string &demangled,
                                void *destination) {
    for (const auto &match : HyprlandAPI::findFunctionsByName(PHANDLE, name)) {
        if (match.demangled.find(demangled) == std::string::npos)
            continue;
        auto *hook = HyprlandAPI::createFunctionHook(PHANDLE, match.address, destination);
        return hook && hook->hook() ? hook : nullptr;
    }
    return nullptr;
}

PHLMONITOR Util::monitorAt(const Vector2D &point) {
    for (const auto &monitor : State::monitorState()->monitors()) {
        if (CBox{monitor->m_position, monitor->m_size}.containsPoint(point))
            return monitor;
    }
    return nullptr;
}

std::filesystem::path Util::stateFile(const std::string &name) {
    // as the bar (src/pins.c): a relative XDG_STATE_HOME is ignored, per the XDG spec
    const char *stateHome = std::getenv("XDG_STATE_HOME");
    const char *home = std::getenv("HOME");
    if (stateHome && stateHome[0] == '/')
        return std::filesystem::path{stateHome} / "palkki" / name;
    if (home && *home)
        return std::filesystem::path{home} / ".local/state/palkki" / name;
    return {};
}

CBox Util::clampInto(CBox box, const CBox &area) {
    box.x = std::max(area.x, std::min(box.x, area.x + area.w - box.w));
    box.y = std::max(area.y, std::min(box.y, area.y + area.h - box.h));
    return box;
}

CBox Util::carryOver(CBox box, const CBox &from, const CBox &to) {
    if (to.w < 1 || to.h < 1 || to == from)
        return box;
    box.translate(to.pos() - from.pos());
    box.w = std::min(box.w, to.w);
    box.h = std::min(box.h, to.h);
    return clampInto(box, to);
}

void Util::placeWindow(PHLWINDOW window, const CBox &box) {
    if (window->isFloating())
        g_layoutManager->setTargetGeom(box, window->layoutTarget());
    else // the layout only takes floating ones
        window->layoutTarget()->setPositionGlobal(box);
}

double Util::resizeCornerSize(PHLWINDOW window) {
    return window->presentation().rounding() + window->presentation().borderSize() + 10;
}
