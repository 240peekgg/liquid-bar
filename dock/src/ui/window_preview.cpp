#include "window_preview.h"
#include "dock_anim.h"

#include <linux/input-event-codes.h>
#include <pango/pangocairo.h>
#include <pipewire/pipewire.h>
#include <spa/param/video/format-utils.h>
#include <spa/pod/builder.h>
#include <sys/eventfd.h>
#include <unistd.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <unordered_map>

namespace liquiddock {

namespace {

constexpr int kPad = 12;
constexpr int kCardW = 228;
constexpr int kCardH = 170;
constexpr int kCardGap = 10;
constexpr int kHeaderH = 30;
constexpr int kThumbPadX = 8;
constexpr int kThumbPadBot = 8;
constexpr int kThumbBoxW = kCardW - kThumbPadX * 2;          // 212
constexpr int kThumbBoxH = kCardH - kHeaderH - kThumbPadBot; // 132
constexpr int kJellyMargin = 16; // extra surface margin so spring overshoot & jelly stretch never clip!
constexpr int kSlideHeadroom = 28;

void drawRoundedRect(cairo_t *cr, double x, double y, double w, double h, double r) {
    r = std::min(r, std::min(w, h) * 0.5);
    cairo_new_sub_path(cr);
    cairo_arc(cr, x + w - r, y + r, r, -M_PI / 2, 0);
    cairo_arc(cr, x + w - r, y + h - r, r, 0, M_PI / 2);
    cairo_arc(cr, x + r, y + h - r, r, M_PI / 2, M_PI);
    cairo_arc(cr, x + r, y + r, r, M_PI, 3 * M_PI / 2);
    cairo_close_path(cr);
}

static const cairo_font_options_t *cachedPreviewFontOptions() {
    static cairo_font_options_t *fo = []() {
        auto *o = cairo_font_options_create();
        cairo_font_options_set_antialias(o, CAIRO_ANTIALIAS_GRAY);
        cairo_font_options_set_hint_style(o, CAIRO_HINT_STYLE_SLIGHT);
        return o;
    }();
    return fo;
}

static const PangoFontDescription *cachedPreviewFontDesc(const char *fontDesc) {
    static std::unordered_map<std::string, PangoFontDescription *> cache;
    auto it = cache.find(fontDesc);
    if (it != cache.end()) return it->second;
    PangoFontDescription *fd = pango_font_description_from_string(fontDesc);
    cache.emplace(fontDesc, fd);
    return fd;
}

void drawEllipsizedText(cairo_t *cr, const char *text, double x, double y, double maxW,
                        const char *fontDesc, double r, double g, double b, double a,
                        bool center = false) {
    PangoLayout *layout = pango_cairo_create_layout(cr);
    pango_cairo_context_set_font_options(pango_layout_get_context(layout), cachedPreviewFontOptions());
    pango_layout_set_font_description(layout, cachedPreviewFontDesc(fontDesc));
    if (maxW > 0.0) {
        pango_layout_set_width(layout, static_cast<int>(maxW * PANGO_SCALE));
        pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_END);
    }
    pango_layout_set_text(layout, text, -1);

    int tw = 0, th = 0;
    pango_layout_get_pixel_size(layout, &tw, &th);
    double dx = center ? (x + (maxW - tw) * 0.5) : x;
    double dy = y - th * 0.5;

    cairo_set_source_rgba(cr, 0.0, 0.0, 0.0, 0.45 * a);
    cairo_move_to(cr, dx, dy + 1.0);
    pango_cairo_show_layout(cr, layout);

    cairo_set_source_rgba(cr, r, g, b, a);
    cairo_move_to(cr, dx, dy);
    pango_cairo_show_layout(cr, layout);

    g_object_unref(layout);
}

inline void readPixelRgba(const uint8_t *p, uint32_t spaFmt, uint8_t &r, uint8_t &g, uint8_t &b, uint8_t &a) {
    if (spaFmt == SPA_VIDEO_FORMAT_RGBA || spaFmt == SPA_VIDEO_FORMAT_RGBx) {
        r = p[0]; g = p[1]; b = p[2];
        a = (spaFmt == SPA_VIDEO_FORMAT_RGBx) ? 255 : p[3];
    } else {
        b = p[0]; g = p[1]; r = p[2];
        a = (spaFmt == SPA_VIDEO_FORMAT_BGRx) ? 255 : p[3];
    }
    if (a == 0 && (r | g | b) != 0) a = 255;
}

static const zwlr_layer_surface_v1_listener kPreviewLayerListener = {
    .configure = [](void *data, zwlr_layer_surface_v1 *, uint32_t serial, uint32_t w, uint32_t h) {
        static_cast<WindowPreviewPopup *>(data)->onLayerConfigure(serial, w, h);
    },
    .closed = [](void *data, zwlr_layer_surface_v1 *) {
        static_cast<WindowPreviewPopup *>(data)->closeImmediate();
    }
};

static const wl_callback_listener kPreviewFrameListener = {
    .done = [](void *data, wl_callback *, uint32_t) {
        static_cast<WindowPreviewPopup *>(data)->onFrameDone();
    }
};

} // namespace

WindowPreviewPopup::WindowPreviewPopup() {
    m_notifyFd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    for (int i = 0; i < kMaxLiveThumbs; ++i) {
        m_thumbSlots[i].owner = this;
    }
}

WindowPreviewPopup::~WindowPreviewPopup() {
    closeImmediate();
    if (m_notifyFd >= 0) {
        close(m_notifyFd);
        m_notifyFd = -1;
    }
}

void WindowPreviewPopup::consumeNotify() {
    if (m_notifyFd >= 0) {
        uint64_t val = 0;
        ssize_t r = read(m_notifyFd, &val, sizeof(val));
        (void)r;
    }
}

void WindowPreviewPopup::signalThumbNotify() {
    if (m_notifyFd >= 0) {
        uint64_t one = 1;
        ssize_t r = write(m_notifyFd, &one, sizeof(one));
        (void)r;
    }
}

void WindowPreviewPopup::computeGeometryAndPlace() {
    const bool horiz = (m_position == DockPosition::Bottom || m_position == DockPosition::Top);
    int n = std::max(1, static_cast<int>(m_cards.size()));

    if (horiz) {
        int maxAllowedW = std::max(kCardW + kPad * 2, m_screenW - 64);
        int fullW = kPad * 2 + n * kCardW + (n - 1) * kCardGap;
        m_cardAreaW = std::min(fullW, maxAllowedW);
        m_cardAreaH = kPad * 2 + kCardH + ((fullW > maxAllowedW) ? 8 : 0);
        m_width = m_cardAreaW + kJellyMargin * 2;
        m_height = m_cardAreaH + kSlideHeadroom + kJellyMargin;

        int left = std::clamp(m_anchorPrimary - m_width / 2, 4, std::max(4, m_screenW - m_width - 4));
        if (m_position == DockPosition::Bottom) {
            m_screenRect = RectI{left, m_screenH - m_height - m_edgeMargin, m_width, m_height};
            if (m_layerSurface) {
                zwlr_layer_surface_v1_set_anchor(
                    m_layerSurface, ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM | ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT);
                zwlr_layer_surface_v1_set_margin(m_layerSurface, 0, 0, m_edgeMargin, left);
            }
        } else {
            m_screenRect = RectI{left, m_edgeMargin, m_width, m_height};
            if (m_layerSurface) {
                zwlr_layer_surface_v1_set_anchor(
                    m_layerSurface, ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT);
                zwlr_layer_surface_v1_set_margin(m_layerSurface, m_edgeMargin, 0, 0, left);
            }
        }
    } else {
        int maxAllowedH = std::max(kCardH + kPad * 2, m_screenH - 64);
        int fullH = kPad * 2 + n * kCardH + (n - 1) * kCardGap;
        m_cardAreaW = kPad * 2 + kCardW + ((fullH > maxAllowedH) ? 8 : 0);
        m_cardAreaH = std::min(fullH, maxAllowedH);
        m_width = m_cardAreaW + kSlideHeadroom + kJellyMargin;
        m_height = m_cardAreaH + kJellyMargin * 2;

        int top = std::clamp(m_anchorPrimary - m_height / 2, 4, std::max(4, m_screenH - m_height - 4));
        if (m_position == DockPosition::Left) {
            m_screenRect = RectI{m_edgeMargin, top, m_width, m_height};
            if (m_layerSurface) {
                zwlr_layer_surface_v1_set_anchor(
                    m_layerSurface, ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT | ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP);
                zwlr_layer_surface_v1_set_margin(m_layerSurface, top, 0, 0, m_edgeMargin);
            }
        } else {
            m_screenRect = RectI{m_screenW - m_width - m_edgeMargin, top, m_width, m_height};
            if (m_layerSurface) {
                zwlr_layer_surface_v1_set_anchor(
                    m_layerSurface, ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT | ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP);
                zwlr_layer_surface_v1_set_margin(m_layerSurface, top, m_edgeMargin, 0, 0);
            }
        }
    }

    if (m_layerSurface) {
        zwlr_layer_surface_v1_set_size(m_layerSurface, m_width, m_height);
        wl_surface_commit(m_surface);
    }
    if (m_backdrop) {
        m_screenRect = m_backdrop->globalRect(m_screenRect);
        m_backdrop->setLauncherCaptureRect(m_screenRect, true);
    }
}

void WindowPreviewPopup::open(wl_display *display, wl_compositor *compositor, zwlr_layer_shell_v1 *layerShell, wl_output *output,
                              zkde_screencast_unstable_v1 *screencast, AppCatalog *catalog, BackdropCapture *backdrop,
                              const DockConfig *config, int screenW, int screenH, int edgeMarginPx, int refreshHz,
                              const std::string &appId, int anchorPrimaryPx,
                              const std::vector<PreviewWindowEntry> &windows,
                              ActivateWindowFn onActivate, CloseWindowFn onClose, OnClosedFn onClosed) {
    if (!display || !compositor || !layerShell || !catalog || windows.size() < 2) return;

    if (isOpen()) {
        m_closing = false;
        m_onActivate = std::move(onActivate);
        m_onClose = std::move(onClose);
        m_onClosed = std::move(onClosed);
        m_edgeMargin = std::max(12, edgeMarginPx);
        m_screenW = (screenW > 0) ? screenW : 2560;
        m_screenH = (screenH > 0) ? screenH : 1440;
        m_refreshHz = std::clamp(refreshHz, 60, 360);
        updateWindows(appId, anchorPrimaryPx, windows);
        return;
    }

    m_display = display;
    m_screencast = screencast;
    m_catalog = catalog;
    m_backdrop = backdrop;
    m_config = config;
    m_onActivate = std::move(onActivate);
    m_onClose = std::move(onClose);
    m_onClosed = std::move(onClosed);

    m_position = config ? config->position : DockPosition::Bottom;
    m_screenW = (screenW > 0) ? screenW : 2560;
    m_screenH = (screenH > 0) ? screenH : 1440;
    m_refreshHz = std::clamp(refreshHz, 60, 360);
    m_edgeMargin = std::max(12, edgeMarginPx);
    m_appId = appId;
    m_anchorPrimary = anchorPrimaryPx;

    m_cards.clear();
    m_cards.reserve(windows.size());
    for (const auto &w : windows) {
        CardState cs{};
        cs.info = w;
        m_cards.push_back(std::move(cs));
    }

    m_configured = false;
    m_closing = false;
    m_animating = false;
    m_uiDirty = true;
    m_openSpring.snap(0.0f);
    m_openSpring.vel = 1.4f; // lively initial pop impulse
    m_alpha = 0.0f;
    m_backdropGen = 0;
    m_scrollSpring.snap(0.0f);
    m_targetScrollPx = 0.0f;
    m_hoveredCard = -1;
    m_hoveredCloseCard = -1;
    m_lastTime = std::chrono::steady_clock::now();

    m_transform = {};
    m_surface = wl_compositor_create_surface(compositor);
    m_layerSurface = zwlr_layer_shell_v1_get_layer_surface(
        layerShell, m_surface, output, ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY, "liquid-preview");
    zwlr_layer_surface_v1_add_listener(m_layerSurface, &kPreviewLayerListener, this);
    zwlr_layer_surface_v1_set_keyboard_interactivity(
        m_layerSurface, ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_NONE);

    computeGeometryAndPlace();
    m_glass.init(m_display, m_surface, m_width, m_height);

    if (m_screencast && !m_pwLoop) {
        m_pwLoop = pw_thread_loop_new("liquid-preview-pw", nullptr);
        if (m_pwLoop && pw_thread_loop_start(m_pwLoop) < 0) {
            pw_thread_loop_destroy(m_pwLoop);
            m_pwLoop = nullptr;
        }
    }
    syncThumbnailStreams();
}

void WindowPreviewPopup::updateWindows(const std::string &appId, int anchorPrimaryPx,
                                       const std::vector<PreviewWindowEntry> &windows) {
    if (!isOpen()) return;
    if (windows.size() < 2) {
        requestClose();
        return;
    }

    const bool appSwitched = (appId != m_appId);
    if (!appSwitched && anchorPrimaryPx == m_anchorPrimary &&
        std::equal(windows.begin(), windows.end(), m_cards.begin(), m_cards.end(),
                   [](const auto &w, const auto &card) { return w == card.info; })) {
        scheduleRender();
        return;
    }
    m_appId = appId;
    m_anchorPrimary = anchorPrimaryPx;

    std::unordered_map<std::string, CardState> prevByUuid;
    for (const auto &c : m_cards) {
        prevByUuid[c.info.uuid] = c;
    }

    std::vector<CardState> next;
    next.reserve(windows.size());
    for (const auto &w : windows) {
        CardState cs{};
        cs.info = w;
        if (auto it = prevByUuid.find(w.uuid); it != prevByUuid.end()) {
            cs.hoverSpring = it->second.hoverSpring;
            cs.closeHoverSpring = it->second.closeHoverSpring;
            cs.thumbAlpha = it->second.thumbAlpha;
        }
        next.push_back(std::move(cs));
    }
    m_cards = std::move(next);

    if (appSwitched) {
        m_scrollSpring.snap(0.0f);
        m_targetScrollPx = 0.0f;
        m_hoveredCard = -1;
        m_hoveredCloseCard = -1;
        // Subtle elastic jelly kick when switching to another app's preview cards!
        m_openSpring.vel += 2.6f;
    }

    computeGeometryAndPlace();
    m_targetScrollPx = std::min(m_targetScrollPx, maxScrollOffset());
    if (m_scrollSpring.val > maxScrollOffset()) m_scrollSpring.snap(maxScrollOffset());
    syncThumbnailStreams();
    m_uiDirty = true;
    scheduleRender();
}

void WindowPreviewPopup::requestClose() {
    if (!isOpen() || m_closing) return;
    m_closing = true;
    m_hoveredCard = -1;
    m_hoveredCloseCard = -1;
    m_lastTime = std::chrono::steady_clock::now();
    m_needsRedraw = true;
    scheduleRender();
}

void WindowPreviewPopup::closeImmediate() {
    const bool wasOpen = (m_surface != nullptr);

    for (int i = 0; i < kMaxLiveThumbs; ++i) {
        stopThumbStream(m_thumbSlots[i]);
    }
    if (m_pwLoop) {
        pw_thread_loop_stop(m_pwLoop);
        pw_thread_loop_destroy(m_pwLoop);
        m_pwLoop = nullptr;
    }
    if (wasOpen && m_backdrop) {
        m_backdrop->setLauncherCaptureRect(RectI{}, false);
    }
    if (m_frameCallback) {
        wl_callback_destroy(m_frameCallback);
        m_frameCallback = nullptr;
    }
    m_glass.shutdown();
    if (m_uiSurface) {
        cairo_surface_destroy(m_uiSurface);
        m_uiSurface = nullptr;
        m_uiW = m_uiH = 0;
    }
    if (m_layerSurface) {
        zwlr_layer_surface_v1_destroy(m_layerSurface);
        m_layerSurface = nullptr;
    }
    if (m_surface) {
        wl_surface_destroy(m_surface);
        m_surface = nullptr;
    }
    m_cards.clear();
    m_appId.clear();
    m_configured = false;
    m_closing = false;
    m_animating = false;
    m_hoveredCard = -1;
    m_hoveredCloseCard = -1;
    m_screenRect = RectI{};

    if (wasOpen && m_onClosed) {
        auto cb = std::move(m_onClosed);
        m_onClosed = {};
        cb();
    }
}

void WindowPreviewPopup::syncThumbnailStreams() {
    if (!m_screencast || !m_pwLoop) return;

    std::vector<std::string> wanted;
    const bool horiz = m_position == DockPosition::Bottom || m_position == DockPosition::Top;
    const int extent = horiz ? kCardW : kCardH;
    const int view = horiz ? m_cardAreaW : m_cardAreaH;
    // Keep the hovered window live even on displays wider than six cards.
    if (m_hoveredCard >= 0 && m_hoveredCard < static_cast<int>(m_cards.size())) {
        const auto &info = m_cards[m_hoveredCard].info;
        if (!info.minimized && !info.uuid.empty()) wanted.push_back(info.uuid);
    }
    for (size_t i = 0; i < m_cards.size(); ++i) {
        if (static_cast<int>(wanted.size()) >= kMaxLiveThumbs) break;
        if (static_cast<int>(i) == m_hoveredCard) continue;
        float start = kPad + float(i) * (extent + kCardGap) - m_scrollSpring.val;
        if (start + extent <= 0 || start >= view) continue;
        const auto &c = m_cards[i];
        if (!c.info.uuid.empty() && !c.info.minimized) {
            wanted.push_back(c.info.uuid);
        }
    }

    for (int i = 0; i < kMaxLiveThumbs; ++i) {
        if (m_thumbSlots[i].uuid.empty()) continue;
        bool keep = std::find(wanted.begin(), wanted.end(), m_thumbSlots[i].uuid) != wanted.end();
        if (!keep) {
            stopThumbStream(m_thumbSlots[i]);
        }
    }

    for (const auto &uuid : wanted) {
        bool exists = false;
        for (int i = 0; i < kMaxLiveThumbs; ++i) {
            if (m_thumbSlots[i].uuid == uuid) {
                exists = true;
                break;
            }
        }
        if (exists) continue;
        for (int i = 0; i < kMaxLiveThumbs; ++i) {
            if (m_thumbSlots[i].uuid.empty()) {
                startThumbStream(m_thumbSlots[i], uuid);
                break;
            }
        }
    }
}

void WindowPreviewPopup::startThumbStream(ThumbSlot &slot, const std::string &uuid) {
    if (!m_screencast || uuid.empty()) return;
    slot.uuid = uuid;
    slot.lastProcess = {};
    slot.valid = false;
    slot.wlStream = zkde_screencast_unstable_v1_stream_window(
        m_screencast, uuid.c_str(), ZKDE_SCREENCAST_UNSTABLE_V1_POINTER_HIDDEN);

    static const zkde_screencast_stream_unstable_v1_listener kListener = {
        .closed = [](void *data, zkde_screencast_stream_unstable_v1 *) {
            auto *s = static_cast<ThumbSlot *>(data);
            std::lock_guard<std::mutex> lk(s->owner->m_thumbMutex);
            s->valid = false;
        },
        .created = [](void *data, zkde_screencast_stream_unstable_v1 *, uint32_t node) {
            auto *s = static_cast<ThumbSlot *>(data);
            s->owner->attachThumbPipeWire(*s, node);
        },
        .failed = [](void *data, zkde_screencast_stream_unstable_v1 *stream, const char *) {
            auto *s = static_cast<ThumbSlot *>(data);
            zkde_screencast_stream_unstable_v1_close(stream);
            s->wlStream = nullptr;
        }
    };
    zkde_screencast_stream_unstable_v1_add_listener(slot.wlStream, &kListener, &slot);
}

void WindowPreviewPopup::stopThumbStream(ThumbSlot &slot) {
    if (slot.pwStream && m_pwLoop) {
        pw_thread_loop_lock(m_pwLoop);
        pw_stream_destroy(slot.pwStream);
        slot.pwStream = nullptr;
        pw_thread_loop_unlock(m_pwLoop);
    }
    if (slot.wlStream) {
        zkde_screencast_stream_unstable_v1_close(slot.wlStream);
        slot.wlStream = nullptr;
    }
    slot.uuid.clear();
    slot.nodeId = 0;
    {
        std::lock_guard<std::mutex> lk(m_thumbMutex);
        slot.valid = false;
        slot.bgraPremul.clear();
        slot.thumbW = 0;
        slot.thumbH = 0;
        slot.frameW = 0;
        slot.frameH = 0;
    }
}

void WindowPreviewPopup::attachThumbPipeWire(ThumbSlot &slot, uint32_t nodeId) {
    if (!m_pwLoop || nodeId == 0) return;
    slot.nodeId = nodeId;

    pw_thread_loop_lock(m_pwLoop);
    if (slot.pwStream) {
        pw_stream_destroy(slot.pwStream);
        slot.pwStream = nullptr;
    }

    static const pw_stream_events kEvents = {
        .version = PW_VERSION_STREAM_EVENTS,
        .param_changed = [](void *data, uint32_t id, const spa_pod *param) {
            auto *s = static_cast<ThumbSlot *>(data);
            s->owner->onThumbParamChanged(*s, id, param);
        },
        .process = [](void *data) {
            auto *s = static_cast<ThumbSlot *>(data);
            s->owner->onThumbProcess(*s);
        },
    };

    pw_properties *props = pw_properties_new(
        PW_KEY_MEDIA_TYPE, "Video",
        PW_KEY_MEDIA_CATEGORY, "Capture",
        PW_KEY_MEDIA_ROLE, "Screen",
        nullptr);

    slot.pwStream = pw_stream_new_simple(
        pw_thread_loop_get_loop(m_pwLoop),
        "liquid-preview-thumb",
        props,
        &kEvents,
        &slot);

    if (slot.pwStream) {
        uint8_t podBuf[1024];
        spa_pod_builder b = SPA_POD_BUILDER_INIT(podBuf, sizeof(podBuf));
        spa_rectangle defSize = SPA_RECTANGLE(1280, 720);
        spa_rectangle minSize = SPA_RECTANGLE(1, 1);
        spa_rectangle maxSize = SPA_RECTANGLE(7680, 4320);
        spa_fraction defFps = SPA_FRACTION(18, 1);
        spa_fraction minFps = SPA_FRACTION(0, 1);
        spa_fraction maxFps = SPA_FRACTION(30, 1);

        const spa_pod *params[1];
        params[0] = static_cast<const spa_pod *>(spa_pod_builder_add_object(
            &b, SPA_TYPE_OBJECT_Format, SPA_PARAM_EnumFormat,
            SPA_FORMAT_mediaType, SPA_POD_Id(SPA_MEDIA_TYPE_video),
            SPA_FORMAT_mediaSubtype, SPA_POD_Id(SPA_MEDIA_SUBTYPE_raw),
            SPA_FORMAT_VIDEO_format, SPA_POD_CHOICE_ENUM_Id(
                5,
                SPA_VIDEO_FORMAT_BGRx,
                SPA_VIDEO_FORMAT_BGRx,
                SPA_VIDEO_FORMAT_BGRA,
                SPA_VIDEO_FORMAT_RGBx,
                SPA_VIDEO_FORMAT_RGBA),
            SPA_FORMAT_VIDEO_size, SPA_POD_CHOICE_RANGE_Rectangle(&defSize, &minSize, &maxSize),
            SPA_FORMAT_VIDEO_framerate, SPA_POD_CHOICE_RANGE_Fraction(&defFps, &minFps, &maxFps)));

        pw_stream_connect(
            slot.pwStream,
            PW_DIRECTION_INPUT,
            nodeId,
            static_cast<pw_stream_flags>(PW_STREAM_FLAG_AUTOCONNECT | PW_STREAM_FLAG_MAP_BUFFERS),
            params, 1);
    }

    pw_thread_loop_unlock(m_pwLoop);
}

void WindowPreviewPopup::onThumbParamChanged(ThumbSlot &slot, uint32_t id, const void *paramPtr) {
    const auto *param = static_cast<const spa_pod *>(paramPtr);
    if (!param || id != SPA_PARAM_Format) return;

    spa_video_info_raw info{};
    if (spa_format_video_raw_parse(param, &info) < 0) return;

    {
        std::lock_guard<std::mutex> lk(m_thumbMutex);
        slot.lastProcess = {};
        slot.videoFormat = info.format;
        slot.frameW = static_cast<int>(info.size.width);
        slot.frameH = static_cast<int>(info.size.height);
    }

    uint8_t podBuf[512];
    spa_pod_builder b = SPA_POD_BUILDER_INIT(podBuf, sizeof(podBuf));
    const spa_pod *params[1];
    params[0] = static_cast<const spa_pod *>(spa_pod_builder_add_object(
        &b, SPA_TYPE_OBJECT_ParamBuffers, SPA_PARAM_Buffers,
        SPA_PARAM_BUFFERS_buffers, SPA_POD_CHOICE_RANGE_Int(2, 1, 3),
        SPA_PARAM_BUFFERS_dataType, SPA_POD_CHOICE_FLAGS_Int(
            (1 << SPA_DATA_MemPtr) | (1 << SPA_DATA_MemFd))));
    pw_stream_update_params(slot.pwStream, params, 1);
}

void WindowPreviewPopup::onThumbProcess(ThumbSlot &slot) {
    pw_buffer *pwBuf = nullptr;
    while (pw_buffer *next = pw_stream_dequeue_buffer(slot.pwStream)) {
        if (pwBuf) pw_stream_queue_buffer(slot.pwStream, pwBuf);
        pwBuf = next;
    }
    if (!pwBuf) return;

    auto now = std::chrono::steady_clock::now();
    if ((now - slot.lastProcess) < std::chrono::milliseconds(55)) {
        pw_stream_queue_buffer(slot.pwStream, pwBuf);
        return;
    }

    spa_buffer *spaBuf = pwBuf->buffer;
    if (spaBuf && spaBuf->n_datas > 0 && spaBuf->datas[0].data && spaBuf->datas[0].chunk) {
        const auto &plane = spaBuf->datas[0];
        const auto &chunk = *plane.chunk;
        const int stride = chunk.stride;

        int fw = 0, fh = 0;
        uint32_t fmt = 0;
        {
            std::lock_guard<std::mutex> lk(m_thumbMutex);
            fw = slot.frameW;
            fh = slot.frameH;
            fmt = slot.videoFormat;
        }

        if (fw > 0 && fh > 0 && stride >= fw * 4 && chunk.offset <= plane.maxsize &&
            static_cast<size_t>(fh - 1) * stride + fw * 4 <= plane.maxsize - chunk.offset &&
            chunk.size > 0 && !(chunk.flags & SPA_CHUNK_FLAG_CORRUPTED)) {
            const auto *srcBase = static_cast<const uint8_t *>(plane.data) + chunk.offset;
            slot.lastProcess = now;
            // Preserve aspect ratio inside kThumbBoxW x kThumbBoxH
            double sx = double(kThumbBoxW) / double(fw);
            double sy = double(kThumbBoxH) / double(fh);
            double sc = std::min(sx, sy);
            int tw = std::clamp(static_cast<int>(std::round(fw * sc)), 1, kThumbBoxW);
            int th = std::clamp(static_cast<int>(std::round(fh * sc)), 1, kThumbBoxH);

            std::vector<uint8_t> tmp(static_cast<size_t>(tw) * th * 4);
            // 2x2 supersampled box filter for crisp, alias-free text in terminal previews
            for (int dy = 0; dy < th; ++dy) {
                int sy0 = std::clamp((dy * fh) / th, 0, fh - 1);
                int sy1 = std::clamp(((dy * 2 + 1) * fh) / (th * 2), 0, fh - 1);
                const uint8_t *row0 = srcBase + static_cast<size_t>(sy0) * stride;
                const uint8_t *row1 = srcBase + static_cast<size_t>(sy1) * stride;
                uint8_t *dst = tmp.data() + static_cast<size_t>(dy) * tw * 4;
                for (int dx = 0; dx < tw; ++dx) {
                    int sx0 = std::clamp((dx * fw) / tw, 0, fw - 1);
                    int sx1 = std::clamp(((dx * 2 + 1) * fw) / (tw * 2), 0, fw - 1);
                    uint8_t r0, g0, b0, a0, r1, g1, b1, a1, r2, g2, b2, a2, r3, g3, b3, a3;
                    readPixelRgba(row0 + sx0 * 4, fmt, r0, g0, b0, a0);
                    readPixelRgba(row0 + sx1 * 4, fmt, r1, g1, b1, a1);
                    readPixelRgba(row1 + sx0 * 4, fmt, r2, g2, b2, a2);
                    readPixelRgba(row1 + sx1 * 4, fmt, r3, g3, b3, a3);
                    uint32_t r = (uint32_t(r0) + r1 + r2 + r3) >> 2;
                    uint32_t g = (uint32_t(g0) + g1 + g2 + g3) >> 2;
                    uint32_t b = (uint32_t(b0) + b1 + b2 + b3) >> 2;
                    uint32_t a = (uint32_t(a0) + a1 + a2 + a3) >> 2;
                    // Cairo ARGB32 (little-endian BGRA premultiplied)
                    dst[dx * 4 + 0] = static_cast<uint8_t>((b * a) / 255u);
                    dst[dx * 4 + 1] = static_cast<uint8_t>((g * a) / 255u);
                    dst[dx * 4 + 2] = static_cast<uint8_t>((r * a) / 255u);
                    dst[dx * 4 + 3] = static_cast<uint8_t>(a);
                }
            }

            {
                std::lock_guard<std::mutex> lk(m_thumbMutex);
                slot.bgraPremul = std::move(tmp);
                slot.thumbW = tw;
                slot.thumbH = th;
                slot.valid = true;
            }
            signalThumbNotify();
        }
    }

    pw_stream_queue_buffer(slot.pwStream, pwBuf);
}

void WindowPreviewPopup::onLayerConfigure(uint32_t serial, uint32_t width, uint32_t height) {
    zwlr_layer_surface_v1_ack_configure(m_layerSurface, serial);
    if (width > 0) m_width = static_cast<int>(width);
    if (height > 0) m_height = static_cast<int>(height);
    m_glass.resize(m_width, m_height);
    m_configured = true;
    m_uiDirty = true;
    m_lastTime = std::chrono::steady_clock::now();
    render();
}

void WindowPreviewPopup::requestFrame(bool commit) {
    if (!m_surface || m_frameCallback) return;
    m_frameCallback = wl_surface_frame(m_surface);
    wl_callback_add_listener(m_frameCallback, &kPreviewFrameListener, this);
    if (commit) wl_surface_commit(m_surface);
}

void WindowPreviewPopup::scheduleRender() {
    if (!isOpen() || !m_configured) return;
    m_needsRedraw = true;
    if (!m_frameCallback) {
        render();
    }
}

void WindowPreviewPopup::onFrameDone() {
    if (m_frameCallback) {
        wl_callback_destroy(m_frameCallback);
        m_frameCallback = nullptr;
    }
    if (isOpen() && (m_needsRedraw || m_animating || m_closing)) {
        render();
    }
}

void WindowPreviewPopup::onBackdropUpdated() {
    scheduleRender();
}

void WindowPreviewPopup::onThumbUpdated() {
    m_uiDirty = true;
    scheduleRender();
}

void WindowPreviewPopup::hitTest(double x, double y, int &outCard, int &outCloseCard) const {
    outCard = -1;
    outCloseCard = -1;

    const bool horiz = (m_position == DockPosition::Bottom || m_position == DockPosition::Top);
    double cx = m_transform.localX(x);
    double cy = m_transform.localY(y);
    if (cx < 0.0 || cy < 0.0 || cx > m_cardAreaW || cy > m_cardAreaH) return;

    for (size_t i = 0; i < m_cards.size(); ++i) {
        double rx = horiz ? (kPad + double(i) * (kCardW + kCardGap) - double(m_scrollSpring.val)) : kPad;
        double ry = horiz ? kPad : (kPad + double(i) * (kCardH + kCardGap) - double(m_scrollSpring.val));
        if (cx >= rx && cx <= rx + kCardW && cy >= ry && cy <= ry + kCardH) {
            outCard = static_cast<int>(i);
            double bx = rx + kCardW - 24.0;
            double by = ry + 5.0;
            if (cx >= bx && cx <= bx + 20.0 && cy >= by && cy <= by + 20.0) {
                outCloseCard = static_cast<int>(i);
            }
            return;
        }
    }
}

void WindowPreviewPopup::onPointerMotion(double x, double y) {
    m_mouseX = x;
    m_mouseY = y;
    int prevC = m_hoveredCard;
    int prevX = m_hoveredCloseCard;
    hitTest(x, y, m_hoveredCard, m_hoveredCloseCard);
    if (prevC != m_hoveredCard && m_cards.size() > kMaxLiveThumbs) syncThumbnailStreams();
    if (prevC != m_hoveredCard || prevX != m_hoveredCloseCard) {
        m_uiDirty = true;
        scheduleRender();
    }
}

void WindowPreviewPopup::onPointerLeave() {
    m_mouseX = -1000.0;
    m_mouseY = -1000.0;
    if (m_hoveredCard != -1 || m_hoveredCloseCard != -1) {
        m_hoveredCard = -1;
        m_hoveredCloseCard = -1;
        m_uiDirty = true;
        scheduleRender();
    }
}

float WindowPreviewPopup::maxScrollOffset() const {
    const bool horiz = (m_position == DockPosition::Bottom || m_position == DockPosition::Top);
    int n = static_cast<int>(m_cards.size());
    float contentSpan = horiz
        ? float(kPad * 2 + n * kCardW + std::max(0, n - 1) * kCardGap)
        : float(kPad * 2 + n * kCardH + std::max(0, n - 1) * kCardGap);
    float viewSpan = horiz ? float(m_cardAreaW) : float(m_cardAreaH);
    return std::max(0.0f, contentSpan - viewSpan);
}

void WindowPreviewPopup::onPointerAxis(double delta) {
    float maxScroll = maxScrollOffset();
    if (maxScroll <= 1.0f) return;

    float step = static_cast<float>(delta) * 5.0f;
    float next = std::clamp(m_targetScrollPx + step, 0.0f, maxScroll);
    if (std::abs(next - m_targetScrollPx) > 0.25f) {
        m_targetScrollPx = next;
        m_uiDirty = true;
        scheduleRender();
    }
}

void WindowPreviewPopup::onPointerButton(uint32_t button, uint32_t state) {
    if (state != WL_POINTER_BUTTON_STATE_PRESSED || m_closing) return;

    int cardIdx = -1, closeIdx = -1;
    hitTest(m_mouseX, m_mouseY, cardIdx, closeIdx);
    if (cardIdx < 0 || cardIdx >= static_cast<int>(m_cards.size())) return;

    std::string uuid = m_cards[cardIdx].info.uuid;
    if ((button == BTN_LEFT && closeIdx == cardIdx) || button == BTN_MIDDLE) {
        if (m_onClose) m_onClose(uuid);
        return;
    }

    if (button == BTN_LEFT) {
        if (m_onActivate) m_onActivate(uuid);
        requestClose();
    }
}

void WindowPreviewPopup::renderUiToCairo(double cornerRadius, bool drawFallback) {
    // Render crisp 1:1 card area at full opacity; Vulkan GPU scales/positions/fades at 240Hz!
    if (!m_uiSurface || m_uiW != m_cardAreaW || m_uiH != m_cardAreaH) {
        if (m_uiSurface) cairo_surface_destroy(m_uiSurface);
        m_uiSurface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, m_cardAreaW, m_cardAreaH);
        m_uiW = m_cardAreaW;
        m_uiH = m_cardAreaH;
    }

    cairo_t *cr = cairo_create(m_uiSurface);
    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    cairo_set_source_rgba(cr, 0, 0, 0, 0);
    cairo_paint(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_OVER);

    constexpr double alpha = 1.0;
    {
        drawRoundedRect(cr, 0.5, 0.5, m_cardAreaW - 1.0, m_cardAreaH - 1.0, cornerRadius);
        if (drawFallback) {
            double tr = m_config ? m_config->tint_r : 0.92;
            double tg = m_config ? m_config->tint_g : 0.95;
            double tb = m_config ? m_config->tint_b : 1.00;
            double ta = m_config ? m_config->tint_a : 0.12;
            cairo_set_source_rgba(cr, tr * 0.18, tg * 0.19, tb * 0.22, (0.58 + ta * 0.35) * alpha);
            cairo_fill_preserve(cr);
        }
        cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.14 * alpha);
        cairo_set_line_width(cr, 1.0);
        cairo_stroke(cr);

        const bool horiz = (m_position == DockPosition::Bottom || m_position == DockPosition::Top);

        cairo_save(cr);
        drawRoundedRect(cr, 4.0, 4.0, m_cardAreaW - 8.0, m_cardAreaH - 8.0, std::max(6.0, cornerRadius - 4.0));
        cairo_clip(cr);

        for (size_t i = 0; i < m_cards.size(); ++i) {
            const auto &card = m_cards[i];
            double rx = horiz ? (kPad + double(i) * (kCardW + kCardGap) - double(m_scrollSpring.val)) : kPad;
            double ry = horiz ? kPad : (kPad + double(i) * (kCardH + kCardGap) - double(m_scrollSpring.val));

            if (horiz && (rx + kCardW < -10.0 || rx > m_cardAreaW + 10.0)) continue;
            if (!horiz && (ry + kCardH < -10.0 || ry > m_cardAreaH + 10.0)) continue;

            double hovRaw = double(card.hoverSpring.val);
            double hov = std::clamp(hovRaw, 0.0, 1.25);
            double closeHov = std::clamp(double(card.closeHoverSpring.val), 0.0, 1.25);
            double cardScale = 1.0 + 0.028 * hovRaw;
            double cardLift = -3.5 * hovRaw;
            JellyScale cardJelly = computeSignedJellyScale(card.hoverSpring.vel, 0.014f, 0.042f);

            // Compute jelly-scaled card rect explicitly (keeps 1:1 CTM for Pango so FreeType glyph cache stays 100% warm!)
            double cw = kCardW * cardScale * cardJelly.perp;
            double ch = kCardH * cardScale * cardJelly.along;
            double cx = rx + (kCardW - cw) * 0.5;
            double cy = ry + (kCardH - ch) * 0.5 + cardLift;

            // Card glass tile background
            drawRoundedRect(cr, cx, cy, cw, ch, 12.0);
            double bgAlpha = 0.06 + 0.095 * std::clamp(hov, 0.0, 1.0) + (card.info.active ? 0.05 : 0.0);
            cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, bgAlpha * alpha);
            cairo_fill_preserve(cr);

            double borderAlpha = card.info.active ? (0.36 + 0.18 * std::clamp(hov, 0.0, 1.0)) : (0.10 + 0.22 * std::clamp(hov, 0.0, 1.0));
            cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, borderAlpha * alpha);
            cairo_set_line_width(cr, card.info.active ? 1.2 : 1.0);
            cairo_stroke(cr);

            double headMidY = cy + kHeaderH * 0.5;
            if (m_catalog) {
                cairo_surface_t *ic = m_catalog->getIconSurface(card.info.iconName, card.info.title);
                if (ic) {
                    int iw = cairo_image_surface_get_width(ic);
                    int ih = cairo_image_surface_get_height(ic);
                    if (iw > 0 && ih > 0) {
                        double isz = 16.0;
                        cairo_save(cr);
                        cairo_translate(cr, cx + 9.0, headMidY - isz * 0.5);
                        cairo_scale(cr, isz / double(iw), isz / double(ih));
                        cairo_set_source_surface(cr, ic, 0, 0);
                        cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_BEST);
                        cairo_paint_with_alpha(cr, (card.info.minimized ? 0.65 : 0.96) * alpha);
                        cairo_restore(cr);
                    }
                }
            }

            if (card.info.active) {
                cairo_arc(cr, cx + 31.0, headMidY, 2.4, 0, 2 * M_PI);
                cairo_set_source_rgba(cr, 0.56, 0.88, 1.0, 0.95 * alpha);
                cairo_fill(cr);
            }

            double titleX = card.info.active ? (cx + 38.0) : (cx + 30.0);
            double titleMaxW = (cx + cw - 28.0) - titleX;
            const std::string &title = card.info.title.empty() ? "Окно" : card.info.title;
            drawEllipsizedText(cr, title.c_str(), titleX, headMidY, std::max(40.0, titleMaxW),
                               card.info.active ? "Adwaita Sans Medium 9.0" : "Adwaita Sans 9.0",
                               0.96, 0.97, 0.99, (card.info.minimized ? 0.70 : 0.94) * alpha);

            double bx = cx + cw - 14.0;
            double by = headMidY;
            double hovC = std::clamp(hov, 0.0, 1.0);
            double closeC = std::clamp(closeHov, 0.0, 1.0);
            double btnVis = std::max(0.32, hovC);
            double btnR = 8.5 * (1.0 + 0.14 * closeHov);
            if (closeC > 0.02) {
                cairo_arc(cr, bx, by, btnR, 0, 2 * M_PI);
                cairo_set_source_rgba(cr, 0.92, 0.30, 0.32, 0.76 * closeC * alpha);
                cairo_fill(cr);
            } else if (hovC > 0.02) {
                cairo_arc(cr, bx, by, btnR, 0, 2 * M_PI);
                cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.12 * hovC * alpha);
                cairo_fill(cr);
            }
            cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, (0.55 + 0.43 * std::max(btnVis, closeC)) * btnVis * alpha);
            cairo_set_line_width(cr, 1.35);
            cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
            cairo_move_to(cr, bx - 3.2, by - 3.2);
            cairo_line_to(cr, bx + 3.2, by + 3.2);
            cairo_move_to(cr, bx + 3.2, by - 3.2);
            cairo_line_to(cr, bx - 3.2, by + 3.2);
            cairo_stroke(cr);

            double tx = cx + kThumbPadX;
            double ty = cy + kHeaderH;
            double tw = std::max(20.0, cw - kThumbPadX * 2.0);
            double th = std::max(20.0, ch - kHeaderH - kThumbPadBot);

            cairo_save(cr);
            drawRoundedRect(cr, tx, ty, tw, th, 8.0);
            cairo_set_source_rgba(cr, 0.06, 0.07, 0.09, 0.48 * alpha);
            cairo_fill_preserve(cr);
            cairo_clip(cr);

            bool drewThumb = false;
            {
                std::lock_guard<std::mutex> lk(m_thumbMutex);
                for (int s = 0; s < kMaxLiveThumbs; ++s) {
                    const auto &slot = m_thumbSlots[s];
                    if (slot.valid && slot.uuid == card.info.uuid &&
                        slot.thumbW > 0 && slot.thumbH > 0 && !slot.bgraPremul.empty()) {
                        cairo_surface_t *tsurf = cairo_image_surface_create_for_data(
                            const_cast<unsigned char *>(slot.bgraPremul.data()),
                            CAIRO_FORMAT_ARGB32, slot.thumbW, slot.thumbH, slot.thumbW * 4);
                        if (tsurf && cairo_surface_status(tsurf) == CAIRO_STATUS_SUCCESS) {
                            double scX = tw / double(kThumbBoxW);
                            double scY = th / double(kThumbBoxH);
                            double drawW = double(slot.thumbW) * scX;
                            double drawH = double(slot.thumbH) * scY;
                            double ox = tx + (tw - drawW) * 0.5;
                            double oy = ty + (th - drawH) * 0.5;
                            cairo_save(cr);
                            cairo_translate(cr, ox, oy);
                            cairo_scale(cr, scX, scY);
                            cairo_set_source_surface(cr, tsurf, 0.0, 0.0);
                            cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_BILINEAR);
                            cairo_paint_with_alpha(cr, std::clamp(double(card.thumbAlpha), 0.0, 1.0) * alpha);
                            cairo_restore(cr);
                            drewThumb = (card.thumbAlpha > 0.92f);
                        }
                        if (tsurf) cairo_surface_destroy(tsurf);
                        break;
                    }
                }
            }

            if (!drewThumb) {
                double phAlpha = (1.0 - double(card.thumbAlpha)) * alpha;
                if (phAlpha > 0.01) {
                    if (m_catalog) {
                        cairo_surface_t *ic = m_catalog->getIconSurface(card.info.iconName, card.info.title);
                        if (ic) {
                            int iw = cairo_image_surface_get_width(ic);
                            int ih = cairo_image_surface_get_height(ic);
                            if (iw > 0 && ih > 0) {
                                double isz = 42.0;
                                double cyOff = card.info.minimized ? -10.0 : 0.0;
                                cairo_save(cr);
                                cairo_translate(cr, tx + (tw - isz) * 0.5, ty + (th - isz) * 0.5 + cyOff);
                                cairo_scale(cr, isz / double(iw), isz / double(ih));
                                cairo_set_source_surface(cr, ic, 0, 0);
                                cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_BEST);
                                cairo_paint_with_alpha(cr, 0.82 * phAlpha);
                                cairo_restore(cr);
                            }
                        }
                    }
                    if (card.info.minimized) {
                        double pw = 74.0, ph = 20.0;
                        double px = tx + (tw - pw) * 0.5;
                        double py = ty + th - 30.0;
                        drawRoundedRect(cr, px, py, pw, ph, 10.0);
                        cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.12 * phAlpha);
                        cairo_fill(cr);
                        drawEllipsizedText(cr, "Свёрнуто", px, py + ph * 0.5, pw,
                                           "Adwaita Sans 8.5", 0.90, 0.92, 0.96, 0.88 * phAlpha, true);
                    }
                }
            }
            cairo_restore(cr);

            drawRoundedRect(cr, tx + 0.5, ty + 0.5, tw - 1.0, th - 1.0, 8.0);
            cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, (0.10 + 0.16 * hovC) * alpha);
            cairo_set_line_width(cr, 1.0);
            cairo_stroke(cr);
        }

        cairo_restore(cr);

        float viewSpan = horiz ? float(m_cardAreaW) : float(m_cardAreaH);
        float maxScroll = maxScrollOffset();
        float contentSpan = viewSpan + maxScroll;
        if (maxScroll > 1.0f) {
            double track = double(viewSpan) - 28.0;
            double thumb = std::max(32.0, track * (double(viewSpan) / double(contentSpan)));
            double frac = std::clamp(double(m_scrollSpring.val) / double(maxScroll), 0.0, 1.0);
            if (horiz) {
                drawRoundedRect(cr, 14.0 + frac * (track - thumb), m_cardAreaH - 6.0, thumb, 3.0, 1.5);
            } else {
                drawRoundedRect(cr, m_cardAreaW - 6.0, 14.0 + frac * (track - thumb), 3.0, thumb, 1.5);
            }
            cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.28 * alpha);
            cairo_fill(cr);
        }
    }

    cairo_destroy(cr);
    cairo_surface_flush(m_uiSurface);
    m_glass.uploadUiBgraPremul(cairo_image_surface_get_data(m_uiSurface), m_uiW, m_uiH);
}

void WindowPreviewPopup::render() {
    if (!m_surface || !m_configured || !m_glass.isReady()) return;

    auto now = std::chrono::steady_clock::now();
    float rawDt = std::chrono::duration<float>(now - m_lastTime).count();
    float dt = safeAnimDt(rawDt, m_animating, m_refreshHz);
    m_lastTime = now;

    bool containerMoving = false;
    bool contentMoving = false;
    if (m_closing) {
        m_openSpring.step(0.0f, 0.24f, 0.92f, dt, 0.005f, 0.02f, containerMoving);
        m_alpha = expApproach(m_alpha, 0.0f, 22.0f, dt, 0.008f, containerMoving);
        if (m_alpha <= 0.008f && m_openSpring.val <= 0.04f) {
            m_animating = false;
            closeImmediate();
            return;
        }
        containerMoving = true;
    } else {
        // Underdamped iOS 26/27 Liquid Glass spring pop-in!
        m_openSpring.step(1.0f, 0.38f, 0.56f, dt, 0.002f, 0.015f, containerMoving);
        m_alpha = expApproach(m_alpha, 1.0f, 20.0f, dt, 0.006f, containerMoving);
    }

    const float priorScroll = m_scrollSpring.val;
    m_scrollSpring.step(m_targetScrollPx, 0.28f, 0.85f, dt, 0.35f, 1.5f, contentMoving);
    hitTest(m_mouseX, m_mouseY, m_hoveredCard, m_hoveredCloseCard);
    if (priorScroll != m_scrollSpring.val && !m_closing) syncThumbnailStreams();

    for (size_t i = 0; i < m_cards.size(); ++i) {
        float tgtHov = (static_cast<int>(i) == m_hoveredCard) ? 1.0f : 0.0f;
        float tgtClose = (static_cast<int>(i) == m_hoveredCloseCard) ? 1.0f : 0.0f;
        m_cards[i].hoverSpring.step(tgtHov, 0.26f, 0.54f, dt, 0.003f, 0.02f, contentMoving);
        m_cards[i].closeHoverSpring.step(tgtClose, 0.22f, 0.54f, dt, 0.003f, 0.02f, contentMoving);

        bool hasThumb = false;
        {
            std::lock_guard<std::mutex> lk(m_thumbMutex);
            for (int s = 0; s < kMaxLiveThumbs; ++s) {
                if (m_thumbSlots[s].valid && m_thumbSlots[s].uuid == m_cards[i].info.uuid) {
                    hasThumb = true;
                    break;
                }
            }
        }
        float tgtThumb = hasThumb ? 1.0f : 0.0f;
        m_cards[i].thumbAlpha = expApproach(m_cards[i].thumbAlpha, tgtThumb, 16.0f, dt, 0.01f, contentMoving);
    }

    bool animating = containerMoving || contentMoving;
    m_animating = animating;
    if (contentMoving) m_uiDirty = true;

    if (m_backdrop) {
        int bw = 0, bh = 0;
        if (m_backdrop->copyLauncherFrame(m_backdropCopy, bw, bh, m_backdropGen)) {
            m_glass.uploadBackdropRgba(m_backdropCopy.data(), bw, bh);
        }
    }

    // Volume-preserving Liquid Glass jelly squash-and-stretch driven by spring velocity!
    const bool horiz = (m_position == DockPosition::Bottom || m_position == DockPosition::Top);
    float s = m_openSpring.val; // smoothly overshoots ~1.10 then settles to 1.0!
    float baseScale = std::clamp(0.84f + 0.16f * s, 0.72f, 1.10f);
    JellyScale jelly = computeSignedJellyScale(m_openSpring.vel, 0.018f, 0.065f);
    float scaleX = baseScale * (horiz ? jelly.perp : jelly.along);
    float scaleY = baseScale * (horiz ? jelly.along : jelly.perp);

    float pillW = float(m_cardAreaW) * scaleX;
    float pillH = float(m_cardAreaH) * scaleY;
    float slideDist = (1.0f - s) * 18.0f;

    float baseX = horiz ? float(kJellyMargin) : ((m_position == DockPosition::Right) ? float(kSlideHeadroom) : float(kJellyMargin));
    float baseY = horiz ? ((m_position == DockPosition::Top) ? float(kSlideHeadroom) : float(kJellyMargin)) : float(kJellyMargin);
    float pillX = baseX + (float(m_cardAreaW) - pillW) * 0.5f;
    float pillY = baseY + (float(m_cardAreaH) - pillH) * 0.5f;
    switch (m_position) {
        case DockPosition::Bottom: pillY += slideDist; break;
        case DockPosition::Top:    pillY -= slideDist; break;
        case DockPosition::Left:   pillX -= slideDist; break;
        case DockPosition::Right:  pillX += slideDist; break;
    }

    double alpha = std::clamp(double(m_alpha), 0.0, 1.0);

    GlassStateSnapshot optics{};
    if (m_config) {
        optics.corner_radius = std::min(m_config->corner_radius, 22.0f);
        optics.bevel_width = m_config->bevel_width;
        optics.refraction_strength = m_config->refraction_strength;
        optics.blur_radius = m_config->blur_radius;
        optics.frost = m_config->frost;
        optics.dispersion = m_config->dispersion;
        optics.tint_r = m_config->tint_r;
        optics.tint_g = m_config->tint_g;
        optics.tint_b = m_config->tint_b;
        optics.tint_a = m_config->tint_a;
        optics.rim_intensity = m_config->rim_intensity;
        optics.enabled = m_config->glass_enabled ? 1u : 0u;
    } else {
        optics.corner_radius = 18.0f;
        optics.bevel_width = 14.0f;
        optics.refraction_strength = 0.85f;
        optics.blur_radius = 10.0f;
        optics.frost = 0.45f;
        optics.dispersion = 0.55f;
        optics.tint_r = 0.92f;
        optics.tint_g = 0.95f;
        optics.tint_b = 1.00f;
        optics.tint_a = 0.14f;
        optics.rim_intensity = 1.0f;
        optics.enabled = 1;
    }
    optics.opacity = float(alpha);

    bool useGlass = (optics.enabled != 0) && m_glass.hasBackdrop();
    bool needFallback = !useGlass;
    if (m_uiDirty || !m_uiSurface || m_uiW != m_cardAreaW || m_uiH != m_cardAreaH || needFallback != m_lastUiFallback) {
        renderUiToCairo(optics.corner_radius, needFallback);
        m_uiDirty = false;
        m_lastUiFallback = needFallback;
    }

    // Arm wl_surface_frame BEFORE vkQueuePresentKHR so the callback attaches directly to this frame's commit!
    if (animating) {
        requestFrame(false);
    }

    GlassPillDraw card{pillX, pillY, pillW, pillH, optics.corner_radius, float(alpha)};
    m_transform = {pillX, pillY, scaleX, scaleY};
    GlassUiDraw uiDraw{pillX, pillY, pillW, pillH, float(alpha)};
    if (!m_glass.renderFrame(optics, &card, 1, useGlass, &uiDraw)) closeImmediate();
    m_needsRedraw = false;
}

} // namespace liquiddock
