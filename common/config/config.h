#pragma once

#include "glass_state.h"

#include <string>
#include <vector>

namespace liquiddock {

enum class DockPosition {
    Bottom,
    Top,
    Left,
    Right
};

struct BloomConfig {
    int strength = 72;
    int radius = 6;
    int threshold = 36;
    int transitionMs = 210;
    bool operator==(const BloomConfig &) const = default;
};

struct DockConfig {
    // Dock Layout & Behavior
    DockPosition position = DockPosition::Bottom;
    std::string output_name; // empty = auto-select primary monitor, or e.g. "DP-2", "HDMI-A-1", "0"
    float icon_size = 46.0f;
    float icon_spacing = 9.0f;
    float padding_x = 8.0f;
    float padding_y = 8.0f;
    float margin_edge = 8.0f;
    float magnification = 1.42f;
    float magnification_radius = 120.0f;
    bool auto_hide = false;
    bool hide_on_fullscreen = true;
    bool dodge_maximized = true;
    bool show_tooltips = true;
    bool show_indicators = true;
    bool hover_bloom = true;
    BloomConfig bloom;

    // Performance
    int backdrop_fps = 0; // 0 = native monitor refresh rate (VSync), or manual 10..360 FPS

    // Liquid Glass Optics (edge-focused refraction from almazium glass.glsl)
    bool glass_enabled = true;
    bool snow_enabled = true;          // Procedural shader snowdrifts along dock top edge
    float corner_radius = 22.0f;
    float bevel_width = 14.0f;         // Focused at the glass edge, keeping center clean
    float refraction_strength = 0.88f; // Crisp edge lens magnification
    float blur_radius = 9.0f;
    float frost = 0.45f;
    float dispersion = 0.58f;
    float tint_r = 0.92f;
    float tint_g = 0.95f;
    float tint_b = 1.00f;
    float tint_a = 0.12f;
    float rim_intensity = 1.10f;

    // Dock Icon Recolor (iOS 26 style — applies strictly to dock bar icons)
    int icon_tint_mode = 0;            // 0 = Оригинал, 1 = Оттенок (iOS 26 Tinted), 2 = Стекло (iOS 26 Clear)
    float icon_tint_r = 0.48f;
    float icon_tint_g = 0.76f;
    float icon_tint_b = 1.00f;
    float icon_tint_strength = 1.00f;  // 0.0..1.0 (saturation/intensity, zero original hue bleed)

    // Desktop Clock & Date Widget (above center, over wallpaper, no liquid glass)
    bool clock_enabled = true;
    std::string clock_font = "Manrope";
    int clock_weight = 2;              // 0=Light, 1=Normal, 2=Medium, 3=SemiBold
    float clock_size = 86.0f;          // time font size px
    float clock_date_size = 20.0f;     // date font size px
    float clock_y_ratio = 0.24f;       // vertical position (0.05..0.55 of screen height, above center)
    float clock_opacity = 0.92f;       // 0.2..1.0
    bool clock_adaptive_color = true;  // automatically adopts wallpaper palette & contrast
    bool clock_show_seconds = false;
    bool clock_24h = true;
    float clock_color_r = 0.96f;       // used when clock_adaptive_color == false
    float clock_color_g = 0.97f;
    float clock_color_b = 1.00f;

    // Pinned desktop IDs
    std::vector<std::string> pinned_apps;
};

std::string configDirPath();
std::string configFilePath();

DockConfig loadConfig();
bool saveConfig(const DockConfig &cfg);

} // namespace liquiddock
