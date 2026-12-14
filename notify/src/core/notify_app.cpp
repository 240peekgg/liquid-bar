#include "core/notify_app.h"

#include <linux/input-event-codes.h>
#include <poll.h>
#include <sys/eventfd.h>
#include <sys/stat.h>
#include <sys/timerfd.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <iostream>
#include <sstream>

namespace liquidnotify {

namespace {

static const wl_output_listener kOutL = {
    .geometry = [](void *d, wl_output *, int32_t x, int32_t y, int32_t, int32_t, int32_t, const char *, const char *, int32_t) {
        auto *bo = static_cast<LiquidNotifyApp::BoundOutput *>(d);
        bo->owner->onOutputGeometry(bo, x, y);
    },
    .mode = [](void *d, wl_output *, uint32_t f, int32_t w, int32_t h, int32_t r) {
        auto *bo = static_cast<LiquidNotifyApp::BoundOutput *>(d);
        bo->owner->onOutputMode(bo, f, w, h, r);
    },
    .done = [](void *d, wl_output *) {
        auto *bo = static_cast<LiquidNotifyApp::BoundOutput *>(d);
        bo->owner->onOutputDone(bo);
    },
    .scale = [](void *d, wl_output *, int32_t factor) {
        auto *bo = static_cast<LiquidNotifyApp::BoundOutput *>(d);
        bo->owner->onOutputScale(bo, factor);
    },
    .name = [](void *d, wl_output *, const char *name) {
        auto *bo = static_cast<LiquidNotifyApp::BoundOutput *>(d);
        bo->owner->onOutputName(bo, name);
    },
    .description = [](void *d, wl_output *, const char *desc) {
        auto *bo = static_cast<LiquidNotifyApp::BoundOutput *>(d);
        bo->owner->onOutputDescription(bo, desc);
    },
};
static const wl_pointer_listener kPtrL = {
    .enter = [](void *d, wl_pointer *, uint32_t, wl_surface *, wl_fixed_t x, wl_fixed_t y) {
        static_cast<LiquidNotifyApp *>(d)->onPointerMotion(wl_fixed_to_double(x), wl_fixed_to_double(y));
    },
    .leave = [](void *d, wl_pointer *, uint32_t, wl_surface *) {
        static_cast<LiquidNotifyApp *>(d)->onPointerLeave();
    },
    .motion = [](void *d, wl_pointer *, uint32_t, wl_fixed_t x, wl_fixed_t y) {
        static_cast<LiquidNotifyApp *>(d)->onPointerMotion(wl_fixed_to_double(x), wl_fixed_to_double(y));
    },
    .button = [](void *d, wl_pointer *, uint32_t, uint32_t, uint32_t b, uint32_t st) {
        static_cast<LiquidNotifyApp *>(d)->onPointerButton(b, st);
    },
    .axis = [](void *, wl_pointer *, uint32_t, uint32_t, wl_fixed_t) {},
    .frame = [](void *, wl_pointer *) {},
    .axis_source = [](void *, wl_pointer *, uint32_t) {},
    .axis_stop = [](void *, wl_pointer *, uint32_t, uint32_t) {},
    .axis_discrete = [](void *, wl_pointer *, uint32_t, int32_t) {},
    .axis_value120 = [](void *, wl_pointer *, uint32_t, int32_t) {},
    .axis_relative_direction = [](void *, wl_pointer *, uint32_t, uint32_t) {},
};
static const wl_seat_listener kSeatL = {
    .capabilities = [](void *d, wl_seat *, uint32_t caps) { static_cast<LiquidNotifyApp *>(d)->onSeatCaps(caps); },
    .name = [](void *, wl_seat *, const char *) {}
};
static const zwlr_layer_surface_v1_listener kLayerL = {
    .configure = [](void *d, zwlr_layer_surface_v1 *, uint32_t s, uint32_t w, uint32_t h) {
        static_cast<LiquidNotifyApp *>(d)->onLayerConfigure(s, w, h);
    },
    .closed = [](void *d, zwlr_layer_surface_v1 *) { static_cast<LiquidNotifyApp *>(d)->stop(); }
};
static const org_kde_plasma_window_management_listener kWinMgmtL = {
    .show_desktop_changed = [](void *, org_kde_plasma_window_management *, uint32_t) {},
    .window = [](void *, org_kde_plasma_window_management *, uint32_t) {},
    .stacking_order_changed = [](void *, org_kde_plasma_window_management *, wl_array *) {},
    .stacking_order_uuid_changed = [](void *d, org_kde_plasma_window_management *, const char *u) {
        static_cast<LiquidNotifyApp *>(d)->onStackingOrderChanged(u);
    },
    .window_with_uuid = [](void *d, org_kde_plasma_window_management *, uint32_t id, const char *u) {
        static_cast<LiquidNotifyApp *>(d)->onPlasmaWindowWithUuid(id, u);
    }
};
static const wl_registry_listener kRegL = {
    .global = [](void *d, wl_registry *, uint32_t n, const char *i, uint32_t v) {
        static_cast<LiquidNotifyApp *>(d)->onRegistryGlobal(n, i, v);
    },
    .global_remove = [](void *d, wl_registry *, uint32_t n) {
        static_cast<LiquidNotifyApp *>(d)->onRegistryGlobalRemove(n);
    }
};

} // namespace

void LiquidNotifyApp::onRegistryGlobal(uint32_t name, const char *iface, uint32_t ver) {
    if (std::strcmp(iface, wl_compositor_interface.name) == 0) {
        m_compositor = static_cast<wl_compositor *>(wl_registry_bind(m_registry, name, &wl_compositor_interface, std::min(ver, 4u)));
    } else if (std::strcmp(iface, wl_output_interface.name) == 0) {
        auto bo = std::make_unique<BoundOutput>();
        bo->owner = this;
        bo->info.wlName = name;
        bo->info.output = static_cast<wl_output *>(wl_registry_bind(m_registry, name, &wl_output_interface, std::min(ver, 4u)));
        wl_output_add_listener(bo->info.output, &kOutL, bo.get());
        m_monitors.push_back(std::move(bo));
    } else if (std::strcmp(iface, wl_seat_interface.name) == 0 && !m_seat) {
        m_seat = static_cast<wl_seat *>(wl_registry_bind(m_registry, name, &wl_seat_interface, std::min(ver, 7u)));
        wl_seat_add_listener(m_seat, &kSeatL, this);
    } else if (std::strcmp(iface, zwlr_layer_shell_v1_interface.name) == 0) {
        m_layerShell = static_cast<zwlr_layer_shell_v1 *>(wl_registry_bind(m_registry, name, &zwlr_layer_shell_v1_interface, std::min(ver, 4u)));
    } else if (std::strcmp(iface, zkde_screencast_unstable_v1_interface.name) == 0) {
        m_screencast = static_cast<zkde_screencast_unstable_v1 *>(wl_registry_bind(m_registry, name, &zkde_screencast_unstable_v1_interface, std::min(ver, 5u)));
    } else if (std::strcmp(iface, org_kde_plasma_window_management_interface.name) == 0) {
        m_winMgmt = static_cast<org_kde_plasma_window_management *>(wl_registry_bind(m_registry, name, &org_kde_plasma_window_management_interface, std::min(ver, 16u)));
        org_kde_plasma_window_management_add_listener(m_winMgmt, &kWinMgmtL, this);
    }
}

void LiquidNotifyApp::onRegistryGlobalRemove(uint32_t name) {
    for (size_t i = 0; i < m_monitors.size(); ++i) {
        if (m_monitors[i] && m_monitors[i]->info.wlName == name) {
            bool wasActive = (m_monitors[i]->info.output == m_output);
            if (m_monitors[i]->info.output) wl_output_destroy(m_monitors[i]->info.output);
            m_monitors.erase(m_monitors.begin() + static_cast<ptrdiff_t>(i));
            if (wasActive) {
                m_output = nullptr;
                selectActiveMonitor(true);
            }
            return;
        }
    }
}

void LiquidNotifyApp::onOutputGeometry(BoundOutput *out, int x, int y) {
    if (!out) return;
    out->info.x = x;
    out->info.y = y;
}

void LiquidNotifyApp::onOutputMode(BoundOutput *out, uint32_t flags, int32_t w, int32_t h, int32_t refreshMHz) {
    if (!out || !(flags & WL_OUTPUT_MODE_CURRENT) || w <= 0 || h <= 0) return;
    out->info.width = w;
    out->info.height = h;
    out->info.modeReceived = true;
    if (refreshMHz > 0) out->info.refreshHz = std::clamp((refreshMHz + 500) / 1000, 30, 360);
}

void LiquidNotifyApp::onOutputScale(BoundOutput *out, int scale) {
    if (out && scale > 0) out->info.scale = scale;
}

void LiquidNotifyApp::onOutputName(BoundOutput *out, const char *name) {
    if (out && name) out->info.name = name;
}

void LiquidNotifyApp::onOutputDescription(BoundOutput *out, const char *desc) {
    if (out && desc) out->info.description = desc;
}

void LiquidNotifyApp::onOutputDone(BoundOutput *out) {
    if (!out) return;
    out->info.done = true;
    selectActiveMonitor(m_layerSurface != nullptr);
}

void LiquidNotifyApp::updateCaptureRectForMonitor() {
    RectI capRect{
        m_outputX + m_screenW - m_surfW - kMarginRight,
        m_outputY + m_screenH - m_surfH - kMarginBottom,
        m_surfW,
        m_surfH
    };
    m_backdrop.setCaptureRect(capRect);
    m_windowsDirty = true;
}

void LiquidNotifyApp::selectActiveMonitor(bool allowRecreate) {
    if (m_monitors.empty()) return;
    std::vector<MonitorInfo> list;
    list.reserve(m_monitors.size());
    for (const auto &bo : m_monitors) list.push_back(bo->info);

    const std::string &selector = !m_outputOverride.empty() ? m_outputOverride : m_cfg.output_name;
    int idx = selectMonitorIndex(list, selector);
    if (idx < 0 || idx >= static_cast<int>(m_monitors.size())) return;

    const MonitorInfo &sel = m_monitors[idx]->info;
    bool outputChanged = (m_output != sel.output);
    m_output = sel.output;
    m_outputName = sel.name;
    m_outputX = sel.x;
    m_outputY = sel.y;
    if (sel.width > 0 && sel.height > 0) {
        m_screenW = sel.width;
        m_screenH = sel.height;
    }
    if (sel.refreshHz > 0) m_refreshHz = sel.refreshHz;

    if (allowRecreate && outputChanged && m_layerSurface && m_surface) {
        zwlr_layer_surface_v1_destroy(m_layerSurface);
        m_layerSurface = zwlr_layer_shell_v1_get_layer_surface(
            m_layerShell, m_surface, m_output,
            ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY, "notification");
        zwlr_layer_surface_v1_set_size(m_layerSurface, m_surfW, m_surfH);
        zwlr_layer_surface_v1_set_anchor(
            m_layerSurface, ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM | ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT);
        zwlr_layer_surface_v1_set_margin(m_layerSurface, 0, kMarginRight, kMarginBottom, 0);
        zwlr_layer_surface_v1_set_exclusive_zone(m_layerSurface, 0);
        zwlr_layer_surface_v1_set_keyboard_interactivity(m_layerSurface, 0);
        zwlr_layer_surface_v1_add_listener(m_layerSurface, &kLayerL, this);
        wl_surface_commit(m_surface);
    }

    if (m_configured) {
        m_backdrop.setMonitor(m_outputName, m_outputX, m_outputY, m_screenW, m_screenH);
        updateCaptureRectForMonitor();
    }
}

void LiquidNotifyApp::onSeatCaps(uint32_t caps) {
    if ((caps & WL_SEAT_CAPABILITY_POINTER) && !m_pointer) {
        m_pointer = wl_seat_get_pointer(m_seat);
        wl_pointer_add_listener(m_pointer, &kPtrL, this);
    }
}

void LiquidNotifyApp::onPlasmaWindowWithUuid(uint32_t, const char *uuid) {
    if (!uuid || !m_winMgmt) return;
    std::string u(uuid);
    if (m_windows.count(u)) return;

    auto win = std::make_unique<ManagedWindow>();
    win->owner = this;
    win->uuid = u;
    win->handle = org_kde_plasma_window_management_get_window_by_uuid(m_winMgmt, uuid);
    if (!win->handle) return;

    static const org_kde_plasma_window_listener kWinL = {
        .title_changed = [](void *d, org_kde_plasma_window *, const char *t) {
            auto *w = static_cast<ManagedWindow *>(d);
            w->title = t ? t : "";
            w->owner->onManagedWindowChanged();
        },
        .app_id_changed = [](void *d, org_kde_plasma_window *, const char *a) {
            auto *w = static_cast<ManagedWindow *>(d);
            w->appId = a ? a : "";
            w->owner->onManagedWindowChanged();
        },
        .state_changed = [](void *d, org_kde_plasma_window *, uint32_t f) {
            auto *w = static_cast<ManagedWindow *>(d);
            w->state = f;
            w->owner->onManagedWindowChanged();
        },
        .virtual_desktop_changed = [](void *, org_kde_plasma_window *, int32_t) {},
        .themed_icon_name_changed = [](void *, org_kde_plasma_window *, const char *) {},
        .unmapped = [](void *d, org_kde_plasma_window *) {
            auto *w = static_cast<ManagedWindow *>(d);
            std::string u2 = w->uuid;
            LiquidNotifyApp *a = w->owner;
            a->onManagedWindowUnmapped(u2);
        },
        .initial_state = [](void *d, org_kde_plasma_window *) {
            auto *w = static_cast<ManagedWindow *>(d);
            w->ready = true;
            w->owner->onManagedWindowChanged();
        },
        .parent_window = [](void *, org_kde_plasma_window *, org_kde_plasma_window *) {},
        .geometry = [](void *d, org_kde_plasma_window *, int32_t x, int32_t y, uint32_t wVal, uint32_t hVal) {
            auto *w = static_cast<ManagedWindow *>(d);
            w->geo = {x, y, static_cast<int>(wVal), static_cast<int>(hVal)};
            w->hasGeo = (wVal > 0 && hVal > 0);
            w->owner->onManagedWindowChanged();
        },
        .icon_changed = [](void *, org_kde_plasma_window *) {},
        .pid_changed = [](void *, org_kde_plasma_window *, uint32_t) {},
        .virtual_desktop_entered = [](void *, org_kde_plasma_window *, const char *) {},
        .virtual_desktop_left = [](void *, org_kde_plasma_window *, const char *) {},
        .application_menu = [](void *, org_kde_plasma_window *, const char *, const char *) {},
        .activity_entered = [](void *, org_kde_plasma_window *, const char *) {},
        .activity_left = [](void *, org_kde_plasma_window *, const char *) {},
        .resource_name_changed = [](void *, org_kde_plasma_window *, const char *) {},
    };
    org_kde_plasma_window_add_listener(win->handle, &kWinL, win.get());
    m_windows[u] = std::move(win);
}

void LiquidNotifyApp::onStackingOrderChanged(const char *uuids) {
    m_stackingOrder.clear();
    if (!uuids) return;
    std::string s(uuids);
    size_t pos = 0;
    while (pos < s.size()) {
        size_t semi = s.find(';', pos);
        if (semi == std::string::npos) semi = s.size();
        if (semi > pos) m_stackingOrder.push_back(s.substr(pos, semi - pos));
        pos = semi + 1;
    }
    m_windowsDirty = true;
}

void LiquidNotifyApp::onManagedWindowChanged() {
    m_windowsDirty = true;
}

void LiquidNotifyApp::onManagedWindowUnmapped(const std::string &uuid) {
    auto it = m_windows.find(uuid);
    if (it != m_windows.end()) {
        if (it->second->handle) org_kde_plasma_window_destroy(it->second->handle);
        m_windows.erase(it);
        m_windowsDirty = true;
    }
}

void LiquidNotifyApp::updateOverlayWindows() {
    m_windowsDirty = false;
    if (m_cards.empty()) {
        m_backdrop.setOverlayWindows({});
        return;
    }
    RectI capRect{
        m_outputX + m_screenW - m_surfW - kMarginRight,
        m_outputY + m_screenH - m_surfH - kMarginBottom,
        m_surfW,
        m_surfH
    };

    std::vector<WindowStreamTarget> targets;
    auto consider = [&](const ManagedWindow &w) {
        if (!w.ready || !w.hasGeo) return;
        if (w.state & ORG_KDE_PLASMA_WINDOW_MANAGEMENT_STATE_MINIMIZED) return;
        if (w.state & ORG_KDE_PLASMA_WINDOW_MANAGEMENT_STATE_SKIPTASKBAR) return;
        if (w.uuid == m_backdrop.desktopUuid()) return;
        std::string lo = toLowerAscii(w.appId);
        if (lo == "plasmashell" || lo == "liquid-dock" || lo == "liquid-clock" || lo == "liquid-notify") return;
        // Must overlap our bottom-right notification stack area
        bool overlaps = !(w.geo.x + w.geo.w <= capRect.x || w.geo.x >= capRect.x + capRect.w ||
                          w.geo.y + w.geo.h <= capRect.y || w.geo.y >= capRect.y + capRect.h);
        if (overlaps) {
            targets.push_back({w.uuid, w.geo});
        }
    };

    if (!m_stackingOrder.empty()) {
        for (const auto &u : m_stackingOrder) {
            auto it = m_windows.find(u);
            if (it != m_windows.end()) consider(*it->second);
        }
    } else {
        for (const auto &[_, w] : m_windows) consider(*w);
    }

    // Keep top 4 overlapping windows (Z-ordered bottom-to-top)
    if (targets.size() > 4) {
        targets.erase(targets.begin(), targets.end() - 4);
    }
    m_backdrop.setOverlayWindows(targets);
}

void LiquidNotifyApp::onLayerConfigure(uint32_t serial, uint32_t w, uint32_t h) {
    zwlr_layer_surface_v1_ack_configure(m_layerSurface, serial);
    if (w > 0 && h > 0) {
        m_surfW = static_cast<int>(w);
        m_surfH = static_cast<int>(h);
    }
    if (!m_configured) {
        m_configured = true;
        m_renderer.init(m_display, m_surface, m_surfW, m_surfH);
        m_uiSurf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, m_surfW, m_surfH);
        updateCaptureRectForMonitor();
        m_backdrop.setDockPaused(true);
        updateInputRegion();
        renderNow();
    } else {
        m_renderer.resize(m_surfW, m_surfH);
        scheduleRender();
    }
}


void LiquidNotifyApp::reloadConfigIfChanged() {
    std::string p = configFilePath();
    struct stat st{};
    if (stat(p.c_str(), &st) == 0 && st.st_mtime != m_cfgMtime) {
        m_cfgMtime = st.st_mtime;
        m_cfg = loadConfig();
    }
}

void LiquidNotifyApp::dismissCard(size_t idx, uint32_t reason) {
    if (idx >= m_cards.size() || m_cards[idx].dismissing) return;
    m_cards[idx].dismissing = true;
    m_cards[idx].closeReason = reason;
    m_cards[idx].offsetX.setTarget(double(kCardW + 48));
    layoutCards();
    scheduleRender();
}

void LiquidNotifyApp::activateAppForCard(const NotifCard &card) {
    std::string targetDesk = toLowerAscii(card.desktopEntry);
    std::string targetApp = toLowerAscii(card.appName);
    if (targetDesk.empty() && targetApp.empty()) return;

    ManagedWindow *best = nullptr;
    for (const auto &[_, w] : m_windows) {
        if (!w->ready || !w->handle) continue;
        std::string aid = toLowerAscii(w->appId);
        std::string ttl = toLowerAscii(w->title);
        if ((!targetDesk.empty() && (aid == targetDesk || aid.find(targetDesk) != std::string::npos)) ||
            (!targetApp.empty() && (aid.find(targetApp) != std::string::npos || ttl.find(targetApp) != std::string::npos))) {
            best = w.get();
            break;
        }
    }
    if (best && best->handle) {
        org_kde_plasma_window_set_state(
            best->handle,
            ORG_KDE_PLASMA_WINDOW_MANAGEMENT_STATE_ACTIVE | ORG_KDE_PLASMA_WINDOW_MANAGEMENT_STATE_MINIMIZED,
            ORG_KDE_PLASMA_WINDOW_MANAGEMENT_STATE_ACTIVE);
    }
}

void LiquidNotifyApp::processIncomingQueue() {
    std::vector<IncomingNotif> incoming;
    std::vector<uint32_t> closes;
    {
        std::lock_guard<std::mutex> lk(m_queueMtx);
        incoming.swap(m_pendingNotifs);
        closes.swap(m_pendingCloses);
    }

    if (!incoming.empty()) {
        reloadConfigIfChanged();
        m_apps.rescanIfChanged();
    }

    for (uint32_t cid : closes) {
        for (size_t i = 0; i < m_cards.size(); ++i) {
            if (m_cards[i].id == cid) { dismissCard(i, 3); break; }
        }
    }

    for (auto &n : incoming) {
        // Resolve icon: 1) raw image-data, 2) image-path, 3) app_icon / desktop-entry / app_name
        cairo_surface_t *icon = nullptr;
        bool owns = false;
        if (!n.rawImage.bytes.empty()) {
            icon = createIconFromRaw(n.rawImage);
            owns = (icon != nullptr);
        }
        if (!icon && !n.imagePath.empty()) {
            icon = loadImagePathSurface(n.imagePath);
            owns = (icon != nullptr);
            if (!icon && n.imagePath[0] != '/' && n.imagePath.rfind("file://", 0) != 0) {
                const DesktopEntry *deImg = m_apps.findByAppId(n.imagePath);
                std::string iconKey = (deImg && !deImg->icon.empty()) ? deImg->icon : n.imagePath;
                icon = m_apps.getIconSurface(iconKey, n.appName.empty() ? "!" : n.appName.substr(0, 1));
                owns = false;
            }
        }
        if (!icon && !n.appIcon.empty()) {
            if (n.appIcon[0] == '/' || n.appIcon.rfind("file://", 0) == 0) {
                icon = loadImagePathSurface(n.appIcon);
                owns = (icon != nullptr);
            } else {
                // If app_icon is actually a desktop ID (e.g. org.telegram.desktop), resolve its real icon name first!
                const DesktopEntry *deByIcon = m_apps.findByAppId(n.appIcon);
                std::string iconKey = (deByIcon && !deByIcon->icon.empty()) ? deByIcon->icon : n.appIcon;
                icon = m_apps.getIconSurface(iconKey, n.appName.empty() ? "!" : n.appName.substr(0, 1));
                owns = false;
            }
        }
        if (!icon) {
            const DesktopEntry *de = nullptr;
            if (!n.desktopEntry.empty()) de = m_apps.findByAppId(n.desktopEntry);
            if (!de && !n.appName.empty()) de = m_apps.findByAppId(n.appName);
            if (de && !de->icon.empty()) {
                icon = m_apps.getIconSurface(de->icon, de->name.empty() ? "!" : de->name.substr(0, 1));
                owns = false;
            }
        }

        // Check replaces_id (update existing card in-place without flashing!)
        NotifCard *existing = nullptr;
        if (n.replacesId > 0) {
            for (auto &c : m_cards) {
                if (c.id == n.replacesId && !c.dismissing) { existing = &c; break; }
            }
        }

        auto populate = [&](NotifCard &c, bool isNew) {
            c.id = n.id;
            c.appName = !n.appName.empty() ? n.appName : (!n.desktopEntry.empty() ? n.desktopEntry : "Система");
            c.desktopEntry = n.desktopEntry;
            c.summary = !n.summary.empty() ? n.summary : c.appName;
            c.body = n.body;
            c.timeStr = formatCurrentHHMM();
            c.actions = std::move(n.actions);
            c.hasDefaultAction = n.hasDefaultAction;
            c.urgency = n.urgency;
            c.progressValue = n.progressValue;
            if (c.ownsIcon && c.iconSurf) cairo_surface_destroy(c.iconSurf);
            c.iconSurf = icon;
            c.ownsIcon = owns;

            if (n.expireMs == 0 && n.urgency == 2) {
                c.sticky = true;
                c.remainMs = 60000.0;
            } else if (n.expireMs > 0) {
                c.sticky = false;
                c.remainMs = std::clamp(double(n.expireMs), 2500.0, 20000.0);
            } else {
                c.sticky = false;
                c.remainMs = (n.urgency == 2) ? 10000.0 : 5200.0;
            }
            measureCardHeight(c);
            if (isNew) {
                c.offsetX.snap(double(kCardW + 44));
                c.offsetX.setTarget(0.0);
                c.yPos.snap(double(m_surfH) - 4.0 - double(c.height));
                c.alpha = 0.0;
            }
        };

        if (existing) {
            populate(*existing, false);
        } else {
            NotifCard c;
            populate(c, true);
            m_cards.push_back(std::move(c));

            // Keep at most kMaxVisibleCards active cards
            int activeCount = 0;
            for (const auto &cc : m_cards) if (!cc.dismissing) ++activeCount;
            if (activeCount > kMaxVisibleCards) {
                for (size_t i = 0; i < m_cards.size(); ++i) {
                    if (!m_cards[i].dismissing) { dismissCard(i, 1); break; }
                }
            }
        }
    }

    if (!incoming.empty() || !closes.empty()) {
        layoutCards();
        if (!m_cards.empty()) {
            m_idleCleared = false;
            m_backdrop.setDockPaused(false);
            m_backdrop.ensureDesktopStream();
            m_windowsDirty = true;
        }
        scheduleRender();
    }
}

void LiquidNotifyApp::updateInputRegion() {
    if (!m_compositor || !m_surface) return;
    wl_region *reg = wl_compositor_create_region(m_compositor);
    for (const auto &c : m_cards) {
        if (c.dismissing || c.alpha < 0.1) continue;
        int x = static_cast<int>(std::floor(double(m_surfW - kCardW) + c.offsetX.pos));
        int y = static_cast<int>(std::floor(c.yPos.pos));
        if (x < m_surfW) {
            wl_region_add(reg, std::max(0, x), std::max(0, y), kCardW, c.height);
        }
    }
    wl_surface_set_input_region(m_surface, reg);
    wl_region_destroy(reg);
}

void LiquidNotifyApp::onPointerLeave() {
    m_mouseX = -1;
    m_mouseY = -1;
    bool changed = false;
    for (auto &c : m_cards) {
        if (c.hovered || c.hoverClose || c.hoverActionIdx != -1) {
            c.hovered = false;
            c.hoverClose = false;
            c.hoverActionIdx = -1;
            changed = true;
        }
    }
    if (changed) scheduleRender();
}

void LiquidNotifyApp::onPointerMotion(double x, double y) {
    m_mouseX = x;
    m_mouseY = y;
    bool changed = false;
    for (auto &c : m_cards) {
        if (c.dismissing) continue;
        double cx = double(m_surfW - kCardW) + c.offsetX.pos;
        double cy = c.yPos.pos;
        bool inCard = (x >= cx && x <= cx + kCardW && y >= cy && y <= cy + c.height);
        bool inClose = inCard && (x >= cx + kCardW - 34.0 && x <= cx + kCardW - 6.0 &&
                                  y >= cy + 6.0 && y <= cy + 32.0);
        int actIdx = -1;
        if (inCard) {
            for (int ai = 0; ai < static_cast<int>(c.actions.size()); ++ai) {
                const auto &a = c.actions[ai];
                if (x >= a.rx && x <= a.rx + a.rw && y >= a.ry && y <= a.ry + a.rh) {
                    actIdx = ai;
                    break;
                }
            }
        }
        if (c.hovered != inCard || c.hoverClose != inClose || c.hoverActionIdx != actIdx) {
            c.hovered = inCard;
            c.hoverClose = inClose;
            c.hoverActionIdx = actIdx;
            changed = true;
        }
    }
    if (changed) scheduleRender();
}

void LiquidNotifyApp::onPointerButton(uint32_t button, uint32_t state) {
    if (state != WL_POINTER_BUTTON_STATE_PRESSED) return;
    for (size_t i = 0; i < m_cards.size(); ++i) {
        auto &c = m_cards[i];
        if (c.dismissing || !c.hovered) continue;

        // Right or middle click anywhere on card -> instant smooth dismiss!
        if (button == BTN_RIGHT || button == BTN_MIDDLE) {
            dismissCard(i, 2);
            return;
        }
        if (button != BTN_LEFT) return;

        // Close 'x' button
        if (c.hoverClose) {
            dismissCard(i, 2);
            return;
        }
        // Specific action button
        if (c.hoverActionIdx >= 0 && c.hoverActionIdx < static_cast<int>(c.actions.size())) {
            emitDbusAction(c.id, c.actions[c.hoverActionIdx].key);
            dismissCard(i, 2);
            return;
        }
        // Body click -> default action and/or focus sender app window!
        if (c.hasDefaultAction) {
            emitDbusAction(c.id, "default");
        }
        activateAppForCard(c);
        dismissCard(i, 2);
        return;
    }
}

bool LiquidNotifyApp::init() {
    m_cfg = loadConfig();
    struct stat st{};
    if (stat(configFilePath().c_str(), &st) == 0) m_cfgMtime = st.st_mtime;
    m_apps.scan();

    m_dbusWakeFd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    m_timerFd = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);
    if (m_timerFd >= 0) {
        itimerspec ts{};
        ts.it_value.tv_nsec = 100000000;
        ts.it_interval.tv_nsec = 100000000;
        timerfd_settime(m_timerFd, 0, &ts, nullptr);
    }

    // Start D-Bus org.freedesktop.Notifications server IMMEDIATELY (responds in <0.1ms!)
    startDbusThread();

    m_display = wl_display_connect(nullptr);
    if (!m_display) return false;
    m_registry = wl_display_get_registry(m_display);
    wl_registry_add_listener(m_registry, &kRegL, this);
    wl_display_roundtrip(m_display);
    wl_display_roundtrip(m_display);
    if (!m_compositor || !m_layerShell) return false;
    selectActiveMonitor(false);

    m_fontOpts = cairo_font_options_create();
    cairo_font_options_set_antialias(m_fontOpts, CAIRO_ANTIALIAS_GRAY);
    cairo_font_options_set_hint_style(m_fontOpts, CAIRO_HINT_STYLE_SLIGHT);
    m_fdApp = pango_font_description_from_string("Noto Sans Medium 8.5");
    m_fdTitle = pango_font_description_from_string("Noto Sans SemiBold 10");
    m_fdBody = pango_font_description_from_string("Noto Sans 9.2");
    m_fdBtn = pango_font_description_from_string("Noto Sans Medium 8.8");

    if (m_screencast) {
        int fps = (m_cfg.backdrop_fps > 0) ? m_cfg.backdrop_fps : m_refreshHz;
        m_backdrop.init(m_screencast, m_screenW, m_screenH, fps, m_outputName, m_outputX, m_outputY);
        m_backdrop.setDockPaused(true);
    }

    m_surface = wl_compositor_create_surface(m_compositor);
    m_layerSurface = zwlr_layer_shell_v1_get_layer_surface(
        m_layerShell, m_surface, m_output,
        ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY, "notification");
    zwlr_layer_surface_v1_set_size(m_layerSurface, m_surfW, m_surfH);
    zwlr_layer_surface_v1_set_anchor(
        m_layerSurface, ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM | ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT);
    zwlr_layer_surface_v1_set_margin(m_layerSurface, 0, kMarginRight, kMarginBottom, 0);
    zwlr_layer_surface_v1_set_exclusive_zone(m_layerSurface, 0);
    zwlr_layer_surface_v1_set_keyboard_interactivity(m_layerSurface, 0);
    zwlr_layer_surface_v1_add_listener(m_layerSurface, &kLayerL, this);
    wl_surface_commit(m_surface);
    wl_display_roundtrip(m_display);

    std::cerr << "[liquid-notify] Ready (" << m_screenW << "x" << m_screenH << " @ " << m_refreshHz << " Hz)\n";
    return true;
}

int LiquidNotifyApp::run() {
    int wlFd = wl_display_get_fd(m_display);
    int pwFd = m_backdrop.notifyFd();

    while (m_running) {
        while (wl_display_prepare_read(m_display) != 0) wl_display_dispatch_pending(m_display);
        wl_display_flush(m_display);

        pollfd fds[4]{};
        int n = 0;
        int idxWl = n; fds[n++] = {wlFd, POLLIN, 0};
        int idxDbus = -1;
        if (m_dbusWakeFd >= 0) { idxDbus = n; fds[n++] = {m_dbusWakeFd, POLLIN, 0}; }
        int idxPw = -1;
        if (pwFd >= 0) { idxPw = n; fds[n++] = {pwFd, POLLIN, 0}; }
        int idxTimer = -1;
        // Only poll timerfd when cards are visible (true 0% CPU wakeups when idle!)
        if (m_timerFd >= 0 && !m_cards.empty()) { idxTimer = n; fds[n++] = {m_timerFd, POLLIN, 0}; }

        int ret = poll(fds, n, -1);
        if (ret < 0) {
            wl_display_cancel_read(m_display);
            if (errno == EINTR) continue;
            break;
        }

        if (fds[idxWl].revents & POLLIN) {
            if (wl_display_read_events(m_display) < 0) break;
            wl_display_dispatch_pending(m_display);
        } else {
            wl_display_cancel_read(m_display);
        }

        if (idxDbus >= 0 && (fds[idxDbus].revents & POLLIN)) {
            uint64_t val = 0;
            ssize_t r = read(m_dbusWakeFd, &val, sizeof(val));
            (void)r;
            processIncomingQueue();
        }
        if (idxPw >= 0 && (fds[idxPw].revents & POLLIN)) {
            m_backdrop.consumeNotify();
            if (!m_cards.empty()) scheduleRender();
        }
        if (idxTimer >= 0 && (fds[idxTimer].revents & POLLIN)) {
            uint64_t exp = 0;
            ssize_t r = read(m_timerFd, &exp, sizeof(exp));
            (void)r;
            if (!m_cards.empty()) {
                auto now = std::chrono::steady_clock::now();
                double dt = (m_lastFrameTime.time_since_epoch().count() > 0)
                    ? std::chrono::duration<double>(now - m_lastFrameTime).count() : 0.1;
                bool anyExpired = false;
                for (size_t i = 0; i < m_cards.size(); ++i) {
                    auto &c = m_cards[i];
                    if (!c.dismissing && !c.hovered && !c.sticky) {
                        if (c.remainMs - dt * 1000.0 <= 0.0) anyExpired = true;
                    }
                }
                if (anyExpired || hasActiveAnimation()) {
                    scheduleRender();
                } else {
                    // Advance countdown quietly without burning a GPU frame
                    for (auto &c : m_cards) {
                        if (!c.dismissing && !c.hovered && !c.sticky) {
                            c.remainMs = std::max(0.0, c.remainMs - dt * 1000.0);
                        }
                    }
                    m_lastFrameTime = now;
                }
            }
        }
    }

    stopDbusThread();
    m_cards.clear();
    m_backdrop.shutdown();
    m_renderer.shutdown();
    if (m_frameCb) wl_callback_destroy(m_frameCb);
    if (m_uiSurf) cairo_surface_destroy(m_uiSurf);
    if (m_fdApp) pango_font_description_free(m_fdApp);
    if (m_fdTitle) pango_font_description_free(m_fdTitle);
    if (m_fdBody) pango_font_description_free(m_fdBody);
    if (m_fdBtn) pango_font_description_free(m_fdBtn);
    if (m_fontOpts) cairo_font_options_destroy(m_fontOpts);
    for (auto &[_, w] : m_windows) {
        if (w->handle) org_kde_plasma_window_destroy(w->handle);
    }
    m_windows.clear();
    if (m_dbusWakeFd >= 0) close(m_dbusWakeFd);
    if (m_timerFd >= 0) close(m_timerFd);
    if (m_layerSurface) zwlr_layer_surface_v1_destroy(m_layerSurface);
    if (m_surface) wl_surface_destroy(m_surface);
    if (m_pointer) wl_pointer_destroy(m_pointer);
    if (m_seat) wl_seat_destroy(m_seat);
    if (m_winMgmt) org_kde_plasma_window_management_destroy(m_winMgmt);
    if (m_screencast) zkde_screencast_unstable_v1_destroy(m_screencast);
    if (m_layerShell) zwlr_layer_shell_v1_destroy(m_layerShell);
    for (auto &mon : m_monitors) {
        if (mon && mon->info.output) wl_output_destroy(mon->info.output);
    }
    m_monitors.clear();
    m_output = nullptr;
    if (m_compositor) wl_compositor_destroy(m_compositor);
    if (m_registry) wl_registry_destroy(m_registry);
    if (m_display) wl_display_disconnect(m_display);
    return 0;
}

} // namespace liquidnotify
