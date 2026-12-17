#pragma once

#include "core/notify_types.h"

namespace liquidnotify {

class LiquidNotifyApp {
public:
    bool init();
    int run();
    void stop() { m_running = false; }
    void requestRestart() { m_restart = true; stop(); }
    void setOutputOverride(const std::string &output) { m_outputOverride = output; }

    struct BoundOutput {
        LiquidNotifyApp *owner = nullptr;
        MonitorInfo info{};
    };

    // Wayland callbacks
    void onRegistryGlobal(uint32_t name, const char *iface, uint32_t ver);
    void onRegistryGlobalRemove(uint32_t name);
    void onOutputGeometry(BoundOutput *out, int x, int y);
    void onOutputMode(BoundOutput *out, uint32_t flags, int32_t w, int32_t h, int32_t refreshMHz);
    void onOutputScale(BoundOutput *out, int scale);
    void onOutputName(BoundOutput *out, const char *name);
    void onOutputDescription(BoundOutput *out, const char *desc);
    void onOutputDone(BoundOutput *out);
    void onSeatCaps(uint32_t caps);
    void onLayerConfigure(uint32_t serial, uint32_t w, uint32_t h);
    void onFrameDone(wl_callback *cb);
    void onPointerMotion(double x, double y);
    void onPointerLeave();
    void onPointerButton(uint32_t button, uint32_t state);
    void onPlasmaWindowWithUuid(uint32_t id, const char *uuid);
    void onStackingOrderChanged(const char *uuids);
    void onManagedWindowChanged();
    void onManagedWindowUnmapped(const std::string &uuid);

    // D-Bus thread handlers
    uint32_t enqueueNotify(IncomingNotif n);
    void enqueueClose(uint32_t id);

private:
    void selectActiveMonitor(bool allowRecreate);
    void updateCaptureRectForMonitor();

    void startDbusThread();
    void stopDbusThread();
    void emitDbusClosed(uint32_t id, uint32_t reason);
    void emitDbusAction(uint32_t id, const std::string &actionKey);

    void reloadConfigIfChanged();
    void processIncomingQueue();
    void measureCardHeight(NotifCard &card);
    void layoutCards();
    void dismissCard(size_t idx, uint32_t reason);
    void activateAppForCard(const NotifCard &card);
    void updateOverlayWindows();
    void updateInputRegion();
    bool hasActiveAnimation() const;
    void tickAnimations(double dtSec);
    void scheduleRender();
    void renderNow();

    bool m_restart = false;
    std::atomic<bool> m_running{true};

    // Wayland core & multi-monitor state
    wl_display *m_display = nullptr;
    wl_registry *m_registry = nullptr;
    wl_compositor *m_compositor = nullptr;
    std::vector<std::unique_ptr<BoundOutput>> m_monitors;
    std::string m_outputOverride;
    std::string m_outputName;
    int m_outputX = 0;
    int m_outputY = 0;
    wl_output *m_output = nullptr; // non-owning pointer to active m_monitors[i]->info.output
    wl_seat *m_seat = nullptr;
    wl_pointer *m_pointer = nullptr;
    zwlr_layer_shell_v1 *m_layerShell = nullptr;
    zkde_screencast_unstable_v1 *m_screencast = nullptr;
    org_kde_plasma_window_management *m_winMgmt = nullptr;

    wl_surface *m_surface = nullptr;
    zwlr_layer_surface_v1 *m_layerSurface = nullptr;
    wl_callback *m_frameCb = nullptr;
    bool m_framePending = false;
    bool m_dirty = false;
    bool m_configured = false;
    bool m_idleCleared = false;

    int m_screenW = 2560;
    int m_screenH = 1440;
    int m_refreshHz = 60;
    int m_surfW = kSurfaceW;
    int m_surfH = kSurfaceH;

    // Graphics & backdrop (reusing shared Vulkan Liquid Glass!)
    DockConfig m_cfg;
    long long m_cfgMtime = 0;
    AppCatalog m_apps;
    GlassRenderer m_renderer;
    BackdropCapture m_backdrop;
    uint64_t m_backdropGen = 0;
    std::vector<uint8_t> m_backdropBuf;
    cairo_surface_t *m_uiSurf = nullptr;
    cairo_font_options_t *m_fontOpts = nullptr;
    PangoFontDescription *m_fdApp = nullptr;
    PangoFontDescription *m_fdTitle = nullptr;
    PangoFontDescription *m_fdBody = nullptr;
    PangoFontDescription *m_fdBtn = nullptr;

    // Managed windows for live refraction + click-to-focus
    std::unordered_map<std::string, std::unique_ptr<ManagedWindow>> m_windows;
    std::vector<std::string> m_stackingOrder;
    bool m_windowsDirty = false;

    // Notification stack & pointer state
    std::vector<NotifCard> m_cards;
    double m_mouseX = -1, m_mouseY = -1;
    std::chrono::steady_clock::time_point m_lastFrameTime{};
    int m_timerFd = -1;

    // D-Bus thread + eventfd queue
    int m_dbusWakeFd = -1;
    std::mutex m_queueMtx;
    std::vector<IncomingNotif> m_pendingNotifs;
    std::vector<uint32_t> m_pendingCloses;
    std::atomic<uint32_t> m_nextId{1};

    std::thread m_dbusThread;
    GMainContext *m_dbusCtx = nullptr;
    GMainLoop *m_dbusLoop = nullptr;
    GDBusConnection *m_dbusConn = nullptr;
    guint m_dbusOwnerId = 0;
    guint m_dbusRegId = 0;
    GDBusNodeInfo *m_dbusNodeInfo = nullptr;
};

} // namespace liquidnotify
