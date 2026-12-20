#include "core/dock_app.h"
#include "wayland_poll.h"
#include "render/dock_cairo_helpers.h"

#include <gio/gio.h>
#include <sys/eventfd.h>
#include <sys/inotify.h>
#include <sys/timerfd.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <iostream>
#include <unordered_set>

namespace liquiddock {

DockApp::DockApp() {
    m_lastFrameTime = std::chrono::steady_clock::now();
    m_lastHeartbeatTime = m_lastFrameTime;
}

DockApp::~DockApp() {
    shutdownMetaShortcutWatcher();
    exitFullscreenPeek(false);
    m_preview.closeImmediate();
    m_backdrop.shutdown();
    m_launcher.closeImmediate();
    m_dockSettings.close();
    if (m_xkbState) xkb_state_unref(m_xkbState);
    if (m_xkbKeymap) xkb_keymap_unref(m_xkbKeymap);
    if (m_xkbCtx) xkb_context_unref(m_xkbCtx);
    if (m_keyboard) wl_keyboard_destroy(m_keyboard);
    if (m_previewOpenTimerFd >= 0) close(m_previewOpenTimerFd);
    if (m_previewCloseTimerFd >= 0) close(m_previewCloseTimerFd);
    if (m_hideTimerFd >= 0) close(m_hideTimerFd);
    if (m_timerFd >= 0) close(m_timerFd);
    if (m_inotifyFd >= 0) close(m_inotifyFd);
    if (m_metaEventFd >= 0) close(m_metaEventFd);
    for (auto &[uuid, win] : m_windows) {
        if (win && win->handle) org_kde_plasma_window_destroy(win->handle);
    }
    m_windows.clear();
    if (m_frameCallback) wl_callback_destroy(m_frameCallback);
    clearTintedIconCache();
    m_glassRenderer.shutdown();
    if (m_uiSurface) cairo_surface_destroy(m_uiSurface);
    if (m_cursorSurface) wl_surface_destroy(m_cursorSurface);
    if (m_cursorTheme) wl_cursor_theme_destroy(m_cursorTheme);
    if (m_layerSurface) zwlr_layer_surface_v1_destroy(m_layerSurface);
    if (m_surface) wl_surface_destroy(m_surface);
    if (m_pointer) wl_pointer_destroy(m_pointer);
    if (m_seat) wl_seat_destroy(m_seat);
    for (auto &mon : m_monitors) {
        if (mon && mon->info.output) wl_output_destroy(mon->info.output);
    }
    m_monitors.clear();
    m_output = nullptr;
    if (m_screencast) zkde_screencast_unstable_v1_destroy(m_screencast);
    if (m_winMgmt) org_kde_plasma_window_management_destroy(m_winMgmt);
    if (m_xdgWmBase) xdg_wm_base_destroy(m_xdgWmBase);
    if (m_layerShell) zwlr_layer_shell_v1_destroy(m_layerShell);
    if (m_shm) wl_shm_destroy(m_shm);
    if (m_compositor) wl_compositor_destroy(m_compositor);
    if (m_registry) wl_registry_destroy(m_registry);
    if (m_display) wl_display_disconnect(m_display);
    if (m_glassState) {
        m_glassState->enabled = 0;
        unmapGlassState(m_glassState);
        m_glassState = nullptr;
    }
}

RectI DockApp::launcherScreenRect(int lw, int lh) const {
    int edge = launcherEdgeMargin();
    switch (m_config.position) {
        case DockPosition::Bottom:
            return RectI{m_outputX + (m_screenW - lw) / 2, m_outputY + m_screenH - lh - edge, lw, lh};
        case DockPosition::Top:
            return RectI{m_outputX + (m_screenW - lw) / 2, m_outputY + edge, lw, lh};
        case DockPosition::Left:
            return RectI{m_outputX + edge, m_outputY + (m_screenH - lh) / 2, lw, lh};
        case DockPosition::Right:
            return RectI{m_outputX + m_screenW - lw - edge, m_outputY + (m_screenH - lh) / 2, lw, lh};
    }
    return RectI{m_outputX + (m_screenW - lw) / 2, m_outputY + m_screenH - lh - edge, lw, lh};
}

int DockApp::findItemIndexById(const std::string &id) const {
    if (id.empty()) return -1;
    for (size_t i = 0; i < m_items.size(); ++i) {
        if (m_items[i].id == id) return static_cast<int>(i);
    }
    return -1;
}

bool DockApp::init() {
    m_config = loadConfig();
    m_glassState = mapGlassState(true);
    if (m_glassState) {
        m_lastHeartbeat = m_glassState->kwin_heartbeat.load(std::memory_order_relaxed);
    }

    m_display = wl_display_connect(nullptr);
    if (!m_display) {
        std::cerr << "[liquid-dock] Failed to connect to Wayland display\n";
        return false;
    }

    bindWaylandRegistry();
    wl_display_roundtrip(m_display);
    wl_display_roundtrip(m_display);

    if (!m_compositor || !m_shm || !m_layerShell) {
        std::cerr << "[liquid-dock] Missing required Wayland globals\n";
        return false;
    }

    selectActiveMonitor(false);

    setupInotify();
    setupClockTimer();
    setupHideGraceTimer();
    setupPreviewTimers();
    initCursor();
    updateFullscreenState();
    rebuildItems();
    m_itemsInitialized = true;
    createLayerSurface();

    if (!m_glassRenderer.init(m_display, m_surface, m_surfaceW, m_surfaceH)) {
        std::cerr << "[liquid-dock] Failed to initialize Vulkan Liquid Glass renderer\n";
        return false;
    }

    if (m_screencast) {
        m_backdrop.init(m_screencast, m_screenW, m_screenH, effectiveBackdropFps(),
                        m_outputName, m_outputX, m_outputY);
        updateCaptureGeometry();
        int cw = std::max(440, static_cast<int>(m_config.clock_size * (m_config.clock_show_seconds ? 6.4f : 4.8f)));
        int ch = static_cast<int>(m_config.clock_size * 1.45f + m_config.clock_date_size * 2.2f + 46.0f);
        int cy = std::max(12, static_cast<int>(m_screenH * m_config.clock_y_ratio - ch * 0.45f));
        m_backdrop.setClockSampleRect(RectI{m_outputX + (m_screenW - cw) / 2, m_outputY + cy, cw, ch});
    }

    if (wl_display_roundtrip(m_display) < 0) return false;
    // The installer waits for our D-Bus name before removing the Plasma panel.
    setupMetaShortcutWatcher();
    return true;
}

void DockApp::setupInotify() {
    m_inotifyFd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    if (m_inotifyFd >= 0) {
        for (const auto &dir : AppCatalog::applicationDirs()) {
            inotify_add_watch(m_inotifyFd, dir.c_str(),
                              IN_CLOSE_WRITE | IN_MOVED_TO | IN_MOVED_FROM | IN_DELETE | IN_CREATE);
        }
        m_inotifyWd = inotify_add_watch(m_inotifyFd, configDirPath().c_str(),
                                        IN_CLOSE_WRITE | IN_MOVED_TO);
    }
}

void DockApp::setupClockTimer() {
    m_timerFd = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);
    if (m_timerFd >= 0) {
        itimerspec ts{};
        ts.it_value.tv_sec = 0;
        ts.it_value.tv_nsec = 250000000;
        ts.it_interval.tv_sec = 0;
        ts.it_interval.tv_nsec = 250000000;
        timerfd_settime(m_timerFd, 0, &ts, nullptr);
    }
}

void DockApp::setupHideGraceTimer() {
    m_hideTimerFd = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);
}

void DockApp::armHideGraceTimer() {
    m_hideGraceActive = true;
    if (m_hideTimerFd >= 0) {
        itimerspec ts{};
        ts.it_value.tv_sec = 0;
        ts.it_value.tv_nsec = 150000000; // 150ms smooth grace delay before auto-hiding
        timerfd_settime(m_hideTimerFd, 0, &ts, nullptr);
    } else {
        m_hideGraceActive = false;
    }
}

void DockApp::disarmHideGraceTimer() {
    m_hideGraceActive = false;
    if (m_hideTimerFd >= 0) {
        itimerspec ts{};
        timerfd_settime(m_hideTimerFd, 0, &ts, nullptr);
    }
}

void DockApp::setupPreviewTimers() {
    m_previewOpenTimerFd = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);
    m_previewCloseTimerFd = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);
}

void DockApp::armPreviewOpenTimer(const std::string &appId) {
    m_previewPendingId = appId;
    if (m_previewOpenTimerFd >= 0) {
        itimerspec ts{};
        ts.it_value.tv_sec = 0;
        ts.it_value.tv_nsec = 550000000; // 550 ms intentional hover delay (no accidental popups while gliding!)
        timerfd_settime(m_previewOpenTimerFd, 0, &ts, nullptr);
    }
}

void DockApp::disarmPreviewOpenTimer() {
    m_previewPendingId.clear();
    if (m_previewOpenTimerFd >= 0) {
        itimerspec ts{};
        timerfd_settime(m_previewOpenTimerFd, 0, &ts, nullptr);
    }
}

void DockApp::armPreviewCloseTimer(int delayMs) {
    m_previewCloseArmed = true;
    if (m_previewCloseTimerFd >= 0) {
        itimerspec ts{};
        ts.it_value.tv_sec = delayMs / 1000;
        ts.it_value.tv_nsec = (delayMs % 1000) * 1000000L;
        timerfd_settime(m_previewCloseTimerFd, 0, &ts, nullptr);
    }
}

void DockApp::disarmPreviewCloseTimer() {
    m_previewCloseArmed = false;
    if (m_previewCloseTimerFd >= 0) {
        itimerspec ts{};
        timerfd_settime(m_previewCloseTimerFd, 0, &ts, nullptr);
    }
}

void DockApp::activateWindowByUuid(const std::string &uuid) {
    auto it = m_windows.find(uuid);
    if (it == m_windows.end() || !it->second || !it->second->handle) return;

    if (m_fullscreenPeek) {
        exitFullscreenPeek(false);
    }
    if (m_showingDesktop && m_winMgmt) {
        org_kde_plasma_window_management_show_desktop(
            m_winMgmt, ORG_KDE_PLASMA_WINDOW_MANAGEMENT_SHOW_DESKTOP_DISABLED);
    }
    org_kde_plasma_window_set_state(
        it->second->handle,
        ORG_KDE_PLASMA_WINDOW_MANAGEMENT_STATE_ACTIVE | ORG_KDE_PLASMA_WINDOW_MANAGEMENT_STATE_MINIMIZED,
        ORG_KDE_PLASMA_WINDOW_MANAGEMENT_STATE_ACTIVE);
    if (m_display) wl_display_flush(m_display);
}

void DockApp::closeWindowByUuid(const std::string &uuid) {
    auto it = m_windows.find(uuid);
    if (it == m_windows.end() || !it->second || !it->second->handle) return;
    org_kde_plasma_window_close(it->second->handle);
    if (m_display) wl_display_flush(m_display);
}

void DockApp::openPreviewForItem(int itemIdx) {
    if (itemIdx < 0 || itemIdx >= static_cast<int>(m_items.size())) return;
    if (m_launcher.isOpen() || (m_menuOpen && !m_menuClosing)) return;

    const auto &item = m_items[itemIdx];
    if (item.removing || item.isLauncher || item.windowUuids.size() < 2) return;

    // Build stable-ordered window entries so cards never jump around when focus changes
    std::vector<std::string> uuids = item.windowUuids;
    std::sort(uuids.begin(), uuids.end());

    std::vector<PreviewWindowEntry> entries;
    entries.reserve(uuids.size());
    for (const auto &u : uuids) {
        auto it = m_windows.find(u);
        if (it == m_windows.end() || !it->second) continue;
        const auto &w = *it->second;
        PreviewWindowEntry e{};
        e.uuid = w.uuid;
        e.title = !w.title.empty() ? w.title : item.label;
        e.iconName = !w.iconName.empty() ? w.iconName : item.iconName;
        e.minimized = (w.state & WinState::Minimized) != 0;
        e.active = !m_showingDesktop && ((w.state & WinState::Active) != 0) && !e.minimized;
        entries.push_back(std::move(e));
    }
    if (entries.size() < 2) return;

    int surfX = 0, surfY = 0;
    switch (m_config.position) {
        case DockPosition::Bottom: surfX = (m_screenW - m_surfaceW) / 2; surfY = m_screenH - m_surfaceH; break;
        case DockPosition::Top:    surfX = (m_screenW - m_surfaceW) / 2; surfY = 0; break;
        case DockPosition::Left:   surfX = 0; surfY = (m_screenH - m_surfaceH) / 2; break;
        case DockPosition::Right:  surfX = m_screenW - m_surfaceW; surfY = (m_screenH - m_surfaceH) / 2; break;
    }
    int anchorPrimary = isHorizontal()
        ? (surfX + static_cast<int>(std::round(item.restCx)))
        : (surfY + static_cast<int>(std::round(item.restCy)));

    int edgeMargin = launcherEdgeMargin();
    disarmPreviewCloseTimer();
    disarmHideGraceTimer();

    m_preview.open(
        m_display, m_compositor, m_layerShell, m_output, m_screencast, &m_catalog, &m_backdrop, &m_config,
        m_screenW, m_screenH, edgeMargin, m_screenRefreshHz,
        item.id, anchorPrimary, entries,
        [this](const std::string &uuid) { activateWindowByUuid(uuid); },
        [this](const std::string &uuid) { closeWindowByUuid(uuid); },
        [this]() {
            m_pointerInsidePreview = false;
            disarmPreviewCloseTimer();
            updateBackdropOverlayWindow();
            if (m_fullscreenPeek) updatePeekShieldInputRegion();
            wakeRender();
        });

    updateBackdropOverlayWindow();
    if (m_fullscreenPeek) updatePeekShieldInputRegion();
    wakeRender();
}

void DockApp::refreshOpenPreview() {
    if (!m_preview.isOpen() || m_preview.isClosing()) return;
    int idx = findItemIndexById(m_preview.appId());
    if (idx < 0 || m_items[idx].removing || m_items[idx].windowUuids.size() < 2) {
        m_preview.requestClose();
        return;
    }
    openPreviewForItem(idx);
}

void DockApp::signalMetaToggle() {
    if (m_metaEventFd >= 0) {
        uint64_t one = 1;
        ssize_t r = write(m_metaEventFd, &one, sizeof(one));
        (void)r;
    }
}


void DockApp::setupMetaShortcutWatcher() {
    m_metaEventFd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    if (m_metaEventFd < 0) return;

    m_dbusCtx = g_main_context_new();
    m_dbusLoop = g_main_loop_new(m_dbusCtx, FALSE);

    m_dbusThread = std::thread([this]() {
        g_main_context_push_thread_default(m_dbusCtx);

        GError *err = nullptr;
        GDBusConnection *bus = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, &err);
        if (err) {
            std::cerr << "[liquid-dock] Meta D-Bus connect failed: " << err->message << "\n";
            g_error_free(err);
            err = nullptr;
        }

        guint kgaSubId = 0;
        guint objRegId = 0;
        guint nameOwnerId = 0;
        GDBusNodeInfo *introspection = nullptr;

        if (bus) {
            // Subscribe to KDE Plasma 6 kglobalaccel Meta (standalone Super/Win tap) signal!
            // Because liquid-dock replaces the Plasma bottom panel, Meta fires this signal even over
            // fullscreen games without breaking Meta+D, Meta+Tab, Meta+W, etc.
            kgaSubId = g_dbus_connection_signal_subscribe(
                bus,
                "org.kde.kglobalaccel",
                "org.kde.kglobalaccel.Component",
                "globalShortcutPressed",
                "/component/plasmashell",
                nullptr,
                G_DBUS_SIGNAL_FLAGS_NONE,
                [](GDBusConnection *, const gchar *, const gchar *, const gchar *,
                   const gchar *, GVariant *parameters, gpointer userData) {
                    const gchar *comp = nullptr;
                    const gchar *shortcut = nullptr;
                    gint64 ts = 0;
                    if (parameters && g_variant_is_of_type(parameters, G_VARIANT_TYPE("(ssx)"))) {
                        g_variant_get(parameters, "(&s&sx)", &comp, &shortcut, &ts);
                        if (shortcut && std::strcmp(shortcut, "activate application launcher") == 0) {
                            static_cast<DockApp *>(userData)->signalMetaToggle();
                        }
                    }
                },
                this,
                nullptr);

            // Also expose org.liquiddock.Dock /Dock ToggleFullscreenPeek() for manual scripting/shortcuts
            static const gchar kDockXml[] =
                "<node>"
                "  <interface name='org.liquiddock.Dock'>"
                "    <method name='ToggleFullscreenPeek'/>"
                "  </interface>"
                "</node>";
            introspection = g_dbus_node_info_new_for_xml(kDockXml, nullptr);
            if (introspection && introspection->interfaces && introspection->interfaces[0]) {
                static const GDBusInterfaceVTable kVTable = {
                    .method_call = [](GDBusConnection *, const gchar *, const gchar *,
                                      const gchar *, const gchar *methodName, GVariant *,
                                      GDBusMethodInvocation *invocation, gpointer userData) {
                        if (methodName && std::strcmp(methodName, "ToggleFullscreenPeek") == 0) {
                            static_cast<DockApp *>(userData)->signalMetaToggle();
                        }
                        g_dbus_method_invocation_return_value(invocation, nullptr);
                    },
                    .get_property = nullptr,
                    .set_property = nullptr,
                };
                objRegId = g_dbus_connection_register_object(
                    bus, "/Dock", introspection->interfaces[0], &kVTable, this, nullptr, nullptr);
                nameOwnerId = g_bus_own_name_on_connection(
                    bus, "org.liquiddock.Dock", G_BUS_NAME_OWNER_FLAGS_REPLACE,
                    nullptr, nullptr, nullptr, nullptr);
            }
        }

        g_main_loop_run(m_dbusLoop);

        if (bus) {
            if (nameOwnerId) g_bus_unown_name(nameOwnerId);
            if (objRegId) g_dbus_connection_unregister_object(bus, objRegId);
            if (kgaSubId) g_dbus_connection_signal_unsubscribe(bus, kgaSubId);
            g_object_unref(bus);
        }
        if (introspection) g_dbus_node_info_unref(introspection);

        g_main_context_pop_thread_default(m_dbusCtx);
    });
}

void DockApp::shutdownMetaShortcutWatcher() {
    if (m_dbusLoop) {
        g_main_loop_quit(m_dbusLoop);
    }
    if (m_dbusThread.joinable()) {
        m_dbusThread.join();
    }
    if (m_dbusLoop) {
        g_main_loop_unref(m_dbusLoop);
        m_dbusLoop = nullptr;
    }
    if (m_dbusCtx) {
        g_main_context_unref(m_dbusCtx);
        m_dbusCtx = nullptr;
    }
}

void DockApp::onMetaTriggered() {
    auto now = std::chrono::steady_clock::now();
    if (std::chrono::duration_cast<std::chrono::milliseconds>(now - m_lastMetaTime).count() < 140) {
        return;
    }
    m_lastMetaTime = now;

    if (m_fullscreenPeek) {
        exitFullscreenPeek(true);
        return;
    }
    if (m_showingDesktop) return;

    const bool hiddenByFullscreen = m_fullscreenActive && m_config.hide_on_fullscreen;
    const bool hiddenByDodge = dodgeEnabled();
    if (hiddenByFullscreen || hiddenByDodge) {
        enterFullscreenPeek();
    }
}


void DockApp::handleInotify() {
    char buf[4096] __attribute__((aligned(__alignof__(struct inotify_event))));
    bool configModified = false, appsChanged = false;
    while (true) {
        ssize_t len = read(m_inotifyFd, buf, sizeof(buf));
        if (len <= 0) break;
        for (char *ptr = buf; ptr < buf + len;) {
            auto *ev = reinterpret_cast<struct inotify_event *>(ptr);
            if (ev->wd != m_inotifyWd && ev->len && std::string_view(ev->name).ends_with(".desktop")) {
                appsChanged = true;
            }
            if (ev->wd == m_inotifyWd && ev->len > 0 && std::strcmp(ev->name, "config.ini") == 0) {
                configModified = true;
            }
            ptr += sizeof(struct inotify_event) + ev->len;
        }
    }
    if (appsChanged) m_launcher.index().refresh();
    if (configModified && std::chrono::steady_clock::now() > m_ignoreConfigUntil) {
        m_config = loadConfig();
        selectActiveMonitor(true);
        m_backdrop.setMaxFps(effectiveBackdropFps());
        int cw = std::max(440, static_cast<int>(m_config.clock_size * (m_config.clock_show_seconds ? 6.4f : 4.8f)));
        int ch = static_cast<int>(m_config.clock_size * 1.45f + m_config.clock_date_size * 2.2f + 46.0f);
        int cy = std::max(12, static_cast<int>(m_screenH * m_config.clock_y_ratio - ch * 0.45f));
        m_backdrop.setClockSampleRect(RectI{m_outputX + (m_screenW - cw) / 2, m_outputY + cy, cw, ch});
        rebuildItems();
        reconfigureLayerSurface();
        updateBackdropOverlayWindow();
        wakeRender();
        if (m_launcher.isOpen()) m_launcher.onBackdropUpdated();
    }
}


void DockApp::rebuildItems() {
    struct PrevAnim {
        Spring1D scaleSpring{1.0f, 0.0f};
        Spring1D pressSpring{0.0f, 0.0f};
        Spring1D offsetSpring{0.0f, 0.0f};
        float bouncePhase = 0.0f;
        Spring1D presenceSpring{1.0f, 0.0f};
        Spring1D hoverBloom;
        float runningGlow = 0.0f;
        Spring1D activeGlowSpring{0.0f, 0.0f};
        float minDim = 0.0f;
        float restCx = 0.0f;
        float restCy = 0.0f;
        float cx = 0.0f;
        float cy = 0.0f;
        float drawSize = 46.0f;
        int order = 0;
    };
    std::unordered_map<std::string, PrevAnim> prevAnim;
    for (size_t i = 0; i < m_items.size(); ++i) {
        const auto &it = m_items[i];
        prevAnim[it.id] = {
            it.scaleSpring, it.pressSpring, it.offsetSpring, it.bouncePhase, it.presenceSpring,
            it.hoverBloom, it.runningGlow, it.activeGlowSpring, it.minDim,
            it.restCx, it.restCy, it.cx, it.cy, it.drawSize, static_cast<int>(i)
        };
    }

    auto applyPrevOrNew = [&](DockItem &item) {
        if (auto it = prevAnim.find(item.id); it != prevAnim.end()) {
            item.scaleSpring = it->second.scaleSpring;
            item.pressSpring = it->second.pressSpring;
            item.offsetSpring = it->second.offsetSpring;
            item.bouncePhase = it->second.bouncePhase;
            item.presenceSpring = it->second.presenceSpring;
            item.hoverBloom = it->second.hoverBloom;
            item.runningGlow = it->second.runningGlow;
            item.activeGlowSpring = it->second.activeGlowSpring;
            item.minDim = it->second.minDim;
            item.restCx = it->second.restCx;
            item.restCy = it->second.restCy;
            item.cx = it->second.cx;
            item.cy = it->second.cy;
            item.drawSize = it->second.drawSize;
            item.removing = false;
        } else {
            item.presenceSpring.snap(m_itemsInitialized ? 0.0f : 1.0f);
            if (m_itemsInitialized) item.presenceSpring.vel = 1.2f; // lively pop-in impulse
            item.runningGlow = item.windowUuids.empty() ? 0.0f : 1.0f;
            item.activeGlowSpring.snap(item.active ? 1.0f : 0.0f);
            item.minDim = item.minimizedOnly ? 1.0f : 0.0f;
            item.drawSize = m_config.icon_size;
            item.removing = false;
        }
    };

    std::vector<DockItem> pinnedItems;

    // 0. App Menu / Launcher icon on the left
    {
        DockItem search;
        search.id = "__launcher__";
        search.label = "Меню приложений";
        search.pinned = true;
        search.isLauncher = true;
        applyPrevOrNew(search);
        search.presenceSpring.snap(1.0f);
        pinnedItems.push_back(std::move(search));
    }

    // 1. Pinned apps
    for (const auto &pinId : m_config.pinned_apps) {
        DockItem item;
        item.id = pinId;
        item.pinned = true;
        if (const auto *de = m_catalog.findByAppId(pinId)) {
            item.label = de->name;
            item.iconName = !de->icon.empty() ? de->icon : pinId;
        } else {
            item.label = pinId;
            item.iconName = pinId;
        }
        applyPrevOrNew(item);
        pinnedItems.push_back(std::move(item));
    }

    // Build window logic map for deterministic sorting
    std::unordered_map<std::string, WindowLogicInfo> winInfoMap;
    winInfoMap.reserve(m_windows.size());
    for (const auto &[uuid, w] : m_windows) {
        if (w) winInfoMap[uuid] = w->toLogicInfo();
    }

    // 2. Running windows matched against pinned apps via id + StartupWMClass + resourceName
    std::vector<DockItem> unpinned;
    for (const auto &[uuid, w] : m_windows) {
        if (!w || !w->ready) continue;
        if (w->appId.empty() && w->resourceName.empty() && w->title.empty()) continue;
        if (isIgnoredDockWindow(winInfoMap[uuid])) continue;

        bool isAct = !m_showingDesktop &&
                     (w->state & WinState::Active) &&
                     !(w->state & WinState::Minimized);
        bool isAttn = (w->state & WinState::DemandsAttention) != 0;
        // Only a focus transition counts. Title and geometry changes are frequent.
        if (!isAct) w->usageRecorded = false;
        else if (!w->usageRecorded) {
            if (const auto *app = m_catalog.findByWindow(w->appId, w->resourceName, w->title)) {
                if (app->visible) m_launcher.index().recordUse(app->id);
                w->usageRecorded = true;
            }
        }

        bool matched = false;
        for (auto &item : pinnedItems) {
            if (item.isLauncher) continue;
            if (m_catalog.matchesPinned(item.id, w->appId, w->resourceName, w->title)) {
                item.windowUuids.push_back(uuid);
                if (isAct) item.active = true;
                if (isAttn) item.demandsAttention = true;
                if (item.iconName.empty() && !w->iconName.empty()) item.iconName = w->iconName;
                matched = true;
                break;
            }
        }
        if (matched) continue;

        const DesktopEntry *winDe = m_catalog.findByWindow(w->appId, w->resourceName, w->title);
        std::string canonicalId = winDe ? winDe->id : (!w->appId.empty() ? w->appId : w->resourceName);

        for (auto &item : unpinned) {
            if (logicIdsMatch(item.id, canonicalId) ||
                m_catalog.matchesPinned(item.id, w->appId, w->resourceName, w->title)) {
                item.windowUuids.push_back(uuid);
                if (isAct) item.active = true;
                if (isAttn) item.demandsAttention = true;
                matched = true;
                break;
            }
        }
        if (!matched) {
            DockItem item;
            item.id = canonicalId;
            item.pinned = false;
            item.windowUuids.push_back(uuid);
            item.active = isAct;
            item.demandsAttention = isAttn;
            if (winDe) {
                item.label = winDe->name;
                item.iconName = !winDe->icon.empty() ? winDe->icon : w->iconName;
            } else {
                item.label = truncateUtf8Label(!w->title.empty() ? w->title : canonicalId);
                item.iconName = !w->iconName.empty() ? w->iconName : canonicalId;
            }
            applyPrevOrNew(item);
            unpinned.push_back(std::move(item));
        }
    }

    // Preserve vanishing items IN THEIR EXACT PREVIOUS SLOT ORDER so middle-closing apps
    // collapse smoothly in place instead of teleporting to the end of the dock!
    if (m_itemsInitialized) {
        for (size_t i = 0; i < m_items.size(); ++i) {
            const auto &oldItem = m_items[i];
            if (oldItem.isLauncher || oldItem.presenceSpring.val <= 0.01f) continue;
            bool exists = std::any_of(pinnedItems.begin(), pinnedItems.end(), [&](const DockItem &n) {
                return n.id == oldItem.id;
            }) || std::any_of(unpinned.begin(), unpinned.end(), [&](const DockItem &n) {
                return n.id == oldItem.id;
            });
            if (!exists) {
                DockItem dying = oldItem;
                dying.removing = true;
                dying.active = false;
                dying.demandsAttention = false;
                dying.windowUuids.clear();
                if (dying.pinned) {
                    auto pos = pinnedItems.begin() + std::min(i, pinnedItems.size());
                    pinnedItems.insert(pos, std::move(dying));
                } else {
                    unpinned.push_back(std::move(dying));
                }
            }
        }
    }

    // Sort all unpinned items (live + dying) by previous order so zero icons ever shuffle or jump!
    std::stable_sort(unpinned.begin(), unpinned.end(), [&](const DockItem &a, const DockItem &b) {
        auto ia = prevAnim.find(a.id);
        auto ib = prevAnim.find(b.id);
        int oa = (ia != prevAnim.end()) ? ia->second.order : 1000000;
        int ob = (ib != prevAnim.end()) ? ib->second.order : 1000000;
        if (oa != ob) return oa < ob;
        return a.id < b.id;
    });

    std::vector<DockItem> next;
    next.reserve(pinnedItems.size() + unpinned.size());
    for (auto &p : pinnedItems) next.push_back(std::move(p));
    for (auto &u : unpinned) next.push_back(std::move(u));

    for (auto &item : next) {
        if (!item.windowUuids.empty()) {
            item.windowUuids = sortAppWindowsTopFirst(item.windowUuids, winInfoMap, m_stackingOrder);
            if (m_showingDesktop) {
                item.active = false;
                item.minimizedOnly = true;
            } else {
                bool allMin = true;
                for (const auto &u : item.windowUuids) {
                    auto it = m_windows.find(u);
                    if (it != m_windows.end() && !(it->second->state & WinState::Minimized)) {
                        allMin = false;
                        break;
                    }
                }
                item.minimizedOnly = allMin;
            }
        } else {
            item.active = false;
            item.minimizedOnly = false;
            item.demandsAttention = false;
        }
    }

    m_items = std::move(next);
    if (m_configured) {
        computeLayout();
        // Pinning a running window can change the slot of several icons.
        // Preserve their displayed centers, then let the offset springs settle.
        for (size_t i = 0; i < m_items.size(); ++i) {
            auto &item = m_items[i];
            auto old = prevAnim.find(item.id);
            if (old == prevAnim.end() || old->second.order == static_cast<int>(i) || m_dragging) continue;
            float &center = isHorizontal() ? item.cx : item.cy;
            float previous = isHorizontal() ? old->second.cx : old->second.cy;
            item.offsetSpring.val += previous - center;
            center = previous;
        }
    }
}

void DockApp::openDockSettings() {
    if (m_dockSettings.isOpen()) return;
    m_dockSettings.open(m_compositor, m_shm, m_xdgWmBase, &m_config, SettingsMode::Dock,
                        [this](bool layoutChanged, bool, bool persist) {
                            m_backdrop.setMaxFps(effectiveBackdropFps());
                            if (layoutChanged) reconfigureLayerSurface();
                            if (persist) {
                                m_ignoreConfigUntil = std::chrono::steady_clock::now() + std::chrono::milliseconds(400);
                                saveConfig(m_config);
                            }
                            updateFullscreenState();
                            updateBackdropOverlayWindow();
                            wakeRender();
                            if (m_launcher.isOpen()) m_launcher.onBackdropUpdated();
                        }, [this](int i) -> cairo_surface_t * {
                            if (size_t(i + 1) < m_items.size()) return getDockIconSurface(m_items[i + 1]);
                            DockItem sample;
                            static const char *names[] = {"folder", "web-browser", "utilities-terminal"};
                            sample.iconName = sample.label = names[i];
                            return getDockIconSurface(sample);
                        });
}


// BOOTTIME includes suspend. MONOTONIC excludes it and both ignore wall clock changes.
static int64_t suspendedMilliseconds() {
    timespec boot{}, awake{};
    clock_gettime(CLOCK_MONOTONIC, &awake);
    clock_gettime(CLOCK_BOOTTIME, &boot);
    return (boot.tv_sec - awake.tv_sec) * 1000 + (boot.tv_nsec - awake.tv_nsec) / 1000000;
}

int DockApp::run() {
    const auto suspendedAtStart = suspendedMilliseconds();
    int wlFd = wl_display_get_fd(m_display);
    int backdropFd = m_backdrop.notifyFd();
    int previewThumbFd = m_preview.notifyFd();

    while (m_running) {
        if (!prepareWaylandRead(m_display)) {
            requestRestart();
            break;
        }
        if (!m_running) {
            wl_display_cancel_read(m_display);
            break;
        }

        struct pollfd fds[10];
        int nfds = 0;
        int idxWl = nfds++;
        fds[idxWl].fd = wlFd;
        fds[idxWl].events = POLLIN;

        int idxLauncher = nfds++;
        fds[idxLauncher] = {m_launcher.index().fd(), POLLIN, 0};

        int idxInotify = -1;
        if (m_inotifyFd >= 0) {
            idxInotify = nfds++;
            fds[idxInotify].fd = m_inotifyFd;
            fds[idxInotify].events = POLLIN;
        }

        int idxBackdrop = -1;
        if (backdropFd >= 0) {
            idxBackdrop = nfds++;
            fds[idxBackdrop].fd = backdropFd;
            fds[idxBackdrop].events = POLLIN;
        }

        int idxTimer = -1;
        if (m_timerFd >= 0) {
            idxTimer = nfds++;
            fds[idxTimer].fd = m_timerFd;
            fds[idxTimer].events = POLLIN;
        }

        int idxHideTimer = -1;
        if (m_hideTimerFd >= 0) {
            idxHideTimer = nfds++;
            fds[idxHideTimer].fd = m_hideTimerFd;
            fds[idxHideTimer].events = POLLIN;
        }

        int idxMeta = -1;
        if (m_metaEventFd >= 0) {
            idxMeta = nfds++;
            fds[idxMeta].fd = m_metaEventFd;
            fds[idxMeta].events = POLLIN;
        }

        int idxPreviewOpen = -1;
        if (m_previewOpenTimerFd >= 0) {
            idxPreviewOpen = nfds++;
            fds[idxPreviewOpen].fd = m_previewOpenTimerFd;
            fds[idxPreviewOpen].events = POLLIN;
        }

        int idxPreviewClose = -1;
        if (m_previewCloseTimerFd >= 0) {
            idxPreviewClose = nfds++;
            fds[idxPreviewClose].fd = m_previewCloseTimerFd;
            fds[idxPreviewClose].events = POLLIN;
        }

        int idxPreviewThumb = -1;
        if (previewThumbFd >= 0) {
            idxPreviewThumb = nfds++;
            fds[idxPreviewThumb].fd = previewThumbFd;
            fds[idxPreviewThumb].events = POLLIN;
        }

        int ret = poll(fds, nfds, -1);
        if (ret < 0) {
            wl_display_cancel_read(m_display);
            if (errno == EINTR) continue;
            requestRestart();
            break;
        }

        if (idxTimer >= 0 && (fds[idxTimer].revents & POLLIN) &&
            suspendedMilliseconds() - suspendedAtStart > 500) {
            wl_display_cancel_read(m_display);
            std::cerr << "[liquid-dock] Resumed from sleep, restarting Wayland and Vulkan session\n";
            requestRestart();
            break;
        }
        if (!dispatchWaylandRead(m_display, fds[idxWl].revents)) {
            requestRestart();
            break;
        }
        if (!m_running) break;

        if ((fds[idxLauncher].revents & POLLIN) && m_launcher.consumeUpdate(m_catalog)) {
            rebuildItems();
            reconfigureLayerSurface();
            wakeRender();
        }

        if (idxMeta >= 0 && (fds[idxMeta].revents & POLLIN)) {
            uint64_t cnt = 0;
            ssize_t r = read(m_metaEventFd, &cnt, sizeof(cnt));
            (void)r;
            onMetaTriggered();
        }

        if (idxPreviewOpen >= 0 && (fds[idxPreviewOpen].revents & POLLIN)) {
            uint64_t exp = 0;
            ssize_t r = read(m_previewOpenTimerFd, &exp, sizeof(exp));
            (void)r;
            std::string pendingId = m_previewPendingId;
            m_previewPendingId.clear();
            const int hit = itemUnderPointer();
            if (!pendingId.empty() && hit >= 0 && m_pressedId.empty() && !m_launcher.isOpen() &&
                pendingId != m_previewDismissedId && m_items[hit].id == pendingId) {
                openPreviewForItem(hit);
            }
        }

        if (idxPreviewClose >= 0 && (fds[idxPreviewClose].revents & POLLIN)) {
            uint64_t exp = 0;
            ssize_t r = read(m_previewCloseTimerFd, &exp, sizeof(exp));
            (void)r;
            m_previewCloseArmed = false;
            const int hit = itemUnderPointer();
            bool hoveringPreviewed = hit >= 0 && m_preview.isOpen() && m_items[hit].id == m_preview.appId();
            if (m_preview.isOpen() && !m_pointerInsidePreview && !hoveringPreviewed) {
                m_preview.requestClose();
            }
        }

        if (idxPreviewThumb >= 0 && (fds[idxPreviewThumb].revents & POLLIN)) {
            m_preview.consumeNotify();
            if (m_preview.isOpen()) {
                m_preview.onThumbUpdated();
            }
        }

        if (idxInotify >= 0 && (fds[idxInotify].revents & POLLIN)) {
            handleInotify();
        }

        if (idxHideTimer >= 0 && (fds[idxHideTimer].revents & POLLIN)) {
            uint64_t exp = 0;
            ssize_t r = read(m_hideTimerFd, &exp, sizeof(exp));
            (void)r;
            if (m_hideGraceActive) {
                m_hideGraceActive = false;
                wakeRender();
            }
        }

        if (idxBackdrop >= 0 && (fds[idxBackdrop].revents & POLLIN)) {
            m_backdrop.consumeNotify();
            if (m_launcher.isOpen()) {
                m_launcher.onBackdropUpdated();
            } else if (m_preview.isOpen()) {
                m_preview.onBackdropUpdated();
            }
            if (!isDockHidden()) {
                m_needsRedraw = true;
                requestFrame();
            }
        }

        if (idxTimer >= 0 && (fds[idxTimer].revents & POLLIN)) {
            uint64_t expirations = 0;
            ssize_t r = read(m_timerFd, &expirations, sizeof(expirations));
            (void)r;

            // Watchdog: recover if a Wayland frame callback ever stalls during fullscreen/output transitions
            if (m_frameCallback && (m_needsRedraw || m_animating)) {
                auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now() - m_frameCallbackTime).count();
                if (elapsedMs >= 150) {
                    wl_callback_destroy(m_frameCallback);
                    m_frameCallback = nullptr;
                    render();
                }
            }
            if (m_fullscreenActive && m_config.hide_on_fullscreen && !m_fullscreenPeek &&
                m_visibility > 0.01f && !m_animating &&
                std::chrono::steady_clock::now() >= m_suppressFsHideUntil) {
                wakeRender();
            }

            if (m_hasAttentionItem && !isDockHidden() && !m_animating) {
                wakeRender();
            }
            if (++m_desktopRetryTicks >= 6) {
                m_desktopRetryTicks = 0;
                m_backdrop.retryFailedOverlays();
                if (!m_backdrop.hasDesktopStream()) {
                    m_backdrop.ensureDesktopStream();
                }
            }
            if (m_glassState) {
                SampledColor c = m_backdrop.getClockBackdropColor();
                if (c.valid) {
                    m_glassState->clock_bg_r = c.r;
                    m_glassState->clock_bg_g = c.g;
                    m_glassState->clock_bg_b = c.b;
                    m_glassState->clock_bg_valid = 1;
                }
            }
        }
    }
    return m_restart ? 1 : 0;
}

} // namespace liquiddock
