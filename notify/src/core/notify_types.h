#pragma once

#include "backdrop_capture.h"
#include "config.h"
#include "desktop_apps.h"
#include "glass_renderer.h"
#include "monitor_info.h"

#include "plasma-window-management-client-protocol.h"
#define namespace wl_namespace
#include "wlr-layer-shell-unstable-v1-client-protocol.h"
#undef namespace
#include "zkde-screencast-unstable-v1-client-protocol.h"

#include <cairo.h>
#include <gio/gio.h>
#include <librsvg/rsvg.h>
#include <pango/pangocairo.h>
#include <wayland-client.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace liquidnotify {

using namespace liquiddock;

constexpr int kSurfaceW = 396;
constexpr int kSurfaceH = 620;
constexpr int kCardW = 364;
constexpr int kPadTop = 16;
constexpr int kPadBottom = 16;
constexpr int kPadRight = 20;
constexpr int kPadLeftNoIcon = 18;
constexpr int kPadLeftIcon = 66;
constexpr int kBodyMaxH = 54;
constexpr int kMarginRight = 16;
constexpr int kMarginBottom = 16;
constexpr int kCardGap = 10;
constexpr float kCardRadius = 20.0f;
constexpr int kMaxVisibleCards = 4;

inline void drawRoundedRect(cairo_t *cr, double x, double y, double w, double h, double r) {
    r = std::min(r, std::min(w, h) * 0.5);
    cairo_new_sub_path(cr);
    cairo_arc(cr, x + w - r, y + r, r, -M_PI / 2.0, 0.0);
    cairo_arc(cr, x + w - r, y + h - r, r, 0.0, M_PI / 2.0);
    cairo_arc(cr, x + r, y + h - r, r, M_PI / 2.0, M_PI);
    cairo_arc(cr, x + r, y + r, r, M_PI, 3.0 * M_PI / 2.0);
    cairo_close_path(cr);
}

inline std::string stripHtmlMarkup(const std::string &in) {
    std::string out;
    out.reserve(in.size());
    bool inTag = false;
    std::string tag;
    for (size_t i = 0; i < in.size(); ++i) {
        char c = in[i];
        if (c == '<') {
            inTag = true;
            tag.clear();
            continue;
        }
        if (inTag) {
            if (c == '>') {
                inTag = false;
                if (tag == "br" || tag == "br/" || tag == "br /" || tag == "/p") {
                    out.push_back('\n');
                }
            } else if (tag.size() < 16) {
                tag.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
            }
            continue;
        }
        if (c == '&') {
            auto matchEnt = [&](const char *ent, const char *rep) -> bool {
                size_t len = std::strlen(ent);
                if (in.compare(i, len, ent) == 0) {
                    out += rep;
                    i += len - 1;
                    return true;
                }
                return false;
            };
            if (matchEnt("&amp;", "&") || matchEnt("&lt;", "<") || matchEnt("&gt;", ">") ||
                matchEnt("&quot;", "\"") || matchEnt("&#39;", "'") || matchEnt("&apos;", "'") ||
                matchEnt("&nbsp;", " ")) {
                continue;
            }
        }
        out.push_back(c);
    }
    // Trim leading/trailing whitespace & collapse excessive blank lines
    while (!out.empty() && (out.front() == '\n' || out.front() == '\r')) out.erase(out.begin());
    while (!out.empty() && (out.back() == '\n' || out.back() == '\r' || out.back() == ' ')) out.pop_back();
    return out;
}

inline std::string toSingleLine(std::string s) {
    for (char &c : s) {
        if (c == '\n' || c == '\r' || c == '\t') c = ' ';
    }
    return s;
}

inline std::string toLowerAscii(std::string s) {
    for (char &c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

inline std::string formatCurrentHHMM() {
    std::time_t now = std::time(nullptr);
    std::tm tm{};
    localtime_r(&now, &tm);
    char buf[16];
    std::snprintf(buf, sizeof(buf), "%02d:%02d", tm.tm_hour, tm.tm_min);
    return buf;
}

struct RawImageData {
    int width = 0;
    int height = 0;
    int rowstride = 0;
    bool hasAlpha = false;
    int bitsPerSample = 8;
    int channels = 0;
    std::vector<uint8_t> bytes;
};

struct ActionItem {
    std::string key;
    std::string label;
    // Hitbox in surface coords (computed during render)
    double rx = 0, ry = 0, rw = 0, rh = 0;
};

struct IncomingNotif {
    uint32_t id = 0;
    uint32_t replacesId = 0;
    std::string appName;
    std::string desktopEntry;
    std::string appIcon;
    std::string imagePath;
    std::string summary;
    std::string body;
    std::vector<ActionItem> actions;
    bool hasDefaultAction = false;
    int urgency = 1;       // 0=low, 1=normal, 2=critical
    int expireMs = -1;     // -1=server default, 0=never(critical)/long, >0=ms
    int progressValue = -1;// 0..100 if hint "value" present
    RawImageData rawImage;
};

struct Spring1D {
    double pos = 0.0;
    double vel = 0.0;
    double target = 0.0;
    bool init = false;

    void snap(double v) { pos = v; target = v; vel = 0.0; init = true; }
    void setTarget(double t) { if (!init) snap(t); else target = t; }
    bool isMoving(double pe = 0.2, double ve = 1.5) const {
        return init && (std::abs(target - pos) > pe || std::abs(vel) > ve);
    }
    bool step(double dt, double k, double c, double pe = 0.2, double ve = 1.5) {
        if (!init) return false;
        double acc = k * (target - pos) - c * vel;
        vel += acc * dt;
        pos += vel * dt;
        if (std::abs(target - pos) < pe && std::abs(vel) < ve) {
            pos = target;
            vel = 0.0;
            return false;
        }
        return true;
    }
};

struct NotifCard {
    uint32_t id = 0;
    std::string appName;
    std::string desktopEntry;
    std::string summary;
    std::string body;
    std::string timeStr;
    std::vector<ActionItem> actions;
    bool hasDefaultAction = false;
    int urgency = 1;
    int progressValue = -1;

    cairo_surface_t *iconSurf = nullptr;
    bool ownsIcon = false;

    int naturalHeight = 84;
    int height = 84;
    Spring1D offsetX; // +390 (offscreen right) -> 0 (rest) -> +390 (dismissed)
    Spring1D yPos;    // top Y in surface coords
    double alpha = 0.0;
    double remainMs = 5000.0;
    bool sticky = false;
    bool dismissing = false;
    uint32_t closeReason = 1; // 1=expired, 2=dismissed by user, 3=closed by call
    bool hovered = false;
    int hoverActionIdx = -1;
    bool hoverClose = false;

    ~NotifCard() {
        if (ownsIcon && iconSurf) cairo_surface_destroy(iconSurf);
    }
    NotifCard() = default;
    NotifCard(const NotifCard &) = delete;
    NotifCard &operator=(const NotifCard &) = delete;
    NotifCard(NotifCard &&o) noexcept { *this = std::move(o); }
    NotifCard &operator=(NotifCard &&o) noexcept {
        if (this != &o) {
            if (ownsIcon && iconSurf) cairo_surface_destroy(iconSurf);
            id = o.id; appName = std::move(o.appName); desktopEntry = std::move(o.desktopEntry);
            summary = std::move(o.summary); body = std::move(o.body); timeStr = std::move(o.timeStr);
            actions = std::move(o.actions); hasDefaultAction = o.hasDefaultAction;
            urgency = o.urgency; progressValue = o.progressValue;
            iconSurf = o.iconSurf; ownsIcon = o.ownsIcon;
            o.iconSurf = nullptr; o.ownsIcon = false;
            naturalHeight = o.naturalHeight;
            height = o.height; offsetX = o.offsetX; yPos = o.yPos; alpha = o.alpha;
            remainMs = o.remainMs; sticky = o.sticky; dismissing = o.dismissing;
            closeReason = o.closeReason; hovered = o.hovered;
            hoverActionIdx = o.hoverActionIdx; hoverClose = o.hoverClose;
        }
        return *this;
    }
};

class LiquidNotifyApp;

struct ManagedWindow {
    LiquidNotifyApp *owner = nullptr;
    std::string uuid;
    org_kde_plasma_window *handle = nullptr;
    std::string appId;
    std::string title;
    uint32_t state = 0;
    RectI geo{};
    bool hasGeo = false;
    bool ready = false;
};

inline cairo_surface_t *createIconFromRaw(const RawImageData &img) {
    if (img.width <= 0 || img.height <= 0 || img.bitsPerSample != 8 ||
        (img.channels != 3 && img.channels != 4) || img.bytes.empty()) {
        return nullptr;
    }
    cairo_surface_t *src = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, img.width, img.height);
    uint8_t *dst = cairo_image_surface_get_data(src);
    int dstStride = cairo_image_surface_get_stride(src);
    for (int y = 0; y < img.height; ++y) {
        size_t srcOff = static_cast<size_t>(y) * static_cast<size_t>(img.rowstride);
        if (srcOff + static_cast<size_t>(img.width) * img.channels > img.bytes.size()) break;
        const uint8_t *sr = img.bytes.data() + srcOff;
        uint8_t *dr = dst + y * dstStride;
        for (int x = 0; x < img.width; ++x) {
            uint8_t r = sr[x * img.channels + 0];
            uint8_t g = sr[x * img.channels + 1];
            uint8_t b = sr[x * img.channels + 2];
            uint8_t a = (img.hasAlpha && img.channels == 4) ? sr[x * img.channels + 3] : 255;
            dr[x * 4 + 0] = static_cast<uint8_t>((b * a + 127) / 255);
            dr[x * 4 + 1] = static_cast<uint8_t>((g * a + 127) / 255);
            dr[x * 4 + 2] = static_cast<uint8_t>((r * a + 127) / 255);
            dr[x * 4 + 3] = a;
        }
    }
    cairo_surface_mark_dirty(src);

    // Scale cleanly to 72x72 (2x crispness for 36x36 draw size)
    constexpr int kSz = 72;
    cairo_surface_t *scaled = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, kSz, kSz);
    cairo_t *cr = cairo_create(scaled);
    double s = std::max(double(kSz) / img.width, double(kSz) / img.height);
    cairo_translate(cr, (kSz - img.width * s) * 0.5, (kSz - img.height * s) * 0.5);
    cairo_scale(cr, s, s);
    cairo_set_source_surface(cr, src, 0, 0);
    cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_BEST);
    cairo_paint(cr);
    cairo_destroy(cr);
    cairo_surface_destroy(src);
    return scaled;
}

inline cairo_surface_t *loadImagePathSurface(const std::string &rawPath) {
    if (rawPath.empty()) return nullptr;
    std::string path = rawPath;
    if (path.rfind("file://", 0) == 0) path = path.substr(7);
    if (path.empty() || path[0] != '/') return nullptr;

    constexpr int kSz = 72;
    if (path.size() > 4 && path.compare(path.size() - 4, 4, ".svg") == 0) {
        GError *err = nullptr;
        RsvgHandle *h = rsvg_handle_new_from_file(path.c_str(), &err);
        if (err) g_error_free(err);
        if (!h) return nullptr;
        cairo_surface_t *surf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, kSz, kSz);
        cairo_t *cr = cairo_create(surf);
        RsvgRectangle vp{0, 0, double(kSz), double(kSz)};
        rsvg_handle_render_document(h, cr, &vp, nullptr);
        cairo_destroy(cr);
        g_object_unref(h);
        return surf;
    }

    cairo_surface_t *png = cairo_image_surface_create_from_png(path.c_str());
    if (!png || cairo_surface_status(png) != CAIRO_STATUS_SUCCESS) {
        if (png) cairo_surface_destroy(png);
        return nullptr;
    }
    int w = cairo_image_surface_get_width(png);
    int h = cairo_image_surface_get_height(png);
    if (w <= 0 || h <= 0) { cairo_surface_destroy(png); return nullptr; }
    cairo_surface_t *scaled = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, kSz, kSz);
    cairo_t *cr = cairo_create(scaled);
    double s = std::max(double(kSz) / w, double(kSz) / h);
    cairo_translate(cr, (kSz - w * s) * 0.5, (kSz - h * s) * 0.5);
    cairo_scale(cr, s, s);
    cairo_set_source_surface(cr, png, 0, 0);
    cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_BEST);
    cairo_paint(cr);
    cairo_destroy(cr);
    cairo_surface_destroy(png);
    return scaled;
}

} // namespace liquidnotify
