#include "icon_art.h"
#include "config.h"

#include <cassert>
#include <cstdint>
#include <cstdlib>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>

using namespace liquiddock;

static uint32_t pixel(cairo_surface_t *image, int x, int y) {
    cairo_surface_flush(image);
    auto *row = cairo_image_surface_get_data(image) + y * cairo_image_surface_get_stride(image);
    return reinterpret_cast<uint32_t *>(row)[x];
}

int main() {
    // Uneven transparent borders and a faint shadow must not shift the optical center.
    auto *source = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 128, 128);
    auto *cr = cairo_create(source);
    cairo_set_source_rgba(cr, 0, 0, 0, 0.1);
    cairo_paint(cr);
    cairo_set_source_rgb(cr, 0.12, 0.12, 0.12);
    cairo_rectangle(cr, 6, 24, 100, 80);
    cairo_fill(cr);
    cairo_set_source_rgb(cr, 1, 0.6, 0);
    cairo_rectangle(cr, 6, 36, 36, 56);
    cairo_fill(cr);
    cairo_destroy(cr);

    auto *art = iconArt(source);
    assert(art && art->centerX == 56 && art->centerY == 64 && art->span == 100);
    assert(art == iconArt(source) && !art->bloom);
    assert(art->widthRatio == 1.f && art->heightRatio == 0.8f);
    DockConfig defaults;
    assert(defaults.padding_x == defaults.padding_y);
    for (float base : {28.f, 46.f, 76.f}) {
        for (float zoom : {1.f, 1.41f, 1.85f}) {
            for (float ratio : {art->widthRatio, art->heightRatio, 0.55f}) {
                float size = base * zoom;
                float inset = iconEndInset(defaults.padding_x, base, size, ratio);
                float visibleGap = inset + size * 0.5f - size * ratio * iconFill * 0.5f;
                float crossGap = defaults.padding_y + base * (1.f - iconFill) * 0.5f;
                assert(std::abs(visibleGap - crossGap) < 0.0001f);
            }
        }
    }
    auto *light = art->highlights(source);
    assert(light && light == art->highlights(source));
    const int mid = cairo_image_surface_get_width(light) / 2;
    uint32_t spill = pixel(light, mid / 2 - 2, mid);
    assert((spill >> 24) > 0);
    assert(((spill >> 16) & 255) > ((spill >> 8) & 255));
    assert((spill & 255) == 0);
    assert(pixel(light, mid + mid / 2, mid) == 0);
    assert(pixel(light, 0, 0) == 0);
    BloomConfig profile;
    profile.radius = 1;
    assert(art->highlights(source, profile) == light);
    assert(pixel(light, mid / 2 - 2, mid) != spill);
    profile.threshold = 90;
    assert(art->highlights(source, profile) == light);
    assert(pixel(light, mid / 2 - 2, mid) == 0);
    art->highlights(source);
    assert(pixel(light, mid / 2 - 2, mid) == spill);
    cairo_surface_destroy(source);

    // A dark opaque icon should not receive a generic silhouette.
    source = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 128, 128);
    cr = cairo_create(source);
    cairo_set_source_rgb(cr, 0.18, 0.18, 0.18);
    cairo_paint(cr);
    cairo_destroy(cr);
    light = iconArt(source)->highlights(source);
    for (int y = 0; y < cairo_image_surface_get_height(light); ++y)
        for (int x = 0; x < cairo_image_surface_get_width(light); ++x)
            assert(pixel(light, x, y) == 0);
    cairo_surface_destroy(source);

    char dir[] = "/tmp/liquid-dock-art-XXXXXX";
    assert(mkdtemp(dir) && setenv("XDG_CONFIG_HOME", dir, 1) == 0);
    DockConfig config;
    assert(config.hover_bloom);
    config.hover_bloom = false;
    assert(saveConfig(config) && !loadConfig().hover_bloom);
    config.hover_bloom = true;
    assert(saveConfig(config) && loadConfig().hover_bloom);
    config.bloom = {95, 4, 17, 350};
    assert(saveConfig(config) && loadConfig().bloom == config.bloom);
    std::ofstream(configFilePath()) << "[dock]\nbloom_strength = -1\nbloom_radius = 99\n"
                                     "bloom_threshold = 777\nbloom_transition_ms = 9\n";
    assert(loadConfig().bloom == (BloomConfig{0, 8, 90, 80}));
    std::filesystem::remove_all(dir);
    std::cout << "Icon alignment, highlight isolation, caching and persistence passed\n";
}
