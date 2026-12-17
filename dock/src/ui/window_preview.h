#pragma once

#include "backdrop_capture.h"
#include "config.h"
#include "desktop_apps.h"
#include "dock_anim.h"
#include "glass_renderer.h"

#define namespace wl_namespace
#include "wlr-layer-shell-unstable-v1-client-protocol.h"
#undef namespace
#include "zkde-screencast-unstable-v1-client-protocol.h"

#include <cairo.h>
#include <wayland-client.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

struct pw_thread_loop;
struct pw_stream;

namespace liquiddock {

struct PreviewWindowEntry {
    std::string uuid;
    std::string title;
    std::string iconName;
    bool active = false;
    bool minimized = false;
    bool operator==(const PreviewWindowEntry &) const = default;
};

class WindowPreviewPopup {
public:
    using ActivateWindowFn = std::function<void(const std::string &uuid)>;
    using CloseWindowFn = std::function<void(const std::string &uuid)>;
    using OnClosedFn = std::function<void()>;

    WindowPreviewPopup();
    ~WindowPreviewPopup();

    void open(wl_display *display, wl_compositor *compositor, zwlr_layer_shell_v1 *layerShell, wl_output *output,
              zkde_screencast_unstable_v1 *screencast, AppCatalog *catalog, BackdropCapture *backdrop,
              const DockConfig *config, int screenW, int screenH, int edgeMarginPx, int refreshHz,
              const std::string &appId, int anchorPrimaryPx,
              const std::vector<PreviewWindowEntry> &windows,
              ActivateWindowFn onActivate, CloseWindowFn onClose, OnClosedFn onClosed);

    void updateWindows(const std::string &appId, int anchorPrimaryPx,
                       const std::vector<PreviewWindowEntry> &windows);

    void requestClose();
    void closeImmediate();

    bool isOpen() const { return m_surface != nullptr; }
    bool isClosing() const { return m_closing; }
    const std::string &appId() const { return m_appId; }
    wl_surface *surface() const { return m_surface; }
    RectI screenRect() const { return m_screenRect; }
    int notifyFd() const { return m_notifyFd; }
    void consumeNotify();

    void onLayerConfigure(uint32_t serial, uint32_t width, uint32_t height);
    void onFrameDone();
    void onBackdropUpdated();
    void onThumbUpdated();
    void onPointerMotion(double x, double y);
    void onPointerButton(uint32_t button, uint32_t state);
    void onPointerAxis(double delta);
    void onPointerLeave();

    void render();

private:
    struct ThumbSlot {
        WindowPreviewPopup *owner = nullptr;
        std::string uuid;
        zkde_screencast_stream_unstable_v1 *wlStream = nullptr;
        pw_stream *pwStream = nullptr;
        uint32_t nodeId = 0;
        uint32_t videoFormat = 0;
        int frameW = 0;
        int frameH = 0;
        std::vector<uint8_t> bgraPremul;
        int thumbW = 0;
        int thumbH = 0;
        bool valid = false;
        std::chrono::steady_clock::time_point lastProcess{};
    };

    struct CardState {
        PreviewWindowEntry info;
        Spring1D hoverSpring{0.0f, 0.0f};
        Spring1D closeHoverSpring{0.0f, 0.0f};
        float thumbAlpha = 0.0f;
    };

    static constexpr int kMaxLiveThumbs = 6;

    void computeGeometryAndPlace();
    float maxScrollOffset() const;
    void syncThumbnailStreams();
    void startThumbStream(ThumbSlot &slot, const std::string &uuid);
    void stopThumbStream(ThumbSlot &slot);
    void attachThumbPipeWire(ThumbSlot &slot, uint32_t nodeId);
    void onThumbParamChanged(ThumbSlot &slot, uint32_t id, const void *param);
    void onThumbProcess(ThumbSlot &slot);
    void signalThumbNotify();

    void hitTest(double x, double y, int &outCard, int &outCloseCard) const;
    void renderUiToCairo(double cornerRadius, bool drawFallback);
    void requestFrame(bool commit = true);
    void scheduleRender();

    wl_display *m_display = nullptr;
    wl_surface *m_surface = nullptr;
    zwlr_layer_surface_v1 *m_layerSurface = nullptr;
    wl_callback *m_frameCallback = nullptr;
    zkde_screencast_unstable_v1 *m_screencast = nullptr;

    GlassRenderer m_glass;
    BackdropCapture *m_backdrop = nullptr;
    std::vector<uint8_t> m_backdropCopy;
    uint64_t m_backdropGen = 0;

    cairo_surface_t *m_uiSurface = nullptr;
    int m_uiW = 0, m_uiH = 0;

    AppCatalog *m_catalog = nullptr;
    const DockConfig *m_config = nullptr;
    ActivateWindowFn m_onActivate;
    CloseWindowFn m_onClose;
    OnClosedFn m_onClosed;

    std::string m_appId;
    DockPosition m_position = DockPosition::Bottom;
    int m_screenW = 2560;
    int m_screenH = 1440;
    int m_refreshHz = 60;
    int m_edgeMargin = 78;
    int m_anchorPrimary = 1280;

    int m_cardAreaW = 480;
    int m_cardAreaH = 188;
    int m_width = 480;
    int m_height = 208;
    RectI m_screenRect{};
    bool m_configured = false;

    Spring1D m_openSpring{0.0f, 0.0f};
    float m_alpha = 0.0f;
    bool m_closing = false;
    bool m_animating = false;
    bool m_needsRedraw = true;
    bool m_uiDirty = true;
    bool m_lastUiFallback = false;
    std::chrono::steady_clock::time_point m_lastTime{};

    std::vector<CardState> m_cards;
    Spring1D m_scrollSpring{0.0f, 0.0f};
    float m_targetScrollPx = 0.0f;
    PopupTransform m_transform;
    int m_hoveredCard = -1;
    int m_hoveredCloseCard = -1;
    double m_mouseX = -1000.0;
    double m_mouseY = -1000.0;

    // Live PipeWire thumbnail capture
    pw_thread_loop *m_pwLoop = nullptr;
    int m_notifyFd = -1;
    mutable std::mutex m_thumbMutex;
    ThumbSlot m_thumbSlots[kMaxLiveThumbs];
};

} // namespace liquiddock
