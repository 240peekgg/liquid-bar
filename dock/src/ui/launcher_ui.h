#pragma once

#include "backdrop_capture.h"
#include "config.h"
#include "launcher_index.h"
#include "dock_anim.h"
#include "glass_renderer.h"

#define namespace wl_namespace
#include "wlr-layer-shell-unstable-v1-client-protocol.h"
#undef namespace

#include <cairo.h>
#include <wayland-client.h>
#include <xkbcommon/xkbcommon.h>

#include <chrono>
#include <functional>
#include <string>
#include <vector>

namespace liquiddock {

class AppLauncher {
public:
    using IsPinnedFn = std::function<bool(const std::string &appId)>;
    using TogglePinFn = std::function<void(const std::string &appId)>;
    using OnClosedFn = std::function<void()>;

    AppLauncher() = default;
    ~AppLauncher();

    void open(wl_display *display, wl_compositor *compositor, zwlr_layer_shell_v1 *layerShell, wl_output *output,
              AppCatalog *catalog, BackdropCapture *backdrop, const DockConfig *config,
              int screenW, int screenH, int edgeMarginPx, int refreshHz,
              IsPinnedFn isPinned, TogglePinFn togglePin, OnClosedFn onClosed = {});
    void requestClose();
    void closeImmediate();
    void toggle(wl_display *display, wl_compositor *compositor, zwlr_layer_shell_v1 *layerShell, wl_output *output,
                AppCatalog *catalog, BackdropCapture *backdrop, const DockConfig *config,
                int screenW, int screenH, int edgeMarginPx, int refreshHz,
                IsPinnedFn isPinned, TogglePinFn togglePin, OnClosedFn onClosed = {});

    bool isOpen() const { return m_surface != nullptr; }
    bool isClosing() const { return m_closing; }
    wl_surface *surface() const { return m_surface; }
    int width() const { return m_width; }
    int height() const { return m_height; }

    void onLayerConfigure(uint32_t serial, uint32_t width, uint32_t height);
    void onFrameDone();
    void onBackdropUpdated();
    LauncherIndex &index() { return m_index; }
    bool consumeUpdate(AppCatalog &catalog);
    void onKey(xkb_keysym_t sym, const char *utf8, bool ctrlHeld = false);
    void onPointerMotion(double x, double y);
    void onPointerButton(uint32_t button, uint32_t state);
    void onPointerAxis(double deltaY);
    void onPointerLeave();

    void render();

private:
    RectI computeScreenRect() const;
    void refilter();
    void requestVisibleIcons(int first);
    void ensureSelectedVisible();
    void launchSelected();
    void renderUiToCairo(double cornerRadius, bool drawFallbackCard);
    void requestFrame(bool commit = true);
    void scheduleRender();
    void openRowContextMenu(int resultIdx, double x, double y);
    void closeRowContextMenu();
    void triggerPowerAction(int action);
    int hitTestPowerButton(double x, double y) const;

    wl_display *m_display = nullptr;
    wl_surface *m_surface = nullptr;
    zwlr_layer_surface_v1 *m_layerSurface = nullptr;
    wl_callback *m_frameCallback = nullptr;

    GlassRenderer m_glass;
    BackdropCapture *m_backdrop = nullptr;
    std::vector<uint8_t> m_backdropCopy;
    uint64_t m_backdropGen = 0;

    cairo_surface_t *m_uiSurface = nullptr;
    int m_uiW = 0, m_uiH = 0;

    AppCatalog *m_catalog = nullptr;
    const DockConfig *m_config = nullptr;
    IsPinnedFn m_isPinned;
    TogglePinFn m_togglePin;
    OnClosedFn m_onClosed;

    DockPosition m_position = DockPosition::Bottom;
    int m_screenW = 2560;
    int m_screenH = 1440;
    int m_refreshHz = 60;
    int m_width = 480;
    int m_height = 490; // includes 28px slide-animation headroom
    int m_cardW = 480;
    int m_cardH = 462;
    int m_edgeMargin = 78;
    bool m_configured = false;

    // Elastic iOS Liquid Glass spring open/close + inertial scroll + jelly selection pill
    Spring1D m_openSpring{0.0f, 0.0f};
    float m_alpha = 0.0f;
    bool m_closing = false;
    bool m_animating = false;
    bool m_needsRedraw = true;
    bool m_uiDirty = true;
    bool m_lastUiFallback = false;
    std::chrono::steady_clock::time_point m_lastTime{};

    std::string m_query;
    LauncherIndex m_index;
    std::vector<LauncherRow> m_results;
    std::unordered_map<std::string, LauncherIndex::Icon> m_icons;
    int m_iconFirst = -1;
    bool m_waiting = true;
    bool m_launchWhenReady = false;
    int m_selected = 0;
    Spring1D m_scrollSpring{0.0f, 0.0f};
    float m_targetScrollPx = 0.0f;
    PopupTransform m_transform;
    Spring1D m_selHighlightSpring{-1.0f, 0.0f};
    int rowAtPointer() const;
    bool m_wheelScrolling = false;
    int m_hovered = -1;
    int m_powerHover = -1; // 0 = Сон, 1 = Перезагрузка, 2 = Завершение работы
    double m_mouseX = -1.0, m_mouseY = -1.0;
    double m_pointerX = -1.0, m_pointerY = -1.0;

    // Right-click context menu inside launcher (Запустить / Закрепить в доке)
    bool m_ctxOpen = false;
    int m_ctxTargetIdx = -1;
    double m_ctxX = 0.0, m_ctxY = 0.0, m_ctxW = 186.0, m_ctxH = 68.0;
    int m_ctxHover = -1;
};

} // namespace liquiddock
