#pragma once

#include <cairo.h>
#include <pango/pangocairo.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <unordered_map>

namespace liquiddock {

inline constexpr double kMenuRowH = 28.0;
inline constexpr double kMenuSepH = 9.0;
inline constexpr double kMenuPadY = 6.0;
inline constexpr double kMenuWidth = 196.0;
inline constexpr double kMaxMenuHeight = 2 * kMenuPadY + 6 * kMenuRowH + 2 * kMenuSepH;

inline std::string truncateUtf8Label(const std::string &s, size_t maxChars = 42) {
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

inline void drawRoundedRect(cairo_t *cr, double x, double y, double w, double h, double r) {
    r = std::min(r, std::min(w, h) * 0.5);
    cairo_new_sub_path(cr);
    cairo_arc(cr, x + w - r, y + r, r, -M_PI / 2, 0);
    cairo_arc(cr, x + w - r, y + h - r, r, 0, M_PI / 2);
    cairo_arc(cr, x + r, y + h - r, r, M_PI / 2, M_PI);
    cairo_arc(cr, x + r, y + r, r, M_PI, 3 * M_PI / 2);
    cairo_close_path(cr);
}

inline const cairo_font_options_t *cachedDockFontOptions() {
    static cairo_font_options_t *fo = []() {
        auto *o = cairo_font_options_create();
        cairo_font_options_set_antialias(o, CAIRO_ANTIALIAS_GRAY);
        cairo_font_options_set_hint_style(o, CAIRO_HINT_STYLE_SLIGHT);
        return o;
    }();
    return fo;
}

inline const PangoFontDescription *cachedDockFontDesc(const char *fontDesc) {
    static std::unordered_map<std::string, PangoFontDescription *> cache;
    auto it = cache.find(fontDesc);
    if (it != cache.end()) return it->second;
    PangoFontDescription *fd = pango_font_description_from_string(fontDesc);
    cache.emplace(fontDesc, fd);
    return fd;
}

inline void drawPangoText(cairo_t *cr, const char *text, double x, double y,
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

inline void measurePangoText(cairo_t *cr, const char *text, const char *fontDesc, int &w, int &h) {
    PangoLayout *layout = pango_cairo_create_layout(cr);
    pango_layout_set_font_description(layout, cachedDockFontDesc(fontDesc));
    pango_layout_set_text(layout, text, -1);
    pango_layout_get_pixel_size(layout, &w, &h);
    g_object_unref(layout);
}

inline cairo_surface_t *createIos26TintedSurface(cairo_surface_t *src, int mode,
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

inline void drawSearchLauncherIcon(cairo_t *cr, double cx, double cy, double size, double alpha,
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

} // namespace liquiddock
