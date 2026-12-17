#include "backdrop_capture.h"

#include <gio/gio.h>
#include <pipewire/pipewire.h>
#include <spa/param/video/format-utils.h>
#include <spa/pod/builder.h>
#include <sys/eventfd.h>
#include <sys/mman.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <sstream>

namespace liquiddock {

namespace {

void convertRowToRgba(const uint8_t *src, uint8_t *dst, int count, uint32_t spaFmt) {
    if (spaFmt == SPA_VIDEO_FORMAT_RGBA) {
        std::memcpy(dst, src, static_cast<size_t>(count) * 4);
    } else if (spaFmt == SPA_VIDEO_FORMAT_RGBx) {
        for (int i = 0; i < count; ++i) {
            dst[i * 4 + 0] = src[i * 4 + 0];
            dst[i * 4 + 1] = src[i * 4 + 1];
            dst[i * 4 + 2] = src[i * 4 + 2];
            dst[i * 4 + 3] = 255;
        }
    } else {
        const bool forceOpaque = (spaFmt == SPA_VIDEO_FORMAT_BGRx);
        for (int i = 0; i < count; ++i) {
            dst[i * 4 + 0] = src[i * 4 + 2];
            dst[i * 4 + 1] = src[i * 4 + 1];
            dst[i * 4 + 2] = src[i * 4 + 0];
            dst[i * 4 + 3] = forceOpaque ? 255 : src[i * 4 + 3];
        }
    }
}

} // namespace

BackdropCapture::BackdropCapture() {
    m_desktopSlot.owner = this;
    m_desktopSlot.isOverlay = false;
    for (int i = 0; i < kMaxOverlays; ++i) {
        m_overlaySlots[i].owner = this;
        m_overlaySlots[i].isOverlay = true;
    }
}

BackdropCapture::~BackdropCapture() {
    shutdown();
}

std::string BackdropCapture::findDesktopWindowUuid() {
    GError *err = nullptr;
    GMainContext *ctx = g_main_context_new();
    g_main_context_push_thread_default(ctx);

    GDBusConnection *bus = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, &err);
    if (err) { g_error_free(err); err = nullptr; }
    if (!bus) {
        g_main_context_pop_thread_default(ctx);
        g_main_context_unref(ctx);
        return {};
    }

    const char *uniqueName = g_dbus_connection_get_unique_name(bus);
    if (!uniqueName || !uniqueName[0]) {
        g_object_unref(bus);
        g_main_context_pop_thread_default(ctx);
        g_main_context_unref(ctx);
        return {};
    }

    struct ProbeReply {
        bool received = false;
        std::string payload;
    } reply{};

    static constexpr const char *kProbeXml =
        "<node>"
        "  <interface name='com.liquidbar.DesktopProbe'>"
        "    <method name='Report'>"
        "      <arg type='s' name='payload' direction='in'/>"
        "    </method>"
        "  </interface>"
        "</node>";

    GDBusNodeInfo *introspection = g_dbus_node_info_new_for_xml(kProbeXml, &err);
    if (err) { g_error_free(err); err = nullptr; }
    if (!introspection) {
        g_object_unref(bus);
        g_main_context_pop_thread_default(ctx);
        g_main_context_unref(ctx);
        return {};
    }

    int seq = ++m_probeSeq;
    char objPath[96];
    std::snprintf(objPath, sizeof(objPath), "/com/liquidbar/DesktopProbe_%d_%d", getpid(), seq);
    char pluginName[96];
    std::snprintf(pluginName, sizeof(pluginName), "liquid_dock_desk_%d_%d", getpid(), seq);

    static const GDBusInterfaceVTable kVTable = {
        .method_call = [](GDBusConnection *, const gchar *, const gchar *, const gchar *,
                          const gchar *methodName, GVariant *params,
                          GDBusMethodInvocation *invocation, gpointer userData) {
            auto *rep = static_cast<ProbeReply *>(userData);
            if (std::strcmp(methodName, "Report") == 0) {
                const char *text = nullptr;
                g_variant_get(params, "(&s)", &text);
                if (text) rep->payload = text;
                rep->received = true;
            }
            g_dbus_method_invocation_return_value(invocation, nullptr);
        },
        .get_property = nullptr,
        .set_property = nullptr,
        .padding = {nullptr}
    };

    guint regId = g_dbus_connection_register_object(
        bus, objPath, introspection->interfaces[0], &kVTable, &reply, nullptr, &err);
    if (err) { g_error_free(err); err = nullptr; }

    // Write KWin probe script into an anonymous RAM-only memfd (zero /tmp files, zero journalctl!)
    std::ostringstream js;
    js << "var out = [];\n"
       << "for (var w of workspace.windowList()) {\n"
       << "  if (w.desktopWindow && String(w.resourceClass).toLowerCase().indexOf('plasmashell') >= 0) {\n"
       << "    var oname = (w.output && w.output.name) ? String(w.output.name) : '';\n"
       << "    out.push(w.internalId + '|' + w.x + ',' + w.y + ',' + w.width + ',' + w.height + '|' + oname);\n"
       << "  }\n"
       << "}\n"
       << "callDBus('" << uniqueName << "', '" << objPath
       << "', 'com.liquidbar.DesktopProbe', 'Report', out.join('\\n'));\n";
    const std::string jsStr = js.str();

    int memFd = memfd_create("liquid-desktop-probe", MFD_CLOEXEC);
    int sid = -1;
    if (regId > 0 && memFd >= 0) {
        ssize_t wr = write(memFd, jsStr.data(), jsStr.size());
        (void)wr;
        lseek(memFd, 0, SEEK_SET);
        char memPath[96];
        std::snprintf(memPath, sizeof(memPath), "/proc/%d/fd/%d", getpid(), memFd);

        GVariant *res = g_dbus_connection_call_sync(
            bus, "org.kde.KWin", "/Scripting", "org.kde.kwin.Scripting",
            "loadScript", g_variant_new("(ss)", memPath, pluginName),
            G_VARIANT_TYPE("(i)"), G_DBUS_CALL_FLAGS_NONE, 1500, nullptr, &err);
        if (err) { g_error_free(err); err = nullptr; }
        if (res) {
            g_variant_get(res, "(i)", &sid);
            g_variant_unref(res);
        }
    }

    if (sid >= 0) {
        char scriptObj[64];
        std::snprintf(scriptObj, sizeof(scriptObj), "/Scripting/Script%d", sid);
        GVariant *r1 = g_dbus_connection_call_sync(
            bus, "org.kde.KWin", scriptObj, "org.kde.kwin.Script",
            "run", nullptr, nullptr, G_DBUS_CALL_FLAGS_NONE, 1500, nullptr, &err);
        if (err) { g_error_free(err); err = nullptr; }
        if (r1) g_variant_unref(r1);

        auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
        while (!reply.received && std::chrono::steady_clock::now() < deadline) {
            if (!g_main_context_iteration(ctx, FALSE)) {
                usleep(2000);
            }
        }

        GVariant *r2 = g_dbus_connection_call_sync(
            bus, "org.kde.KWin", scriptObj, "org.kde.kwin.Script",
            "stop", nullptr, nullptr, G_DBUS_CALL_FLAGS_NONE, 1500, nullptr, &err);
        if (err) { g_error_free(err); err = nullptr; }
        if (r2) g_variant_unref(r2);

        GVariant *r3 = g_dbus_connection_call_sync(
            bus, "org.kde.KWin", "/Scripting", "org.kde.kwin.Scripting",
            "unloadScript", g_variant_new("(s)", pluginName),
            G_VARIANT_TYPE("(b)"), G_DBUS_CALL_FLAGS_NONE, 1500, nullptr, &err);
        if (err) { g_error_free(err); err = nullptr; }
        if (r3) g_variant_unref(r3);
    }

    if (memFd >= 0) close(memFd);
    if (regId > 0) g_dbus_connection_unregister_object(bus, regId);
    g_dbus_node_info_unref(introspection);
    g_object_unref(bus);
    g_main_context_pop_thread_default(ctx);
    g_main_context_unref(ctx);

    if (!reply.received || reply.payload.empty()) return {};

    // Parse all desktop windows across monitors and pick the best match for m_outputName / (m_outputX, m_outputY)
    struct DesktopCandidate {
        std::string uuid;
        int x = 0, y = 0, w = 0, h = 0;
        std::string outputName;
    };
    std::vector<DesktopCandidate> candidates;
    std::istringstream iss(reply.payload);
    std::string line;
    while (std::getline(iss, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        size_t b1 = line.find('|');
        if (b1 == std::string::npos) continue;
        size_t b2 = line.find('|', b1 + 1);
        DesktopCandidate c;
        c.uuid = line.substr(0, b1);
        std::string geoStr = (b2 == std::string::npos) ? line.substr(b1 + 1) : line.substr(b1 + 1, b2 - b1 - 1);
        if (b2 != std::string::npos) c.outputName = line.substr(b2 + 1);
        std::sscanf(geoStr.c_str(), "%d,%d,%d,%d", &c.x, &c.y, &c.w, &c.h);
        if (!c.uuid.empty()) candidates.push_back(std::move(c));
    }
    if (candidates.empty()) return {};

    auto ieq = [](const std::string &a, const std::string &b) {
        if (a.size() != b.size()) return false;
        for (size_t i = 0; i < a.size(); ++i) {
            if (std::tolower(static_cast<unsigned char>(a[i])) !=
                std::tolower(static_cast<unsigned char>(b[i]))) return false;
        }
        return true;
    };

    const DesktopCandidate *best = &candidates[0];
    bool matchedName = false;
    if (!m_outputName.empty()) {
        for (const auto &c : candidates) {
            if (!c.outputName.empty() && ieq(c.outputName, m_outputName)) {
                best = &c;
                matchedName = true;
                break;
            }
        }
    }
    if (!matchedName) {
        for (const auto &c : candidates) {
            if (std::abs(c.x - m_outputX) <= 4 && std::abs(c.y - m_outputY) <= 4) {
                best = &c;
                break;
            }
        }
    }

    if (best->w > 0 && best->h > 0) {
        m_outputX = best->x;
        m_outputY = best->y;
        m_screenW = best->w;
        m_screenH = best->h;
    }
    return best->uuid;
}

bool BackdropCapture::init(zkde_screencast_unstable_v1 *screencast, int screenW, int screenH, int maxFps,
                           const std::string &outputName, int outputX, int outputY) {
    m_screencast = screencast;
    m_outputName = outputName;
    m_outputX = outputX;
    m_outputY = outputY;
    if (screenW > 0) m_screenW = screenW;
    if (screenH > 0) m_screenH = screenH;
    m_maxFps.store(std::clamp(maxFps, 10, 360), std::memory_order_relaxed);
    if (!m_screencast) return false;

    m_notifyFd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    if (m_notifyFd < 0) return false;

    pw_init(nullptr, nullptr);
    m_pwInited = true;

    m_pwLoop = pw_thread_loop_new("liquid-dock-pw", nullptr);
    if (!m_pwLoop || pw_thread_loop_start(m_pwLoop) < 0) {
        shutdown();
        return false;
    }

    m_desktopUuid = findDesktopWindowUuid();
    if (!m_desktopUuid.empty()) {
        std::cerr << "[liquid-dock] Desktop wallpaper UUID=" << m_desktopUuid
                  << " (" << m_screenW << "x" << m_screenH << "+" << m_outputX << "+" << m_outputY
                  << (m_outputName.empty() ? "" : (" " + m_outputName)) << ")\n";
        startStream(m_desktopSlot, m_desktopUuid, RectI{m_outputX, m_outputY, m_screenW, m_screenH});
    } else {
        m_desktopSlot.needsReconnect.store(true, std::memory_order_relaxed);
    }
    return true;
}

void BackdropCapture::setMonitor(const std::string &outputName, int outputX, int outputY, int screenW, int screenH) {
    bool changed = (m_outputName != outputName || m_outputX != outputX || m_outputY != outputY ||
                    (screenW > 0 && m_screenW != screenW) || (screenH > 0 && m_screenH != screenH));
    {
        std::lock_guard<std::mutex> lk(m_mutex);
        m_outputName = outputName;
        m_outputX = outputX;
        m_outputY = outputY;
        if (screenW > 0) m_screenW = screenW;
        if (screenH > 0) m_screenH = screenH;
    }
    if (changed && m_screencast && m_pwLoop) {
        m_desktopSlot.needsReconnect.store(true, std::memory_order_relaxed);
        ensureDesktopStream();
    }
}

bool BackdropCapture::hasDesktopStream() const {
    if (!m_desktopSlot.wlStream || m_desktopSlot.needsReconnect.load(std::memory_order_relaxed)) {
        return false;
    }
    std::lock_guard<std::mutex> lk(m_mutex);
    if (m_desktopSlot.valid) return true;
    auto elapsed = std::chrono::steady_clock::now() - m_desktopStartTime;
    return elapsed < std::chrono::seconds(4);
}

void BackdropCapture::ensureDesktopStream() {
    if (!m_screencast || !m_pwLoop) return;
    if (hasDesktopStream()) return;

    std::string uuid = findDesktopWindowUuid();
    if (uuid.empty()) return;

    stopStream(m_desktopSlot);
    m_desktopUuid = uuid;
    m_desktopSlot.needsReconnect.store(false, std::memory_order_relaxed);
    std::cerr << "[liquid-dock] Re-acquired desktop wallpaper UUID=" << m_desktopUuid
              << " (" << m_screenW << "x" << m_screenH << "+" << m_outputX << "+" << m_outputY << ")\n";
    startStream(m_desktopSlot, m_desktopUuid, RectI{m_outputX, m_outputY, m_screenW, m_screenH});
}

void BackdropCapture::shutdown() {
    for (int i = 0; i < kMaxOverlays; ++i) {
        stopStream(m_overlaySlots[i]);
    }
    m_overlayZOrder.clear();
    stopStream(m_desktopSlot);
    if (m_pwLoop) {
        pw_thread_loop_stop(m_pwLoop);
        pw_thread_loop_destroy(m_pwLoop);
        m_pwLoop = nullptr;
    }
    if (m_pwInited) {
        pw_deinit();
        m_pwInited = false;
    }
    if (m_notifyFd >= 0) {
        close(m_notifyFd);
        m_notifyFd = -1;
    }
}

void BackdropCapture::setMaxFps(int fps) {
    m_maxFps.store(std::clamp(fps, 10, 360), std::memory_order_relaxed);
}

void BackdropCapture::setDockPaused(bool paused) {
    bool prev = m_dockPaused.exchange(paused, std::memory_order_relaxed);
    if (prev && !paused) {
        std::lock_guard<std::mutex> lk(m_mutex);
        if (!m_desktopSlot.rawRgba.empty()) {
            recropDesktopFromRawLocked();
        }
        for (int i = 0; i < kMaxOverlays; ++i) {
            if (!m_overlaySlots[i].rawRgba.empty()) {
                recropOverlayFromRawLocked(m_overlaySlots[i]);
            }
        }
        compositeBackdropLocked();
    }
}

void BackdropCapture::setCaptureRect(const RectI &screenRect) {
    std::lock_guard<std::mutex> lk(m_mutex);
    if (m_captureRect.x == screenRect.x && m_captureRect.y == screenRect.y &&
        m_captureRect.w == screenRect.w && m_captureRect.h == screenRect.h) {
        return;
    }
    m_captureRect = screenRect;
    for (auto &slot : m_overlaySlots) {
        if (slot.cropOnly) slot.needsReconnect = true;
    }
    if (m_captureRect.w <= 0 || m_captureRect.h <= 0) return;

    bool haveAny = false;
    if (!m_desktopSlot.rawRgba.empty()) {
        recropDesktopFromRawLocked();
        haveAny = true;
    }
    for (int i = 0; i < kMaxOverlays; ++i) {
        if (!m_overlaySlots[i].rawRgba.empty()) {
            recropOverlayFromRawLocked(m_overlaySlots[i]);
            haveAny = true;
        }
    }
    if (haveAny) {
        compositeBackdropLocked();
    }
}

void BackdropCapture::setLauncherCaptureRect(const RectI &screenRect, bool active) {
    std::lock_guard<std::mutex> lk(m_mutex);
    m_launcherRect = screenRect;
    m_launcherActive = active;
    if (active) {
        for (auto &slot : m_overlaySlots) {
            if (slot.cropOnly) slot.needsReconnect = true;
        }
    }
    if (!active) {
        m_launcherDesktopRgba.clear();
        m_launcherDeskW = m_launcherDeskH = 0;
        m_launcherRgba.clear();
        m_launcherW = m_launcherH = 0;
    } else if (m_launcherRect.w > 0 && m_launcherRect.h > 0) {
        bool haveData = false;
        if (!m_desktopSlot.rawRgba.empty()) {
            recropLauncherDesktopFromRawLocked();
            haveData = true;
        }
        for (int slotIdx : m_overlayZOrder) {
            if (slotIdx >= 0 && slotIdx < kMaxOverlays && !m_overlaySlots[slotIdx].rawRgba.empty()) {
                haveData = true;
                break;
            }
        }
        if (haveData) {
            compositeLauncherLocked();
        }
    }
}

void BackdropCapture::setClockSampleRect(const RectI &screenRect) {
    std::lock_guard<std::mutex> lk(m_mutex);
    m_clockSampleRect = screenRect;
    if (!m_desktopSlot.rawRgba.empty()) {
        sampleClockColorFromRawLocked();
    }
}

SampledColor BackdropCapture::getClockBackdropColor() const {
    std::lock_guard<std::mutex> lk(m_mutex);
    return m_clockBgColor;
}

void BackdropCapture::setOverlayWindows(const std::vector<WindowStreamTarget> &targets) {
    if (!m_screencast || !m_pwLoop) return;

    // Limit to topmost kMaxOverlays targets (targets are passed in bottom-to-top Z-order)
    size_t startIdx = (targets.size() > static_cast<size_t>(kMaxOverlays))
                          ? (targets.size() - static_cast<size_t>(kMaxOverlays))
                          : 0;

    std::vector<WindowStreamTarget> activeTargets(targets.begin() + static_cast<ptrdiff_t>(startIdx), targets.end());

    // 1. Stop any existing slot whose UUID is no longer in activeTargets
    bool changed = false;
    for (int i = 0; i < kMaxOverlays; ++i) {
        if (m_overlaySlots[i].uuid.empty()) continue;
        auto &slot = m_overlaySlots[i];
        auto target = std::find_if(activeTargets.begin(), activeTargets.end(),
                                   [&](const auto &t) { return t.uuid == slot.uuid; });
        if (target == activeTargets.end()) {
            stopStream(slot);
            changed = true;
        }
    }

    // 2. Assign/update slots for each active target and record bottom-to-top Z-order
    std::vector<int> newOrder;
    newOrder.reserve(activeTargets.size());
    for (const auto &t : activeTargets) {
        if (t.uuid.empty()) continue;
        int slotIdx = -1;
        for (int i = 0; i < kMaxOverlays; ++i) {
            if (m_overlaySlots[i].uuid == t.uuid) {
                slotIdx = i;
                break;
            }
        }
        if (slotIdx >= 0) {
            auto &slot = m_overlaySlots[slotIdx];
            bool restart = false;
            {
                std::lock_guard<std::mutex> lk(m_mutex);
                bool moved = slot.windowGeo.x != t.geo.x || slot.windowGeo.y != t.geo.y ||
                             slot.windowGeo.w != t.geo.w || slot.windowGeo.h != t.geo.h;
                slot.windowGeo = t.geo;
                restart = slot.cropOnly && (moved || m_launcherActive || slot.needsReconnect);
                if (moved && !slot.rawRgba.empty()) {
                    recropOverlayFromRawLocked(slot);
                    changed = true;
                }
            }
            if (restart) {
                stopStream(slot);
                startStream(slot, t.uuid, t.geo);
                changed = true;
            }
        } else {
            // Find a free slot
            for (int i = 0; i < kMaxOverlays; ++i) {
                if (m_overlaySlots[i].uuid.empty()) {
                    slotIdx = i;
                    break;
                }
            }
            if (slotIdx >= 0) {
                startStream(m_overlaySlots[slotIdx], t.uuid, t.geo);
                changed = true;
            }
        }
        if (slotIdx >= 0) {
            newOrder.push_back(slotIdx);
        }
    }

    {
        std::lock_guard<std::mutex> lk(m_mutex);
        if (newOrder != m_overlayZOrder) {
            m_overlayZOrder = std::move(newOrder);
            changed = true;
        }
        if (changed) {
            compositeBackdropLocked();
            if (m_launcherActive) compositeLauncherLocked();
        }
    }
}

// Called on the Wayland thread by the existing desktop retry timer. Never
// destroy a PipeWire stream from inside its own state callback.
void BackdropCapture::retryFailedOverlays() {
    for (auto &slot : m_overlaySlots) {
        if (slot.uuid.empty() || !slot.needsReconnect) continue;
        const auto uuid = slot.uuid;
        const auto geo = slot.windowGeo;
        stopStream(slot);
        startStream(slot, uuid, geo);
    }
}

void BackdropCapture::startStream(StreamSlot &slot, const std::string &uuid, const RectI &winGeo) {
    if (!m_screencast || uuid.empty()) return;
    slot.uuid = uuid;
    slot.windowGeo = winGeo;
    slot.valid = false;
    slot.needsReconnect = false;
    if (!slot.isOverlay) {
        m_desktopStartTime = std::chrono::steady_clock::now();
    }

    slot.wlStream = zkde_screencast_unstable_v1_stream_window(
        m_screencast, uuid.c_str(), ZKDE_SCREENCAST_UNSTABLE_V1_POINTER_HIDDEN);

    static const zkde_screencast_stream_unstable_v1_listener kListener = {
        .closed = [](void *data, zkde_screencast_stream_unstable_v1 *) {
            auto *s = static_cast<StreamSlot *>(data);
            std::lock_guard<std::mutex> lk(s->owner->m_mutex);
            s->valid = false;
            s->needsReconnect = true;
        },
        .created = [](void *data, zkde_screencast_stream_unstable_v1 *, uint32_t node) {
            auto *s = static_cast<StreamSlot *>(data);
            s->owner->attachPipeWireStream(*s, node);
        },
        .failed = [](void *data, zkde_screencast_stream_unstable_v1 *stream, const char *) {
            auto *s = static_cast<StreamSlot *>(data);
            zkde_screencast_stream_unstable_v1_close(stream);
            s->wlStream = nullptr;
            s->needsReconnect = true;
        }
    };
    zkde_screencast_stream_unstable_v1_add_listener(slot.wlStream, &kListener, &slot);
}

void BackdropCapture::stopStream(StreamSlot &slot) {
    if (slot.pwStream && m_pwLoop) {
        pw_thread_loop_lock(m_pwLoop);
        pw_stream_destroy(slot.pwStream);
        slot.pwStream = nullptr;
        pw_thread_loop_unlock(m_pwLoop);
    }
    if (slot.wlStream) {
        zkde_screencast_stream_unstable_v1_close(slot.wlStream);
        slot.wlStream = nullptr;
    }
    slot.uuid.clear();
    slot.nodeId = 0;
    {
        std::lock_guard<std::mutex> lk(m_mutex);
        slot.valid = false;
        slot.cropOnly = false;
        slot.lastProcess = {};
        slot.frameW = slot.frameH = 0;
        slot.croppedRgba.clear();
        slot.cropW = 0;
        slot.cropH = 0;
        slot.rawRgba.clear();
        slot.rawW = 0;
        slot.rawH = 0;
    }
}

void BackdropCapture::attachPipeWireStream(StreamSlot &slot, uint32_t nodeId) {
    if (!m_pwLoop || nodeId == 0) {
        slot.needsReconnect = true;
        return;
    }
    slot.nodeId = nodeId;

    pw_thread_loop_lock(m_pwLoop);
    if (slot.pwStream) {
        pw_stream_destroy(slot.pwStream);
        slot.pwStream = nullptr;
    }

    static const pw_stream_events kEvents = {
        .version = PW_VERSION_STREAM_EVENTS,
        .state_changed = [](void *data, enum pw_stream_state oldState, enum pw_stream_state state, const char *) {
            auto *s = static_cast<StreamSlot *>(data);
            if (state == PW_STREAM_STATE_ERROR ||
                (oldState != PW_STREAM_STATE_UNCONNECTED && state == PW_STREAM_STATE_UNCONNECTED)) {
                s->needsReconnect = true;
            }
        },
        .param_changed = [](void *data, uint32_t id, const spa_pod *param) {
            auto *s = static_cast<StreamSlot *>(data);
            s->owner->onStreamParamChanged(*s, id, param);
        },
        .process = [](void *data) {
            auto *s = static_cast<StreamSlot *>(data);
            s->owner->onStreamProcess(*s);
        },
    };

    pw_properties *props = pw_properties_new(
        PW_KEY_MEDIA_TYPE, "Video",
        PW_KEY_MEDIA_CATEGORY, "Capture",
        PW_KEY_MEDIA_ROLE, "Screen",
        nullptr);

    slot.pwStream = pw_stream_new_simple(
        pw_thread_loop_get_loop(m_pwLoop),
        slot.isOverlay ? "liquid-dock-overlay" : "liquid-dock-desktop",
        props,
        &kEvents,
        &slot);

    if (slot.pwStream) {
        uint8_t podBuf[1024];
        spa_pod_builder b = SPA_POD_BUILDER_INIT(podBuf, sizeof(podBuf));
        spa_rectangle defSize = SPA_RECTANGLE(1920, 1080);
        spa_rectangle minSize = SPA_RECTANGLE(1, 1);
        spa_rectangle maxSize = SPA_RECTANGLE(7680, 4320);
        int fps = m_maxFps.load(std::memory_order_relaxed);
        spa_fraction defFps = SPA_FRACTION(static_cast<uint32_t>(fps), 1);
        spa_fraction minFps = SPA_FRACTION(0, 1);
        spa_fraction maxFps = SPA_FRACTION(static_cast<uint32_t>(std::max(fps, 240)), 1);

        const spa_pod *params[1];
        params[0] = static_cast<const spa_pod *>(spa_pod_builder_add_object(
            &b, SPA_TYPE_OBJECT_Format, SPA_PARAM_EnumFormat,
            SPA_FORMAT_mediaType, SPA_POD_Id(SPA_MEDIA_TYPE_video),
            SPA_FORMAT_mediaSubtype, SPA_POD_Id(SPA_MEDIA_SUBTYPE_raw),
            SPA_FORMAT_VIDEO_format, SPA_POD_CHOICE_ENUM_Id(
                5,
                SPA_VIDEO_FORMAT_BGRx,
                SPA_VIDEO_FORMAT_BGRx,
                SPA_VIDEO_FORMAT_BGRA,
                SPA_VIDEO_FORMAT_RGBx,
                SPA_VIDEO_FORMAT_RGBA),
            SPA_FORMAT_VIDEO_size, SPA_POD_CHOICE_RANGE_Rectangle(&defSize, &minSize, &maxSize),
            SPA_FORMAT_VIDEO_framerate, SPA_POD_CHOICE_RANGE_Fraction(&defFps, &minFps, &maxFps)));

        int result = pw_stream_connect(
            slot.pwStream,
            PW_DIRECTION_INPUT,
            nodeId,
            static_cast<pw_stream_flags>(PW_STREAM_FLAG_AUTOCONNECT | PW_STREAM_FLAG_MAP_BUFFERS),
            params, 1);
        if (result < 0) slot.needsReconnect = true;
    } else {
        slot.needsReconnect = true;
    }

    pw_thread_loop_unlock(m_pwLoop);
}

void BackdropCapture::onStreamParamChanged(StreamSlot &slot, uint32_t id, const void *paramPtr) {
    const auto *param = static_cast<const spa_pod *>(paramPtr);
    if (!param || id != SPA_PARAM_Format) return;

    spa_video_info_raw info{};
    if (spa_format_video_raw_parse(param, &info) < 0) return;

    {
        std::lock_guard<std::mutex> lk(m_mutex);
        slot.lastProcess = {};
        slot.videoFormat = info.format;
        slot.frameW = static_cast<int>(info.size.width);
        slot.frameH = static_cast<int>(info.size.height);
    }

    // Request minimum buffer count (2) to keep RAM usage minimal
    uint8_t podBuf[512];
    spa_pod_builder b = SPA_POD_BUILDER_INIT(podBuf, sizeof(podBuf));
    const spa_pod *params[1];
    params[0] = static_cast<const spa_pod *>(spa_pod_builder_add_object(
        &b, SPA_TYPE_OBJECT_ParamBuffers, SPA_PARAM_Buffers,
        SPA_PARAM_BUFFERS_buffers, SPA_POD_CHOICE_RANGE_Int(2, 1, 3),
        SPA_PARAM_BUFFERS_dataType, SPA_POD_CHOICE_FLAGS_Int(
            (1 << SPA_DATA_MemPtr) | (1 << SPA_DATA_MemFd))));
    pw_stream_update_params(slot.pwStream, params, 1);
}

void BackdropCapture::onStreamProcess(StreamSlot &slot) {
    // Drain to latest buffer so we never process stale frames
    pw_buffer *pwBuf = nullptr;
    while (pw_buffer *next = pw_stream_dequeue_buffer(slot.pwStream)) {
        if (pwBuf) pw_stream_queue_buffer(slot.pwStream, pwBuf);
        pwBuf = next;
    }
    if (!pwBuf) return;

    auto now = std::chrono::steady_clock::now();
    const bool dockPaused = m_dockPaused.load(std::memory_order_relaxed);

    int fps = m_maxFps.load(std::memory_order_relaxed);
    if (slot.lastProcess != std::chrono::steady_clock::time_point{}) {
        auto minInterval = std::chrono::microseconds(1000000 / std::max(10, fps));
        if ((now - slot.lastProcess) + std::chrono::microseconds(500) < minInterval) {
            pw_stream_queue_buffer(slot.pwStream, pwBuf);
            return;
        }
    }

    spa_buffer *spaBuf = pwBuf->buffer;
    if (spaBuf && spaBuf->n_datas > 0 && spaBuf->datas[0].data && spaBuf->datas[0].chunk) {
        const auto &plane = spaBuf->datas[0];
        const auto &chunk = *plane.chunk;
        const int stride = chunk.stride;

        std::lock_guard<std::mutex> lk(m_mutex);
        if (dockPaused && !m_launcherActive && slot.isOverlay) {
            pw_stream_queue_buffer(slot.pwStream, pwBuf);
            return;
        }
        int fw = slot.frameW;
        int fh = slot.frameH;
        if (fw > 0 && fh > 0 && stride >= fw * 4 && chunk.offset <= plane.maxsize &&
            static_cast<size_t>(fh - 1) * stride + fw * 4 <= plane.maxsize - chunk.offset &&
            chunk.size > 0 && !(chunk.flags & SPA_CHUNK_FLAG_CORRUPTED)) {
            const auto *srcBase = static_cast<const uint8_t *>(plane.data) + chunk.offset;
            slot.lastProcess = now;
            if (!slot.isOverlay) {
                // Desktop wallpaper stream: cache full raw RGBA so static (damage-driven) wallpapers
                // remain available whenever the launcher opens, the dock resizes, or notifications appear.
                // When paused (dock hidden / notify idle), still accept wallpaper updates at <= 2Hz so
                // static wallpaper changes are always picked up while video wallpapers stay near 0% CPU.
                if (dockPaused && !m_launcherActive && slot.valid && !slot.rawRgba.empty() &&
                    (now - slot.lastRawUpdate) < std::chrono::milliseconds(500)) {
                    pw_stream_queue_buffer(slot.pwStream, pwBuf);
                    return;
                }
                size_t rawBytes = static_cast<size_t>(fw) * fh * 4;
                if (rawBytes <= 64u * 1024u * 1024u) {
                    if (slot.rawW != fw || slot.rawH != fh || slot.rawRgba.size() != rawBytes) {
                        slot.rawW = fw;
                        slot.rawH = fh;
                        slot.rawRgba.resize(rawBytes);
                    }
                    for (int y = 0; y < fh; ++y) {
                        const uint8_t *sr = srcBase + static_cast<size_t>(y) * stride;
                        uint8_t *dr = slot.rawRgba.data() + static_cast<size_t>(y) * fw * 4;
                        convertRowToRgba(sr, dr, fw, slot.videoFormat);
                    }
                    slot.valid = true;
                    slot.lastRawUpdate = now;

                    if (!m_clockBgColor.valid || (now - m_lastClockSample) >= std::chrono::milliseconds(120)) {
                        m_lastClockSample = now;
                        sampleClockColorFromRawLocked();
                    }
                    if (m_launcherActive && m_launcherRect.w > 0 && m_launcherRect.h > 0) {
                        recropLauncherDesktopFromRawLocked();
                        compositeLauncherLocked();
                    }
                    if (!dockPaused || m_compW <= 0) {
                        recropDesktopFromRawLocked();
                        compositeBackdropLocked();
                    }
                }
                pw_stream_queue_buffer(slot.pwStream, pwBuf);
                return;
            }

            if (m_captureRect.w > 0 && m_captureRect.h > 0) {
                // A monitor-sized, unscaled frame only needs the rows behind
                // the dock. A popup or geometry change requests a fresh frame,
                // including when a paused game no longer sends damage.
                const auto &geo = slot.windowGeo;
                const auto &rect = m_captureRect;
                size_t rawBytes = static_cast<size_t>(fw) * fh * 4;
                const bool coversDock = geo.w == fw && geo.h == fh &&
                    geo.x <= rect.x && geo.y <= rect.y &&
                    geo.x + fw >= rect.x + rect.w && geo.y + fh >= rect.y + rect.h;
                slot.cropOnly = coversDock && !m_launcherActive && geo.x == m_outputX &&
                    geo.y == m_outputY && fw == m_screenW && fh == m_screenH;
                if (!slot.cropOnly && rawBytes <= 32u * 1024u * 1024u) {
                    if (slot.rawW != fw || slot.rawH != fh || slot.rawRgba.size() != rawBytes) {
                        slot.rawW = fw;
                        slot.rawH = fh;
                        slot.rawRgba.resize(rawBytes);
                    }
                    for (int y = 0; y < fh; ++y) {
                        const uint8_t *sr = srcBase + static_cast<size_t>(y) * stride;
                        uint8_t *dr = slot.rawRgba.data() + static_cast<size_t>(y) * fw * 4;
                        convertRowToRgba(sr, dr, fw, slot.videoFormat);
                    }
                    recropOverlayFromRawLocked(slot);
                    if (!dockPaused) compositeBackdropLocked();
                    if (m_launcherActive) compositeLauncherLocked();
                    pw_stream_queue_buffer(slot.pwStream, pwBuf);
                    return;
                }

                slot.rawRgba.clear();
                slot.rawW = slot.rawH = 0;
                // Direct crop also bounds memory use for frames above 32 MiB.
                const RectI cap = m_captureRect;
                RectI wgeo = slot.windowGeo;
                int srcOffsetX = 0;
                int srcOffsetY = 0;
                if (wgeo.w > 0 && wgeo.h > 0) {
                    if (fw > wgeo.w) srcOffsetX = (fw - wgeo.w) / 2;
                    if (fh > wgeo.h) srcOffsetY = (fh - wgeo.h) / 2;
                }
                const int effW = (wgeo.w > 0) ? std::min(wgeo.w, fw - srcOffsetX) : fw;
                const int effH = (wgeo.h > 0) ? std::min(wgeo.h, fh - srcOffsetY) : fh;

                if (slot.cropW != cap.w || slot.cropH != cap.h) {
                    slot.cropW = cap.w;
                    slot.cropH = cap.h;
                    slot.croppedRgba.assign(static_cast<size_t>(cap.w) * cap.h * 4, 0);
                } else if (!coversDock) {
                    std::memset(slot.croppedRgba.data(), 0, slot.croppedRgba.size());
                }

                int ix0 = std::max(cap.x, wgeo.x);
                int iy0 = std::max(cap.y, wgeo.y);
                int ix1 = std::min(cap.x + cap.w, wgeo.x + effW);
                int iy1 = std::min(cap.y + cap.h, wgeo.y + effH);

                if (ix1 > ix0 && iy1 > iy0) {
                    int copyW = ix1 - ix0;
                    for (int gy = iy0; gy < iy1; ++gy) {
                        int srcY = (gy - wgeo.y) + srcOffsetY;
                        int dstY = gy - cap.y;
                        int srcX = (ix0 - wgeo.x) + srcOffsetX;
                        int dstX = ix0 - cap.x;
                        if (srcY < 0 || srcY >= fh || srcX < 0 || srcX + copyW > fw) continue;
                        const uint8_t *srcRow = srcBase + static_cast<size_t>(srcY) * stride + static_cast<size_t>(srcX) * 4;
                        uint8_t *dstRow = slot.croppedRgba.data() + (static_cast<size_t>(dstY) * cap.w + dstX) * 4;
                        convertRowToRgba(srcRow, dstRow, copyW, slot.videoFormat);
                        if (slot.videoFormat == SPA_VIDEO_FORMAT_BGRA || slot.videoFormat == SPA_VIDEO_FORMAT_RGBA) {
                            for (int x = 0; x < copyW; ++x) {
                                uint8_t *p = dstRow + x * 4;
                                if (p[3] == 0 && (p[0] | p[1] | p[2]) != 0) p[3] = 255;
                            }
                        }
                    }
                    slot.valid = true;
                    if (!dockPaused) compositeBackdropLocked();
                } else {
                    slot.valid = false;
                    if (!dockPaused) compositeBackdropLocked();
                }
            }
        }
    }

    pw_stream_queue_buffer(slot.pwStream, pwBuf);
}

void BackdropCapture::sampleClockColorFromRawLocked() {
    int fw = m_desktopSlot.rawW;
    int fh = m_desktopSlot.rawH;
    if (fw <= 0 || fh <= 0 || m_desktopSlot.rawRgba.empty()) return;

    const RectI cr{m_clockSampleRect.x - m_outputX, m_clockSampleRect.y - m_outputY,
                   m_clockSampleRect.w, m_clockSampleRect.h};
    const int sw = std::max(1, m_screenW);
    const int sh = std::max(1, m_screenH);
    int x0 = std::clamp(static_cast<int>((static_cast<long long>(cr.x) * fw) / sw), 0, fw - 1);
    int y0 = std::clamp(static_cast<int>((static_cast<long long>(cr.y) * fh) / sh), 0, fh - 1);
    int x1 = std::clamp(static_cast<int>((static_cast<long long>(cr.x + cr.w) * fw) / sw), x0 + 1, fw);
    int y1 = std::clamp(static_cast<int>((static_cast<long long>(cr.y + cr.h) * fh) / sh), y0 + 1, fh);

    double sr = 0, sg = 0, sb = 0;
    int cnt = 0;
    const int sx = std::max(1, (x1 - x0) / 8);
    const int sy = std::max(1, (y1 - y0) / 6);
    const uint8_t *raw = m_desktopSlot.rawRgba.data();
    for (int gy = y0; gy < y1; gy += sy) {
        const uint8_t *row = raw + static_cast<size_t>(gy) * fw * 4;
        for (int gx = x0; gx < x1; gx += sx) {
            const uint8_t *p = row + static_cast<size_t>(gx) * 4;
            sr += p[0];
            sg += p[1];
            sb += p[2];
            ++cnt;
        }
    }
    if (cnt > 0) {
        m_clockBgColor.r = static_cast<float>((sr / cnt) / 255.0);
        m_clockBgColor.g = static_cast<float>((sg / cnt) / 255.0);
        m_clockBgColor.b = static_cast<float>((sb / cnt) / 255.0);
        m_clockBgColor.valid = true;
    }
}

void BackdropCapture::recropDesktopFromRawLocked() {
    int fw = m_desktopSlot.rawW;
    int fh = m_desktopSlot.rawH;
    const RectI cap{m_captureRect.x - m_outputX, m_captureRect.y - m_outputY,
                    m_captureRect.w, m_captureRect.h};
    if (fw <= 0 || fh <= 0 || cap.w <= 0 || cap.h <= 0 || m_desktopSlot.rawRgba.empty()) {
        return;
    }

    size_t bytes = static_cast<size_t>(cap.w) * cap.h * 4;
    if (m_desktopSlot.cropW != cap.w || m_desktopSlot.cropH != cap.h || m_desktopSlot.croppedRgba.size() != bytes) {
        m_desktopSlot.cropW = cap.w;
        m_desktopSlot.cropH = cap.h;
        m_desktopSlot.croppedRgba.assign(bytes, 0);
    }

    const int sw = (m_screenW > 0) ? m_screenW : fw;
    const int sh = (m_screenH > 0) ? m_screenH : fh;
    const uint8_t *raw = m_desktopSlot.rawRgba.data();

    if (fw == sw && fh == sh) {
        int ix0 = std::max(0, cap.x);
        int iy0 = std::max(0, cap.y);
        int ix1 = std::min(fw, cap.x + cap.w);
        int iy1 = std::min(fh, cap.y + cap.h);
        if (ix0 > cap.x || iy0 > cap.y || ix1 < cap.x + cap.w || iy1 < cap.y + cap.h) {
            std::memset(m_desktopSlot.croppedRgba.data(), 0, bytes);
        }
        if (ix1 > ix0 && iy1 > iy0) {
            size_t rowBytes = static_cast<size_t>(ix1 - ix0) * 4;
            for (int gy = iy0; gy < iy1; ++gy) {
                const uint8_t *sr = raw + (static_cast<size_t>(gy) * fw + ix0) * 4;
                uint8_t *dr = m_desktopSlot.croppedRgba.data() +
                              (static_cast<size_t>(gy - cap.y) * cap.w + (ix0 - cap.x)) * 4;
                std::memcpy(dr, sr, rowBytes);
            }
        }
    } else {
        for (int dy = 0; dy < cap.h; ++dy) {
            int gy = cap.y + dy;
            int sy = std::clamp(static_cast<int>((static_cast<long long>(gy) * fh) / sh), 0, fh - 1);
            const uint8_t *sr = raw + static_cast<size_t>(sy) * fw * 4;
            uint8_t *dr = m_desktopSlot.croppedRgba.data() + static_cast<size_t>(dy) * cap.w * 4;
            for (int dx = 0; dx < cap.w; ++dx) {
                int gx = cap.x + dx;
                int sx = std::clamp(static_cast<int>((static_cast<long long>(gx) * fw) / sw), 0, fw - 1);
                std::memcpy(dr + static_cast<size_t>(dx) * 4, sr + static_cast<size_t>(sx) * 4, 4);
            }
        }
    }
    m_desktopSlot.valid = true;
}

void BackdropCapture::recropLauncherDesktopFromRawLocked() {
    int fw = m_desktopSlot.rawW;
    int fh = m_desktopSlot.rawH;
    const RectI lr{m_launcherRect.x - m_outputX, m_launcherRect.y - m_outputY,
                   m_launcherRect.w, m_launcherRect.h};
    if (fw <= 0 || fh <= 0 || lr.w <= 0 || lr.h <= 0 || m_desktopSlot.rawRgba.empty()) {
        return;
    }

    size_t lbytes = static_cast<size_t>(lr.w) * lr.h * 4;
    if (m_launcherDeskW != lr.w || m_launcherDeskH != lr.h || m_launcherDesktopRgba.size() != lbytes) {
        m_launcherDeskW = lr.w;
        m_launcherDeskH = lr.h;
        m_launcherDesktopRgba.assign(lbytes, 0);
    }

    const int sw = (m_screenW > 0) ? m_screenW : fw;
    const int sh = (m_screenH > 0) ? m_screenH : fh;
    const uint8_t *raw = m_desktopSlot.rawRgba.data();

    if (fw == sw && fh == sh) {
        int lx0 = std::max(0, lr.x);
        int ly0 = std::max(0, lr.y);
        int lx1 = std::min(fw, lr.x + lr.w);
        int ly1 = std::min(fh, lr.y + lr.h);
        if (lx0 > lr.x || ly0 > lr.y || lx1 < lr.x + lr.w || ly1 < lr.y + lr.h) {
            std::memset(m_launcherDesktopRgba.data(), 0, lbytes);
        }
        if (lx1 > lx0 && ly1 > ly0) {
            size_t rowBytes = static_cast<size_t>(lx1 - lx0) * 4;
            for (int gy = ly0; gy < ly1; ++gy) {
                const uint8_t *sr = raw + (static_cast<size_t>(gy) * fw + lx0) * 4;
                uint8_t *dr = m_launcherDesktopRgba.data() +
                              (static_cast<size_t>(gy - lr.y) * lr.w + (lx0 - lr.x)) * 4;
                std::memcpy(dr, sr, rowBytes);
            }
        }
    } else {
        for (int dy = 0; dy < lr.h; ++dy) {
            int gy = lr.y + dy;
            int sy = std::clamp(static_cast<int>((static_cast<long long>(gy) * fh) / sh), 0, fh - 1);
            const uint8_t *sr = raw + static_cast<size_t>(sy) * fw * 4;
            uint8_t *dr = m_launcherDesktopRgba.data() + static_cast<size_t>(dy) * lr.w * 4;
            for (int dx = 0; dx < lr.w; ++dx) {
                int gx = lr.x + dx;
                int sx = std::clamp(static_cast<int>((static_cast<long long>(gx) * fw) / sw), 0, fw - 1);
                std::memcpy(dr + static_cast<size_t>(dx) * 4, sr + static_cast<size_t>(sx) * 4, 4);
            }
        }
    }
}

void BackdropCapture::recropOverlayFromRawLocked(StreamSlot &slot) {
    int fw = slot.rawW, fh = slot.rawH;
    const RectI cap = m_captureRect;
    const RectI wgeo = slot.windowGeo;
    if (fw <= 0 || fh <= 0 || cap.w <= 0 || cap.h <= 0 || slot.rawRgba.empty()) {
        slot.valid = false;
        return;
    }

    const int effW = (wgeo.w > 0) ? wgeo.w : fw;
    const int effH = (wgeo.h > 0) ? wgeo.h : fh;
    const bool useCenterCropX = (fw >= effW && (fw - effW) <= 160);
    const bool useCenterCropY = (fh >= effH && (fh - effH) <= 160);
    const int srcOffX = useCenterCropX ? (fw - effW) / 2 : 0;
    const int srcOffY = useCenterCropY ? (fh - effH) / 2 : 0;

    if (slot.cropW != cap.w || slot.cropH != cap.h) {
        slot.cropW = cap.w;
        slot.cropH = cap.h;
        slot.croppedRgba.assign(static_cast<size_t>(cap.w) * cap.h * 4, 0);
    } else {
        std::memset(slot.croppedRgba.data(), 0, slot.croppedRgba.size());
    }

    int ix0 = std::max(cap.x, wgeo.x);
    int iy0 = std::max(cap.y, wgeo.y);
    int ix1 = std::min(cap.x + cap.w, wgeo.x + effW);
    int iy1 = std::min(cap.y + cap.h, wgeo.y + effH);

    if (ix1 > ix0 && iy1 > iy0) {
        for (int gy = iy0; gy < iy1; ++gy) {
            int sy = useCenterCropY ? ((gy - wgeo.y) + srcOffY)
                                    : static_cast<int>((static_cast<long long>(gy - wgeo.y) * fh) / std::max(1, effH));
            if (sy < 0 || sy >= fh) continue;
            int dy = gy - cap.y;
            const uint8_t *srcRow = slot.rawRgba.data() + static_cast<size_t>(sy) * fw * 4;
            uint8_t *dstRow = slot.croppedRgba.data() + static_cast<size_t>(dy) * cap.w * 4;

            if (useCenterCropX) {
                int sx0 = (ix0 - wgeo.x) + srcOffX;
                int dx0 = ix0 - cap.x;
                int copyW = std::min(ix1 - ix0, fw - sx0);
                if (sx0 >= 0 && copyW > 0) {
                    const uint8_t *sr = srcRow + static_cast<size_t>(sx0) * 4;
                    uint8_t *dr = dstRow + static_cast<size_t>(dx0) * 4;
                    for (int x = 0; x < copyW; ++x) {
                        uint8_t r = sr[x * 4 + 0], g = sr[x * 4 + 1], b = sr[x * 4 + 2], a = sr[x * 4 + 3];
                        // Treat uninitialized alpha==0 on non-black interior pixels (XWayland/Electron/OpenGL) as opaque
                        if (a == 0 && (r | g | b) != 0) a = 255;
                        dr[x * 4 + 0] = r; dr[x * 4 + 1] = g; dr[x * 4 + 2] = b; dr[x * 4 + 3] = a;
                    }
                }
            } else {
                for (int gx = ix0; gx < ix1; ++gx) {
                    int sx = static_cast<int>((static_cast<long long>(gx - wgeo.x) * fw) / std::max(1, effW));
                    if (sx < 0 || sx >= fw) continue;
                    int dx = gx - cap.x;
                    const uint8_t *sp = srcRow + static_cast<size_t>(sx) * 4;
                    uint8_t *dp = dstRow + static_cast<size_t>(dx) * 4;
                    uint8_t r = sp[0], g = sp[1], b = sp[2], a = sp[3];
                    if (a == 0 && (r | g | b) != 0) a = 255;
                    dp[0] = r; dp[1] = g; dp[2] = b; dp[3] = a;
                }
            }
        }
        slot.valid = true;
    } else {
        slot.valid = false;
    }
}

void BackdropCapture::compositeLauncherLocked() {
    if (!m_launcherActive || m_launcherRect.w <= 0 || m_launcherRect.h <= 0) return;
    const RectI lr = m_launcherRect;
    size_t lbytes = static_cast<size_t>(lr.w) * lr.h * 4;
    if (m_launcherW != lr.w || m_launcherH != lr.h || m_launcherRgba.size() != lbytes) {
        m_launcherW = lr.w;
        m_launcherH = lr.h;
        m_launcherRgba.assign(lbytes, 0);
    }

    if (m_launcherDeskW == lr.w && m_launcherDeskH == lr.h && m_launcherDesktopRgba.size() == lbytes) {
        std::memcpy(m_launcherRgba.data(), m_launcherDesktopRgba.data(), lbytes);
    } else {
        std::memset(m_launcherRgba.data(), 0, lbytes);
    }

    // Composite ALL overlapping windows in bottom-to-top Z-order so launcher never x-rays through apps
    for (int slotIdx : m_overlayZOrder) {
        if (slotIdx < 0 || slotIdx >= kMaxOverlays) continue;
        const auto &slot = m_overlaySlots[slotIdx];
        if (slot.rawRgba.empty() || slot.rawW <= 0 || slot.rawH <= 0) continue;

        int fw = slot.rawW;
        int fh = slot.rawH;
        const RectI wgeo = slot.windowGeo;
        int effW = (wgeo.w > 0) ? wgeo.w : fw;
        int effH = (wgeo.h > 0) ? wgeo.h : fh;
        bool useCenterCropX = (fw >= effW && (fw - effW) <= 160);
        bool useCenterCropY = (fh >= effH && (fh - effH) <= 160);
        int srcOffX = useCenterCropX ? (fw - effW) / 2 : 0;
        int srcOffY = useCenterCropY ? (fh - effH) / 2 : 0;

        int ix0 = std::max(lr.x, wgeo.x);
        int iy0 = std::max(lr.y, wgeo.y);
        int ix1 = std::min(lr.x + lr.w, wgeo.x + effW);
        int iy1 = std::min(lr.y + lr.h, wgeo.y + effH);
        for (int gy = iy0; gy < iy1; ++gy) {
            int sy = useCenterCropY ? ((gy - wgeo.y) + srcOffY)
                                    : static_cast<int>((static_cast<long long>(gy - wgeo.y) * fh) / std::max(1, effH));
            int dy = gy - lr.y;
            if (sy < 0 || sy >= fh) continue;
            for (int gx = ix0; gx < ix1; ++gx) {
                int sx = useCenterCropX ? ((gx - wgeo.x) + srcOffX)
                                        : static_cast<int>((static_cast<long long>(gx - wgeo.x) * fw) / std::max(1, effW));
                int dx = gx - lr.x;
                if (sx < 0 || sx >= fw) continue;
                const uint8_t *sp = slot.rawRgba.data() + (static_cast<size_t>(sy) * fw + sx) * 4;
                uint8_t *dp = m_launcherRgba.data() + (static_cast<size_t>(dy) * lr.w + dx) * 4;
                uint8_t a = sp[3];
                if (a == 0 && (sp[0] | sp[1] | sp[2]) != 0) a = 255;
                if (a == 255) {
                    dp[0] = sp[0]; dp[1] = sp[1]; dp[2] = sp[2]; dp[3] = 255;
                } else if (a > 0) {
                    uint32_t inv = 255u - a;
                    dp[0] = static_cast<uint8_t>((sp[0] * a + dp[0] * inv) / 255u);
                    dp[1] = static_cast<uint8_t>((sp[1] * a + dp[1] * inv) / 255u);
                    dp[2] = static_cast<uint8_t>((sp[2] * a + dp[2] * inv) / 255u);
                    dp[3] = 255;
                }
            }
        }
    }

    m_launcherGen.fetch_add(1, std::memory_order_release);
    signalNotify();
}

void BackdropCapture::compositeBackdropLocked() {
    int w = m_captureRect.w;
    int h = m_captureRect.h;
    if (w <= 0 || h <= 0) return;

    size_t bytes = static_cast<size_t>(w) * h * 4;
    m_nextFrame.resize(bytes);
    if (m_desktopSlot.valid && m_desktopSlot.cropW == w && m_desktopSlot.cropH == h) {
        std::memcpy(m_nextFrame.data(), m_desktopSlot.croppedRgba.data(), bytes);
    } else {
        std::memset(m_nextFrame.data(), 0, bytes);
    }

    for (int slotIdx : m_overlayZOrder) {
        if (slotIdx < 0 || slotIdx >= kMaxOverlays) continue;
        const auto &slot = m_overlaySlots[slotIdx];
        if (!slot.valid || slot.cropW != w || slot.cropH != h) continue;
        const uint8_t *ov = slot.croppedRgba.data();
        uint8_t *dst = m_nextFrame.data();
        size_t pxCount = static_cast<size_t>(w) * h;
        for (size_t i = 0; i < pxCount; ++i) {
            uint8_t a = ov[i * 4 + 3];
            if (a == 255) {
                dst[i * 4 + 0] = ov[i * 4 + 0];
                dst[i * 4 + 1] = ov[i * 4 + 1];
                dst[i * 4 + 2] = ov[i * 4 + 2];
                dst[i * 4 + 3] = 255;
            } else if (a > 0) {
                uint32_t inv = 255u - a;
                dst[i * 4 + 0] = static_cast<uint8_t>((ov[i * 4 + 0] * a + dst[i * 4 + 0] * inv) / 255u);
                dst[i * 4 + 1] = static_cast<uint8_t>((ov[i * 4 + 1] * a + dst[i * 4 + 1] * inv) / 255u);
                dst[i * 4 + 2] = static_cast<uint8_t>((ov[i * 4 + 2] * a + dst[i * 4 + 2] * inv) / 255u);
                dst[i * 4 + 3] = 255;
            }
        }
    }

    // A sparse sample misses small changes such as a caret or progress
    // indicator. Compare the visible crop and publish by swapping buffers.
    if (m_compW == w && m_compH == h && m_nextFrame == m_compositedRgba) return;
    m_compW = w;
    m_compH = h;
    m_compositedRgba.swap(m_nextFrame);
    m_generation.fetch_add(1, std::memory_order_release);
    signalNotify();
}

void BackdropCapture::signalNotify() {
    if (m_notifyFd >= 0) {
        uint64_t one = 1;
        ssize_t r = write(m_notifyFd, &one, sizeof(one));
        (void)r;
    }
}

void BackdropCapture::consumeNotify() {
    if (m_notifyFd >= 0) {
        uint64_t val = 0;
        ssize_t r = read(m_notifyFd, &val, sizeof(val));
        (void)r;
    }
}

bool BackdropCapture::copyLatestFrame(std::vector<uint8_t> &outRgba, int &outW, int &outH, uint64_t &inOutGeneration) {
    uint64_t gen = m_generation.load(std::memory_order_acquire);
    if (gen == 0 || gen == inOutGeneration) return false;

    std::lock_guard<std::mutex> lk(m_mutex);
    if (m_compW <= 0 || m_compH <= 0 || m_compositedRgba.empty()) return false;
    outRgba = m_compositedRgba;
    outW = m_compW;
    outH = m_compH;
    inOutGeneration = m_generation.load(std::memory_order_relaxed);
    return true;
}

bool BackdropCapture::copyLauncherFrame(std::vector<uint8_t> &outRgba, int &outW, int &outH, uint64_t &inOutGeneration) {
    uint64_t gen = m_launcherGen.load(std::memory_order_acquire);
    if (gen == 0 || gen == inOutGeneration) return false;

    std::lock_guard<std::mutex> lk(m_mutex);
    if (!m_launcherActive || m_launcherW <= 0 || m_launcherH <= 0 || m_launcherRgba.empty()) return false;
    outRgba = m_launcherRgba;
    outW = m_launcherW;
    outH = m_launcherH;
    inOutGeneration = m_launcherGen.load(std::memory_order_relaxed);
    return true;
}

} // namespace liquiddock
