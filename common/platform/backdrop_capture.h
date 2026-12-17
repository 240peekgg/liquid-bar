#pragma once

#include "zkde-screencast-unstable-v1-client-protocol.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

struct pw_thread_loop;
struct pw_stream;

namespace liquiddock {

struct RectI {
    int x = 0;
    int y = 0;
    int w = 0;
    int h = 0;
};

struct WindowStreamTarget {
    std::string uuid;
    RectI geo; // global screen geometry of the window
};

struct SampledColor {
    float r = 0.5f;
    float g = 0.5f;
    float b = 0.5f;
    bool valid = false;
};

class BackdropCapture {
public:
    BackdropCapture();
    ~BackdropCapture();

    bool init(zkde_screencast_unstable_v1 *screencast, int screenW, int screenH, int maxFps = 24,
              const std::string &outputName = {}, int outputX = 0, int outputY = 0);
    void setMonitor(const std::string &outputName, int outputX, int outputY, int screenW, int screenH);
    void shutdown();

    void setMaxFps(int fps);
    void setDockPaused(bool paused);
    void setCaptureRect(const RectI &screenRect);
    RectI globalRect(RectI local) const {
        return {local.x + m_outputX, local.y + m_outputY, local.w, local.h};
    }
    void setLauncherCaptureRect(const RectI &screenRect, bool active);
    void setClockSampleRect(const RectI &screenRect);
    void setOverlayWindows(const std::vector<WindowStreamTarget> &targets);

    int notifyFd() const { return m_notifyFd; }
    void consumeNotify();

    bool copyLatestFrame(std::vector<uint8_t> &outRgba, int &outW, int &outH, uint64_t &inOutGeneration);
    bool copyLauncherFrame(std::vector<uint8_t> &outRgba, int &outW, int &outH, uint64_t &inOutGeneration);
    SampledColor getClockBackdropColor() const;

    bool hasFrames() const { return m_generation.load(std::memory_order_acquire) > 0; }
    bool hasDesktopStream() const;
    void ensureDesktopStream();
    void retryFailedOverlays();
    const std::string &desktopUuid() const { return m_desktopUuid; }

private:
    struct StreamSlot {
        BackdropCapture *owner = nullptr;
        bool isOverlay = false;
        std::string uuid;
        RectI windowGeo{};
        zkde_screencast_stream_unstable_v1 *wlStream = nullptr;
        pw_stream *pwStream = nullptr;
        uint32_t nodeId = 0;
        uint32_t videoFormat = 0;
        int frameW = 0;
        int frameH = 0;
        std::vector<uint8_t> croppedRgba;
        int cropW = 0;
        int cropH = 0;
        // Moving windows retain a full frame for recropping between damage events.
        std::vector<uint8_t> rawRgba;
        int rawW = 0;
        int rawH = 0;
        bool valid = false;
        bool cropOnly = false;
        std::atomic<bool> needsReconnect{false};
        std::chrono::steady_clock::time_point lastProcess{};
        std::chrono::steady_clock::time_point lastRawUpdate{};
    };

    std::string findDesktopWindowUuid();
    void startStream(StreamSlot &slot, const std::string &uuid, const RectI &winGeo);
    void stopStream(StreamSlot &slot);
    void attachPipeWireStream(StreamSlot &slot, uint32_t nodeId);
    void onStreamProcess(StreamSlot &slot);
    void onStreamParamChanged(StreamSlot &slot, uint32_t id, const void *param);
    void recropDesktopFromRawLocked();
    void recropLauncherDesktopFromRawLocked();
    void sampleClockColorFromRawLocked();
    void recropOverlayFromRawLocked(StreamSlot &slot);
    void compositeBackdropLocked();
    void compositeLauncherLocked();
    void signalNotify();

    zkde_screencast_unstable_v1 *m_screencast = nullptr;
    pw_thread_loop *m_pwLoop = nullptr;
    bool m_pwInited = false;
    int m_notifyFd = -1;

    int m_outputX = 0;
    int m_outputY = 0;
    int m_screenW = 2560;
    int m_screenH = 1440;
    std::string m_outputName;
    std::atomic<int> m_maxFps{24};
    std::atomic<bool> m_dockPaused{false};
    std::chrono::steady_clock::time_point m_desktopStartTime{};
    int m_probeSeq = 0;
    std::string m_desktopUuid;

    mutable std::mutex m_mutex;
    RectI m_captureRect{0, 0, 800, 140};
    RectI m_clockSampleRect{980, 260, 600, 160};
    SampledColor m_clockBgColor{};
    std::chrono::steady_clock::time_point m_lastClockSample{};

    static constexpr int kMaxOverlays = 4;
    StreamSlot m_desktopSlot;
    StreamSlot m_overlaySlots[kMaxOverlays];
    std::vector<int> m_overlayZOrder; // indices into m_overlaySlots, bottom-to-top Z-order

    std::vector<uint8_t> m_compositedRgba;
    int m_compW = 0;
    int m_compH = 0;
    std::vector<uint8_t> m_nextFrame;
    std::atomic<uint64_t> m_generation{0};

    // Optional backdrop crop for AppLauncher (only active while launcher is open)
    RectI m_launcherRect{};
    bool m_launcherActive = false;
    std::vector<uint8_t> m_launcherDesktopRgba;
    int m_launcherDeskW = 0;
    int m_launcherDeskH = 0;
    std::vector<uint8_t> m_launcherRgba;
    int m_launcherW = 0;
    int m_launcherH = 0;
    std::atomic<uint64_t> m_launcherGen{0};
};

} // namespace liquiddock
