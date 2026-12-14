#include "core/dock_app.h"
#include "render/dock_cairo_helpers.h"

#include <sys/mman.h>
#include <unistd.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <iostream>
#include <sstream>
#include <unordered_set>

namespace liquiddock {

namespace {

static const wl_registry_listener kRegistryListener = {
    .global = [](void *data, wl_registry *, uint32_t name, const char *iface, uint32_t ver) {
        static_cast<DockApp *>(data)->onRegistryGlobal(name, iface, ver);
    },
    .global_remove = [](void *data, wl_registry *, uint32_t name) {
        static_cast<DockApp *>(data)->onRegistryGlobalRemove(name);
    }
};

static const wl_output_listener kOutputListener = {
    .geometry = [](void *data, wl_output *, int32_t x, int32_t y, int32_t, int32_t, int32_t,
                   const char *, const char *, int32_t) {
        auto *bo = static_cast<DockApp::BoundOutput *>(data);
        bo->owner->onOutputGeometry(bo, x, y);
    },
    .mode = [](void *data, wl_output *, uint32_t flags, int32_t width, int32_t height, int32_t refresh) {
        if (flags & WL_OUTPUT_MODE_CURRENT) {
            auto *bo = static_cast<DockApp::BoundOutput *>(data);
            bo->owner->onOutputMode(bo, width, height, refresh);
        }
    },
    .done = [](void *data, wl_output *) {
        auto *bo = static_cast<DockApp::BoundOutput *>(data);
        bo->owner->onOutputDone(bo);
    },
    .scale = [](void *data, wl_output *, int32_t factor) {
        auto *bo = static_cast<DockApp::BoundOutput *>(data);
        bo->owner->onOutputScale(bo, factor);
    },
    .name = [](void *data, wl_output *, const char *name) {
        auto *bo = static_cast<DockApp::BoundOutput *>(data);
        bo->owner->onOutputName(bo, name);
    },
    .description = [](void *data, wl_output *, const char *desc) {
        auto *bo = static_cast<DockApp::BoundOutput *>(data);
        bo->owner->onOutputDescription(bo, desc);
    },
};

static const xdg_wm_base_listener kXdgWmBaseListener = {
    .ping = [](void *, xdg_wm_base *wm, uint32_t serial) {
        xdg_wm_base_pong(wm, serial);
    }
};

static const zwlr_layer_surface_v1_listener kLayerSurfaceListener = {
    .configure = [](void *data, zwlr_layer_surface_v1 *, uint32_t serial, uint32_t w, uint32_t h) {
        static_cast<DockApp *>(data)->onLayerConfigure(serial, w, h);
    },
    .closed = [](void *data, zwlr_layer_surface_v1 *) {
        static_cast<DockApp *>(data)->onLayerClosed();
    }
};

static const zwlr_layer_surface_v1_listener kPeekShieldLayerListener = {
    .configure = [](void *data, zwlr_layer_surface_v1 *, uint32_t serial, uint32_t w, uint32_t h) {
        static_cast<DockApp *>(data)->onPeekShieldConfigure(serial, w, h);
    },
    .closed = [](void *data, zwlr_layer_surface_v1 *) {
        static_cast<DockApp *>(data)->onPeekShieldClosed();
    }
};

static const wl_pointer_listener kPointerListener = {
    .enter = [](void *data, wl_pointer *, uint32_t serial, wl_surface *surface, wl_fixed_t sx, wl_fixed_t sy) {
        static_cast<DockApp *>(data)->onPointerEnter(serial, surface, wl_fixed_to_double(sx), wl_fixed_to_double(sy));
    },
    .leave = [](void *data, wl_pointer *, uint32_t, wl_surface *surface) {
        static_cast<DockApp *>(data)->onPointerLeave(surface);
    },
    .motion = [](void *data, wl_pointer *, uint32_t, wl_fixed_t sx, wl_fixed_t sy) {
        static_cast<DockApp *>(data)->onPointerMotion(wl_fixed_to_double(sx), wl_fixed_to_double(sy));
    },
    .button = [](void *data, wl_pointer *, uint32_t serial, uint32_t, uint32_t button, uint32_t state) {
        static_cast<DockApp *>(data)->onPointerButton(serial, button, state);
    },
    .axis = [](void *data, wl_pointer *, uint32_t, uint32_t axis, wl_fixed_t value) {
        static_cast<DockApp *>(data)->onPointerAxis(axis, wl_fixed_to_double(value));
    },
    .frame = [](void *, wl_pointer *) {},
    .axis_source = [](void *, wl_pointer *, uint32_t) {},
    .axis_stop = [](void *, wl_pointer *, uint32_t, uint32_t) {},
    .axis_discrete = [](void *, wl_pointer *, uint32_t, int32_t) {},
    .axis_value120 = [](void *, wl_pointer *, uint32_t, int32_t) {},
    .axis_relative_direction = [](void *, wl_pointer *, uint32_t, uint32_t) {},
};

static const wl_keyboard_listener kKeyboardListener = {
    .keymap = [](void *data, wl_keyboard *, uint32_t format, int32_t fd, uint32_t size) {
        static_cast<DockApp *>(data)->onKeyboardKeymap(format, fd, size);
    },
    .enter = [](void *data, wl_keyboard *, uint32_t, wl_surface *surface, wl_array *) {
        static_cast<DockApp *>(data)->onKeyboardEnter(surface);
    },
    .leave = [](void *data, wl_keyboard *, uint32_t, wl_surface *surface) {
        static_cast<DockApp *>(data)->onKeyboardLeave(surface);
    },
    .key = [](void *data, wl_keyboard *, uint32_t, uint32_t, uint32_t key, uint32_t state) {
        static_cast<DockApp *>(data)->onKeyboardKey(key, state);
    },
    .modifiers = [](void *data, wl_keyboard *, uint32_t, uint32_t dep, uint32_t lat, uint32_t loc, uint32_t grp) {
        static_cast<DockApp *>(data)->onKeyboardModifiers(dep, lat, loc, grp);
    },
    .repeat_info = [](void *, wl_keyboard *, int32_t, int32_t) {},
};

static const wl_seat_listener kSeatListener = {
    .capabilities = [](void *data, wl_seat *, uint32_t caps) {
        static_cast<DockApp *>(data)->onSeatCapabilities(caps);
    },
    .name = [](void *, wl_seat *, const char *) {}
};

static const org_kde_plasma_window_management_listener kWinMgmtListener = {
    .show_desktop_changed = [](void *data, org_kde_plasma_window_management *, uint32_t state) {
        static_cast<DockApp *>(data)->onShowDesktopChanged(state);
    },
    .window = [](void *, org_kde_plasma_window_management *, uint32_t) {},
    .stacking_order_changed = [](void *, org_kde_plasma_window_management *, wl_array *) {},
    .stacking_order_uuid_changed = [](void *data, org_kde_plasma_window_management *, const char *uuids) {
        static_cast<DockApp *>(data)->onStackingOrderChanged(uuids);
    },
    .window_with_uuid = [](void *data, org_kde_plasma_window_management *, uint32_t id, const char *uuid) {
        static_cast<DockApp *>(data)->onPlasmaWindowWithUuid(id, uuid);
    }
};

} // namespace

void DockApp::bindWaylandRegistry() {
    m_registry = wl_display_get_registry(m_display);
    wl_registry_add_listener(m_registry, &kRegistryListener, this);
}

void DockApp::onRegistryGlobal(uint32_t name, const char *interface, uint32_t version) {
    if (std::strcmp(interface, wl_compositor_interface.name) == 0) {
        m_compositor = static_cast<wl_compositor *>(
            wl_registry_bind(m_registry, name, &wl_compositor_interface, std::min(version, 4u)));
    } else if (std::strcmp(interface, wl_shm_interface.name) == 0) {
        m_shm = static_cast<wl_shm *>(
            wl_registry_bind(m_registry, name, &wl_shm_interface, 1));
    } else if (std::strcmp(interface, wl_seat_interface.name) == 0) {
        m_seat = static_cast<wl_seat *>(
            wl_registry_bind(m_registry, name, &wl_seat_interface, std::min(version, 7u)));
        wl_seat_add_listener(m_seat, &kSeatListener, this);
    } else if (std::strcmp(interface, wl_output_interface.name) == 0) {
        auto bo = std::make_unique<BoundOutput>();
        bo->owner = this;
        bo->info.wlName = name;
        bo->info.output = static_cast<wl_output *>(
            wl_registry_bind(m_registry, name, &wl_output_interface, std::min(version, 4u)));
        wl_output_add_listener(bo->info.output, &kOutputListener, bo.get());
        m_monitors.push_back(std::move(bo));
    } else if (std::strcmp(interface, zwlr_layer_shell_v1_interface.name) == 0) {
        m_layerShellVersion = std::min(version, 4u);
        m_layerShell = static_cast<zwlr_layer_shell_v1 *>(
            wl_registry_bind(m_registry, name, &zwlr_layer_shell_v1_interface, m_layerShellVersion));
    } else if (std::strcmp(interface, xdg_wm_base_interface.name) == 0) {
        m_xdgWmBase = static_cast<xdg_wm_base *>(
            wl_registry_bind(m_registry, name, &xdg_wm_base_interface, std::min(version, 6u)));
        xdg_wm_base_add_listener(m_xdgWmBase, &kXdgWmBaseListener, this);
    } else if (std::strcmp(interface, org_kde_plasma_window_management_interface.name) == 0) {
        m_winMgmtVersion = std::min(version, 16u);
        m_winMgmt = static_cast<org_kde_plasma_window_management *>(
            wl_registry_bind(m_registry, name, &org_kde_plasma_window_management_interface, m_winMgmtVersion));
        org_kde_plasma_window_management_add_listener(m_winMgmt, &kWinMgmtListener, this);
    } else if (std::strcmp(interface, zkde_screencast_unstable_v1_interface.name) == 0) {
        m_screencast = static_cast<zkde_screencast_unstable_v1 *>(
            wl_registry_bind(m_registry, name, &zkde_screencast_unstable_v1_interface, std::min(version, 5u)));
    }
}

void DockApp::onRegistryGlobalRemove(uint32_t name) {
    for (size_t i = 0; i < m_monitors.size(); ++i) {
        if (m_monitors[i] && m_monitors[i]->info.wlName == name) {
            bool wasActive = (m_monitors[i]->info.output == m_output);
            if (m_monitors[i]->info.output) {
                wl_output_destroy(m_monitors[i]->info.output);
            }
            m_monitors.erase(m_monitors.begin() + static_cast<ptrdiff_t>(i));
            if (wasActive) {
                m_output = nullptr;
                m_activeMonitorIdx = -1;
                selectActiveMonitor(true);
            }
            return;
        }
    }
}

void DockApp::onOutputGeometry(BoundOutput *out, int x, int y) {
    if (!out) return;
    out->info.x = x;
    out->info.y = y;
}

void DockApp::onOutputMode(BoundOutput *out, int width, int height, int refreshMhz) {
    if (!out || width <= 0 || height <= 0) return;
    out->info.width = width;
    out->info.height = height;
    out->info.modeReceived = true;
    if (refreshMhz > 0) {
        out->info.refreshHz = std::clamp((refreshMhz + 500) / 1000, 30, 360);
    }
}

void DockApp::onOutputScale(BoundOutput *out, int scale) {
    if (!out || scale <= 0) return;
    out->info.scale = scale;
}

void DockApp::onOutputName(BoundOutput *out, const char *name) {
    if (!out || !name) return;
    out->info.name = name;
}

void DockApp::onOutputDescription(BoundOutput *out, const char *desc) {
    if (!out || !desc) return;
    out->info.description = desc;
}

void DockApp::onOutputDone(BoundOutput *out) {
    if (!out) return;
    out->info.done = true;
    selectActiveMonitor(m_layerSurface != nullptr);
}

void DockApp::selectActiveMonitor(bool allowRecreate) {
    if (m_monitors.empty()) return;

    std::vector<MonitorInfo> list;
    list.reserve(m_monitors.size());
    for (const auto &bo : m_monitors) {
        list.push_back(bo->info);
    }

    const std::string &selector = !m_outputOverride.empty() ? m_outputOverride : m_config.output_name;
    int idx = selectMonitorIndex(list, selector);
    if (idx < 0 || idx >= static_cast<int>(m_monitors.size())) return;

    const MonitorInfo &sel = m_monitors[idx]->info;
    bool outputChanged = (m_output != sel.output);
    bool geoChanged = (m_outputX != sel.x || m_outputY != sel.y ||
                       (sel.width > 0 && m_screenW != sel.width) ||
                       (sel.height > 0 && m_screenH != sel.height) ||
                       m_screenRefreshHz != sel.refreshHz ||
                       m_outputName != sel.name);

    m_activeMonitorIdx = idx;
    m_output = sel.output;
    m_outputName = sel.name;
    m_outputX = sel.x;
    m_outputY = sel.y;
    if (sel.width > 0 && sel.height > 0) {
        m_screenW = sel.width;
        m_screenH = sel.height;
    }
    if (sel.refreshHz > 0) {
        m_screenRefreshHz = sel.refreshHz;
    }

    if (outputChanged || geoChanged) {
        std::cerr << "[liquid-dock] Active monitor [" << idx << "/" << m_monitors.size() << "]: "
                  << (m_outputName.empty() ? "default" : m_outputName)
                  << " " << m_screenW << "x" << m_screenH << "+" << m_outputX << "+" << m_outputY
                  << " @ " << m_screenRefreshHz << " Hz\n";
    }

    if (allowRecreate && outputChanged && m_layerSurface && m_surface) {
        // Re-bind layer surface onto the newly selected wl_output
        zwlr_layer_surface_v1_destroy(m_layerSurface);
        m_layerSurface = zwlr_layer_shell_v1_get_layer_surface(
            m_layerShell, m_surface, m_output, ZWLR_LAYER_SHELL_V1_LAYER_TOP, "dock");
        zwlr_layer_surface_v1_add_listener(m_layerSurface, &kLayerSurfaceListener, this);
        zwlr_layer_surface_v1_set_keyboard_interactivity(
            m_layerSurface, ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_NONE);
        zwlr_layer_surface_v1_set_exclusive_zone(m_layerSurface, 0);
        reconfigureLayerSurface(true);
    }

    if (outputChanged || geoChanged) {
        m_backdrop.setMaxFps(effectiveBackdropFps());
        m_backdrop.setMonitor(m_outputName, m_outputX, m_outputY, m_screenW, m_screenH);
        updateCaptureGeometry();
        int cw = std::max(440, static_cast<int>(m_config.clock_size * (m_config.clock_show_seconds ? 6.4f : 4.8f)));
        int ch = static_cast<int>(m_config.clock_size * 1.45f + m_config.clock_date_size * 2.2f + 46.0f);
        int cy = std::max(12, static_cast<int>(m_screenH * m_config.clock_y_ratio - ch * 0.45f));
        m_backdrop.setClockSampleRect(RectI{m_outputX + (m_screenW - cw) / 2, m_outputY + cy, cw, ch});
        updateFullscreenState();
    }
}

void DockApp::onSeatCapabilities(uint32_t caps) {
    if ((caps & WL_SEAT_CAPABILITY_POINTER) && !m_pointer) {
        m_pointer = wl_seat_get_pointer(m_seat);
        wl_pointer_add_listener(m_pointer, &kPointerListener, this);
    } else if (!(caps & WL_SEAT_CAPABILITY_POINTER) && m_pointer) {
        wl_pointer_destroy(m_pointer);
        m_pointer = nullptr;
    }
    if ((caps & WL_SEAT_CAPABILITY_KEYBOARD) && !m_keyboard) {
        m_keyboard = wl_seat_get_keyboard(m_seat);
        wl_keyboard_add_listener(m_keyboard, &kKeyboardListener, this);
    } else if (!(caps & WL_SEAT_CAPABILITY_KEYBOARD) && m_keyboard) {
        wl_keyboard_destroy(m_keyboard);
        m_keyboard = nullptr;
    }
}


void DockApp::onStackingOrderChanged(const char *uuids) {
    m_stackingOrder.clear();
    if (uuids) {
        std::stringstream ss(uuids);
        std::string tok;
        while (std::getline(ss, tok, ';')) {
            if (!tok.empty()) m_stackingOrder.push_back(tok);
        }
    }
    // Keep fullscreen/occlusion and backdrop Z-order in exact sync with compositor stacking order
    updateFullscreenState();
    updateBackdropOverlayWindow();
}

void DockApp::onPlasmaWindowWithUuid(uint32_t id, const char *uuidStr) {
    if (!m_winMgmt || !uuidStr || uuidStr[0] == '\0') return;
    std::string uuid(uuidStr);
    if (m_windows.count(uuid)) return;

    auto win = std::make_unique<ManagedWindow>();
    win->owner = this;
    win->internalId = id;
    win->uuid = uuid;
    win->ready = (m_winMgmtVersion < 4);
    win->handle = org_kde_plasma_window_management_get_window_by_uuid(m_winMgmt, uuid.c_str());

    static const org_kde_plasma_window_listener kListener = {
        .title_changed = [](void *data, org_kde_plasma_window *, const char *title) {
            auto *w = static_cast<ManagedWindow *>(data);
            w->title = title ? title : "";
            if (w->ready) w->owner->onManagedWindowChanged();
        },
        .app_id_changed = [](void *data, org_kde_plasma_window *, const char *appId) {
            auto *w = static_cast<ManagedWindow *>(data);
            w->appId = appId ? appId : "";
            if (w->ready) w->owner->onManagedWindowChanged();
        },
        .state_changed = [](void *data, org_kde_plasma_window *, uint32_t flags) {
            auto *w = static_cast<ManagedWindow *>(data);
            w->state = flags;
            if (w->ready) w->owner->onManagedWindowChanged();
        },
        .virtual_desktop_changed = [](void *, org_kde_plasma_window *, int32_t) {},
        .themed_icon_name_changed = [](void *data, org_kde_plasma_window *, const char *name) {
            auto *w = static_cast<ManagedWindow *>(data);
            w->iconName = name ? name : "";
            if (w->ready) w->owner->onManagedWindowChanged();
        },
        .unmapped = [](void *data, org_kde_plasma_window *) {
            auto *w = static_cast<ManagedWindow *>(data);
            std::string u = w->uuid;
            DockApp *app = w->owner;
            app->onManagedWindowUnmapped(u);
        },
        .initial_state = [](void *data, org_kde_plasma_window *) {
            auto *w = static_cast<ManagedWindow *>(data);
            w->ready = true;
            w->owner->onManagedWindowChanged();
        },
        .parent_window = [](void *data, org_kde_plasma_window *, org_kde_plasma_window *parent) {
            auto *w = static_cast<ManagedWindow *>(data);
            w->hasParent = (parent != nullptr);
            if (w->ready) w->owner->onManagedWindowChanged();
        },
        .geometry = [](void *data, org_kde_plasma_window *, int32_t x, int32_t y, uint32_t wVal, uint32_t hVal) {
            auto *w = static_cast<ManagedWindow *>(data);
            w->geo = RectI{x, y, static_cast<int>(wVal), static_cast<int>(hVal)};
            if (w->ready) w->owner->onManagedWindowGeometryChanged();
        },
        .icon_changed = [](void *, org_kde_plasma_window *) {},
        .pid_changed = [](void *data, org_kde_plasma_window *, uint32_t pid) {
            auto *w = static_cast<ManagedWindow *>(data);
            w->pid = pid;
        },
        .virtual_desktop_entered = [](void *, org_kde_plasma_window *, const char *) {},
        .virtual_desktop_left = [](void *, org_kde_plasma_window *, const char *) {},
        .application_menu = [](void *, org_kde_plasma_window *, const char *, const char *) {},
        .activity_entered = [](void *, org_kde_plasma_window *, const char *) {},
        .activity_left = [](void *, org_kde_plasma_window *, const char *) {},
        .resource_name_changed = [](void *data, org_kde_plasma_window *, const char *rn) {
            auto *w = static_cast<ManagedWindow *>(data);
            w->resourceName = rn ? rn : "";
            if (w->ready) w->owner->onManagedWindowChanged();
        },
    };
    org_kde_plasma_window_add_listener(win->handle, &kListener, win.get());
    m_windows[uuid] = std::move(win);
}

void DockApp::onManagedWindowUnmapped(const std::string &uuid) {
    auto it = m_windows.find(uuid);
    if (it != m_windows.end()) {
        if (it->second && it->second->handle) {
            org_kde_plasma_window_destroy(it->second->handle);
        }
        m_windows.erase(it);
        onManagedWindowChanged();
    }
}

void DockApp::onShowDesktopChanged(uint32_t state) {
    bool showing = (state != 0);
    if (showing != m_showingDesktop) {
        m_showingDesktop = showing;
        if (showing) {
            disarmHideGraceTimer();
            if (m_fullscreenPeek) exitFullscreenPeek(false);
        }
        updateFullscreenState();
        rebuildItems();
        updateBackdropOverlayWindow();
        wakeRender();
    }
}

void DockApp::updateFullscreenState() {
    std::vector<WindowLogicInfo> infos;
    infos.reserve(m_windows.size());
    for (const auto &[uuid, w] : m_windows) {
        if (!w) continue;
        WindowLogicInfo info = w->toLogicInfo();
        // Translate global window geometry into active monitor-local space so fullscreen/maximized
        // windows on another monitor do not occlude this monitor's dock.
        info.x -= m_outputX;
        info.y -= m_outputY;
        if (info.w > 0 && info.h > 0 &&
            (info.x + info.w <= 0 || info.x >= m_screenW || info.y + info.h <= 0 || info.y >= m_screenH)) {
            continue;
        }
        infos.push_back(std::move(info));
    }

    ScreenOcclusionState occ = computeScreenOcclusion(
        infos, m_stackingOrder, m_showingDesktop, m_screenW, m_screenH);

    m_fullscreenUuid = occ.fullscreenUuid;

    // If the occluding context ended (fullscreen exited, or maximized app restored/closed), exit peek automatically
    const bool peekContextActive = m_peekForFullscreen
        ? occ.fullscreenActive
        : (occ.maximizedActive || m_config.auto_hide);
    if (m_fullscreenPeek && !peekContextActive) {
        m_fullscreenActive = occ.fullscreenActive;
        m_maximizedActive = occ.maximizedActive;
        exitFullscreenPeek(false);
        return;
    }

    if (occ.fullscreenActive != m_fullscreenActive || occ.maximizedActive != m_maximizedActive) {
        m_fullscreenActive = occ.fullscreenActive;
        m_maximizedActive = occ.maximizedActive;

        if (m_fullscreenActive && m_config.hide_on_fullscreen && !m_fullscreenPeek) {
            disarmHideGraceTimer();
            disarmPreviewOpenTimer();
            disarmPreviewCloseTimer();
            if (m_preview.isOpen()) m_preview.requestClose();
            m_pressedId.clear();
            m_hoveredIdx = -1;
            if (m_menuOpen) closeContextMenu();
            if (m_launcher.isOpen()) m_launcher.requestClose();
        }

        // CRITICAL: Always apply and commit input region immediately when occlusion mode flips
        // (e.g. fullscreen -> maximized while visibility == 0, otherwise the surface stays click-through!)
        bool inputChanged = updateInputRegion();
        if (inputChanged && m_surface && isDockHidden() && m_hiddenCleared) {
            wl_surface_commit(m_surface);
            if (m_display) wl_display_flush(m_display);
        }

        wakeRender();
    }
}

void DockApp::onManagedWindowGeometryChanged() {
    updateFullscreenState();
    updateBackdropOverlayWindow();
}

void DockApp::onManagedWindowChanged() {
    updateFullscreenState();
    rebuildItems();
    refreshOpenPreview();
    reconfigureLayerSurface();
    updateBackdropOverlayWindow();
    wakeRender();
}


void DockApp::enterFullscreenPeek() {
    if (m_fullscreenPeek || !m_compositor || !m_shm || !m_layerShell || !m_layerSurface) return;

    m_fullscreenPeek = true;
    m_peekForFullscreen = m_fullscreenActive && m_config.hide_on_fullscreen;
    m_peekFullscreenUuid = m_peekForFullscreen ? m_fullscreenUuid : std::string{};
    if (m_peekFullscreenUuid.empty()) {
        for (const auto &[uuid, wp] : m_windows) {
            if (!wp || !wp->ready) continue;
            if ((wp->state & WinState::Active) &&
                !(wp->state & (WinState::Minimized | WinState::SkipTaskbar))) {
                m_peekFullscreenUuid = uuid;
                break;
            }
        }
    }
    disarmHideGraceTimer();

    // 1. Promote dock surface to OVERLAY layer so it renders smoothly ON TOP OF the fullscreen app
    //    without minimizing, un-fullscreening, or hiding the fullscreen application!
    if (m_layerShellVersion >= 2) {
        zwlr_layer_surface_v1_set_layer(m_layerSurface, ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY);
    }
    updateInputRegion();
    wl_surface_commit(m_surface);

    // 2. Create a 100% transparent full-screen OVERLAY shield with EXCLUSIVE keyboard interactivity.
    //    This immediately steals Wayland focus from the fullscreen game, breaking pointer lock /
    //    confinement / XGrabPointer, forcing a visible left_ptr cursor everywhere on screen,
    //    and letting a single click on the game (or Esc / Meta) return seamlessly back to it.
    m_peekShieldConfigured = false;
    m_peekShieldExclusiveKbd = true;
    m_peekShieldSurface = wl_compositor_create_surface(m_compositor);
    m_peekShieldLayer = zwlr_layer_shell_v1_get_layer_surface(
        m_layerShell, m_peekShieldSurface, m_output, ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY, "liquid-dock-peek");
    zwlr_layer_surface_v1_add_listener(m_peekShieldLayer, &kPeekShieldLayerListener, this);
    zwlr_layer_surface_v1_set_anchor(
        m_peekShieldLayer,
        ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM |
        ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT | ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT);
    zwlr_layer_surface_v1_set_exclusive_zone(m_peekShieldLayer, -1);
    zwlr_layer_surface_v1_set_size(m_peekShieldLayer, 0, 0);
    zwlr_layer_surface_v1_set_keyboard_interactivity(
        m_peekShieldLayer, ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_EXCLUSIVE);
    wl_surface_commit(m_peekShieldSurface);

    updateBackdropOverlayWindow();
    if (m_display) wl_display_flush(m_display);
    wakeRender();
}

void DockApp::exitFullscreenPeek(bool refocusFullscreen) {
    if (!m_fullscreenPeek) return;

    m_fullscreenPeek = false;
    m_peekForFullscreen = false;
    std::string targetUuid = std::move(m_peekFullscreenUuid);
    m_peekFullscreenUuid.clear();

    if (m_pointerSurface == m_peekShieldSurface) {
        m_pointerSurface = nullptr;
    }
    if (m_peekShieldLayer) {
        zwlr_layer_surface_v1_destroy(m_peekShieldLayer);
        m_peekShieldLayer = nullptr;
    }
    if (m_peekShieldSurface) {
        wl_surface_destroy(m_peekShieldSurface);
        m_peekShieldSurface = nullptr;
    }
    if (m_peekShieldBuf) {
        wl_buffer_destroy(m_peekShieldBuf);
        m_peekShieldBuf = nullptr;
    }
    m_peekShieldConfigured = false;
    m_peekShieldExclusiveKbd = false;
    m_peekShieldW = 0;
    m_peekShieldH = 0;

    if (m_menuOpen) closeContextMenu();
    if (m_launcher.isOpen()) m_launcher.requestClose();
    if (m_preview.isOpen()) m_preview.closeImmediate();

    if (m_layerSurface) {
        if (m_layerShellVersion >= 2) {
            zwlr_layer_surface_v1_set_layer(m_layerSurface, ZWLR_LAYER_SHELL_V1_LAYER_TOP);
        }
        zwlr_layer_surface_v1_set_keyboard_interactivity(
            m_layerSurface, ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_NONE);
    }

    if (refocusFullscreen && !targetUuid.empty()) {
        auto it = m_windows.find(targetUuid);
        if (it != m_windows.end() && it->second && it->second->handle &&
            !(it->second->state & WinState::Minimized)) {
            org_kde_plasma_window_set_state(
                it->second->handle,
                ORG_KDE_PLASMA_WINDOW_MANAGEMENT_STATE_ACTIVE,
                ORG_KDE_PLASMA_WINDOW_MANAGEMENT_STATE_ACTIVE);
        }
    } else if (!refocusFullscreen) {
        // Brief grace window so switching from fullscreen peek to a floating app never twitches the dock
        m_suppressFsHideUntil = std::chrono::steady_clock::now() + std::chrono::milliseconds(240);
    }

    m_lastInputKey = InputRegionKey{};
    updateInputRegion();
    if (m_surface) wl_surface_commit(m_surface);
    if (m_display) wl_display_flush(m_display);
    wakeRender();
}

void DockApp::onPeekShieldConfigure(uint32_t serial, uint32_t width, uint32_t height) {
    if (!m_peekShieldLayer || !m_peekShieldSurface || !m_shm) return;
    zwlr_layer_surface_v1_ack_configure(m_peekShieldLayer, serial);

    int w = (width > 0) ? static_cast<int>(width) : m_screenW;
    int h = (height > 0) ? static_cast<int>(height) : m_screenH;
    if (w <= 0 || h <= 0) return;

    if (!m_peekShieldBuf || m_peekShieldW != w || m_peekShieldH != h) {
        if (m_peekShieldBuf) {
            wl_buffer_destroy(m_peekShieldBuf);
            m_peekShieldBuf = nullptr;
        }
        // Zero-copy kernel zero-page anonymous SHM buffer: 100% transparent ARGB8888, ~0 physical RAM!
        int fd = memfd_create("liquid-dock-peek-shield", MFD_CLOEXEC);
        if (fd >= 0) {
            size_t stride = static_cast<size_t>(w) * 4;
            size_t totalBytes = stride * static_cast<size_t>(h);
            if (ftruncate(fd, static_cast<off_t>(totalBytes)) == 0) {
                wl_shm_pool *pool = wl_shm_create_pool(m_shm, fd, static_cast<int32_t>(totalBytes));
                if (pool) {
                    m_peekShieldBuf = wl_shm_pool_create_buffer(
                        pool, 0, w, h, static_cast<int32_t>(stride), WL_SHM_FORMAT_ARGB8888);
                    wl_shm_pool_destroy(pool);
                }
            }
            close(fd);
        }
        m_peekShieldW = w;
        m_peekShieldH = h;
    }

    m_peekShieldConfigured = true;
    updatePeekShieldInputRegion();
    if (m_peekShieldBuf) {
        wl_surface_attach(m_peekShieldSurface, m_peekShieldBuf, 0, 0);
        wl_surface_damage_buffer(m_peekShieldSurface, 0, 0, w, h);
    }
    wl_surface_commit(m_peekShieldSurface);
}

void DockApp::onPeekShieldClosed() {
    exitFullscreenPeek(false);
}

void DockApp::updatePeekShieldInputRegion() {
    if (!m_fullscreenPeek || !m_peekShieldSurface || !m_compositor || !m_peekShieldConfigured) return;

    int surfX = 0, surfY = 0;
    switch (m_config.position) {
        case DockPosition::Bottom: surfX = (m_screenW - m_surfaceW) / 2; surfY = m_screenH - m_surfaceH; break;
        case DockPosition::Top:    surfX = (m_screenW - m_surfaceW) / 2; surfY = 0; break;
        case DockPosition::Left:   surfX = 0; surfY = (m_screenH - m_surfaceH) / 2; break;
        case DockPosition::Right:  surfX = m_screenW - m_surfaceW; surfY = (m_screenH - m_surfaceH) / 2; break;
    }

    // Punch a hole matching the dock's interactive region (+ menu & launcher) so the shield NEVER
    // blocks pointer input to the dock, while covering the entire rest of the fullscreen app!
    int extra = static_cast<int>(std::ceil(m_config.icon_size * std::max(0.0f, m_config.magnification - 1.0f))) + 14;
    int hx0 = surfX + static_cast<int>(std::floor(m_restPillX)) - 12;
    int hy0 = surfY + static_cast<int>(std::floor(m_restPillY)) - 12;
    int hx1 = surfX + static_cast<int>(std::ceil(m_restPillX + m_restPillW)) + 12;
    int hy1 = surfY + static_cast<int>(std::ceil(m_restPillY + m_restPillH)) + 12;
    if (m_config.position == DockPosition::Bottom) { hy0 -= extra; hy1 = m_peekShieldH; }
    else if (m_config.position == DockPosition::Top) { hy0 = 0; hy1 += extra; }
    else if (m_config.position == DockPosition::Left) { hx0 = 0; hx1 += extra; }
    else { hx0 -= extra; hx1 = m_peekShieldW; }

    wl_region *reg = wl_compositor_create_region(m_compositor);
    wl_region_add(reg, 0, 0, m_peekShieldW, m_peekShieldH);
    if (hx1 > hx0 && hy1 > hy0) {
        wl_region_subtract(reg, std::max(0, hx0), std::max(0, hy0), hx1 - std::max(0, hx0), hy1 - std::max(0, hy0));
    }
    if (m_menuOpen) {
        int mx = std::max(0, surfX + static_cast<int>(std::floor(m_menuX)) - 4);
        int my = std::max(0, surfY + static_cast<int>(std::floor(m_menuY)) - 4);
        int mw = static_cast<int>(std::ceil(m_menuW)) + 8;
        int mh = static_cast<int>(std::ceil(m_menuH)) + 20;
        wl_region_subtract(reg, mx, my, mw, mh);
    }
    if (m_launcher.isOpen()) {
        RectI lr = launcherScreenRect(m_launcher.width(), m_launcher.height());
        wl_region_subtract(reg, std::max(0, lr.x - m_outputX), std::max(0, lr.y - m_outputY), lr.w, lr.h);
    }
    if (m_preview.isOpen()) {
        RectI pr = m_preview.screenRect();
        if (pr.w > 0 && pr.h > 0) {
            wl_region_subtract(reg, std::max(0, pr.x - m_outputX), std::max(0, pr.y - m_outputY), pr.w, pr.h);
        }
    }

    wl_surface_set_input_region(m_peekShieldSurface, reg);
    wl_region_destroy(reg);
    wl_surface_commit(m_peekShieldSurface);
}

void DockApp::syncPeekShieldKeyboard() {
    if (!m_fullscreenPeek || !m_peekShieldLayer || !m_peekShieldSurface) return;
    const bool menuInteractive = m_menuOpen && !m_menuClosing;
    const bool wantExclusive = !m_launcher.isOpen() && !menuInteractive;
    if (wantExclusive != m_peekShieldExclusiveKbd) {
        m_peekShieldExclusiveKbd = wantExclusive;
        zwlr_layer_surface_v1_set_keyboard_interactivity(
            m_peekShieldLayer,
            wantExclusive ? ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_EXCLUSIVE
                          : ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_NONE);
        wl_surface_commit(m_peekShieldSurface);
    }
}


void DockApp::createLayerSurface() {
    m_surface = wl_compositor_create_surface(m_compositor);
    // Use KWin's recognized "dock" layer-shell scope so Meta+D (Show Desktop) never hides the dock
    m_layerSurface = zwlr_layer_shell_v1_get_layer_surface(
        m_layerShell, m_surface, m_output, ZWLR_LAYER_SHELL_V1_LAYER_TOP, "dock");
    zwlr_layer_surface_v1_add_listener(m_layerSurface, &kLayerSurfaceListener, this);
    zwlr_layer_surface_v1_set_keyboard_interactivity(
        m_layerSurface, ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_NONE);
    zwlr_layer_surface_v1_set_exclusive_zone(m_layerSurface, 0);
    reconfigureLayerSurface(true);
}

void DockApp::updateCaptureGeometry() {
    // Surface sits flush against the anchored monitor edge (margin = 0); margin_edge is drawn inside!
    RectI cap{};
    cap.w = m_surfaceW;
    cap.h = m_surfaceH;
    switch (m_config.position) {
        case DockPosition::Bottom:
            cap.x = m_outputX + (m_screenW - m_surfaceW) / 2;
            cap.y = m_outputY + m_screenH - m_surfaceH;
            break;
        case DockPosition::Top:
            cap.x = m_outputX + (m_screenW - m_surfaceW) / 2;
            cap.y = m_outputY;
            break;
        case DockPosition::Left:
            cap.x = m_outputX;
            cap.y = m_outputY + (m_screenH - m_surfaceH) / 2;
            break;
        case DockPosition::Right:
            cap.x = m_outputX + m_screenW - m_surfaceW;
            cap.y = m_outputY + (m_screenH - m_surfaceH) / 2;
            break;
    }
    m_backdrop.setCaptureRect(cap);
}

void DockApp::updateBackdropOverlayWindow() {
    int surfX = 0, surfY = 0;
    switch (m_config.position) {
        case DockPosition::Bottom:
            surfX = m_outputX + (m_screenW - m_surfaceW) / 2;
            surfY = m_outputY + m_screenH - m_surfaceH;
            break;
        case DockPosition::Top:
            surfX = m_outputX + (m_screenW - m_surfaceW) / 2;
            surfY = m_outputY;
            break;
        case DockPosition::Left:
            surfX = m_outputX;
            surfY = m_outputY + (m_screenH - m_surfaceH) / 2;
            break;
        case DockPosition::Right:
            surfX = m_outputX + m_screenW - m_surfaceW;
            surfY = m_outputY + (m_screenH - m_surfaceH) / 2;
            break;
    }

    // Use resting (un-hidden) pill coordinates so hide/unhide slides never tear down PipeWire streams!
    RectI pillScreen{
        surfX + static_cast<int>(m_restPillX) - 8,
        surfY + static_cast<int>(m_restPillY) - 8,
        std::max(1, static_cast<int>(m_restPillW) + 16),
        std::max(1, static_cast<int>(m_restPillH) + 16)
    };
    if (m_restPillW < 4.0f) {
        pillScreen = RectI{surfX, surfY, m_surfaceW, m_surfaceH};
    }

    auto intersects = [&](const RectI &a, const RectI &b) {
        return a.w > 0 && a.h > 0 &&
               a.x < b.x + b.w && a.x + a.w > b.x &&
               a.y < b.y + b.h && a.y + a.h > b.y;
    };

    RectI checkRect = pillScreen;
    if (m_launcher.isOpen()) {
        RectI lr = launcherScreenRect(m_launcher.width(), m_launcher.height());
        int x0 = std::min(checkRect.x, lr.x);
        int y0 = std::min(checkRect.y, lr.y);
        int x1 = std::max(checkRect.x + checkRect.w, lr.x + lr.w);
        int y1 = std::max(checkRect.y + checkRect.h, lr.y + lr.h);
        checkRect = RectI{x0, y0, x1 - x0, y1 - y0};
    } else if (m_preview.isOpen()) {
        RectI pr = m_preview.screenRect();
        if (pr.w > 0 && pr.h > 0) {
            int x0 = std::min(checkRect.x, pr.x);
            int y0 = std::min(checkRect.y, pr.y);
            int x1 = std::max(checkRect.x + checkRect.w, pr.x + pr.w);
            int y1 = std::max(checkRect.y + checkRect.h, pr.y + pr.h);
            checkRect = RectI{x0, y0, x1 - x0, y1 - y0};
        }
    }

    if (m_showingDesktop) {
        m_backdrop.setOverlayWindows({});
        return;
    }

    auto isEligible = [&](const ManagedWindow &w) -> bool {
        if (!w.ready) return false;
        if (w.state & WinState::Minimized) return false;
        if (isIgnoredDockWindow(w.toLogicInfo())) return false;
        return intersects(w.geo, checkRect);
    };

    std::vector<WindowStreamTarget> targets;
    std::unordered_set<std::string> seen;
    for (const auto &u : m_stackingOrder) {
        auto wit = m_windows.find(u);
        if (wit == m_windows.end() || !wit->second) continue;
        const auto &w = *wit->second;
        if (isEligible(w)) {
            targets.push_back({w.uuid, w.geo});
            seen.insert(w.uuid);
        }
    }
    for (const auto &[uuid, wp] : m_windows) {
        if (!wp || seen.count(uuid)) continue;
        if (isEligible(*wp)) {
            targets.push_back({wp->uuid, wp->geo});
        }
    }
    m_backdrop.setOverlayWindows(targets);
}

void DockApp::reconfigureLayerSurface(bool force) {
    if (!m_layerSurface) return;

    int activeCount = 0;
    for (const auto &it : m_items) {
        if (!it.removing) activeCount++;
    }
    int maxScreenSpan = isHorizontal() ? m_screenW : m_screenH;
    int curPrimary = isHorizontal() ? m_configuredLayerW : m_configuredLayerH;
    int primarySpan = computeStablePrimarySpan(
        activeCount, m_config.icon_size, m_config.icon_spacing,
        m_config.padding_x, m_config.magnification,
        force ? 0 : curPrimary, m_animating, maxScreenSpan);

    // Include m_config.margin_edge INSIDE the surface so:
    // 1) Auto-hide / dodge-maximized hot-edge strip touches the actual screen edge (0px gap!)
    // 2) Hide slide glides completely past the monitor edge without mid-air clipping!
    float maxIcon = m_config.icon_size * m_config.magnification;
    float crossSpan = maxIcon + m_config.padding_y * 2.0f + m_config.margin_edge + 148.0f;

    uint32_t anchor = ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM;
    int marginKey = static_cast<int>(std::round(m_config.margin_edge));

    int newW = m_surfaceW;
    int newH = m_surfaceH;
    switch (m_config.position) {
        case DockPosition::Bottom:
            anchor = ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM;
            newW = primarySpan;
            newH = static_cast<int>(std::ceil(crossSpan));
            break;
        case DockPosition::Top:
            anchor = ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP;
            newW = primarySpan;
            newH = static_cast<int>(std::ceil(crossSpan));
            break;
        case DockPosition::Left:
            anchor = ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT;
            newW = static_cast<int>(std::ceil(crossSpan));
            newH = primarySpan;
            break;
        case DockPosition::Right:
            anchor = ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT;
            newW = static_cast<int>(std::ceil(crossSpan));
            newH = primarySpan;
            break;
    }

    if (!force &&
        newW == m_configuredLayerW && newH == m_configuredLayerH &&
        anchor == m_configuredAnchor && marginKey == m_configuredMargin) {
        return;
    }

    m_surfaceW = newW;
    m_surfaceH = newH;
    m_configuredLayerW = newW;
    m_configuredLayerH = newH;
    m_configuredAnchor = anchor;
    m_configuredMargin = marginKey;
    m_lastInputKey = InputRegionKey{}; // force input region refresh on resize
    zwlr_layer_surface_v1_set_anchor(m_layerSurface, anchor);
    zwlr_layer_surface_v1_set_margin(m_layerSurface, 0, 0, 0, 0);
    zwlr_layer_surface_v1_set_size(m_layerSurface, m_surfaceW, m_surfaceH);
    wl_surface_commit(m_surface);
    updateCaptureGeometry();
}

void DockApp::onLayerConfigure(uint32_t serial, uint32_t width, uint32_t height) {
    zwlr_layer_surface_v1_ack_configure(m_layerSurface, serial);
    if (width > 0) m_surfaceW = static_cast<int>(width);
    if (height > 0) m_surfaceH = static_cast<int>(height);
    m_glassRenderer.resize(m_surfaceW, m_surfaceH);
    updateCaptureGeometry();
    computeLayout();
    updateBackdropOverlayWindow();
    m_configured = true;
    m_lastInputKey = InputRegionKey{};
    m_uiDirty = true;
    m_needsRedraw = true;
    render();
}

void DockApp::onLayerClosed() {
    m_running = false;
}


void DockApp::updateMinimizedGeometries() {
    if (!m_surface || !m_configured) return;
    const float base = m_config.icon_size;
    for (const auto &item : m_items) {
        if (item.removing || item.presenceSpring.val < 0.5f || item.windowUuids.empty()) continue;
        // Always report stable resting icon coordinates (never off-screen during hide, never 240Hz spam on hover!)
        int x = std::clamp(static_cast<int>(std::round(item.restCx - base * 0.5f)), 0, std::max(0, m_surfaceW - 1));
        int y = std::clamp(static_cast<int>(std::round(item.restCy - base * 0.5f)), 0, std::max(0, m_surfaceH - 1));
        int w = std::max(1, static_cast<int>(std::round(base)));
        int h = std::max(1, static_cast<int>(std::round(base)));
        for (const auto &u : item.windowUuids) {
            auto it = m_windows.find(u);
            if (it == m_windows.end() || !it->second || !it->second->handle) continue;
            auto &win = *it->second;
            if (std::abs(win.lastMinX - x) >= 2 || std::abs(win.lastMinY - y) >= 2 ||
                std::abs(win.lastMinW - w) >= 2 || std::abs(win.lastMinH - h) >= 2) {
                org_kde_plasma_window_set_minimized_geometry(
                    win.handle, m_surface,
                    static_cast<uint32_t>(x), static_cast<uint32_t>(y),
                    static_cast<uint32_t>(w), static_cast<uint32_t>(h));
                win.lastMinX = x;
                win.lastMinY = y;
                win.lastMinW = w;
                win.lastMinH = h;
            }
        }
    }
}

bool DockApp::updateInputRegion() {
    if (!m_compositor || !m_surface) return false;

    InputRegionKey key{};
    const bool menuInteractive = m_menuOpen && !m_menuClosing;

    if (m_fullscreenActive && m_config.hide_on_fullscreen && !m_fullscreenPeek && !menuInteractive && !m_launcher.isOpen()) {
        // Mode 0: Completely click-through when hidden under fullscreen game/video
        key.mode = 0;
    } else if (m_visibility < 0.08f && !m_fullscreenPeek && !menuInteractive &&
               (m_config.auto_hide || (m_maximizedActive && m_config.dodge_maximized))) {
        // Mode 1: Generous hot-edge reveal strip flush with the REAL monitor edge!
        key.mode = 1;
        if (m_config.position == DockPosition::Bottom) {
            int sw = std::min(m_surfaceW, std::max(static_cast<int>(std::ceil(m_restPillW)) + 48, 380));
            key.x = std::max(0, (m_surfaceW - sw) / 2);
            key.y = std::max(0, m_surfaceH - 4);
            key.w = sw;
            key.h = 4;
        } else if (m_config.position == DockPosition::Top) {
            int sw = std::min(m_surfaceW, std::max(static_cast<int>(std::ceil(m_restPillW)) + 48, 380));
            key.x = std::max(0, (m_surfaceW - sw) / 2);
            key.y = 0;
            key.w = sw;
            key.h = 4;
        } else if (m_config.position == DockPosition::Left) {
            int sh = std::min(m_surfaceH, std::max(static_cast<int>(std::ceil(m_restPillH)) + 48, 380));
            key.x = 0;
            key.y = std::max(0, (m_surfaceH - sh) / 2);
            key.w = 4;
            key.h = sh;
        } else {
            int sh = std::min(m_surfaceH, std::max(static_cast<int>(std::ceil(m_restPillH)) + 48, 380));
            key.x = std::max(0, m_surfaceW - 4);
            key.y = std::max(0, (m_surfaceH - sh) / 2);
            key.w = 4;
            key.h = sh;
        }
    } else {
        // Mode 2: Full interactive dock region extending ALL THE WAY to the screen edge
        // so resting cursor at the monitor edge NEVER triggers wl_pointer.leave!
        key.mode = 2;
        int extra = static_cast<int>(std::ceil(m_config.icon_size * std::max(0.0f, m_config.magnification - 1.0f))) + 10;
        int x0 = static_cast<int>(std::floor(m_pillX)) - 8;
        int y0 = static_cast<int>(std::floor(m_pillY)) - 8;
        int x1 = static_cast<int>(std::ceil(m_pillX + m_pillW)) + 8;
        int y1 = static_cast<int>(std::ceil(m_pillY + m_pillH)) + 8;

        if (m_config.position == DockPosition::Bottom) {
            y0 -= extra;
            y1 = m_surfaceH;
        } else if (m_config.position == DockPosition::Top) {
            y0 = 0;
            y1 += extra;
        } else if (m_config.position == DockPosition::Left) {
            x0 = 0;
            x1 += extra;
        } else {
            x0 -= extra;
            x1 = m_surfaceW;
        }

        x0 = std::clamp(x0, 0, m_surfaceW);
        y0 = std::clamp(y0, 0, m_surfaceH);
        x1 = std::clamp(x1, x0, m_surfaceW);
        y1 = std::clamp(y1, y0, m_surfaceH);
        key.x = x0;
        key.y = y0;
        key.w = x1 - x0;
        key.h = y1 - y0;
    }

    if (m_menuOpen) {
        int mx0 = std::clamp(static_cast<int>(std::floor(m_menuX)) - 2, 0, m_surfaceW);
        int my0 = std::clamp(static_cast<int>(std::floor(m_menuY)) - 2, 0, m_surfaceH);
        int mx1 = std::clamp(static_cast<int>(std::ceil(m_menuX + m_menuW)) + 2, mx0, m_surfaceW);
        int my1 = std::clamp(static_cast<int>(std::ceil(m_menuY + m_menuH)) + 2, my0, m_surfaceH);
        // Bridge the small gap between pill and menu so pointer never leaves surface while moving to menu
        if (m_config.position == DockPosition::Bottom) my1 = std::min(m_surfaceH, my1 + 14);
        else if (m_config.position == DockPosition::Top) my0 = std::max(0, my0 - 14);
        else if (m_config.position == DockPosition::Left) mx0 = std::max(0, mx0 - 14);
        else mx1 = std::min(m_surfaceW, mx1 + 14);
        key.mx = mx0;
        key.my = my0;
        key.mw = mx1 - mx0;
        key.mh = my1 - my0;
    }

    if (key == m_lastInputKey) {
        return false;
    }
    m_lastInputKey = key;

    wl_region *region = wl_compositor_create_region(m_compositor);
    if (key.mode != 0 && key.w > 0 && key.h > 0) {
        wl_region_add(region, key.x, key.y, key.w, key.h);
    }
    if (key.mw > 0 && key.mh > 0) {
        wl_region_add(region, key.mx, key.my, key.mw, key.mh);
    }
    wl_surface_set_input_region(m_surface, region);
    wl_region_destroy(region);
    if (m_fullscreenPeek) {
        updatePeekShieldInputRegion();
    }
    return true;
}


} // namespace liquiddock
