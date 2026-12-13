#include "dock_app.h"
#include "dock_anim.h"

#include <gio/gio.h>
#include <linux/input-event-codes.h>
#include <pango/pangocairo.h>
#include <poll.h>
#include <sys/eventfd.h>
#include <sys/inotify.h>
#include <sys/mman.h>
#include <sys/timerfd.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <csignal>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <queue>
#include <sstream>
#include <unordered_set>

namespace liquiddock {

namespace {

constexpr double kMenuRowH = 28.0;
constexpr double kMenuSepH = 9.0;
constexpr double kMenuPadY = 6.0;

std::string truncateUtf8Label(const std::string &s, size_t maxChars = 42) {
    size_t count = 0;
    size_t i = 0;
    while (i < s.size()) {
        if (count == maxChars) {
            return s.substr(0, i) + "…";
        }
        unsigned char c = static_cast<unsigned char>(s[i]);
        size_t step = 1;
        if ((c & 0xE0) == 0xC0) step = 2;
        else if ((c & 0xF0) == 0xE0) step = 3;
        else if ((c & 0xF8) == 0xF0) step = 4;
        i = std::min(s.size(), i + step);
        ++count;
    }
    return s;
}

void drawRoundedRect(cairo_t *cr, double x, double y, double w, double h, double r) {
    r = std::min(r, std::min(w, h) * 0.5);
    cairo_new_sub_path(cr);
    cairo_arc(cr, x + w - r, y + r, r, -M_PI / 2, 0);
    cairo_arc(cr, x + w - r, y + h - r, r, 0, M_PI / 2);
    cairo_arc(cr, x + r, y + h - r, r, M_PI / 2, M_PI);
    cairo_arc(cr, x + r, y + r, r, M_PI, 3 * M_PI / 2);
    cairo_close_path(cr);
}

const cairo_font_options_t *cachedDockFontOptions() {
    static cairo_font_options_t *fo = []() {
        auto *o = cairo_font_options_create();
        cairo_font_options_set_antialias(o, CAIRO_ANTIALIAS_GRAY);
        cairo_font_options_set_hint_style(o, CAIRO_HINT_STYLE_SLIGHT);
        return o;
    }();
    return fo;
}

const PangoFontDescription *cachedDockFontDesc(const char *fontDesc) {
    static std::unordered_map<std::string, PangoFontDescription *> cache;
    auto it = cache.find(fontDesc);
    if (it != cache.end()) return it->second;
    PangoFontDescription *fd = pango_font_description_from_string(fontDesc);
    cache.emplace(fontDesc, fd);
    return fd;
}

void drawPangoText(cairo_t *cr, const char *text, double x, double y,
                   const char *fontDesc, double r, double g, double b, double a) {
    PangoLayout *layout = pango_cairo_create_layout(cr);
    pango_cairo_context_set_font_options(pango_layout_get_context(layout), cachedDockFontOptions());
    pango_layout_set_font_description(layout, cachedDockFontDesc(fontDesc));
    pango_layout_set_text(layout, text, -1);
    cairo_set_source_rgba(cr, r, g, b, a);
    cairo_move_to(cr, x, y);
    pango_cairo_show_layout(cr, layout);
    g_object_unref(layout);
}

void measurePangoText(cairo_t *cr, const char *text, const char *fontDesc, int &w, int &h) {
    PangoLayout *layout = pango_cairo_create_layout(cr);
    pango_layout_set_font_description(layout, cachedDockFontDesc(fontDesc));
    pango_layout_set_text(layout, text, -1);
    pango_layout_get_pixel_size(layout, &w, &h);
    g_object_unref(layout);
}

void killProcessTree(uint32_t rootPid) {
    if (rootPid <= 1) return;
    pid_t selfPid = getpid();
    if (static_cast<pid_t>(rootPid) == selfPid) return;

    auto isProtected = [&](pid_t pid) -> bool {
        if (pid <= 1 || pid == selfPid) return true;
        std::ifstream f("/proc/" + std::to_string(pid) + "/comm");
        std::string comm;
        if (std::getline(f, comm)) {
            if (comm == "liquid-dock" || comm == "liquid-clock" || comm == "liquid-notify" ||
                comm == "kwin_wayland" || comm == "plasmashell" ||
                comm == "systemd" || comm == "init") {
                return true;
            }
        }
        return false;
    };

    if (isProtected(static_cast<pid_t>(rootPid))) return;

    // 1. Build parent -> children map from /proc
    std::unordered_map<pid_t, std::vector<pid_t>> children;
    std::error_code ec;
    for (const auto &entry : std::filesystem::directory_iterator("/proc", ec)) {
        std::string name = entry.path().filename().string();
        if (name.empty() || !std::isdigit(static_cast<unsigned char>(name[0]))) continue;
        pid_t pid = 0;
        try { pid = static_cast<pid_t>(std::stoi(name)); } catch (...) { continue; }
        std::ifstream statf(entry.path() / "stat");
        std::string line;
        if (!std::getline(statf, line)) continue;
        size_t rparen = line.rfind(')');
        if (rparen == std::string::npos || rparen + 2 >= line.size()) continue;
        std::istringstream iss(line.substr(rparen + 2));
        char state = 0;
        pid_t ppid = 0;
        if (iss >> state >> ppid) {
            children[ppid].push_back(pid);
        }
    }

    // 2. BFS from rootPid to collect entire descendant process tree
    std::vector<pid_t> victims;
    std::unordered_set<pid_t> seen;
    std::queue<pid_t> q;
    q.push(static_cast<pid_t>(rootPid));
    seen.insert(static_cast<pid_t>(rootPid));
    while (!q.empty()) {
        pid_t cur = q.front();
        q.pop();
        victims.push_back(cur);
        if (auto it = children.find(cur); it != children.end()) {
            for (pid_t ch : it->second) {
                if (seen.insert(ch).second) q.push(ch);
            }
        }
    }

    // 3. If app runs in an isolated user app-*.scope cgroup (e.g. Flatpak/systemd-run), include its scope procs
    {
        std::ifstream cgf("/proc/" + std::to_string(rootPid) + "/cgroup");
        std::string line;
        while (std::getline(cgf, line)) {
            size_t pos = line.rfind(':');
            if (pos == std::string::npos) continue;
            std::string rel = line.substr(pos + 1);
            size_t slash = rel.rfind('/');
            std::string unit = (slash != std::string::npos) ? rel.substr(slash + 1) : rel;
            if (unit.rfind("app-", 0) == 0 && unit.size() > 6 &&
                unit.substr(unit.size() - 6) == ".scope" &&
                unit.find("liquid-dock") == std::string::npos &&
                unit.find("liquid-clock") == std::string::npos &&
                unit.find("plasma-") == std::string::npos) {
                std::ifstream pf("/sys/fs/cgroup" + rel + "/cgroup.procs");
                pid_t p = 0;
                while (pf >> p) {
                    if (seen.insert(p).second) victims.push_back(p);
                }
            }
        }
    }

    std::cerr << "[liquid-dock] Killing process tree for root PID " << rootPid
              << " (" << victims.size() << " procs)\n";
    for (auto it = victims.rbegin(); it != victims.rend(); ++it) {
        if (!isProtected(*it)) {
            ::kill(*it, SIGKILL);
        }
    }
}

cairo_surface_t *createIos26TintedSurface(cairo_surface_t *src, int mode,
                                          float tr, float tg, float tb, float strength) {
    if (!src || mode == 0) return nullptr;
    int w = cairo_image_surface_get_width(src);
    int h = cairo_image_surface_get_height(src);
    int sStride = cairo_image_surface_get_stride(src);
    const uint8_t *sData = cairo_image_surface_get_data(src);
    if (w <= 0 || h <= 0 || !sData) return nullptr;

    cairo_surface_t *dst = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
    if (cairo_surface_status(dst) != CAIRO_STATUS_SUCCESS) {
        cairo_surface_destroy(dst);
        return nullptr;
    }
    int dStride = cairo_image_surface_get_stride(dst);
    uint8_t *dData = cairo_image_surface_get_data(dst);

    auto smoothstep = [](float e0, float e1, float x) {
        float t = std::clamp((x - e0) / (e1 - e0), 0.0f, 1.0f);
        return t * t * (3.0f - 2.0f * t);
    };

    float str = std::clamp(strength, 0.0f, 1.0f);
    float tLum = 0.2126f * tr + 0.7152f * tg + 0.0722f * tb;
    float effR = tLum + (tr - tLum) * str;
    float effG = tLum + (tg - tLum) * str;
    float effB = tLum + (tb - tLum) * str;

    for (int y = 0; y < h; ++y) {
        const uint8_t *sr = sData + static_cast<size_t>(y) * sStride;
        uint8_t *dr = dData + static_cast<size_t>(y) * dStride;
        for (int x = 0; x < w; ++x) {
            uint8_t b8 = sr[x * 4 + 0];
            uint8_t g8 = sr[x * 4 + 1];
            uint8_t r8 = sr[x * 4 + 2];
            uint8_t a8 = sr[x * 4 + 3];
            if (a8 == 0) {
                dr[x * 4 + 0] = dr[x * 4 + 1] = dr[x * 4 + 2] = dr[x * 4 + 3] = 0;
                continue;
            }
            float a = a8 / 255.0f;
            float invA = 1.0f / a;
            float r = std::clamp((r8 / 255.0f) * invA, 0.0f, 1.0f);
            float g = std::clamp((g8 / 255.0f) * invA, 0.0f, 1.0f);
            float b = std::clamp((b8 / 255.0f) * invA, 0.0f, 1.0f);

            float lum = 0.2126f * r + 0.7152f * g + 0.0722f * b;
            float chroma = std::max({r, g, b}) - std::min({r, g, b});

            float nr = 0.0f, ng = 0.0f, nb = 0.0f, na = a;
            if (mode == 1) {
                float t = std::clamp(lum * 0.90f + chroma * 0.16f, 0.0f, 1.0f);
                float darkR = 0.06f + effR * 0.11f;
                float darkG = 0.065f + effG * 0.11f;
                float darkB = 0.08f + effB * 0.11f;
                float midR = effR * 0.96f;
                float midG = effG * 0.96f;
                float midB = effB * 0.96f;
                float hiR = effR + (1.0f - effR) * 0.54f;
                float hiG = effG + (1.0f - effG) * 0.54f;
                float hiB = effB + (1.0f - effB) * 0.54f;

                if (t < 0.56f) {
                    float k = smoothstep(0.04f, 0.56f, t);
                    nr = darkR + (midR - darkR) * k;
                    ng = darkG + (midG - darkG) * k;
                    nb = darkB + (midB - darkB) * k;
                } else {
                    float k = (t - 0.56f) / 0.44f;
                    nr = midR + (hiR - midR) * k;
                    ng = midG + (hiG - midG) * k;
                    nb = midB + (hiB - midB) * k;
                }
            } else {
                float t = std::clamp(lum * 0.85f + chroma * 0.20f, 0.0f, 1.0f);
                float pt = std::pow(t, 0.76f);
                float baseR = 0.16f + (0.97f - 0.16f) * pt;
                float baseG = 0.17f + (0.98f - 0.17f) * pt;
                float baseB = 0.19f + (1.00f - 0.19f) * pt;
                nr = baseR * (0.80f + 0.20f * effR);
                ng = baseG * (0.80f + 0.20f * effG);
                nb = baseB * (0.80f + 0.20f * effB);
                float glassAlpha = 0.34f + 0.62f * std::pow(t, 0.62f);
                na = a * (1.0f - str * (1.0f - glassAlpha));
            }

            dr[x * 4 + 3] = static_cast<uint8_t>(std::clamp(std::round(na * 255.0f), 0.0f, 255.0f));
            dr[x * 4 + 2] = static_cast<uint8_t>(std::clamp(std::round(nr * na * 255.0f), 0.0f, 255.0f));
            dr[x * 4 + 1] = static_cast<uint8_t>(std::clamp(std::round(ng * na * 255.0f), 0.0f, 255.0f));
            dr[x * 4 + 0] = static_cast<uint8_t>(std::clamp(std::round(nb * na * 255.0f), 0.0f, 255.0f));
        }
    }
    cairo_surface_mark_dirty(dst);
    return dst;
}

void drawSearchLauncherIcon(cairo_t *cr, double cx, double cy, double size, double alpha,
                            int tintMode, float tr, float tg, float tb, float tintStrength) {
    cairo_save(cr);
    double r = size * 0.24;
    double x = cx - size * 0.44;
    double y = cy - size * 0.44;
    double w = size * 0.88;
    double h = size * 0.88;

    double str = std::clamp(double(tintStrength), 0.0, 1.0);
    double bgAlphaTop = 0.94, bgAlphaBot = 0.96;
    double topR = 0.27, topG = 0.28, topB = 0.32;
    double botR = 0.13, botG = 0.14, botB = 0.17;
    double cellRCol = 0.96, cellGCol = 0.97, cellBCol = 0.99;

    if (tintMode == 1) {
        topR = topR * (1.0 - str) + (0.10 + tr * 0.16) * str;
        topG = topG * (1.0 - str) + (0.11 + tg * 0.16) * str;
        topB = topB * (1.0 - str) + (0.13 + tb * 0.16) * str;
        botR = botR * (1.0 - str) + (0.06 + tr * 0.09) * str;
        botG = botG * (1.0 - str) + (0.065 + tg * 0.09) * str;
        botB = botB * (1.0 - str) + (0.08 + tb * 0.09) * str;
        cellRCol = cellRCol * (1.0 - str) + (tr * 0.85 + 0.15) * str;
        cellGCol = cellGCol * (1.0 - str) + (tg * 0.85 + 0.15) * str;
        cellBCol = cellBCol * (1.0 - str) + (tb * 0.85 + 0.15) * str;
    } else if (tintMode == 2) {
        bgAlphaTop = 0.94 * (1.0 - str) + 0.38 * str;
        bgAlphaBot = 0.96 * (1.0 - str) + 0.26 * str;
        topR = topR * (1.0 - str) + (0.72 * (0.85 + 0.15 * tr)) * str;
        topG = topG * (1.0 - str) + (0.76 * (0.85 + 0.15 * tg)) * str;
        topB = topB * (1.0 - str) + (0.82 * (0.85 + 0.15 * tb)) * str;
        botR = botR * (1.0 - str) + (0.45 * (0.85 + 0.15 * tr)) * str;
        botG = botG * (1.0 - str) + (0.48 * (0.85 + 0.15 * tg)) * str;
        botB = botB * (1.0 - str) + (0.54 * (0.85 + 0.15 * tb)) * str;
    }

    drawRoundedRect(cr, x, y, w, h, r);
    cairo_pattern_t *bg = cairo_pattern_create_linear(0, y, 0, y + h);
    cairo_pattern_add_color_stop_rgba(bg, 0.0, topR, topG, topB, bgAlphaTop * alpha);
    cairo_pattern_add_color_stop_rgba(bg, 1.0, botR, botG, botB, bgAlphaBot * alpha);
    cairo_set_source(cr, bg);
    cairo_fill_preserve(cr);
    cairo_pattern_destroy(bg);

    cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.24 * alpha);
    cairo_set_line_width(cr, 1.1);
    cairo_stroke(cr);

    double gridSpan = size * 0.46;
    double gap = size * 0.065;
    double cell = (gridSpan - gap * 2.0) / 3.0;
    double cellR = cell * 0.30;
    double gx0 = cx - gridSpan * 0.5;
    double gy0 = cy - gridSpan * 0.5;

    for (int row = 0; row < 3; ++row) {
        double shade = 1.0 - row * 0.05;
        cairo_set_source_rgba(cr, cellRCol * shade, cellGCol * shade, cellBCol * shade, 0.95 * alpha);
        for (int col = 0; col < 3; ++col) {
            double rx = gx0 + col * (cell + gap);
            double ry = gy0 + row * (cell + gap);
            drawRoundedRect(cr, rx, ry, cell, cell, cellR);
            cairo_fill(cr);
        }
    }
    cairo_restore(cr);
}

static const wl_registry_listener kRegistryListener = {
    .global = [](void *data, wl_registry *, uint32_t name, const char *iface, uint32_t ver) {
        static_cast<DockApp *>(data)->onRegistryGlobal(name, iface, ver);
    },
    .global_remove = [](void *, wl_registry *, uint32_t) {}
};

static const wl_output_listener kOutputListener = {
    .geometry = [](void *, wl_output *, int32_t, int32_t, int32_t, int32_t, int32_t,
                   const char *, const char *, int32_t) {},
    .mode = [](void *data, wl_output *, uint32_t flags, int32_t width, int32_t height, int32_t refresh) {
        if (flags & WL_OUTPUT_MODE_CURRENT) {
            static_cast<DockApp *>(data)->onOutputMode(width, height, refresh);
        }
    },
    .done = [](void *, wl_output *) {},
    .scale = [](void *, wl_output *, int32_t) {},
    .name = [](void *, wl_output *, const char *) {},
    .description = [](void *, wl_output *, const char *) {},
};

static const xdg_wm_base_listener kXdgWmBaseListener = {
    .ping = [](void *, xdg_wm_base *wm, uint32_t serial) {
        xdg_wm_base_pong(wm, serial);
    }
};

static const zwlr_layer_surface_v1_listener kLayerSurfaceListener = {
    .configure = [](void *data, zwlr_layer_surface_v1 *, uint32_t serial, uint32_t w, uint32_t h) {
        static_cast<DockApp *>(data)->onLayerConfigure(serial, w, h);
    },
    .closed = [](void *data, zwlr_layer_surface_v1 *) {
        static_cast<DockApp *>(data)->onLayerClosed();
    }
};

static const zwlr_layer_surface_v1_listener kPeekShieldLayerListener = {
    .configure = [](void *data, zwlr_layer_surface_v1 *, uint32_t serial, uint32_t w, uint32_t h) {
        static_cast<DockApp *>(data)->onPeekShieldConfigure(serial, w, h);
    },
    .closed = [](void *data, zwlr_layer_surface_v1 *) {
        static_cast<DockApp *>(data)->onPeekShieldClosed();
    }
};

static const wl_callback_listener kFrameListener = {
    .done = [](void *data, wl_callback *, uint32_t) {
        static_cast<DockApp *>(data)->onFrameDone();
    }
};

static const wl_pointer_listener kPointerListener = {
    .enter = [](void *data, wl_pointer *, uint32_t serial, wl_surface *surface, wl_fixed_t sx, wl_fixed_t sy) {
        static_cast<DockApp *>(data)->onPointerEnter(serial, surface, wl_fixed_to_double(sx), wl_fixed_to_double(sy));
    },
    .leave = [](void *data, wl_pointer *, uint32_t, wl_surface *surface) {
        static_cast<DockApp *>(data)->onPointerLeave(surface);
    },
    .motion = [](void *data, wl_pointer *, uint32_t, wl_fixed_t sx, wl_fixed_t sy) {
        static_cast<DockApp *>(data)->onPointerMotion(wl_fixed_to_double(sx), wl_fixed_to_double(sy));
    },
    .button = [](void *data, wl_pointer *, uint32_t serial, uint32_t, uint32_t button, uint32_t state) {
        static_cast<DockApp *>(data)->onPointerButton(serial, button, state);
    },
    .axis = [](void *data, wl_pointer *, uint32_t, uint32_t axis, wl_fixed_t value) {
        static_cast<DockApp *>(data)->onPointerAxis(axis, wl_fixed_to_double(value));
    },
    .frame = [](void *, wl_pointer *) {},
    .axis_source = [](void *, wl_pointer *, uint32_t) {},
    .axis_stop = [](void *, wl_pointer *, uint32_t, uint32_t) {},
    .axis_discrete = [](void *, wl_pointer *, uint32_t, int32_t) {},
    .axis_value120 = [](void *, wl_pointer *, uint32_t, int32_t) {},
    .axis_relative_direction = [](void *, wl_pointer *, uint32_t, uint32_t) {},
};

static const wl_keyboard_listener kKeyboardListener = {
    .keymap = [](void *data, wl_keyboard *, uint32_t format, int32_t fd, uint32_t size) {
        static_cast<DockApp *>(data)->onKeyboardKeymap(format, fd, size);
    },
    .enter = [](void *data, wl_keyboard *, uint32_t, wl_surface *surface, wl_array *) {
        static_cast<DockApp *>(data)->onKeyboardEnter(surface);
    },
    .leave = [](void *data, wl_keyboard *, uint32_t, wl_surface *surface) {
        static_cast<DockApp *>(data)->onKeyboardLeave(surface);
    },
    .key = [](void *data, wl_keyboard *, uint32_t, uint32_t, uint32_t key, uint32_t state) {
        static_cast<DockApp *>(data)->onKeyboardKey(key, state);
    },
    .modifiers = [](void *data, wl_keyboard *, uint32_t, uint32_t dep, uint32_t lat, uint32_t loc, uint32_t grp) {
        static_cast<DockApp *>(data)->onKeyboardModifiers(dep, lat, loc, grp);
    },
    .repeat_info = [](void *, wl_keyboard *, int32_t, int32_t) {},
};

static const wl_seat_listener kSeatListener = {
    .capabilities = [](void *data, wl_seat *, uint32_t caps) {
        static_cast<DockApp *>(data)->onSeatCapabilities(caps);
    },
    .name = [](void *, wl_seat *, const char *) {}
};

static const org_kde_plasma_window_management_listener kWinMgmtListener = {
    .show_desktop_changed = [](void *data, org_kde_plasma_window_management *, uint32_t state) {
        static_cast<DockApp *>(data)->onShowDesktopChanged(state);
    },
    .window = [](void *, org_kde_plasma_window_management *, uint32_t) {},
    .stacking_order_changed = [](void *, org_kde_plasma_window_management *, wl_array *) {},
    .stacking_order_uuid_changed = [](void *data, org_kde_plasma_window_management *, const char *uuids) {
        static_cast<DockApp *>(data)->onStackingOrderChanged(uuids);
    },
    .window_with_uuid = [](void *data, org_kde_plasma_window_management *, uint32_t id, const char *uuid) {
        static_cast<DockApp *>(data)->onPlasmaWindowWithUuid(id, uuid);
    }
};

} // namespace

DockApp::DockApp() {
    m_lastFrameTime = std::chrono::steady_clock::now();
    m_lastHeartbeatTime = m_lastFrameTime;
}

DockApp::~DockApp() {
    shutdownMetaShortcutWatcher();
    exitFullscreenPeek(false);
    m_preview.closeImmediate();
    m_backdrop.shutdown();
    m_launcher.closeImmediate();
    m_dockSettings.close();
    if (m_xkbState) xkb_state_unref(m_xkbState);
    if (m_xkbKeymap) xkb_keymap_unref(m_xkbKeymap);
    if (m_xkbCtx) xkb_context_unref(m_xkbCtx);
    if (m_keyboard) wl_keyboard_destroy(m_keyboard);
    if (m_previewOpenTimerFd >= 0) close(m_previewOpenTimerFd);
    if (m_previewCloseTimerFd >= 0) close(m_previewCloseTimerFd);
    if (m_hideTimerFd >= 0) close(m_hideTimerFd);
    if (m_timerFd >= 0) close(m_timerFd);
    if (m_inotifyFd >= 0) close(m_inotifyFd);
    if (m_metaEventFd >= 0) close(m_metaEventFd);
    for (auto &[uuid, win] : m_windows) {
        if (win && win->handle) org_kde_plasma_window_destroy(win->handle);
    }
    m_windows.clear();
    if (m_frameCallback) wl_callback_destroy(m_frameCallback);
    clearTintedIconCache();
    m_glassRenderer.shutdown();
    if (m_uiSurface) cairo_surface_destroy(m_uiSurface);
    if (m_cursorSurface) wl_surface_destroy(m_cursorSurface);
    if (m_cursorTheme) wl_cursor_theme_destroy(m_cursorTheme);
    if (m_layerSurface) zwlr_layer_surface_v1_destroy(m_layerSurface);
    if (m_surface) wl_surface_destroy(m_surface);
    if (m_pointer) wl_pointer_destroy(m_pointer);
    if (m_seat) wl_seat_destroy(m_seat);
    if (m_output) wl_output_destroy(m_output);
    if (m_screencast) zkde_screencast_unstable_v1_destroy(m_screencast);
    if (m_winMgmt) org_kde_plasma_window_management_destroy(m_winMgmt);
    if (m_xdgWmBase) xdg_wm_base_destroy(m_xdgWmBase);
    if (m_layerShell) zwlr_layer_shell_v1_destroy(m_layerShell);
    if (m_shm) wl_shm_destroy(m_shm);
    if (m_compositor) wl_compositor_destroy(m_compositor);
    if (m_registry) wl_registry_destroy(m_registry);
    if (m_display) wl_display_disconnect(m_display);
    if (m_glassState) {
        m_glassState->enabled = 0;
        unmapGlassState(m_glassState);
        m_glassState = nullptr;
    }
}

RectI DockApp::launcherScreenRect(int lw, int lh) const {
    int edge = launcherEdgeMargin();
    switch (m_config.position) {
        case DockPosition::Bottom:
            return RectI{(m_screenW - lw) / 2, m_screenH - lh - edge, lw, lh};
        case DockPosition::Top:
            return RectI{(m_screenW - lw) / 2, edge, lw, lh};
        case DockPosition::Left:
            return RectI{edge, (m_screenH - lh) / 2, lw, lh};
        case DockPosition::Right:
            return RectI{m_screenW - lw - edge, (m_screenH - lh) / 2, lw, lh};
    }
    return RectI{(m_screenW - lw) / 2, m_screenH - lh - edge, lw, lh};
}

int DockApp::findItemIndexById(const std::string &id) const {
    if (id.empty()) return -1;
    for (size_t i = 0; i < m_items.size(); ++i) {
        if (m_items[i].id == id) return static_cast<int>(i);
    }
    return -1;
}

void DockApp::onRegistryGlobal(uint32_t name, const char *interface, uint32_t version) {
    if (std::strcmp(interface, wl_compositor_interface.name) == 0) {
        m_compositor = static_cast<wl_compositor *>(
            wl_registry_bind(m_registry, name, &wl_compositor_interface, std::min(version, 4u)));
    } else if (std::strcmp(interface, wl_shm_interface.name) == 0) {
        m_shm = static_cast<wl_shm *>(
            wl_registry_bind(m_registry, name, &wl_shm_interface, 1));
    } else if (std::strcmp(interface, wl_seat_interface.name) == 0) {
        m_seat = static_cast<wl_seat *>(
            wl_registry_bind(m_registry, name, &wl_seat_interface, std::min(version, 7u)));
        wl_seat_add_listener(m_seat, &kSeatListener, this);
    } else if (std::strcmp(interface, wl_output_interface.name) == 0 && !m_output) {
        m_output = static_cast<wl_output *>(
            wl_registry_bind(m_registry, name, &wl_output_interface, std::min(version, 4u)));
        wl_output_add_listener(m_output, &kOutputListener, this);
    } else if (std::strcmp(interface, zwlr_layer_shell_v1_interface.name) == 0) {
        m_layerShellVersion = std::min(version, 4u);
        m_layerShell = static_cast<zwlr_layer_shell_v1 *>(
            wl_registry_bind(m_registry, name, &zwlr_layer_shell_v1_interface, m_layerShellVersion));
    } else if (std::strcmp(interface, xdg_wm_base_interface.name) == 0) {
        m_xdgWmBase = static_cast<xdg_wm_base *>(
            wl_registry_bind(m_registry, name, &xdg_wm_base_interface, std::min(version, 6u)));
        xdg_wm_base_add_listener(m_xdgWmBase, &kXdgWmBaseListener, this);
    } else if (std::strcmp(interface, org_kde_plasma_window_management_interface.name) == 0) {
        m_winMgmtVersion = std::min(version, 16u);
        m_winMgmt = static_cast<org_kde_plasma_window_management *>(
            wl_registry_bind(m_registry, name, &org_kde_plasma_window_management_interface, m_winMgmtVersion));
        org_kde_plasma_window_management_add_listener(m_winMgmt, &kWinMgmtListener, this);
    } else if (std::strcmp(interface, zkde_screencast_unstable_v1_interface.name) == 0) {
        m_screencast = static_cast<zkde_screencast_unstable_v1 *>(
            wl_registry_bind(m_registry, name, &zkde_screencast_unstable_v1_interface, std::min(version, 5u)));
    }
}

void DockApp::onOutputMode(int width, int height, int refreshMhz) {
    if (width > 0 && height > 0) {
        m_screenW = width;
        m_screenH = height;
        if (refreshMhz > 0) {
            m_screenRefreshHz = std::clamp((refreshMhz + 500) / 1000, 30, 360);
        }
        std::cerr << "[liquid-dock] Output mode: " << m_screenW << "x" << m_screenH
                  << " @ " << m_screenRefreshHz << " Hz\n";
        m_backdrop.setMaxFps(effectiveBackdropFps());
        updateCaptureGeometry();
        int cw = std::max(440, static_cast<int>(m_config.clock_size * (m_config.clock_show_seconds ? 6.4f : 4.8f)));
        int ch = static_cast<int>(m_config.clock_size * 1.45f + m_config.clock_date_size * 2.2f + 46.0f);
        int cy = std::max(12, static_cast<int>(m_screenH * m_config.clock_y_ratio - ch * 0.45f));
        m_backdrop.setClockSampleRect(RectI{(m_screenW - cw) / 2, cy, cw, ch});
        updateFullscreenState();
    }
}

void DockApp::onSeatCapabilities(uint32_t caps) {
    if ((caps & WL_SEAT_CAPABILITY_POINTER) && !m_pointer) {
        m_pointer = wl_seat_get_pointer(m_seat);
        wl_pointer_add_listener(m_pointer, &kPointerListener, this);
    } else if (!(caps & WL_SEAT_CAPABILITY_POINTER) && m_pointer) {
        wl_pointer_destroy(m_pointer);
        m_pointer = nullptr;
    }
    if ((caps & WL_SEAT_CAPABILITY_KEYBOARD) && !m_keyboard) {
        m_keyboard = wl_seat_get_keyboard(m_seat);
        wl_keyboard_add_listener(m_keyboard, &kKeyboardListener, this);
    } else if (!(caps & WL_SEAT_CAPABILITY_KEYBOARD) && m_keyboard) {
        wl_keyboard_destroy(m_keyboard);
        m_keyboard = nullptr;
    }
}

void DockApp::onKeyboardKeymap(uint32_t format, int fd, uint32_t size) {
    if (format != WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1 || fd < 0) {
        if (fd >= 0) close(fd);
        return;
    }
    char *map = static_cast<char *>(mmap(nullptr, size, PROT_READ, MAP_PRIVATE, fd, 0));
    close(fd);
    if (map == MAP_FAILED) return;

    if (!m_xkbCtx) m_xkbCtx = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
    if (m_xkbState) { xkb_state_unref(m_xkbState); m_xkbState = nullptr; }
    if (m_xkbKeymap) { xkb_keymap_unref(m_xkbKeymap); m_xkbKeymap = nullptr; }

    m_xkbKeymap = xkb_keymap_new_from_string(m_xkbCtx, map, XKB_KEYMAP_FORMAT_TEXT_V1, XKB_KEYMAP_COMPILE_NO_FLAGS);
    munmap(map, size);
    if (m_xkbKeymap) {
        m_xkbState = xkb_state_new(m_xkbKeymap);
    }
}

void DockApp::onKeyboardModifiers(uint32_t depressed, uint32_t latched, uint32_t locked, uint32_t group) {
    if (m_xkbState) {
        xkb_state_update_mask(m_xkbState, depressed, latched, locked, 0, 0, group);
    }
}

void DockApp::onKeyboardEnter(wl_surface *) {}

void DockApp::onKeyboardLeave(wl_surface *surface) {
    if (surface == m_surface && m_menuOpen) {
        closeContextMenu();
        wakeRender();
    }
    if (m_launcher.isOpen() && surface == m_launcher.surface()) {
        m_launcher.requestClose();
    }
}

void DockApp::onKeyboardKey(uint32_t key, uint32_t state) {
    if (state != WL_KEYBOARD_KEY_STATE_PRESSED || !m_xkbState) return;
    xkb_keycode_t kc = key + 8;
    xkb_keysym_t sym = xkb_state_key_get_one_sym(m_xkbState, kc);
    if (m_menuOpen && sym == XKB_KEY_Escape) {
        closeContextMenu();
        wakeRender();
        return;
    }
    if (m_launcher.isOpen()) {
        bool ctrlHeld = xkb_state_mod_name_is_active(m_xkbState, XKB_MOD_NAME_CTRL, XKB_STATE_MODS_EFFECTIVE) > 0;
        char utf8[32] = {};
        xkb_state_key_get_utf8(m_xkbState, kc, utf8, sizeof(utf8));
        m_launcher.onKey(sym, utf8, ctrlHeld);
        return;
    }
    if (m_fullscreenPeek && sym == XKB_KEY_Escape) {
        exitFullscreenPeek(true);
        return;
    }
}

void DockApp::onPointerAxis(uint32_t axis, double value) {
    if (axis != WL_POINTER_AXIS_VERTICAL_SCROLL) return;
    if (m_launcher.isOpen() && m_pointerSurface == m_launcher.surface()) {
        m_launcher.onPointerAxis(value);
        return;
    }
    if (m_preview.isOpen() && m_pointerSurface == m_preview.surface()) {
        m_preview.onPointerAxis(value);
        return;
    }
    if (m_pointerSurface == m_surface && m_hoveredIdx >= 0 &&
        m_hoveredIdx < static_cast<int>(m_items.size()) &&
        m_items[m_hoveredIdx].windowUuids.size() >= 2) {
        auto now = std::chrono::steady_clock::now();
        if (std::chrono::duration_cast<std::chrono::milliseconds>(now - m_lastScrollCycleTime).count() < 140) {
            return;
        }
        m_lastScrollCycleTime = now;
        std::unordered_map<std::string, WindowLogicInfo> winMap;
        winMap.reserve(m_windows.size());
        for (const auto &[uuid, wp] : m_windows) {
            if (wp) winMap[uuid] = wp->toLogicInfo();
        }
        std::string nextUuid = pickNextCycledWindowUuid(
            m_items[m_hoveredIdx].windowUuids, winMap, (value > 0.0) ? 1 : -1);
        if (!nextUuid.empty()) {
            activateWindowByUuid(nextUuid);
        }
    }
}

void DockApp::onStackingOrderChanged(const char *uuids) {
    m_stackingOrder.clear();
    if (uuids) {
        std::stringstream ss(uuids);
        std::string tok;
        while (std::getline(ss, tok, ';')) {
            if (!tok.empty()) m_stackingOrder.push_back(tok);
        }
    }
    // Keep fullscreen/occlusion and backdrop Z-order in exact sync with compositor stacking order
    updateFullscreenState();
    updateBackdropOverlayWindow();
}

void DockApp::onPlasmaWindowWithUuid(uint32_t id, const char *uuidStr) {
    if (!m_winMgmt || !uuidStr || uuidStr[0] == '\0') return;
    std::string uuid(uuidStr);
    if (m_windows.count(uuid)) return;

    auto win = std::make_unique<ManagedWindow>();
    win->owner = this;
    win->internalId = id;
    win->uuid = uuid;
    win->ready = (m_winMgmtVersion < 4);
    win->handle = org_kde_plasma_window_management_get_window_by_uuid(m_winMgmt, uuid.c_str());

    static const org_kde_plasma_window_listener kListener = {
        .title_changed = [](void *data, org_kde_plasma_window *, const char *title) {
            auto *w = static_cast<ManagedWindow *>(data);
            w->title = title ? title : "";
            if (w->ready) w->owner->onManagedWindowChanged();
        },
        .app_id_changed = [](void *data, org_kde_plasma_window *, const char *appId) {
            auto *w = static_cast<ManagedWindow *>(data);
            w->appId = appId ? appId : "";
            if (w->ready) w->owner->onManagedWindowChanged();
        },
        .state_changed = [](void *data, org_kde_plasma_window *, uint32_t flags) {
            auto *w = static_cast<ManagedWindow *>(data);
            w->state = flags;
            if (w->ready) w->owner->onManagedWindowChanged();
        },
        .virtual_desktop_changed = [](void *, org_kde_plasma_window *, int32_t) {},
        .themed_icon_name_changed = [](void *data, org_kde_plasma_window *, const char *name) {
            auto *w = static_cast<ManagedWindow *>(data);
            w->iconName = name ? name : "";
            if (w->ready) w->owner->onManagedWindowChanged();
        },
        .unmapped = [](void *data, org_kde_plasma_window *) {
            auto *w = static_cast<ManagedWindow *>(data);
            std::string u = w->uuid;
            DockApp *app = w->owner;
            app->onManagedWindowUnmapped(u);
        },
        .initial_state = [](void *data, org_kde_plasma_window *) {
            auto *w = static_cast<ManagedWindow *>(data);
            w->ready = true;
            w->owner->onManagedWindowChanged();
        },
        .parent_window = [](void *data, org_kde_plasma_window *, org_kde_plasma_window *parent) {
            auto *w = static_cast<ManagedWindow *>(data);
            w->hasParent = (parent != nullptr);
            if (w->ready) w->owner->onManagedWindowChanged();
        },
        .geometry = [](void *data, org_kde_plasma_window *, int32_t x, int32_t y, uint32_t wVal, uint32_t hVal) {
            auto *w = static_cast<ManagedWindow *>(data);
            w->geo = RectI{x, y, static_cast<int>(wVal), static_cast<int>(hVal)};
            if (w->ready) w->owner->onManagedWindowGeometryChanged();
        },
        .icon_changed = [](void *, org_kde_plasma_window *) {},
        .pid_changed = [](void *data, org_kde_plasma_window *, uint32_t pid) {
            auto *w = static_cast<ManagedWindow *>(data);
            w->pid = pid;
        },
        .virtual_desktop_entered = [](void *, org_kde_plasma_window *, const char *) {},
        .virtual_desktop_left = [](void *, org_kde_plasma_window *, const char *) {},
        .application_menu = [](void *, org_kde_plasma_window *, const char *, const char *) {},
        .activity_entered = [](void *, org_kde_plasma_window *, const char *) {},
        .activity_left = [](void *, org_kde_plasma_window *, const char *) {},
        .resource_name_changed = [](void *data, org_kde_plasma_window *, const char *rn) {
            auto *w = static_cast<ManagedWindow *>(data);
            w->resourceName = rn ? rn : "";
            if (w->ready) w->owner->onManagedWindowChanged();
        },
    };
    org_kde_plasma_window_add_listener(win->handle, &kListener, win.get());
    m_windows[uuid] = std::move(win);
}

void DockApp::onManagedWindowUnmapped(const std::string &uuid) {
    auto it = m_windows.find(uuid);
    if (it != m_windows.end()) {
        if (it->second && it->second->handle) {
            org_kde_plasma_window_destroy(it->second->handle);
        }
        m_windows.erase(it);
        onManagedWindowChanged();
    }
}

void DockApp::onShowDesktopChanged(uint32_t state) {
    bool showing = (state != 0);
    if (showing != m_showingDesktop) {
        m_showingDesktop = showing;
        if (showing) {
            disarmHideGraceTimer();
            if (m_fullscreenPeek) exitFullscreenPeek(false);
        }
        updateFullscreenState();
        rebuildItems();
        updateBackdropOverlayWindow();
        wakeRender();
    }
}

void DockApp::updateFullscreenState() {
    std::vector<WindowLogicInfo> infos;
    infos.reserve(m_windows.size());
    for (const auto &[uuid, w] : m_windows) {
        if (w) infos.push_back(w->toLogicInfo());
    }

    ScreenOcclusionState occ = computeScreenOcclusion(
        infos, m_stackingOrder, m_showingDesktop, m_screenW, m_screenH);

    m_fullscreenUuid = occ.fullscreenUuid;

    // If fullscreen ended (game closed, minimized, or user switched to another app), exit peek automatically
    if (m_fullscreenPeek && !occ.fullscreenActive) {
        m_fullscreenActive = false;
        m_maximizedActive = occ.maximizedActive;
        exitFullscreenPeek(false);
        return;
    }

    if (occ.fullscreenActive != m_fullscreenActive || occ.maximizedActive != m_maximizedActive) {
        m_fullscreenActive = occ.fullscreenActive;
        m_maximizedActive = occ.maximizedActive;

        if (m_fullscreenActive && m_config.hide_on_fullscreen && !m_fullscreenPeek) {
            disarmHideGraceTimer();
            disarmPreviewOpenTimer();
            disarmPreviewCloseTimer();
            if (m_preview.isOpen()) m_preview.requestClose();
            m_pressedId.clear();
            m_hoveredIdx = -1;
            if (m_menuOpen) closeContextMenu();
            if (m_launcher.isOpen()) m_launcher.requestClose();
        }

        // CRITICAL: Always apply and commit input region immediately when occlusion mode flips
        // (e.g. fullscreen -> maximized while visibility == 0, otherwise the surface stays click-through!)
        bool inputChanged = updateInputRegion();
        if (inputChanged && m_surface && isDockHidden() && m_hiddenCleared) {
            wl_surface_commit(m_surface);
            if (m_display) wl_display_flush(m_display);
        }

        wakeRender();
    }
}

void DockApp::onManagedWindowGeometryChanged() {
    updateFullscreenState();
    updateBackdropOverlayWindow();
}

void DockApp::onManagedWindowChanged() {
    updateFullscreenState();
    rebuildItems();
    refreshOpenPreview();
    reconfigureLayerSurface();
    updateBackdropOverlayWindow();
    wakeRender();
}

bool DockApp::init() {
    m_config = loadConfig();
    m_glassState = mapGlassState(true);
    if (m_glassState) {
        m_lastHeartbeat = m_glassState->kwin_heartbeat.load(std::memory_order_relaxed);
    }

    m_display = wl_display_connect(nullptr);
    if (!m_display) {
        std::cerr << "[liquid-dock] Failed to connect to Wayland display\n";
        return false;
    }

    m_registry = wl_display_get_registry(m_display);
    wl_registry_add_listener(m_registry, &kRegistryListener, this);
    wl_display_roundtrip(m_display);
    wl_display_roundtrip(m_display);

    if (!m_compositor || !m_shm || !m_layerShell) {
        std::cerr << "[liquid-dock] Missing required Wayland globals\n";
        return false;
    }

    setupInotify();
    setupClockTimer();
    setupHideGraceTimer();
    setupPreviewTimers();
    initCursor();
    setupMetaShortcutWatcher();
    updateFullscreenState();
    rebuildItems();
    m_itemsInitialized = true;
    createLayerSurface();

    if (!m_glassRenderer.init(m_display, m_surface, m_surfaceW, m_surfaceH)) {
        std::cerr << "[liquid-dock] Failed to initialize Vulkan Liquid Glass renderer\n";
        return false;
    }

    if (m_screencast) {
        m_backdrop.init(m_screencast, m_screenW, m_screenH, effectiveBackdropFps());
        updateCaptureGeometry();
        int cw = std::max(440, static_cast<int>(m_config.clock_size * (m_config.clock_show_seconds ? 6.4f : 4.8f)));
        int ch = static_cast<int>(m_config.clock_size * 1.45f + m_config.clock_date_size * 2.2f + 46.0f);
        int cy = std::max(12, static_cast<int>(m_screenH * m_config.clock_y_ratio - ch * 0.45f));
        m_backdrop.setClockSampleRect(RectI{(m_screenW - cw) / 2, cy, cw, ch});
    }

    wl_display_roundtrip(m_display);
    return true;
}

void DockApp::setupInotify() {
    m_inotifyFd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    if (m_inotifyFd >= 0) {
        m_inotifyWd = inotify_add_watch(m_inotifyFd, configDirPath().c_str(),
                                        IN_CLOSE_WRITE | IN_MOVED_TO);
    }
}

void DockApp::setupClockTimer() {
    m_timerFd = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);
    if (m_timerFd >= 0) {
        itimerspec ts{};
        ts.it_value.tv_sec = 0;
        ts.it_value.tv_nsec = 250000000;
        ts.it_interval.tv_sec = 0;
        ts.it_interval.tv_nsec = 250000000;
        timerfd_settime(m_timerFd, 0, &ts, nullptr);
    }
}

void DockApp::setupHideGraceTimer() {
    m_hideTimerFd = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);
}

void DockApp::armHideGraceTimer() {
    m_hideGraceActive = true;
    if (m_hideTimerFd >= 0) {
        itimerspec ts{};
        ts.it_value.tv_sec = 0;
        ts.it_value.tv_nsec = 150000000; // 150ms smooth grace delay before auto-hiding
        timerfd_settime(m_hideTimerFd, 0, &ts, nullptr);
    } else {
        m_hideGraceActive = false;
    }
}

void DockApp::disarmHideGraceTimer() {
    m_hideGraceActive = false;
    if (m_hideTimerFd >= 0) {
        itimerspec ts{};
        timerfd_settime(m_hideTimerFd, 0, &ts, nullptr);
    }
}

void DockApp::setupPreviewTimers() {
    m_previewOpenTimerFd = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);
    m_previewCloseTimerFd = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);
}

void DockApp::armPreviewOpenTimer(const std::string &appId) {
    m_previewPendingId = appId;
    if (m_previewOpenTimerFd >= 0) {
        itimerspec ts{};
        ts.it_value.tv_sec = 0;
        ts.it_value.tv_nsec = 550000000; // 550 ms intentional hover delay (no accidental popups while gliding!)
        timerfd_settime(m_previewOpenTimerFd, 0, &ts, nullptr);
    }
}

void DockApp::disarmPreviewOpenTimer() {
    m_previewPendingId.clear();
    if (m_previewOpenTimerFd >= 0) {
        itimerspec ts{};
        timerfd_settime(m_previewOpenTimerFd, 0, &ts, nullptr);
    }
}

void DockApp::armPreviewCloseTimer(int delayMs) {
    m_previewCloseArmed = true;
    if (m_previewCloseTimerFd >= 0) {
        itimerspec ts{};
        ts.it_value.tv_sec = delayMs / 1000;
        ts.it_value.tv_nsec = (delayMs % 1000) * 1000000L;
        timerfd_settime(m_previewCloseTimerFd, 0, &ts, nullptr);
    }
}

void DockApp::disarmPreviewCloseTimer() {
    m_previewCloseArmed = false;
    if (m_previewCloseTimerFd >= 0) {
        itimerspec ts{};
        timerfd_settime(m_previewCloseTimerFd, 0, &ts, nullptr);
    }
}

void DockApp::activateWindowByUuid(const std::string &uuid) {
    auto it = m_windows.find(uuid);
    if (it == m_windows.end() || !it->second || !it->second->handle) return;

    if (m_fullscreenPeek) {
        exitFullscreenPeek(false);
    }
    if (m_showingDesktop && m_winMgmt) {
        org_kde_plasma_window_management_show_desktop(
            m_winMgmt, ORG_KDE_PLASMA_WINDOW_MANAGEMENT_SHOW_DESKTOP_DISABLED);
    }
    org_kde_plasma_window_set_state(
        it->second->handle,
        ORG_KDE_PLASMA_WINDOW_MANAGEMENT_STATE_ACTIVE | ORG_KDE_PLASMA_WINDOW_MANAGEMENT_STATE_MINIMIZED,
        ORG_KDE_PLASMA_WINDOW_MANAGEMENT_STATE_ACTIVE);
    if (m_display) wl_display_flush(m_display);
}

void DockApp::closeWindowByUuid(const std::string &uuid) {
    auto it = m_windows.find(uuid);
    if (it == m_windows.end() || !it->second || !it->second->handle) return;
    org_kde_plasma_window_close(it->second->handle);
    if (m_display) wl_display_flush(m_display);
}

void DockApp::openPreviewForItem(int itemIdx) {
    if (itemIdx < 0 || itemIdx >= static_cast<int>(m_items.size())) return;
    if (m_launcher.isOpen() || (m_menuOpen && !m_menuClosing)) return;

    const auto &item = m_items[itemIdx];
    if (item.removing || item.isLauncher || item.windowUuids.size() < 2) return;

    // Build stable-ordered window entries so cards never jump around when focus changes
    std::vector<std::string> uuids = item.windowUuids;
    std::sort(uuids.begin(), uuids.end());

    std::vector<PreviewWindowEntry> entries;
    entries.reserve(uuids.size());
    for (const auto &u : uuids) {
        auto it = m_windows.find(u);
        if (it == m_windows.end() || !it->second) continue;
        const auto &w = *it->second;
        PreviewWindowEntry e{};
        e.uuid = w.uuid;
        e.title = !w.title.empty() ? w.title : item.label;
        e.iconName = !w.iconName.empty() ? w.iconName : item.iconName;
        e.minimized = (w.state & WinState::Minimized) != 0;
        e.active = !m_showingDesktop && ((w.state & WinState::Active) != 0) && !e.minimized;
        entries.push_back(std::move(e));
    }
    if (entries.size() < 2) return;

    int surfX = 0, surfY = 0;
    switch (m_config.position) {
        case DockPosition::Bottom: surfX = (m_screenW - m_surfaceW) / 2; surfY = m_screenH - m_surfaceH; break;
        case DockPosition::Top:    surfX = (m_screenW - m_surfaceW) / 2; surfY = 0; break;
        case DockPosition::Left:   surfX = 0; surfY = (m_screenH - m_surfaceH) / 2; break;
        case DockPosition::Right:  surfX = m_screenW - m_surfaceW; surfY = (m_screenH - m_surfaceH) / 2; break;
    }
    int anchorPrimary = isHorizontal()
        ? (surfX + static_cast<int>(std::round(item.restCx)))
        : (surfY + static_cast<int>(std::round(item.restCy)));

    int edgeMargin = launcherEdgeMargin();
    disarmPreviewCloseTimer();
    disarmHideGraceTimer();

    m_preview.open(
        m_display, m_compositor, m_layerShell, m_screencast, &m_catalog, &m_backdrop, &m_config,
        m_screenW, m_screenH, edgeMargin, m_screenRefreshHz,
        item.id, anchorPrimary, entries,
        [this](const std::string &uuid) { activateWindowByUuid(uuid); },
        [this](const std::string &uuid) { closeWindowByUuid(uuid); },
        [this]() {
            m_pointerInsidePreview = false;
            disarmPreviewCloseTimer();
            updateBackdropOverlayWindow();
            if (m_fullscreenPeek) updatePeekShieldInputRegion();
            wakeRender();
        });

    updateBackdropOverlayWindow();
    if (m_fullscreenPeek) updatePeekShieldInputRegion();
    wakeRender();
}

void DockApp::refreshOpenPreview() {
    if (!m_preview.isOpen() || m_preview.isClosing()) return;
    int idx = findItemIndexById(m_preview.appId());
    if (idx < 0 || m_items[idx].removing || m_items[idx].windowUuids.size() < 2) {
        m_preview.requestClose();
        return;
    }
    openPreviewForItem(idx);
}

void DockApp::signalMetaToggle() {
    if (m_metaEventFd >= 0) {
        uint64_t one = 1;
        ssize_t r = write(m_metaEventFd, &one, sizeof(one));
        (void)r;
    }
}

void DockApp::initCursor() {
    if (!m_shm || !m_compositor) return;
    int size = 24;
    if (const char *envSz = std::getenv("XCURSOR_SIZE")) {
        int parsed = std::atoi(envSz);
        if (parsed >= 16 && parsed <= 64) size = parsed;
    }
    const char *theme = std::getenv("XCURSOR_THEME");
    m_cursorTheme = wl_cursor_theme_load((theme && theme[0] != '\0') ? theme : nullptr, size, m_shm);
    if (!m_cursorTheme) {
        m_cursorTheme = wl_cursor_theme_load(nullptr, size, m_shm);
    }
    if (!m_cursorTheme) return;

    m_defaultCursor = wl_cursor_theme_get_cursor(m_cursorTheme, "left_ptr");
    if (!m_defaultCursor) m_defaultCursor = wl_cursor_theme_get_cursor(m_cursorTheme, "default");
    if (!m_defaultCursor) m_defaultCursor = wl_cursor_theme_get_cursor(m_cursorTheme, "arrow");
    if (!m_defaultCursor || m_defaultCursor->image_count == 0) return;

    wl_cursor_image *img = m_defaultCursor->images[0];
    wl_buffer *buf = wl_cursor_image_get_buffer(img);
    if (!buf) return;

    m_cursorSurface = wl_compositor_create_surface(m_compositor);
    wl_surface_attach(m_cursorSurface, buf, 0, 0);
    wl_surface_damage_buffer(m_cursorSurface, 0, 0, static_cast<int32_t>(img->width), static_cast<int32_t>(img->height));
    wl_surface_commit(m_cursorSurface);
}

void DockApp::applyDefaultCursor(uint32_t serial) {
    if (!m_pointer || !m_defaultCursor || !m_cursorSurface || m_defaultCursor->image_count == 0) return;
    wl_cursor_image *img = m_defaultCursor->images[0];
    wl_pointer_set_cursor(m_pointer, serial, m_cursorSurface,
                          static_cast<int32_t>(img->hotspot_x), static_cast<int32_t>(img->hotspot_y));
}

void DockApp::setupMetaShortcutWatcher() {
    m_metaEventFd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    if (m_metaEventFd < 0) return;

    m_dbusCtx = g_main_context_new();
    m_dbusLoop = g_main_loop_new(m_dbusCtx, FALSE);

    m_dbusThread = std::thread([this]() {
        g_main_context_push_thread_default(m_dbusCtx);

        GError *err = nullptr;
        GDBusConnection *bus = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, &err);
        if (err) {
            std::cerr << "[liquid-dock] Meta D-Bus connect failed: " << err->message << "\n";
            g_error_free(err);
            err = nullptr;
        }

        guint kgaSubId = 0;
        guint objRegId = 0;
        guint nameOwnerId = 0;
        GDBusNodeInfo *introspection = nullptr;

        if (bus) {
            // Subscribe to KDE Plasma 6 kglobalaccel Meta (standalone Super/Win tap) signal!
            // Because liquid-dock replaces the Plasma bottom panel, Meta fires this signal even over
            // fullscreen games without breaking Meta+D, Meta+Tab, Meta+W, etc.
            kgaSubId = g_dbus_connection_signal_subscribe(
                bus,
                "org.kde.kglobalaccel",
                "org.kde.kglobalaccel.Component",
                "globalShortcutPressed",
                "/component/plasmashell",
                nullptr,
                G_DBUS_SIGNAL_FLAGS_NONE,
                [](GDBusConnection *, const gchar *, const gchar *, const gchar *,
                   const gchar *, GVariant *parameters, gpointer userData) {
                    const gchar *comp = nullptr;
                    const gchar *shortcut = nullptr;
                    gint64 ts = 0;
                    if (parameters && g_variant_is_of_type(parameters, G_VARIANT_TYPE("(ssx)"))) {
                        g_variant_get(parameters, "(&s&sx)", &comp, &shortcut, &ts);
                        if (shortcut && std::strcmp(shortcut, "activate application launcher") == 0) {
                            static_cast<DockApp *>(userData)->signalMetaToggle();
                        }
                    }
                },
                this,
                nullptr);

            // Also expose org.liquiddock.Dock /Dock ToggleFullscreenPeek() for manual scripting/shortcuts
            static const gchar kDockXml[] =
                "<node>"
                "  <interface name='org.liquiddock.Dock'>"
                "    <method name='ToggleFullscreenPeek'/>"
                "  </interface>"
                "</node>";
            introspection = g_dbus_node_info_new_for_xml(kDockXml, nullptr);
            if (introspection && introspection->interfaces && introspection->interfaces[0]) {
                static const GDBusInterfaceVTable kVTable = {
                    .method_call = [](GDBusConnection *, const gchar *, const gchar *,
                                      const gchar *, const gchar *methodName, GVariant *,
                                      GDBusMethodInvocation *invocation, gpointer userData) {
                        if (methodName && std::strcmp(methodName, "ToggleFullscreenPeek") == 0) {
                            static_cast<DockApp *>(userData)->signalMetaToggle();
                        }
                        g_dbus_method_invocation_return_value(invocation, nullptr);
                    },
                    .get_property = nullptr,
                    .set_property = nullptr,
                };
                objRegId = g_dbus_connection_register_object(
                    bus, "/Dock", introspection->interfaces[0], &kVTable, this, nullptr, nullptr);
                nameOwnerId = g_bus_own_name_on_connection(
                    bus, "org.liquiddock.Dock", G_BUS_NAME_OWNER_FLAGS_REPLACE,
                    nullptr, nullptr, nullptr, nullptr);
            }
        }

        g_main_loop_run(m_dbusLoop);

        if (bus) {
            if (nameOwnerId) g_bus_unown_name(nameOwnerId);
            if (objRegId) g_dbus_connection_unregister_object(bus, objRegId);
            if (kgaSubId) g_dbus_connection_signal_unsubscribe(bus, kgaSubId);
            g_object_unref(bus);
        }
        if (introspection) g_dbus_node_info_unref(introspection);

        g_main_context_pop_thread_default(m_dbusCtx);
    });
}

void DockApp::shutdownMetaShortcutWatcher() {
    if (m_dbusLoop) {
        g_main_loop_quit(m_dbusLoop);
    }
    if (m_dbusThread.joinable()) {
        m_dbusThread.join();
    }
    if (m_dbusLoop) {
        g_main_loop_unref(m_dbusLoop);
        m_dbusLoop = nullptr;
    }
    if (m_dbusCtx) {
        g_main_context_unref(m_dbusCtx);
        m_dbusCtx = nullptr;
    }
}

void DockApp::onMetaTriggered() {
    auto now = std::chrono::steady_clock::now();
    if (std::chrono::duration_cast<std::chrono::milliseconds>(now - m_lastMetaTime).count() < 140) {
        return;
    }
    m_lastMetaTime = now;

    if (m_fullscreenPeek) {
        exitFullscreenPeek(true);
    } else if (m_fullscreenActive && !m_showingDesktop) {
        enterFullscreenPeek();
    }
}

void DockApp::enterFullscreenPeek() {
    if (m_fullscreenPeek || !m_compositor || !m_shm || !m_layerShell || !m_layerSurface) return;

    m_fullscreenPeek = true;
    m_peekFullscreenUuid = m_fullscreenUuid;
    disarmHideGraceTimer();

    // 1. Promote dock surface to OVERLAY layer so it renders smoothly ON TOP OF the fullscreen app
    //    without minimizing, un-fullscreening, or hiding the fullscreen application!
    if (m_layerShellVersion >= 2) {
        zwlr_layer_surface_v1_set_layer(m_layerSurface, ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY);
    }
    updateInputRegion();
    wl_surface_commit(m_surface);

    // 2. Create a 100% transparent full-screen OVERLAY shield with EXCLUSIVE keyboard interactivity.
    //    This immediately steals Wayland focus from the fullscreen game, breaking pointer lock /
    //    confinement / XGrabPointer, forcing a visible left_ptr cursor everywhere on screen,
    //    and letting a single click on the game (or Esc / Meta) return seamlessly back to it.
    m_peekShieldConfigured = false;
    m_peekShieldExclusiveKbd = true;
    m_peekShieldSurface = wl_compositor_create_surface(m_compositor);
    m_peekShieldLayer = zwlr_layer_shell_v1_get_layer_surface(
        m_layerShell, m_peekShieldSurface, nullptr, ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY, "liquid-dock-peek");
    zwlr_layer_surface_v1_add_listener(m_peekShieldLayer, &kPeekShieldLayerListener, this);
    zwlr_layer_surface_v1_set_anchor(
        m_peekShieldLayer,
        ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM |
        ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT | ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT);
    zwlr_layer_surface_v1_set_exclusive_zone(m_peekShieldLayer, -1);
    zwlr_layer_surface_v1_set_size(m_peekShieldLayer, 0, 0);
    zwlr_layer_surface_v1_set_keyboard_interactivity(
        m_peekShieldLayer, ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_EXCLUSIVE);
    wl_surface_commit(m_peekShieldSurface);

    updateBackdropOverlayWindow();
    if (m_display) wl_display_flush(m_display);
    wakeRender();
}

void DockApp::exitFullscreenPeek(bool refocusFullscreen) {
    if (!m_fullscreenPeek) return;

    m_fullscreenPeek = false;
    std::string targetUuid = std::move(m_peekFullscreenUuid);
    m_peekFullscreenUuid.clear();

    if (m_pointerSurface == m_peekShieldSurface) {
        m_pointerSurface = nullptr;
    }
    if (m_peekShieldLayer) {
        zwlr_layer_surface_v1_destroy(m_peekShieldLayer);
        m_peekShieldLayer = nullptr;
    }
    if (m_peekShieldSurface) {
        wl_surface_destroy(m_peekShieldSurface);
        m_peekShieldSurface = nullptr;
    }
    if (m_peekShieldBuf) {
        wl_buffer_destroy(m_peekShieldBuf);
        m_peekShieldBuf = nullptr;
    }
    m_peekShieldConfigured = false;
    m_peekShieldExclusiveKbd = false;
    m_peekShieldW = 0;
    m_peekShieldH = 0;

    if (m_menuOpen) closeContextMenu();
    if (m_launcher.isOpen()) m_launcher.requestClose();
    if (m_preview.isOpen()) m_preview.closeImmediate();

    if (m_layerSurface) {
        if (m_layerShellVersion >= 2) {
            zwlr_layer_surface_v1_set_layer(m_layerSurface, ZWLR_LAYER_SHELL_V1_LAYER_TOP);
        }
        zwlr_layer_surface_v1_set_keyboard_interactivity(
            m_layerSurface, ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_NONE);
    }

    if (refocusFullscreen && !targetUuid.empty()) {
        auto it = m_windows.find(targetUuid);
        if (it != m_windows.end() && it->second && it->second->handle &&
            !(it->second->state & WinState::Minimized)) {
            org_kde_plasma_window_set_state(
                it->second->handle,
                ORG_KDE_PLASMA_WINDOW_MANAGEMENT_STATE_ACTIVE,
                ORG_KDE_PLASMA_WINDOW_MANAGEMENT_STATE_ACTIVE);
        }
    } else if (!refocusFullscreen) {
        // Brief grace window so switching from fullscreen peek to a floating app never twitches the dock
        m_suppressFsHideUntil = std::chrono::steady_clock::now() + std::chrono::milliseconds(240);
    }

    m_lastInputKey = InputRegionKey{};
    updateInputRegion();
    if (m_surface) wl_surface_commit(m_surface);
    if (m_display) wl_display_flush(m_display);
    wakeRender();
}

void DockApp::onPeekShieldConfigure(uint32_t serial, uint32_t width, uint32_t height) {
    if (!m_peekShieldLayer || !m_peekShieldSurface || !m_shm) return;
    zwlr_layer_surface_v1_ack_configure(m_peekShieldLayer, serial);

    int w = (width > 0) ? static_cast<int>(width) : m_screenW;
    int h = (height > 0) ? static_cast<int>(height) : m_screenH;
    if (w <= 0 || h <= 0) return;

    if (!m_peekShieldBuf || m_peekShieldW != w || m_peekShieldH != h) {
        if (m_peekShieldBuf) {
            wl_buffer_destroy(m_peekShieldBuf);
            m_peekShieldBuf = nullptr;
        }
        // Zero-copy kernel zero-page anonymous SHM buffer: 100% transparent ARGB8888, ~0 physical RAM!
        int fd = memfd_create("liquid-dock-peek-shield", MFD_CLOEXEC);
        if (fd >= 0) {
            size_t stride = static_cast<size_t>(w) * 4;
            size_t totalBytes = stride * static_cast<size_t>(h);
            if (ftruncate(fd, static_cast<off_t>(totalBytes)) == 0) {
                wl_shm_pool *pool = wl_shm_create_pool(m_shm, fd, static_cast<int32_t>(totalBytes));
                if (pool) {
                    m_peekShieldBuf = wl_shm_pool_create_buffer(
                        pool, 0, w, h, static_cast<int32_t>(stride), WL_SHM_FORMAT_ARGB8888);
                    wl_shm_pool_destroy(pool);
                }
            }
            close(fd);
        }
        m_peekShieldW = w;
        m_peekShieldH = h;
    }

    m_peekShieldConfigured = true;
    updatePeekShieldInputRegion();
    if (m_peekShieldBuf) {
        wl_surface_attach(m_peekShieldSurface, m_peekShieldBuf, 0, 0);
        wl_surface_damage_buffer(m_peekShieldSurface, 0, 0, w, h);
    }
    wl_surface_commit(m_peekShieldSurface);
}

void DockApp::onPeekShieldClosed() {
    exitFullscreenPeek(false);
}

void DockApp::updatePeekShieldInputRegion() {
    if (!m_fullscreenPeek || !m_peekShieldSurface || !m_compositor || !m_peekShieldConfigured) return;

    int surfX = 0, surfY = 0;
    switch (m_config.position) {
        case DockPosition::Bottom: surfX = (m_screenW - m_surfaceW) / 2; surfY = m_screenH - m_surfaceH; break;
        case DockPosition::Top:    surfX = (m_screenW - m_surfaceW) / 2; surfY = 0; break;
        case DockPosition::Left:   surfX = 0; surfY = (m_screenH - m_surfaceH) / 2; break;
        case DockPosition::Right:  surfX = m_screenW - m_surfaceW; surfY = (m_screenH - m_surfaceH) / 2; break;
    }

    // Punch a hole matching the dock's interactive region (+ menu & launcher) so the shield NEVER
    // blocks pointer input to the dock, while covering the entire rest of the fullscreen app!
    int extra = static_cast<int>(std::ceil(m_config.icon_size * std::max(0.0f, m_config.magnification - 1.0f))) + 14;
    int hx0 = surfX + static_cast<int>(std::floor(m_restPillX)) - 12;
    int hy0 = surfY + static_cast<int>(std::floor(m_restPillY)) - 12;
    int hx1 = surfX + static_cast<int>(std::ceil(m_restPillX + m_restPillW)) + 12;
    int hy1 = surfY + static_cast<int>(std::ceil(m_restPillY + m_restPillH)) + 12;
    if (m_config.position == DockPosition::Bottom) { hy0 -= extra; hy1 = m_peekShieldH; }
    else if (m_config.position == DockPosition::Top) { hy0 = 0; hy1 += extra; }
    else if (m_config.position == DockPosition::Left) { hx0 = 0; hx1 += extra; }
    else { hx0 -= extra; hx1 = m_peekShieldW; }

    wl_region *reg = wl_compositor_create_region(m_compositor);
    wl_region_add(reg, 0, 0, m_peekShieldW, m_peekShieldH);
    if (hx1 > hx0 && hy1 > hy0) {
        wl_region_subtract(reg, std::max(0, hx0), std::max(0, hy0), hx1 - std::max(0, hx0), hy1 - std::max(0, hy0));
    }
    if (m_menuOpen) {
        int mx = std::max(0, surfX + static_cast<int>(std::floor(m_menuX)) - 4);
        int my = std::max(0, surfY + static_cast<int>(std::floor(m_menuY)) - 4);
        int mw = static_cast<int>(std::ceil(m_menuW)) + 8;
        int mh = static_cast<int>(std::ceil(m_menuH)) + 20;
        wl_region_subtract(reg, mx, my, mw, mh);
    }
    if (m_launcher.isOpen()) {
        RectI lr = launcherScreenRect(m_launcher.width(), m_launcher.height());
        wl_region_subtract(reg, std::max(0, lr.x), std::max(0, lr.y), lr.w, lr.h);
    }
    if (m_preview.isOpen()) {
        RectI pr = m_preview.screenRect();
        if (pr.w > 0 && pr.h > 0) {
            wl_region_subtract(reg, std::max(0, pr.x), std::max(0, pr.y), pr.w, pr.h);
        }
    }

    wl_surface_set_input_region(m_peekShieldSurface, reg);
    wl_region_destroy(reg);
    wl_surface_commit(m_peekShieldSurface);
}

void DockApp::syncPeekShieldKeyboard() {
    if (!m_fullscreenPeek || !m_peekShieldLayer || !m_peekShieldSurface) return;
    const bool menuInteractive = m_menuOpen && !m_menuClosing;
    const bool wantExclusive = !m_launcher.isOpen() && !menuInteractive;
    if (wantExclusive != m_peekShieldExclusiveKbd) {
        m_peekShieldExclusiveKbd = wantExclusive;
        zwlr_layer_surface_v1_set_keyboard_interactivity(
            m_peekShieldLayer,
            wantExclusive ? ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_EXCLUSIVE
                          : ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_NONE);
        wl_surface_commit(m_peekShieldSurface);
    }
}

void DockApp::handleInotify() {
    char buf[4096] __attribute__((aligned(__alignof__(struct inotify_event))));
    bool configModified = false;
    while (true) {
        ssize_t len = read(m_inotifyFd, buf, sizeof(buf));
        if (len <= 0) break;
        for (char *ptr = buf; ptr < buf + len;) {
            auto *ev = reinterpret_cast<struct inotify_event *>(ptr);
            if (ev->len > 0 && std::strcmp(ev->name, "config.ini") == 0) {
                configModified = true;
            }
            ptr += sizeof(struct inotify_event) + ev->len;
        }
    }
    if (configModified && std::chrono::steady_clock::now() > m_ignoreConfigUntil) {
        m_config = loadConfig();
        m_backdrop.setMaxFps(effectiveBackdropFps());
        int cw = std::max(440, static_cast<int>(m_config.clock_size * (m_config.clock_show_seconds ? 6.4f : 4.8f)));
        int ch = static_cast<int>(m_config.clock_size * 1.45f + m_config.clock_date_size * 2.2f + 46.0f);
        int cy = std::max(12, static_cast<int>(m_screenH * m_config.clock_y_ratio - ch * 0.45f));
        m_backdrop.setClockSampleRect(RectI{(m_screenW - cw) / 2, cy, cw, ch});
        rebuildItems();
        reconfigureLayerSurface();
        updateBackdropOverlayWindow();
        wakeRender();
        if (m_launcher.isOpen()) m_launcher.onBackdropUpdated();
    }
}

void DockApp::createLayerSurface() {
    m_surface = wl_compositor_create_surface(m_compositor);
    // Use KWin's recognized "dock" layer-shell scope so Meta+D (Show Desktop) never hides the dock
    m_layerSurface = zwlr_layer_shell_v1_get_layer_surface(
        m_layerShell, m_surface, nullptr, ZWLR_LAYER_SHELL_V1_LAYER_TOP, "dock");
    zwlr_layer_surface_v1_add_listener(m_layerSurface, &kLayerSurfaceListener, this);
    zwlr_layer_surface_v1_set_keyboard_interactivity(
        m_layerSurface, ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_NONE);
    zwlr_layer_surface_v1_set_exclusive_zone(m_layerSurface, 0);
    reconfigureLayerSurface(true);
}

void DockApp::updateCaptureGeometry() {
    // Surface sits flush against the anchored monitor edge (margin = 0); margin_edge is drawn inside!
    RectI cap{};
    cap.w = m_surfaceW;
    cap.h = m_surfaceH;
    switch (m_config.position) {
        case DockPosition::Bottom:
            cap.x = (m_screenW - m_surfaceW) / 2;
            cap.y = m_screenH - m_surfaceH;
            break;
        case DockPosition::Top:
            cap.x = (m_screenW - m_surfaceW) / 2;
            cap.y = 0;
            break;
        case DockPosition::Left:
            cap.x = 0;
            cap.y = (m_screenH - m_surfaceH) / 2;
            break;
        case DockPosition::Right:
            cap.x = m_screenW - m_surfaceW;
            cap.y = (m_screenH - m_surfaceH) / 2;
            break;
    }
    m_backdrop.setCaptureRect(cap);
}

void DockApp::updateBackdropOverlayWindow() {
    int surfX = 0, surfY = 0;
    switch (m_config.position) {
        case DockPosition::Bottom:
            surfX = (m_screenW - m_surfaceW) / 2;
            surfY = m_screenH - m_surfaceH;
            break;
        case DockPosition::Top:
            surfX = (m_screenW - m_surfaceW) / 2;
            surfY = 0;
            break;
        case DockPosition::Left:
            surfX = 0;
            surfY = (m_screenH - m_surfaceH) / 2;
            break;
        case DockPosition::Right:
            surfX = m_screenW - m_surfaceW;
            surfY = (m_screenH - m_surfaceH) / 2;
            break;
    }

    // Use resting (un-hidden) pill coordinates so hide/unhide slides never tear down PipeWire streams!
    RectI pillScreen{
        surfX + static_cast<int>(m_restPillX) - 8,
        surfY + static_cast<int>(m_restPillY) - 8,
        std::max(1, static_cast<int>(m_restPillW) + 16),
        std::max(1, static_cast<int>(m_restPillH) + 16)
    };
    if (m_restPillW < 4.0f) {
        pillScreen = RectI{surfX, surfY, m_surfaceW, m_surfaceH};
    }

    auto intersects = [&](const RectI &a, const RectI &b) {
        return a.w > 0 && a.h > 0 &&
               a.x < b.x + b.w && a.x + a.w > b.x &&
               a.y < b.y + b.h && a.y + a.h > b.y;
    };

    RectI checkRect = pillScreen;
    if (m_launcher.isOpen()) {
        RectI lr = launcherScreenRect(m_launcher.width(), m_launcher.height());
        int x0 = std::min(checkRect.x, lr.x);
        int y0 = std::min(checkRect.y, lr.y);
        int x1 = std::max(checkRect.x + checkRect.w, lr.x + lr.w);
        int y1 = std::max(checkRect.y + checkRect.h, lr.y + lr.h);
        checkRect = RectI{x0, y0, x1 - x0, y1 - y0};
    } else if (m_preview.isOpen()) {
        RectI pr = m_preview.screenRect();
        if (pr.w > 0 && pr.h > 0) {
            int x0 = std::min(checkRect.x, pr.x);
            int y0 = std::min(checkRect.y, pr.y);
            int x1 = std::max(checkRect.x + checkRect.w, pr.x + pr.w);
            int y1 = std::max(checkRect.y + checkRect.h, pr.y + pr.h);
            checkRect = RectI{x0, y0, x1 - x0, y1 - y0};
        }
    }

    if (m_showingDesktop) {
        m_backdrop.setOverlayWindows({});
        return;
    }

    auto isEligible = [&](const ManagedWindow &w) -> bool {
        if (!w.ready) return false;
        if (w.state & WinState::Minimized) return false;
        if (isIgnoredDockWindow(w.toLogicInfo())) return false;
        return intersects(w.geo, checkRect);
    };

    std::vector<WindowStreamTarget> targets;
    std::unordered_set<std::string> seen;
    for (const auto &u : m_stackingOrder) {
        auto wit = m_windows.find(u);
        if (wit == m_windows.end() || !wit->second) continue;
        const auto &w = *wit->second;
        if (isEligible(w)) {
            targets.push_back({w.uuid, w.geo});
            seen.insert(w.uuid);
        }
    }
    for (const auto &[uuid, wp] : m_windows) {
        if (!wp || seen.count(uuid)) continue;
        if (isEligible(*wp)) {
            targets.push_back({wp->uuid, wp->geo});
        }
    }
    m_backdrop.setOverlayWindows(targets);
}

void DockApp::reconfigureLayerSurface(bool force) {
    if (!m_layerSurface) return;

    int activeCount = 0;
    for (const auto &it : m_items) {
        if (!it.removing) activeCount++;
    }
    int maxScreenSpan = isHorizontal() ? m_screenW : m_screenH;
    int curPrimary = isHorizontal() ? m_configuredLayerW : m_configuredLayerH;
    int primarySpan = computeStablePrimarySpan(
        activeCount, m_config.icon_size, m_config.icon_spacing,
        m_config.padding_x, m_config.magnification,
        force ? 0 : curPrimary, m_animating, maxScreenSpan);

    // Include m_config.margin_edge INSIDE the surface so:
    // 1) Auto-hide / dodge-maximized hot-edge strip touches the actual screen edge (0px gap!)
    // 2) Hide slide glides completely past the monitor edge without mid-air clipping!
    float maxIcon = m_config.icon_size * m_config.magnification;
    float crossSpan = maxIcon + m_config.padding_y * 2.0f + m_config.margin_edge + 148.0f;

    uint32_t anchor = ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM;
    int marginKey = static_cast<int>(std::round(m_config.margin_edge));

    int newW = m_surfaceW;
    int newH = m_surfaceH;
    switch (m_config.position) {
        case DockPosition::Bottom:
            anchor = ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM;
            newW = primarySpan;
            newH = static_cast<int>(std::ceil(crossSpan));
            break;
        case DockPosition::Top:
            anchor = ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP;
            newW = primarySpan;
            newH = static_cast<int>(std::ceil(crossSpan));
            break;
        case DockPosition::Left:
            anchor = ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT;
            newW = static_cast<int>(std::ceil(crossSpan));
            newH = primarySpan;
            break;
        case DockPosition::Right:
            anchor = ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT;
            newW = static_cast<int>(std::ceil(crossSpan));
            newH = primarySpan;
            break;
    }

    if (!force &&
        newW == m_configuredLayerW && newH == m_configuredLayerH &&
        anchor == m_configuredAnchor && marginKey == m_configuredMargin) {
        return;
    }

    m_surfaceW = newW;
    m_surfaceH = newH;
    m_configuredLayerW = newW;
    m_configuredLayerH = newH;
    m_configuredAnchor = anchor;
    m_configuredMargin = marginKey;
    m_lastInputKey = InputRegionKey{}; // force input region refresh on resize
    zwlr_layer_surface_v1_set_anchor(m_layerSurface, anchor);
    zwlr_layer_surface_v1_set_margin(m_layerSurface, 0, 0, 0, 0);
    zwlr_layer_surface_v1_set_size(m_layerSurface, m_surfaceW, m_surfaceH);
    wl_surface_commit(m_surface);
    updateCaptureGeometry();
}

void DockApp::onLayerConfigure(uint32_t serial, uint32_t width, uint32_t height) {
    zwlr_layer_surface_v1_ack_configure(m_layerSurface, serial);
    if (width > 0) m_surfaceW = static_cast<int>(width);
    if (height > 0) m_surfaceH = static_cast<int>(height);
    m_glassRenderer.resize(m_surfaceW, m_surfaceH);
    updateCaptureGeometry();
    computeLayout();
    updateBackdropOverlayWindow();
    m_configured = true;
    m_lastInputKey = InputRegionKey{};
    m_uiDirty = true;
    m_needsRedraw = true;
    render();
}

void DockApp::onLayerClosed() {
    m_running = false;
}

void DockApp::rebuildItems() {
    struct PrevAnim {
        Spring1D scaleSpring{1.0f, 0.0f};
        Spring1D pressSpring{0.0f, 0.0f};
        Spring1D offsetSpring{0.0f, 0.0f};
        float bouncePhase = 0.0f;
        Spring1D presenceSpring{1.0f, 0.0f};
        float runningGlow = 0.0f;
        Spring1D activeGlowSpring{0.0f, 0.0f};
        float minDim = 0.0f;
        float restCx = 0.0f;
        float restCy = 0.0f;
        float cx = 0.0f;
        float cy = 0.0f;
        float drawSize = 46.0f;
        int order = 0;
    };
    std::unordered_map<std::string, PrevAnim> prevAnim;
    for (size_t i = 0; i < m_items.size(); ++i) {
        const auto &it = m_items[i];
        prevAnim[it.id] = {
            it.scaleSpring, it.pressSpring, it.offsetSpring, it.bouncePhase, it.presenceSpring,
            it.runningGlow, it.activeGlowSpring, it.minDim,
            it.restCx, it.restCy, it.cx, it.cy, it.drawSize, static_cast<int>(i)
        };
    }

    auto applyPrevOrNew = [&](DockItem &item) {
        if (auto it = prevAnim.find(item.id); it != prevAnim.end()) {
            item.scaleSpring = it->second.scaleSpring;
            item.pressSpring = it->second.pressSpring;
            item.offsetSpring = it->second.offsetSpring;
            item.bouncePhase = it->second.bouncePhase;
            item.presenceSpring = it->second.presenceSpring;
            item.runningGlow = it->second.runningGlow;
            item.activeGlowSpring = it->second.activeGlowSpring;
            item.minDim = it->second.minDim;
            item.restCx = it->second.restCx;
            item.restCy = it->second.restCy;
            item.cx = it->second.cx;
            item.cy = it->second.cy;
            item.drawSize = it->second.drawSize;
            item.removing = false;
        } else {
            item.presenceSpring.snap(m_itemsInitialized ? 0.0f : 1.0f);
            if (m_itemsInitialized) item.presenceSpring.vel = 1.2f; // lively pop-in impulse
            item.runningGlow = item.windowUuids.empty() ? 0.0f : 1.0f;
            item.activeGlowSpring.snap(item.active ? 1.0f : 0.0f);
            item.minDim = item.minimizedOnly ? 1.0f : 0.0f;
            item.drawSize = m_config.icon_size;
            item.removing = false;
        }
    };

    std::vector<DockItem> pinnedItems;

    // 0. App Menu / Launcher icon on the left
    {
        DockItem search;
        search.id = "__launcher__";
        search.label = "Меню приложений";
        search.pinned = true;
        search.isLauncher = true;
        applyPrevOrNew(search);
        search.presenceSpring.snap(1.0f);
        pinnedItems.push_back(std::move(search));
    }

    // 1. Pinned apps
    for (const auto &pinId : m_config.pinned_apps) {
        DockItem item;
        item.id = pinId;
        item.pinned = true;
        if (const auto *de = m_catalog.findByAppId(pinId)) {
            item.label = de->name;
            item.iconName = !de->icon.empty() ? de->icon : pinId;
        } else {
            item.label = pinId;
            item.iconName = pinId;
        }
        applyPrevOrNew(item);
        pinnedItems.push_back(std::move(item));
    }

    // Build window logic map for deterministic sorting
    std::unordered_map<std::string, WindowLogicInfo> winInfoMap;
    winInfoMap.reserve(m_windows.size());
    for (const auto &[uuid, w] : m_windows) {
        if (w) winInfoMap[uuid] = w->toLogicInfo();
    }

    // 2. Running windows matched against pinned apps via id + StartupWMClass + resourceName
    std::vector<DockItem> unpinned;
    for (const auto &[uuid, w] : m_windows) {
        if (!w || !w->ready) continue;
        if (w->appId.empty() && w->resourceName.empty() && w->title.empty()) continue;
        if (isIgnoredDockWindow(winInfoMap[uuid])) continue;

        bool isAct = !m_showingDesktop &&
                     (w->state & WinState::Active) &&
                     !(w->state & WinState::Minimized);
        bool isAttn = (w->state & WinState::DemandsAttention) != 0;

        bool matched = false;
        for (auto &item : pinnedItems) {
            if (item.isLauncher) continue;
            if (m_catalog.matchesPinned(item.id, w->appId, w->resourceName, w->title)) {
                item.windowUuids.push_back(uuid);
                if (isAct) item.active = true;
                if (isAttn) item.demandsAttention = true;
                if (item.iconName.empty() && !w->iconName.empty()) item.iconName = w->iconName;
                matched = true;
                break;
            }
        }
        if (matched) continue;

        const DesktopEntry *winDe = m_catalog.findByWindow(w->appId, w->resourceName, w->title);
        std::string canonicalId = winDe ? winDe->id : (!w->appId.empty() ? w->appId : w->resourceName);

        for (auto &item : unpinned) {
            if (logicIdsMatch(item.id, canonicalId) ||
                m_catalog.matchesPinned(item.id, w->appId, w->resourceName, w->title)) {
                item.windowUuids.push_back(uuid);
                if (isAct) item.active = true;
                if (isAttn) item.demandsAttention = true;
                matched = true;
                break;
            }
        }
        if (!matched) {
            DockItem item;
            item.id = canonicalId;
            item.pinned = false;
            item.windowUuids.push_back(uuid);
            item.active = isAct;
            item.demandsAttention = isAttn;
            if (winDe) {
                item.label = winDe->name;
                item.iconName = !winDe->icon.empty() ? winDe->icon : w->iconName;
            } else {
                item.label = truncateUtf8Label(!w->title.empty() ? w->title : canonicalId);
                item.iconName = !w->iconName.empty() ? w->iconName : canonicalId;
            }
            applyPrevOrNew(item);
            unpinned.push_back(std::move(item));
        }
    }

    // Preserve vanishing items IN THEIR EXACT PREVIOUS SLOT ORDER so middle-closing apps
    // collapse smoothly in place instead of teleporting to the end of the dock!
    if (m_itemsInitialized) {
        for (const auto &oldItem : m_items) {
            if (oldItem.isLauncher || oldItem.presenceSpring.val <= 0.01f) continue;
            bool exists = std::any_of(pinnedItems.begin(), pinnedItems.end(), [&](const DockItem &n) {
                return n.id == oldItem.id;
            }) || std::any_of(unpinned.begin(), unpinned.end(), [&](const DockItem &n) {
                return n.id == oldItem.id;
            });
            if (!exists) {
                DockItem dying = oldItem;
                dying.removing = true;
                dying.active = false;
                dying.demandsAttention = false;
                dying.windowUuids.clear();
                if (dying.pinned) {
                    // Unpinned-from-dock item collapses smoothly in place
                    dying.pinned = false;
                }
                unpinned.push_back(std::move(dying));
            }
        }
    }

    // Sort all unpinned items (live + dying) by previous order so zero icons ever shuffle or jump!
    std::stable_sort(unpinned.begin(), unpinned.end(), [&](const DockItem &a, const DockItem &b) {
        auto ia = prevAnim.find(a.id);
        auto ib = prevAnim.find(b.id);
        int oa = (ia != prevAnim.end()) ? ia->second.order : 1000000;
        int ob = (ib != prevAnim.end()) ? ib->second.order : 1000000;
        if (oa != ob) return oa < ob;
        return a.id < b.id;
    });

    std::vector<DockItem> next;
    next.reserve(pinnedItems.size() + unpinned.size());
    for (auto &p : pinnedItems) next.push_back(std::move(p));
    for (auto &u : unpinned) next.push_back(std::move(u));

    for (auto &item : next) {
        if (!item.windowUuids.empty()) {
            item.windowUuids = sortAppWindowsTopFirst(item.windowUuids, winInfoMap, m_stackingOrder);
            if (m_showingDesktop) {
                item.active = false;
                item.minimizedOnly = true;
            } else {
                bool allMin = true;
                for (const auto &u : item.windowUuids) {
                    auto it = m_windows.find(u);
                    if (it != m_windows.end() && !(it->second->state & WinState::Minimized)) {
                        allMin = false;
                        break;
                    }
                }
                item.minimizedOnly = allMin;
            }
        } else {
            item.active = false;
            item.minimizedOnly = false;
            item.demandsAttention = false;
        }
    }

    m_items = std::move(next);
    if (m_configured) {
        computeLayout();
    }
}

void DockApp::openDockSettings() {
    if (m_dockSettings.isOpen()) return;
    m_dockSettings.open(m_compositor, m_shm, m_xdgWmBase, &m_config, SettingsMode::Dock,
                        [this](bool layoutChanged, bool, bool persist) {
                            m_backdrop.setMaxFps(effectiveBackdropFps());
                            if (layoutChanged) reconfigureLayerSurface();
                            if (persist) {
                                m_ignoreConfigUntil = std::chrono::steady_clock::now() + std::chrono::milliseconds(400);
                                saveConfig(m_config);
                            }
                            updateFullscreenState();
                            updateBackdropOverlayWindow();
                            wakeRender();
                            if (m_launcher.isOpen()) m_launcher.onBackdropUpdated();
                        });
}

void DockApp::onPointerEnter(uint32_t serial, wl_surface *surface, double x, double y) {
    m_pointerSurface = surface;
    if (surface == m_peekShieldSurface || surface == m_surface ||
        (m_launcher.isOpen() && surface == m_launcher.surface()) ||
        (m_preview.isOpen() && surface == m_preview.surface())) {
        applyDefaultCursor(serial);
    }
    if (surface == m_peekShieldSurface) {
        return;
    }
    if (m_preview.isOpen() && surface == m_preview.surface()) {
        m_pointerInsidePreview = true;
        disarmPreviewCloseTimer();
        disarmHideGraceTimer();
        m_preview.onPointerMotion(x, y);
        return;
    }
    if (m_launcher.isOpen() && surface == m_launcher.surface()) {
        m_launcher.onPointerMotion(x, y);
        return;
    }
    if (m_dockSettings.isOpen() && surface == m_dockSettings.surface()) {
        m_dockSettings.onPointerMotion(x, y);
        return;
    }
    if (surface == m_surface) {
        disarmHideGraceTimer();
        m_pointerInsideDock = true;
        m_mouseX = x;
        m_mouseY = y;
        wakeRender();
    }
}

void DockApp::onPointerLeave(wl_surface *surface) {
    if (m_preview.isOpen() && surface == m_preview.surface()) {
        m_pointerInsidePreview = false;
        m_preview.onPointerLeave();
        armPreviewCloseTimer(220);
    }
    if (m_launcher.isOpen() && surface == m_launcher.surface()) {
        m_launcher.onPointerLeave();
    }
    if (m_dockSettings.isOpen() && surface == m_dockSettings.surface()) {
        m_dockSettings.onPointerLeave();
    }
    if (surface == m_surface) {
        if (m_dragging) {
            finishDrag();
        }
        m_pointerInsideDock = false;
        m_hoveredIdx = -1;
        m_pressedId.clear();
        m_menuHover = -1;
        disarmPreviewOpenTimer();
        if (m_preview.isOpen() && !m_preview.isClosing() && !m_pointerInsidePreview) {
            armPreviewCloseTimer(260);
        }

        const bool menuInteractive = m_menuOpen && !m_menuClosing;
        const bool autoDodge = m_config.auto_hide || (m_maximizedActive && m_config.dodge_maximized);
        if (autoDodge && !m_fullscreenPeek && !(m_fullscreenActive && m_config.hide_on_fullscreen) &&
            !menuInteractive && !m_launcher.isOpen() && !m_preview.isOpen() && m_visibility > 0.1f) {
            // Brief 150ms grace delay so grazing the dock edge never yanks it away
            armHideGraceTimer();
        }
        wakeRender();
    }
    if (m_pointerSurface == surface) {
        m_pointerSurface = nullptr;
    }
}

void DockApp::onPointerMotion(double x, double y) {
    if (m_preview.isOpen() && m_pointerSurface == m_preview.surface()) {
        m_preview.onPointerMotion(x, y);
        return;
    }
    if (m_launcher.isOpen() && m_pointerSurface == m_launcher.surface()) {
        m_launcher.onPointerMotion(x, y);
        return;
    }
    if (m_dockSettings.isOpen() && m_pointerSurface == m_dockSettings.surface()) {
        m_dockSettings.onPointerMotion(x, y);
        return;
    }
    if (m_pointerSurface == m_surface) {
        m_mouseX = x;
        m_mouseY = y;
        if (m_dragging) {
            float curPrimary = isHorizontal() ? float(x) : float(y);
            m_dragPrimaryPos = curPrimary - m_dragPointerOffset;
        } else if (!m_pressedId.empty() && !m_menuOpen) {
            double dp = isHorizontal() ? std::abs(x - m_pressStartX) : std::abs(y - m_pressStartY);
            if (dp >= 10.0) {
                int idx = findItemIndexById(m_pressedId);
                if (idx >= 0 && idx < static_cast<int>(m_items.size()) &&
                    !m_items[idx].isLauncher && !m_items[idx].removing) {
                    startDrag(idx);
                }
            }
        }
        if (m_menuOpen && !m_menuClosing) {
            int hit = -1;
            if (x >= m_menuX && x <= m_menuX + m_menuW && y >= m_menuY && y <= m_menuY + m_menuH) {
                double curY = m_menuY + kMenuPadY;
                for (size_t i = 0; i < m_menuItems.size(); ++i) {
                    if (m_menuItems[i].separatorBefore) curY += kMenuSepH;
                    if (y >= curY && y < curY + kMenuRowH) {
                        hit = static_cast<int>(i);
                        break;
                    }
                    curY += kMenuRowH;
                }
            }
            m_menuHover = hit;
        }
        m_uiDirty = true;
        m_needsRedraw = true;
        requestFrame();
    }
}

void DockApp::onPointerButton(uint32_t serial, uint32_t button, uint32_t state) {
    if (m_peekShieldSurface && m_pointerSurface == m_peekShieldSurface) {
        if (state == WL_POINTER_BUTTON_STATE_PRESSED) {
            if (m_menuOpen && !m_menuClosing) {
                closeContextMenu();
                wakeRender();
            } else {
                // Clicking anywhere on the fullscreen app outside the dock returns straight to the app!
                exitFullscreenPeek(true);
            }
        }
        return;
    }
    if (m_preview.isOpen() && m_pointerSurface == m_preview.surface()) {
        m_preview.onPointerButton(button, state);
        if (!m_preview.isOpen()) m_pointerSurface = nullptr;
        return;
    }
    if (m_launcher.isOpen() && m_pointerSurface == m_launcher.surface()) {
        m_launcher.onPointerButton(button, state);
        if (!m_launcher.isOpen()) m_pointerSurface = nullptr;
        return;
    }
    if (m_dockSettings.isOpen() && m_pointerSurface == m_dockSettings.surface()) {
        m_dockSettings.onPointerButton(button, state, serial, m_seat);
        if (!m_dockSettings.isOpen()) m_pointerSurface = nullptr;
        return;
    }
    if (m_pointerSurface != m_surface) {
        if (state == WL_POINTER_BUTTON_STATE_RELEASED) {
            if (m_dragging) finishDrag();
            m_pressedId.clear();
        }
        return;
    }

    // Handle left-button release (finishes drag-to-reorder OR fires tactile click)
    if (state == WL_POINTER_BUTTON_STATE_RELEASED) {
        if (button == BTN_LEFT && m_dragging) {
            m_pressedId.clear();
            finishDrag();
            return;
        }
        if (button == BTN_LEFT && !m_pressedId.empty()) {
            std::string releasedId = std::move(m_pressedId);
            m_pressedId.clear();
            if (!m_menuOpen && m_hoveredIdx >= 0 && m_hoveredIdx < static_cast<int>(m_items.size()) &&
                m_items[m_hoveredIdx].id == releasedId && !m_items[m_hoveredIdx].removing) {
                handleDockClick(m_hoveredIdx, BTN_LEFT);
            }
            wakeRender();
        }
        return;
    }

    if (state != WL_POINTER_BUTTON_STATE_PRESSED) return;

    if (m_menuOpen && !m_menuClosing) {
        if (button == BTN_LEFT &&
            m_mouseX >= m_menuX && m_mouseX <= m_menuX + m_menuW &&
            m_mouseY >= m_menuY && m_mouseY <= m_menuY + m_menuH) {
            handleContextMenuClick(m_mouseX, m_mouseY);
        } else {
            closeContextMenu();
        }
        wakeRender();
        return;
    }

    if (m_hoveredIdx >= 0 && m_hoveredIdx < static_cast<int>(m_items.size()) && !m_items[m_hoveredIdx].removing) {
        if (button == BTN_LEFT) {
            // Tactile press compression; drag starts if moved >= 10px, click fires on release
            m_pressedId = m_items[m_hoveredIdx].id;
            m_pressStartX = m_mouseX;
            m_pressStartY = m_mouseY;
        } else {
            handleDockClick(m_hoveredIdx, button);
        }
    } else if (button == BTN_RIGHT) {
        openContextMenu(-1, m_mouseX, m_mouseY);
    }
    wakeRender();
}

void DockApp::startDrag(int itemIdx) {
    if (itemIdx < 0 || itemIdx >= static_cast<int>(m_items.size())) return;
    auto &item = m_items[itemIdx];
    if (item.isLauncher || item.removing) return;

    disarmPreviewOpenTimer();
    if (m_preview.isOpen()) m_preview.requestClose();

    const bool horiz = isHorizontal();
    float cursorPrimary = horiz ? float(m_mouseX) : float(m_mouseY);
    float itemPrimary = horiz ? item.cx : item.cy;

    m_dragging = true;
    m_dragOrderChanged = false;
    m_draggedId = item.id;
    m_lastDraggedId = item.id;
    m_pressedId.clear(); // release press squash smoothly into lifted state!
    m_dragPointerOffset = std::clamp(cursorPrimary - itemPrimary, -m_config.icon_size * 0.5f, m_config.icon_size * 0.5f);
    m_dragPrimaryPos = cursorPrimary - m_dragPointerOffset;
    m_dragPrevPrimary = m_dragPrimaryPos;
    m_dragVel = 0.0f;
    m_dragLiftSpring.vel += 2.2f;
    item.offsetSpring.snap(0.0f);
    wakeRender();
}

void DockApp::updateDragReorder(float dt) {
    if (!m_dragging || m_draggedId.empty()) return;
    int dragIdx = findItemIndexById(m_draggedId);
    if (dragIdx < 0 || dragIdx >= static_cast<int>(m_items.size()) || m_items[dragIdx].removing) {
        finishDrag();
        return;
    }

    const bool horiz = isHorizontal();
    const bool draggedPinned = m_items[dragIdx].pinned;

    // Soft elastic clamp to the dragged item's own group bounds (pinned vs unpinned)
    float minBound = 1e9f, maxBound = -1e9f;
    for (const auto &it : m_items) {
        if (it.isLauncher || it.removing || it.pinned != draggedPinned) continue;
        float rc = horiz ? it.restCx : it.restCy;
        minBound = std::min(minBound, rc);
        maxBound = std::max(maxBound, rc);
    }
    if (minBound <= maxBound) {
        float raw = (horiz ? float(m_mouseX) : float(m_mouseY)) - m_dragPointerOffset;
        if (raw < minBound) {
            raw = minBound - (minBound - raw) * 0.25f;
        } else if (raw > maxBound) {
            raw = maxBound + (raw - maxBound) * 0.25f;
        }
        m_dragPrimaryPos = raw;
    }

    float instVel = (dt > 0.0005f) ? ((m_dragPrimaryPos - m_dragPrevPrimary) / dt) : 0.0f;
    float velAlpha = 1.0f - std::exp(-22.0f * dt);
    m_dragVel += (std::clamp(instVel, -3200.0f, 3200.0f) - m_dragVel) * velAlpha;
    m_dragPrevPrimary = m_dragPrimaryPos;

    std::vector<DragSlotInfo> slots;
    slots.reserve(m_items.size());
    for (const auto &it : m_items) {
        slots.push_back({it.pinned, it.isLauncher, it.removing, horiz ? it.restCx : it.restCy});
    }

    int targetIdx = computeDragReorderTargetIdx(slots, dragIdx, m_dragPrimaryPos);
    if (targetIdx == dragIdx) return;

    // Record each item's current pure slot center (without spring offset) so neighbors glide seamlessly!
    std::unordered_map<std::string, float> prevSlot;
    prevSlot.reserve(m_items.size());
    for (const auto &it : m_items) {
        float cur = horiz ? it.cx : it.cy;
        prevSlot[it.id] = cur - it.offsetSpring.val;
    }

    if (targetIdx < dragIdx) {
        std::rotate(m_items.begin() + targetIdx, m_items.begin() + dragIdx, m_items.begin() + dragIdx + 1);
    } else {
        std::rotate(m_items.begin() + dragIdx, m_items.begin() + dragIdx + 1, m_items.begin() + targetIdx + 1);
    }

    // Keep m_config.pinned_apps in exact sync with pinned order
    if (draggedPinned) {
        std::vector<std::string> newPinned;
        for (const auto &it : m_items) {
            if (it.pinned && !it.isLauncher && !it.removing) {
                newPinned.push_back(it.id);
            }
        }
        m_config.pinned_apps = std::move(newPinned);
    }
    m_dragOrderChanged = true;

    // Recompute new slot centers, then inject exact delta into each shifted neighbor's offsetSpring!
    computeLayout();
    for (auto &it : m_items) {
        if (it.id == m_draggedId) continue;
        auto pit = prevSlot.find(it.id);
        if (pit == prevSlot.end()) continue;
        float newSlot = (horiz ? it.cx : it.cy) - it.offsetSpring.val;
        float delta = pit->second - newSlot;
        if (std::abs(delta) > 1.0f) {
            it.offsetSpring.val += delta;
            it.scaleSpring.vel += 1.35f; // subtle elastic jelly nudge as neighbor glides across!
        }
    }
}

void DockApp::finishDrag() {
    if (!m_dragging) return;
    int dragIdx = findItemIndexById(m_draggedId);
    bool wasPinned = false;
    if (dragIdx >= 0 && dragIdx < static_cast<int>(m_items.size())) {
        auto &item = m_items[dragIdx];
        wasPinned = item.pinned;
        const bool horiz = isHorizontal();
        // Temporarily end drag so computeLayout gives the exact resting slot for the dropped icon
        m_dragging = false;
        computeLayout();
        float slotPrimary = (horiz ? item.cx : item.cy) - item.offsetSpring.val;
        item.offsetSpring.val = m_dragPrimaryPos - slotPrimary;
        item.offsetSpring.vel = std::clamp(m_dragVel * 0.35f, -1800.0f, 1800.0f);
    } else {
        m_dragging = false;
    }

    if (m_dragOrderChanged && wasPinned) {
        m_ignoreConfigUntil = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
        saveConfig(m_config);
    }

    m_dragOrderChanged = false;
    m_draggedId.clear();
    m_dragVel = 0.0f;
    updateMinimizedGeometries();
    wakeRender();
}

void DockApp::handleDockClick(int itemIdx, uint32_t button) {
    if (itemIdx < 0 || itemIdx >= static_cast<int>(m_items.size())) return;
    if (m_items[itemIdx].removing) return;

    const std::string itemId = m_items[itemIdx].id;
    disarmPreviewOpenTimer();
    if (m_preview.isOpen()) {
        if (m_items[itemIdx].isLauncher) m_preview.closeImmediate();
        else m_preview.requestClose();
    }
    if (m_items[itemIdx].isLauncher) {
        if (button == BTN_LEFT) {
            m_catalog.rescanIfChanged();
            int edgeMargin = launcherEdgeMargin();
            m_launcher.toggle(
                m_display, m_compositor, m_layerShell, &m_catalog, &m_backdrop, &m_config,
                m_screenW, m_screenH, edgeMargin, m_screenRefreshHz,
                [this](const std::string &id) {
                    return std::any_of(m_config.pinned_apps.begin(), m_config.pinned_apps.end(),
                                       [&](const std::string &p) { return logicIdsMatch(p, id); });
                },
                [this](const std::string &id) {
                    auto it = std::find_if(m_config.pinned_apps.begin(), m_config.pinned_apps.end(),
                                           [&](const std::string &p) { return logicIdsMatch(p, id); });
                    if (it != m_config.pinned_apps.end()) m_config.pinned_apps.erase(it);
                    else m_config.pinned_apps.push_back(id);
                    m_ignoreConfigUntil = std::chrono::steady_clock::now() + std::chrono::milliseconds(400);
                    saveConfig(m_config);
                    rebuildItems();
                    reconfigureLayerSurface();
                    wakeRender();
                },
                [this]() {
                    updateBackdropOverlayWindow();
                    if (m_fullscreenPeek) {
                        updatePeekShieldInputRegion();
                        syncPeekShieldKeyboard();
                    }
                    wakeRender();
                });
            updateBackdropOverlayWindow();
            if (m_fullscreenPeek) {
                updatePeekShieldInputRegion();
                syncPeekShieldKeyboard();
            }
        } else if (button == BTN_RIGHT) {
            openContextMenu(-1, m_items[itemIdx].cx, m_items[itemIdx].cy);
        }
        return;
    }

    if (m_launcher.isOpen()) {
        m_launcher.requestClose();
    }

    if (button == BTN_RIGHT) {
        openContextMenu(itemIdx, m_items[itemIdx].cx, m_items[itemIdx].cy);
        return;
    }

    if (button == BTN_MIDDLE) {
        m_catalog.rescanIfChanged();
        m_catalog.launchById(itemId);
        m_items[itemIdx].bouncePhase = 1.0f;
        if (m_fullscreenPeek) exitFullscreenPeek(false);
        return;
    }

    if (button == BTN_LEFT) {
        std::unordered_map<std::string, WindowLogicInfo> winMap;
        winMap.reserve(m_windows.size());
        for (const auto &[uuid, wp] : m_windows) {
            if (wp) winMap[uuid] = wp->toLogicInfo();
        }

        DockClickDecision dec = decideDockClickAction(
            m_items[itemIdx].windowUuids, winMap, m_stackingOrder, m_showingDesktop,
            m_fullscreenPeek ? m_peekFullscreenUuid : std::string{});

        if (dec.type == DockClickActionType::LaunchApp) {
            m_catalog.rescanIfChanged();
            m_catalog.launchById(itemId);
            m_items[itemIdx].bouncePhase = 1.0f;
            if (m_fullscreenPeek) exitFullscreenPeek(false);
            return;
        }

        auto it = m_windows.find(dec.targetUuid);
        if (it == m_windows.end() || !it->second || !it->second->handle) return;

        // Exit fullscreen peek BEFORE sending window state change so KWin activates/minimizes cleanly
        if (m_fullscreenPeek) {
            exitFullscreenPeek(false);
        }

        switch (dec.type) {
            case DockClickActionType::ExitShowDesktopAndActivate:
                if (m_winMgmt) {
                    org_kde_plasma_window_management_show_desktop(
                        m_winMgmt, ORG_KDE_PLASMA_WINDOW_MANAGEMENT_SHOW_DESKTOP_DISABLED);
                }
                org_kde_plasma_window_set_state(
                    it->second->handle,
                    ORG_KDE_PLASMA_WINDOW_MANAGEMENT_STATE_ACTIVE | ORG_KDE_PLASMA_WINDOW_MANAGEMENT_STATE_MINIMIZED,
                    ORG_KDE_PLASMA_WINDOW_MANAGEMENT_STATE_ACTIVE);
                break;

            case DockClickActionType::UnminimizeAndActivate:
            case DockClickActionType::Activate:
                org_kde_plasma_window_set_state(
                    it->second->handle,
                    ORG_KDE_PLASMA_WINDOW_MANAGEMENT_STATE_ACTIVE | ORG_KDE_PLASMA_WINDOW_MANAGEMENT_STATE_MINIMIZED,
                    ORG_KDE_PLASMA_WINDOW_MANAGEMENT_STATE_ACTIVE);
                break;

            case DockClickActionType::Minimize:
                org_kde_plasma_window_set_state(
                    it->second->handle,
                    ORG_KDE_PLASMA_WINDOW_MANAGEMENT_STATE_MINIMIZED,
                    ORG_KDE_PLASMA_WINDOW_MANAGEMENT_STATE_MINIMIZED);
                break;

            default:
                break;
        }
        if (m_display) wl_display_flush(m_display);
    }
}

void DockApp::openContextMenu(int itemIdx, double x, double y) {
    disarmPreviewOpenTimer();
    if (m_preview.isOpen()) m_preview.requestClose();
    m_menuItems.clear();
    m_menuTargetId.clear();

    if (itemIdx >= 0 && itemIdx < static_cast<int>(m_items.size()) && !m_items[itemIdx].removing) {
        const auto &item = m_items[itemIdx];
        m_menuTargetId = item.id;
        m_menuItems.push_back({"Новое окно", 0, false});

        if (!item.windowUuids.empty()) {
            const char *toggleLbl = (m_showingDesktop || item.minimizedOnly)
                ? "Развернуть"
                : (item.active ? "Свернуть" : "Показать");
            m_menuItems.push_back({toggleLbl, 5, false});
        }

        m_menuItems.push_back({item.pinned ? "Открепить от дока" : "Закрепить в доке", 1, false});

        if (!item.windowUuids.empty()) {
            std::string closeLbl = (item.windowUuids.size() > 1)
                ? ("Закрыть окна (" + std::to_string(item.windowUuids.size()) + ")")
                : "Закрыть окно";
            m_menuItems.push_back({closeLbl, 2, true});
            m_menuItems.push_back({"Убить дерево", 4, false});
        }
    }
    m_menuItems.push_back({"Настройки дока…", 3, !m_menuItems.empty()});

    m_menuW = 196.0;
    double h = kMenuPadY * 2.0;
    for (const auto &mi : m_menuItems) {
        if (mi.separatorBefore) h += kMenuSepH;
        h += kMenuRowH;
    }
    m_menuH = h;

    switch (m_config.position) {
        case DockPosition::Bottom:
            m_menuX = std::clamp(x - m_menuW * 0.5, 6.0, std::max(6.0, m_surfaceW - m_menuW - 6.0));
            m_menuY = std::clamp(double(m_restPillY) - m_menuH - 10.0, 6.0, std::max(6.0, m_surfaceH - m_menuH - 6.0));
            break;
        case DockPosition::Top:
            m_menuX = std::clamp(x - m_menuW * 0.5, 6.0, std::max(6.0, m_surfaceW - m_menuW - 6.0));
            m_menuY = std::clamp(double(m_restPillY + m_restPillH) + 10.0, 6.0, std::max(6.0, m_surfaceH - m_menuH - 6.0));
            break;
        case DockPosition::Left:
            m_menuX = std::clamp(double(m_restPillX + m_restPillW) + 10.0, 6.0, std::max(6.0, m_surfaceW - m_menuW - 6.0));
            m_menuY = std::clamp(y - m_menuH * 0.5, 6.0, std::max(6.0, m_surfaceH - m_menuH - 6.0));
            break;
        case DockPosition::Right:
            m_menuX = std::clamp(double(m_restPillX) - m_menuW - 10.0, 6.0, std::max(6.0, m_surfaceW - m_menuW - 6.0));
            m_menuY = std::clamp(y - m_menuH * 0.5, 6.0, std::max(6.0, m_surfaceH - m_menuH - 6.0));
            break;
    }

    m_menuHover = -1;
    m_menuHoverYSpring.snap(-1.0f);
    m_menuHoverAlpha = 0.0f;
    m_menuSpring.snap(0.0f);
    m_menuSpring.vel = 1.8f; // crisp elastic pop-in impulse
    m_menuAlpha = 0.0f;
    m_menuOpen = true;
    m_menuClosing = false;
    disarmHideGraceTimer();

    if (m_layerSurface) {
        zwlr_layer_surface_v1_set_keyboard_interactivity(
            m_layerSurface, ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_ON_DEMAND);
    }
    updateInputRegion();
    if (m_surface) wl_surface_commit(m_surface);
    if (m_fullscreenPeek) {
        updatePeekShieldInputRegion();
        syncPeekShieldKeyboard();
    }
}

void DockApp::closeContextMenu() {
    if (!m_menuOpen || m_menuClosing) return;
    m_menuClosing = true;
    m_menuHover = -1;
    if (m_layerSurface) {
        zwlr_layer_surface_v1_set_keyboard_interactivity(
            m_layerSurface, ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_NONE);
    }
    updateInputRegion();
    if (m_surface) wl_surface_commit(m_surface);
    if (m_fullscreenPeek) {
        updatePeekShieldInputRegion();
        syncPeekShieldKeyboard();
    }
}

void DockApp::handleContextMenuClick(double, double y) {
    int idx = -1;
    double curY = m_menuY + kMenuPadY;
    for (size_t i = 0; i < m_menuItems.size(); ++i) {
        if (m_menuItems[i].separatorBefore) curY += kMenuSepH;
        if (y >= curY && y < curY + kMenuRowH) {
            idx = static_cast<int>(i);
            break;
        }
        curY += kMenuRowH;
    }
    if (idx < 0 || idx >= static_cast<int>(m_menuItems.size())) {
        closeContextMenu();
        return;
    }
    int action = m_menuItems[idx].action;
    std::string targetId = m_menuTargetId;
    closeContextMenu();

    int target = findItemIndexById(targetId);

    if (action == 0 && target >= 0) {
        m_catalog.rescanIfChanged();
        m_catalog.launchById(m_items[target].id);
        m_items[target].bouncePhase = 1.0f;
        if (m_fullscreenPeek) exitFullscreenPeek(false);
    } else if (action == 5 && target >= 0) {
        handleDockClick(target, BTN_LEFT);
    } else if (action == 1 && !targetId.empty()) {
        auto it = std::find_if(m_config.pinned_apps.begin(), m_config.pinned_apps.end(),
                               [&](const std::string &p) { return logicIdsMatch(p, targetId); });
        if (it != m_config.pinned_apps.end()) m_config.pinned_apps.erase(it);
        else m_config.pinned_apps.push_back(targetId);
        m_ignoreConfigUntil = std::chrono::steady_clock::now() + std::chrono::milliseconds(400);
        saveConfig(m_config);
        rebuildItems();
        reconfigureLayerSurface();
    } else if (action == 2 && target >= 0) {
        for (const auto &u : m_items[target].windowUuids) {
            auto it = m_windows.find(u);
            if (it != m_windows.end() && it->second && it->second->handle) {
                org_kde_plasma_window_close(it->second->handle);
            }
        }
        if (m_display) wl_display_flush(m_display);
    } else if (action == 4 && target >= 0) {
        std::unordered_set<uint32_t> killedPids;
        for (const auto &u : m_items[target].windowUuids) {
            auto it = m_windows.find(u);
            if (it != m_windows.end() && it->second) {
                uint32_t pid = it->second->pid;
                if (pid > 1 && killedPids.insert(pid).second) {
                    killProcessTree(pid);
                } else if (it->second->handle) {
                    org_kde_plasma_window_close(it->second->handle);
                }
            }
        }
        if (m_display) wl_display_flush(m_display);
    } else if (action == 3) {
        if (m_fullscreenPeek) exitFullscreenPeek(false);
        openDockSettings();
    }
}

void DockApp::clearTintedIconCache() {
    for (auto &[k, surf] : m_tintedIconCache) {
        if (surf) cairo_surface_destroy(surf);
    }
    m_tintedIconCache.clear();
}

cairo_surface_t *DockApp::getDockIconSurface(const std::string &iconName, const std::string &label) {
    cairo_surface_t *base = m_catalog.getIconSurface(iconName, label);
    if (!base || m_config.icon_tint_mode == 0) {
        return base;
    }

    if (m_cachedTintMode != m_config.icon_tint_mode ||
        std::abs(m_cachedTintR - m_config.icon_tint_r) > 0.003f ||
        std::abs(m_cachedTintG - m_config.icon_tint_g) > 0.003f ||
        std::abs(m_cachedTintB - m_config.icon_tint_b) > 0.003f ||
        std::abs(m_cachedTintStr - m_config.icon_tint_strength) > 0.003f) {
        clearTintedIconCache();
        m_cachedTintMode = m_config.icon_tint_mode;
        m_cachedTintR = m_config.icon_tint_r;
        m_cachedTintG = m_config.icon_tint_g;
        m_cachedTintB = m_config.icon_tint_b;
        m_cachedTintStr = m_config.icon_tint_strength;
    }

    std::string key = iconName + "|" + label;
    if (auto it = m_tintedIconCache.find(key); it != m_tintedIconCache.end()) {
        return it->second;
    }

    cairo_surface_t *tinted = createIos26TintedSurface(
        base, m_config.icon_tint_mode,
        m_config.icon_tint_r, m_config.icon_tint_g, m_config.icon_tint_b,
        m_config.icon_tint_strength);
    if (!tinted) return base;
    m_tintedIconCache[key] = tinted;
    return tinted;
}

void DockApp::updateAnimations(float rawDt) {
    float dt = safeAnimDt(rawDt, m_animating, m_screenRefreshHz);
    m_animClockSec += dt;
    bool stillMoving = false;

    const bool menuInteractive = m_menuOpen && !m_menuClosing;
    const bool fsSuppressed = (std::chrono::steady_clock::now() < m_suppressFsHideUntil);
    const bool fullscreenHide = m_fullscreenActive && m_config.hide_on_fullscreen && !m_fullscreenPeek && !fsSuppressed;
    const bool dodgeHide = !m_fullscreenPeek && !m_dragging &&
                           (m_config.auto_hide || (m_maximizedActive && m_config.dodge_maximized)) &&
                           !m_pointerInsideDock && !m_hideGraceActive && !menuInteractive &&
                           !m_launcher.isOpen() && !m_preview.isOpen();
    const bool shouldHide = fullscreenHide || dodgeHide;

    // Elastic iOS 26/27 Liquid Glass spring for dock reveal & crisp settle for hide
    // Tight settle thresholds keep the full bounce visible while sleeping promptly once sub-pixel!
    float targetVis = shouldHide ? 0.0f : 1.0f;
    if (shouldHide) {
        m_visSpring.step(targetVis, fullscreenHide ? 0.24f : 0.28f, 0.92f, dt, 0.004f, 0.025f, stillMoving);
    } else {
        m_visSpring.step(targetVis, 0.40f, 0.58f, dt, 0.003f, 0.025f, stillMoving);
    }
    m_visibility = std::clamp(m_visSpring.val, 0.0f, 1.0f);

    // Elastic context menu spring + jelly hover droplet
    if (menuInteractive) {
        m_menuSpring.step(1.0f, 0.30f, 0.56f, dt, 0.004f, 0.03f, stillMoving);
        m_menuAlpha = expApproach(m_menuAlpha, 1.0f, 24.0f, dt, 0.008f, stillMoving);
    } else if (m_menuOpen) {
        m_menuSpring.step(0.0f, 0.22f, 0.92f, dt, 0.006f, 0.03f, stillMoving);
        m_menuAlpha = expApproach(m_menuAlpha, 0.0f, 26.0f, dt, 0.008f, stillMoving);
    }
    if (m_menuClosing && m_menuAlpha <= 0.008f && m_menuSpring.val <= 0.04f) {
        m_menuOpen = false;
        m_menuClosing = false;
        m_menuTargetId.clear();
        m_menuSpring.snap(0.0f);
        m_menuAlpha = 0.0f;
        m_menuHoverAlpha = 0.0f;
    }
    if (menuInteractive && m_menuHover >= 0 && m_menuHover < static_cast<int>(m_menuItems.size())) {
        float targetHY = static_cast<float>(kMenuPadY);
        for (int i = 0; i <= m_menuHover; ++i) {
            if (m_menuItems[i].separatorBefore) targetHY += static_cast<float>(kMenuSepH);
            if (i < m_menuHover) targetHY += static_cast<float>(kMenuRowH);
        }
        if (m_menuHoverYSpring.val < 0.0f || m_menuHoverAlpha < 0.05f) {
            m_menuHoverYSpring.snap(targetHY);
        } else {
            m_menuHoverYSpring.step(targetHY, 0.22f, 0.56f, dt, 0.40f, 3.0f, stillMoving);
        }
        m_menuHoverAlpha = expApproach(m_menuHoverAlpha, 1.0f, 24.0f, dt, 0.01f, stillMoving);
    } else {
        m_menuHoverAlpha = expApproach(m_menuHoverAlpha, 0.0f, 24.0f, dt, 0.01f, stillMoving);
    }

    // Spring-driven item add/remove, squishy press, and elastic active indicator
    bool pruned = false;
    bool anyAttention = false;
    for (auto &item : m_items) {
        if (item.removing) {
            item.presenceSpring.step(0.0f, 0.26f, 0.92f, dt, 0.005f, 0.025f, stillMoving);
        } else {
            item.presenceSpring.step(1.0f, 0.36f, 0.58f, dt, 0.004f, 0.025f, stillMoving);
        }

        float targetRun = (!item.windowUuids.empty() && !item.removing) ? 1.0f : 0.0f;
        item.runningGlow = expApproach(item.runningGlow, targetRun, 14.0f, dt, 0.01f, stillMoving);

        float targetGlow = (item.active && !item.removing) ? 1.0f : 0.0f;
        item.activeGlowSpring.step(targetGlow, 0.28f, 0.58f, dt, 0.008f, 0.04f, stillMoving);

        float targetMinDim = (item.minimizedOnly && !item.active && !item.removing) ? 1.0f : 0.0f;
        item.minDim = expApproach(item.minDim, targetMinDim, 12.0f, dt, 0.01f, stillMoving);

        // Underdamped squishy press & elastic jelly rebound on release!
        float targetPress = (!m_pressedId.empty() && item.id == m_pressedId && !item.removing) ? 1.0f : 0.0f;
        item.pressSpring.step(targetPress, targetPress > 0.5f ? 0.16f : 0.26f,
                              targetPress > 0.5f ? 0.72f : 0.46f, dt, 0.005f, 0.035f, stillMoving);

        // Buttery elastic reorder glide for swapped neighbors & dropped icon snap-in!
        if (!m_dragging || item.id != m_draggedId) {
            item.offsetSpring.step(0.0f, 0.28f, 0.60f, dt, 0.25f, 2.5f, stillMoving);
        }

        if (item.demandsAttention && !item.removing && !item.active && m_visibility > 0.05f) {
            anyAttention = true;
        }
    }
    m_dragLiftSpring.step(m_dragging ? 1.0f : 0.0f, m_dragging ? 0.24f : 0.26f,
                          m_dragging ? 0.56f : 0.68f, dt, 0.004f, 0.025f, stillMoving);
    if (!m_dragging && m_dragLiftSpring.val <= 0.005f) {
        m_lastDraggedId.clear();
    }
    if (m_dragging) {
        updateDragReorder(dt);
        stillMoving = true;
    }
    // Never keep the dock spinning at 240Hz indefinitely just for an unread badge pulse;
    // the periodic 500ms timer ticks the subtle attention pulse with ~0% CPU instead!
    m_hasAttentionItem = anyAttention;

    for (size_t i = 0; i < m_items.size(); ) {
        if (m_items[i].removing && m_items[i].presenceSpring.val <= 0.005f) {
            if (m_lastTooltipId == m_items[i].id) {
                m_lastTooltipId.clear();
            }
            m_items.erase(m_items.begin() + static_cast<ptrdiff_t>(i));
            pruned = true;
        } else {
            ++i;
        }
    }
    if (pruned) {
        m_uiDirty = true;
    }

    // Hover & oscillation-free elastic magnification evaluated against unmagnified resting centers
    m_hoveredIdx = -1;
    const bool horiz = isHorizontal();
    const float cursorPrimary = horiz ? float(m_mouseX) : float(m_mouseY);
    const float cursorCross = horiz ? float(m_mouseY) : float(m_mouseX);
    const bool hoverActive = m_pointerInsideDock && !menuInteractive && !m_dragging && m_visibility > 0.25f;

    bool inCrossBand = false;
    if (hoverActive && m_restPillW > 4.0f && m_restPillH > 4.0f) {
        float magHead = m_config.icon_size * std::max(0.0f, m_config.magnification - 1.0f) + 14.0f;
        switch (m_config.position) {
            case DockPosition::Bottom:
                inCrossBand = (cursorCross >= m_pillY - magHead && cursorCross <= float(m_surfaceH));
                break;
            case DockPosition::Top:
                inCrossBand = (cursorCross >= 0.0f && cursorCross <= m_pillY + m_pillH + magHead);
                break;
            case DockPosition::Left:
                inCrossBand = (cursorCross >= 0.0f && cursorCross <= m_pillX + m_pillW + magHead);
                break;
            case DockPosition::Right:
                inCrossBand = (cursorCross >= m_pillX - magHead && cursorCross <= float(m_surfaceW));
                break;
        }
    }

    float bestDist = 1e9f;
    for (size_t i = 0; i < m_items.size(); ++i) {
        bool interactive = !m_items[i].removing && m_items[i].presenceSpring.val >= 0.35f;
        float restPrimary = horiz ? m_items[i].restCx : m_items[i].restCy;
        float curPrimary = horiz ? m_items[i].cx : m_items[i].cy;
        float targetScale = 1.0f;

        if (hoverActive && inCrossBand && interactive && m_config.magnification > 1.005f) {
            targetScale = computeMagnificationScale(
                cursorPrimary, restPrimary, m_config.magnification, m_config.magnification_radius);
        }

        if (hoverActive && inCrossBand && interactive) {
            float dPrimary = std::abs(cursorPrimary - curPrimary);
            float hitHalf = (m_items[i].drawSize + m_config.icon_spacing) * 0.56f;
            if (dPrimary <= hitHalf && dPrimary < bestDist) {
                bestDist = dPrimary;
                m_hoveredIdx = static_cast<int>(i);
            }
        }

        // Lively buoyant spring magnification (iOS/macOS glass bead elasticity!)
        m_items[i].scaleSpring.step(targetScale, 0.26f, 0.58f, dt, 0.0025f, 0.03f, stillMoving);

        if (m_items[i].bouncePhase > 0.0f) {
            m_items[i].bouncePhase = std::max(0.0f, m_items[i].bouncePhase - dt * 1.40f);
            stillMoving = true;
        }
    }

    // Step elastic pill primary span spring (drives Liquid Glass pill breathing & cross-axis jelly squish!)
    float desiredPillPrimary = 0.0f;
    {
        int sepAfterIdx = -1;
        float unpinnedP = 0.0f;
        for (size_t i = 0; i < m_items.size(); ++i) {
            float p = std::clamp(m_items[i].presenceSpring.val, 0.0f, 1.0f);
            if (!m_items[i].pinned) unpinnedP = std::max(unpinnedP, p);
            if (sepAfterIdx < 0 && i + 1 < m_items.size() && m_items[i].pinned && !m_items[i + 1].pinned) {
                sepAfterIdx = static_cast<int>(i);
            }
        }
        float sepGap = (sepAfterIdx >= 0) ? (14.0f * unpinnedP) : 0.0f;
        for (size_t i = 0; i < m_items.size(); ++i) {
            float p = std::clamp(m_items[i].presenceSpring.val, 0.0f, 1.0f);
            float s = std::max(0.75f, m_items[i].scaleSpring.val);
            desiredPillPrimary += (m_config.icon_size * s) * p;
            if (i > 0) desiredPillPrimary += m_config.icon_spacing * p;
        }
        desiredPillPrimary += sepGap + m_config.padding_x * 2.0f;
    }
    if (m_pillSpanSpring.val <= 1.0f) {
        m_pillSpanSpring.snap(desiredPillPrimary);
    } else {
        m_pillSpanSpring.step(desiredPillPrimary, 0.32f, 0.58f, dt, 0.35f, 2.5f, stillMoving);
    }

    // Recompute layout immediately so tooltip tracking uses current-frame coordinates (zero 1-frame lag!)
    computeLayout();

    // Manage multi-window hover preview trigger (550ms intentional hover; instant switch when already open)
    if (m_hoveredIdx >= 0 && m_hoveredIdx < static_cast<int>(m_items.size()) &&
        !menuInteractive && !m_launcher.isOpen() && m_visibility > 0.55f &&
        !m_items[m_hoveredIdx].isLauncher && m_items[m_hoveredIdx].windowUuids.size() >= 2) {
        const std::string &hovId = m_items[m_hoveredIdx].id;
        disarmPreviewCloseTimer();
        if (m_preview.isOpen()) {
            if (m_preview.appId() != hovId || m_preview.isClosing()) {
                disarmPreviewOpenTimer();
                openPreviewForItem(m_hoveredIdx);
            }
        } else if (m_previewPendingId != hovId) {
            armPreviewOpenTimer(hovId);
        }
    } else {
        if (!m_previewPendingId.empty()) {
            disarmPreviewOpenTimer();
        }
        if (m_preview.isOpen() && !m_preview.isClosing() && !m_pointerInsidePreview && !m_previewCloseArmed) {
            armPreviewCloseTimer(260);
        }
    }

    updateTooltipTracking(dt, stillMoving);

    if (stillMoving) m_uiDirty = true;
    m_animating = stillMoving;
}

void DockApp::updateTooltipTracking(float dt, bool &stillMoving) {
    const bool menuInteractive = m_menuOpen && !m_menuClosing;
    const bool previewSuppressesTip =
        m_preview.isOpen() && !m_preview.isClosing() &&
        m_hoveredIdx >= 0 && m_hoveredIdx < static_cast<int>(m_items.size()) &&
        m_items[m_hoveredIdx].id == m_preview.appId();
    float targetTip = (m_config.show_tooltips && m_hoveredIdx >= 0 && !menuInteractive &&
                       !previewSuppressesTip && m_visibility > 0.45f) ? 1.0f : 0.0f;

    if (m_hoveredIdx >= 0 && m_hoveredIdx < static_cast<int>(m_items.size())) {
        const auto &hov = m_items[m_hoveredIdx];
        const float base = m_config.icon_size;
        const float p = std::clamp(hov.presenceSpring.val, 0.0f, 1.0f);
        const float restingLift = (hov.drawSize - base) * 0.46f * p;
        float baseCenterY = m_pillY + m_pillH * 0.5f;
        float baseCenterX = m_pillX + m_pillW * 0.5f;

        float targetAnchorPrimary = isHorizontal() ? hov.cx : hov.cy;
        float targetCross = 0.0f;
        if (m_config.position == DockPosition::Bottom) {
            float steadyCy = baseCenterY - restingLift;
            targetCross = std::max(4.0f, steadyCy - hov.drawSize * 0.5f - 10.0f);
        } else if (m_config.position == DockPosition::Top) {
            float steadyCy = baseCenterY + restingLift;
            targetCross = steadyCy + hov.drawSize * 0.5f + 10.0f;
        } else if (m_config.position == DockPosition::Left) {
            float steadyCx = baseCenterX + restingLift;
            targetCross = steadyCx + hov.drawSize * 0.5f + 10.0f;
        } else {
            float steadyCx = baseCenterX - restingLift;
            targetCross = std::max(4.0f, steadyCx - hov.drawSize * 0.5f - 10.0f);
        }

        if (hov.id != m_lastTooltipId) {
            if (m_tooltipAlpha < 0.08f || m_tooltipCxSpring.val < 0.0f) {
                m_tooltipCxSpring.snap(targetAnchorPrimary);
                m_tooltipYSpring.snap(targetCross);
                m_tooltipWSpring.snap(-1.0f);
                m_tooltipSlideSpring.snap(0.0f);
                m_tooltipSlideSpring.vel = 1.6f;
            }
            m_lastTooltipId = hov.id;
        }
        m_tooltipText = hov.label;
        m_tooltipCxSpring.step(targetAnchorPrimary, 0.24f, 0.58f, dt, 0.40f, 3.5f, stillMoving);
        if (m_tooltipYSpring.val < 0.0f) {
            m_tooltipYSpring.snap(targetCross);
        } else {
            m_tooltipYSpring.step(targetCross, 0.26f, 0.64f, dt, 0.40f, 3.0f, stillMoving);
        }
        if (m_tooltipTargetW > 4.0f) {
            if (m_tooltipWSpring.val < 0.0f) {
                m_tooltipWSpring.snap(m_tooltipTargetW);
            } else {
                m_tooltipWSpring.step(m_tooltipTargetW, 0.28f, 0.58f, dt, 0.45f, 3.0f, stillMoving);
            }
        }
    } else if (m_tooltipAlpha <= 0.01f) {
        m_lastTooltipId.clear();
        m_tooltipCxSpring.snap(-1.0f);
        m_tooltipYSpring.snap(-1.0f);
        m_tooltipWSpring.snap(-1.0f);
    }

    float tipAlphaRate = (targetTip > m_tooltipAlpha) ? 20.0f : 24.0f;
    m_tooltipAlpha = expApproach(m_tooltipAlpha, targetTip, tipAlphaRate, dt, 0.008f, stillMoving);

    float targetSlide = (targetTip > 0.5f) ? 1.0f : 0.0f;
    if (targetSlide > 0.5f) {
        m_tooltipSlideSpring.step(1.0f, 0.30f, 0.56f, dt, 0.003f, 0.02f, stillMoving);
    } else {
        m_tooltipSlideSpring.step(0.0f, 0.22f, 0.90f, dt, 0.006f, 0.02f, stillMoving);
    }
}

void DockApp::computeLayout() {
    const bool horiz = isHorizontal();
    const float base = m_config.icon_size;
    const float spacing = m_config.icon_spacing;
    const float edgeMargin = m_config.margin_edge;

    int sepAfterIdx = -1;
    float unpinnedPresence = 0.0f;
    for (size_t i = 0; i < m_items.size(); ++i) {
        float p = std::clamp(m_items[i].presenceSpring.val, 0.0f, 1.0f);
        if (!m_items[i].pinned) {
            unpinnedPresence = std::max(unpinnedPresence, p);
        }
        if (sepAfterIdx < 0 && i + 1 < m_items.size() && m_items[i].pinned && !m_items[i + 1].pinned) {
            sepAfterIdx = static_cast<int>(i);
        }
    }
    const float sepGap = (sepAfterIdx >= 0) ? (14.0f * unpinnedPresence) : 0.0f;
    m_separatorAlpha = (sepAfterIdx >= 0) ? unpinnedPresence : 0.0f;

    float totalPrimary = 0.0f;
    float restTotalPrimary = 0.0f;
    for (size_t i = 0; i < m_items.size(); ++i) {
        float p = std::clamp(m_items[i].presenceSpring.val, 0.0f, 1.0f);
        float s = std::max(0.75f, m_items[i].scaleSpring.val);
        m_items[i].drawSize = base * s;
        totalPrimary += m_items[i].drawSize * p;
        restTotalPrimary += base * p;
        if (i > 0) {
            totalPrimary += spacing * p;
            restTotalPrimary += spacing * p;
        }
    }
    totalPrimary += sepGap;
    restTotalPrimary += sepGap;

    const float rawPillPrimary = totalPrimary + m_config.padding_x * 2.0f;
    const float springPillPrimary = (m_pillSpanSpring.val > 4.0f) ? m_pillSpanSpring.val : rawPillPrimary;
    const float restPillPrimary = restTotalPrimary + m_config.padding_x * 2.0f;
    const float pillCross = base + m_config.padding_y * 2.0f;

    // Combine real-time Liquid Glass jelly deformation from BOTH reveal spring AND width-morph spring!
    JellyScale visJelly = computeSignedJellyScale(m_visSpring.vel, 0.015f, 0.048f);
    JellyScale spanJelly = computeSignedJellyScale(m_pillSpanSpring.vel, 0.00050f, 0.052f);
    float pillPrimary = std::max(40.0f, springPillPrimary * visJelly.perp);
    float jellyCross = std::max(28.0f, pillCross * visJelly.along * spanJelly.perp);

    // m_visSpring.val naturally overshoots ~1.07 on reveal so the dock bounces smoothly past rest!
    const float hideOffset = (1.0f - m_visSpring.val) * (pillCross + edgeMargin + 18.0f);
    const float crossAdjust = (pillCross - jellyCross) * 0.5f;

    if (horiz) {
        m_pillW = pillPrimary;
        m_pillH = jellyCross;
        m_pillX = (m_surfaceW - m_pillW) * 0.5f;
        m_restPillW = restPillPrimary;
        m_restPillH = pillCross;
        m_restPillX = (m_surfaceW - m_restPillW) * 0.5f;
        if (m_config.position == DockPosition::Bottom) {
            m_restPillY = m_surfaceH - pillCross - edgeMargin;
            m_pillY = m_restPillY + crossAdjust + hideOffset;
        } else {
            m_restPillY = edgeMargin;
            m_pillY = m_restPillY + crossAdjust - hideOffset;
        }
    } else {
        m_pillW = jellyCross;
        m_pillH = pillPrimary;
        m_pillY = (m_surfaceH - m_pillH) * 0.5f;
        m_restPillW = pillCross;
        m_restPillH = restPillPrimary;
        m_restPillY = (m_surfaceH - m_restPillH) * 0.5f;
        if (m_config.position == DockPosition::Left) {
            m_restPillX = edgeMargin;
            m_pillX = m_restPillX + crossAdjust - hideOffset;
        } else {
            m_restPillX = m_surfaceW - pillCross - edgeMargin;
            m_pillX = m_restPillX + crossAdjust + hideOffset;
        }
    }

    // Center icon row inside the live pill (even when pill width springs slightly ahead/behind)
    float iconRowStart = (horiz ? (m_surfaceW - rawPillPrimary) * 0.5f : (m_surfaceH - rawPillPrimary) * 0.5f) + m_config.padding_x;
    float cursor = iconRowStart;
    float restCursor = (horiz ? m_restPillX : m_restPillY) + m_config.padding_x;
    m_separatorPos = -1.0f;

    for (size_t i = 0; i < m_items.size(); ++i) {
        float p = std::clamp(m_items[i].presenceSpring.val, 0.0f, 1.0f);
        if (i > 0) {
            cursor += spacing * p;
            restCursor += spacing * p;
        }
        float slotSpan = m_items[i].drawSize * p;
        float restSlotSpan = base * p;
        float bounce = launchBounceHeight(m_items[i].bouncePhase, base);
        float lift = (m_items[i].drawSize - base) * 0.46f * p + bounce;

        if (horiz) {
            float slotCx = cursor + slotSpan * 0.5f;
            m_items[i].cx = (m_dragging && m_items[i].id == m_draggedId)
                ? m_dragPrimaryPos
                : (slotCx + m_items[i].offsetSpring.val);
            m_items[i].restCx = restCursor + restSlotSpan * 0.5f;
            m_items[i].restCy = m_restPillY + m_restPillH * 0.5f;
            float baseCenterY = m_pillY + m_pillH * 0.5f;
            m_items[i].cy = (m_config.position == DockPosition::Bottom)
                ? (baseCenterY - lift)
                : (baseCenterY + lift);
        } else {
            float slotCy = cursor + slotSpan * 0.5f;
            m_items[i].cy = (m_dragging && m_items[i].id == m_draggedId)
                ? m_dragPrimaryPos
                : (slotCy + m_items[i].offsetSpring.val);
            m_items[i].restCy = restCursor + restSlotSpan * 0.5f;
            m_items[i].restCx = m_restPillX + m_restPillW * 0.5f;
            float baseCenterX = m_pillX + m_pillW * 0.5f;
            m_items[i].cx = (m_config.position == DockPosition::Left)
                ? (baseCenterX + lift)
                : (baseCenterX - lift);
        }

        cursor += slotSpan;
        restCursor += restSlotSpan;
        if (static_cast<int>(i) == sepAfterIdx && sepGap > 0.5f) {
            // Center the separator exactly between the last pinned icon and the first unpinned icon
            // (accounting for the icon_spacing added before item i+1!)
            float nextP = (i + 1 < m_items.size()) ? std::clamp(m_items[i + 1].presenceSpring.val, 0.0f, 1.0f) : 1.0f;
            m_separatorPos = cursor + (sepGap + spacing * nextP) * 0.5f;
            cursor += sepGap;
            restCursor += sepGap;
        }
    }
}

void DockApp::updateMinimizedGeometries() {
    if (!m_surface || !m_configured) return;
    const float base = m_config.icon_size;
    for (const auto &item : m_items) {
        if (item.removing || item.presenceSpring.val < 0.5f || item.windowUuids.empty()) continue;
        // Always report stable resting icon coordinates (never off-screen during hide, never 240Hz spam on hover!)
        int x = std::clamp(static_cast<int>(std::round(item.restCx - base * 0.5f)), 0, std::max(0, m_surfaceW - 1));
        int y = std::clamp(static_cast<int>(std::round(item.restCy - base * 0.5f)), 0, std::max(0, m_surfaceH - 1));
        int w = std::max(1, static_cast<int>(std::round(base)));
        int h = std::max(1, static_cast<int>(std::round(base)));
        for (const auto &u : item.windowUuids) {
            auto it = m_windows.find(u);
            if (it == m_windows.end() || !it->second || !it->second->handle) continue;
            auto &win = *it->second;
            if (std::abs(win.lastMinX - x) >= 2 || std::abs(win.lastMinY - y) >= 2 ||
                std::abs(win.lastMinW - w) >= 2 || std::abs(win.lastMinH - h) >= 2) {
                org_kde_plasma_window_set_minimized_geometry(
                    win.handle, m_surface,
                    static_cast<uint32_t>(x), static_cast<uint32_t>(y),
                    static_cast<uint32_t>(w), static_cast<uint32_t>(h));
                win.lastMinX = x;
                win.lastMinY = y;
                win.lastMinW = w;
                win.lastMinH = h;
            }
        }
    }
}

bool DockApp::updateInputRegion() {
    if (!m_compositor || !m_surface) return false;

    InputRegionKey key{};
    const bool menuInteractive = m_menuOpen && !m_menuClosing;

    if (m_fullscreenActive && m_config.hide_on_fullscreen && !m_fullscreenPeek && !menuInteractive && !m_launcher.isOpen()) {
        // Mode 0: Completely click-through when hidden under fullscreen game/video
        key.mode = 0;
    } else if (m_visibility < 0.08f && !m_fullscreenPeek && !menuInteractive &&
               (m_config.auto_hide || (m_maximizedActive && m_config.dodge_maximized))) {
        // Mode 1: Generous hot-edge reveal strip flush with the REAL monitor edge!
        key.mode = 1;
        if (m_config.position == DockPosition::Bottom) {
            int sw = std::min(m_surfaceW, std::max(static_cast<int>(std::ceil(m_restPillW)) + 48, 380));
            key.x = std::max(0, (m_surfaceW - sw) / 2);
            key.y = std::max(0, m_surfaceH - 4);
            key.w = sw;
            key.h = 4;
        } else if (m_config.position == DockPosition::Top) {
            int sw = std::min(m_surfaceW, std::max(static_cast<int>(std::ceil(m_restPillW)) + 48, 380));
            key.x = std::max(0, (m_surfaceW - sw) / 2);
            key.y = 0;
            key.w = sw;
            key.h = 4;
        } else if (m_config.position == DockPosition::Left) {
            int sh = std::min(m_surfaceH, std::max(static_cast<int>(std::ceil(m_restPillH)) + 48, 380));
            key.x = 0;
            key.y = std::max(0, (m_surfaceH - sh) / 2);
            key.w = 4;
            key.h = sh;
        } else {
            int sh = std::min(m_surfaceH, std::max(static_cast<int>(std::ceil(m_restPillH)) + 48, 380));
            key.x = std::max(0, m_surfaceW - 4);
            key.y = std::max(0, (m_surfaceH - sh) / 2);
            key.w = 4;
            key.h = sh;
        }
    } else {
        // Mode 2: Full interactive dock region extending ALL THE WAY to the screen edge
        // so resting cursor at the monitor edge NEVER triggers wl_pointer.leave!
        key.mode = 2;
        int extra = static_cast<int>(std::ceil(m_config.icon_size * std::max(0.0f, m_config.magnification - 1.0f))) + 10;
        int x0 = static_cast<int>(std::floor(m_pillX)) - 8;
        int y0 = static_cast<int>(std::floor(m_pillY)) - 8;
        int x1 = static_cast<int>(std::ceil(m_pillX + m_pillW)) + 8;
        int y1 = static_cast<int>(std::ceil(m_pillY + m_pillH)) + 8;

        if (m_config.position == DockPosition::Bottom) {
            y0 -= extra;
            y1 = m_surfaceH;
        } else if (m_config.position == DockPosition::Top) {
            y0 = 0;
            y1 += extra;
        } else if (m_config.position == DockPosition::Left) {
            x0 = 0;
            x1 += extra;
        } else {
            x0 -= extra;
            x1 = m_surfaceW;
        }

        x0 = std::clamp(x0, 0, m_surfaceW);
        y0 = std::clamp(y0, 0, m_surfaceH);
        x1 = std::clamp(x1, x0, m_surfaceW);
        y1 = std::clamp(y1, y0, m_surfaceH);
        key.x = x0;
        key.y = y0;
        key.w = x1 - x0;
        key.h = y1 - y0;
    }

    if (m_menuOpen) {
        int mx0 = std::clamp(static_cast<int>(std::floor(m_menuX)) - 2, 0, m_surfaceW);
        int my0 = std::clamp(static_cast<int>(std::floor(m_menuY)) - 2, 0, m_surfaceH);
        int mx1 = std::clamp(static_cast<int>(std::ceil(m_menuX + m_menuW)) + 2, mx0, m_surfaceW);
        int my1 = std::clamp(static_cast<int>(std::ceil(m_menuY + m_menuH)) + 2, my0, m_surfaceH);
        // Bridge the small gap between pill and menu so pointer never leaves surface while moving to menu
        if (m_config.position == DockPosition::Bottom) my1 = std::min(m_surfaceH, my1 + 14);
        else if (m_config.position == DockPosition::Top) my0 = std::max(0, my0 - 14);
        else if (m_config.position == DockPosition::Left) mx0 = std::max(0, mx0 - 14);
        else mx1 = std::min(m_surfaceW, mx1 + 14);
        key.mx = mx0;
        key.my = my0;
        key.mw = mx1 - mx0;
        key.mh = my1 - my0;
    }

    if (key == m_lastInputKey) {
        return false;
    }
    m_lastInputKey = key;

    wl_region *region = wl_compositor_create_region(m_compositor);
    if (key.mode != 0 && key.w > 0 && key.h > 0) {
        wl_region_add(region, key.x, key.y, key.w, key.h);
    }
    if (key.mw > 0 && key.mh > 0) {
        wl_region_add(region, key.mx, key.my, key.mw, key.mh);
    }
    wl_surface_set_input_region(m_surface, region);
    wl_region_destroy(region);
    if (m_fullscreenPeek) {
        updatePeekShieldInputRegion();
    }
    return true;
}

GlassStateSnapshot DockApp::buildGlassSnapshot() const {
    GlassStateSnapshot snap{};
    snap.pill_x = m_pillX;
    snap.pill_y = m_pillY;
    snap.pill_w = m_pillW;
    snap.pill_h = m_pillH;
    snap.tooltip_x = m_tooltipX;
    snap.tooltip_y = m_tooltipY;
    snap.tooltip_w = m_tooltipW;
    snap.tooltip_h = m_tooltipH;
    snap.tooltip_radius = 9.0f;
    snap.tooltip_alpha = m_tooltipAlpha;
    snap.corner_radius = m_config.corner_radius;
    snap.bevel_width = m_config.bevel_width;
    snap.refraction_strength = m_config.refraction_strength;
    snap.blur_radius = m_config.blur_radius;
    snap.frost = m_config.frost;
    snap.dispersion = m_config.dispersion;
    snap.tint_r = m_config.tint_r;
    snap.tint_g = m_config.tint_g;
    snap.tint_b = m_config.tint_b;
    snap.tint_a = m_config.tint_a;
    snap.rim_intensity = m_config.rim_intensity;
    snap.opacity = visibilityOpacity(m_visibility);
    snap.enabled = m_config.glass_enabled ? 1u : 0u;
    return snap;
}

void DockApp::syncGlassState(const GlassStateSnapshot &snap) {
    if (!m_glassState) return;
    auto now = std::chrono::steady_clock::now();
    uint64_t hb = m_glassState->kwin_heartbeat.load(std::memory_order_relaxed);
    if (hb != m_lastHeartbeat) {
        m_lastHeartbeat = hb;
        m_lastHeartbeatTime = now;
        m_kwinGlassActive = true;
    } else if (std::chrono::duration<double>(now - m_lastHeartbeatTime).count() > 2.0) {
        m_kwinGlassActive = false;
    }
    writeGlassSnapshot(m_glassState, snap);
}

void DockApp::renderUiToCairo(bool drawFallbackPill) {
    if (!m_uiSurface || m_uiSurfW != m_surfaceW || m_uiSurfH != m_surfaceH) {
        if (m_uiSurface) cairo_surface_destroy(m_uiSurface);
        m_uiSurface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, m_surfaceW, m_surfaceH);
        m_uiSurfW = m_surfaceW;
        m_uiSurfH = m_surfaceH;
    }

    cairo_t *cr = cairo_create(m_uiSurface);
    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    cairo_set_source_rgba(cr, 0, 0, 0, 0);
    cairo_paint(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_OVER);

    const float visAlpha = visibilityOpacity(m_visibility);

    if (visAlpha > 0.01f) {
        if (drawFallbackPill) {
            drawRoundedRect(cr, m_pillX, m_pillY, m_pillW, m_pillH, m_config.corner_radius);
            cairo_set_source_rgba(cr, m_config.tint_r * 0.20, m_config.tint_g * 0.21, m_config.tint_b * 0.24,
                                  (0.46 + m_config.tint_a * 0.35) * visAlpha);
            cairo_fill_preserve(cr);
            cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.22 * visAlpha);
            cairo_set_line_width(cr, 1.0);
            cairo_stroke(cr);
        }

        if (m_separatorPos > 0.0f && m_separatorAlpha > 0.01f) {
            cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.24 * m_separatorAlpha * visAlpha);
            cairo_set_line_width(cr, 1.0);
            if (isHorizontal()) {
                cairo_move_to(cr, m_separatorPos, m_pillY + 11.0);
                cairo_line_to(cr, m_separatorPos, m_pillY + m_pillH - 11.0);
            } else {
                cairo_move_to(cr, m_pillX + 11.0, m_separatorPos);
                cairo_line_to(cr, m_pillX + m_pillW - 11.0, m_separatorPos);
            }
            cairo_stroke(cr);
        }

        auto drawSingleDockItem = [&](const DockItem &item) {
            float pRaw = item.presenceSpring.val;
            float p = std::clamp(pRaw, 0.0f, 1.0f);
            if (p <= 0.01f) return;
            float itemAlpha = visAlpha * p;

            const bool isElevatedDrag = !m_lastDraggedId.empty() && item.id == m_lastDraggedId &&
                                        (m_dragging || m_dragLiftSpring.val > 0.01f);
            float dragLift = isElevatedDrag ? std::max(0.0f, m_dragLiftSpring.val) : 0.0f;

            // Volume-preserving iOS 26/27 jelly squash-and-stretch:
            // - Press compresses vertically (-13%) and bulges horizontally (+9%), rebounding elastically on release!
            // - Dragging lifts icon (+16% scale, -9px float) with velocity jelly stretch & soft shadow!
            float popScale = std::clamp(0.76f + 0.24f * pRaw, 0.65f, 1.12f) * (1.0f + 0.16f * dragLift);
            float press = item.pressSpring.val;
            float pressSx = std::clamp(1.0f + 0.09f * press, 0.88f, 1.14f);
            float pressSy = std::clamp(1.0f - 0.13f * press, 0.82f, 1.12f);

            JellyScale magJelly = computeSignedJellyScale(item.scaleSpring.vel, 0.020f, 0.055f);
            JellyScale hopJelly = launchBounceJelly(item.bouncePhase);
            float motionVel = (m_dragging && item.id == m_draggedId) ? m_dragVel : item.offsetSpring.vel;
            JellyScale glideJelly = computeJellyScale(motionVel, 0.00018f, 0.09f);

            float iconSx = pressSx * (isHorizontal() ? (magJelly.perp * glideJelly.along) : (magJelly.along * glideJelly.perp)) * hopJelly.perp;
            float iconSy = pressSy * (isHorizontal() ? (magJelly.along * glideJelly.perp) : (magJelly.perp * glideJelly.along)) * hopJelly.along;
            float visW = item.drawSize * popScale * iconSx;
            float visH = item.drawSize * popScale * iconSy;

            float drawCx = item.cx;
            float drawCy = item.cy;
            float floatPx = 9.0f * dragLift;
            if (m_config.position == DockPosition::Bottom) drawCy -= floatPx;
            else if (m_config.position == DockPosition::Top) drawCy += floatPx;
            else if (m_config.position == DockPosition::Left) drawCx += floatPx;
            else drawCx -= floatPx;

            if (item.isLauncher) {
                cairo_save(cr);
                cairo_translate(cr, drawCx, drawCy);
                cairo_scale(cr, iconSx, iconSy);
                drawSearchLauncherIcon(cr, 0.0, 0.0, item.drawSize * popScale, itemAlpha,
                                       m_config.icon_tint_mode, m_config.icon_tint_r,
                                       m_config.icon_tint_g, m_config.icon_tint_b,
                                       m_config.icon_tint_strength);
                cairo_restore(cr);
                return;
            }

            if (dragLift > 0.02f) {
                // Soft contact shadow under lifted dragged icon
                cairo_save(cr);
                cairo_translate(cr, item.cx, item.cy + (isHorizontal() ? 4.0 : 0.0));
                cairo_scale(cr, visW * 0.52, visH * 0.24);
                cairo_pattern_t *sh = cairo_pattern_create_radial(0, 0, 0.1, 0, 0, 1.0);
                cairo_pattern_add_color_stop_rgba(sh, 0.0, 0.0, 0.0, 0.0, 0.42 * std::clamp(dragLift, 0.0f, 1.0f) * itemAlpha);
                cairo_pattern_add_color_stop_rgba(sh, 1.0, 0.0, 0.0, 0.0, 0.0);
                cairo_set_source(cr, sh);
                cairo_arc(cr, 0, 0, 1.0, 0, 2 * M_PI);
                cairo_fill(cr);
                cairo_pattern_destroy(sh);
                cairo_restore(cr);
            }

            cairo_surface_t *icon = getDockIconSurface(item.iconName, item.label);
            if (icon) {
                int iw = cairo_image_surface_get_width(icon);
                int ih = cairo_image_surface_get_height(icon);
                if (iw > 0 && ih > 0) {
                    cairo_save(cr);
                    cairo_translate(cr, drawCx - visW * 0.5, drawCy - visH * 0.5);
                    cairo_scale(cr, visW / double(iw), visH / double(ih));
                    cairo_set_source_surface(cr, icon, 0, 0);
                    cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_BEST);
                    cairo_paint_with_alpha(cr, itemAlpha);
                    cairo_restore(cr);
                }
            }

            // Smoothly morphing running / active / minimized / attention indicator
            if (m_config.show_indicators && item.runningGlow > 0.01f) {
                double runA = std::clamp(double(item.runningGlow), 0.0, 1.0) * (1.0 - 0.65 * std::clamp(double(dragLift), 0.0, 1.0));
                double glowRaw = std::max(0.0, double(item.activeGlowSpring.val));
                double glow = std::clamp(glowRaw, 0.0, 1.0);
                double dim = std::clamp(double(item.minDim), 0.0, 1.0);

                double dotX = item.cx;
                double dotY = item.cy;
                if (m_config.position == DockPosition::Bottom) dotY = m_pillY + m_pillH - 3.9;
                else if (m_config.position == DockPosition::Top) dotY = m_pillY + 3.9;
                else if (m_config.position == DockPosition::Left) dotX = m_pillX + 3.9;
                else dotX = m_pillX + m_pillW - 3.9;

                // Single window: sleek dot morphing into crisp 10px pill when active (with subtle spring overshoot!).
                // Multi-window (2+): up to 3 balanced dots so multi-window apps stand out at a glance!
                int winCount = static_cast<int>(item.windowUuids.size());
                int dotCount = std::clamp(winCount, 1, 3);
                double thickness = (3.4 - 0.5 * dim + 0.5 * glow) * (0.65 + 0.35 * runA);
                double baseAlpha = 0.74 - 0.34 * dim;
                double dotAlpha = baseAlpha + (0.98 - baseAlpha) * glow;

                double ir = 1.0, ig = 1.0, ib = 1.0;
                if (item.demandsAttention && !item.active) {
                    double pulse = 0.5 + 0.5 * std::sin(m_animClockSec * 5.2);
                    ir = 1.0;
                    ig = 0.62 + 0.34 * pulse;
                    ib = 0.28 + 0.40 * pulse;
                    dotAlpha = std::max(dotAlpha, 0.72 + 0.26 * pulse);
                }

                if (dotCount <= 1) {
                    double length = thickness + 6.5 * glowRaw;
                    double wPill = isHorizontal() ? length : thickness;
                    double hPill = isHorizontal() ? thickness : length;
                    drawRoundedRect(cr, dotX - wPill * 0.5, dotY - hPill * 0.5, wPill, hPill, thickness * 0.5);
                    cairo_set_source_rgba(cr, ir, ig, ib, dotAlpha * runA * itemAlpha);
                    cairo_fill(cr);
                } else {
                    double dSize = std::max(2.6, thickness * 0.92);
                    double gap = 2.6;
                    double centerLen = dSize + 3.4 * glowRaw;
                    double totalSpan = (dotCount - 1) * (dSize + gap) + centerLen;
                    double cursor = -totalSpan * 0.5;
                    for (int k = 0; k < dotCount; ++k) {
                        bool isCenter = (k == dotCount / 2);
                        double segLen = isCenter ? centerLen : dSize;
                        double segAlpha = isCenter ? dotAlpha : (dotAlpha * (0.62 + 0.20 * glow));
                        double ox = isHorizontal() ? (dotX + cursor + segLen * 0.5) : dotX;
                        double oy = isHorizontal() ? dotY : (dotY + cursor + segLen * 0.5);
                        double wPill = isHorizontal() ? segLen : dSize;
                        double hPill = isHorizontal() ? dSize : segLen;
                        drawRoundedRect(cr, ox - wPill * 0.5, oy - hPill * 0.5, wPill, hPill, dSize * 0.5);
                        cairo_set_source_rgba(cr, ir, ig, ib, segAlpha * runA * itemAlpha);
                        cairo_fill(cr);
                        cursor += segLen + gap;
                    }
                }
            }
        };

        int topDragIdx = -1;
        for (size_t i = 0; i < m_items.size(); ++i) {
            if (!m_lastDraggedId.empty() && m_items[i].id == m_lastDraggedId &&
                (m_dragging || m_dragLiftSpring.val > 0.01f)) {
                topDragIdx = static_cast<int>(i);
                continue;
            }
            drawSingleDockItem(m_items[i]);
        }
        if (topDragIdx >= 0 && topDragIdx < static_cast<int>(m_items.size())) {
            drawSingleDockItem(m_items[topDragIdx]);
        }

        // Elastic iOS 26/27 Liquid Glass tooltip pill (glides with momentum + velocity jelly stretch!)
        int tipIdx = (m_hoveredIdx >= 0) ? m_hoveredIdx : findItemIndexById(m_lastTooltipId);
        if (m_tooltipAlpha > 0.015f && !m_tooltipText.empty() && tipIdx >= 0 && tipIdx < static_cast<int>(m_items.size())) {
            if (m_tooltipText != m_measuredTooltipText) {
                measurePangoText(cr, m_tooltipText.c_str(), "Adwaita Sans Medium 9.5", m_measuredTooltipW, m_measuredTooltipH);
                m_measuredTooltipText = m_tooltipText;
            }
            int tw = m_measuredTooltipW;
            int th = m_measuredTooltipH;

            float exactW = static_cast<float>(tw + 20.0);
            m_tooltipTargetW = exactW;
            if (m_tooltipWSpring.val < 0.0f) m_tooltipWSpring.snap(exactW);
            if (std::abs(m_tooltipWSpring.val - exactW) > 0.5f) {
                m_animating = true;
            }

            float pop = m_tooltipSlideSpring.val;
            float popScale = std::clamp(0.84f + 0.16f * pop, 0.72f, 1.08f);
            JellyScale glideJelly = computeJellyScale(m_tooltipCxSpring.vel, 0.00028f, 0.14f);
            JellyScale popJelly = computeSignedJellyScale(m_tooltipSlideSpring.vel, 0.015f, 0.06f);
            float tipSx = popScale * (isHorizontal() ? (glideJelly.along * popJelly.perp) : (glideJelly.perp * popJelly.along));
            float tipSy = popScale * (isHorizontal() ? (glideJelly.perp * popJelly.along) : (glideJelly.along * popJelly.perp));

            float baseW = std::max(24.0f, m_tooltipWSpring.val);
            float baseH = static_cast<float>(th + 10.0);
            m_tooltipW = baseW * tipSx;
            m_tooltipH = baseH * tipSy;
            const auto &hov = m_items[tipIdx];

            float slideDist = (1.0f - pop) * 14.0f;

            if (m_config.position == DockPosition::Bottom) {
                float anchorCx = (m_tooltipCxSpring.val >= 0.0f) ? m_tooltipCxSpring.val : hov.cx;
                m_tooltipX = std::clamp(anchorCx - m_tooltipW * 0.5f, 4.0f, m_surfaceW - m_tooltipW - 4.0f);
                float anchorBottom = (m_tooltipYSpring.val >= 0.0f) ? m_tooltipYSpring.val : (hov.cy - hov.drawSize * 0.5f - 10.0f);
                float restingY = std::max(4.0f, anchorBottom - m_tooltipH);
                m_tooltipY = restingY + slideDist;
            } else if (m_config.position == DockPosition::Top) {
                float anchorCx = (m_tooltipCxSpring.val >= 0.0f) ? m_tooltipCxSpring.val : hov.cx;
                m_tooltipX = std::clamp(anchorCx - m_tooltipW * 0.5f, 4.0f, m_surfaceW - m_tooltipW - 4.0f);
                float anchorTop = (m_tooltipYSpring.val >= 0.0f) ? m_tooltipYSpring.val : (hov.cy + hov.drawSize * 0.5f + 10.0f);
                float restingY = std::min(m_surfaceH - m_tooltipH - 4.0f, anchorTop);
                m_tooltipY = restingY - slideDist;
            } else if (m_config.position == DockPosition::Left) {
                float anchorX = (m_tooltipYSpring.val >= 0.0f) ? m_tooltipYSpring.val : (hov.cx + hov.drawSize * 0.5f + 10.0f);
                float restingX = std::min(m_surfaceW - m_tooltipW - 4.0f, anchorX);
                m_tooltipX = restingX - slideDist;
                float anchorCy = (m_tooltipCxSpring.val >= 0.0f) ? m_tooltipCxSpring.val : hov.cy;
                m_tooltipY = std::clamp(anchorCy - m_tooltipH * 0.5f, 4.0f, m_surfaceH - m_tooltipH - 4.0f);
            } else {
                float anchorX = (m_tooltipYSpring.val >= 0.0f) ? m_tooltipYSpring.val : (hov.cx - hov.drawSize * 0.5f - 10.0f);
                float restingX = std::max(4.0f, anchorX - m_tooltipW);
                m_tooltipX = restingX + slideDist;
                float anchorCy = (m_tooltipCxSpring.val >= 0.0f) ? m_tooltipCxSpring.val : hov.cy;
                m_tooltipY = std::clamp(anchorCy - m_tooltipH * 0.5f, 4.0f, m_surfaceH - m_tooltipH - 4.0f);
            }

            if (drawFallbackPill) {
                drawRoundedRect(cr, m_tooltipX, m_tooltipY, m_tooltipW, m_tooltipH, 8.0);
                cairo_set_source_rgba(cr, 0.11, 0.11, 0.12, 0.90 * m_tooltipAlpha * visAlpha);
                cairo_fill_preserve(cr);
                cairo_set_source_rgba(cr, 1, 1, 1, 0.12 * m_tooltipAlpha * visAlpha);
                cairo_set_line_width(cr, 1.0);
                cairo_stroke(cr);
            }

            cairo_save(cr);
            drawRoundedRect(cr, m_tooltipX + 2.0, m_tooltipY, std::max(1.0f, m_tooltipW - 4.0f), m_tooltipH, 7.0);
            cairo_clip(cr);
            double textX = m_tooltipX + (m_tooltipW - tw) * 0.5;
            double textY = m_tooltipY + (m_tooltipH - th) * 0.5;
            drawPangoText(cr, m_tooltipText.c_str(), textX, textY + 1.0,
                          "Adwaita Sans Medium 9.5", 0.0, 0.0, 0.0, 0.45 * m_tooltipAlpha * visAlpha);
            drawPangoText(cr, m_tooltipText.c_str(), textX, textY,
                          "Adwaita Sans Medium 9.5", 0.96, 0.96, 0.98, 0.96 * m_tooltipAlpha * visAlpha);
            cairo_restore(cr);
        } else {
            m_tooltipW = 0.0f;
            m_tooltipH = 0.0f;
        }

        // Elastic Liquid Glass context menu with jelly pop-out & velocity-stretched hover droplet
        if (m_menuOpen && m_menuAlpha > 0.01f) {
            double ma = std::clamp(double(m_menuAlpha), 0.0, 1.0) * visAlpha;
            float ms = m_menuSpring.val;
            float baseScale = std::clamp(0.86f + 0.14f * ms, 0.74f, 1.08f);
            JellyScale mJelly = computeSignedJellyScale(m_menuSpring.vel, 0.016f, 0.06f);
            m_menuDrawScaleX = baseScale * (isHorizontal() ? mJelly.perp : mJelly.along);
            m_menuDrawScaleY = baseScale * (isHorizontal() ? mJelly.along : mJelly.perp);
            m_menuDrawW = float(m_menuW) * m_menuDrawScaleX;
            m_menuDrawH = float(m_menuH) * m_menuDrawScaleY;

            float mSlide = (1.0f - ms) * 10.0f;
            m_menuDrawX = float(m_menuX) + (float(m_menuW) - m_menuDrawW) * 0.5f;
            m_menuDrawY = float(m_menuY) + (float(m_menuH) - m_menuDrawH) * 0.5f;
            if (m_config.position == DockPosition::Bottom) m_menuDrawY += mSlide;
            else if (m_config.position == DockPosition::Top) m_menuDrawY -= mSlide;
            else if (m_config.position == DockPosition::Left) m_menuDrawX -= mSlide;
            else m_menuDrawX += mSlide;

            cairo_save(cr);
            cairo_translate(cr, m_menuDrawX + m_menuDrawW * 0.5, m_menuDrawY + m_menuDrawH * 0.5);
            cairo_scale(cr, m_menuDrawScaleX, m_menuDrawScaleY);
            cairo_translate(cr, -m_menuW * 0.5, -m_menuH * 0.5);

            double menuR = std::min(double(m_config.corner_radius), 18.0);
            drawRoundedRect(cr, 0.0, 0.0, m_menuW, m_menuH, menuR);
            if (drawFallbackPill) {
                cairo_set_source_rgba(cr, m_config.tint_r * 0.20, m_config.tint_g * 0.21, m_config.tint_b * 0.24,
                                      (0.56 + m_config.tint_a * 0.35) * ma);
                cairo_fill_preserve(cr);
            }
            cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.14 * ma);
            cairo_set_line_width(cr, 1.0);
            cairo_stroke(cr);

            if (m_menuHoverAlpha > 0.01f && m_menuHoverYSpring.val >= 0.0f) {
                bool isKill = (m_menuHover >= 0 && m_menuHover < static_cast<int>(m_menuItems.size()) &&
                               m_menuItems[m_menuHover].action == 4);
                JellyScale hJelly = computeJellyScale(m_menuHoverYSpring.vel, 0.00032f, 0.14f);
                double hw = (m_menuW - 10.0) * hJelly.perp;
                double hh = (kMenuRowH - 2.0) * hJelly.along;
                double hx = (m_menuW - hw) * 0.5;
                double hy = double(m_menuHoverYSpring.val) + ((kMenuRowH - 2.0) - hh) * 0.5;
                drawRoundedRect(cr, hx, hy, hw, hh, 6.0);
                if (isKill) cairo_set_source_rgba(cr, 0.90, 0.32, 0.32, 0.28 * ma * m_menuHoverAlpha);
                else cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.16 * ma * m_menuHoverAlpha);
                cairo_fill(cr);
            }

            double curY = kMenuPadY;
            for (size_t i = 0; i < m_menuItems.size(); ++i) {
                if (m_menuItems[i].separatorBefore) {
                    double sy = curY + kMenuSepH * 0.5;
                    cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.12 * ma);
                    cairo_set_line_width(cr, 1.0);
                    cairo_move_to(cr, 12.0, sy);
                    cairo_line_to(cr, m_menuW - 12.0, sy);
                    cairo_stroke(cr);
                    curY += kMenuSepH;
                }
                bool isKill = (m_menuItems[i].action == 4);
                drawPangoText(cr, m_menuItems[i].label.c_str(), 13.0, curY + 6.5,
                              "Adwaita Sans 9.5", 0.0, 0.0, 0.0, 0.45 * ma);
                if (isKill) {
                    drawPangoText(cr, m_menuItems[i].label.c_str(), 13.0, curY + 5.5,
                                  "Adwaita Sans 9.5", 0.98, 0.72, 0.72, 0.98 * ma);
                } else {
                    drawPangoText(cr, m_menuItems[i].label.c_str(), 13.0, curY + 5.5,
                                  "Adwaita Sans 9.5", 0.96, 0.97, 0.99, 0.98 * ma);
                }
                curY += kMenuRowH;
            }
            cairo_restore(cr);
        } else {
            m_menuDrawW = 0.0f;
            m_menuDrawH = 0.0f;
        }
    }

    cairo_destroy(cr);
    cairo_surface_flush(m_uiSurface);
    m_glassRenderer.uploadUiBgraPremul(
        cairo_image_surface_get_data(m_uiSurface), m_uiSurfW, m_uiSurfH);
    m_uiDirty = false;
}

void DockApp::render() {
    if (!m_configured || !m_surface || !m_glassRenderer.isReady()) return;

    auto now = std::chrono::steady_clock::now();
    float dt = std::chrono::duration<float>(now - m_lastFrameTime).count();
    m_lastFrameTime = now;

    updateAnimations(dt);
    updateMinimizedGeometries();
    bool inputChanged = updateInputRegion();

    // When dock is completely hidden (auto-hide / maximized / fullscreen), stop all GPU work!
    const bool hiddenNow = isDockHidden();
    m_backdrop.setDockPaused(hiddenNow);
    if (hiddenNow) {
        if (m_hiddenCleared) {
            // CRITICAL: Still commit pending input-region transitions (e.g. fullscreen <-> maximized)!
            if (inputChanged) {
                wl_surface_commit(m_surface);
                if (m_display) wl_display_flush(m_display);
            }
            m_needsRedraw = false;
            return;
        }
        m_hiddenCleared = true;
        renderUiToCairo(false);
        m_lastUiHadFallback = false;
        m_uiDirty = true;
        GlassStateSnapshot emptySnap = buildGlassSnapshot();
        syncGlassState(emptySnap);
        m_glassRenderer.renderFrame(emptySnap, nullptr, 0, false);
        m_needsRedraw = false;
        return;
    }
    m_hiddenCleared = false;

    int bw = 0, bh = 0;
    if (m_backdrop.copyLatestFrame(m_backdropCopy, bw, bh, m_backdropGen)) {
        m_glassRenderer.uploadBackdropRgba(m_backdropCopy.data(), bw, bh);
    }

    const bool useBuiltinGlass = !m_kwinGlassActive && m_config.glass_enabled && m_glassRenderer.hasBackdrop();
    const bool needFallback = !m_kwinGlassActive && !useBuiltinGlass;

    if (m_uiDirty || !m_uiSurface || m_uiSurfW != m_surfaceW || m_uiSurfH != m_surfaceH ||
        (needFallback != m_lastUiHadFallback)) {
        renderUiToCairo(needFallback);
        m_lastUiHadFallback = needFallback;
    }

    GlassStateSnapshot snap = buildGlassSnapshot();
    syncGlassState(snap);

    const float visAlpha = visibilityOpacity(m_visibility);
    GlassPillDraw pills[3];
    int pillCount = 0;
    if (useBuiltinGlass && visAlpha > 0.01f) {
        if (m_pillW > 4.0f && m_pillH > 4.0f) {
            float snow = m_config.snow_enabled ? 1.0f : 0.0f;
            pills[pillCount++] = {m_pillX, m_pillY, m_pillW, m_pillH, m_config.corner_radius, visAlpha, snow};
        }
        if (m_tooltipAlpha > 0.02f && m_tooltipW > 4.0f && m_tooltipH > 4.0f) {
            pills[pillCount++] = {m_tooltipX, m_tooltipY, m_tooltipW, m_tooltipH, 8.0f, m_tooltipAlpha * visAlpha, 0.0f};
        }
        if (m_menuOpen && m_menuAlpha > 0.01f && m_menuDrawW > 4.0f && m_menuDrawH > 4.0f) {
            float menuR = std::min(m_config.corner_radius, 18.0f);
            pills[pillCount++] = {m_menuDrawX, m_menuDrawY, m_menuDrawW, m_menuDrawH, menuR, m_menuAlpha * visAlpha, 0.0f};
        }
    }

    // Arm wl_surface_frame BEFORE vkQueuePresentKHR so the callback attaches atomically to this commit!
    if (m_animating) {
        requestFrame(false);
    }

    m_glassRenderer.renderFrame(snap, pills, pillCount, useBuiltinGlass);
    m_needsRedraw = false;
}

void DockApp::requestFrame(bool commit) {
    if (!m_surface || m_frameCallback) return;
    m_frameCallback = wl_surface_frame(m_surface);
    m_frameCallbackTime = std::chrono::steady_clock::now();
    wl_callback_add_listener(m_frameCallback, &kFrameListener, this);
    if (commit) wl_surface_commit(m_surface);
}

void DockApp::wakeRender() {
    m_uiDirty = true;
    m_needsRedraw = true;
    if (!m_configured || !m_surface) return;

    // Recover immediately if a previous wl_surface_frame callback was throttled/stalled
    // during fullscreen direct-scanout!
    if (m_frameCallback) {
        auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - m_frameCallbackTime).count();
        if (elapsedMs >= 80) {
            wl_callback_destroy(m_frameCallback);
            m_frameCallback = nullptr;
            render();
            return;
        }
        return;
    }

    // If waking from completely hidden, render immediately so the reveal starts with zero latency
    if (m_hiddenCleared) {
        render();
        return;
    }
    requestFrame();
}

void DockApp::onFrameDone() {
    if (m_frameCallback) {
        wl_callback_destroy(m_frameCallback);
        m_frameCallback = nullptr;
    }
    if (m_needsRedraw || m_animating) {
        render();
    }
}

int DockApp::run() {
    int wlFd = wl_display_get_fd(m_display);
    int backdropFd = m_backdrop.notifyFd();
    int previewThumbFd = m_preview.notifyFd();

    while (m_running) {
        while (wl_display_prepare_read(m_display) != 0) {
            wl_display_dispatch_pending(m_display);
        }
        wl_display_flush(m_display);

        struct pollfd fds[9];
        int nfds = 0;
        int idxWl = nfds++;
        fds[idxWl].fd = wlFd;
        fds[idxWl].events = POLLIN;

        int idxInotify = -1;
        if (m_inotifyFd >= 0) {
            idxInotify = nfds++;
            fds[idxInotify].fd = m_inotifyFd;
            fds[idxInotify].events = POLLIN;
        }

        int idxBackdrop = -1;
        if (backdropFd >= 0) {
            idxBackdrop = nfds++;
            fds[idxBackdrop].fd = backdropFd;
            fds[idxBackdrop].events = POLLIN;
        }

        int idxTimer = -1;
        if (m_timerFd >= 0) {
            idxTimer = nfds++;
            fds[idxTimer].fd = m_timerFd;
            fds[idxTimer].events = POLLIN;
        }

        int idxHideTimer = -1;
        if (m_hideTimerFd >= 0) {
            idxHideTimer = nfds++;
            fds[idxHideTimer].fd = m_hideTimerFd;
            fds[idxHideTimer].events = POLLIN;
        }

        int idxMeta = -1;
        if (m_metaEventFd >= 0) {
            idxMeta = nfds++;
            fds[idxMeta].fd = m_metaEventFd;
            fds[idxMeta].events = POLLIN;
        }

        int idxPreviewOpen = -1;
        if (m_previewOpenTimerFd >= 0) {
            idxPreviewOpen = nfds++;
            fds[idxPreviewOpen].fd = m_previewOpenTimerFd;
            fds[idxPreviewOpen].events = POLLIN;
        }

        int idxPreviewClose = -1;
        if (m_previewCloseTimerFd >= 0) {
            idxPreviewClose = nfds++;
            fds[idxPreviewClose].fd = m_previewCloseTimerFd;
            fds[idxPreviewClose].events = POLLIN;
        }

        int idxPreviewThumb = -1;
        if (previewThumbFd >= 0) {
            idxPreviewThumb = nfds++;
            fds[idxPreviewThumb].fd = previewThumbFd;
            fds[idxPreviewThumb].events = POLLIN;
        }

        int ret = poll(fds, nfds, -1);
        if (ret < 0) {
            wl_display_cancel_read(m_display);
            if (errno == EINTR) continue;
            break;
        }

        if (fds[idxWl].revents & POLLIN) {
            if (wl_display_read_events(m_display) < 0) break;
            wl_display_dispatch_pending(m_display);
        } else {
            wl_display_cancel_read(m_display);
        }

        if (idxMeta >= 0 && (fds[idxMeta].revents & POLLIN)) {
            uint64_t cnt = 0;
            ssize_t r = read(m_metaEventFd, &cnt, sizeof(cnt));
            (void)r;
            onMetaTriggered();
        }

        if (idxPreviewOpen >= 0 && (fds[idxPreviewOpen].revents & POLLIN)) {
            uint64_t exp = 0;
            ssize_t r = read(m_previewOpenTimerFd, &exp, sizeof(exp));
            (void)r;
            std::string pendingId = m_previewPendingId;
            m_previewPendingId.clear();
            if (!pendingId.empty() && m_pointerInsideDock &&
                m_hoveredIdx >= 0 && m_hoveredIdx < static_cast<int>(m_items.size()) &&
                m_items[m_hoveredIdx].id == pendingId) {
                openPreviewForItem(m_hoveredIdx);
            }
        }

        if (idxPreviewClose >= 0 && (fds[idxPreviewClose].revents & POLLIN)) {
            uint64_t exp = 0;
            ssize_t r = read(m_previewCloseTimerFd, &exp, sizeof(exp));
            (void)r;
            m_previewCloseArmed = false;
            bool hoveringPreviewed =
                m_pointerInsideDock && m_hoveredIdx >= 0 &&
                m_hoveredIdx < static_cast<int>(m_items.size()) &&
                m_preview.isOpen() && m_items[m_hoveredIdx].id == m_preview.appId();
            if (m_preview.isOpen() && !m_pointerInsidePreview && !hoveringPreviewed) {
                m_preview.requestClose();
            }
        }

        if (idxPreviewThumb >= 0 && (fds[idxPreviewThumb].revents & POLLIN)) {
            m_preview.consumeNotify();
            if (m_preview.isOpen()) {
                m_preview.onThumbUpdated();
            }
        }

        if (idxInotify >= 0 && (fds[idxInotify].revents & POLLIN)) {
            handleInotify();
        }

        if (idxHideTimer >= 0 && (fds[idxHideTimer].revents & POLLIN)) {
            uint64_t exp = 0;
            ssize_t r = read(m_hideTimerFd, &exp, sizeof(exp));
            (void)r;
            if (m_hideGraceActive) {
                m_hideGraceActive = false;
                wakeRender();
            }
        }

        if (idxBackdrop >= 0 && (fds[idxBackdrop].revents & POLLIN)) {
            m_backdrop.consumeNotify();
            if (m_launcher.isOpen()) {
                m_launcher.onBackdropUpdated();
            } else if (m_preview.isOpen()) {
                m_preview.onBackdropUpdated();
            }
            if (!isDockHidden()) {
                m_needsRedraw = true;
                if (!m_frameCallback) {
                    render();
                    requestFrame(true);
                }
            }
        }

        if (idxTimer >= 0 && (fds[idxTimer].revents & POLLIN)) {
            uint64_t expirations = 0;
            ssize_t r = read(m_timerFd, &expirations, sizeof(expirations));
            (void)r;

            // Watchdog: recover if a Wayland frame callback ever stalls during fullscreen/output transitions
            if (m_frameCallback && (m_needsRedraw || m_animating)) {
                auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now() - m_frameCallbackTime).count();
                if (elapsedMs >= 150) {
                    wl_callback_destroy(m_frameCallback);
                    m_frameCallback = nullptr;
                    render();
                }
            }
            if (m_fullscreenActive && m_config.hide_on_fullscreen && !m_fullscreenPeek &&
                m_visibility > 0.01f && !m_animating &&
                std::chrono::steady_clock::now() >= m_suppressFsHideUntil) {
                wakeRender();
            }

            if (m_hasAttentionItem && !isDockHidden() && !m_animating) {
                wakeRender();
            }
            if (++m_desktopRetryTicks >= 6) {
                m_desktopRetryTicks = 0;
                if (!m_backdrop.hasDesktopStream()) {
                    m_backdrop.ensureDesktopStream();
                }
            }
            if (m_glassState) {
                SampledColor c = m_backdrop.getClockBackdropColor();
                if (c.valid) {
                    m_glassState->clock_bg_r = c.r;
                    m_glassState->clock_bg_g = c.g;
                    m_glassState->clock_bg_b = c.b;
                    m_glassState->clock_bg_valid = 1;
                }
            }
        }
    }
    return 0;
}

} // namespace liquiddock
