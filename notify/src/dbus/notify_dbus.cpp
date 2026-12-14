#include "core/notify_app.h"

#include <unistd.h>

#include <algorithm>
#include <cstring>
#include <iostream>

namespace liquidnotify {

namespace {

static const char kDbusIntrospectionXml[] = R"XML(
<node>
  <interface name="org.freedesktop.Notifications">
    <method name="GetCapabilities">
      <arg type="as" name="capabilities" direction="out"/>
    </method>
    <method name="Notify">
      <arg type="s" name="app_name" direction="in"/>
      <arg type="u" name="replaces_id" direction="in"/>
      <arg type="s" name="app_icon" direction="in"/>
      <arg type="s" name="summary" direction="in"/>
      <arg type="s" name="body" direction="in"/>
      <arg type="as" name="actions" direction="in"/>
      <arg type="a{sv}" name="hints" direction="in"/>
      <arg type="i" name="expire_timeout" direction="in"/>
      <arg type="u" name="id" direction="out"/>
    </method>
    <method name="CloseNotification">
      <arg type="u" name="id" direction="in"/>
    </method>
    <method name="GetServerInformation">
      <arg type="s" name="name" direction="out"/>
      <arg type="s" name="vendor" direction="out"/>
      <arg type="s" name="version" direction="out"/>
      <arg type="s" name="spec_version" direction="out"/>
    </method>
    <signal name="NotificationClosed">
      <arg type="u" name="id"/>
      <arg type="u" name="reason"/>
    </signal>
    <signal name="ActionInvoked">
      <arg type="u" name="id"/>
      <arg type="s" name="action_key"/>
    </signal>
  </interface>
</node>
)XML";

void onDbusMethodCall(GDBusConnection *, const gchar *, const gchar *, const gchar *,
                      const gchar *methodName, GVariant *params,
                      GDBusMethodInvocation *invocation, gpointer userData) {
    auto *app = static_cast<LiquidNotifyApp *>(userData);

    if (std::strcmp(methodName, "GetCapabilities") == 0) {
        GVariantBuilder b;
        g_variant_builder_init(&b, G_VARIANT_TYPE("as"));
        g_variant_builder_add(&b, "s", "body");
        g_variant_builder_add(&b, "s", "body-markup");
        g_variant_builder_add(&b, "s", "actions");
        g_variant_builder_add(&b, "s", "icon-static");
        g_variant_builder_add(&b, "s", "persistence");
        g_variant_builder_add(&b, "s", "action-icons");
        g_dbus_method_invocation_return_value(invocation, g_variant_new("(as)", &b));
        return;
    }

    if (std::strcmp(methodName, "GetServerInformation") == 0) {
        g_dbus_method_invocation_return_value(
            invocation, g_variant_new("(ssss)", "liquid-notify", "LiquidDesktop", "1.0", "1.2"));
        return;
    }

    if (std::strcmp(methodName, "CloseNotification") == 0) {
        guint32 id = 0;
        g_variant_get(params, "(u)", &id);
        app->enqueueClose(id);
        g_dbus_method_invocation_return_value(invocation, nullptr);
        return;
    }

    if (std::strcmp(methodName, "Notify") == 0) {
        const gchar *appName = nullptr;
        guint32 replacesId = 0;
        const gchar *appIcon = nullptr;
        const gchar *summary = nullptr;
        const gchar *body = nullptr;
        GVariantIter *actionsIter = nullptr;
        GVariantIter *hintsIter = nullptr;
        gint32 expireTimeout = -1;

        g_variant_get(params, "(&su&s&s&sasa{sv}i)",
                      &appName, &replacesId, &appIcon, &summary, &body,
                      &actionsIter, &hintsIter, &expireTimeout);

        IncomingNotif n;
        n.replacesId = replacesId;
        n.appName = appName ? toSingleLine(appName) : "";
        n.appIcon = appIcon ? appIcon : "";
        n.summary = summary ? toSingleLine(stripHtmlMarkup(summary)) : "";
        n.body = body ? stripHtmlMarkup(body) : "";
        n.expireMs = expireTimeout;

        // Parse action pairs: (key, label)
        if (actionsIter) {
            const gchar *k = nullptr;
            const gchar *lbl = nullptr;
            while (g_variant_iter_next(actionsIter, "&s", &k)) {
                if (!g_variant_iter_next(actionsIter, "&s", &lbl)) break;
                if (k && std::strcmp(k, "default") == 0) {
                    n.hasDefaultAction = true;
                } else if (k && lbl && lbl[0] && n.actions.size() < 3) {
                    n.actions.push_back({k, stripHtmlMarkup(lbl)});
                }
            }
            g_variant_iter_free(actionsIter);
        }

        // Parse hints dict
        if (hintsIter) {
            const gchar *hkey = nullptr;
            GVariant *hval = nullptr;
            while (g_variant_iter_next(hintsIter, "{&sv}", &hkey, &hval)) {
                if (!hkey || !hval) {
                    if (hval) g_variant_unref(hval);
                    continue;
                }
                if (std::strcmp(hkey, "urgency") == 0) {
                    if (g_variant_is_of_type(hval, G_VARIANT_TYPE_BYTE))
                        n.urgency = g_variant_get_byte(hval);
                    else if (g_variant_is_of_type(hval, G_VARIANT_TYPE_INT32))
                        n.urgency = g_variant_get_int32(hval);
                } else if (std::strcmp(hkey, "desktop-entry") == 0 && g_variant_is_of_type(hval, G_VARIANT_TYPE_STRING)) {
                    n.desktopEntry = g_variant_get_string(hval, nullptr);
                } else if ((std::strcmp(hkey, "image-path") == 0 || std::strcmp(hkey, "image_path") == 0) &&
                           g_variant_is_of_type(hval, G_VARIANT_TYPE_STRING)) {
                    n.imagePath = g_variant_get_string(hval, nullptr);
                } else if (std::strcmp(hkey, "value") == 0) {
                    if (g_variant_is_of_type(hval, G_VARIANT_TYPE_INT32))
                        n.progressValue = std::clamp(static_cast<int>(g_variant_get_int32(hval)), 0, 100);
                    else if (g_variant_is_of_type(hval, G_VARIANT_TYPE_UINT32))
                        n.progressValue = std::clamp(static_cast<int>(g_variant_get_uint32(hval)), 0, 100);
                } else if ((std::strcmp(hkey, "image-data") == 0 || std::strcmp(hkey, "image_data") == 0 ||
                            std::strcmp(hkey, "icon_data") == 0) &&
                           g_variant_is_of_type(hval, G_VARIANT_TYPE("(iiibiiay)"))) {
                    gint32 w = 0, h = 0, rs = 0, bps = 0, ch = 0;
                    gboolean hasA = FALSE;
                    GVariant *dataVar = nullptr;
                    g_variant_get(hval, "(iiibii@ay)", &w, &h, &rs, &hasA, &bps, &ch, &dataVar);
                    if (dataVar) {
                        gsize sz = 0;
                        const void *ptr = g_variant_get_fixed_array(dataVar, &sz, 1);
                        if (ptr && sz > 0 && w > 0 && h > 0 && w <= 2048 && h <= 2048 && bps == 8) {
                            n.rawImage.width = w;
                            n.rawImage.height = h;
                            n.rawImage.rowstride = rs;
                            n.rawImage.hasAlpha = (hasA != FALSE);
                            n.rawImage.bitsPerSample = bps;
                            n.rawImage.channels = ch;
                            const auto *bptr = static_cast<const uint8_t *>(ptr);
                            n.rawImage.bytes.assign(bptr, bptr + sz);
                        }
                        g_variant_unref(dataVar);
                    }
                }
                g_variant_unref(hval);
            }
            g_variant_iter_free(hintsIter);
        }

        uint32_t assignedId = app->enqueueNotify(std::move(n));
        g_dbus_method_invocation_return_value(invocation, g_variant_new("(u)", assignedId));
        return;
    }
}

static const GDBusInterfaceVTable kDbusVTable = {
    .method_call = onDbusMethodCall,
    .get_property = nullptr,
    .set_property = nullptr,
    .padding = {}
};


} // namespace

uint32_t LiquidNotifyApp::enqueueNotify(IncomingNotif n) {
    uint32_t id = (n.replacesId > 0) ? n.replacesId : m_nextId.fetch_add(1, std::memory_order_relaxed);
    if (id == 0) id = m_nextId.fetch_add(1, std::memory_order_relaxed);
    n.id = id;
    {
        std::lock_guard<std::mutex> lk(m_queueMtx);
        m_pendingNotifs.push_back(std::move(n));
    }
    if (m_dbusWakeFd >= 0) {
        uint64_t one = 1;
        ssize_t r = write(m_dbusWakeFd, &one, sizeof(one));
        (void)r;
    }
    return id;
}

void LiquidNotifyApp::enqueueClose(uint32_t id) {
    {
        std::lock_guard<std::mutex> lk(m_queueMtx);
        m_pendingCloses.push_back(id);
    }
    if (m_dbusWakeFd >= 0) {
        uint64_t one = 1;
        ssize_t r = write(m_dbusWakeFd, &one, sizeof(one));
        (void)r;
    }
}

void LiquidNotifyApp::emitDbusClosed(uint32_t id, uint32_t reason) {
    if (!m_dbusCtx || !m_dbusConn) return;
    struct Payload { GDBusConnection *conn; uint32_t id; uint32_t reason; };
    auto *p = new Payload{m_dbusConn, id, reason};
    g_main_context_invoke(m_dbusCtx, [](gpointer data) -> gboolean {
        auto *pl = static_cast<Payload *>(data);
        if (pl->conn && !g_dbus_connection_is_closed(pl->conn)) {
            g_dbus_connection_emit_signal(pl->conn, nullptr, "/org/freedesktop/Notifications",
                                          "org.freedesktop.Notifications", "NotificationClosed",
                                          g_variant_new("(uu)", pl->id, pl->reason), nullptr);
        }
        delete pl;
        return G_SOURCE_REMOVE;
    }, p);
}

void LiquidNotifyApp::emitDbusAction(uint32_t id, const std::string &actionKey) {
    if (!m_dbusCtx || !m_dbusConn) return;
    struct Payload { GDBusConnection *conn; uint32_t id; std::string key; };
    auto *p = new Payload{m_dbusConn, id, actionKey};
    g_main_context_invoke(m_dbusCtx, [](gpointer data) -> gboolean {
        auto *pl = static_cast<Payload *>(data);
        if (pl->conn && !g_dbus_connection_is_closed(pl->conn)) {
            g_dbus_connection_emit_signal(pl->conn, nullptr, "/org/freedesktop/Notifications",
                                          "org.freedesktop.Notifications", "ActionInvoked",
                                          g_variant_new("(us)", pl->id, pl->key.c_str()), nullptr);
        }
        delete pl;
        return G_SOURCE_REMOVE;
    }, p);
}

void LiquidNotifyApp::startDbusThread() {
    m_dbusThread = std::thread([this]() {
        m_dbusCtx = g_main_context_new();
        g_main_context_push_thread_default(m_dbusCtx);
        m_dbusLoop = g_main_loop_new(m_dbusCtx, FALSE);
        m_dbusNodeInfo = g_dbus_node_info_new_for_xml(kDbusIntrospectionXml, nullptr);

        auto onBusAcquired = [](GDBusConnection *conn, const gchar *, gpointer ud) {
            auto *self = static_cast<LiquidNotifyApp *>(ud);
            self->m_dbusConn = conn;
            if (self->m_dbusNodeInfo && self->m_dbusNodeInfo->interfaces[0]) {
                self->m_dbusRegId = g_dbus_connection_register_object(
                    conn, "/org/freedesktop/Notifications",
                    self->m_dbusNodeInfo->interfaces[0],
                    &kDbusVTable, self, nullptr, nullptr);
            }
        };
        auto onNameAcquired = [](GDBusConnection *, const gchar *name, gpointer) {
            std::cerr << "[liquid-notify] Acquired D-Bus name: " << (name ? name : "") << "\n";
        };
        auto onNameLost = [](GDBusConnection *, const gchar *name, gpointer) {
            std::cerr << "[liquid-notify] Lost/could not acquire D-Bus name: " << (name ? name : "") << "\n";
        };

        m_dbusOwnerId = g_bus_own_name(
            G_BUS_TYPE_SESSION,
            "org.freedesktop.Notifications",
            static_cast<GBusNameOwnerFlags>(G_BUS_NAME_OWNER_FLAGS_ALLOW_REPLACEMENT | G_BUS_NAME_OWNER_FLAGS_REPLACE),
            onBusAcquired, onNameAcquired, onNameLost, this, nullptr);

        g_main_loop_run(m_dbusLoop);

        if (m_dbusOwnerId) { g_bus_unown_name(m_dbusOwnerId); m_dbusOwnerId = 0; }
        if (m_dbusConn && m_dbusRegId) {
            g_dbus_connection_unregister_object(m_dbusConn, m_dbusRegId);
            m_dbusRegId = 0;
        }
        m_dbusConn = nullptr;
        if (m_dbusNodeInfo) { g_dbus_node_info_unref(m_dbusNodeInfo); m_dbusNodeInfo = nullptr; }
        g_main_loop_unref(m_dbusLoop);
        m_dbusLoop = nullptr;
        g_main_context_pop_thread_default(m_dbusCtx);
        g_main_context_unref(m_dbusCtx);
        m_dbusCtx = nullptr;
    });
}

void LiquidNotifyApp::stopDbusThread() {
    if (m_dbusLoop) g_main_loop_quit(m_dbusLoop);
    if (m_dbusThread.joinable()) m_dbusThread.join();
}

} // namespace liquidnotify
