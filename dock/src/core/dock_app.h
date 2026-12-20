#pragma once

#include "backdrop_capture.h"
#include "config.h"
#include "desktop_apps.h"
#include "dock_anim.h"
#include "dock_window_logic.h"
#include "glass_renderer.h"
#include "glass_state.h"
#include "launcher_ui.h"
#include "monitor_info.h"
#include "settings_ui.h"
#include "shm_buffer.h"
#include "window_preview.h"

#include "plasma-window-management-client-protocol.h"
#define namespace wl_namespace
#include "wlr-layer-shell-unstable-v1-client-protocol.h"
#undef namespace
#include "xdg-shell-client-protocol.h"
#include "zkde-screencast-unstable-v1-client-protocol.h"

#include <chrono>
#include <cstdint>
#include <memory>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>
#include <wayland-client.h>
#include <wayland-cursor.h>

struct _GMainContext;
struct _GMainLoop;

namespace liquiddock {

class DockApp;

struct ManagedWindow {
    DockApp *owner = nullptr;
    uint32_t internalId = 0;
    uint32_t pid = 0;
    std::string uuid;
    org_kde_plasma_window *handle = nullptr;
    std::string appId;
    std::string resourceName;
    std::string title;
    std::string iconName;
    uint32_t state = 0;
    RectI geo{};
    bool usageRecorded = false;
    bool ready = false;
    bool hasParent = false;
    int lastMinX = -1, lastMinY = -1, lastMinW = -1, lastMinH = -1;

    WindowLogicInfo toLogicInfo() const {
        return WindowLogicInfo{
            uuid, appId, resourceName, title, state,
            geo.x, geo.y, geo.w, geo.h, ready, hasParent
        };
    }
};

struct DockItem {
    std::string id;
    std::string label;
    std::string iconName;
    bool pinned = false;
    bool isLauncher = false;
    std::vector<std::string> windowUuids;
    bool active = false;
    bool minimizedOnly = false;
    bool demandsAttention = false;

    Spring1D scaleSpring{1.0f, 0.0f};
    Spring1D pressSpring{0.0f, 0.0f};    // 0 = released, 1 = pressed (juicy jelly squash + spring rebound)
    Spring1D offsetSpring{0.0f, 0.0f};   // primary-axis spring offset for buttery drag-to-reorder swaps
    float bouncePhase = 0.0f;
    Spring1D presenceSpring{1.0f, 0.0f}; // 0 -> 1 bouncy pop-in, 1 -> 0 smooth collapse
    bool removing = false;
    Spring1D hoverBloom;
    float runningGlow = 0.0f;            // smooth 0 -> 1 indicator appearance
    Spring1D activeGlowSpring{0.0f, 0.0f}; // elastic active indicator morph
    float minDim = 0.0f;                 // smooth 0 -> 1 minimized/desktop-peek dimming

    float restCx = 0.0f;      // unmagnified resting center (used for oscillation-free magnification)
    float restCy = 0.0f;
    float cx = 0.0f;
    float cy = 0.0f;
    float drawSize = 46.0f;
    float artWidth = 0.f, artHeight = 0.f; // lazy, only needed at the two ends
};

class DockApp {
public:
    DockApp();
    ~DockApp();

    bool init();
    int run();
    void stop() { m_running = false; }
    void requestRestart() { m_restart = true; stop(); }
    void setOutputOverride(const std::string &output) { m_outputOverride = output; }
    void signalMetaToggle(); // async-signal-safe (writes to eventfd)

    struct BoundOutput {
        DockApp *owner = nullptr;
        MonitorInfo info{};
    };

    void onRegistryGlobal(uint32_t name, const char *interface, uint32_t version);
    void onRegistryGlobalRemove(uint32_t name);
    void onOutputGeometry(BoundOutput *out, int x, int y);
    void onOutputMode(BoundOutput *out, int width, int height, int refreshMhz);
    void onOutputScale(BoundOutput *out, int scale);
    void onOutputName(BoundOutput *out, const char *name);
    void onOutputDescription(BoundOutput *out, const char *desc);
    void onOutputDone(BoundOutput *out);
    void onLayerConfigure(uint32_t serial, uint32_t width, uint32_t height);
    void onLayerClosed();
    void onPeekShieldConfigure(uint32_t serial, uint32_t width, uint32_t height);
    void onPeekShieldClosed();
    void onFrameDone();
    void onPointerEnter(uint32_t serial, wl_surface *surface, double x, double y);
    void onPointerLeave(wl_surface *surface);
    void onPointerMotion(double x, double y);
    void onPointerButton(uint32_t serial, uint32_t button, uint32_t state);
    void onPointerAxis(uint32_t axis, double value);
    void onKeyboardKeymap(uint32_t format, int fd, uint32_t size);
    void onKeyboardEnter(wl_surface *surface);
    void onKeyboardLeave(wl_surface *surface);
    void onKeyboardKey(uint32_t key, uint32_t state);
    void onKeyboardModifiers(uint32_t depressed, uint32_t latched, uint32_t locked, uint32_t group);
    void onSeatCapabilities(uint32_t caps);
    void onPlasmaWindowWithUuid(uint32_t id, const char *uuid);
    void onStackingOrderChanged(const char *uuids);
    void onShowDesktopChanged(uint32_t state);
    void onManagedWindowUnmapped(const std::string &uuid);
    void onManagedWindowChanged();
    void onManagedWindowGeometryChanged();

    void openDockSettings();

private:
    struct InputRegionKey {
        int mode = -1;
        int x = 0, y = 0, w = 0, h = 0;
        int mx = 0, my = 0, mw = 0, mh = 0;
        bool operator==(const InputRegionKey &o) const = default;
    };

    void setupInotify();
    void handleInotify();
    void setupClockTimer();
    void setupHideGraceTimer();
    void armHideGraceTimer();
    void disarmHideGraceTimer();
    void setupPreviewTimers();
    void armPreviewOpenTimer(const std::string &appId);
    void disarmPreviewOpenTimer();
    void armPreviewCloseTimer(int delayMs);
    void disarmPreviewCloseTimer();
    void openPreviewForItem(int itemIdx);
    void refreshOpenPreview();
    void activateWindowByUuid(const std::string &uuid);
    void closeWindowByUuid(const std::string &uuid);
    void setupMetaShortcutWatcher();
    void shutdownMetaShortcutWatcher();
    void onMetaTriggered();
    void initCursor();
    void applyDefaultCursor(uint32_t serial);
    void enterFullscreenPeek();
    void exitFullscreenPeek(bool refocusFullscreen);
    void updatePeekShieldInputRegion();
    void syncPeekShieldKeyboard();
    void createLayerSurface();
    void selectActiveMonitor(bool allowRecreate);
    void reconfigureLayerSurface(bool force = false);
    void updateCaptureGeometry();
    void updateBackdropOverlayWindow();
    void updateFullscreenState();
    void rebuildItems();
    void updateAnimations(float dt);
    void computeLayout();
    void updateTooltipTracking(float dt, bool &stillMoving);
    void updateMinimizedGeometries();
    bool updateInputRegion();
    GlassStateSnapshot buildGlassSnapshot() const;
    void syncGlassState(const GlassStateSnapshot &snap);
    void renderFallbackPill(cairo_t *cr, float visAlpha);
    void renderDockItem(cairo_t *cr, const DockItem &item, float visAlpha);
    void renderTooltip(cairo_t *cr, float visAlpha, bool drawFallbackPill);
    void renderContextMenu(cairo_t *cr, float visAlpha, bool drawFallbackPill);
    void renderUiToCairo(bool drawFallbackPill);
    void render();
    void requestFrame(bool commit = true);
    void wakeRender();
    void bindWaylandRegistry();

    int findItemIndexById(const std::string &id) const;
    void handleDockClick(int itemIdx, uint32_t button);
    void startDrag(int itemIdx);
    bool updateDragReorder(float dt);
    bool pointerInIconBand() const;
    int itemUnderPointer() const;
    bool dodgeEnabled() const {
        return !m_showingDesktop && (m_config.auto_hide || (m_maximizedActive && m_config.dodge_maximized));
    }
    void finishDrag();
    void openContextMenu(int itemIdx, double x, double y);
    void closeContextMenu();
    int menuItemAt(double x, double y) const;
    void handleContextMenuClick(int idx);
    cairo_surface_t *getDockIconSurface(const DockItem &item);
    void clearTintedIconCache();

    bool isHorizontal() const {
        return m_config.position == DockPosition::Bottom || m_config.position == DockPosition::Top;
    }
    bool isDockHidden() const {
        return m_visibility <= 0.004f && !m_animating && !m_menuOpen;
    }
    int launcherEdgeMargin() const {
        float pillCross = (m_restPillH > 4.0f || m_restPillW > 4.0f)
            ? (isHorizontal() ? m_restPillH : m_restPillW)
            : (m_config.icon_size + m_config.padding_y * 2.0f);
        return static_cast<int>(std::round(pillCross + m_config.margin_edge + 14.0f));
    }
    RectI launcherScreenRect(int lw, int lh) const;

    bool m_restart = false;
    bool m_running = true;
    bool m_hiddenCleared = false;
    DockConfig m_config;
    AppCatalog m_catalog{false};
    GlassSharedState *m_glassState = nullptr;
    uint64_t m_lastHeartbeat = 0;
    std::chrono::steady_clock::time_point m_lastHeartbeatTime{};
    bool m_kwinGlassActive = false;

    // Wayland globals
    wl_display *m_display = nullptr;
    wl_registry *m_registry = nullptr;
    wl_compositor *m_compositor = nullptr;
    wl_shm *m_shm = nullptr;
    wl_seat *m_seat = nullptr;
    wl_pointer *m_pointer = nullptr;
    wl_keyboard *m_keyboard = nullptr;
    xkb_context *m_xkbCtx = nullptr;
    xkb_keymap *m_xkbKeymap = nullptr;
    xkb_state *m_xkbState = nullptr;
    std::vector<std::unique_ptr<BoundOutput>> m_monitors;
    int m_activeMonitorIdx = -1;
    std::string m_outputOverride;
    std::string m_outputName;
    int m_outputX = 0;
    int m_outputY = 0;
    wl_output *m_output = nullptr; // non-owning pointer to active m_monitors[i]->info.output
    zwlr_layer_shell_v1 *m_layerShell = nullptr;
    uint32_t m_layerShellVersion = 0;
    xdg_wm_base *m_xdgWmBase = nullptr;
    org_kde_plasma_window_management *m_winMgmt = nullptr;
    uint32_t m_winMgmtVersion = 0;
    zkde_screencast_unstable_v1 *m_screencast = nullptr;

    // System cursor for guaranteed visible pointer when unlocking fullscreen game cursor
    wl_cursor_theme *m_cursorTheme = nullptr;
    wl_cursor *m_defaultCursor = nullptr;
    wl_surface *m_cursorSurface = nullptr;

    // Meta-key peek overlay shield (raises dock over fullscreen games & maximized/auto-hidden apps)
    bool m_fullscreenPeek = false;
    bool m_peekForFullscreen = false;
    std::string m_fullscreenUuid;
    std::string m_peekFullscreenUuid;
    wl_surface *m_peekShieldSurface = nullptr;
    zwlr_layer_surface_v1 *m_peekShieldLayer = nullptr;
    wl_buffer *m_peekShieldBuf = nullptr;
    int m_peekShieldW = 0;
    int m_peekShieldH = 0;
    bool m_peekShieldConfigured = false;
    bool m_peekShieldExclusiveKbd = false;
    std::chrono::steady_clock::time_point m_suppressFsHideUntil{};
    std::chrono::steady_clock::time_point m_lastMetaTime{};

    // Background D-Bus watcher for KDE Meta key (kglobalaccel) + org.liquiddock.Dock IPC
    int m_metaEventFd = -1;
    std::thread m_dbusThread;
    _GMainContext *m_dbusCtx = nullptr;
    _GMainLoop *m_dbusLoop = nullptr;

    int effectiveBackdropFps() const {
        return (m_config.backdrop_fps <= 0) ? m_screenRefreshHz : m_config.backdrop_fps;
    }

    int m_screenW = 2560;
    int m_screenH = 1440;
    int m_screenRefreshHz = 60;
    bool m_fullscreenActive = false;
    bool m_maximizedActive = false;
    bool m_showingDesktop = false;

    // Cached iOS 26-style tinted/clear icon surfaces strictly for the dock bar
    std::unordered_map<std::string, cairo_surface_t *> m_tintedIconCache;
    int m_cachedTintMode = -1;
    float m_cachedTintR = -1.0f, m_cachedTintG = -1.0f, m_cachedTintB = -1.0f, m_cachedTintStr = -1.0f;

    // Dock surface & Vulkan Liquid Glass renderer
    wl_surface *m_surface = nullptr;
    zwlr_layer_surface_v1 *m_layerSurface = nullptr;
    wl_callback *m_frameCallback = nullptr;
    std::chrono::steady_clock::time_point m_frameCallbackTime{};
    GlassRenderer m_glassRenderer;
    BackdropCapture m_backdrop;
    std::vector<uint8_t> m_backdropCopy;
    uint64_t m_backdropGen = 0;

    // Timers (clock color publisher + auto-hide grace delay + preview hover timers)
    int m_timerFd = -1;
    int m_hideTimerFd = -1;
    bool m_hideGraceActive = false;
    int m_previewOpenTimerFd = -1;
    int m_previewCloseTimerFd = -1;
    bool m_previewCloseArmed = false;
    bool m_pointerInsidePreview = false;
    std::string m_previewPendingId;
    std::string m_previewDismissedId;
    std::chrono::steady_clock::time_point m_lastScrollCycleTime{};
    std::string m_scrollItemId;
    double m_scrollDelta = 0;

    // Offscreen Cairo surface for crisp icons/labels/menus
    cairo_surface_t *m_uiSurface = nullptr;
    int m_uiSurfW = 0;
    int m_uiSurfH = 0;
    bool m_uiDirty = true;
    bool m_lastUiHadFallback = false;
    int m_desktopRetryTicks = 0;

    int m_surfaceW = 800;
    int m_surfaceH = 180;
    uint32_t m_configuredAnchor = 0;
    int m_configuredMargin = -1;
    int m_configuredLayerW = 0;
    int m_configuredLayerH = 0;
    bool m_configured = false;
    bool m_needsRedraw = true;
    bool m_animating = false;
    bool m_itemsInitialized = false;
    InputRegionKey m_lastInputKey{};

    // Pointer & drag-to-reorder state
    wl_surface *m_pointerSurface = nullptr;
    bool m_pointerInsideDock = false;
    double m_mouseX = -1000.0;
    double m_mouseY = -1000.0;
    float m_restIconSize = 46.f;
    int m_hoveredIdx = -1;
    std::string m_pressedId;
    double m_pressStartX = 0.0;
    double m_pressStartY = 0.0;

    bool m_dragging = false;
    bool m_dragOrderChanged = false;
    std::string m_draggedId;
    std::string m_lastDraggedId;
    float m_dragPointerOffset = 0.0f; // cursorPrimary - iconPrimary at drag grab
    float m_dragPrimaryPos = 0.0f;
    float m_dragPrevPrimary = 0.0f;
    float m_dragVel = 0.0f;
    Spring1D m_dragLiftSpring{0.0f, 0.0f};

    // Visibility & Liquid Glass jelly springs (1.0 = shown, 0.0 = hidden under screen edge)
    Spring1D m_visSpring{1.0f, 0.0f};
    float m_visibility = 1.0f; // clamped opacity driver (0..1)
    float m_tooltipAlpha = 0.0f;
    Spring1D m_tooltipSlideSpring{0.0f, 0.0f}; // elastic pop-in/out
    Spring1D m_tooltipCxSpring{-1.0f, 0.0f};   // inertial glide + velocity jelly stretch
    Spring1D m_tooltipYSpring{-1.0f, 0.0f};
    Spring1D m_tooltipWSpring{-1.0f, 0.0f};
    float m_tooltipTargetW = 0.0f;
    std::string m_lastTooltipId;
    std::string m_tooltipText;
    std::string m_measuredTooltipText;
    int m_measuredTooltipW = 0;
    int m_measuredTooltipH = 0;
    float m_tooltipX = 0.0f, m_tooltipY = 0.0f, m_tooltipW = 0.0f, m_tooltipH = 0.0f;
    bool m_hasAttentionItem = false;

    // Computed pill rect in dock surface coordinates (current jelly-deformed + resting visible)
    float m_pillX = 0.0f, m_pillY = 0.0f, m_pillW = 0.0f, m_pillH = 0.0f;
    float m_restPillX = 0.0f, m_restPillY = 0.0f, m_restPillW = 0.0f, m_restPillH = 0.0f;
    float m_separatorPos = -1.0f;
    float m_separatorAlpha = 0.0f;

    // Context menu
    struct ContextMenuItem {
        std::string label;
        int action;
        bool separatorBefore = false;
    };
    bool m_menuOpen = false;
    bool m_menuClosing = false;
    Spring1D m_menuSpring{0.0f, 0.0f};
    float m_menuAlpha = 0.0f;
    Spring1D m_menuHoverYSpring{-1.0f, 0.0f};
    float m_menuHoverAlpha = 0.0f;
    std::string m_menuTargetId;
    double m_menuX = 0.0, m_menuY = 0.0, m_menuW = 196.0, m_menuH = 0.0;
    float m_menuDrawX = 0.0f, m_menuDrawY = 0.0f, m_menuDrawW = 0.0f, m_menuDrawH = 0.0f;
    float m_menuDrawScaleX = 1.0f, m_menuDrawScaleY = 1.0f;
    int m_menuHover = -1;
    std::vector<ContextMenuItem> m_menuItems;

    // Windows (keyed by UUID) & stacking order
    std::unordered_map<std::string, std::unique_ptr<ManagedWindow>> m_windows;
    std::vector<std::string> m_stackingOrder;
    std::vector<DockItem> m_items;

    // Dock Settings window + App Launcher + Multi-Window Preview Popup
    SettingsWindow m_dockSettings;
    AppLauncher m_launcher;
    WindowPreviewPopup m_preview;

    // Config hot-reload
    int m_inotifyFd = -1;
    int m_inotifyWd = -1;
    std::chrono::steady_clock::time_point m_lastFrameTime{};
    std::chrono::steady_clock::time_point m_ignoreConfigUntil{};
};

} // namespace liquiddock
