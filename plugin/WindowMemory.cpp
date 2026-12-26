#include "WindowMemory.hpp"

#include <hyprland/src/desktop/state/WindowState.hpp>
#include <hyprland/src/desktop/view/window/Window.hpp>
#include <hyprland/src/layout/target/Target.hpp>
#include <hyprland/src/managers/fullscreen/FullscreenController.hpp>
#include <hyprland/src/output/Monitor.hpp>
#include <hyprland/src/state/MonitorState.hpp>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <unordered_map>

#include "Maximize.hpp"
#include "Util.hpp"
#include "globals.hpp"

namespace fs = std::filesystem;

static std::unordered_map<std::string, CBox> s_boxes;

static fs::path stateFile() { return Util::stateFile("window-positions"); }

// Dialogs, popups and anything without an app id would fight over one slot, or land where
// some unrelated window of the same app was; only plain floating top-level windows count.
// suggestsFloat marks the windows an app itself wants floating: dialogs, fixed-size
// windows, X11 splash screens and utility windows (Steam's 283x70 splash). Saved, they gave
// the app's next main window their size; restored, they'd take the main window's.
static bool remembers(PHLWINDOW window) {
    return window && g_state->config.rememberPositions->value() &&
           !window->metadata().appID().empty() && !window->backend().parent() &&
           !window->backend().traits().suggestsFloat && window->isFloating() &&
           !Fullscreen::controller()->isFullscreen(window) && !Maximize::isMaximized(window);
}

static bool otherWindowOf(PHLWINDOW window, const std::string &appID) {
    for (const auto &other : Desktop::windowState()->windows()) {
        if (other != window && validMapped(other) && other->metadata().appID() == appID)
            return true;
    }
    return false;
}

// The box has to land mostly on a monitor that still exists, or the window would open
// somewhere it can't be seen (a monitor unplugged since, a resolution change).
static bool onAMonitor(const CBox &box) { return Util::monitorAt(box.middle()) != nullptr; }

void WindowMemory::load() {
    s_boxes.clear();

    std::ifstream in(stateFile());
    std::string line;
    while (std::getline(in, line)) {
        // "<x> <y> <w> <h> <app id>": the app id goes last so it may contain spaces
        std::istringstream fields(line);
        double x, y, w, h;
        std::string appID;
        if (!(fields >> x >> y >> w >> h))
            continue;
        std::getline(fields >> std::ws, appID);
        if (!appID.empty() && w > 0 && h > 0)
            s_boxes[appID] = {x, y, w, h};
    }
}

static void save() {
    const auto path = stateFile();
    if (path.empty())
        return;
    std::error_code ec;
    fs::create_directories(path.parent_path(), ec);

    // write then rename, so a crash mid-write can't leave a half file
    const auto tmp = fs::path{path}.concat(".tmp");
    {
        std::ofstream out(tmp, std::ios::trunc);
        if (!out)
            return;
        for (const auto &[appID, box] : s_boxes)
            out << box.x << ' ' << box.y << ' ' << box.w << ' ' << box.h << ' ' << appID << '\n';
    }
    fs::rename(tmp, path, ec);
}

void WindowMemory::onClose(PHLWINDOW window) {
    if (!remembers(window))
        return;

    // Only an app's last window counts: one closed while another stays open is usually a
    // side window (Firefox's picture-in-picture video) that would hand its size to the next
    // main window. The main window, closed last, saves the right box.
    if (otherWindowOf(window, window->metadata().appID()))
        return;

    const auto box = window->layoutTarget()->position();
    if (box.w < 1 || box.h < 1)
        return;

    s_boxes[window->metadata().appID()] = box;
    save();
}

// The box moved by CASCADE px down and right, then pulled back onto its monitor if that
// pushed it past an edge.
constexpr double CASCADE = 32;
static CBox cascaded(CBox box) {
    box.translate({CASCADE, CASCADE});
    if (const auto monitor = Util::monitorAt(box.middle()))
        box = Util::clampInto(box, {monitor->m_position, monitor->m_size});
    return box;
}

// Puts the window at box. A window opens on the focused monitor's workspace; placed on
// another monitor it would still belong to that workspace: hidden when that monitor switches
// workspaces, listed on the wrong monitor's taskbar, and Hyprland didn't redraw its shadow
// there when it closed. It moves to the workspace shown where its middle lands. One opened on
// a workspace not shown (a rule's silent workspace) or a special one stays on it.
static void placeAt(PHLWINDOW window, const CBox &box) {
    const auto target = window->layoutTarget();
    const auto workspace = window->m_workspace;
    const auto own = window->m_monitor.lock();
    const auto there = Util::monitorAt(box.middle());
    if (there && own && there != own && workspace && workspace->type() != Workspace::eWorkspaceType::SPECIAL &&
        workspace == own->m_activeWorkspace && there->m_activeWorkspace &&
        there->m_activeWorkspace->space())
        // moving to another monitor's space keeps the window's place relative to the monitor:
        // set the box after
        target->assignToSpace(there->m_activeWorkspace->space());
    target->setPositionGlobal(box);
}

bool WindowMemory::onOpen(PHLWINDOW window) {
    if (!remembers(window))
        return false;

    const auto &appID = window->metadata().appID();

    // Another window of the app is open (Firefox's "New Window"): this one takes that
    // window's size, a step down and right of it so it doesn't hide it. Left alone it opens
    // at whatever the app picks for a floating window, which can be tiny (Firefox: 552x304).
    // The last of them in Hyprland's window list counts; maximized ones don't, their box
    // isn't a size.
    PHLWINDOW sibling;
    bool anyOther = false;
    for (const auto &other : Desktop::windowState()->windows()) {
        if (other == window || !validMapped(other) || other->metadata().appID() != appID)
            continue;
        anyOther = true;
        if (remembers(other))
            sibling = other;
    }

    const auto saved = s_boxes.find(appID);
    const bool haveSaved = saved != s_boxes.end() && onAMonitor(saved->second);

    if (sibling)
        placeAt(window, cascaded(sibling->layoutTarget()->position()));
    else if (anyOther && haveSaved) // only maximized ones: the saved box, a step over
        placeAt(window, cascaded(saved->second));
    else if (!anyOther && haveSaved)
        placeAt(window, saved->second);
    else
        return false;
    return true;
}
