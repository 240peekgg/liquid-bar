#pragma once

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace liquiddock {

// Mirrors org_kde_plasma_window_management_state bitfield from plasma-window-management.xml
namespace WinState {
inline constexpr uint32_t Active           = 1u << 0;  // 1
inline constexpr uint32_t Minimized        = 1u << 1;  // 2
inline constexpr uint32_t Maximized        = 1u << 2;  // 4
inline constexpr uint32_t Fullscreen       = 1u << 3;  // 8
inline constexpr uint32_t KeepAbove        = 1u << 4;  // 16
inline constexpr uint32_t KeepBelow        = 1u << 5;  // 32
inline constexpr uint32_t OnAllDesktops    = 1u << 6;  // 64
inline constexpr uint32_t DemandsAttention = 1u << 7;  // 128
inline constexpr uint32_t Closeable        = 1u << 8;  // 256
inline constexpr uint32_t Minimizable      = 1u << 9;  // 512
inline constexpr uint32_t Maximizable      = 1u << 10; // 1024
inline constexpr uint32_t Fullscreenable   = 1u << 11; // 2048
inline constexpr uint32_t SkipTaskbar      = 1u << 12; // 4096
inline constexpr uint32_t Shaded           = 1u << 14; // 16384
inline constexpr uint32_t SkipSwitcher     = 1u << 18; // 262144
} // namespace WinState

struct WindowLogicInfo {
    std::string uuid;
    std::string appId;
    std::string resourceName;
    std::string title;
    uint32_t state = 0;
    int x = 0;
    int y = 0;
    int w = 0;
    int h = 0;
    bool ready = true;
    bool hasParent = false;
};

inline std::string logicToLower(std::string s) {
    for (char &c : s) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return s;
}

inline std::string logicStripDesktop(const std::string &s) {
    if (s.size() > 8 && s.substr(s.size() - 8) == ".desktop") {
        return s.substr(0, s.size() - 8);
    }
    return s;
}

inline bool logicIdsMatch(const std::string &a, const std::string &b) {
    if (a.empty() || b.empty()) return false;
    std::string ra = logicToLower(a);
    std::string rb = logicToLower(b);
    if (ra == rb) return true;
    std::string la = logicToLower(logicStripDesktop(a));
    std::string lb = logicToLower(logicStripDesktop(b));
    if (la == lb || ra == lb || la == rb) return true;
    auto tail = [](const std::string &s) {
        size_t d = s.rfind('.');
        return d == std::string::npos ? s : s.substr(d + 1);
    };
    std::string ta = tail(ra);
    std::string tb = tail(rb);
    if (ta != "desktop" && ta == tb) return true;
    return tail(la) == tail(lb);
}

// Single source of truth for shell/dock/overlay windows that must never appear in
// the dock, never trigger fullscreen/maximized hiding, and never be captured as app overlays.
inline bool isIgnoredDockWindow(const WindowLogicInfo &w) {
    if (w.state & WinState::SkipTaskbar) return true;

    auto matchesShell = [](const std::string &id) -> bool {
        if (id.empty()) return false;
        return logicIdsMatch(id, "liquid-dock") ||
               logicIdsMatch(id, "liquid-dock-peek") ||
               logicIdsMatch(id, "dock") ||
               logicIdsMatch(id, "liquid-dock-settings") ||
               logicIdsMatch(id, "liquid-clock") ||
               logicIdsMatch(id, "desktop") ||
               logicIdsMatch(id, "liquid-clock-settings") ||
               logicIdsMatch(id, "liquid-launcher") ||
               logicIdsMatch(id, "liquid-preview") ||
               logicIdsMatch(id, "liquid-notify") ||
               logicIdsMatch(id, "notification") ||
               logicIdsMatch(id, "org.kde.plasmashell") ||
               logicIdsMatch(id, "plasmashell");
    };

    if (matchesShell(w.appId)) return true;
    if (matchesShell(w.resourceName)) return true;
    return false;
}

// Accurately distinguishes true fullscreen & borderless-fullscreen games from normal
// maximized windows (which also fill 0,0,screenW,screenH when exclusive_zone == 0!).
inline bool isWindowFullscreen(const WindowLogicInfo &w, int screenW, int screenH) {
    if (!w.ready) return false;
    if (w.state & WinState::Minimized) return false;
    if (isIgnoredDockWindow(w)) return false;

    // 1. Explicit compositor fullscreen state (always authoritative, even if Maximized is also set)
    if (w.state & WinState::Fullscreen) {
        return true;
    }

    // 2. Normal maximized windows are NEVER fullscreen!
    if (w.state & WinState::Maximized) {
        return false;
    }

    // 3. Borderless fullscreen games/videos (Wine/Proton/SDL/XWayland) that cover the full
    //    monitor without setting the Wayland fullscreen bit and without being maximized.
    if (screenW > 0 && screenH > 0 &&
        w.w >= screenW - 2 && w.h >= screenH - 2 &&
        w.x <= 2 && w.y <= 2) {
        return true;
    }

    return false;
}

inline bool needsWindowBackdrop(bool showingDesktop, bool dockHidden, bool peeking, bool popupOpen) {
    return !showingDesktop && (!dockHidden || peeking || popupOpen);
}

inline bool canCaptureBackdrop(const WindowLogicInfo &w, const std::string &foregroundFullscreen) {
    if (!w.ready || (w.state & WinState::Minimized) || isIgnoredDockWindow(w)) return false;
    return foregroundFullscreen.empty() || w.uuid == foregroundFullscreen;
}

struct ScreenOcclusionState {
    bool fullscreenActive = false;
    bool maximizedActive = false;
    std::string fullscreenUuid;
};

// Computes whether a fullscreen or maximized window currently occludes the dock.
// Rules:
// - When showingDesktop (Meta+D) is active, NEVER report fullscreen or maximized occlusion.
// - Fullscreen only hides the dock when the fullscreen window is actually in the foreground:
//   * If an active visible window exists and is NOT fullscreen (e.g. Alt-Tab to a floating
//     chat window over a fullscreen game), fullscreenActive is FALSE so the dock stays usable.
//   * If no window has the Active bit (focus on dock/desktop/transition), check the topmost
//     visible eligible window in stacking order.
// - Maximized dodge is active whenever any visible non-minimized eligible window is maximized.
inline ScreenOcclusionState computeScreenOcclusion(
    const std::vector<WindowLogicInfo> &windows,
    const std::vector<std::string> &stackingOrder,
    bool showingDesktop,
    int screenW,
    int screenH) {
    ScreenOcclusionState out{};
    if (showingDesktop) {
        return out;
    }

    std::unordered_map<std::string, const WindowLogicInfo *> byUuid;
    byUuid.reserve(windows.size());

    const WindowLogicInfo *activeVisible = nullptr;
    for (const auto &w : windows) {
        if (!w.ready) continue;
        if (w.state & WinState::Minimized) continue;
        if (isIgnoredDockWindow(w)) continue;

        byUuid[w.uuid] = &w;

        if (w.state & WinState::Maximized) {
            out.maximizedActive = true;
        }
        if (w.state & WinState::Active) {
            // Prefer non-parent (top-level) or fullscreen active window if multiple report active transiently
            if (!activeVisible || isWindowFullscreen(w, screenW, screenH)) {
                activeVisible = &w;
            }
        }
    }

    if (activeVisible) {
        if (isWindowFullscreen(*activeVisible, screenW, screenH)) {
            out.fullscreenActive = true;
            out.fullscreenUuid = activeVisible->uuid;
        }
    } else {
        // No active window reported (e.g., focus on layer-shell overlay / peek shield):
        // check topmost visible window in stacking order
        const WindowLogicInfo *topmostVisible = nullptr;
        for (auto it = stackingOrder.rbegin(); it != stackingOrder.rend(); ++it) {
            auto found = byUuid.find(*it);
            if (found != byUuid.end()) {
                topmostVisible = found->second;
                break;
            }
        }
        if (topmostVisible) {
            if (isWindowFullscreen(*topmostVisible, screenW, screenH)) {
                out.fullscreenActive = true;
                out.fullscreenUuid = topmostVisible->uuid;
            }
        } else {
            // Fallback if stackingOrder hasn't arrived yet
            for (const auto &[uuid, wp] : byUuid) {
                if (isWindowFullscreen(*wp, screenW, screenH)) {
                    out.fullscreenActive = true;
                    out.fullscreenUuid = wp->uuid;
                    break;
                }
            }
        }
    }

    return out;
}

// Sort an app's window UUIDs in deterministic top-to-bottom order (topmost / most recently used first).
// Top-level windows (!hasParent) are prioritized over transient child dialogs.
inline std::vector<std::string> sortAppWindowsTopFirst(
    const std::vector<std::string> &uuids,
    const std::unordered_map<std::string, WindowLogicInfo> &windowsByUuid,
    const std::vector<std::string> &stackingOrder) {
    std::unordered_map<std::string, int> zRank;
    zRank.reserve(stackingOrder.size());
    for (size_t i = 0; i < stackingOrder.size(); ++i) {
        zRank[stackingOrder[i]] = static_cast<int>(i);
    }

    std::vector<std::string> sorted;
    sorted.reserve(uuids.size());
    for (const auto &u : uuids) {
        if (windowsByUuid.count(u)) {
            sorted.push_back(u);
        }
    }

    std::stable_sort(sorted.begin(), sorted.end(), [&](const std::string &a, const std::string &b) {
        const auto &wa = windowsByUuid.at(a);
        const auto &wb = windowsByUuid.at(b);
        // Active non-minimized window first
        bool aAct = (wa.state & WinState::Active) && !(wa.state & WinState::Minimized);
        bool bAct = (wb.state & WinState::Active) && !(wb.state & WinState::Minimized);
        if (aAct != bAct) return aAct > bAct;

        // Top-level windows ahead of child/transient dialogs
        if (wa.hasParent != wb.hasParent) return !wa.hasParent;

        // Non-minimized ahead of minimized
        bool aMin = (wa.state & WinState::Minimized) != 0;
        bool bMin = (wb.state & WinState::Minimized) != 0;
        if (aMin != bMin) return !aMin;

        // Higher stacking rank (closer to top of Z-order) first
        auto ra = zRank.find(a);
        auto rb = zRank.find(b);
        int za = (ra != zRank.end()) ? ra->second : -1;
        int zb = (rb != zRank.end()) ? rb->second : -1;
        if (za != zb) return za > zb;
        return a < b;
    });

    return sorted;
}

enum class DockClickActionType {
    None,
    LaunchApp,
    ExitShowDesktopAndActivate,
    UnminimizeAndActivate,
    Activate,
    Minimize
};

struct DockClickDecision {
    DockClickActionType type = DockClickActionType::None;
    std::string targetUuid;
};

// Deterministic, race-free left-click behavior for any dock item.
// When fullscreenPeekUuid is non-empty, that fullscreen window is treated as logically active
// even though the peek overlay shield temporarily holds Wayland focus to unlock the pointer.
inline DockClickDecision decideDockClickAction(
    const std::vector<std::string> &itemUuids,
    const std::unordered_map<std::string, WindowLogicInfo> &windowsByUuid,
    const std::vector<std::string> &stackingOrder,
    bool showingDesktop,
    const std::string &fullscreenPeekUuid = {}) {
    auto ordered = sortAppWindowsTopFirst(itemUuids, windowsByUuid, stackingOrder);
    if (ordered.empty()) {
        return {DockClickActionType::LaunchApp, {}};
    }

    // During Meta+D (Show Desktop), clicking ANY running app ALWAYS exits Show Desktop
    // and activates/unminimizes its topmost window — NEVER minimizes it!
    if (showingDesktop) {
        return {DockClickActionType::ExitShowDesktopAndActivate, ordered.front()};
    }

    // Check if the app has an active, non-minimized window (or is the peeked fullscreen app)
    for (const auto &u : ordered) {
        const auto &w = windowsByUuid.at(u);
        bool logicallyActive = ((w.state & WinState::Active) || (!fullscreenPeekUuid.empty() && u == fullscreenPeekUuid));
        if (logicallyActive && !(w.state & WinState::Minimized)) {
            if (w.hasParent && !(w.state & WinState::Minimizable)) {
                // Active window is a non-minimizable modal/child dialog: minimize top-level parent if available
                for (const auto &pu : ordered) {
                    const auto &pw = windowsByUuid.at(pu);
                    if (!pw.hasParent && !(pw.state & WinState::Minimized)) {
                        return {DockClickActionType::Minimize, pu};
                    }
                }
            }
            return {DockClickActionType::Minimize, u};
        }
    }

    // Otherwise, check if any window is visible (non-minimized) -> raise & activate topmost visible
    for (const auto &u : ordered) {
        const auto &w = windowsByUuid.at(u);
        if (!(w.state & WinState::Minimized)) {
            return {DockClickActionType::Activate, u};
        }
    }

    // All windows of this app are minimized -> unminimize & activate topmost (most recently used)
    return {DockClickActionType::UnminimizeAndActivate, ordered.front()};
}

// Cycles deterministically through an app's windows (e.g., mouse wheel over multi-window dock icon).
// Sorts stably by UUID so repeated scroll ticks walk all open windows without bouncing between top 2!
inline std::string pickNextCycledWindowUuid(
    const std::vector<std::string> &itemUuids,
    const std::unordered_map<std::string, WindowLogicInfo> &windowsByUuid,
    int direction) {
    std::vector<std::string> stable;
    stable.reserve(itemUuids.size());
    for (const auto &u : itemUuids) {
        if (windowsByUuid.count(u)) stable.push_back(u);
    }
    if (stable.empty()) return {};
    if (stable.size() == 1) return stable.front();

    std::sort(stable.begin(), stable.end());

    int curIdx = -1;
    for (size_t i = 0; i < stable.size(); ++i) {
        const auto &w = windowsByUuid.at(stable[i]);
        if ((w.state & WinState::Active) && !(w.state & WinState::Minimized)) {
            curIdx = static_cast<int>(i);
            break;
        }
    }
    if (curIdx < 0) {
        return stable.front();
    }
    int n = static_cast<int>(stable.size());
    int step = (direction >= 0) ? 1 : -1;
    int nextIdx = (curIdx + step + n) % n;
    return stable[nextIdx];
}

struct DragSlotInfo {
    bool pinned = false;
    bool isLauncher = false;
    bool removing = false;
    float restCenter = 0.0f;
};

// Computes the target slot index for a dragged dock icon within its own group
// (pinned apps stay after the launcher and before the separator; unpinned apps stay after the separator).
inline int computeDragReorderTargetIdx(
    const std::vector<DragSlotInfo> &slots,
    int draggedIdx,
    float dragPrimary) {
    int n = static_cast<int>(slots.size());
    if (draggedIdx < 0 || draggedIdx >= n) return draggedIdx;
    const auto &dragged = slots[draggedIdx];
    if (dragged.isLauncher || dragged.removing) return draggedIdx;

    // Collect valid sibling indices in the same group (pinned vs unpinned)
    int groupStart = -1;
    int groupEnd = -1;
    for (int i = 0; i < n; ++i) {
        if (slots[i].isLauncher || slots[i].removing) continue;
        if (slots[i].pinned != dragged.pinned) continue;
        if (groupStart < 0) groupStart = i;
        groupEnd = i;
    }
    if (groupStart < 0 || groupStart == groupEnd) return draggedIdx;

    int target = draggedIdx;
    while (target > groupStart) {
        int prev = target - 1;
        while (prev >= groupStart && (slots[prev].isLauncher || slots[prev].removing || slots[prev].pinned != dragged.pinned)) {
            --prev;
        }
        if (prev < groupStart) break;
        if (dragPrimary < slots[prev].restCenter) {
            target = prev;
        } else {
            break;
        }
    }
    while (target < groupEnd) {
        int next = target + 1;
        while (next <= groupEnd && (slots[next].isLauncher || slots[next].removing || slots[next].pinned != dragged.pinned)) {
            ++next;
        }
        if (next > groupEnd) break;
        if (dragPrimary > slots[next].restCenter) {
            target = next;
        } else {
            break;
        }
    }
    return target;
}

} // namespace liquiddock
