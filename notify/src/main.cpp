#include "backdrop_capture.h"
#include "config.h"
#include "desktop_apps.h"
#include "glass_renderer.h"
#include "plasma-window-management-client-protocol.h"
#define namespace wl_namespace
#include "wlr-layer-shell-unstable-v1-client-protocol.h"
#undef namespace
#include "zkde-screencast-unstable-v1-client-protocol.h"

#include <cairo.h>
#include <errno.h>
#include <gio/gio.h>
#include <librsvg/rsvg.h>
#include <linux/input-event-codes.h>
#include <pango/pangocairo.h>
#include <poll.h>
#include <signal.h>
#include <sys/eventfd.h>
#include <sys/stat.h>
#include <sys/timerfd.h>
#include <unistd.h>
#include <wayland-client.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <iostream>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace {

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

static const char kDbusIntrospectionXml[] = R"XML(
<node>
  <interface name="org.freedesktop.Notifications">
    <method name="GetCapabilities">
      <arg type="as" name="capabilities" direction="out"/>
    </method>
    <method name="Notify">
      <arg type="s" name="app_name" direction="in"/>
      <arg type="u" name="replaces_id" direction="in"/>
      <arg type="s" name="app_icon" direction="in"/>
      <arg type="s" name="summary" direction="in"/>
      <arg type="s" name="body" direction="in"/>
      <arg type="as" name="actions" direction="in"/>
      <arg type="a{sv}" name="hints" direction="in"/>
      <arg type="i" name="expire_timeout" direction="in"/>
      <arg type="u" name="id" direction="out"/>
    </method>
    <method name="CloseNotification">
      <arg type="u" name="id" direction="in"/>
    </method>
    <method name="GetServerInformation">
      <arg type="s" name="name" direction="out"/>
      <arg type="s" name="vendor" direction="out"/>
      <arg type="s" name="version" direction="out"/>
      <arg type="s" name="spec_version" direction="out"/>
    </method>
    <signal name="NotificationClosed">
      <arg type="u" name="id"/>
      <arg type="u" name="reason"/>
    </signal>
    <signal name="ActionInvoked">
      <arg type="u" name="id"/>
      <arg type="s" name="action_key"/>
    </signal>
  </interface>
</node>
)XML";

void drawRoundedRect(cairo_t *cr, double x, double y, double w, double h, double r) {
    r = std::min(r, std::min(w, h) * 0.5);
    cairo_new_sub_path(cr);
    cairo_arc(cr, x + w - r, y + r, r, -M_PI / 2.0, 0.0);
    cairo_arc(cr, x + w - r, y + h - r, r, 0.0, M_PI / 2.0);
    cairo_arc(cr, x + r, y + h - r, r, M_PI / 2.0, M_PI);
    cairo_arc(cr, x + r, y + r, r, M_PI, 3.0 * M_PI / 2.0);
    cairo_close_path(cr);
}

std::string stripHtmlMarkup(const std::string &in) {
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

std::string toSingleLine(std::string s) {
    for (char &c : s) {
        if (c == '\n' || c == '\r' || c == '\t') c = ' ';
    }
    return s;
}

std::string toLowerAscii(std::string s) {
    for (char &c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string formatCurrentHHMM() {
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

cairo_surface_t *createIconFromRaw(const RawImageData &img) {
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

cairo_surface_t *loadImagePathSurface(const std::string &rawPath) {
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

class LiquidNotifyApp {
public:
    bool init();
    int run();
    void stop() { m_running = false; }

    // Wayland callbacks
    void onRegistryGlobal(uint32_t name, const char *iface, uint32_t ver);
    void onOutputMode(uint32_t flags, int32_t w, int32_t h, int32_t refreshMHz);
    void onSeatCaps(uint32_t caps);
    void onLayerConfigure(uint32_t serial, uint32_t w, uint32_t h);
    void onFrameDone(wl_callback *cb);
    void onPointerMotion(double x, double y);
    void onPointerLeave();
    void onPointerButton(uint32_t button, uint32_t state);
    void onPlasmaWindowWithUuid(uint32_t id, const char *uuid);
    void onStackingOrderChanged(const char *uuids);
    void onManagedWindowChanged();
    void onManagedWindowUnmapped(const std::string &uuid);

    // D-Bus thread handlers
    uint32_t enqueueNotify(IncomingNotif n);
    void enqueueClose(uint32_t id);

private:
    void startDbusThread();
    void stopDbusThread();
    void emitDbusClosed(uint32_t id, uint32_t reason);
    void emitDbusAction(uint32_t id, const std::string &actionKey);

    void reloadConfigIfChanged();
    void processIncomingQueue();
    void measureCardHeight(NotifCard &card);
    void layoutCards();
    void dismissCard(size_t idx, uint32_t reason);
    void activateAppForCard(const NotifCard &card);
    void updateOverlayWindows();
    void updateInputRegion();
    bool hasActiveAnimation() const;
    void tickAnimations(double dtSec);
    void scheduleRender();
    void renderNow();

    std::atomic<bool> m_running{true};

    // Wayland core
    wl_display *m_display = nullptr;
    wl_registry *m_registry = nullptr;
    wl_compositor *m_compositor = nullptr;
    wl_output *m_output = nullptr;
    wl_seat *m_seat = nullptr;
    wl_pointer *m_pointer = nullptr;
    zwlr_layer_shell_v1 *m_layerShell = nullptr;
    zkde_screencast_unstable_v1 *m_screencast = nullptr;
    org_kde_plasma_window_management *m_winMgmt = nullptr;

    wl_surface *m_surface = nullptr;
    zwlr_layer_surface_v1 *m_layerSurface = nullptr;
    wl_callback *m_frameCb = nullptr;
    bool m_framePending = false;
    bool m_dirty = false;
    bool m_configured = false;
    bool m_idleCleared = false;

    int m_screenW = 2560;
    int m_screenH = 1440;
    int m_refreshHz = 60;
    int m_surfW = kSurfaceW;
    int m_surfH = kSurfaceH;

    // Graphics & backdrop (reusing exact dock Vulkan Liquid Glass!)
    DockConfig m_cfg;
    long long m_cfgMtime = 0;
    AppCatalog m_apps;
    GlassRenderer m_renderer;
    BackdropCapture m_backdrop;
    uint64_t m_backdropGen = 0;
    std::vector<uint8_t> m_backdropBuf;
    cairo_surface_t *m_uiSurf = nullptr;
    cairo_font_options_t *m_fontOpts = nullptr;
    PangoFontDescription *m_fdApp = nullptr;
    PangoFontDescription *m_fdTitle = nullptr;
    PangoFontDescription *m_fdBody = nullptr;
    PangoFontDescription *m_fdBtn = nullptr;

    // Managed windows for live refraction + click-to-focus
    std::unordered_map<std::string, std::unique_ptr<ManagedWindow>> m_windows;
    std::vector<std::string> m_stackingOrder;
    bool m_windowsDirty = false;

    // Notification stack & pointer state
    std::vector<NotifCard> m_cards;
    double m_mouseX = -1, m_mouseY = -1;
    std::chrono::steady_clock::time_point m_lastFrameTime{};
    int m_timerFd = -1; // 100ms timer for auto-expire countdown when cards are visible

    // D-Bus thread + eventfd queue
    int m_dbusWakeFd = -1;
    std::mutex m_queueMtx;
    std::vector<IncomingNotif> m_pendingNotifs;
    std::vector<uint32_t> m_pendingCloses;
    std::atomic<uint32_t> m_nextId{1};

    std::thread m_dbusThread;
    GMainContext *m_dbusCtx = nullptr;
    GMainLoop *m_dbusLoop = nullptr;
    GDBusConnection *m_dbusConn = nullptr;
    guint m_dbusOwnerId = 0;
    guint m_dbusRegId = 0;
    GDBusNodeInfo *m_dbusNodeInfo = nullptr;
};

LiquidNotifyApp *g_app = nullptr;
void onSig(int) { if (g_app) g_app->stop(); }

// D-Bus method call handler (runs on D-Bus thread -> instant < 0.1ms replies!)
void onDbusMethodCall(GDBusConnection *, const gchar *, const gchar *, const gchar *,
                      const gchar *methodName, GVariant *params,
                      GDBusMethodInvocation *invocation, gpointer userData) {
    auto *app = static_cast<LiquidNotifyApp *>(userData);

    if (std::strcmp(methodName, "GetCapabilities") == 0) {
        GVariantBuilder b;
        g_variant_builder_init(&b, G_VARIANT_TYPE("as"));
        g_variant_builder_add(&b, "s", "body");
        g_variant_builder_add(&b, "s", "body-markup");
        g_variant_builder_add(&b, "s", "actions");
        g_variant_builder_add(&b, "s", "icon-static");
        g_variant_builder_add(&b, "s", "persistence");
        g_variant_builder_add(&b, "s", "action-icons");
        g_dbus_method_invocation_return_value(invocation, g_variant_new("(as)", &b));
        return;
    }

    if (std::strcmp(methodName, "GetServerInformation") == 0) {
        g_dbus_method_invocation_return_value(
            invocation, g_variant_new("(ssss)", "liquid-notify", "LiquidDesktop", "1.0", "1.2"));
        return;
    }

    if (std::strcmp(methodName, "CloseNotification") == 0) {
        guint32 id = 0;
        g_variant_get(params, "(u)", &id);
        app->enqueueClose(id);
        g_dbus_method_invocation_return_value(invocation, nullptr);
        return;
    }

    if (std::strcmp(methodName, "Notify") == 0) {
        const gchar *appName = nullptr;
        guint32 replacesId = 0;
        const gchar *appIcon = nullptr;
        const gchar *summary = nullptr;
        const gchar *body = nullptr;
        GVariantIter *actionsIter = nullptr;
        GVariantIter *hintsIter = nullptr;
        gint32 expireTimeout = -1;

        g_variant_get(params, "(&su&s&s&sasa{sv}i)",
                      &appName, &replacesId, &appIcon, &summary, &body,
                      &actionsIter, &hintsIter, &expireTimeout);

        IncomingNotif n;
        n.replacesId = replacesId;
        n.appName = appName ? toSingleLine(appName) : "";
        n.appIcon = appIcon ? appIcon : "";
        n.summary = summary ? toSingleLine(stripHtmlMarkup(summary)) : "";
        n.body = body ? stripHtmlMarkup(body) : "";
        n.expireMs = expireTimeout;

        // Parse action pairs: (key, label)
        if (actionsIter) {
            const gchar *k = nullptr;
            const gchar *lbl = nullptr;
            while (g_variant_iter_next(actionsIter, "&s", &k)) {
                if (!g_variant_iter_next(actionsIter, "&s", &lbl)) break;
                if (k && std::strcmp(k, "default") == 0) {
                    n.hasDefaultAction = true;
                } else if (k && lbl && lbl[0] && n.actions.size() < 3) {
                    n.actions.push_back({k, stripHtmlMarkup(lbl)});
                }
            }
            g_variant_iter_free(actionsIter);
        }

        // Parse hints dict
        if (hintsIter) {
            const gchar *hkey = nullptr;
            GVariant *hval = nullptr;
            while (g_variant_iter_next(hintsIter, "{&sv}", &hkey, &hval)) {
                if (!hkey || !hval) {
                    if (hval) g_variant_unref(hval);
                    continue;
                }
                if (std::strcmp(hkey, "urgency") == 0) {
                    if (g_variant_is_of_type(hval, G_VARIANT_TYPE_BYTE))
                        n.urgency = g_variant_get_byte(hval);
                    else if (g_variant_is_of_type(hval, G_VARIANT_TYPE_INT32))
                        n.urgency = g_variant_get_int32(hval);
                } else if (std::strcmp(hkey, "desktop-entry") == 0 && g_variant_is_of_type(hval, G_VARIANT_TYPE_STRING)) {
                    n.desktopEntry = g_variant_get_string(hval, nullptr);
                } else if ((std::strcmp(hkey, "image-path") == 0 || std::strcmp(hkey, "image_path") == 0) &&
                           g_variant_is_of_type(hval, G_VARIANT_TYPE_STRING)) {
                    n.imagePath = g_variant_get_string(hval, nullptr);
                } else if (std::strcmp(hkey, "value") == 0) {
                    if (g_variant_is_of_type(hval, G_VARIANT_TYPE_INT32))
                        n.progressValue = std::clamp(static_cast<int>(g_variant_get_int32(hval)), 0, 100);
                    else if (g_variant_is_of_type(hval, G_VARIANT_TYPE_UINT32))
                        n.progressValue = std::clamp(static_cast<int>(g_variant_get_uint32(hval)), 0, 100);
                } else if ((std::strcmp(hkey, "image-data") == 0 || std::strcmp(hkey, "image_data") == 0 ||
                            std::strcmp(hkey, "icon_data") == 0) &&
                           g_variant_is_of_type(hval, G_VARIANT_TYPE("(iiibiiay)"))) {
                    gint32 w = 0, h = 0, rs = 0, bps = 0, ch = 0;
                    gboolean hasA = FALSE;
                    GVariant *dataVar = nullptr;
                    g_variant_get(hval, "(iiibii@ay)", &w, &h, &rs, &hasA, &bps, &ch, &dataVar);
                    if (dataVar) {
                        gsize sz = 0;
                        const void *ptr = g_variant_get_fixed_array(dataVar, &sz, 1);
                        if (ptr && sz > 0 && w > 0 && h > 0 && w <= 2048 && h <= 2048 && bps == 8) {
                            n.rawImage.width = w;
                            n.rawImage.height = h;
                            n.rawImage.rowstride = rs;
                            n.rawImage.hasAlpha = (hasA != FALSE);
                            n.rawImage.bitsPerSample = bps;
                            n.rawImage.channels = ch;
                            const auto *bptr = static_cast<const uint8_t *>(ptr);
                            n.rawImage.bytes.assign(bptr, bptr + sz);
                        }
                        g_variant_unref(dataVar);
                    }
                }
                g_variant_unref(hval);
            }
            g_variant_iter_free(hintsIter);
        }

        uint32_t assignedId = app->enqueueNotify(std::move(n));
        g_dbus_method_invocation_return_value(invocation, g_variant_new("(u)", assignedId));
        return;
    }
}

static const GDBusInterfaceVTable kDbusVTable = {
    .method_call = onDbusMethodCall,
    .get_property = nullptr,
    .set_property = nullptr,
    .padding = {}
};

// Wayland listeners
static const wl_callback_listener kFrameL = {
    .done = [](void *d, wl_callback *cb, uint32_t) { static_cast<LiquidNotifyApp *>(d)->onFrameDone(cb); }
};
static const wl_output_listener kOutL = {
    .geometry = [](void *, wl_output *, int32_t, int32_t, int32_t, int32_t, int32_t, const char *, const char *, int32_t) {},
    .mode = [](void *d, wl_output *, uint32_t f, int32_t w, int32_t h, int32_t r) {
        static_cast<LiquidNotifyApp *>(d)->onOutputMode(f, w, h, r);
    },
    .done = [](void *, wl_output *) {},
    .scale = [](void *, wl_output *, int32_t) {},
    .name = [](void *, wl_output *, const char *) {},
    .description = [](void *, wl_output *, const char *) {},
};
static const wl_pointer_listener kPtrL = {
    .enter = [](void *d, wl_pointer *, uint32_t, wl_surface *, wl_fixed_t x, wl_fixed_t y) {
        static_cast<LiquidNotifyApp *>(d)->onPointerMotion(wl_fixed_to_double(x), wl_fixed_to_double(y));
    },
    .leave = [](void *d, wl_pointer *, uint32_t, wl_surface *) {
        static_cast<LiquidNotifyApp *>(d)->onPointerLeave();
    },
    .motion = [](void *d, wl_pointer *, uint32_t, wl_fixed_t x, wl_fixed_t y) {
        static_cast<LiquidNotifyApp *>(d)->onPointerMotion(wl_fixed_to_double(x), wl_fixed_to_double(y));
    },
    .button = [](void *d, wl_pointer *, uint32_t, uint32_t, uint32_t b, uint32_t st) {
        static_cast<LiquidNotifyApp *>(d)->onPointerButton(b, st);
    },
    .axis = [](void *, wl_pointer *, uint32_t, uint32_t, wl_fixed_t) {},
    .frame = [](void *, wl_pointer *) {},
    .axis_source = [](void *, wl_pointer *, uint32_t) {},
    .axis_stop = [](void *, wl_pointer *, uint32_t, uint32_t) {},
    .axis_discrete = [](void *, wl_pointer *, uint32_t, int32_t) {},
    .axis_value120 = [](void *, wl_pointer *, uint32_t, int32_t) {},
    .axis_relative_direction = [](void *, wl_pointer *, uint32_t, uint32_t) {},
};
static const wl_seat_listener kSeatL = {
    .capabilities = [](void *d, wl_seat *, uint32_t caps) { static_cast<LiquidNotifyApp *>(d)->onSeatCaps(caps); },
    .name = [](void *, wl_seat *, const char *) {}
};
static const zwlr_layer_surface_v1_listener kLayerL = {
    .configure = [](void *d, zwlr_layer_surface_v1 *, uint32_t s, uint32_t w, uint32_t h) {
        static_cast<LiquidNotifyApp *>(d)->onLayerConfigure(s, w, h);
    },
    .closed = [](void *d, zwlr_layer_surface_v1 *) { static_cast<LiquidNotifyApp *>(d)->stop(); }
};
static const org_kde_plasma_window_management_listener kWinMgmtL = {
    .show_desktop_changed = [](void *, org_kde_plasma_window_management *, uint32_t) {},
    .window = [](void *, org_kde_plasma_window_management *, uint32_t) {},
    .stacking_order_changed = [](void *, org_kde_plasma_window_management *, wl_array *) {},
    .stacking_order_uuid_changed = [](void *d, org_kde_plasma_window_management *, const char *u) {
        static_cast<LiquidNotifyApp *>(d)->onStackingOrderChanged(u);
    },
    .window_with_uuid = [](void *d, org_kde_plasma_window_management *, uint32_t id, const char *u) {
        static_cast<LiquidNotifyApp *>(d)->onPlasmaWindowWithUuid(id, u);
    }
};
static const wl_registry_listener kRegL = {
    .global = [](void *d, wl_registry *, uint32_t n, const char *i, uint32_t v) {
        static_cast<LiquidNotifyApp *>(d)->onRegistryGlobal(n, i, v);
    },
    .global_remove = [](void *, wl_registry *, uint32_t) {}
};

void LiquidNotifyApp::onRegistryGlobal(uint32_t name, const char *iface, uint32_t ver) {
    if (std::strcmp(iface, wl_compositor_interface.name) == 0) {
        m_compositor = static_cast<wl_compositor *>(wl_registry_bind(m_registry, name, &wl_compositor_interface, std::min(ver, 4u)));
    } else if (std::strcmp(iface, wl_output_interface.name) == 0 && !m_output) {
        m_output = static_cast<wl_output *>(wl_registry_bind(m_registry, name, &wl_output_interface, std::min(ver, 4u)));
        wl_output_add_listener(m_output, &kOutL, this);
    } else if (std::strcmp(iface, wl_seat_interface.name) == 0 && !m_seat) {
        m_seat = static_cast<wl_seat *>(wl_registry_bind(m_registry, name, &wl_seat_interface, std::min(ver, 7u)));
        wl_seat_add_listener(m_seat, &kSeatL, this);
    } else if (std::strcmp(iface, zwlr_layer_shell_v1_interface.name) == 0) {
        m_layerShell = static_cast<zwlr_layer_shell_v1 *>(wl_registry_bind(m_registry, name, &zwlr_layer_shell_v1_interface, std::min(ver, 4u)));
    } else if (std::strcmp(iface, zkde_screencast_unstable_v1_interface.name) == 0) {
        m_screencast = static_cast<zkde_screencast_unstable_v1 *>(wl_registry_bind(m_registry, name, &zkde_screencast_unstable_v1_interface, std::min(ver, 5u)));
    } else if (std::strcmp(iface, org_kde_plasma_window_management_interface.name) == 0) {
        m_winMgmt = static_cast<org_kde_plasma_window_management *>(wl_registry_bind(m_registry, name, &org_kde_plasma_window_management_interface, std::min(ver, 16u)));
        org_kde_plasma_window_management_add_listener(m_winMgmt, &kWinMgmtL, this);
    }
}

void LiquidNotifyApp::onOutputMode(uint32_t flags, int32_t w, int32_t h, int32_t refreshMHz) {
    if ((flags & WL_OUTPUT_MODE_CURRENT) && w > 0 && h > 0) {
        m_screenW = w;
        m_screenH = h;
        if (refreshMHz > 0) m_refreshHz = std::clamp((refreshMHz + 500) / 1000, 30, 360);
        if (m_configured) {
            RectI capRect{
                m_screenW - m_surfW - kMarginRight,
                m_screenH - m_surfH - kMarginBottom,
                m_surfW,
                m_surfH
            };
            m_backdrop.setCaptureRect(capRect);
            m_windowsDirty = true;
        }
    }
}

void LiquidNotifyApp::onSeatCaps(uint32_t caps) {
    if ((caps & WL_SEAT_CAPABILITY_POINTER) && !m_pointer) {
        m_pointer = wl_seat_get_pointer(m_seat);
        wl_pointer_add_listener(m_pointer, &kPtrL, this);
    }
}

void LiquidNotifyApp::onPlasmaWindowWithUuid(uint32_t, const char *uuid) {
    if (!uuid || !m_winMgmt) return;
    std::string u(uuid);
    if (m_windows.count(u)) return;

    auto win = std::make_unique<ManagedWindow>();
    win->owner = this;
    win->uuid = u;
    win->handle = org_kde_plasma_window_management_get_window_by_uuid(m_winMgmt, uuid);
    if (!win->handle) return;

    static const org_kde_plasma_window_listener kWinL = {
        .title_changed = [](void *d, org_kde_plasma_window *, const char *t) {
            auto *w = static_cast<ManagedWindow *>(d);
            w->title = t ? t : "";
            w->owner->onManagedWindowChanged();
        },
        .app_id_changed = [](void *d, org_kde_plasma_window *, const char *a) {
            auto *w = static_cast<ManagedWindow *>(d);
            w->appId = a ? a : "";
            w->owner->onManagedWindowChanged();
        },
        .state_changed = [](void *d, org_kde_plasma_window *, uint32_t f) {
            auto *w = static_cast<ManagedWindow *>(d);
            w->state = f;
            w->owner->onManagedWindowChanged();
        },
        .virtual_desktop_changed = [](void *, org_kde_plasma_window *, int32_t) {},
        .themed_icon_name_changed = [](void *, org_kde_plasma_window *, const char *) {},
        .unmapped = [](void *d, org_kde_plasma_window *) {
            auto *w = static_cast<ManagedWindow *>(d);
            std::string u2 = w->uuid;
            LiquidNotifyApp *a = w->owner;
            a->onManagedWindowUnmapped(u2);
        },
        .initial_state = [](void *d, org_kde_plasma_window *) {
            auto *w = static_cast<ManagedWindow *>(d);
            w->ready = true;
            w->owner->onManagedWindowChanged();
        },
        .parent_window = [](void *, org_kde_plasma_window *, org_kde_plasma_window *) {},
        .geometry = [](void *d, org_kde_plasma_window *, int32_t x, int32_t y, uint32_t wVal, uint32_t hVal) {
            auto *w = static_cast<ManagedWindow *>(d);
            w->geo = {x, y, static_cast<int>(wVal), static_cast<int>(hVal)};
            w->hasGeo = (wVal > 0 && hVal > 0);
            w->owner->onManagedWindowChanged();
        },
        .icon_changed = [](void *, org_kde_plasma_window *) {},
        .pid_changed = [](void *, org_kde_plasma_window *, uint32_t) {},
        .virtual_desktop_entered = [](void *, org_kde_plasma_window *, const char *) {},
        .virtual_desktop_left = [](void *, org_kde_plasma_window *, const char *) {},
        .application_menu = [](void *, org_kde_plasma_window *, const char *, const char *) {},
        .activity_entered = [](void *, org_kde_plasma_window *, const char *) {},
        .activity_left = [](void *, org_kde_plasma_window *, const char *) {},
        .resource_name_changed = [](void *, org_kde_plasma_window *, const char *) {},
    };
    org_kde_plasma_window_add_listener(win->handle, &kWinL, win.get());
    m_windows[u] = std::move(win);
}

void LiquidNotifyApp::onStackingOrderChanged(const char *uuids) {
    m_stackingOrder.clear();
    if (!uuids) return;
    std::string s(uuids);
    size_t pos = 0;
    while (pos < s.size()) {
        size_t semi = s.find(';', pos);
        if (semi == std::string::npos) semi = s.size();
        if (semi > pos) m_stackingOrder.push_back(s.substr(pos, semi - pos));
        pos = semi + 1;
    }
    m_windowsDirty = true;
}

void LiquidNotifyApp::onManagedWindowChanged() {
    m_windowsDirty = true;
}

void LiquidNotifyApp::onManagedWindowUnmapped(const std::string &uuid) {
    auto it = m_windows.find(uuid);
    if (it != m_windows.end()) {
        if (it->second->handle) org_kde_plasma_window_destroy(it->second->handle);
        m_windows.erase(it);
        m_windowsDirty = true;
    }
}

void LiquidNotifyApp::updateOverlayWindows() {
    m_windowsDirty = false;
    if (m_cards.empty()) {
        m_backdrop.setOverlayWindows({});
        return;
    }
    RectI capRect{
        m_screenW - m_surfW - kMarginRight,
        m_screenH - m_surfH - kMarginBottom,
        m_surfW,
        m_surfH
    };

    std::vector<WindowStreamTarget> targets;
    auto consider = [&](const ManagedWindow &w) {
        if (!w.ready || !w.hasGeo) return;
        if (w.state & ORG_KDE_PLASMA_WINDOW_MANAGEMENT_STATE_MINIMIZED) return;
        if (w.state & ORG_KDE_PLASMA_WINDOW_MANAGEMENT_STATE_SKIPTASKBAR) return;
        if (w.uuid == m_backdrop.desktopUuid()) return;
        std::string lo = toLowerAscii(w.appId);
        if (lo == "plasmashell" || lo == "liquid-dock" || lo == "liquid-clock" || lo == "liquid-notify") return;
        // Must overlap our bottom-right notification stack area
        bool overlaps = !(w.geo.x + w.geo.w <= capRect.x || w.geo.x >= capRect.x + capRect.w ||
                          w.geo.y + w.geo.h <= capRect.y || w.geo.y >= capRect.y + capRect.h);
        if (overlaps) {
            targets.push_back({w.uuid, w.geo});
        }
    };

    if (!m_stackingOrder.empty()) {
        for (const auto &u : m_stackingOrder) {
            auto it = m_windows.find(u);
            if (it != m_windows.end()) consider(*it->second);
        }
    } else {
        for (const auto &[_, w] : m_windows) consider(*w);
    }

    // Keep top 4 overlapping windows (Z-ordered bottom-to-top)
    if (targets.size() > 4) {
        targets.erase(targets.begin(), targets.end() - 4);
    }
    m_backdrop.setOverlayWindows(targets);
}

void LiquidNotifyApp::onLayerConfigure(uint32_t serial, uint32_t w, uint32_t h) {
    zwlr_layer_surface_v1_ack_configure(m_layerSurface, serial);
    if (w > 0 && h > 0) {
        m_surfW = static_cast<int>(w);
        m_surfH = static_cast<int>(h);
    }
    if (!m_configured) {
        m_configured = true;
        m_renderer.init(m_display, m_surface, m_surfW, m_surfH);
        m_uiSurf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, m_surfW, m_surfH);
        RectI capRect{
            m_screenW - m_surfW - kMarginRight,
            m_screenH - m_surfH - kMarginBottom,
            m_surfW,
            m_surfH
        };
        m_backdrop.setCaptureRect(capRect);
        m_backdrop.setDockPaused(true);
        updateInputRegion();
        renderNow();
    } else {
        m_renderer.resize(m_surfW, m_surfH);
        scheduleRender();
    }
}

void LiquidNotifyApp::onFrameDone(wl_callback *cb) {
    if (cb == m_frameCb) {
        wl_callback_destroy(m_frameCb);
        m_frameCb = nullptr;
        m_framePending = false;
        if ((m_dirty || hasActiveAnimation()) && m_running) {
            renderNow();
        }
    } else if (cb) {
        wl_callback_destroy(cb);
    }
}

uint32_t LiquidNotifyApp::enqueueNotify(IncomingNotif n) {
    uint32_t id = (n.replacesId > 0) ? n.replacesId : m_nextId.fetch_add(1, std::memory_order_relaxed);
    if (id == 0) id = m_nextId.fetch_add(1, std::memory_order_relaxed);
    n.id = id;
    {
        std::lock_guard<std::mutex> lk(m_queueMtx);
        m_pendingNotifs.push_back(std::move(n));
    }
    if (m_dbusWakeFd >= 0) {
        uint64_t one = 1;
        ssize_t r = write(m_dbusWakeFd, &one, sizeof(one));
        (void)r;
    }
    return id;
}

void LiquidNotifyApp::enqueueClose(uint32_t id) {
    {
        std::lock_guard<std::mutex> lk(m_queueMtx);
        m_pendingCloses.push_back(id);
    }
    if (m_dbusWakeFd >= 0) {
        uint64_t one = 1;
        ssize_t r = write(m_dbusWakeFd, &one, sizeof(one));
        (void)r;
    }
}

void LiquidNotifyApp::emitDbusClosed(uint32_t id, uint32_t reason) {
    if (!m_dbusCtx || !m_dbusConn) return;
    struct Payload { GDBusConnection *conn; uint32_t id; uint32_t reason; };
    auto *p = new Payload{m_dbusConn, id, reason};
    g_main_context_invoke(m_dbusCtx, [](gpointer data) -> gboolean {
        auto *pl = static_cast<Payload *>(data);
        if (pl->conn && !g_dbus_connection_is_closed(pl->conn)) {
            g_dbus_connection_emit_signal(pl->conn, nullptr, "/org/freedesktop/Notifications",
                                          "org.freedesktop.Notifications", "NotificationClosed",
                                          g_variant_new("(uu)", pl->id, pl->reason), nullptr);
        }
        delete pl;
        return G_SOURCE_REMOVE;
    }, p);
}

void LiquidNotifyApp::emitDbusAction(uint32_t id, const std::string &actionKey) {
    if (!m_dbusCtx || !m_dbusConn) return;
    struct Payload { GDBusConnection *conn; uint32_t id; std::string key; };
    auto *p = new Payload{m_dbusConn, id, actionKey};
    g_main_context_invoke(m_dbusCtx, [](gpointer data) -> gboolean {
        auto *pl = static_cast<Payload *>(data);
        if (pl->conn && !g_dbus_connection_is_closed(pl->conn)) {
            g_dbus_connection_emit_signal(pl->conn, nullptr, "/org/freedesktop/Notifications",
                                          "org.freedesktop.Notifications", "ActionInvoked",
                                          g_variant_new("(us)", pl->id, pl->key.c_str()), nullptr);
        }
        delete pl;
        return G_SOURCE_REMOVE;
    }, p);
}

void LiquidNotifyApp::startDbusThread() {
    m_dbusThread = std::thread([this]() {
        m_dbusCtx = g_main_context_new();
        g_main_context_push_thread_default(m_dbusCtx);
        m_dbusLoop = g_main_loop_new(m_dbusCtx, FALSE);
        m_dbusNodeInfo = g_dbus_node_info_new_for_xml(kDbusIntrospectionXml, nullptr);

        auto onBusAcquired = [](GDBusConnection *conn, const gchar *, gpointer ud) {
            auto *self = static_cast<LiquidNotifyApp *>(ud);
            self->m_dbusConn = conn;
            if (self->m_dbusNodeInfo && self->m_dbusNodeInfo->interfaces[0]) {
                self->m_dbusRegId = g_dbus_connection_register_object(
                    conn, "/org/freedesktop/Notifications",
                    self->m_dbusNodeInfo->interfaces[0],
                    &kDbusVTable, self, nullptr, nullptr);
            }
        };
        auto onNameAcquired = [](GDBusConnection *, const gchar *name, gpointer) {
            std::cerr << "[liquid-notify] Acquired D-Bus name: " << (name ? name : "") << "\n";
        };
        auto onNameLost = [](GDBusConnection *, const gchar *name, gpointer) {
            std::cerr << "[liquid-notify] Lost/could not acquire D-Bus name: " << (name ? name : "") << "\n";
        };

        m_dbusOwnerId = g_bus_own_name(
            G_BUS_TYPE_SESSION,
            "org.freedesktop.Notifications",
            static_cast<GBusNameOwnerFlags>(G_BUS_NAME_OWNER_FLAGS_ALLOW_REPLACEMENT | G_BUS_NAME_OWNER_FLAGS_REPLACE),
            onBusAcquired, onNameAcquired, onNameLost, this, nullptr);

        g_main_loop_run(m_dbusLoop);

        if (m_dbusOwnerId) { g_bus_unown_name(m_dbusOwnerId); m_dbusOwnerId = 0; }
        if (m_dbusConn && m_dbusRegId) {
            g_dbus_connection_unregister_object(m_dbusConn, m_dbusRegId);
            m_dbusRegId = 0;
        }
        m_dbusConn = nullptr;
        if (m_dbusNodeInfo) { g_dbus_node_info_unref(m_dbusNodeInfo); m_dbusNodeInfo = nullptr; }
        g_main_loop_unref(m_dbusLoop);
        m_dbusLoop = nullptr;
        g_main_context_pop_thread_default(m_dbusCtx);
        g_main_context_unref(m_dbusCtx);
        m_dbusCtx = nullptr;
    });
}

void LiquidNotifyApp::stopDbusThread() {
    if (m_dbusLoop) g_main_loop_quit(m_dbusLoop);
    if (m_dbusThread.joinable()) m_dbusThread.join();
}

void LiquidNotifyApp::reloadConfigIfChanged() {
    std::string p = configFilePath();
    struct stat st{};
    if (stat(p.c_str(), &st) == 0 && st.st_mtime != m_cfgMtime) {
        m_cfgMtime = st.st_mtime;
        m_cfg = loadConfig();
    }
}

void LiquidNotifyApp::measureCardHeight(NotifCard &card) {
    cairo_surface_t *tmp = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 8, 8);
    cairo_t *cr = cairo_create(tmp);
    PangoLayout *l = pango_cairo_create_layout(cr);
    pango_cairo_context_set_font_options(pango_layout_get_context(l), m_fontOpts);

    int padL = card.iconSurf ? kPadLeftIcon : kPadLeftNoIcon;
    int textW = kCardW - padL - kPadRight;
    int h = kPadTop;

    // App name row
    h += 18;

    // Title row (strictly single line)
    if (!card.summary.empty()) {
        pango_layout_set_single_paragraph_mode(l, TRUE);
        pango_layout_set_font_description(l, m_fdTitle);
        pango_layout_set_width(l, textW * PANGO_SCALE);
        pango_layout_set_height(l, -1);
        pango_layout_set_ellipsize(l, PANGO_ELLIPSIZE_END);
        pango_layout_set_text(l, card.summary.c_str(), -1);
        int tw = 0, th = 0;
        pango_layout_get_pixel_size(l, &tw, &th);
        h += std::max(18, th) + 4;
    }

    // Body (strictly capped to kBodyMaxH total pixels across ALL paragraphs!)
    if (!card.body.empty()) {
        pango_layout_set_single_paragraph_mode(l, FALSE);
        pango_layout_set_font_description(l, m_fdBody);
        pango_layout_set_width(l, textW * PANGO_SCALE);
        pango_layout_set_wrap(l, PANGO_WRAP_WORD_CHAR);
        pango_layout_set_ellipsize(l, PANGO_ELLIPSIZE_END);
        pango_layout_set_height(l, kBodyMaxH * PANGO_SCALE);
        pango_layout_set_text(l, card.body.c_str(), -1);
        int bw = 0, bh = 0;
        pango_layout_get_pixel_size(l, &bw, &bh);
        h += std::min(kBodyMaxH, std::max(16, bh)) + 6;
    }

    if (card.progressValue >= 0) h += 14;
    if (!card.actions.empty()) h += 36;

    h += kPadBottom;
    // Ensure icon height (36px) also has clean vertical room
    int minH = card.iconSurf ? 74 : 68;
    card.height = std::clamp(h, minH, 192);

    g_object_unref(l);
    cairo_destroy(cr);
    cairo_surface_destroy(tmp);
}

void LiquidNotifyApp::layoutCards() {
    // Stack bottom-to-top inside m_surfH (newest at bottom = closest to bottom-right corner)
    double curBottom = double(m_surfH) - 4.0;
    for (int i = static_cast<int>(m_cards.size()) - 1; i >= 0; --i) {
        if (m_cards[i].dismissing) continue;
        double targetY = curBottom - double(m_cards[i].height);
        m_cards[i].yPos.setTarget(targetY);
        curBottom = targetY - double(kCardGap);
    }
}

void LiquidNotifyApp::dismissCard(size_t idx, uint32_t reason) {
    if (idx >= m_cards.size() || m_cards[idx].dismissing) return;
    m_cards[idx].dismissing = true;
    m_cards[idx].closeReason = reason;
    m_cards[idx].offsetX.setTarget(double(kCardW + 48));
    layoutCards();
    scheduleRender();
}

void LiquidNotifyApp::activateAppForCard(const NotifCard &card) {
    std::string targetDesk = toLowerAscii(card.desktopEntry);
    std::string targetApp = toLowerAscii(card.appName);
    if (targetDesk.empty() && targetApp.empty()) return;

    ManagedWindow *best = nullptr;
    for (const auto &[_, w] : m_windows) {
        if (!w->ready || !w->handle) continue;
        std::string aid = toLowerAscii(w->appId);
        std::string ttl = toLowerAscii(w->title);
        if ((!targetDesk.empty() && (aid == targetDesk || aid.find(targetDesk) != std::string::npos)) ||
            (!targetApp.empty() && (aid.find(targetApp) != std::string::npos || ttl.find(targetApp) != std::string::npos))) {
            best = w.get();
            break;
        }
    }
    if (best && best->handle) {
        org_kde_plasma_window_set_state(
            best->handle,
            ORG_KDE_PLASMA_WINDOW_MANAGEMENT_STATE_ACTIVE | ORG_KDE_PLASMA_WINDOW_MANAGEMENT_STATE_MINIMIZED,
            ORG_KDE_PLASMA_WINDOW_MANAGEMENT_STATE_ACTIVE);
    }
}

void LiquidNotifyApp::processIncomingQueue() {
    std::vector<IncomingNotif> incoming;
    std::vector<uint32_t> closes;
    {
        std::lock_guard<std::mutex> lk(m_queueMtx);
        incoming.swap(m_pendingNotifs);
        closes.swap(m_pendingCloses);
    }

    if (!incoming.empty()) {
        reloadConfigIfChanged();
        m_apps.rescanIfChanged();
    }

    for (uint32_t cid : closes) {
        for (size_t i = 0; i < m_cards.size(); ++i) {
            if (m_cards[i].id == cid) { dismissCard(i, 3); break; }
        }
    }

    for (auto &n : incoming) {
        // Resolve icon: 1) raw image-data, 2) image-path, 3) app_icon / desktop-entry / app_name
        cairo_surface_t *icon = nullptr;
        bool owns = false;
        if (!n.rawImage.bytes.empty()) {
            icon = createIconFromRaw(n.rawImage);
            owns = (icon != nullptr);
        }
        if (!icon && !n.imagePath.empty()) {
            icon = loadImagePathSurface(n.imagePath);
            owns = (icon != nullptr);
            if (!icon && n.imagePath[0] != '/' && n.imagePath.rfind("file://", 0) != 0) {
                const DesktopEntry *deImg = m_apps.findByAppId(n.imagePath);
                std::string iconKey = (deImg && !deImg->icon.empty()) ? deImg->icon : n.imagePath;
                icon = m_apps.getIconSurface(iconKey, n.appName.empty() ? "!" : n.appName.substr(0, 1));
                owns = false;
            }
        }
        if (!icon && !n.appIcon.empty()) {
            if (n.appIcon[0] == '/' || n.appIcon.rfind("file://", 0) == 0) {
                icon = loadImagePathSurface(n.appIcon);
                owns = (icon != nullptr);
            } else {
                // If app_icon is actually a desktop ID (e.g. org.telegram.desktop), resolve its real icon name first!
                const DesktopEntry *deByIcon = m_apps.findByAppId(n.appIcon);
                std::string iconKey = (deByIcon && !deByIcon->icon.empty()) ? deByIcon->icon : n.appIcon;
                icon = m_apps.getIconSurface(iconKey, n.appName.empty() ? "!" : n.appName.substr(0, 1));
                owns = false;
            }
        }
        if (!icon) {
            const DesktopEntry *de = nullptr;
            if (!n.desktopEntry.empty()) de = m_apps.findByAppId(n.desktopEntry);
            if (!de && !n.appName.empty()) de = m_apps.findByAppId(n.appName);
            if (de && !de->icon.empty()) {
                icon = m_apps.getIconSurface(de->icon, de->name.empty() ? "!" : de->name.substr(0, 1));
                owns = false;
            }
        }

        // Check replaces_id (update existing card in-place without flashing!)
        NotifCard *existing = nullptr;
        if (n.replacesId > 0) {
            for (auto &c : m_cards) {
                if (c.id == n.replacesId && !c.dismissing) { existing = &c; break; }
            }
        }

        auto populate = [&](NotifCard &c, bool isNew) {
            c.id = n.id;
            c.appName = !n.appName.empty() ? n.appName : (!n.desktopEntry.empty() ? n.desktopEntry : "Система");
            c.desktopEntry = n.desktopEntry;
            c.summary = !n.summary.empty() ? n.summary : c.appName;
            c.body = n.body;
            c.timeStr = formatCurrentHHMM();
            c.actions = std::move(n.actions);
            c.hasDefaultAction = n.hasDefaultAction;
            c.urgency = n.urgency;
            c.progressValue = n.progressValue;
            if (c.ownsIcon && c.iconSurf) cairo_surface_destroy(c.iconSurf);
            c.iconSurf = icon;
            c.ownsIcon = owns;

            if (n.expireMs == 0 && n.urgency == 2) {
                c.sticky = true;
                c.remainMs = 60000.0;
            } else if (n.expireMs > 0) {
                c.sticky = false;
                c.remainMs = std::clamp(double(n.expireMs), 2500.0, 20000.0);
            } else {
                c.sticky = false;
                c.remainMs = (n.urgency == 2) ? 10000.0 : 5200.0;
            }
            measureCardHeight(c);
            if (isNew) {
                c.offsetX.snap(double(kCardW + 44));
                c.offsetX.setTarget(0.0);
                c.yPos.snap(double(m_surfH) - 4.0 - double(c.height));
                c.alpha = 0.0;
            }
        };

        if (existing) {
            populate(*existing, false);
        } else {
            NotifCard c;
            populate(c, true);
            m_cards.push_back(std::move(c));

            // Keep at most kMaxVisibleCards active cards
            int activeCount = 0;
            for (const auto &cc : m_cards) if (!cc.dismissing) ++activeCount;
            if (activeCount > kMaxVisibleCards) {
                for (size_t i = 0; i < m_cards.size(); ++i) {
                    if (!m_cards[i].dismissing) { dismissCard(i, 1); break; }
                }
            }
        }
    }

    if (!incoming.empty() || !closes.empty()) {
        layoutCards();
        if (!m_cards.empty()) {
            m_idleCleared = false;
            m_backdrop.setDockPaused(false);
            m_backdrop.ensureDesktopStream();
            m_windowsDirty = true;
        }
        scheduleRender();
    }
}

void LiquidNotifyApp::updateInputRegion() {
    if (!m_compositor || !m_surface) return;
    wl_region *reg = wl_compositor_create_region(m_compositor);
    for (const auto &c : m_cards) {
        if (c.dismissing || c.alpha < 0.1) continue;
        int x = static_cast<int>(std::floor(double(m_surfW - kCardW) + c.offsetX.pos));
        int y = static_cast<int>(std::floor(c.yPos.pos));
        if (x < m_surfW) {
            wl_region_add(reg, std::max(0, x), std::max(0, y), kCardW, c.height);
        }
    }
    wl_surface_set_input_region(m_surface, reg);
    wl_region_destroy(reg);
}

void LiquidNotifyApp::onPointerLeave() {
    m_mouseX = -1;
    m_mouseY = -1;
    bool changed = false;
    for (auto &c : m_cards) {
        if (c.hovered || c.hoverClose || c.hoverActionIdx != -1) {
            c.hovered = false;
            c.hoverClose = false;
            c.hoverActionIdx = -1;
            changed = true;
        }
    }
    if (changed) scheduleRender();
}

void LiquidNotifyApp::onPointerMotion(double x, double y) {
    m_mouseX = x;
    m_mouseY = y;
    bool changed = false;
    for (auto &c : m_cards) {
        if (c.dismissing) continue;
        double cx = double(m_surfW - kCardW) + c.offsetX.pos;
        double cy = c.yPos.pos;
        bool inCard = (x >= cx && x <= cx + kCardW && y >= cy && y <= cy + c.height);
        bool inClose = inCard && (x >= cx + kCardW - 34.0 && x <= cx + kCardW - 6.0 &&
                                  y >= cy + 6.0 && y <= cy + 32.0);
        int actIdx = -1;
        if (inCard) {
            for (int ai = 0; ai < static_cast<int>(c.actions.size()); ++ai) {
                const auto &a = c.actions[ai];
                if (x >= a.rx && x <= a.rx + a.rw && y >= a.ry && y <= a.ry + a.rh) {
                    actIdx = ai;
                    break;
                }
            }
        }
        if (c.hovered != inCard || c.hoverClose != inClose || c.hoverActionIdx != actIdx) {
            c.hovered = inCard;
            c.hoverClose = inClose;
            c.hoverActionIdx = actIdx;
            changed = true;
        }
    }
    if (changed) scheduleRender();
}

void LiquidNotifyApp::onPointerButton(uint32_t button, uint32_t state) {
    if (state != WL_POINTER_BUTTON_STATE_PRESSED) return;
    for (size_t i = 0; i < m_cards.size(); ++i) {
        auto &c = m_cards[i];
        if (c.dismissing || !c.hovered) continue;

        // Right or middle click anywhere on card -> instant smooth dismiss!
        if (button == BTN_RIGHT || button == BTN_MIDDLE) {
            dismissCard(i, 2);
            return;
        }
        if (button != BTN_LEFT) return;

        // Close 'x' button
        if (c.hoverClose) {
            dismissCard(i, 2);
            return;
        }
        // Specific action button
        if (c.hoverActionIdx >= 0 && c.hoverActionIdx < static_cast<int>(c.actions.size())) {
            emitDbusAction(c.id, c.actions[c.hoverActionIdx].key);
            dismissCard(i, 2);
            return;
        }
        // Body click -> default action and/or focus sender app window!
        if (c.hasDefaultAction) {
            emitDbusAction(c.id, "default");
        }
        activateAppForCard(c);
        dismissCard(i, 2);
        return;
    }
}

bool LiquidNotifyApp::hasActiveAnimation() const {
    for (const auto &c : m_cards) {
        if (c.offsetX.isMoving() || c.yPos.isMoving()) return true;
        if (!c.dismissing && c.alpha < 0.995) return true;
        if (c.dismissing && c.alpha > 0.005) return true;
    }
    return false;
}

void LiquidNotifyApp::tickAnimations(double dtSec) {
    dtSec = std::clamp(dtSec, 0.001, 0.033);
    // Crisp macOS-like critically damped slide physics (zero cartoon bounce!)
    constexpr double kStiff = 340.0;
    constexpr double kDamp  = 37.0;

    for (size_t i = 0; i < m_cards.size();) {
        auto &c = m_cards[i];
        c.offsetX.step(dtSec, kStiff, kDamp);
        c.yPos.step(dtSec, kStiff, kDamp);

        if (c.dismissing) {
            c.alpha = std::max(0.0, c.alpha - dtSec * 5.2);
            if (c.alpha <= 0.01 && c.offsetX.pos > double(kCardW) * 0.65) {
                emitDbusClosed(c.id, c.closeReason);
                m_cards.erase(m_cards.begin() + static_cast<ptrdiff_t>(i));
                continue;
            }
        } else {
            c.alpha = std::min(1.0, c.alpha + dtSec * 7.5);
            // Countdown pauses automatically while cursor hovers card!
            if (!c.hovered && !c.sticky) {
                c.remainMs -= dtSec * 1000.0;
                if (c.remainMs <= 0.0) {
                    dismissCard(i, 1);
                }
            }
        }
        ++i;
    }
}

void LiquidNotifyApp::scheduleRender() {
    if (!m_configured) { m_dirty = true; return; }
    if (!m_framePending) {
        renderNow();
    } else {
        m_dirty = true;
    }
}

void LiquidNotifyApp::renderNow() {
    if (!m_configured || !m_renderer.isReady() || !m_uiSurf) return;
    m_dirty = false;

    auto now = std::chrono::steady_clock::now();
    if (m_lastFrameTime.time_since_epoch().count() > 0) {
        double dt = std::chrono::duration<double>(now - m_lastFrameTime).count();
        tickAnimations(dt);
    }
    m_lastFrameTime = now;

    if (m_windowsDirty) updateOverlayWindows();

    // Idle shutdown of GPU & PipeWire capture when 0 cards remain!
    if (m_cards.empty()) {
        if (!m_idleCleared) {
            cairo_t *cr = cairo_create(m_uiSurf);
            cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
            cairo_set_source_rgba(cr, 0, 0, 0, 0);
            cairo_paint(cr);
            cairo_destroy(cr);
            cairo_surface_flush(m_uiSurf);
            m_renderer.uploadUiBgraPremul(cairo_image_surface_get_data(m_uiSurf), m_surfW, m_surfH);

            GlassStateSnapshot optics{};
            m_renderer.renderFrame(optics, nullptr, 0, false);
            updateInputRegion();
            m_backdrop.setDockPaused(true);
            m_idleCleared = true;
        }
        return;
    }

    // Always reload dock config live if user tweaked sliders in Dock Settings
    reloadConfigIfChanged();

    // Grab latest live backdrop (wallpaper + live windows behind bottom-right!)
    int bw = 0, bh = 0;
    if (m_backdrop.copyLatestFrame(m_backdropBuf, bw, bh, m_backdropGen)) {
        m_renderer.uploadBackdropRgba(m_backdropBuf.data(), bw, bh);
    }

    const bool useGlass = m_cfg.glass_enabled && m_renderer.hasBackdrop();
    const float cardR = std::clamp(m_cfg.corner_radius, 8.0f, 28.0f);

    // Build Vulkan Liquid Glass pills & Cairo foreground typography/icons
    std::vector<GlassPillDraw> pills;
    pills.reserve(m_cards.size());

    cairo_t *cr = cairo_create(m_uiSurf);
    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    cairo_set_source_rgba(cr, 0, 0, 0, 0);
    cairo_paint(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
    cairo_set_font_options(cr, m_fontOpts);

    PangoLayout *layout = pango_cairo_create_layout(cr);
    pango_cairo_context_set_font_options(pango_layout_get_context(layout), m_fontOpts);

    for (auto &c : m_cards) {
        double cx = double(m_surfW - kCardW) + c.offsetX.pos;
        double cy = c.yPos.pos;
        double a = std::clamp(c.alpha, 0.0, 1.0);
        if (a <= 0.01 || cx >= double(m_surfW)) continue;

        pills.push_back({
            static_cast<float>(cx), static_cast<float>(cy),
            static_cast<float>(kCardW), static_cast<float>(c.height),
            cardR, static_cast<float>(a), 0.0f
        });

        cairo_save(cr);
        drawRoundedRect(cr, cx, cy, kCardW, c.height, cardR);
        cairo_clip(cr);

        // ZERO dark box over live Vulkan Liquid Glass so bevel refraction, 7-band dispersion,
        // and specular rim match the dock bar 1:1! Fallback fill only if backdrop hasn't arrived yet.
        if (!useGlass) {
            cairo_set_source_rgba(cr, 0.075, 0.082, 0.100, 0.86 * a);
            cairo_paint(cr);
        }

        // Helper for crisp readable text over pure transparent Liquid Glass (subtle 1px shadow)
        auto showTextShadowed = [&](double tx, double ty, double r, double g, double b, double alpha) {
            cairo_set_source_rgba(cr, 0.0, 0.0, 0.0, 0.38 * alpha);
            cairo_move_to(cr, tx, ty + 1.0);
            pango_cairo_show_layout(cr, layout);
            cairo_set_source_rgba(cr, r, g, b, alpha);
            cairo_move_to(cr, tx, ty);
            pango_cairo_show_layout(cr, layout);
        };

        // App icon / contact avatar (clean 36x36 rounded squircle, generous edge breathing room)
        double textX = cx + double(kPadLeftNoIcon);
        if (c.iconSurf) {
            double ix = cx + 16.0;
            double iy = cy + double(kPadTop) + 2.0;
            double isz = 36.0;
            cairo_save(cr);
            drawRoundedRect(cr, ix, iy, isz, isz, 9.0);
            cairo_clip(cr);
            int sw = cairo_image_surface_get_width(c.iconSurf);
            int sh = cairo_image_surface_get_height(c.iconSurf);
            if (sw > 0 && sh > 0) {
                cairo_translate(cr, ix, iy);
                cairo_scale(cr, isz / sw, isz / sh);
                cairo_set_source_surface(cr, c.iconSurf, 0, 0);
                cairo_paint_with_alpha(cr, a);
            }
            cairo_restore(cr);
            textX = cx + double(kPadLeftIcon);
        }

        double textW = (cx + double(kCardW - kPadRight)) - textX;
        double curY = cy + double(kPadTop);

        // Top row: subtle urgency dot (ONLY for critical=2) + app name + quiet time (or hover 'x')
        double appX = textX;
        if (c.urgency == 2) {
            cairo_arc(cr, appX + 3.5, curY + 7.5, 3.0, 0, 2 * M_PI);
            cairo_set_source_rgba(cr, 0.96, 0.62, 0.34, 0.92 * a);
            cairo_fill(cr);
            appX += 11.0;
        }
        pango_layout_set_single_paragraph_mode(layout, TRUE);
        pango_layout_set_font_description(layout, m_fdApp);
        pango_layout_set_width(layout, static_cast<int>(std::max(40.0, textW - 44.0) * PANGO_SCALE));
        pango_layout_set_height(layout, -1);
        pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_END);
        pango_layout_set_text(layout, c.appName.c_str(), -1);
        showTextShadowed(appX, curY, 0.92, 0.94, 0.98, 0.78 * a);

        // Right side of top row: quiet timestamp at rest, subtle 'x' on hover
        if (c.hovered) {
            double bx = cx + double(kCardW - kPadRight) - 6.0;
            double by = cy + double(kPadTop) + 6.0;
            if (c.hoverClose) {
                cairo_arc(cr, bx, by, 10.0, 0, 2 * M_PI);
                cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.16 * a);
                cairo_fill(cr);
            }
            cairo_set_source_rgba(cr, 0.96, 0.97, 1.0, (c.hoverClose ? 1.0 : 0.75) * a);
            cairo_set_line_width(cr, 1.35);
            cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
            cairo_move_to(cr, bx - 3.5, by - 3.5); cairo_line_to(cr, bx + 3.5, by + 3.5);
            cairo_move_to(cr, bx + 3.5, by - 3.5); cairo_line_to(cr, bx - 3.5, by + 3.5);
            cairo_stroke(cr);
        } else {
            pango_layout_set_width(layout, -1);
            pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_NONE);
            pango_layout_set_text(layout, c.timeStr.c_str(), -1);
            int tw = 0, th = 0;
            pango_layout_get_pixel_size(layout, &tw, &th);
            showTextShadowed(cx + double(kCardW - kPadRight) - tw, curY, 0.92, 0.94, 0.98, 0.60 * a);
        }
        curY += 18.0;

        // Title (strictly single line, high-contrast crisp off-white)
        if (!c.summary.empty()) {
            pango_layout_set_single_paragraph_mode(layout, TRUE);
            pango_layout_set_font_description(layout, m_fdTitle);
            pango_layout_set_width(layout, static_cast<int>(textW * PANGO_SCALE));
            pango_layout_set_height(layout, -1);
            pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_END);
            pango_layout_set_text(layout, c.summary.c_str(), -1);
            int tw = 0, th = 0;
            pango_layout_get_pixel_size(layout, &tw, &th);
            showTextShadowed(textX, curY, 0.98, 0.99, 1.0, 0.98 * a);
            curY += std::max(18, th) + 4.0;
        }

        // Body (strictly clipped to kBodyMaxH total height across all paragraphs, never reaches card edge!)
        if (!c.body.empty()) {
            double reservedBot = double(kPadBottom) + (c.progressValue >= 0 ? 14.0 : 0.0) +
                                 (!c.actions.empty() ? 36.0 : 0.0);
            int availBodyH = std::clamp(static_cast<int>((cy + c.height - reservedBot) - curY), 16, kBodyMaxH);
            pango_layout_set_single_paragraph_mode(layout, FALSE);
            pango_layout_set_font_description(layout, m_fdBody);
            pango_layout_set_width(layout, static_cast<int>(textW * PANGO_SCALE));
            pango_layout_set_wrap(layout, PANGO_WRAP_WORD_CHAR);
            pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_END);
            pango_layout_set_height(layout, availBodyH * PANGO_SCALE);
            pango_layout_set_text(layout, c.body.c_str(), -1);
            int bw2 = 0, bh2 = 0;
            pango_layout_get_pixel_size(layout, &bw2, &bh2);
            showTextShadowed(textX, curY, 0.93, 0.95, 0.98, 0.92 * a);
            curY += std::min(availBodyH, std::max(16, bh2)) + 6.0;
        }

        // Optional slim progress bar (ONLY if app actually sent hints["value"])
        if (c.progressValue >= 0) {
            double barY = curY + 2.0;
            drawRoundedRect(cr, textX, barY, textW, 3.5, 1.75);
            cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.14 * a);
            cairo_fill(cr);
            double fillW = textW * (std::clamp(c.progressValue, 0, 100) / 100.0);
            if (fillW > 2.0) {
                drawRoundedRect(cr, textX, barY, fillW, 3.5, 1.75);
                cairo_set_source_rgba(cr, 0.95, 0.97, 1.0, 0.86 * a);
                cairo_fill(cr);
            }
            curY += 14.0;
        }

        // Optional action buttons (clean subtle pills with generous bottom padding)
        if (!c.actions.empty()) {
            pango_layout_set_single_paragraph_mode(layout, TRUE);
            pango_layout_set_font_description(layout, m_fdBtn);
            pango_layout_set_height(layout, -1);
            double btnY = cy + c.height - double(kPadBottom) - 25.0;
            double gap = 7.0;
            int nAct = static_cast<int>(c.actions.size());
            double btnW = (textW - gap * (nAct - 1)) / double(nAct);
            for (int ai = 0; ai < nAct; ++ai) {
                auto &act = c.actions[ai];
                double bx = textX + ai * (btnW + gap);
                act.rx = bx; act.ry = btnY; act.rw = btnW; act.rh = 25.0;
                drawRoundedRect(cr, bx, btnY, btnW, 25.0, 8.0);
                bool hov = (c.hoverActionIdx == ai);
                cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, (hov ? 0.20 : 0.11) * a);
                cairo_fill(cr);

                pango_layout_set_width(layout, static_cast<int>(std::max(20.0, btnW - 12.0) * PANGO_SCALE));
                pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_END);
                pango_layout_set_text(layout, act.label.c_str(), -1);
                int lw = 0, lh = 0;
                pango_layout_get_pixel_size(layout, &lw, &lh);
                cairo_set_source_rgba(cr, 0.96, 0.97, 1.0, (hov ? 1.0 : 0.90) * a);
                cairo_move_to(cr, bx + (btnW - lw) * 0.5, btnY + (25.0 - lh) * 0.5);
                pango_cairo_show_layout(cr, layout);
            }
        }

        cairo_restore(cr);
    }

    g_object_unref(layout);
    cairo_destroy(cr);
    cairo_surface_flush(m_uiSurf);

    // Exact 1:1 dock bar glass config from ~/.config/liquid-dock/config.ini (ZERO clamping/overrides!)
    GlassStateSnapshot optics{};
    optics.corner_radius = cardR;
    optics.bevel_width = m_cfg.bevel_width;
    optics.refraction_strength = m_cfg.refraction_strength;
    optics.blur_radius = m_cfg.blur_radius;
    optics.frost = m_cfg.frost;
    optics.dispersion = m_cfg.dispersion;
    optics.tint_r = m_cfg.tint_r;
    optics.tint_g = m_cfg.tint_g;
    optics.tint_b = m_cfg.tint_b;
    optics.tint_a = m_cfg.tint_a;
    optics.rim_intensity = m_cfg.rim_intensity;

    m_renderer.uploadUiBgraPremul(cairo_image_surface_get_data(m_uiSurf), m_surfW, m_surfH);
    updateInputRegion();

    // Request next vsync frame ONLY while animating (240Hz slide/reflow, zero waste when settled!)
    if (m_frameCb) { wl_callback_destroy(m_frameCb); m_frameCb = nullptr; }
    if (hasActiveAnimation()) {
        m_frameCb = wl_surface_frame(m_surface);
        wl_callback_add_listener(m_frameCb, &kFrameL, this);
        m_framePending = true;
    }

    m_renderer.renderFrame(optics, pills.data(), static_cast<int>(pills.size()), useGlass && !pills.empty());
}

bool LiquidNotifyApp::init() {
    m_cfg = loadConfig();
    struct stat st{};
    if (stat(configFilePath().c_str(), &st) == 0) m_cfgMtime = st.st_mtime;
    m_apps.scan();

    m_dbusWakeFd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    m_timerFd = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);
    if (m_timerFd >= 0) {
        itimerspec ts{};
        ts.it_value.tv_nsec = 100000000;
        ts.it_interval.tv_nsec = 100000000;
        timerfd_settime(m_timerFd, 0, &ts, nullptr);
    }

    // Start D-Bus org.freedesktop.Notifications server IMMEDIATELY (responds in <0.1ms!)
    startDbusThread();

    m_display = wl_display_connect(nullptr);
    if (!m_display) return false;
    m_registry = wl_display_get_registry(m_display);
    wl_registry_add_listener(m_registry, &kRegL, this);
    wl_display_roundtrip(m_display);
    wl_display_roundtrip(m_display);
    if (!m_compositor || !m_layerShell) return false;

    m_fontOpts = cairo_font_options_create();
    cairo_font_options_set_antialias(m_fontOpts, CAIRO_ANTIALIAS_GRAY);
    cairo_font_options_set_hint_style(m_fontOpts, CAIRO_HINT_STYLE_SLIGHT);
    m_fdApp = pango_font_description_from_string("Noto Sans Medium 8.5");
    m_fdTitle = pango_font_description_from_string("Noto Sans SemiBold 10");
    m_fdBody = pango_font_description_from_string("Noto Sans 9.2");
    m_fdBtn = pango_font_description_from_string("Noto Sans Medium 8.8");

    if (m_screencast) {
        int fps = (m_cfg.backdrop_fps > 0) ? m_cfg.backdrop_fps : m_refreshHz;
        m_backdrop.init(m_screencast, m_screenW, m_screenH, fps);
        m_backdrop.setDockPaused(true);
    }

    m_surface = wl_compositor_create_surface(m_compositor);
    m_layerSurface = zwlr_layer_shell_v1_get_layer_surface(
        m_layerShell, m_surface, m_output,
        ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY, "notification");
    zwlr_layer_surface_v1_set_size(m_layerSurface, m_surfW, m_surfH);
    zwlr_layer_surface_v1_set_anchor(
        m_layerSurface, ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM | ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT);
    zwlr_layer_surface_v1_set_margin(m_layerSurface, 0, kMarginRight, kMarginBottom, 0);
    zwlr_layer_surface_v1_set_exclusive_zone(m_layerSurface, 0);
    zwlr_layer_surface_v1_set_keyboard_interactivity(m_layerSurface, 0);
    zwlr_layer_surface_v1_add_listener(m_layerSurface, &kLayerL, this);
    wl_surface_commit(m_surface);
    wl_display_roundtrip(m_display);

    std::cerr << "[liquid-notify] Ready (" << m_screenW << "x" << m_screenH << " @ " << m_refreshHz << " Hz)\n";
    return true;
}

int LiquidNotifyApp::run() {
    int wlFd = wl_display_get_fd(m_display);
    int pwFd = m_backdrop.notifyFd();

    while (m_running) {
        while (wl_display_prepare_read(m_display) != 0) wl_display_dispatch_pending(m_display);
        wl_display_flush(m_display);

        pollfd fds[4]{};
        int n = 0;
        int idxWl = n; fds[n++] = {wlFd, POLLIN, 0};
        int idxDbus = -1;
        if (m_dbusWakeFd >= 0) { idxDbus = n; fds[n++] = {m_dbusWakeFd, POLLIN, 0}; }
        int idxPw = -1;
        if (pwFd >= 0) { idxPw = n; fds[n++] = {pwFd, POLLIN, 0}; }
        int idxTimer = -1;
        // Only poll timerfd when cards are visible (true 0% CPU wakeups when idle!)
        if (m_timerFd >= 0 && !m_cards.empty()) { idxTimer = n; fds[n++] = {m_timerFd, POLLIN, 0}; }

        int ret = poll(fds, n, -1);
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

        if (idxDbus >= 0 && (fds[idxDbus].revents & POLLIN)) {
            uint64_t val = 0;
            ssize_t r = read(m_dbusWakeFd, &val, sizeof(val));
            (void)r;
            processIncomingQueue();
        }
        if (idxPw >= 0 && (fds[idxPw].revents & POLLIN)) {
            m_backdrop.consumeNotify();
            if (!m_cards.empty()) scheduleRender();
        }
        if (idxTimer >= 0 && (fds[idxTimer].revents & POLLIN)) {
            uint64_t exp = 0;
            ssize_t r = read(m_timerFd, &exp, sizeof(exp));
            (void)r;
            if (!m_cards.empty()) {
                auto now = std::chrono::steady_clock::now();
                double dt = (m_lastFrameTime.time_since_epoch().count() > 0)
                    ? std::chrono::duration<double>(now - m_lastFrameTime).count() : 0.1;
                bool anyExpired = false;
                for (size_t i = 0; i < m_cards.size(); ++i) {
                    auto &c = m_cards[i];
                    if (!c.dismissing && !c.hovered && !c.sticky) {
                        if (c.remainMs - dt * 1000.0 <= 0.0) anyExpired = true;
                    }
                }
                if (anyExpired || hasActiveAnimation()) {
                    scheduleRender();
                } else {
                    // Advance countdown quietly without burning a GPU frame
                    for (auto &c : m_cards) {
                        if (!c.dismissing && !c.hovered && !c.sticky) {
                            c.remainMs = std::max(0.0, c.remainMs - dt * 1000.0);
                        }
                    }
                    m_lastFrameTime = now;
                }
            }
        }
    }

    stopDbusThread();
    m_cards.clear();
    m_backdrop.shutdown();
    m_renderer.shutdown();
    if (m_frameCb) wl_callback_destroy(m_frameCb);
    if (m_uiSurf) cairo_surface_destroy(m_uiSurf);
    if (m_fdApp) pango_font_description_free(m_fdApp);
    if (m_fdTitle) pango_font_description_free(m_fdTitle);
    if (m_fdBody) pango_font_description_free(m_fdBody);
    if (m_fdBtn) pango_font_description_free(m_fdBtn);
    if (m_fontOpts) cairo_font_options_destroy(m_fontOpts);
    for (auto &[_, w] : m_windows) {
        if (w->handle) org_kde_plasma_window_destroy(w->handle);
    }
    m_windows.clear();
    if (m_dbusWakeFd >= 0) close(m_dbusWakeFd);
    if (m_timerFd >= 0) close(m_timerFd);
    if (m_layerSurface) zwlr_layer_surface_v1_destroy(m_layerSurface);
    if (m_surface) wl_surface_destroy(m_surface);
    if (m_pointer) wl_pointer_destroy(m_pointer);
    if (m_seat) wl_seat_destroy(m_seat);
    if (m_winMgmt) org_kde_plasma_window_management_destroy(m_winMgmt);
    if (m_screencast) zkde_screencast_unstable_v1_destroy(m_screencast);
    if (m_layerShell) zwlr_layer_shell_v1_destroy(m_layerShell);
    if (m_output) wl_output_destroy(m_output);
    if (m_compositor) wl_compositor_destroy(m_compositor);
    if (m_registry) wl_registry_destroy(m_registry);
    if (m_display) wl_display_disconnect(m_display);
    return 0;
}

} // namespace

int main() {
    struct sigaction sa{};
    sa.sa_handler = onSig;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGINT, &sa, nullptr);
    sigaction(SIGTERM, &sa, nullptr);
    signal(SIGPIPE, SIG_IGN);
    signal(SIGCHLD, SIG_IGN);

    LiquidNotifyApp app;
    g_app = &app;
    if (!app.init()) {
        std::cerr << "[liquid-notify] Failed to initialize\n";
        return 1;
    }
    int rc = app.run();
    g_app = nullptr;
    return rc;
}
