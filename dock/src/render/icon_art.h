#pragma once

#include <cairo.h>

namespace liquiddock {

// Thin transparent borders keep the painted edges clear of the indicator rail.
inline constexpr float iconFill = 0.90f;

struct IconArt {
    double centerX, centerY, span;
    cairo_surface_t *bloom = nullptr;
    ~IconArt() { if (bloom) cairo_surface_destroy(bloom); }
    IconArt(const IconArt &) = delete;
    IconArt &operator=(const IconArt &) = delete;
    explicit IconArt(cairo_surface_t *source);
    cairo_surface_t *highlights(cairo_surface_t *source);
};

// Attached to the source surface, so eviction and tint changes drop both caches.
IconArt *iconArt(cairo_surface_t *source);

} // namespace liquiddock
