#pragma once

#include "config.h"
#include "dock_anim.h"
#include <chrono>
#include "shm_buffer.h"
#include "xdg-shell-client-protocol.h"

#include <cairo.h>
#include <functional>
#include <string>
#include <vector>
#include <wayland-client.h>

namespace liquiddock {

enum class SettingsMode {
    Dock,  // Separate window for Dock + Glass + Icons settings
    Clock  // Separate window for Clock widget settings
};

class SettingsWindow {
public:
    using OnChangeCallback = std::function<void(bool layoutChanged, bool clockChanged, bool persist)>;

    using PreviewIcon = std::function<cairo_surface_t *(int)>;
    SettingsWindow() = default;
    ~SettingsWindow();

    void open(wl_compositor *compositor, wl_shm *shm, xdg_wm_base *wmBase,
              DockConfig *config, SettingsMode mode, OnChangeCallback onChange, PreviewIcon previewIcon);
    void close();
    bool isOpen() const { return m_surface != nullptr; }
    wl_surface *surface() const { return m_surface; }

    void onPointerMotion(double x, double y);
    void onPointerButton(uint32_t button, uint32_t state, uint32_t serial, wl_seat *seat);
    void onPointerLeave();

    void render();

private:
    struct SliderSpec {
        std::string label;
        float *value;
        int *intValue;
        float minVal;
        float maxVal;
        const char *unit;
        bool layoutChange;
        bool clockChange;
        double y;
    };

    struct ToggleSpec {
        std::string label;
        bool *value;
        bool layoutChange;
        bool clockChange;
        double y;
    };

    enum class DragTarget {
        None,
        Slider,
        ColorSV,
        ColorHue
    };

    void rebuildControls();
    void syncHsvFromTarget();
    void applyHsvToTarget(bool persist);
    void getTargetColorPtrs(float *&r, float *&g, float *&b, bool &isClock) const;
    void updateSliderAt(double x);
    void updateColorSvAt(double x, double y);
    void updateColorHueAt(double x);
    void ensureSvSurface();

    wl_shm *m_shm = nullptr;
    wl_surface *m_surface = nullptr;
    xdg_surface *m_xdgSurface = nullptr;
    xdg_toplevel *m_toplevel = nullptr;
    ShmBuffer m_buffers[2];
    int m_bufIdx = 0;

    DockConfig *m_config = nullptr;
    OnChangeCallback m_onChange;
    SettingsMode m_mode = SettingsMode::Dock;
    int m_dockTab = 0;
    void drawBloomSettings(cairo_t *cr);
    void stopPreview();
    PreviewIcon m_previewIcon;
    int m_previewTarget = 1;
    Spring1D m_previewLight[3]{};
    wl_callback *m_previewFrame = nullptr;
    std::chrono::steady_clock::time_point m_previewTime{};

    int m_width = 460;
    int m_height = 564;
    bool m_configured = false;

    double m_mouseX = -1.0;
    double m_mouseY = -1.0;
    DragTarget m_drag = DragTarget::None;
    int m_activeSlider = -1;

    std::vector<SliderSpec> m_sliders;
    std::vector<ToggleSpec> m_toggles;
    double m_posRowY = -1.0;
    double m_iconModeRowY = -1.0;
    double m_fontRowY = -1.0;
    double m_weightRowY = -1.0;

    // Interactive HSV color picker geometry & state
    bool m_hasColorPicker = false;
    double m_cpCardY = -1.0;
    double m_svX = 0.0, m_svY = 0.0, m_svW = 216.0, m_svH = 104.0;
    double m_hueX = 0.0, m_hueY = 0.0, m_hueW = 216.0, m_hueH = 14.0;
    double m_swatchBaseX = 0.0, m_swatchBaseY = 0.0;
    float m_hue = 210.0f; // 0..360
    float m_sat = 0.5f;   // 0..1
    float m_val = 1.0f;   // 0..1
    float m_svCachedHue = -1.0f;
    cairo_surface_t *m_svSurface = nullptr;
};

} // namespace liquiddock
