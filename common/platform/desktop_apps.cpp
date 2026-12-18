#include "desktop_apps.h"

#include <librsvg/rsvg.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <csignal>
#include <cstdlib>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <unordered_set>
#include <unistd.h>
#include <sys/socket.h>
#include <sys/wait.h>

namespace fs = std::filesystem;

namespace liquiddock {

namespace {

std::string toLower(std::string s) {
    for (char &c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string trim(const std::string &s) {
    size_t a = 0;
    while (a < s.size() && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) ++a;
    size_t b = s.size();
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n')) --b;
    return s.substr(a, b - a);
}

std::string stripDesktopExt(const std::string &s) {
    if (s.size() > 8 && s.substr(s.size() - 8) == ".desktop") {
        return s.substr(0, s.size() - 8);
    }
    return s;
}

std::string cleanExecLine(const std::string &exec) {
    std::string out;
    out.reserve(exec.size());
    for (size_t i = 0; i < exec.size(); ++i) {
        if (exec[i] == '%' && i + 1 < exec.size()) {
            if (exec[i + 1] == '%') out.push_back('%');
            ++i;
            continue;
        }
        out.push_back(exec[i]);
    }
    return trim(out);
}

bool looseIdMatch(const std::string &a, const std::string &b) {
    if (a.empty() || b.empty()) return false;
    std::string rawA = toLower(a);
    std::string rawB = toLower(b);
    if (rawA == rawB) return true;
    std::string la = toLower(stripDesktopExt(a));
    std::string lb = toLower(stripDesktopExt(b));
    if (la == lb || rawA == lb || la == rawB) return true;
    auto tail = [](const std::string &s) {
        size_t d = s.rfind('.');
        return d == std::string::npos ? s : s.substr(d + 1);
    };
    std::string ta = tail(rawA);
    std::string tb = tail(rawB);
    // Avoid false matches on generic ".desktop" tail (e.g. org.telegram.desktop)
    if (ta != "desktop" && ta == tb) return true;
    return tail(la) == tail(lb);
}

} // namespace

std::vector<std::string> AppCatalog::applicationDirs() {
    std::vector<std::string> dirs;
    auto add = [&](const std::string &base) {
        if (base.empty() || base.front() != '/') return;
        auto path = base + "/applications";
        if (std::find(dirs.begin(), dirs.end(), path) == dirs.end()) dirs.push_back(path);
    };
    add(g_get_user_data_dir());
    add(std::string(g_get_user_data_dir()) + "/flatpak/exports/share");
    for (auto dir = g_get_system_data_dirs(); *dir; ++dir) add(*dir);
    add("/var/lib/flatpak/exports/share");
    return dirs;
}

AppCatalog::AppCatalog(bool scanImmediately) {
    m_iconTheme = detectIconTheme();
    if (scanImmediately) scan();
}

void AppCatalog::swapIndex(AppCatalog &other) {
    m_entries.swap(other.m_entries);
    m_byId.swap(other.m_byId);
    m_byWmClass.swap(other.m_byWmClass);
    m_dirMtimes.swap(other.m_dirMtimes);
}

AppCatalog::~AppCatalog() {
    clearIconCache();
}

void AppCatalog::clearIconCache() {
    for (auto &[k, surf] : m_iconCache) {
        if (surf) cairo_surface_destroy(surf);
    }
    m_iconCache.clear();
}

std::string AppCatalog::detectIconTheme() const {
    const char *home = std::getenv("HOME");
    if (home) {
        std::ifstream in(std::string(home) + "/.config/kdeglobals");
        std::string line;
        bool inIcons = false;
        while (std::getline(in, line)) {
            line = trim(line);
            if (!line.empty() && line.front() == '[') {
                inIcons = (line == "[Icons]");
                continue;
            }
            if (inIcons && line.rfind("Theme=", 0) == 0) {
                std::string t = trim(line.substr(6));
                if (!t.empty()) return t;
            }
        }
    }
    return "breeze-dark";
}

void AppCatalog::scan() {
    m_entries.clear();
    m_byId.clear();
    m_byWmClass.clear();
    m_dirMtimes.clear();

    const std::vector<std::string> dirs = applicationDirs();

    std::unordered_set<std::string> seen;
    for (const auto &dir : dirs) {
        std::error_code ec;
        if (!fs::exists(dir, ec) || !fs::is_directory(dir, ec)) continue;
        auto ft = fs::last_write_time(dir, ec);
        if (!ec) {
            m_dirMtimes[dir] = ft.time_since_epoch().count();
        }
        for (const auto &entry : fs::directory_iterator(dir, ec)) {
            if (!entry.is_regular_file(ec)) continue;
            if (entry.path().extension() != ".desktop") continue;

            std::string id = entry.path().stem().string();
            std::string idLow = toLower(id);
            if (!seen.insert(idLow).second) continue;

            std::ifstream in(entry.path());
            if (!in.is_open()) continue;

            DesktopEntry de;
            de.id = id;
            de.desktopPath = entry.path().string();
            bool inMain = false;
            bool noDisplay = false, hidden = false;
            std::string line;
            while (std::getline(in, line)) {
                line = trim(line);
                if (line.empty() || line[0] == '#') continue;
                if (line.front() == '[') {
                    inMain = (line == "[Desktop Entry]");
                    continue;
                }
                if (!inMain) continue;
                size_t eq = line.find('=');
                if (eq == std::string::npos) continue;
                std::string k = trim(line.substr(0, eq));
                std::string v = trim(line.substr(eq + 1));

                if (k == "Name" && de.name.empty()) de.name = v;
                else if (k == "Icon" && de.icon.empty()) de.icon = v;
                else if (k == "Exec" && de.exec.empty()) de.exec = v;
                else if (k == "StartupWMClass") de.wm_class = toLower(v);
                else if (k == "Hidden" && (v == "true" || v == "1")) hidden = true;
                else if (k == "Type" && v != "Application") hidden = true;
                else if (k == "NoDisplay" && (v == "true" || v == "1")) noDisplay = true;
            }

            if (hidden || (de.name.empty() && de.exec.empty())) continue;
            de.visible = !noDisplay;
            if (noDisplay && de.wm_class.empty()) continue;

            size_t idx = m_entries.size();
            m_entries.push_back(std::move(de));
            m_byId[idLow] = idx;

            size_t dot = idLow.rfind('.');
            if (dot != std::string::npos && dot + 1 < idLow.size()) {
                std::string shortId = idLow.substr(dot + 1);
                if (shortId != "desktop" && !m_byWmClass.count(shortId)) m_byWmClass[shortId] = idx;
            }
            if (!m_entries[idx].wm_class.empty() && !m_byWmClass.count(m_entries[idx].wm_class)) {
                m_byWmClass[m_entries[idx].wm_class] = idx;
            }
        }
    }
}

void AppCatalog::rescanIfChanged() {
    bool changed = false;
    for (const auto &dir : applicationDirs()) {
        std::error_code ec;
        if (!fs::exists(dir, ec) || !fs::is_directory(dir, ec)) continue;
        auto ft = fs::last_write_time(dir, ec);
        if (ec) continue;
        long long mt = ft.time_since_epoch().count();
        auto it = m_dirMtimes.find(dir);
        if (it == m_dirMtimes.end() || it->second != mt) {
            changed = true;
            break;
        }
    }
    if (changed) {
        scan();
    }
}

const DesktopEntry *AppCatalog::findByAppId(const std::string &appId) const {
    if (appId.empty()) return nullptr;

    // 1. Exact lowercased match FIRST (critical for IDs ending in ".desktop" like org.telegram.desktop!)
    std::string rawKey = toLower(appId);
    if (auto it = m_byId.find(rawKey); it != m_byId.end()) return &m_entries[it->second];
    if (auto it = m_byWmClass.find(rawKey); it != m_byWmClass.end()) return &m_entries[it->second];

    // 2. Fallback: strip trailing ".desktop" extension (e.g. "firefox.desktop" -> "firefox")
    std::string key = toLower(stripDesktopExt(appId));
    if (key != rawKey) {
        if (auto it = m_byId.find(key); it != m_byId.end()) return &m_entries[it->second];
        if (auto it = m_byWmClass.find(key); it != m_byWmClass.end()) return &m_entries[it->second];
    }

    size_t dot = key.rfind('.');
    if (dot != std::string::npos && dot + 1 < key.size()) {
        std::string tail = key.substr(dot + 1);
        if (tail != "desktop") {
            if (auto it = m_byId.find(tail); it != m_byId.end()) return &m_entries[it->second];
            if (auto it = m_byWmClass.find(tail); it != m_byWmClass.end()) return &m_entries[it->second];
        }
    }
    return nullptr;
}

const DesktopEntry *AppCatalog::findByWindow(const std::string &appId,
                                             const std::string &resourceName,
                                             const std::string &title) const {
    if (const auto *e = findByAppId(appId)) return e;
    if (const auto *e = findByAppId(resourceName)) return e;
    if (!title.empty()) {
        std::string lt = toLower(title);
        if (auto it = m_byWmClass.find(lt); it != m_byWmClass.end()) return &m_entries[it->second];
    }
    return nullptr;
}

bool AppCatalog::matchesPinned(const std::string &pinId,
                               const std::string &appId,
                               const std::string &resourceName,
                               const std::string &title) const {
    if (looseIdMatch(pinId, appId) || looseIdMatch(pinId, resourceName)) return true;

    const DesktopEntry *pinDe = findByAppId(pinId);
    if (pinDe) {
        if (!pinDe->wm_class.empty()) {
            if (looseIdMatch(pinDe->wm_class, appId) ||
                looseIdMatch(pinDe->wm_class, resourceName) ||
                toLower(title) == pinDe->wm_class) {
                return true;
            }
        }
        if (!pinDe->icon.empty() && looseIdMatch(pinDe->icon, appId)) {
            return true;
        }
    }

    const DesktopEntry *winDe = findByWindow(appId, resourceName, title);
    if (winDe && pinDe && winDe == pinDe) return true;
    return false;
}

void AppCatalog::launch(const DesktopEntry &entry, int receiptFd) const {
    std::string desktopPath = entry.desktopPath;
    std::string cmd = cleanExecLine(entry.exec);
    if (desktopPath.empty() && cmd.empty()) return;

    std::cerr << "[liquid-dock] Launching app: " << entry.id
              << (desktopPath.empty() ? (" cmd=" + cmd) : (" desktop=" + desktopPath)) << "\n";

    pid_t pid = fork();
    if (pid == 0) {
        setsid();
        signal(SIGCHLD, SIG_DFL);
        pid_t pid2 = fork();
        if (pid2 == 0) {
            // Reset inherited ignored/custom signals so Flatpak/bwrap/Qt waitpid() never breaks with ECHILD!
            signal(SIGINT, SIG_DFL);
            signal(SIGTERM, SIG_DFL);
            signal(SIGPIPE, SIG_DFL);

            int devnull = open("/dev/null", O_RDWR);
            if (devnull >= 0) {
                dup2(devnull, STDIN_FILENO);
                dup2(devnull, STDOUT_FILENO);
                dup2(devnull, STDERR_FILENO);
                if (devnull > STDERR_FILENO) close(devnull);
            }

            // Close all leaked NVIDIA / Wayland / PipeWire FDs before exec
#ifdef __linux__
            if (close_range(3, ~0U, 0) != 0)
#endif
            {
                long maxFd = sysconf(_SC_OPEN_MAX);
                if (maxFd <= 0 || maxFd > 4096) maxFd = 1024;
                for (int fd = 3; fd < maxFd; ++fd) close(fd);
            }

            // Launch in an independent systemd user scope via gio launch (handles DBusActivatable,
            // Flatpak, Path=, and isolates app cgroup from liquid-dock.service restarts!)
            if (!desktopPath.empty()) {
                execlp("systemd-run", "systemd-run", "--user", "--scope", "--quiet", "--",
                       "gio", "launch", desktopPath.c_str(), static_cast<char *>(nullptr));
                execlp("gio", "gio", "launch", desktopPath.c_str(), static_cast<char *>(nullptr));
            }
            if (!cmd.empty()) {
                execlp("systemd-run", "systemd-run", "--user", "--scope", "--quiet", "--",
                       "/bin/sh", "-c", cmd.c_str(), static_cast<char *>(nullptr));
                execl("/bin/sh", "sh", "-c", cmd.c_str(), static_cast<char *>(nullptr));
            }
            _exit(127);
        }
        // Only the helper waits for gio. Failed launch requests stay new.
        if (pid2 > 0) {
            int status;
            pid_t done;
            do { done = waitpid(pid2, &status, 0); } while (done < 0 && errno == EINTR);
            if (done == pid2 && WIFEXITED(status) && WEXITSTATUS(status) == 0) {
                auto sent = send(receiptFd, entry.id.data(), entry.id.size(), MSG_NOSIGNAL);
                (void)sent;
            }
        }
        _exit(0);
    }
}

void AppCatalog::launchById(const std::string &appId, int receiptFd) const {
    if (const auto *e = findByAppId(appId)) {
        launch(*e, receiptFd);
    } else {
        std::cerr << "[liquid-dock] launchById failed: app not found in catalog: " << appId << "\n";
    }
}

std::string AppCatalog::resolveSingleName(const std::string &iconName) const {
    if (iconName.empty()) return {};
    std::error_code ec;
    if (iconName[0] == '/' && fs::exists(iconName, ec)) {
        return iconName;
    }

    std::vector<std::string> themes;
    if (!m_iconTheme.empty()) themes.push_back(m_iconTheme);
    if (m_iconTheme == "breeze-dark") themes.push_back("breeze");
    themes.push_back("breeze-dark");
    themes.push_back("breeze");
    themes.push_back("hicolor");
    themes.push_back("Adwaita");
    themes.push_back("AdwaitaLegacy");
    themes.push_back("Papirus-Dark");
    themes.push_back("Papirus");

    std::vector<std::string> bases;
    const char *home = std::getenv("HOME");
    if (home) {
        bases.push_back(std::string(home) + "/.local/share/icons");
        bases.push_back(std::string(home) + "/.icons");
        bases.push_back(std::string(home) + "/.local/share/flatpak/exports/share/icons");
    }
    bases.push_back("/usr/share/icons");
    bases.push_back("/usr/local/share/icons");
    bases.push_back("/var/lib/flatpak/exports/share/icons");

    static const std::vector<std::string> subdirs = {
        "apps/64", "apps/48", "apps/scalable", "apps/32", "apps/24", "apps/22", "apps/16",
        "scalable/apps", "512x512/apps", "256x256/apps", "192x192/apps",
        "128x128/apps", "128x128@2/apps", "96x96/apps", "64x64/apps", "48x48/apps", "32x32/apps",
        "categories/48", "categories/32", "categories/64",
        "preferences/48", "preferences/32", "preferences/64",
        "places/64", "places/48", "scalable/places",
        "actions/32", "status/48", "devices/48",
        "48x48/legacy", "32x32/legacy", "24x24/legacy"
    };
    static const std::vector<std::string> exts = {".svg", ".png", ".svgz"};

    for (const auto &theme : themes) {
        for (const auto &base : bases) {
            std::string themeDir = base + "/" + theme;
            if (!fs::exists(themeDir, ec)) continue;
            for (const auto &sub : subdirs) {
                for (const auto &ext : exts) {
                    std::string p = themeDir + "/" + sub + "/" + iconName + ext;
                    if (fs::exists(p, ec)) return p;
                }
            }
        }
    }

    // Fallback scan across any other installed icon themes (e.g. char-white for Discord SVG)
    for (const auto &base : bases) {
        if (!fs::exists(base, ec) || !fs::is_directory(base, ec)) continue;
        for (const auto &themeEntry : fs::directory_iterator(base, ec)) {
            if (!themeEntry.is_directory(ec)) continue;
            std::string themeDir = themeEntry.path().string();
            for (const auto &sub : subdirs) {
                for (const auto &ext : exts) {
                    std::string p = themeDir + "/" + sub + "/" + iconName + ext;
                    if (fs::exists(p, ec)) return p;
                }
            }
        }
    }

    for (const auto &ext : exts) {
        std::string p = "/usr/share/pixmaps/" + iconName + ext;
        if (fs::exists(p, ec)) return p;
    }
    if (fs::exists("/usr/share/pixmaps/" + iconName, ec)) {
        return "/usr/share/pixmaps/" + iconName;
    }
    return {};
}

std::string AppCatalog::resolveIconPath(const std::string &iconName) const {
    if (iconName.empty()) return {};
    if (std::string p = resolveSingleName(iconName); !p.empty()) return p;

    // Try lowercased
    std::string low = toLower(iconName);
    if (low != iconName) {
        if (std::string p = resolveSingleName(low); !p.empty()) return p;
    }

    // Try last dot segment (e.g. "com.discord.libdiscord" -> "libdiscord", or "discord")
    size_t dot = low.rfind('.');
    if (dot != std::string::npos && dot + 1 < low.size()) {
        std::string tail = low.substr(dot + 1);
        if (std::string p = resolveSingleName(tail); !p.empty()) return p;
        // Also try middle segment (e.g. "com.discord.libdiscord" -> "discord")
        size_t firstDot = low.find('.');
        if (firstDot != std::string::npos && firstDot < dot) {
            std::string mid = low.substr(firstDot + 1, dot - firstDot - 1);
            if (std::string p = resolveSingleName(mid); !p.empty()) return p;
        }
    }

    // Try hyphen prefix (e.g. "discord-phoenix" -> "discord")
    size_t dash = low.find('-');
    if (dash != std::string::npos && dash > 1) {
        std::string head = low.substr(0, dash);
        if (std::string p = resolveSingleName(head); !p.empty()) return p;
    }

    // Common KDE aliases
    if (low == "preferences-system") {
        if (std::string p = resolveSingleName("systemsettings"); !p.empty()) return p;
        if (std::string p = resolveSingleName("configure"); !p.empty()) return p;
    }
    return {};
}

cairo_surface_t *AppCatalog::loadIconFile(const std::string &path, int targetSize) const {
    if (path.empty()) return nullptr;
    std::string low = toLower(path);

    if (low.size() >= 4 && (low.substr(low.size() - 4) == ".svg" ||
                            (low.size() >= 5 && low.substr(low.size() - 5) == ".svgz"))) {
        GError *err = nullptr;
        RsvgHandle *handle = rsvg_handle_new_from_file(path.c_str(), &err);
        if (err) g_error_free(err);
        if (!handle) return nullptr;

        cairo_surface_t *surf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, targetSize, targetSize);
        cairo_t *cr = cairo_create(surf);
        RsvgRectangle vp{0.0, 0.0, double(targetSize), double(targetSize)};
        GError *rerr = nullptr;
        rsvg_handle_render_document(handle, cr, &vp, &rerr);
        if (rerr) g_error_free(rerr);
        cairo_destroy(cr);
        g_object_unref(handle);
        return surf;
    }

    if (low.size() >= 4 && low.substr(low.size() - 4) == ".png") {
        cairo_surface_t *src = cairo_image_surface_create_from_png(path.c_str());
        if (!src || cairo_surface_status(src) != CAIRO_STATUS_SUCCESS) {
            if (src) cairo_surface_destroy(src);
            return nullptr;
        }
        int w = cairo_image_surface_get_width(src);
        int h = cairo_image_surface_get_height(src);
        if (w <= 0 || h <= 0) {
            cairo_surface_destroy(src);
            return nullptr;
        }
        cairo_surface_t *dst = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, targetSize, targetSize);
        cairo_t *cr = cairo_create(dst);
        double scale = std::min(double(targetSize) / w, double(targetSize) / h);
        cairo_translate(cr, (targetSize - w * scale) * 0.5, (targetSize - h * scale) * 0.5);
        cairo_scale(cr, scale, scale);
        cairo_set_source_surface(cr, src, 0, 0);
        cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_BEST);
        cairo_paint(cr);
        cairo_destroy(cr);
        cairo_surface_destroy(src);
        return dst;
    }

    return nullptr;
}

cairo_surface_t *AppCatalog::makeFallbackIcon(const std::string &label, int targetSize) const {
    cairo_surface_t *surf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, targetSize, targetSize);
    cairo_t *cr = cairo_create(surf);

    double pad = targetSize * 0.09;
    double r = targetSize * 0.22;
    double x = pad, y = pad, w = targetSize - 2 * pad, h = targetSize - 2 * pad;

    cairo_new_sub_path(cr);
    cairo_arc(cr, x + w - r, y + r, r, -M_PI / 2, 0);
    cairo_arc(cr, x + w - r, y + h - r, r, 0, M_PI / 2);
    cairo_arc(cr, x + r, y + h - r, r, M_PI / 2, M_PI);
    cairo_arc(cr, x + r, y + r, r, M_PI, 3 * M_PI / 2);
    cairo_close_path(cr);

    // Muted neutral glass-tile fallback (not garish neon)
    cairo_pattern_t *pat = cairo_pattern_create_linear(0, y, 0, y + h);
    cairo_pattern_add_color_stop_rgba(pat, 0.0, 0.28, 0.30, 0.34, 0.94);
    cairo_pattern_add_color_stop_rgba(pat, 1.0, 0.16, 0.17, 0.20, 0.94);
    cairo_set_source(cr, pat);
    cairo_fill_preserve(cr);
    cairo_pattern_destroy(pat);

    cairo_set_source_rgba(cr, 1, 1, 1, 0.22);
    cairo_set_line_width(cr, 1.5);
    cairo_stroke(cr);

    std::string ch = "?";
    if (!label.empty() && g_utf8_validate(label.c_str(), -1, nullptr)) {
        char first[6];
        int len = g_unichar_to_utf8(g_unichar_toupper(g_utf8_get_char(label.c_str())), first);
        ch.assign(first, len);
    }
    cairo_select_font_face(cr, "Inter", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD);
    cairo_set_font_size(cr, targetSize * 0.42);
    cairo_text_extents_t ext{};
    cairo_text_extents(cr, ch.c_str(), &ext);
    cairo_set_source_rgba(cr, 0.94, 0.95, 0.97, 0.92);
    cairo_move_to(cr, targetSize * 0.5 - ext.width * 0.5 - ext.x_bearing,
                  targetSize * 0.5 - ext.height * 0.5 - ext.y_bearing);
    cairo_show_text(cr, ch.c_str());

    cairo_destroy(cr);
    return surf;
}

cairo_surface_t *AppCatalog::getIconSurface(const std::string &iconName, const std::string &fallbackLabel) {
    std::string cacheKey = iconName.empty() ? ("__fb_" + fallbackLabel) : iconName;
    auto it = m_iconCache.find(cacheKey);
    if (it != m_iconCache.end()) return it->second;

    constexpr int kIconTexSize = 128;
    cairo_surface_t *surf = nullptr;
    if (!iconName.empty()) {
        std::string path = resolveIconPath(iconName);
        if (!path.empty()) {
            surf = loadIconFile(path, kIconTexSize);
        }
    }
    if (!surf) {
        surf = makeFallbackIcon(fallbackLabel.empty() ? iconName : fallbackLabel, kIconTexSize);
    }

    if (m_iconCache.size() > 96) {
        clearIconCache();
    }
    m_iconCache[cacheKey] = surf;
    return surf;
}

} // namespace liquiddock
