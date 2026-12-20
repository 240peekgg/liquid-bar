#pragma once

#include "config.h"
#include <cairo.h>

namespace liquiddock {

// Thin transparent borders keep the painted edges clear of the indicator rail.
inline constexpr float iconFill = 0.90f;

// End margins refer to the visible artwork. Subtract the extra transparent
// area of a narrow or magnified icon without changing the inter-icon pitch.
inline float iconEndInset(float padding, float base, float size, float ratio) {
    const float normalBorder = base * (1.f - iconFill) * 0.5f;
    const float actualBorder = size * (1.f - iconFill * ratio) * 0.5f;
    return padding + normalBorder - actualBorder;
}

struct IconArt {
    double centerX, centerY, span;
    float widthRatio = 1.f, heightRatio = 1.f;
    cairo_surface_t *bloom = nullptr;
    int cachedRadius = 0, cachedThreshold = -1;
    ~IconArt() { if (bloom) cairo_surface_destroy(bloom); }
    IconArt(const IconArt &) = delete;
    IconArt &operator=(const IconArt &) = delete;
    explicit IconArt(cairo_surface_t *source);
    cairo_surface_t *highlights(cairo_surface_t *source, const BloomConfig &cfg = {});
};

// Attached to the source surface, so eviction and tint changes drop both caches.
IconArt *iconArt(cairo_surface_t *source);

void paintDockIcon(cairo_t *cr, cairo_surface_t *icon, double drawCx, double drawCy,
                   double visW, double visH, double alpha, bool moving,
                   const BloomConfig &cfg, float intensity);

} // namespace liquiddock
