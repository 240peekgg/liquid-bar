#pragma once

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <string>
#include <vector>

struct wl_output;

namespace liquiddock {

struct MonitorInfo {
    wl_output *output = nullptr;
    uint32_t wlName = 0;
    std::string name;        // e.g. "DP-2", "HDMI-A-1" (wl_output v4)
    std::string description; // human-readable monitor model/description
    int x = 0;
    int y = 0;
    int width = 0;
    int height = 0;
    int refreshHz = 60;
    int scale = 1;
    bool modeReceived = false;
    bool done = false;

    int logicalWidth() const { return (scale > 1 && width > 0) ? (width / scale) : width; }
    int logicalHeight() const { return (scale > 1 && height > 0) ? (height / scale) : height; }
};

inline bool iequalsAscii(const std::string &a, const std::string &b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(a[i])) !=
            std::tolower(static_cast<unsigned char>(b[i]))) {
            return false;
        }
    }
    return true;
}

// Deterministic multi-monitor selector:
// - If selector matches a monitor name (case-insensitive, e.g. "DP-2") -> pick it.
// - If selector is a valid 0-based numeric index (e.g. "1") -> pick monitors[idx].
// - Otherwise (empty or unmatched) -> prefer origin (0,0), then highest refresh rate, then largest area.
inline int selectMonitorIndex(const std::vector<MonitorInfo> &monitors, const std::string &selector) {
    if (monitors.empty()) return -1;

    if (!selector.empty()) {
        for (size_t i = 0; i < monitors.size(); ++i) {
            if (!monitors[i].name.empty() && iequalsAscii(monitors[i].name, selector)) {
                return static_cast<int>(i);
            }
        }
        bool allDigits = true;
        for (char c : selector) {
            if (!std::isdigit(static_cast<unsigned char>(c))) {
                allDigits = false;
                break;
            }
        }
        if (allDigits) {
            size_t idx = static_cast<size_t>(std::strtoul(selector.c_str(), nullptr, 10));
            if (idx < monitors.size()) return static_cast<int>(idx);
        }
    }

    int best = 0;
    auto score = [](const MonitorInfo &m) -> long long {
        long long s = 0;
        if (m.x == 0 && m.y == 0) s += 1000000000000LL;
        s += static_cast<long long>(std::max(1, m.refreshHz)) * 100000000LL;
        s += static_cast<long long>(std::max(0, m.width)) * static_cast<long long>(std::max(0, m.height));
        return s;
    };
    long long bestScore = score(monitors[0]);
    for (size_t i = 1; i < monitors.size(); ++i) {
        long long sc = score(monitors[i]);
        if (sc > bestScore) {
            bestScore = sc;
            best = static_cast<int>(i);
        }
    }
    return best;
}

} // namespace liquiddock
