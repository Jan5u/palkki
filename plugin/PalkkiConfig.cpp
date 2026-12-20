#include "PalkkiConfig.hpp"

#include <hyprland/src/Compositor.hpp>

#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>
#include <sys/inotify.h>
#include <unistd.h>
#include <wayland-server-core.h>

namespace fs = std::filesystem;

static PalkkiConfig::SColors s_colors;
static PalkkiConfig::SMenu s_menu;
static std::function<void()> s_onChange;
static int s_inotify = -1;
static wl_event_source *s_source = nullptr;
static std::vector<fs::path> s_includes; // files `include` names, watched like the config

static fs::path configDir() {
    const char *config = std::getenv("XDG_CONFIG_HOME");
    const char *home = std::getenv("HOME");
    if (config && config[0] == '/')
        return fs::path{config} / "palkki";
    if (home && *home)
        return fs::path{home} / ".config/palkki";
    return {};
}

static std::string trim(const std::string &s) {
    size_t a = 0, b = s.size();
    while (a < b && std::isspace(sc<unsigned char>(s[a])))
        a++;
    while (b > a && std::isspace(sc<unsigned char>(s[b - 1])))
        b--;
    return s.substr(a, b - a);
}

// "#rrggbb" or "#rrggbbaa", like the bar's colours
static std::optional<CHyprColor> parseColor(const std::string &s) {
    if ((s.size() != 7 && s.size() != 9) || s[0] != '#')
        return std::nullopt;
    for (size_t i = 1; i < s.size(); i++) {
        if (!std::isxdigit(sc<unsigned char>(s[i])))
            return std::nullopt;
    }
    const auto rgb = std::stoull(s.substr(1, 6), nullptr, 16);
    const auto alpha = s.size() == 9 ? std::stoull(s.substr(7), nullptr, 16) : 0xffULL;
    return CHyprColor{(alpha << 24) | rgb};
}

// `include = path`, as the bar resolves it: `~/` is home, a relative path is relative to the
// including file's directory.
static fs::path includePath(std::string value, const fs::path &from) {
    value = trim(value.substr(0, value.find('#')));
    const char *home = std::getenv("HOME");
    if (value.starts_with("~/") && home)
        return fs::path{home} / value.substr(2);
    return from.parent_path() / value; // an absolute value replaces the directory
}

constexpr int MAX_INCLUDE_DEPTH = 4; // the bar's CONFIG_MAX_INCLUDE_DEPTH

// Only the titlebar_* keys and the menu's look; the bar checks and reports everything else in
// the file.
static void loadFile(const fs::path &path, int depth) {
    std::ifstream in(path);
    const std::pair<const char *, std::optional<CHyprColor> PalkkiConfig::SColors::*> keys[] = {
        {"titlebar", &PalkkiConfig::SColors::bar},
        {"titlebar_inactive", &PalkkiConfig::SColors::barInactive},
        {"titlebar_text", &PalkkiConfig::SColors::text},
        {"titlebar_text_inactive", &PalkkiConfig::SColors::textInactive},
        {"titlebar_close", &PalkkiConfig::SColors::close},
        {"titlebar_maximize", &PalkkiConfig::SColors::maximize},
        {"titlebar_minimize", &PalkkiConfig::SColors::minimize},
        {"background", &PalkkiConfig::SColors::menuBackground},
        {"button_active", &PalkkiConfig::SColors::menuHover},
        {"text", &PalkkiConfig::SColors::menuText},
        {"button", &PalkkiConfig::SColors::menuOutline},
    };
    std::string line;
    while (std::getline(in, line)) {
        line = trim(line);
        const auto eq = line.find('=');
        if (line.empty() || line[0] == '#' || eq == std::string::npos)
            continue;
        const auto key = trim(line.substr(0, eq));
        if (key == "include") {
            const auto file = includePath(line.substr(eq + 1), path);
            if (depth < MAX_INCLUDE_DEPTH && !file.empty()) {
                s_includes.push_back(file);
                loadFile(file, depth + 1);
            }
            continue;
        }
        auto value = trim(line.substr(eq + 1));
        value = value.substr(0, value.find_first_of(" \t")); // a # comment may follow
        if (key == "menu_transparency" || key == "blur") {
            auto &flag = key == "blur" ? s_menu.blur : s_menu.transparency;
            if (value == "on" || value == "off")
                flag = value == "on";
            continue;
        }
        if (key == "corner_radius" || key == "menu_opacity") {
            char *end = nullptr;
            const long n = std::strtol(value.c_str(), &end, 10);
            if (!value.empty() && *end == '\0' && n >= 0 && n <= 100)
                (key == "corner_radius" ? s_menu.cornerRadius : s_menu.opacity) = sc<int>(n);
            continue;
        }
        for (const auto &[name, member] : keys) {
            if (key == name) {
                s_colors.*member = parseColor(value);
                break;
            }
        }
    }
}

// The directories of the config and its includes; the directory, not the file: editors (and
// matugen) save by writing a new file and renaming it over.
static void watch(const fs::path &dir) {
    if (s_inotify >= 0)
        inotify_add_watch(s_inotify, dir.c_str(),
                          IN_CLOSE_WRITE | IN_MOVED_TO | IN_CREATE | IN_DELETE | IN_MOVED_FROM);
}

// The config's own `matugen = on|off` (the bar's CONFIG_MATUGEN_*): read ahead of the rest,
// because matugen's colour file goes first and the config's own colours override it.
static bool matugenWanted(const fs::path &config) {
    std::ifstream in(config);
    bool on = false;
    std::string line;
    while (std::getline(in, line)) {
        const auto eq = line.find('=');
        if (eq == std::string::npos || trim(line.substr(0, eq)) != "matugen")
            continue;
        auto value = trim(line.substr(eq + 1));
        value = value.substr(0, value.find_first_of(" \t#"));
        if (value == "on" || value == "off")
            on = value == "on";
    }
    return on;
}

static void load() {
    s_colors = {};
    s_menu = {};
    s_includes.clear();
    const auto dir = configDir();
    if (dir.empty())
        return;
    if (matugenWanted(dir / "config")) {
        s_includes.push_back(dir / "colors");
        loadFile(dir / "colors", 1);
    }
    loadFile(dir / "config", 0);
    for (const auto &file : s_includes)
        watch(file.parent_path()); // inotify doesn't add a directory twice
}

// The config or one of its includes, by file name (a same-named file elsewhere reloads
// needlessly, which is harmless).
static bool matters(const std::string &name) {
    if (name == "config")
        return true;
    for (const auto &file : s_includes) {
        if (file.filename() == name)
            return true;
    }
    return false;
}

static int onInotify(int fd, uint32_t, void *) {
    alignas(inotify_event) char buf[4096];
    bool changed = false;
    ssize_t n;
    while ((n = read(fd, buf, sizeof(buf))) > 0) {
        for (char *p = buf; p < buf + n;) {
            const auto *ev = reinterpret_cast<const inotify_event *>(p);
            if (ev->len > 0 && matters(ev->name))
                changed = true;
            p += sizeof(inotify_event) + ev->len;
        }
    }
    if (changed) {
        load();
        if (s_onChange)
            s_onChange();
    }
    return 0;
}

const PalkkiConfig::SColors &PalkkiConfig::colors() { return s_colors; }
const PalkkiConfig::SMenu &PalkkiConfig::menu() { return s_menu; }

void PalkkiConfig::init(std::function<void()> onChange) {
    s_onChange = std::move(onChange);
    const auto dir = configDir();
    if (dir.empty()) {
        load();
        return;
    }
    s_inotify = inotify_init1(IN_CLOEXEC | IN_NONBLOCK);
    if (s_inotify >= 0 &&
        inotify_add_watch(s_inotify, dir.c_str(),
                          IN_CLOSE_WRITE | IN_MOVED_TO | IN_CREATE | IN_DELETE | IN_MOVED_FROM) <
            0) {
        close(s_inotify); // no directory yet: no live reload, as with the bar
        s_inotify = -1;
    }
    load(); // after the watch exists, so it watches the includes' directories too
    if (s_inotify < 0)
        return;
    s_source = wl_event_loop_add_fd(g_pCompositor->m_wlEventLoop, s_inotify, WL_EVENT_READABLE,
                                    onInotify, nullptr);
}

void PalkkiConfig::finish() {
    if (s_source)
        wl_event_source_remove(s_source);
    s_source = nullptr;
    if (s_inotify >= 0)
        close(s_inotify);
    s_inotify = -1;
    s_onChange = nullptr;
    s_includes.clear();
}
