#include "HiddenBars.hpp"

#include "Util.hpp"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <unordered_set>

namespace fs = std::filesystem;

static std::unordered_set<std::string> s_apps;

static fs::path stateFile() { return Util::stateFile("hidden-titlebars"); }

void HiddenBars::load() {
    s_apps.clear();
    std::ifstream in(stateFile());
    std::string line;
    while (std::getline(in, line)) {
        while (!line.empty() && (line.back() == ' ' || line.back() == '\t' || line.back() == '\r'))
            line.pop_back();
        if (!line.empty() && line[0] != '#')
            s_apps.insert(line);
    }
}

bool HiddenBars::contains(const std::string &appID) {
    return !appID.empty() && s_apps.contains(appID);
}

void HiddenBars::add(const std::string &appID) {
    if (appID.empty() || !s_apps.insert(appID).second)
        return;

    const auto path = stateFile();
    if (path.empty())
        return;
    std::error_code ec;
    fs::create_directories(path.parent_path(), ec);
    std::ofstream out(path, std::ios::app);
    out << appID << '\n';
}
