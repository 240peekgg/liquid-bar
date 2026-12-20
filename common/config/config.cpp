#include "config.h"

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace fs = std::filesystem;

namespace liquiddock {

namespace {

std::string trim(const std::string &s) {
    size_t a = 0;
    while (a < s.size() && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) ++a;
    size_t b = s.size();
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n')) --b;
    return s.substr(a, b - a);
}

bool parseBool(const std::string &v) {
    return v == "1" || v == "true" || v == "yes" || v == "on";
}

float parseFloat(const std::string &v, float fallback) {
    try {
        return std::stof(v);
    } catch (...) {
        return fallback;
    }
}

int parseInt(const std::string &v, int fallback) {
    try {
        return std::stoi(v);
    } catch (...) {
        return fallback;
    }
}

std::string positionToString(DockPosition p) {
    switch (p) {
        case DockPosition::Top: return "top";
        case DockPosition::Left: return "left";
        case DockPosition::Right: return "right";
        default: return "bottom";
    }
}

DockPosition stringToPosition(const std::string &s) {
    if (s == "top") return DockPosition::Top;
    if (s == "left") return DockPosition::Left;
    if (s == "right") return DockPosition::Right;
    return DockPosition::Bottom;
}

std::string detectDefaultBrowser() {
    const char *home = std::getenv("HOME");
    if (home) {
        std::ifstream in(std::string(home) + "/.config/mimeapps.list");
        std::string line;
        while (std::getline(in, line)) {
            if (line.rfind("x-scheme-handler/http=", 0) == 0 ||
                line.rfind("x-scheme-handler/https=", 0) == 0) {
                std::string val = trim(line.substr(line.find('=') + 1));
                size_t semi = val.find(';');
                if (semi != std::string::npos) val = val.substr(0, semi);
                if (val.size() > 8 && val.substr(val.size() - 8) == ".desktop") {
                    return val.substr(0, val.size() - 8);
                }
            }
        }
    }
    return "firefox";
}

// Import user's pinned launchers from KDE Plasma panel if available
std::vector<std::string> importPlasmaLaunchers() {
    std::vector<std::string> result;
    const char *home = std::getenv("HOME");
    if (!home) return result;

    std::ifstream in(std::string(home) + "/.config/plasma-org.kde.plasma.desktop-appletsrc");
    if (!in.is_open()) return result;

    std::string line;
    while (std::getline(in, line)) {
        line = trim(line);
        if (line.rfind("launchers=", 0) != 0) continue;
        std::string val = line.substr(10);
        std::stringstream ss(val);
        std::string tok;
        while (std::getline(ss, tok, ',')) {
            tok = trim(tok);
            if (tok.empty()) continue;
            std::string id;
            if (tok == "preferred://filemanager") {
                id = "org.kde.dolphin";
            } else if (tok == "preferred://browser") {
                id = detectDefaultBrowser();
            } else if (tok.rfind("applications:", 0) == 0) {
                id = tok.substr(13);
            } else if (tok.rfind("file://", 0) == 0) {
                id = fs::path(tok.substr(7)).stem().string();
            } else {
                id = tok;
            }
            if (id.size() > 8 && id.substr(id.size() - 8) == ".desktop") {
                id = id.substr(0, id.size() - 8);
            }
            if (!id.empty() && std::find(result.begin(), result.end(), id) == result.end()) {
                result.push_back(id);
            }
        }
        if (!result.empty()) break;
    }
    return result;
}

std::vector<std::string> detectDefaultPinnedApps() {
    auto plasma = importPlasmaLaunchers();
    if (!plasma.empty()) return plasma;

    static const std::vector<std::string> candidates = {
        "org.kde.dolphin",
        "org.kde.konsole",
        "firefox",
        "org.kde.kate",
        "systemsettings",
    };
    std::vector<std::string> found;
    for (const auto &id : candidates) {
        if (fs::exists("/usr/share/applications/" + id + ".desktop")) {
            found.push_back(id);
        }
    }
    if (found.empty()) {
        found = {"org.kde.dolphin", "org.kde.konsole", "systemsettings"};
    }
    return found;
}

} // namespace

std::string configDirPath() {
    const char *xdg = std::getenv("XDG_CONFIG_HOME");
    if (xdg && xdg[0] != '\0') {
        return std::string(xdg) + "/liquid-dock";
    }
    const char *home = std::getenv("HOME");
    return std::string(home ? home : "/tmp") + "/.config/liquid-dock";
}

std::string configFilePath() {
    return configDirPath() + "/config.ini";
}

DockConfig loadConfig() {
    DockConfig cfg;
    std::string path = configFilePath();
    std::ifstream in(path);
    if (!in.is_open()) {
        cfg.pinned_apps = detectDefaultPinnedApps();
        saveConfig(cfg);
        return cfg;
    }

    bool hasPinnedKey = false;
    std::string line;
    while (std::getline(in, line)) {
        line = trim(line);
        if (line.empty() || line[0] == '#' || line[0] == ';' || line[0] == '[') continue;
        size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string key = trim(line.substr(0, eq));
        std::string val = trim(line.substr(eq + 1));

        if (key == "position") cfg.position = stringToPosition(val);
        else if (key == "output_name") cfg.output_name = val;
        else if (key == "icon_size") cfg.icon_size = std::clamp(parseFloat(val, 46.0f), 28.0f, 88.0f);
        else if (key == "icon_spacing") cfg.icon_spacing = std::clamp(parseFloat(val, 9.0f), 2.0f, 28.0f);
        else if (key == "padding_x") cfg.padding_x = std::clamp(parseFloat(val, 8.0f), 4.0f, 36.0f);
        else if (key == "padding_y") cfg.padding_y = std::clamp(parseFloat(val, 8.0f), 4.0f, 24.0f);
        else if (key == "margin_edge") cfg.margin_edge = std::clamp(parseFloat(val, 8.0f), 0.0f, 48.0f);
        else if (key == "magnification") cfg.magnification = std::clamp(parseFloat(val, 1.42f), 1.0f, 2.0f);
        else if (key == "magnification_radius") cfg.magnification_radius = std::clamp(parseFloat(val, 120.0f), 40.0f, 260.0f);
        else if (key == "auto_hide") cfg.auto_hide = parseBool(val);
        else if (key == "hide_on_fullscreen") cfg.hide_on_fullscreen = parseBool(val);
        else if (key == "dodge_maximized") cfg.dodge_maximized = parseBool(val);
        else if (key == "show_tooltips") cfg.show_tooltips = parseBool(val);
        else if (key == "show_indicators") cfg.show_indicators = parseBool(val);
        else if (key == "hover_bloom") cfg.hover_bloom = parseBool(val);
        else if (key == "bloom_transition_ms") cfg.bloom.transitionMs = std::clamp(parseInt(val, BloomConfig{}.transitionMs), 80, 500);
        else if (key == "bloom_threshold") cfg.bloom.threshold = std::clamp(parseInt(val, BloomConfig{}.threshold), 0, 90);
        else if (key == "bloom_radius") cfg.bloom.radius = std::clamp(parseInt(val, BloomConfig{}.radius), 1, 8);
        else if (key == "bloom_strength") cfg.bloom.strength = std::clamp(parseInt(val, BloomConfig{}.strength), 0, 100);
        else if (key == "backdrop_fps") {
            int fps = parseInt(val, 0);
            cfg.backdrop_fps = fps <= 0 ? 0 : std::clamp(fps, 10, 360);
        }

        else if (key == "glass_enabled") cfg.glass_enabled = parseBool(val);
        else if (key == "snow_enabled") cfg.snow_enabled = parseBool(val);
        else if (key == "corner_radius") cfg.corner_radius = std::clamp(parseFloat(val, 22.0f), 0.0f, 44.0f);
        else if (key == "bevel_width") cfg.bevel_width = std::clamp(parseFloat(val, 14.0f), 2.0f, 40.0f);
        else if (key == "refraction_strength") cfg.refraction_strength = std::clamp(parseFloat(val, 0.88f), 0.0f, 1.0f);
        else if (key == "blur_radius") cfg.blur_radius = std::clamp(parseFloat(val, 9.0f), 0.0f, 26.0f);
        else if (key == "frost") cfg.frost = std::clamp(parseFloat(val, 0.45f), 0.0f, 1.0f);
        else if (key == "dispersion") cfg.dispersion = std::clamp(parseFloat(val, 0.58f), 0.0f, 1.0f);
        else if (key == "tint_r") cfg.tint_r = std::clamp(parseFloat(val, 0.92f), 0.0f, 1.0f);
        else if (key == "tint_g") cfg.tint_g = std::clamp(parseFloat(val, 0.95f), 0.0f, 1.0f);
        else if (key == "tint_b") cfg.tint_b = std::clamp(parseFloat(val, 1.00f), 0.0f, 1.0f);
        else if (key == "tint_a") cfg.tint_a = std::clamp(parseFloat(val, 0.12f), 0.0f, 1.0f);
        else if (key == "rim_intensity") cfg.rim_intensity = std::clamp(parseFloat(val, 1.10f), 0.0f, 2.0f);

        else if (key == "icon_tint_mode") cfg.icon_tint_mode = std::clamp(parseInt(val, 0), 0, 2);
        else if (key == "icon_tint_r") cfg.icon_tint_r = std::clamp(parseFloat(val, 0.48f), 0.0f, 1.0f);
        else if (key == "icon_tint_g") cfg.icon_tint_g = std::clamp(parseFloat(val, 0.76f), 0.0f, 1.0f);
        else if (key == "icon_tint_b") cfg.icon_tint_b = std::clamp(parseFloat(val, 1.00f), 0.0f, 1.0f);
        else if (key == "icon_tint_strength") cfg.icon_tint_strength = std::clamp(parseFloat(val, 1.00f), 0.0f, 1.0f);

        else if (key == "clock_enabled") cfg.clock_enabled = parseBool(val);
        else if (key == "clock_font" && !val.empty()) cfg.clock_font = val;
        else if (key == "clock_weight") cfg.clock_weight = std::clamp(parseInt(val, 2), 0, 3);
        else if (key == "clock_size") cfg.clock_size = std::clamp(parseFloat(val, 86.0f), 32.0f, 160.0f);
        else if (key == "clock_date_size") cfg.clock_date_size = std::clamp(parseFloat(val, 20.0f), 12.0f, 48.0f);
        else if (key == "clock_y_ratio") cfg.clock_y_ratio = std::clamp(parseFloat(val, 0.24f), 0.05f, 0.65f);
        else if (key == "clock_opacity") cfg.clock_opacity = std::clamp(parseFloat(val, 0.92f), 0.15f, 1.0f);
        else if (key == "clock_adaptive_color") cfg.clock_adaptive_color = parseBool(val);
        else if (key == "clock_show_seconds") cfg.clock_show_seconds = parseBool(val);
        else if (key == "clock_24h") cfg.clock_24h = parseBool(val);
        else if (key == "clock_color_r") cfg.clock_color_r = std::clamp(parseFloat(val, 0.96f), 0.0f, 1.0f);
        else if (key == "clock_color_g") cfg.clock_color_g = std::clamp(parseFloat(val, 0.97f), 0.0f, 1.0f);
        else if (key == "clock_color_b") cfg.clock_color_b = std::clamp(parseFloat(val, 1.00f), 0.0f, 1.0f);

        else if (key == "pinned_apps") {
            hasPinnedKey = true;
            cfg.pinned_apps.clear();
            std::stringstream ss(val);
            std::string item;
            while (std::getline(ss, item, ',')) {
                item = trim(item);
                if (!item.empty()) cfg.pinned_apps.push_back(item);
            }
        }
    }

    if (!hasPinnedKey) {
        cfg.pinned_apps = detectDefaultPinnedApps();
    }
    return cfg;
}

bool saveConfig(const DockConfig &cfg) {
    std::error_code ec;
    fs::create_directories(configDirPath(), ec);

    std::string path = configFilePath();
    std::string tmpPath = path + ".tmp";
    std::ofstream out(tmpPath);
    if (!out.is_open()) return false;

    out << "# Liquid Dock configuration\n\n";
    out << "[dock]\n";
    out << "position = " << positionToString(cfg.position) << "\n";
    if (!cfg.output_name.empty()) {
        out << "output_name = " << cfg.output_name << "\n";
    }
    out << "icon_size = " << cfg.icon_size << "\n";
    out << "icon_spacing = " << cfg.icon_spacing << "\n";
    out << "padding_x = " << cfg.padding_x << "\n";
    out << "padding_y = " << cfg.padding_y << "\n";
    out << "margin_edge = " << cfg.margin_edge << "\n";
    out << "magnification = " << cfg.magnification << "\n";
    out << "magnification_radius = " << cfg.magnification_radius << "\n";
    out << "auto_hide = " << (cfg.auto_hide ? "true" : "false") << "\n";
    out << "hide_on_fullscreen = " << (cfg.hide_on_fullscreen ? "true" : "false") << "\n";
    out << "dodge_maximized = " << (cfg.dodge_maximized ? "true" : "false") << "\n";
    out << "show_tooltips = " << (cfg.show_tooltips ? "true" : "false") << "\n";
    out << "show_indicators = " << (cfg.show_indicators ? "true" : "false") << "\n";
    out << "hover_bloom = " << (cfg.hover_bloom ? "true" : "false") << "\n";
    out << "bloom_transition_ms = " << cfg.bloom.transitionMs << "\n";
    out << "bloom_threshold = " << cfg.bloom.threshold << "\n";
    out << "bloom_radius = " << cfg.bloom.radius << "\n";
    out << "bloom_strength = " << cfg.bloom.strength << "\n";
    out << "backdrop_fps = " << cfg.backdrop_fps << "\n\n";

    out << "[glass]\n";
    out << "glass_enabled = " << (cfg.glass_enabled ? "true" : "false") << "\n";
    out << "snow_enabled = " << (cfg.snow_enabled ? "true" : "false") << "\n";
    out << "corner_radius = " << cfg.corner_radius << "\n";
    out << "bevel_width = " << cfg.bevel_width << "\n";
    out << "refraction_strength = " << cfg.refraction_strength << "\n";
    out << "blur_radius = " << cfg.blur_radius << "\n";
    out << "frost = " << cfg.frost << "\n";
    out << "dispersion = " << cfg.dispersion << "\n";
    out << "tint_r = " << cfg.tint_r << "\n";
    out << "tint_g = " << cfg.tint_g << "\n";
    out << "tint_b = " << cfg.tint_b << "\n";
    out << "tint_a = " << cfg.tint_a << "\n";
    out << "rim_intensity = " << cfg.rim_intensity << "\n\n";

    out << "[icons]\n";
    out << "icon_tint_mode = " << cfg.icon_tint_mode << "\n";
    out << "icon_tint_r = " << cfg.icon_tint_r << "\n";
    out << "icon_tint_g = " << cfg.icon_tint_g << "\n";
    out << "icon_tint_b = " << cfg.icon_tint_b << "\n";
    out << "icon_tint_strength = " << cfg.icon_tint_strength << "\n\n";

    out << "[clock]\n";
    out << "clock_enabled = " << (cfg.clock_enabled ? "true" : "false") << "\n";
    out << "clock_font = " << cfg.clock_font << "\n";
    out << "clock_weight = " << cfg.clock_weight << "\n";
    out << "clock_size = " << cfg.clock_size << "\n";
    out << "clock_date_size = " << cfg.clock_date_size << "\n";
    out << "clock_y_ratio = " << cfg.clock_y_ratio << "\n";
    out << "clock_opacity = " << cfg.clock_opacity << "\n";
    out << "clock_adaptive_color = " << (cfg.clock_adaptive_color ? "true" : "false") << "\n";
    out << "clock_show_seconds = " << (cfg.clock_show_seconds ? "true" : "false") << "\n";
    out << "clock_24h = " << (cfg.clock_24h ? "true" : "false") << "\n";
    out << "clock_color_r = " << cfg.clock_color_r << "\n";
    out << "clock_color_g = " << cfg.clock_color_g << "\n";
    out << "clock_color_b = " << cfg.clock_color_b << "\n\n";

    out << "[apps]\n";
    out << "pinned_apps = ";
    for (size_t i = 0; i < cfg.pinned_apps.size(); ++i) {
        if (i > 0) out << ", ";
        out << cfg.pinned_apps[i];
    }
    out << "\n";
    out.close();

    fs::rename(tmpPath, path, ec);
    return !ec;
}

} // namespace liquiddock
