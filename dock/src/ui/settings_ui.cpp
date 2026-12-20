#include "settings_ui.h"
#include "render/icon_art.h"

#include <linux/input-event-codes.h>
#include <pango/pangocairo.h>

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace liquiddock {

namespace {

constexpr double kPadX = 18.0;
constexpr double kTopBarH = 44.0;
constexpr double kTabsY = 50.0;
constexpr double kTabsH = 32.0;
constexpr double kTrackX = 204.0;
constexpr double kTrackW = 178.0;
constexpr int kTabCount = 4;
constexpr int kBloomTab = 3;
constexpr double kPreviewY = 192.0, kPreviewPitch = 88.0;
constexpr double kPresetsY = 515.0;
constexpr BloomConfig kPresets[] = {{45, 4, 45, 250}, {}, {96, 8, 24, 210}};
constexpr const char *kPresetNames[] = {"Мягкий", "Стандарт", "Яркий"};

void drawRoundedRect(cairo_t *cr, double x, double y, double w, double h, double r) {
    r = std::min(r, std::min(w, h) * 0.5);
    cairo_new_sub_path(cr);
    cairo_arc(cr, x + w - r, y + r, r, -M_PI / 2, 0);
    cairo_arc(cr, x + w - r, y + h - r, r, 0, M_PI / 2);
    cairo_arc(cr, x + r, y + h - r, r, M_PI / 2, M_PI);
    cairo_arc(cr, x + r, y + r, r, M_PI, 3 * M_PI / 2);
    cairo_close_path(cr);
}

void drawText(cairo_t *cr, const char *text, double x, double y,
              const char *fontDesc, double r, double g, double b, double a,
              bool alignRight = false, double maxW = 0.0) {
    cairo_font_options_t *fo = cairo_font_options_create();
    cairo_font_options_set_antialias(fo, CAIRO_ANTIALIAS_GRAY);
    cairo_font_options_set_hint_style(fo, CAIRO_HINT_STYLE_SLIGHT);
    PangoLayout *layout = pango_cairo_create_layout(cr);
    pango_cairo_context_set_font_options(pango_layout_get_context(layout), fo);
    PangoFontDescription *fd = pango_font_description_from_string(fontDesc);
    pango_layout_set_font_description(layout, fd);
    pango_layout_set_text(layout, text, -1);

    int tw = 0, th = 0;
    pango_layout_get_pixel_size(layout, &tw, &th);
    double dx = x;
    if (alignRight && maxW > 0.0) {
        dx = x + maxW - tw;
    }
    cairo_set_source_rgba(cr, r, g, b, a);
    cairo_move_to(cr, dx, y - th * 0.5);
    pango_cairo_show_layout(cr, layout);

    pango_font_description_free(fd);
    g_object_unref(layout);
    cairo_font_options_destroy(fo);
}

void drawCenteredText(cairo_t *cr, const char *text, double cx, double cy,
                      const char *fontDesc, double r, double g, double b, double a) {
    cairo_font_options_t *fo = cairo_font_options_create();
    cairo_font_options_set_antialias(fo, CAIRO_ANTIALIAS_GRAY);
    cairo_font_options_set_hint_style(fo, CAIRO_HINT_STYLE_SLIGHT);
    PangoLayout *layout = pango_cairo_create_layout(cr);
    pango_cairo_context_set_font_options(pango_layout_get_context(layout), fo);
    PangoFontDescription *fd = pango_font_description_from_string(fontDesc);
    pango_layout_set_font_description(layout, fd);
    pango_layout_set_text(layout, text, -1);

    int tw = 0, th = 0;
    pango_layout_get_pixel_size(layout, &tw, &th);
    cairo_set_source_rgba(cr, r, g, b, a);
    cairo_move_to(cr, cx - tw * 0.5, cy - th * 0.5);
    pango_cairo_show_layout(cr, layout);

    pango_font_description_free(fd);
    g_object_unref(layout);
    cairo_font_options_destroy(fo);
}

void hsvToRgb(float h, float s, float v, float &r, float &g, float &b) {
    h = std::fmod(h, 360.0f);
    if (h < 0.0f) h += 360.0f;
    s = std::clamp(s, 0.0f, 1.0f);
    v = std::clamp(v, 0.0f, 1.0f);
    float c = v * s;
    float x = c * (1.0f - std::abs(std::fmod(h / 60.0f, 2.0f) - 1.0f));
    float m = v - c;
    float r1 = 0, g1 = 0, b1 = 0;
    if (h < 60.0f)       { r1 = c; g1 = x; b1 = 0; }
    else if (h < 120.0f) { r1 = x; g1 = c; b1 = 0; }
    else if (h < 180.0f) { r1 = 0; g1 = c; b1 = x; }
    else if (h < 240.0f) { r1 = 0; g1 = x; b1 = c; }
    else if (h < 300.0f) { r1 = x; g1 = 0; b1 = c; }
    else                 { r1 = c; g1 = 0; b1 = x; }
    r = r1 + m;
    g = g1 + m;
    b = b1 + m;
}

void rgbToHsv(float r, float g, float b, float &h, float &s, float &v) {
    r = std::clamp(r, 0.0f, 1.0f);
    g = std::clamp(g, 0.0f, 1.0f);
    b = std::clamp(b, 0.0f, 1.0f);
    float mx = std::max({r, g, b});
    float mn = std::min({r, g, b});
    float d = mx - mn;
    v = mx;
    s = (mx > 1e-5f) ? (d / mx) : 0.0f;
    if (d < 1e-5f) {
        return; // preserve existing hue for grays/whites
    }
    if (mx == r)      h = 60.0f * std::fmod((g - b) / d, 6.0f);
    else if (mx == g) h = 60.0f * ((b - r) / d + 2.0f);
    else              h = 60.0f * ((r - g) / d + 4.0f);
    if (h < 0.0f) h += 360.0f;
}

struct Swatch {
    float r, g, b;
};

static const Swatch kGlassSwatches[8] = {
    {0.92f, 0.95f, 1.00f},
    {1.00f, 1.00f, 1.00f},
    {0.22f, 0.23f, 0.26f},
    {0.08f, 0.09f, 0.11f},
    {0.58f, 0.72f, 0.88f},
    {0.82f, 0.76f, 0.68f},
    {0.62f, 0.74f, 0.68f},
    {0.46f, 0.50f, 0.58f},
};

static const Swatch kIconSwatches[8] = {
    {0.88f, 0.90f, 0.94f},
    {0.46f, 0.68f, 0.92f},
    {0.58f, 0.62f, 0.68f},
    {0.84f, 0.76f, 0.62f},
    {0.78f, 0.54f, 0.48f},
    {0.54f, 0.76f, 0.64f},
    {0.66f, 0.62f, 0.78f},
    {0.34f, 0.37f, 0.42f},
};

static const Swatch kClockSwatches[8] = {
    {0.96f, 0.97f, 1.00f},
    {0.12f, 0.13f, 0.15f},
    {0.90f, 0.86f, 0.78f},
    {0.74f, 0.84f, 0.94f},
    {0.76f, 0.86f, 0.80f},
    {0.84f, 0.76f, 0.74f},
    {0.68f, 0.71f, 0.76f},
    {0.92f, 0.80f, 0.62f},
};

static const char *kClockFonts[4] = {
    "Manrope", "Montserrat", "Rubik", "Comfortaa"
};

} // namespace

SettingsWindow::~SettingsWindow() {
    close();
}

void SettingsWindow::getTargetColorPtrs(float *&r, float *&g, float *&b, bool &isClock) const {
    r = g = b = nullptr;
    isClock = false;
    if (!m_config) return;
    if (m_mode == SettingsMode::Clock) {
        r = &m_config->clock_color_r;
        g = &m_config->clock_color_g;
        b = &m_config->clock_color_b;
        isClock = true;
    } else if (m_dockTab == 1) {
        r = &m_config->tint_r;
        g = &m_config->tint_g;
        b = &m_config->tint_b;
    } else if (m_dockTab == 2) {
        r = &m_config->icon_tint_r;
        g = &m_config->icon_tint_g;
        b = &m_config->icon_tint_b;
    }
}

void SettingsWindow::syncHsvFromTarget() {
    float *r = nullptr, *g = nullptr, *b = nullptr;
    bool isClock = false;
    getTargetColorPtrs(r, g, b, isClock);
    if (r && g && b) {
        rgbToHsv(*r, *g, *b, m_hue, m_sat, m_val);
    }
}

void SettingsWindow::applyHsvToTarget(bool persist) {
    float *r = nullptr, *g = nullptr, *b = nullptr;
    bool isClock = false;
    getTargetColorPtrs(r, g, b, isClock);
    if (!r || !g || !b) return;
    hsvToRgb(m_hue, m_sat, m_val, *r, *g, *b);
    if (isClock && m_config) {
        m_config->clock_adaptive_color = false;
    }
    if (m_onChange) {
        m_onChange(false, isClock, persist);
    }
}

void SettingsWindow::ensureSvSurface() {
    int iw = static_cast<int>(m_svW);
    int ih = static_cast<int>(m_svH);
    if (m_svSurface && std::abs(m_svCachedHue - m_hue) < 0.25f) return;
    if (!m_svSurface) {
        m_svSurface = cairo_image_surface_create(CAIRO_FORMAT_RGB24, iw, ih);
    }
    uint8_t *data = cairo_image_surface_get_data(m_svSurface);
    int stride = cairo_image_surface_get_stride(m_svSurface);
    for (int py = 0; py < ih; ++py) {
        float v = 1.0f - static_cast<float>(py) / static_cast<float>(std::max(1, ih - 1));
        uint8_t *row = data + static_cast<size_t>(py) * stride;
        for (int px = 0; px < iw; ++px) {
            float s = static_cast<float>(px) / static_cast<float>(std::max(1, iw - 1));
            float r, g, b;
            hsvToRgb(m_hue, s, v, r, g, b);
            row[px * 4 + 0] = static_cast<uint8_t>(std::round(b * 255.0f));
            row[px * 4 + 1] = static_cast<uint8_t>(std::round(g * 255.0f));
            row[px * 4 + 2] = static_cast<uint8_t>(std::round(r * 255.0f));
            row[px * 4 + 3] = 255;
        }
    }
    cairo_surface_mark_dirty(m_svSurface);
    m_svCachedHue = m_hue;
}

void SettingsWindow::rebuildControls() {
    m_sliders.clear();
    m_toggles.clear();
    m_posRowY = -1.0;
    m_iconModeRowY = -1.0;
    m_fontRowY = -1.0;
    m_weightRowY = -1.0;
    m_hasColorPicker = false;
    m_cpCardY = -1.0;
    if (!m_config) return;

    double y = (m_mode == SettingsMode::Dock) ? (kTabsY + kTabsH + 22.0) : (kTopBarH + 20.0);

    const bool dockLayout = m_mode == SettingsMode::Dock && m_dockTab == 0;
    constexpr double rowHeight = 38.0;
    if (dockLayout) y += 6.0;
    auto addSlider = [&](const char *label, float *val, float mn, float mx, const char *unit, bool layout, bool clk) {
        m_sliders.push_back({label, val, nullptr, mn, mx, unit, layout, clk, y});
        y += (dockLayout || m_dockTab == kBloomTab) ? rowHeight : 31.0;
    };
    auto addIntSlider = [&](const char *label, int *val, float mn, float mx, const char *unit, bool layout, bool clk) {
        m_sliders.push_back({label, nullptr, val, mn, mx, unit, layout, clk, y});
        y += (dockLayout || m_dockTab == kBloomTab) ? rowHeight : 31.0;
    };
    auto addToggle = [&](const char *label, bool *val, bool layout, bool clk) {
        m_toggles.push_back({label, val, layout, clk, y});
        y += dockLayout ? rowHeight : 29.0;
    };
    auto placeColorPicker = [&](double cardY) {
        m_hasColorPicker = true;
        m_cpCardY = cardY;
        m_svX = kPadX + 12.0;
        m_svY = cardY + 12.0;
        m_svW = 216.0;
        m_svH = 104.0;
        m_hueX = m_svX;
        m_hueY = m_svY + m_svH + 10.0;
        m_hueW = m_svW;
        m_hueH = 14.0;
        m_swatchBaseX = m_svX + m_svW + 16.0;
        m_swatchBaseY = m_svY + 62.0;
        syncHsvFromTarget();
    };

    if (m_mode == SettingsMode::Dock) {
        if (m_dockTab == 0) {
            addSlider("Размер иконок", &m_config->icon_size, 32.0f, 76.0f, "px", true, false);
            addSlider("Увеличение", &m_config->magnification, 1.0f, 1.85f, "x", true, false);
            addSlider("Интервал", &m_config->icon_spacing, 2.0f, 24.0f, "px", true, false);
            addSlider("Отступ от края", &m_config->margin_edge, 0.0f, 32.0f, "px", true, false);
            addSlider("Скругление", &m_config->corner_radius, 0.0f, 36.0f, "px", false, false);

            m_posRowY = y - 12.0;
            y += rowHeight + 14.0;

            addToggle("Автоскрытие", &m_config->auto_hide, true, false);
            addToggle("Скрывать в полном экране", &m_config->hide_on_fullscreen, false, false);
            addToggle("Скрывать при развёрнутом окне", &m_config->dodge_maximized, false, false);
            addToggle("Подписи при наведении", &m_config->show_tooltips, false, false);
            addToggle("Подсветка при наведении", &m_config->hover_bloom, false, false);
            addToggle("Индикаторы открытых окон", &m_config->show_indicators, true, false);
        } else if (m_dockTab == 1) {
            addToggle("Жидкое стекло", &m_config->glass_enabled, false, false);
            addToggle("Сугробы на доке", &m_config->snow_enabled, false, false);
            y += 2.0;
            addSlider("Ширина фаски", &m_config->bevel_width, 4.0f, 32.0f, "px", false, false);
            addSlider("Преломление края", &m_config->refraction_strength, 0.0f, 1.0f, "%", false, false);
            addSlider("Размытие", &m_config->blur_radius, 0.0f, 26.0f, "px", false, false);
            addSlider("Матовость", &m_config->frost, 0.0f, 1.0f, "%", false, false);
            addSlider("Дисперсия", &m_config->dispersion, 0.0f, 1.0f, "%", false, false);
            addSlider("Плотность тона", &m_config->tint_a, 0.0f, 0.70f, "%", false, false);
            addSlider("Блик по контуру", &m_config->rim_intensity, 0.0f, 2.0f, "%", false, false);
            addIntSlider("Частота фона", &m_config->backdrop_fps, 0.0f, 360.0f, " fps", false, false);
            y += 2.0;
            placeColorPicker(y);
        } else if (m_dockTab == kBloomTab) {
            y = 112;
            addToggle("Подсветка при наведении", &m_config->hover_bloom, false, false);
            auto &bloom = m_config->bloom;
            y = 302;
            addIntSlider("Интенсивность", &bloom.strength, 0, 100, "%", false, false);
            addIntSlider("Радиус рассеивания", &bloom.radius, 1, 8, "", false, false);
            addIntSlider("Порог яркости", &bloom.threshold, 0, 90, "%", false, false);
            addIntSlider("Время перехода", &bloom.transitionMs, 80, 500, " мс", false, false);
        } else {
            m_iconModeRowY = y - 2.0;
            y += 46.0;
            addSlider("Насыщенность", &m_config->icon_tint_strength, 0.0f, 1.0f, "%", false, false);
            y += 10.0;
            placeColorPicker(y);
        }
        m_height = 574;
    } else {
        // Dedicated standalone Clock Settings window with full HSV color picker
        addToggle("Показывать часы", &m_config->clock_enabled, false, true);
        addToggle("Адаптивный цвет от обоев", &m_config->clock_adaptive_color, false, true);
        addToggle("Показывать секунды", &m_config->clock_show_seconds, false, true);
        y += 4.0;
        addSlider("Размер времени", &m_config->clock_size, 40.0f, 140.0f, "px", false, true);
        addSlider("Размер даты", &m_config->clock_date_size, 13.0f, 36.0f, "px", false, true);
        addSlider("Высота на экране", &m_config->clock_y_ratio, 0.08f, 0.55f, "%", false, true);
        addSlider("Прозрачность", &m_config->clock_opacity, 0.25f, 1.0f, "%", false, true);
        y += 2.0;
        m_fontRowY = y;
        y += 36.0;
        m_weightRowY = y;
        y += 36.0;
        placeColorPicker(y);
        m_height = 544;
    }
}

void SettingsWindow::open(wl_compositor *compositor, wl_shm *shm, xdg_wm_base *wmBase,
                          DockConfig *config, SettingsMode mode, OnChangeCallback onChange, PreviewIcon previewIcon) {
    if (isOpen()) return;
    if (!compositor || !shm || !wmBase || !config) return;

    m_shm = shm;
    m_config = config;
    m_mode = mode;
    m_dockTab = 0;
    m_onChange = std::move(onChange);
    m_previewIcon = std::move(previewIcon);
    m_configured = false;
    m_drag = DragTarget::None;
    m_activeSlider = -1;
    rebuildControls();

    m_surface = wl_compositor_create_surface(compositor);
    m_xdgSurface = xdg_wm_base_get_xdg_surface(wmBase, m_surface);
    m_toplevel = xdg_surface_get_toplevel(m_xdgSurface);

    static const xdg_surface_listener kXdgSurfListener = {
        .configure = [](void *data, xdg_surface *xs, uint32_t serial) {
            auto *self = static_cast<SettingsWindow *>(data);
            xdg_surface_ack_configure(xs, serial);
            self->m_configured = true;
            self->render();
        }
    };
    xdg_surface_add_listener(m_xdgSurface, &kXdgSurfListener, this);

    static const xdg_toplevel_listener kTopListener = {
        .configure = [](void *, xdg_toplevel *, int32_t, int32_t, wl_array *) {},
        .close = [](void *data, xdg_toplevel *) {
            static_cast<SettingsWindow *>(data)->close();
        },
        .configure_bounds = [](void *, xdg_toplevel *, int32_t, int32_t) {},
        .wm_capabilities = [](void *, xdg_toplevel *, wl_array *) {},
    };
    xdg_toplevel_add_listener(m_toplevel, &kTopListener, this);

    xdg_toplevel_set_title(m_toplevel, (m_mode == SettingsMode::Dock) ? "Настройки дока" : "Настройки часов");
    xdg_toplevel_set_app_id(m_toplevel, (m_mode == SettingsMode::Dock) ? "liquid-dock-settings" : "liquid-clock-settings");
    xdg_toplevel_set_min_size(m_toplevel, m_width, m_height);
    xdg_toplevel_set_max_size(m_toplevel, m_width, m_height);
    wl_surface_commit(m_surface);
}

void SettingsWindow::stopPreview() {
    if (m_previewFrame) wl_callback_destroy(m_previewFrame);
    m_previewFrame = nullptr;
    m_previewTime = {};
    m_previewTarget = 1;
    for (auto &light : m_previewLight) light.snap(0.f);
}

void SettingsWindow::close() {
    stopPreview();
    m_previewIcon = {};
    m_drag = DragTarget::None;
    m_activeSlider = -1;
    m_configured = false;
    if (m_svSurface) {
        cairo_surface_destroy(m_svSurface);
        m_svSurface = nullptr;
        m_svCachedHue = -1.0f;
    }
    if (m_toplevel) {
        xdg_toplevel_destroy(m_toplevel);
        m_toplevel = nullptr;
    }
    if (m_xdgSurface) {
        xdg_surface_destroy(m_xdgSurface);
        m_xdgSurface = nullptr;
    }
    if (m_surface) {
        wl_surface_destroy(m_surface);
        m_surface = nullptr;
    }
    m_buffers[0].destroy();
    m_buffers[1].destroy();
}

void SettingsWindow::updateSliderAt(double x) {
    if (m_activeSlider < 0 || m_activeSlider >= static_cast<int>(m_sliders.size())) return;
    auto &s = m_sliders[m_activeSlider];
    double t = std::clamp((x - kTrackX) / kTrackW, 0.0, 1.0);
    float newVal = s.minVal + static_cast<float>(t) * (s.maxVal - s.minVal);

    if (s.intValue) {
        int iv = static_cast<int>(std::round(newVal));
        if (s.intValue == &m_config->backdrop_fps && iv > 0) iv = std::max(10, iv);
        if (*s.intValue != iv) {
            *s.intValue = iv;
            if (m_onChange) m_onChange(s.layoutChange, s.clockChange, false);
            render();
        }
        return;
    }

    if (std::string(s.unit) == "px") newVal = std::round(newVal);
    if (std::abs(*s.value - newVal) > 1e-4f) {
        *s.value = newVal;
        if (m_onChange) m_onChange(s.layoutChange, s.clockChange, false);
        render();
    }
}

void SettingsWindow::updateColorSvAt(double x, double y) {
    m_sat = static_cast<float>(std::clamp((x - m_svX) / m_svW, 0.0, 1.0));
    m_val = static_cast<float>(std::clamp(1.0 - (y - m_svY) / m_svH, 0.0, 1.0));
    applyHsvToTarget(false);
    render();
}

void SettingsWindow::updateColorHueAt(double x) {
    m_hue = static_cast<float>(std::clamp((x - m_hueX) / m_hueW, 0.0, 1.0) * 360.0);
    applyHsvToTarget(false);
    render();
}

void SettingsWindow::onPointerMotion(double x, double y) {
    bool prevCloseHov = (m_mouseX >= m_width - 38 && m_mouseX <= m_width - 10 && m_mouseY >= 8 && m_mouseY <= 36);
    m_mouseX = x;
    m_mouseY = y;
    bool curCloseHov = (m_mouseX >= m_width - 38 && m_mouseX <= m_width - 10 && m_mouseY >= 8 && m_mouseY <= 36);
    if (m_drag == DragTarget::Slider) {
        updateSliderAt(x);
    } else if (m_drag == DragTarget::ColorSV) {
        updateColorSvAt(x, y);
    } else if (m_drag == DragTarget::ColorHue) {
        updateColorHueAt(x);
    } else if (m_dockTab == kBloomTab && std::abs(y - kPreviewY) <= 47 &&
               std::abs(x - m_width * 0.5) <= kPreviewPitch * 1.5) {
        const int target = std::clamp(int((x - m_width * 0.5) / kPreviewPitch + 1.5), 0, 2);
        if (target != m_previewTarget) {
            m_previewTarget = target;
            render();
        }
    } else if (prevCloseHov != curCloseHov) {
        render();
    }
}

void SettingsWindow::onPointerLeave() {
    m_mouseX = -1.0;
    m_mouseY = -1.0;
}

void SettingsWindow::onPointerButton(uint32_t button, uint32_t state, uint32_t serial, wl_seat *seat) {
    if (button != BTN_LEFT) return;

    if (state == WL_POINTER_BUTTON_STATE_RELEASED) {
        if (m_drag == DragTarget::Slider && m_activeSlider >= 0) {
            bool lay = m_sliders[m_activeSlider].layoutChange;
            bool clk = m_sliders[m_activeSlider].clockChange;
            m_activeSlider = -1;
            m_drag = DragTarget::None;
            if (m_onChange) m_onChange(lay, clk, true);
            render();
        } else if (m_drag == DragTarget::ColorSV || m_drag == DragTarget::ColorHue) {
            m_drag = DragTarget::None;
            applyHsvToTarget(true);
            render();
        }
        return;
    }

    // Close button
    if (m_mouseX >= m_width - 38 && m_mouseX <= m_width - 10 && m_mouseY >= 8 && m_mouseY <= 36) {
        close();
        return;
    }

    // Titlebar drag
    if (m_mouseY < kTopBarH && seat && m_toplevel) {
        xdg_toplevel_move(m_toplevel, seat, serial);
        return;
    }

    if (m_mode == SettingsMode::Dock &&
        m_mouseY >= kTabsY && m_mouseY <= kTabsY + kTabsH &&
        m_mouseX >= kPadX && m_mouseX <= m_width - kPadX) {
        double segW = (m_width - kPadX * 2.0) / kTabCount;
        int idx = std::clamp(static_cast<int>((m_mouseX - kPadX) / segW), 0, kTabCount - 1);
        if (idx != m_dockTab) {
            stopPreview();
            m_dockTab = idx;
            m_drag = DragTarget::None;
            m_activeSlider = -1;
            rebuildControls();
            render();
        }
        return;
    }

    if (m_dockTab == kBloomTab && m_mouseY >= kPresetsY && m_mouseY <= kPresetsY + 36 &&
        m_mouseX >= kPadX && m_mouseX <= m_width - kPadX) {
        const double segment = (m_width - 2 * kPadX) / 3;
        const int idx = std::clamp(int((m_mouseX - kPadX) / segment), 0, 2);
        m_config->bloom = kPresets[idx];
        m_config->hover_bloom = true;
        if (m_onChange) m_onChange(false, false, true);
        render();
        return;
    }

    // Sliders
    for (size_t i = 0; i < m_sliders.size(); ++i) {
        if (std::abs(m_mouseY - m_sliders[i].y) <= 13.0 &&
            m_mouseX >= kTrackX - 10.0 && m_mouseX <= kTrackX + kTrackW + 10.0) {
            m_drag = DragTarget::Slider;
            m_activeSlider = static_cast<int>(i);
            updateSliderAt(m_mouseX);
            return;
        }
    }

    // Dock position buttons
    if (m_posRowY > 0.0 && std::abs(m_mouseY - (m_posRowY + 12.0)) <= 16.0) {
        static const DockPosition kPos[4] = {
            DockPosition::Bottom, DockPosition::Top, DockPosition::Left, DockPosition::Right
        };
        for (int i = 0; i < 4; ++i) {
            double bx = kTrackX + i * 60.0;
            if (m_mouseX >= bx && m_mouseX <= bx + 56.0) {
                m_config->position = kPos[i];
                if (m_onChange) m_onChange(true, false, true);
                render();
                return;
            }
        }
    }

    // iOS 26 Icon mode selector (Оригинал | Оттенок | Стекло)
    if (m_iconModeRowY > 0.0 &&
        m_mouseY >= m_iconModeRowY && m_mouseY <= m_iconModeRowY + 34.0 &&
        m_mouseX >= kPadX && m_mouseX <= m_width - kPadX) {
        double segW = (m_width - kPadX * 2.0) / 3.0;
        int idx = std::clamp(static_cast<int>((m_mouseX - kPadX) / segW), 0, 2);
        if (m_config->icon_tint_mode != idx) {
            m_config->icon_tint_mode = idx;
            if (m_onChange) m_onChange(false, false, true);
            render();
        }
        return;
    }

    // Clock font buttons
    if (m_fontRowY > 0.0 && std::abs(m_mouseY - (m_fontRowY + 12.0)) <= 16.0) {
        for (int i = 0; i < 4; ++i) {
            double bx = kTrackX + i * 60.0;
            if (m_mouseX >= bx && m_mouseX <= bx + 56.0) {
                m_config->clock_font = kClockFonts[i];
                if (m_onChange) m_onChange(false, true, true);
                render();
                return;
            }
        }
    }

    // Clock weight buttons
    if (m_weightRowY > 0.0 && std::abs(m_mouseY - (m_weightRowY + 12.0)) <= 16.0) {
        for (int i = 0; i < 4; ++i) {
            double bx = kTrackX + i * 60.0;
            if (m_mouseX >= bx && m_mouseX <= bx + 56.0) {
                m_config->clock_weight = i;
                if (m_onChange) m_onChange(false, true, true);
                render();
                return;
            }
        }
    }

    // Interactive HSV Color Picker
    if (m_hasColorPicker) {
        if (m_mouseX >= m_svX - 4.0 && m_mouseX <= m_svX + m_svW + 4.0 &&
            m_mouseY >= m_svY - 4.0 && m_mouseY <= m_svY + m_svH + 4.0) {
            m_drag = DragTarget::ColorSV;
            updateColorSvAt(m_mouseX, m_mouseY);
            return;
        }
        if (m_mouseX >= m_hueX - 4.0 && m_mouseX <= m_hueX + m_hueW + 4.0 &&
            m_mouseY >= m_hueY - 6.0 && m_mouseY <= m_hueY + m_hueH + 6.0) {
            m_drag = DragTarget::ColorHue;
            updateColorHueAt(m_mouseX);
            return;
        }
        // 2x4 quick swatches
        const Swatch *sw = (m_mode == SettingsMode::Clock)
                               ? kClockSwatches
                               : ((m_dockTab == 2) ? kIconSwatches : kGlassSwatches);
        for (int i = 0; i < 8; ++i) {
            int col = i % 4;
            int row = i / 4;
            double sx = m_swatchBaseX + col * 38.0;
            double sy = m_swatchBaseY + row * 34.0;
            if (m_mouseX >= sx - 2.0 && m_mouseX <= sx + 30.0 &&
                m_mouseY >= sy - 2.0 && m_mouseY <= sy + 28.0) {
                float *r = nullptr, *g = nullptr, *b = nullptr;
                bool isClock = false;
                getTargetColorPtrs(r, g, b, isClock);
                if (r && g && b) {
                    *r = sw[i].r;
                    *g = sw[i].g;
                    *b = sw[i].b;
                    syncHsvFromTarget();
                    if (isClock) m_config->clock_adaptive_color = false;
                    if (m_onChange) m_onChange(false, isClock, true);
                    render();
                }
                return;
            }
        }
    }

    // Toggles
    for (auto &t : m_toggles) {
        if (std::abs(m_mouseY - t.y) <= 13.0 && m_mouseX >= kPadX && m_mouseX <= m_width - kPadX) {
            *t.value = !(*t.value);
            if (m_onChange) m_onChange(t.layoutChange, t.clockChange, true);
            render();
            return;
        }
    }
}

void SettingsWindow::drawBloomSettings(cairo_t *cr) {
    const auto &cfg = m_config->bloom;
    const auto now = std::chrono::steady_clock::now();
    const float dt = std::clamp(std::chrono::duration<float>(now - m_previewTime).count(), 0.f, 0.033f);
    m_previewTime = now;
    bool moving = false;
    drawRoundedRect(cr, kPadX, 140, m_width - 2 * kPadX, 127, 10);
    auto *background = cairo_pattern_create_linear(0, 140, 0, 267);
    cairo_pattern_add_color_stop_rgb(background, 0, 0.105, 0.13, 0.18);
    cairo_pattern_add_color_stop_rgb(background, 1, 0.055, 0.065, 0.09);
    cairo_set_source(cr, background);
    cairo_fill(cr);
    cairo_pattern_destroy(background);
    for (int i = 0; i < 3; ++i) {
        auto &light = m_previewLight[i];
        stepHoverBloom(light, m_config->hover_bloom && cfg.strength && i == m_previewTarget,
                       dt, moving, cfg.transitionMs);
        if (auto *icon = m_previewIcon(i)) {
            paintDockIcon(cr, icon, m_width * 0.5 + (i - 1) * kPreviewPitch, kPreviewY,
                          64, 64, 1, moving, cfg, light.val);
        }
    }
    const char *hint = !m_config->hover_bloom ? "Подсветка выключена" :
                       !cfg.strength ? "Интенсивность на нуле" : "Проведите курсором по значкам";
    drawCenteredText(cr, hint, m_width * 0.5, 245, "Adwaita Sans 9", 0.80, 0.84, 0.9, 0.82);
    if (moving && !m_previewFrame) {
        static const wl_callback_listener listener = {
            .done = [](void *data, wl_callback *cb, uint32_t) {
                auto *self = static_cast<SettingsWindow *>(data);
                wl_callback_destroy(cb);
                self->m_previewFrame = nullptr;
                self->render();
            }
        };
        m_previewFrame = wl_surface_frame(m_surface);
        wl_callback_add_listener(m_previewFrame, &listener, this);
    }

    drawText(cr, "Чем выше порог, тем меньше участков излучают свет.",
             kPadX, 451, "Adwaita Sans 9", 0.72, 0.76, 0.82, 0.85);
    drawText(cr, "Готовые варианты", kPadX, 492, "Adwaita Sans Medium 9.5", 0.90, 0.91, 0.94, 1);
    const double segment = (m_width - 2 * kPadX) / 3;
    drawRoundedRect(cr, kPadX, kPresetsY, 3 * segment, 36, 7);
    cairo_set_source_rgba(cr, 1, 1, 1, 0.045);
    cairo_fill(cr);
    for (int i = 0; i < 3; ++i) {
        const bool active = m_config->hover_bloom && cfg == kPresets[i];
        const double x = kPadX + segment * i;
        if (active) {
            drawRoundedRect(cr, x + 2, kPresetsY + 2, segment - 4, 32, 5);
            cairo_set_source_rgba(cr, 1, 1, 1, 0.14);
            cairo_fill(cr);
        }
        drawCenteredText(cr, kPresetNames[i], x + segment / 2, kPresetsY + 18,
                         "Adwaita Sans 9.5", 0.94, 0.95, 0.97, active ? 1 : 0.76);
    }
}

void SettingsWindow::render() {
    if (!m_surface || !m_configured || !m_shm || !m_config) return;

    ShmBuffer &buf = m_buffers[m_bufIdx];
    m_bufIdx = 1 - m_bufIdx;
    if (!buf.allocate(m_shm, m_width, m_height)) return;

    cairo_t *cr = cairo_create(buf.surface);
    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    cairo_set_source_rgba(cr, 0, 0, 0, 0);
    cairo_paint(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_OVER);

    // Clean native dark window body (crisp 8px radius, no inflated corners)
    drawRoundedRect(cr, 0.5, 0.5, m_width - 1.0, m_height - 1.0, 8.0);
    cairo_set_source_rgba(cr, 0.115, 0.12, 0.128, 0.98);
    cairo_fill_preserve(cr);
    cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.08);
    cairo_set_line_width(cr, 1.0);
    cairo_stroke(cr);

    // Title
    const char *title = (m_mode == SettingsMode::Dock) ? "Настройки дока" : "Настройки часов";
    drawText(cr, title, kPadX, 23.0, "Adwaita Sans SemiBold 11.5", 0.94, 0.95, 0.97, 0.96);

    // Close button with crisp native hover highlight
    double closeX = m_width - 24.0, closeY = 22.0;
    bool closeHov = (m_mouseX >= m_width - 38 && m_mouseX <= m_width - 10 && m_mouseY >= 8 && m_mouseY <= 36);
    if (closeHov) {
        drawRoundedRect(cr, m_width - 36.0, 10.0, 24.0, 24.0, 5.0);
        cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.10);
        cairo_fill(cr);
    }
    cairo_set_source_rgba(cr, 0.82, 0.83, 0.86, closeHov ? 0.98 : 0.72);
    cairo_set_line_width(cr, 1.45);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_move_to(cr, closeX - 4.5, closeY - 4.5);
    cairo_line_to(cr, closeX + 4.5, closeY + 4.5);
    cairo_move_to(cr, closeX + 4.5, closeY - 4.5);
    cairo_line_to(cr, closeX - 4.5, closeY + 4.5);
    cairo_stroke(cr);

    if (m_mode == SettingsMode::Dock) {
        double segTotalW = m_width - kPadX * 2.0;
        double segW = segTotalW / kTabCount;
        drawRoundedRect(cr, kPadX, kTabsY, segTotalW, kTabsH, 6.0);
        cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.045);
        cairo_fill(cr);

        static const char *kTabNames[kTabCount] = {"Док", "Стекло", "Иконки", "Блум"};
        for (int i = 0; i < kTabCount; ++i) {
            double sx = kPadX + i * segW;
            if (i == m_dockTab) {
                drawRoundedRect(cr, sx + 2.0, kTabsY + 2.0, segW - 4.0, kTabsH - 4.0, 5.0);
                cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.14);
                cairo_fill(cr);
            }
            drawCenteredText(cr, kTabNames[i], sx + segW * 0.5, kTabsY + kTabsH * 0.5,
                             i == m_dockTab ? "Adwaita Sans Medium 9.5" : "Adwaita Sans 9.5",
                             0.94, 0.95, 0.97, i == m_dockTab ? 0.98 : 0.62);
        }
    }

    if (m_dockTab == kBloomTab) drawBloomSettings(cr);
    if (m_iconModeRowY > 0.0) {
        double segTotalW = m_width - kPadX * 2.0;
        double segW = segTotalW / 3.0;
        drawRoundedRect(cr, kPadX, m_iconModeRowY, segTotalW, 32.0, 6.0);
        cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.045);
        cairo_fill(cr);

        static const char *kModeNames[3] = {"Оригинал", "Оттенок", "Стекло"};
        for (int i = 0; i < 3; ++i) {
            double sx = kPadX + i * segW;
            bool active = (m_config->icon_tint_mode == i);
            if (active) {
                drawRoundedRect(cr, sx + 2.0, m_iconModeRowY + 2.0, segW - 4.0, 28.0, 5.0);
                cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.15);
                cairo_fill(cr);
            }
            drawCenteredText(cr, kModeNames[i], sx + segW * 0.5, m_iconModeRowY + 16.0,
                             active ? "Adwaita Sans Medium 9.5" : "Adwaita Sans 9.5",
                             0.94, 0.95, 0.97, active ? 0.98 : 0.64);
        }
    }

    // Sliders
    for (size_t i = 0; i < m_sliders.size(); ++i) {
        const auto &s = m_sliders[i];
        drawText(cr, s.label.c_str(), kPadX, s.y, "Adwaita Sans 9.5", 0.88, 0.89, 0.92, 0.92);

        float curVal = s.intValue ? static_cast<float>(*s.intValue) : *s.value;
        double frac = std::clamp(double(curVal - s.minVal) / double(s.maxVal - s.minVal), 0.0, 1.0);

        drawRoundedRect(cr, kTrackX, s.y - 2.0, kTrackW, 4.0, 2.0);
        cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.13);
        cairo_fill(cr);

        if (frac > 0.005) {
            drawRoundedRect(cr, kTrackX, s.y - 2.0, std::max(4.0, kTrackW * frac), 4.0, 2.0);
            cairo_set_source_rgba(cr, 0.88, 0.90, 0.94, 0.72);
            cairo_fill(cr);
        }

        double kx = kTrackX + kTrackW * frac;
        cairo_arc(cr, kx, s.y, (m_drag == DragTarget::Slider && static_cast<int>(i) == m_activeSlider) ? 7.0 : 6.0, 0, 2 * M_PI);
        cairo_set_source_rgba(cr, 0.95, 0.96, 0.98, 0.98);
        cairo_fill(cr);

        char valBuf[32];
        if (s.intValue) {
            if (s.intValue == &m_config->backdrop_fps && *s.intValue <= 0) std::snprintf(valBuf, sizeof(valBuf), "Авто");
            else std::snprintf(valBuf, sizeof(valBuf), "%d%s", *s.intValue, s.unit);
        } else if (std::string(s.unit) == "%") {
            std::snprintf(valBuf, sizeof(valBuf), "%d%%", static_cast<int>(std::round(curVal * 100.0f)));
        } else if (std::string(s.unit) == "x") {
            std::snprintf(valBuf, sizeof(valBuf), "%.2fx", curVal);
        } else {
            std::snprintf(valBuf, sizeof(valBuf), "%d%s", static_cast<int>(std::round(curVal)), s.unit);
        }
        drawText(cr, valBuf, kTrackX + kTrackW + 6.0, s.y, "Adwaita Sans 9", 0.72, 0.74, 0.78, 0.88, true, 54.0);
    }

    // Position row
    if (m_posRowY > 0.0) {
        cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.08);
        cairo_rectangle(cr, kPadX, m_posRowY + 38.0, m_width - 2 * kPadX, 1.0);
        cairo_fill(cr);
        drawText(cr, "Положение", kPadX, m_posRowY + 12.0, "Adwaita Sans 9.5", 0.88, 0.89, 0.92, 0.92);
        static const char *kPosLabels[4] = {"Снизу", "Сверху", "Слева", "Справа"};
        static const DockPosition kPosVals[4] = {
            DockPosition::Bottom, DockPosition::Top, DockPosition::Left, DockPosition::Right
        };
        for (int i = 0; i < 4; ++i) {
            double bx = kTrackX + i * 60.0;
            bool active = (m_config->position == kPosVals[i]);
            drawRoundedRect(cr, bx, m_posRowY, 56.0, 24.0, 6.0);
            cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, active ? 0.16 : 0.05);
            cairo_fill(cr);
            drawCenteredText(cr, kPosLabels[i], bx + 28.0, m_posRowY + 12.0,
                             active ? "Adwaita Sans Medium 8.5" : "Adwaita Sans 8.5",
                             0.94, 0.95, 0.97, active ? 0.98 : 0.65);
        }
    }

    // Clock font row
    if (m_fontRowY > 0.0) {
        drawText(cr, "Шрифт", kPadX, m_fontRowY + 12.0, "Adwaita Sans 9.5", 0.88, 0.89, 0.92, 0.92);
        static const char *kFontShort[4] = {"Manrope", "Monts.", "Rubik", "Comf."};
        for (int i = 0; i < 4; ++i) {
            double bx = kTrackX + i * 60.0;
            bool active = (m_config->clock_font == kClockFonts[i]);
            drawRoundedRect(cr, bx, m_fontRowY, 56.0, 24.0, 6.0);
            cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, active ? 0.16 : 0.05);
            cairo_fill(cr);
            drawCenteredText(cr, kFontShort[i], bx + 28.0, m_fontRowY + 12.0,
                             active ? "Adwaita Sans Medium 8.2" : "Adwaita Sans 8.2",
                             0.94, 0.95, 0.97, active ? 0.98 : 0.65);
        }
    }

    // Clock weight row
    if (m_weightRowY > 0.0) {
        drawText(cr, "Насыщенность", kPadX, m_weightRowY + 12.0, "Adwaita Sans 9.5", 0.88, 0.89, 0.92, 0.92);
        static const char *kWeightShort[4] = {"Тонкий", "Обычн.", "Средн.", "Жирн."};
        for (int i = 0; i < 4; ++i) {
            double bx = kTrackX + i * 60.0;
            bool active = (m_config->clock_weight == i);
            drawRoundedRect(cr, bx, m_weightRowY, 56.0, 24.0, 6.0);
            cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, active ? 0.16 : 0.05);
            cairo_fill(cr);
            drawCenteredText(cr, kWeightShort[i], bx + 28.0, m_weightRowY + 12.0,
                             active ? "Adwaita Sans Medium 8.0" : "Adwaita Sans 8.0",
                             0.94, 0.95, 0.97, active ? 0.98 : 0.65);
        }
    }

    // Toggles
    for (const auto &t : m_toggles) {
        drawText(cr, t.label.c_str(), kPadX, t.y, "Adwaita Sans 9.5", 0.88, 0.89, 0.92, 0.92);
        bool on = *t.value;
        double sx = m_width - kPadX - 36.0;
        double sy = t.y - 9.0;
        drawRoundedRect(cr, sx, sy, 36.0, 18.0, 9.0);
        cairo_set_source_rgba(cr, on ? 0.82 : 1.0, on ? 0.85 : 1.0, on ? 0.90 : 1.0, on ? 0.45 : 0.13);
        cairo_fill(cr);

        double thumbX = on ? (sx + 27.0) : (sx + 9.0);
        cairo_arc(cr, thumbX, t.y, 6.5, 0, 2 * M_PI);
        cairo_set_source_rgba(cr, 0.96, 0.97, 0.99, on ? 0.98 : 0.72);
        cairo_fill(cr);
    }

    // Interactive HSV Color Picker section (separated by a clean hairline divider — zero box-in-box nesting)
    if (m_hasColorPicker) {
        cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.08);
        cairo_set_line_width(cr, 1.0);
        cairo_move_to(cr, kPadX, m_cpCardY);
        cairo_line_to(cr, m_width - kPadX, m_cpCardY);
        cairo_stroke(cr);

        // 1. 2D Saturation-Value gradient square
        ensureSvSurface();
        if (m_svSurface) {
            cairo_save(cr);
            drawRoundedRect(cr, m_svX, m_svY, m_svW, m_svH, 5.0);
            cairo_clip(cr);
            cairo_set_source_surface(cr, m_svSurface, m_svX, m_svY);
            cairo_paint(cr);
            cairo_restore(cr);

            drawRoundedRect(cr, m_svX, m_svY, m_svW, m_svH, 5.0);
            cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.14);
            cairo_set_line_width(cr, 1.0);
            cairo_stroke(cr);

            // Draggable crosshair marker
            double mx = m_svX + m_sat * m_svW;
            double my = m_svY + (1.0 - m_val) * m_svH;
            cairo_arc(cr, mx, my, 5.8, 0, 2 * M_PI);
            cairo_set_source_rgba(cr, 0.0, 0.0, 0.0, 0.55);
            cairo_set_line_width(cr, 2.0);
            cairo_stroke(cr);
            cairo_arc(cr, mx, my, 5.0, 0, 2 * M_PI);
            cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.96);
            cairo_set_line_width(cr, 1.5);
            cairo_stroke(cr);
        }

        // 2. Smooth Hue rainbow slider bar
        {
            cairo_save(cr);
            drawRoundedRect(cr, m_hueX, m_hueY, m_hueW, m_hueH, 5.0);
            cairo_clip(cr);
            cairo_pattern_t *pat = cairo_pattern_create_linear(m_hueX, 0, m_hueX + m_hueW, 0);
            cairo_pattern_add_color_stop_rgb(pat, 0.0 / 6.0, 1.0, 0.0, 0.0);
            cairo_pattern_add_color_stop_rgb(pat, 1.0 / 6.0, 1.0, 1.0, 0.0);
            cairo_pattern_add_color_stop_rgb(pat, 2.0 / 6.0, 0.0, 1.0, 0.0);
            cairo_pattern_add_color_stop_rgb(pat, 3.0 / 6.0, 0.0, 1.0, 1.0);
            cairo_pattern_add_color_stop_rgb(pat, 4.0 / 6.0, 0.0, 0.0, 1.0);
            cairo_pattern_add_color_stop_rgb(pat, 5.0 / 6.0, 1.0, 0.0, 1.0);
            cairo_pattern_add_color_stop_rgb(pat, 6.0 / 6.0, 1.0, 0.0, 0.0);
            cairo_set_source(cr, pat);
            cairo_paint(cr);
            cairo_pattern_destroy(pat);
            cairo_restore(cr);

            drawRoundedRect(cr, m_hueX, m_hueY, m_hueW, m_hueH, 5.0);
            cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.14);
            cairo_set_line_width(cr, 1.0);
            cairo_stroke(cr);

            double hx = m_hueX + std::clamp(double(m_hue) / 360.0, 0.0, 1.0) * m_hueW;
            double hy = m_hueY + m_hueH * 0.5;
            cairo_arc(cr, hx, hy, 6.2, 0, 2 * M_PI);
            cairo_set_source_rgba(cr, 0.0, 0.0, 0.0, 0.45);
            cairo_fill(cr);
            cairo_arc(cr, hx, hy, 5.0, 0, 2 * M_PI);
            cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.96);
            cairo_fill(cr);
        }

        // 3. Right side: Live preview swatch + HEX/RGB readout + 8 quick presets
        float crR = 1.0f, crG = 1.0f, crB = 1.0f;
        float *pr = nullptr, *pg = nullptr, *pb = nullptr;
        bool isClock = false;
        getTargetColorPtrs(pr, pg, pb, isClock);
        if (pr && pg && pb) {
            crR = *pr; crG = *pg; crB = *pb;
        }
        int r8 = static_cast<int>(std::round(std::clamp(crR, 0.0f, 1.0f) * 255.0f));
        int g8 = static_cast<int>(std::round(std::clamp(crG, 0.0f, 1.0f) * 255.0f));
        int b8 = static_cast<int>(std::round(std::clamp(crB, 0.0f, 1.0f) * 255.0f));

        double pvX = m_swatchBaseX;
        double pvY = m_svY;
        drawRoundedRect(cr, pvX, pvY, 42.0, 42.0, 5.0);
        cairo_set_source_rgba(cr, crR, crG, crB, 1.0);
        cairo_fill_preserve(cr);
        cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.22);
        cairo_set_line_width(cr, 1.0);
        cairo_stroke(cr);

        char hexBuf[16];
        std::snprintf(hexBuf, sizeof(hexBuf), "#%02X%02X%02X", r8, g8, b8);
        drawText(cr, hexBuf, pvX + 52.0, pvY + 13.0, "Adwaita Sans Medium 10", 0.94, 0.95, 0.97, 0.96);

        char rgbBuf[32];
        std::snprintf(rgbBuf, sizeof(rgbBuf), "%d, %d, %d", r8, g8, b8);
        drawText(cr, rgbBuf, pvX + 52.0, pvY + 30.0, "Adwaita Sans 8.5", 0.68, 0.70, 0.74, 0.84);

        const Swatch *sw = (m_mode == SettingsMode::Clock)
                               ? kClockSwatches
                               : ((m_dockTab == 2) ? kIconSwatches : kGlassSwatches);
        for (int i = 0; i < 8; ++i) {
            int col = i % 4;
            int row = i / 4;
            double sx = m_swatchBaseX + col * 38.0;
            double sy = m_swatchBaseY + row * 34.0;
            bool sel = (std::abs(crR - sw[i].r) < 0.03f &&
                        std::abs(crG - sw[i].g) < 0.03f &&
                        std::abs(crB - sw[i].b) < 0.03f);
            drawRoundedRect(cr, sx, sy, 28.0, 24.0, 4.0);
            cairo_set_source_rgba(cr, sw[i].r, sw[i].g, sw[i].b, 1.0);
            cairo_fill_preserve(cr);
            cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, sel ? 0.92 : 0.16);
            cairo_set_line_width(cr, sel ? 1.8 : 1.0);
            cairo_stroke(cr);
        }
    }

    cairo_destroy(cr);
    wl_surface_attach(m_surface, buf.buffer, 0, 0);
    wl_surface_damage_buffer(m_surface, 0, 0, m_width, m_height);
    wl_surface_commit(m_surface);
}

} // namespace liquiddock
