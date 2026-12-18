#include "launcher_ui.h"
#include "dock_anim.h"

#include <fcntl.h>
#include <linux/input-event-codes.h>
#include <pango/pangocairo.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <unordered_map>

namespace liquiddock {

namespace {

constexpr double kPadX = 16.0;
constexpr double kSearchH = 52.0;
constexpr double kRowH = 44.0;
constexpr int kVisibleRows = 8;
constexpr double kListTop = kSearchH + 6.0;
constexpr double kListViewH = kVisibleRows * kRowH;
constexpr double kPowerDividerY = kListTop + kListViewH + 4.0; // 414.0
constexpr double kPowerBtnY = kPowerDividerY + 8.0;            // 422.0
constexpr double kPowerBtnH = 32.0;
constexpr int kJellyMargin = 16;
constexpr int kSlideHeadroom = 30;

struct PowerBtnRect {
    double x, y, w, h;
    const char *label;
};

static void getPowerButtonRects(int cardW, PowerBtnRect out[3]) {
    const double pad = 12.0;
    const double gap = 8.0;
    const double usable = std::max(240.0, double(cardW) - pad * 2.0 - gap * 2.0);
    double w0 = std::round(usable * 0.232); // Сон (~102px)
    double w1 = std::round(usable * 0.336); // Перезагрузка (~148px)
    double w2 = usable - w0 - w1;           // Завершение работы (~190px)
    out[0] = {pad, kPowerBtnY, w0, kPowerBtnH, "Сон"};
    out[1] = {pad + w0 + gap, kPowerBtnY, w1, kPowerBtnH, "Перезагрузка"};
    out[2] = {pad + w0 + gap + w1 + gap, kPowerBtnY, w2, kPowerBtnH, "Завершение работы"};
}

static void drawPowerIcon(cairo_t *cr, int type, double cx, double cy, double r,
                          double red, double grn, double blu, double alpha) {
    cairo_save(cr);
    cairo_set_source_rgba(cr, red, grn, blu, alpha);
    cairo_set_line_width(cr, 1.5);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);

    if (type == 0) {
        // Crescent moon (Sleep)
        cairo_arc(cr, cx + 0.5, cy, r, 0.35 * M_PI, 1.78 * M_PI);
        cairo_arc_negative(cr, cx + r * 0.48, cy - r * 0.28, r * 0.78, 1.68 * M_PI, 0.45 * M_PI);
        cairo_close_path(cr);
        cairo_stroke(cr);
    } else if (type == 1) {
        // Circular arrow (Reboot)
        cairo_arc(cr, cx, cy, r, -0.25 * M_PI, 1.45 * M_PI);
        cairo_stroke(cr);
        double ax = cx + std::cos(-0.25 * M_PI) * r;
        double ay = cy + std::sin(-0.25 * M_PI) * r;
        cairo_move_to(cr, ax - 3.6, ay - 0.6);
        cairo_line_to(cr, ax + 0.4, ay + 0.4);
        cairo_line_to(cr, ax - 0.4, ay - 3.6);
        cairo_stroke(cr);
    } else {
        // Power symbol (Shutdown)
        cairo_arc(cr, cx, cy + 0.6, r, -0.26 * M_PI, 1.26 * M_PI);
        cairo_stroke(cr);
        cairo_move_to(cr, cx, cy - r - 0.8);
        cairo_line_to(cr, cx, cy + 0.2);
        cairo_stroke(cr);
    }
    cairo_restore(cr);
}

static const cairo_font_options_t *cachedGrayFontOptions() {
    static cairo_font_options_t *fo = []() {
        auto *o = cairo_font_options_create();
        cairo_font_options_set_antialias(o, CAIRO_ANTIALIAS_GRAY);
        cairo_font_options_set_hint_style(o, CAIRO_HINT_STYLE_SLIGHT);
        return o;
    }();
    return fo;
}

static const PangoFontDescription *cachedFontDesc(const char *fontDesc) {
    static std::unordered_map<std::string, PangoFontDescription *> cache;
    auto it = cache.find(fontDesc);
    if (it != cache.end()) return it->second;
    PangoFontDescription *fd = pango_font_description_from_string(fontDesc);
    cache.emplace(fontDesc, fd);
    return fd;
}

static void measureGrayText(cairo_t *cr, const char *text, const char *fontDesc, int &w, int &h) {
    PangoLayout *layout = pango_cairo_create_layout(cr);
    pango_layout_set_font_description(layout, cachedFontDesc(fontDesc));
    pango_layout_set_text(layout, text, -1);
    pango_layout_get_pixel_size(layout, &w, &h);
    g_object_unref(layout);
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

void drawGrayText(cairo_t *cr, const char *text, double x, double y, double maxW,
                  const char *fontDesc, double r, double g, double b, double a,
                  bool alignRight = false) {
    PangoLayout *layout = pango_cairo_create_layout(cr);
    pango_cairo_context_set_font_options(pango_layout_get_context(layout), cachedGrayFontOptions());
    pango_layout_set_font_description(layout, cachedFontDesc(fontDesc));
    if (maxW > 0.0) {
        pango_layout_set_width(layout, static_cast<int>(maxW * PANGO_SCALE));
        pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_END);
    }
    pango_layout_set_text(layout, text, -1);

    int tw = 0, th = 0;
    pango_layout_get_pixel_size(layout, &tw, &th);
    double dx = (alignRight && maxW > 0.0) ? (x + maxW - tw) : x;
    cairo_set_source_rgba(cr, 0.0, 0.0, 0.0, 0.42 * a);
    cairo_move_to(cr, dx, y - th * 0.5 + 1.0);
    pango_cairo_show_layout(cr, layout);
    cairo_set_source_rgba(cr, r, g, b, a);
    cairo_move_to(cr, dx, y - th * 0.5);
    pango_cairo_show_layout(cr, layout);

    g_object_unref(layout);
}

static const zwlr_layer_surface_v1_listener kLauncherLayerListener = {
    .configure = [](void *data, zwlr_layer_surface_v1 *, uint32_t serial, uint32_t w, uint32_t h) {
        static_cast<AppLauncher *>(data)->onLayerConfigure(serial, w, h);
    },
    .closed = [](void *data, zwlr_layer_surface_v1 *) {
        static_cast<AppLauncher *>(data)->closeImmediate();
    }
};

static const wl_callback_listener kLauncherFrameListener = {
    .done = [](void *data, wl_callback *, uint32_t) {
        static_cast<AppLauncher *>(data)->onFrameDone();
    }
};

} // namespace

AppLauncher::~AppLauncher() {
    closeImmediate();
}

RectI AppLauncher::computeScreenRect() const {
    switch (m_position) {
        case DockPosition::Bottom:
            return RectI{(m_screenW - m_width) / 2, m_screenH - m_height - m_edgeMargin, m_width, m_height};
        case DockPosition::Top:
            return RectI{(m_screenW - m_width) / 2, m_edgeMargin, m_width, m_height};
        case DockPosition::Left:
            return RectI{m_edgeMargin, (m_screenH - m_height) / 2, m_width, m_height};
        case DockPosition::Right:
            return RectI{m_screenW - m_width - m_edgeMargin, (m_screenH - m_height) / 2, m_width, m_height};
    }
    return RectI{(m_screenW - m_width) / 2, m_screenH - m_height - m_edgeMargin, m_width, m_height};
}

void AppLauncher::toggle(wl_display *display, wl_compositor *compositor, zwlr_layer_shell_v1 *layerShell, wl_output *output,
                         AppCatalog *catalog, BackdropCapture *backdrop, const DockConfig *config,
                         int screenW, int screenH, int edgeMarginPx, int refreshHz,
                         IsPinnedFn isPinned, TogglePinFn togglePin, OnClosedFn onClosed) {
    if (isOpen()) {
        if (m_closing) {
            // Smoothly reverse mid-close back to open with zero flicker or swapchain recreation
            m_closing = false;
            m_lastTime = std::chrono::steady_clock::now();
            m_needsRedraw = true;
            scheduleRender();
        } else {
            requestClose();
        }
    } else {
        open(display, compositor, layerShell, output, catalog, backdrop, config, screenW, screenH, edgeMarginPx, refreshHz,
             std::move(isPinned), std::move(togglePin), std::move(onClosed));
    }
}

void AppLauncher::open(wl_display *display, wl_compositor *compositor, zwlr_layer_shell_v1 *layerShell, wl_output *output,
                       AppCatalog *catalog, BackdropCapture *backdrop, const DockConfig *config,
                       int screenW, int screenH, int edgeMarginPx, int refreshHz,
                       IsPinnedFn isPinned, TogglePinFn togglePin, OnClosedFn onClosed) {
    if (isOpen() || !display || !compositor || !layerShell || !catalog) return;

    m_display = display;
    m_catalog = catalog;
    m_backdrop = backdrop;
    m_config = config;
    m_isPinned = std::move(isPinned);
    m_togglePin = std::move(togglePin);
    m_onClosed = std::move(onClosed);
    m_position = config ? config->position : DockPosition::Bottom;
    m_screenW = (screenW > 0) ? screenW : 2560;
    m_screenH = (screenH > 0) ? screenH : 1440;
    m_refreshHz = std::clamp(refreshHz, 60, 360);
    m_edgeMargin = std::max(16, edgeMarginPx);

    m_cardW = 480;
    m_cardH = 462;
    if (m_position == DockPosition::Left || m_position == DockPosition::Right) {
        m_width = m_cardW + kSlideHeadroom + kJellyMargin;
        m_height = m_cardH + kJellyMargin * 2;
    } else {
        m_width = m_cardW + kJellyMargin * 2;
        m_height = m_cardH + kSlideHeadroom + kJellyMargin;
    }

    m_configured = false;
    m_closing = false;
    m_animating = false;
    m_uiDirty = true;
    m_openSpring.snap(0.0f);
    m_openSpring.vel = 1.6f;
    m_alpha = 0.0f;
    m_backdropGen = 0;
    m_query.clear();
    m_selected = m_results.empty() ? -1 : 0;
    m_scrollSpring.snap(0.0f);
    m_targetScrollPx = 0.0f;
    m_hovered = -1;
    m_powerHover = -1;
    m_ctxOpen = false;
    m_lastTime = std::chrono::steady_clock::now();
    m_launchWhenReady = false;
    m_wheelScrolling = false;
    m_selHighlightSpring.snap(m_results.empty() ? -1.0f : 0.0f);
    m_index.refresh();

    m_transform = {};
    m_surface = wl_compositor_create_surface(compositor);
    m_layerSurface = zwlr_layer_shell_v1_get_layer_surface(
        layerShell, m_surface, output, ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY, "liquid-launcher");
    zwlr_layer_surface_v1_add_listener(m_layerSurface, &kLauncherLayerListener, this);
    zwlr_layer_surface_v1_set_keyboard_interactivity(
        m_layerSurface, ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_ON_DEMAND);

    uint32_t anchor = ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM;
    int mTop = 0, mRight = 0, mBottom = 0, mLeft = 0;
    switch (m_position) {
        case DockPosition::Bottom: anchor = ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM; mBottom = m_edgeMargin; break;
        case DockPosition::Top:    anchor = ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP;    mTop = m_edgeMargin;    break;
        case DockPosition::Left:   anchor = ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT;   mLeft = m_edgeMargin;   break;
        case DockPosition::Right:  anchor = ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT;  mRight = m_edgeMargin;  break;
    }
    zwlr_layer_surface_v1_set_anchor(m_layerSurface, anchor);
    zwlr_layer_surface_v1_set_margin(m_layerSurface, mTop, mRight, mBottom, mLeft);
    zwlr_layer_surface_v1_set_size(m_layerSurface, m_width, m_height);
    wl_surface_commit(m_surface);

    m_glass.init(m_display, m_surface, m_width, m_height);

    if (m_backdrop) {
        m_backdrop->setLauncherCaptureRect(m_backdrop->globalRect(computeScreenRect()), true);
    }
}

void AppLauncher::requestClose() {
    if (!isOpen() || m_closing) return;
    m_closing = true;
    m_ctxOpen = false;
    m_lastTime = std::chrono::steady_clock::now();
    m_needsRedraw = true;
    scheduleRender();
}

void AppLauncher::closeImmediate() {
    const bool wasOpen = (m_surface != nullptr);
    if (m_backdrop) {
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
    m_configured = false;
    m_closing = false;
    m_animating = false;
    m_ctxOpen = false;
    m_launchWhenReady = false;
    if (!m_query.empty()) {
        m_query.clear();
        refilter();
    } else {
        requestVisibleIcons(0);
    }
    if (wasOpen && m_onClosed) {
        auto cb = std::move(m_onClosed);
        m_onClosed = {};
        cb();
    }
}

void AppLauncher::onLayerConfigure(uint32_t serial, uint32_t width, uint32_t height) {
    zwlr_layer_surface_v1_ack_configure(m_layerSurface, serial);
    if (width > 0) m_width = static_cast<int>(width);
    if (height > 0) m_height = static_cast<int>(height);
    m_glass.resize(m_width, m_height);
    if (m_backdrop) {
        m_backdrop->setLauncherCaptureRect(m_backdrop->globalRect(computeScreenRect()), true);
    }
    m_configured = true;
    m_uiDirty = true;
    m_lastTime = std::chrono::steady_clock::now();
    render();
}

void AppLauncher::requestFrame(bool commit) {
    if (!m_surface || m_frameCallback) return;
    m_frameCallback = wl_surface_frame(m_surface);
    wl_callback_add_listener(m_frameCallback, &kLauncherFrameListener, this);
    if (commit) wl_surface_commit(m_surface);
}

void AppLauncher::scheduleRender() {
    if (!isOpen() || !m_configured) return;
    m_needsRedraw = true;
    // Merge keyboard, scroll and icon completions into one presentation.
    requestFrame();
}

void AppLauncher::onFrameDone() {
    if (m_frameCallback) {
        wl_callback_destroy(m_frameCallback);
        m_frameCallback = nullptr;
    }
    if (isOpen() && (m_needsRedraw || m_animating || m_closing)) {
        render();
    }
}

void AppLauncher::onBackdropUpdated() {
    scheduleRender();
}

void AppLauncher::refilter() {
    m_index.search(m_query);
    m_launchWhenReady = false;
    m_waiting = true;
    m_results.clear();
    m_wheelScrolling = false;
    m_hovered = -1;
    m_selected = -1;
    m_scrollSpring.snap(0.0f);
    m_targetScrollPx = 0.0f;
    m_selHighlightSpring.snap(-1.0f);
}

void AppLauncher::requestVisibleIcons(int first) {
    m_iconFirst = first;
    std::vector<LauncherRow> requests;
    // The worker pops from the back. Prioritize visible rows over look-ahead.
    int end = std::min(int(m_results.size()), first + kVisibleRows + 4);
    for (int i = end - 1; i >= first; --i) {
        if (!m_icons.contains(m_results[i].iconKey())) requests.push_back(m_results[i]);
    }
    m_index.loadIcons(std::move(requests));
}

bool AppLauncher::consumeUpdate(AppCatalog &catalog) {
    auto update = m_index.take();
    const bool catalogChanged = update.catalog && catalog.entries() != update.catalog->entries();
    if (catalogChanged) catalog.swapIndex(*update.catalog);
    for (auto &[key, icon] : update.icons) {
        if (m_icons.size() >= 128 && !m_icons.contains(key)) {
            const int end = std::min(int(m_results.size()), m_iconFirst + kVisibleRows + 4);
            auto victim = std::find_if(m_icons.begin(), m_icons.end(), [&](const auto &entry) {
                for (int i = std::max(0, m_iconFirst); i < end; ++i) {
                    if (m_results[i].iconKey() == entry.first) return false;
                }
                return true;
            });
            if (victim != m_icons.end()) m_icons.erase(victim);
        }
        m_icons[key] = std::move(icon);
    }

    // Do not truncate a complete list while the same query is being refreshed.
    if (update.rows && (update.complete || m_waiting)) {
        auto idAt = [&](int i) {
            return i >= 0 && i < int(m_results.size()) ? m_results[i].app.id : std::string{};
        };
        const bool browsing = isOpen() && !isClosing() &&
            (m_scrollSpring.val > 0 || m_hovered >= 0 || m_ctxOpen || m_selected > 0);
        const auto selected = idAt(m_selected);
        const auto context = idAt(m_ctxTargetIdx);
        const int first = std::max(0, int(m_scrollSpring.val / kRowH));
        const auto anchor = first > 0 ? idAt(first) : std::string{};
        m_results = std::move(*update.rows);
        m_waiting = false;
        auto find = [&](const std::string &id) {
            for (int i = 0; i < int(m_results.size()); ++i)
                if (m_results[i].app.id == id) return i;
            return -1;
        };
        if (m_ctxOpen) {
            m_ctxTargetIdx = find(context);
            if (m_ctxTargetIdx < 0) m_ctxOpen = false;
        }
        m_selected = m_results.empty() ? -1 : 0;
        if (browsing && !m_results.empty()) {
            m_selected = std::max(0, find(selected));
            // Inserting a new app above a scrolled viewport should not move the
            // rows under the pointer. Retain the fractional scroll offset too.
            int newFirst = find(anchor);
            if (newFirst >= 0) {
                float shift = float((newFirst - first) * kRowH);
                m_targetScrollPx += shift;
                m_scrollSpring.val += shift;
                m_selHighlightSpring.val += shift;
            }
        }
        const float maxOffset = std::max(0.f, float(m_results.size() * kRowH - kListViewH));
        m_targetScrollPx = std::clamp(m_targetScrollPx, 0.f, maxOffset);
        if (m_scrollSpring.val < 0 || m_scrollSpring.val > maxOffset)
            m_scrollSpring.snap(std::clamp(m_scrollSpring.val, 0.f, maxOffset));
        if (m_selHighlightSpring.val < 0 || m_selected < 0)
            m_selHighlightSpring.snap(m_selected < 0 ? -1.f : float(m_selected * kRowH));
        requestVisibleIcons(isOpen() ? std::max(0, int(m_scrollSpring.val / kRowH)) : 0);
        if (m_launchWhenReady && isOpen() && !isClosing()) {
            m_launchWhenReady = false;
            launchSelected();
        }
    }
    if (isOpen() && (update.rows || !update.icons.empty())) {
        m_uiDirty = m_needsRedraw = true;
        if (m_configured) requestFrame();
    }
    return catalogChanged;
}

void AppLauncher::ensureSelectedVisible() {
    if (m_selected < 0 || m_results.empty()) return;
    float maxScroll = std::max(0.0f, static_cast<float>(m_results.size()) * float(kRowH) - float(kListViewH));
    float selTop = static_cast<float>(m_selected) * float(kRowH);
    float selBot = selTop + float(kRowH);
    if (selTop < m_targetScrollPx) {
        m_targetScrollPx = selTop;
    } else if (selBot > m_targetScrollPx + float(kListViewH)) {
        m_targetScrollPx = selBot - float(kListViewH);
    }
    m_targetScrollPx = std::clamp(m_targetScrollPx, 0.0f, maxScroll);
}

void AppLauncher::launchSelected() {
    if (m_waiting) { m_launchWhenReady = true; return; }
    if (m_catalog && m_selected >= 0 && m_selected < static_cast<int>(m_results.size())) {
        const DesktopEntry *e = &m_results[m_selected].app;
        m_catalog->launch(*e, m_index.receiptFd());
        requestClose();
    }
}

void AppLauncher::openRowContextMenu(int resultIdx, double x, double y) {
    m_ctxTargetIdx = resultIdx;
    m_ctxW = 186.0;
    m_ctxH = 68.0;
    m_ctxX = std::clamp(x, 12.0, m_cardW - m_ctxW - 12.0);
    m_ctxY = std::clamp(y, 12.0, m_cardH - m_ctxH - 12.0);
    m_ctxHover = -1;
    m_ctxOpen = true;
    m_uiDirty = true;
    scheduleRender();
}

void AppLauncher::closeRowContextMenu() {
    m_ctxOpen = false;
    m_ctxTargetIdx = -1;
    m_ctxHover = -1;
    m_uiDirty = true;
    scheduleRender();
}

int AppLauncher::hitTestPowerButton(double x, double y) const {
    PowerBtnRect btns[3];
    getPowerButtonRects(m_cardW, btns);
    for (int i = 0; i < 3; ++i) {
        if (x >= btns[i].x && x <= btns[i].x + btns[i].w &&
            y >= btns[i].y && y <= btns[i].y + btns[i].h) {
            return i;
        }
    }
    return -1;
}

void AppLauncher::triggerPowerAction(int action) {
    const char *cmd = nullptr;
    if (action == 0) {
        cmd = "systemctl suspend";
    } else if (action == 1) {
        cmd = "qdbus6 org.kde.Shutdown /Shutdown logoutAndReboot || systemctl reboot";
    } else if (action == 2) {
        cmd = "qdbus6 org.kde.Shutdown /Shutdown logoutAndShutdown || systemctl poweroff";
    } else {
        return;
    }

    requestClose();

    pid_t pid = fork();
    if (pid == 0) {
        setsid();
        int devnull = ::open("/dev/null", O_RDWR);
        if (devnull >= 0) {
            dup2(devnull, STDIN_FILENO);
            dup2(devnull, STDOUT_FILENO);
            dup2(devnull, STDERR_FILENO);
            if (devnull > STDERR_FILENO) close(devnull);
        }
        execl("/bin/sh", "sh", "-c", cmd, nullptr);
        _exit(127);
    }
}

void AppLauncher::onKey(xkb_keysym_t sym, const char *utf8, bool ctrlHeld) {
    if (!isOpen() || m_closing) return;

    if (sym == XKB_KEY_Escape) {
        if (m_ctxOpen) closeRowContextMenu();
        else requestClose();
        return;
    }
    if (m_ctxOpen) closeRowContextMenu();
    m_wheelScrolling = false;

    if (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter) {
        launchSelected();
        return;
    }
    if (sym == XKB_KEY_Down) {
        if (!m_results.empty()) {
            m_selected = std::min(static_cast<int>(m_results.size()) - 1, m_selected + 1);
            ensureSelectedVisible();
            m_uiDirty = true;
            scheduleRender();
        }
        return;
    }
    if (sym == XKB_KEY_Up) {
        if (!m_results.empty()) {
            m_selected = std::max(0, m_selected - 1);
            ensureSelectedVisible();
            m_uiDirty = true;
            scheduleRender();
        }
        return;
    }
    if (sym == XKB_KEY_Page_Down) {
        if (!m_results.empty()) {
            m_selected = std::min(static_cast<int>(m_results.size()) - 1, m_selected + kVisibleRows);
            ensureSelectedVisible();
            m_uiDirty = true;
            scheduleRender();
        }
        return;
    }
    if (sym == XKB_KEY_Page_Up) {
        if (!m_results.empty()) {
            m_selected = std::max(0, m_selected - kVisibleRows);
            ensureSelectedVisible();
            m_uiDirty = true;
            scheduleRender();
        }
        return;
    }
    if (sym == XKB_KEY_Home) {
        if (!m_results.empty()) {
            m_selected = 0;
            ensureSelectedVisible();
            m_uiDirty = true;
            scheduleRender();
        }
        return;
    }
    if (sym == XKB_KEY_End) {
        if (!m_results.empty()) {
            m_selected = static_cast<int>(m_results.size()) - 1;
            ensureSelectedVisible();
            m_uiDirty = true;
            scheduleRender();
        }
        return;
    }
    if (ctrlHeld && (sym == XKB_KEY_u || sym == XKB_KEY_U || sym == XKB_KEY_BackSpace)) {
        if (!m_query.empty()) {
            m_query.clear();
            refilter();
            m_uiDirty = true;
            scheduleRender();
        }
        return;
    }
    if (sym == XKB_KEY_BackSpace) {
        if (!m_query.empty()) {
            while (!m_query.empty() && (static_cast<unsigned char>(m_query.back()) & 0xC0) == 0x80) {
                m_query.pop_back();
            }
            if (!m_query.empty()) m_query.pop_back();
            refilter();
            m_uiDirty = true;
            scheduleRender();
        }
        return;
    }

    if (!ctrlHeld && utf8 && utf8[0] != '\0') {
        unsigned char c = static_cast<unsigned char>(utf8[0]);
        if (c >= 0x20 && c != 0x7F) {
            m_query.append(utf8);
            refilter();
            m_uiDirty = true;
            scheduleRender();
        }
    }
}

int AppLauncher::rowAtPointer() const {
    if (m_mouseX < 0 || m_mouseX > m_cardW || m_mouseY < kListTop ||
        m_mouseY >= kListTop + kListViewH) return -1;
    int idx = static_cast<int>(std::floor((m_mouseY - kListTop + m_scrollSpring.val) / kRowH));
    return idx >= 0 && idx < static_cast<int>(m_results.size()) ? idx : -1;
}

void AppLauncher::onPointerMotion(double x, double y) {
    double cx = m_transform.localX(x);
    double cy = m_transform.localY(y);
    m_pointerX = x;
    m_pointerY = y;
    m_mouseX = cx;
    m_mouseY = cy;

    if (m_ctxOpen) {
        int prev = m_ctxHover;
        if (cx >= m_ctxX && cx <= m_ctxX + m_ctxW && cy >= m_ctxY + 6.0 && cy <= m_ctxY + m_ctxH - 6.0) {
            int r = static_cast<int>((cy - m_ctxY - 6.0) / 28.0);
            m_ctxHover = (r >= 0 && r < 2) ? r : -1;
        } else {
            m_ctxHover = -1;
        }
        if (prev != m_ctxHover) {
            m_uiDirty = true;
            scheduleRender();
        }
        return;
    }

    int prev = m_hovered;
    int prevPower = m_powerHover;
    if (cx >= 0.0 && cx <= m_cardW && cy >= kListTop && cy < kListTop + kListViewH) {
        m_hovered = rowAtPointer();
        if (m_hovered >= 0) m_selected = m_hovered;
        m_powerHover = -1;
    } else {
        m_hovered = -1;
        m_powerHover = hitTestPowerButton(cx, cy);
    }
    if (prev != m_hovered || prevPower != m_powerHover) {
        m_uiDirty = true;
        scheduleRender();
    }
}

void AppLauncher::onPointerLeave() {
    m_mouseX = m_mouseY = m_pointerX = m_pointerY = -1;
    m_wheelScrolling = false;
    if (m_hovered != -1 || m_powerHover != -1 || m_ctxHover != -1) {
        m_hovered = -1;
        m_powerHover = -1;
        m_ctxHover = -1;
        m_uiDirty = true;
        scheduleRender();
    }
}

void AppLauncher::onPointerAxis(double deltaY) {
    if (m_ctxOpen) return;
    float maxScroll = std::max(0.0f, static_cast<float>(m_results.size()) * float(kRowH) - float(kListViewH));
    if (maxScroll <= 0.5f) return;

    // Smooth responsive scroll for both discrete wheel detents (~15.0) and touchpad gestures
    float deltaPx = static_cast<float>(deltaY) * 4.8f;
    float next = std::clamp(m_targetScrollPx + deltaPx, 0.0f, maxScroll);
    if (std::abs(next - m_targetScrollPx) > 0.25f) {
        m_wheelScrolling = true;
        m_targetScrollPx = next;
        scheduleRender();
    }
}

void AppLauncher::onPointerButton(uint32_t button, uint32_t state) {
    if (state != WL_POINTER_BUTTON_STATE_PRESSED || m_closing) return;
    onPointerMotion(m_pointerX, m_pointerY);

    if (m_ctxOpen) {
        if (button == BTN_LEFT && m_ctxHover >= 0 &&
            m_ctxTargetIdx >= 0 && m_ctxTargetIdx < static_cast<int>(m_results.size())) {
            const DesktopEntry *e = &m_results[m_ctxTargetIdx].app;
            int choice = m_ctxHover;
            closeRowContextMenu();
            if (choice == 0) {
                m_catalog->launch(*e, m_index.receiptFd());
                requestClose();
            } else if (choice == 1 && m_togglePin) {
                m_togglePin(e->id);
                m_uiDirty = true;
                scheduleRender();
            }
        } else {
            closeRowContextMenu();
        }
        return;
    }

    // Clear query 'x' button in search bar
    if (button == BTN_LEFT && !m_query.empty() &&
        m_mouseX >= m_cardW - 42.0 && m_mouseX <= m_cardW - 12.0 &&
        m_mouseY >= 10.0 && m_mouseY <= kSearchH - 10.0) {
        m_query.clear();
        refilter();
        m_uiDirty = true;
        scheduleRender();
        return;
    }

    if (button == BTN_LEFT) {
        int powerIdx = hitTestPowerButton(m_mouseX, m_mouseY);
        if (powerIdx >= 0) {
            triggerPowerAction(powerIdx);
            return;
        }
    }

    if (button == BTN_RIGHT && m_hovered >= 0 && m_hovered < static_cast<int>(m_results.size())) {
        m_selected = m_hovered;
        openRowContextMenu(m_hovered, m_mouseX, m_mouseY);
        return;
    }

    if (button == BTN_LEFT && m_hovered >= 0 && m_hovered < static_cast<int>(m_results.size())) {
        m_selected = m_hovered;
        launchSelected();
    }
}

void AppLauncher::renderUiToCairo(double cornerRadius, bool drawFallbackCard) {
    // Render crisp 1:1 card surface at full opacity; Vulkan GPU scales/positions/fades at 240Hz!
    if (!m_uiSurface || m_uiW != m_cardW || m_uiH != m_cardH) {
        if (m_uiSurface) cairo_surface_destroy(m_uiSurface);
        m_uiSurface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, m_cardW, m_cardH);
        m_uiW = m_cardW;
        m_uiH = m_cardH;
    }

    cairo_t *cr = cairo_create(m_uiSurface);
    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    cairo_set_source_rgba(cr, 0, 0, 0, 0);
    cairo_paint(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_OVER);

    constexpr double alpha = 1.0;
    {
        drawRoundedRect(cr, 0.5, 0.5, m_cardW - 1.0, m_cardH - 1.0, cornerRadius);
        if (drawFallbackCard) {
            double tr = m_config ? m_config->tint_r : 0.92;
            double tg = m_config ? m_config->tint_g : 0.95;
            double tb = m_config ? m_config->tint_b : 1.00;
            double ta = m_config ? m_config->tint_a : 0.12;
            cairo_set_source_rgba(cr, tr * 0.18, tg * 0.19, tb * 0.22, (0.56 + ta * 0.35) * alpha);
            cairo_fill_preserve(cr);
        }
        cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.12 * alpha);
        cairo_set_line_width(cr, 1.0);
        cairo_stroke(cr);

        // Search bar magnifying glass
        cairo_set_source_rgba(cr, 0.78, 0.80, 0.84, 0.85 * alpha);
        cairo_set_line_width(cr, 1.7);
        cairo_arc(cr, 28.0, 25.0, 6.2, 0, 2 * M_PI);
        cairo_stroke(cr);
        cairo_move_to(cr, 32.8, 29.8);
        cairo_line_to(cr, 37.0, 34.0);
        cairo_stroke(cr);

        if (m_query.empty()) {
            drawGrayText(cr, "Поиск приложений…", 48.0, 26.5, m_cardW - 84.0,
                         "Adwaita Sans 11.5", 0.68, 0.70, 0.74, 0.80 * alpha);
        } else {
            drawGrayText(cr, m_query.c_str(), 48.0, 26.5, m_cardW - 90.0,
                         "Adwaita Sans 11.5", 0.96, 0.97, 0.99, 0.98 * alpha);

            int qw = 0, qh = 0;
            measureGrayText(cr, m_query.c_str(), "Adwaita Sans 11.5", qw, qh);
            double caretX = std::min(48.0 + qw + 2.0, double(m_cardW) - 42.0);
            cairo_set_source_rgba(cr, 0.96, 0.97, 0.99, 0.85 * alpha);
            cairo_set_line_width(cr, 1.5);
            cairo_move_to(cr, caretX, 17.0);
            cairo_line_to(cr, caretX, 36.0);
            cairo_stroke(cr);

            double bx = m_cardW - 26.0, by = 26.0;
            cairo_set_source_rgba(cr, 0.92, 0.93, 0.95, 0.75 * alpha);
            cairo_set_line_width(cr, 1.5);
            cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
            cairo_move_to(cr, bx - 4.0, by - 4.0);
            cairo_line_to(cr, bx + 4.0, by + 4.0);
            cairo_move_to(cr, bx + 4.0, by - 4.0);
            cairo_line_to(cr, bx - 4.0, by + 4.0);
            cairo_stroke(cr);
        }

        // Hairline divider
        cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.08 * alpha);
        cairo_set_line_width(cr, 1.0);
        cairo_move_to(cr, kPadX, kSearchH);
        cairo_line_to(cr, m_cardW - kPadX, kSearchH);
        cairo_stroke(cr);

        // Smooth-scrolling clipped results list
        if (m_results.empty()) {
            drawGrayText(cr, m_waiting ? "Загрузка…" : "Приложения не найдены", kPadX + 8.0, kListTop + 30.0, m_cardW - 40.0,
                         "Adwaita Sans 10", 0.66, 0.68, 0.72, 0.80 * alpha);
        } else {
            cairo_save(cr);
            cairo_rectangle(cr, 0.0, kListTop, m_cardW, kListViewH);
            cairo_clip(cr);

            // Elastic iOS-style jelly selection droplet (stretches vertically while gliding fast!)
            if (m_selected >= 0 && m_selected < static_cast<int>(m_results.size()) && m_selHighlightSpring.val >= 0.0f) {
                double hy = kListTop + double(m_selHighlightSpring.val) - double(m_scrollSpring.val);
                if (hy + kRowH > kListTop - 6.0 && hy < kListTop + kListViewH + 6.0) {
                    JellyScale selJelly = computeJellyScale(m_selHighlightSpring.vel, 0.00028f, 0.14f);
                    double hw = (m_cardW - 20.0) * selJelly.perp;
                    double hh = (kRowH - 4.0) * selJelly.along;
                    double hx = (m_cardW - hw) * 0.5;
                    double hyAdj = hy + (kRowH - hh) * 0.5;
                    drawRoundedRect(cr, hx, hyAdj, hw, hh, 9.0);
                    cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.135 * alpha);
                    cairo_fill(cr);
                }
            }

            int firstVis = std::max(0, static_cast<int>(std::floor(m_scrollSpring.val / float(kRowH))));
            int lastVis = std::min(static_cast<int>(m_results.size()) - 1,
                                   static_cast<int>(std::ceil((m_scrollSpring.val + float(kListViewH)) / float(kRowH))));

            if (firstVis != m_iconFirst) requestVisibleIcons(firstVis);
            for (int i = firstVis; i <= lastVis; ++i) {
                double ry = kListTop + i * kRowH - double(m_scrollSpring.val);
                const DesktopEntry *e = &m_results[i].app;
                bool pinned = m_isPinned ? m_isPinned(e->id) : false;

                auto cached = m_icons.find(m_results[i].iconKey());
                cairo_surface_t *icon = cached == m_icons.end() ? nullptr : cached->second.get();
                if (icon) {
                    int iw = cairo_image_surface_get_width(icon);
                    int ih = cairo_image_surface_get_height(icon);
                    if (iw > 0 && ih > 0) {
                        double isz = 30.0;
                        cairo_save(cr);
                        cairo_translate(cr, 20.0, ry + (kRowH - isz) * 0.5);
                        cairo_scale(cr, isz / double(iw), isz / double(ih));
                        cairo_set_source_surface(cr, icon, 0, 0);
                        cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_BEST);
                        cairo_paint_with_alpha(cr, alpha);
                        cairo_restore(cr);
                    }
                }

                const bool fresh = m_results[i].fresh();
                if (fresh) {
                    drawGrayText(cr, "Новое", m_cardW - 94.0, ry + kRowH * 0.5, 54.0,
                                 "Adwaita Sans Medium 9", 0.62, 0.84, 1.0, 0.95 * alpha, true);
                }
                drawGrayText(cr, e->name.c_str(), 60.0, ry + kRowH * 0.5, m_cardW - (fresh ? 162.0 : 104.0),
                             i == m_selected ? "Adwaita Sans Medium 10.5" : "Adwaita Sans 10.5",
                             0.95, 0.96, 0.98, (i == m_selected ? 0.98 : 0.88) * alpha);

                if (pinned) {
                    cairo_arc(cr, m_cardW - 24.0, ry + kRowH * 0.5, 2.3, 0, 2 * M_PI);
                    cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.42 * alpha);
                    cairo_fill(cr);
                }
            }
            cairo_restore(cr);

            float maxScroll = std::max(0.0f, static_cast<float>(m_results.size()) * float(kRowH) - float(kListViewH));
            if (maxScroll > 1.0f) {
                double listH = kListViewH - 8.0;
                double totalH = double(m_results.size()) * kRowH;
                double thumbH = std::max(24.0, listH * (kListViewH / totalH));
                double frac = std::clamp(double(m_scrollSpring.val) / double(maxScroll), 0.0, 1.0);
                double thumbY = kListTop + 4.0 + frac * (listH - thumbH);
                drawRoundedRect(cr, m_cardW - 7.0, thumbY, 3.0, thumbH, 1.5);
                cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.24 * alpha);
                cairo_fill(cr);
            }
        }

        // Hairline divider above power bar
        cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.08 * alpha);
        cairo_set_line_width(cr, 1.0);
        cairo_move_to(cr, kPadX, kPowerDividerY);
        cairo_line_to(cr, m_cardW - kPadX, kPowerDividerY);
        cairo_stroke(cr);

        // Power action buttons: Сон / Перезагрузка / Завершение работы
        PowerBtnRect pbtns[3];
        getPowerButtonRects(m_cardW, pbtns);
        for (int i = 0; i < 3; ++i) {
            const auto &b = pbtns[i];
            bool hov = (m_powerHover == i && !m_ctxOpen);
            drawRoundedRect(cr, b.x, b.y, b.w, b.h, 8.0);
            if (hov) {
                if (i == 2) {
                    cairo_set_source_rgba(cr, 0.90, 0.34, 0.34, 0.24 * alpha);
                } else {
                    cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.14 * alpha);
                }
            } else {
                cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.05 * alpha);
            }
            cairo_fill(cr);

            int tw = 0, th = 0;
            measureGrayText(cr, b.label, "Adwaita Sans 9.2", tw, th);
            double iconR = 5.4;
            double gap = 7.0;
            double contentW = (iconR * 2.0) + gap + tw;
            double startX = b.x + (b.w - contentW) * 0.5;
            double midY = b.y + b.h * 0.5;

            double tr = (hov && i == 2) ? 0.99 : 0.94;
            double tg = (hov && i == 2) ? 0.80 : 0.95;
            double tb = (hov && i == 2) ? 0.80 : 0.98;
            double ta = (hov ? 0.98 : 0.84) * alpha;

            drawPowerIcon(cr, i, startX + iconR, midY, iconR, tr, tg, tb, ta);
            drawGrayText(cr, b.label, startX + iconR * 2.0 + gap, midY, b.w - 16.0,
                         "Adwaita Sans 9.2", tr, tg, tb, ta);
        }

        // Right-click context menu over selected app row
        if (m_ctxOpen && m_ctxTargetIdx >= 0 && m_ctxTargetIdx < static_cast<int>(m_results.size())) {
            bool isPin = m_isPinned ? m_isPinned(m_results[m_ctxTargetIdx].app.id) : false;
            drawRoundedRect(cr, m_ctxX, m_ctxY, m_ctxW, m_ctxH, 10.0);
            cairo_set_source_rgba(cr, 0.13, 0.135, 0.145, 0.97 * alpha);
            cairo_fill_preserve(cr);
            cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.14 * alpha);
            cairo_set_line_width(cr, 1.0);
            cairo_stroke(cr);

            const char *labels[2] = {
                "Запустить",
                isPin ? "Открепить от дока" : "Закрепить в доке"
            };
            for (int i = 0; i < 2; ++i) {
                double iy = m_ctxY + 6.0 + i * 28.0;
                if (m_ctxHover == i) {
                    drawRoundedRect(cr, m_ctxX + 5.0, iy, m_ctxW - 10.0, 26.0, 6.0);
                    cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.13 * alpha);
                    cairo_fill(cr);
                }
                drawGrayText(cr, labels[i], m_ctxX + 13.0, iy + 13.0, m_ctxW - 26.0,
                             "Adwaita Sans 9.5", 0.95, 0.96, 0.98, 0.96 * alpha);
            }
        }
    }

    cairo_destroy(cr);
    cairo_surface_flush(m_uiSurface);
    m_glass.uploadUiBgraPremul(cairo_image_surface_get_data(m_uiSurface), m_uiW, m_uiH);
}

void AppLauncher::render() {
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
        m_openSpring.step(1.0f, 0.36f, 0.58f, dt, 0.002f, 0.015f, containerMoving);
        m_alpha = expApproach(m_alpha, 1.0f, 20.0f, dt, 0.006f, containerMoving);
    }

    // Inertial spring scroll & elastic jelly selection droplet
    m_scrollSpring.step(m_targetScrollPx, 0.28f, 0.85f, dt, 0.35f, 1.5f, contentMoving);
    if (m_wheelScrolling && !m_ctxOpen) {
        m_hovered = rowAtPointer();
        if (m_hovered >= 0) m_selected = m_hovered;
        m_wheelScrolling = contentMoving;
    }
    if (m_selected >= 0 && m_selected < static_cast<int>(m_results.size())) {
        float targetSelY = static_cast<float>(m_selected) * float(kRowH);
        if (m_selHighlightSpring.val < 0.0f) {
            m_selHighlightSpring.snap(targetSelY);
        } else {
            m_selHighlightSpring.step(targetSelY, 0.22f, 0.56f, dt, 0.35f, 2.0f, contentMoving);
        }
    } else {
        m_selHighlightSpring.snap(-1.0f);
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

    const bool horiz = (m_position == DockPosition::Bottom || m_position == DockPosition::Top);
    float s = m_openSpring.val;
    float baseScale = std::clamp(0.86f + 0.14f * s, 0.74f, 1.08f);
    JellyScale jelly = computeSignedJellyScale(m_openSpring.vel, 0.016f, 0.055f);
    float scaleX = baseScale * (horiz ? jelly.perp : jelly.along);
    float scaleY = baseScale * (horiz ? jelly.along : jelly.perp);

    float pillW = float(m_cardW) * scaleX;
    float pillH = float(m_cardH) * scaleY;
    float slideDist = (1.0f - s) * 20.0f;

    float baseX = horiz ? float(kJellyMargin) : ((m_position == DockPosition::Right) ? float(kSlideHeadroom) : float(kJellyMargin));
    float baseY = horiz ? ((m_position == DockPosition::Top) ? float(kSlideHeadroom) : float(kJellyMargin)) : float(kJellyMargin);
    float pillX = baseX + (float(m_cardW) - pillW) * 0.5f;
    float pillY = baseY + (float(m_cardH) - pillH) * 0.5f;
    switch (m_position) {
        case DockPosition::Bottom: pillY += slideDist; break;
        case DockPosition::Top:    pillY -= slideDist; break;
        case DockPosition::Left:   pillX -= slideDist; break;
        case DockPosition::Right:  pillX += slideDist; break;
    }
    double alpha = std::clamp(double(m_alpha), 0.0, 1.0);

    GlassStateSnapshot optics{};
    if (m_config) {
        optics.corner_radius = std::min(m_config->corner_radius, 28.0f);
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
        optics.corner_radius = 16.0f;
        optics.bevel_width = 14.0f;
        optics.refraction_strength = 0.85f;
        optics.blur_radius = 10.0f;
        optics.frost = 0.50f;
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
    if (m_uiDirty || !m_uiSurface || m_uiW != m_cardW || m_uiH != m_cardH || needFallback != m_lastUiFallback) {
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
