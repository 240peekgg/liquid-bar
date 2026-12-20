#include "icon_art.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cmath>

namespace liquiddock {
namespace {
constexpr int size = 64;
constexpr int core = size / 2;
using Pixels = std::array<uint32_t, size * size>;

// Sliding sums, transposed on output for the next pass. Samples outside are black.
void blur(const Pixels &src, Pixels &dst, int radius) {
    const unsigned divisor = radius * 2 + 1;
    for (int y = 0; y < size; ++y) {
        const auto *line = src.data() + y * size;
        unsigned a = 0, r = 0, g = 0, b = 0;
        for (int x = -radius; x < size; ++x) {
            uint32_t in = x + radius < size ? line[x + radius] : 0;
            uint32_t out = x > radius ? line[x - radius - 1] : 0;
            a += (in >> 24) - (out >> 24);
            r += ((in >> 16) & 255) - ((out >> 16) & 255);
            g += ((in >> 8) & 255) - ((out >> 8) & 255);
            b += (in & 255) - (out & 255);
            if (x >= 0) dst[x * size + y] = (a / divisor << 24) | (r / divisor << 16)
                                            | (g / divisor << 8) | (b / divisor);
        }
    }
}

uint32_t brightPass(uint32_t argb, float threshold) {
    unsigned a = argb >> 24;
    if (!a) return 0;
    unsigned r = (argb >> 16) & 255, g = (argb >> 8) & 255, b = argb & 255;
    // A soft knee preserves saturated highlights. Work on unassociated brightness
    // but keep the output premultiplied so transparent pixels never emit light.
    float luma = (0.213f*r + 0.715f*g + 0.072f*b);
    float intensity = (0.55f * luma + 0.45f * std::max({r, g, b})) / a;
    float t = std::clamp((intensity - threshold) / std::min(0.49f, 1.f - threshold), 0.f, 1.f);
    float k = t * t * (3.f - 2.f * t);
    // Peak opacity makes neutral light use the screen blend equation with
    // Cairo's fast premultiplied OVER. Darker light does not leave a grey veil.
    unsigned peak = std::max({r, g, b});
    return (unsigned(peak * k) << 24) | (unsigned(r * k) << 16)
           | (unsigned(g * k) << 8) | unsigned(b * k);
}
} // namespace

IconArt::IconArt(cairo_surface_t *source) {
    cairo_surface_flush(source);
    auto *data = cairo_image_surface_get_data(source);
    int w = cairo_image_surface_get_width(source), h = cairo_image_surface_get_height(source);
    int stride = cairo_image_surface_get_stride(source);
    int left = w, top = h, right = 0, bottom = 0;
    for (int y = 0; y < h; ++y) {
        auto *line = reinterpret_cast<const uint32_t *>(data + y * stride);
        for (int x = 0; x < w; ++x) {
            if ((line[x] >> 24) < 56) continue;
            left = std::min(left, x);
            right = std::max(right, x + 1);
            top = std::min(top, y);
            bottom = std::max(bottom, y + 1);
        }
    }
    centerX = (left + right) * 0.5;
    centerY = (top + bottom) * 0.5;
    span = std::max({double(right-left), double(bottom-top), std::max(w,h) * 0.70});
    if (right > left && bottom > top) {
        widthRatio = (right - left) / span;
        heightRatio = (bottom - top) / span;
    }
}

IconArt *iconArt(cairo_surface_t *source) {
    if (cairo_surface_status(source) != CAIRO_STATUS_SUCCESS ||
        cairo_image_surface_get_width(source) <= 0 || cairo_image_surface_get_height(source) <= 0)
        return nullptr;
    static cairo_user_data_key_t key;
    auto *art = static_cast<IconArt *>(cairo_surface_get_user_data(source, &key));
    if (art) return art;
    art = new IconArt(source);
    if (cairo_surface_set_user_data(source, &key, art, [](void *p) { delete static_cast<IconArt *>(p); })
        == CAIRO_STATUS_SUCCESS) return art;
    delete art;
    return nullptr;
}

cairo_surface_t *IconArt::highlights(cairo_surface_t *source, const BloomConfig &cfg) {
    if (bloom && cachedRadius == cfg.radius && cachedThreshold == cfg.threshold) return bloom;
    cachedRadius = cfg.radius;
    cachedThreshold = cfg.threshold;
    if (!bloom) bloom = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, size, size);
    if (cairo_surface_status(bloom) != CAIRO_STATUS_SUCCESS) {
        cairo_surface_destroy(bloom);
        bloom = nullptr;
        return nullptr;
    }
    cairo_t *cr = cairo_create(bloom);
    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    cairo_translate(cr, size * 0.5, size * 0.5);
    cairo_scale(cr, core / span, core / span);
    cairo_set_source_surface(cr, source, -centerX, -centerY);
    cairo_paint(cr);
    cairo_destroy(cr);
    cairo_surface_flush(bloom);
    auto *out = reinterpret_cast<uint32_t *>(cairo_image_surface_get_data(bloom));
    Pixels light, scratch;
    std::transform(out, out + light.size(), light.begin(), [threshold = cfg.threshold * 0.01f](uint32_t pixel) {
        return brightPass(pixel, threshold);
    });
    // Mix a small, sharp scatter with two progressively broader scales.
    const int radii[] = {1, std::max(1, cfg.radius / 2), cfg.radius};
    for (int layer = 0; layer < 3; ++layer) {
        int radius = radii[layer];
        for (int pass = 0; pass < 2; ++pass) {
            blur(light, scratch, radius);
            blur(scratch, light, radius);
        }
        for (size_t i = 0; i < light.size(); ++i) {
            auto half = (light[i] >> 1) & 0x7f7f7f7fu;
            auto quarter = (half >> 1) & 0x3f3f3f3fu;
            if (layer == 0) out[i] = quarter;
            else out[i] += layer == 1 ? half : quarter;
        }
    }
    cairo_surface_mark_dirty(bloom);
    return bloom;
}

void paintDockIcon(cairo_t *cr, cairo_surface_t *icon, double drawCx, double drawCy,
                   double visW, double visH, double itemAlpha, bool moving,
                   const BloomConfig &cfg, float intensity) {
    if (auto *art = iconArt(icon)) {
        const double width = visW * iconFill, height = visH * iconFill;
        // Keep both paints local. An integer clip avoids rasterizing a mask
        // for fractional coordinates on every animated frame.
        auto paint = [&](cairo_surface_t *surface, double cx, double cy, double span,
                         double alpha, cairo_filter_t filter) {
            const double sx = width / span, sy = height / span;
            const double x = drawCx - cx * sx, y = drawCy - cy * sy;
            const double left = std::floor(x) - 1, top = std::floor(y) - 1;
            cairo_save(cr);
            cairo_rectangle(cr, left, top,
                            std::ceil(x + cairo_image_surface_get_width(surface) * sx) + 1 - left,
                            std::ceil(y + cairo_image_surface_get_height(surface) * sy) + 1 - top);
            cairo_clip(cr);
            cairo_translate(cr, x, y);
            cairo_scale(cr, sx, sy);
            cairo_set_source_surface(cr, surface, 0, 0);
            cairo_pattern_set_filter(cairo_get_source(cr), filter);
            cairo_paint_with_alpha(cr, alpha);
            cairo_restore(cr);
        };
        paint(icon, art->centerX, art->centerY, art->span, itemAlpha,
              moving ? CAIRO_FILTER_GOOD : CAIRO_FILTER_BEST);
        if (cfg.strength && intensity > 0.015f) {
            if (auto *light = art->highlights(icon, cfg)) {
                const double core = cairo_image_surface_get_width(light) * 0.5;
                paint(light, core, core, core, itemAlpha * intensity * cfg.strength * 0.01, CAIRO_FILTER_BILINEAR);
            }
        }
    }
}

} // namespace liquiddock
