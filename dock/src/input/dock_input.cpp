#include "core/dock_app.h"
#include "render/dock_cairo_helpers.h"

#include <linux/input-event-codes.h>
#include <sys/mman.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <csignal>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <queue>
#include <sstream>
#include <unordered_set>

namespace liquiddock {

namespace {

void killProcessTree(uint32_t rootPid) {
    if (rootPid <= 1) return;
    pid_t selfPid = getpid();
    if (static_cast<pid_t>(rootPid) == selfPid) return;

    auto isProtected = [&](pid_t pid) -> bool {
        if (pid <= 1 || pid == selfPid) return true;
        std::ifstream f("/proc/" + std::to_string(pid) + "/comm");
        std::string comm;
        if (std::getline(f, comm)) {
            if (comm == "liquid-dock" || comm == "liquid-clock" || comm == "liquid-notify" ||
                comm == "kwin_wayland" || comm == "plasmashell" ||
                comm == "systemd" || comm == "init") {
                return true;
            }
        }
        return false;
    };

    if (isProtected(static_cast<pid_t>(rootPid))) return;

    // 1. Build parent -> children map from /proc
    std::unordered_map<pid_t, std::vector<pid_t>> children;
    std::error_code ec;
    for (const auto &entry : std::filesystem::directory_iterator("/proc", ec)) {
        std::string name = entry.path().filename().string();
        if (name.empty() || !std::isdigit(static_cast<unsigned char>(name[0]))) continue;
        pid_t pid = 0;
        try { pid = static_cast<pid_t>(std::stoi(name)); } catch (...) { continue; }
        std::ifstream statf(entry.path() / "stat");
        std::string line;
        if (!std::getline(statf, line)) continue;
        size_t rparen = line.rfind(')');
        if (rparen == std::string::npos || rparen + 2 >= line.size()) continue;
        std::istringstream iss(line.substr(rparen + 2));
        char state = 0;
        pid_t ppid = 0;
        if (iss >> state >> ppid) {
            children[ppid].push_back(pid);
        }
    }

    // 2. BFS from rootPid to collect entire descendant process tree
    std::vector<pid_t> victims;
    std::unordered_set<pid_t> seen;
    std::queue<pid_t> q;
    q.push(static_cast<pid_t>(rootPid));
    seen.insert(static_cast<pid_t>(rootPid));
    while (!q.empty()) {
        pid_t cur = q.front();
        q.pop();
        victims.push_back(cur);
        if (auto it = children.find(cur); it != children.end()) {
            for (pid_t ch : it->second) {
                if (seen.insert(ch).second) q.push(ch);
            }
        }
    }

    // 3. If app runs in an isolated user app-*.scope cgroup (e.g. Flatpak/systemd-run), include its scope procs
    {
        std::ifstream cgf("/proc/" + std::to_string(rootPid) + "/cgroup");
        std::string line;
        while (std::getline(cgf, line)) {
            size_t pos = line.rfind(':');
            if (pos == std::string::npos) continue;
            std::string rel = line.substr(pos + 1);
            size_t slash = rel.rfind('/');
            std::string unit = (slash != std::string::npos) ? rel.substr(slash + 1) : rel;
            if (unit.rfind("app-", 0) == 0 && unit.size() > 6 &&
                unit.substr(unit.size() - 6) == ".scope" &&
                unit.find("liquid-dock") == std::string::npos &&
                unit.find("liquid-clock") == std::string::npos &&
                unit.find("plasma-") == std::string::npos) {
                std::ifstream pf("/sys/fs/cgroup" + rel + "/cgroup.procs");
                pid_t p = 0;
                while (pf >> p) {
                    if (seen.insert(p).second) victims.push_back(p);
                }
            }
        }
    }

    std::cerr << "[liquid-dock] Killing process tree for root PID " << rootPid
              << " (" << victims.size() << " procs)\n";
    for (auto it = victims.rbegin(); it != victims.rend(); ++it) {
        if (!isProtected(*it)) {
            ::kill(*it, SIGKILL);
        }
    }
}

} // namespace

void DockApp::onKeyboardKeymap(uint32_t format, int fd, uint32_t size) {
    if (format != WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1 || fd < 0) {
        if (fd >= 0) close(fd);
        return;
    }
    char *map = static_cast<char *>(mmap(nullptr, size, PROT_READ, MAP_PRIVATE, fd, 0));
    close(fd);
    if (map == MAP_FAILED) return;

    if (!m_xkbCtx) m_xkbCtx = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
    if (m_xkbState) { xkb_state_unref(m_xkbState); m_xkbState = nullptr; }
    if (m_xkbKeymap) { xkb_keymap_unref(m_xkbKeymap); m_xkbKeymap = nullptr; }

    m_xkbKeymap = xkb_keymap_new_from_string(m_xkbCtx, map, XKB_KEYMAP_FORMAT_TEXT_V1, XKB_KEYMAP_COMPILE_NO_FLAGS);
    munmap(map, size);
    if (m_xkbKeymap) {
        m_xkbState = xkb_state_new(m_xkbKeymap);
    }
}

void DockApp::onKeyboardModifiers(uint32_t depressed, uint32_t latched, uint32_t locked, uint32_t group) {
    if (m_xkbState) {
        xkb_state_update_mask(m_xkbState, depressed, latched, locked, 0, 0, group);
    }
}

void DockApp::onKeyboardEnter(wl_surface *) {}

void DockApp::onKeyboardLeave(wl_surface *surface) {
    if (surface == m_surface && m_menuOpen) {
        closeContextMenu();
        wakeRender();
    }
    if (m_launcher.isOpen() && surface == m_launcher.surface()) {
        m_launcher.requestClose();
    }
}

void DockApp::onKeyboardKey(uint32_t key, uint32_t state) {
    if (state != WL_KEYBOARD_KEY_STATE_PRESSED || !m_xkbState) return;
    xkb_keycode_t kc = key + 8;
    xkb_keysym_t sym = xkb_state_key_get_one_sym(m_xkbState, kc);
    if (m_menuOpen && sym == XKB_KEY_Escape) {
        closeContextMenu();
        wakeRender();
        return;
    }
    if (m_launcher.isOpen()) {
        bool ctrlHeld = xkb_state_mod_name_is_active(m_xkbState, XKB_MOD_NAME_CTRL, XKB_STATE_MODS_EFFECTIVE) > 0;
        char utf8[32] = {};
        xkb_state_key_get_utf8(m_xkbState, kc, utf8, sizeof(utf8));
        m_launcher.onKey(sym, utf8, ctrlHeld);
        return;
    }
    if (m_fullscreenPeek && sym == XKB_KEY_Escape) {
        exitFullscreenPeek(true);
        return;
    }
}

void DockApp::onPointerAxis(uint32_t axis, double value) {
    if (axis != WL_POINTER_AXIS_VERTICAL_SCROLL) return;
    if (m_launcher.isOpen() && m_pointerSurface == m_launcher.surface()) {
        m_launcher.onPointerAxis(value);
        return;
    }
    if (m_preview.isOpen() && m_pointerSurface == m_preview.surface()) {
        m_preview.onPointerAxis(value);
        return;
    }
    if (m_pointerSurface == m_surface && m_hoveredIdx >= 0 &&
        m_hoveredIdx < static_cast<int>(m_items.size()) &&
        m_items[m_hoveredIdx].windowUuids.size() >= 2) {
        auto now = std::chrono::steady_clock::now();
        if (std::chrono::duration_cast<std::chrono::milliseconds>(now - m_lastScrollCycleTime).count() < 140) {
            return;
        }
        m_lastScrollCycleTime = now;
        std::unordered_map<std::string, WindowLogicInfo> winMap;
        winMap.reserve(m_windows.size());
        for (const auto &[uuid, wp] : m_windows) {
            if (wp) winMap[uuid] = wp->toLogicInfo();
        }
        std::string nextUuid = pickNextCycledWindowUuid(
            m_items[m_hoveredIdx].windowUuids, winMap, (value > 0.0) ? 1 : -1);
        if (!nextUuid.empty()) {
            activateWindowByUuid(nextUuid);
        }
    }
}


void DockApp::initCursor() {
    if (!m_shm || !m_compositor) return;
    int size = 24;
    if (const char *envSz = std::getenv("XCURSOR_SIZE")) {
        int parsed = std::atoi(envSz);
        if (parsed >= 16 && parsed <= 64) size = parsed;
    }
    const char *theme = std::getenv("XCURSOR_THEME");
    m_cursorTheme = wl_cursor_theme_load((theme && theme[0] != '\0') ? theme : nullptr, size, m_shm);
    if (!m_cursorTheme) {
        m_cursorTheme = wl_cursor_theme_load(nullptr, size, m_shm);
    }
    if (!m_cursorTheme) return;

    m_defaultCursor = wl_cursor_theme_get_cursor(m_cursorTheme, "left_ptr");
    if (!m_defaultCursor) m_defaultCursor = wl_cursor_theme_get_cursor(m_cursorTheme, "default");
    if (!m_defaultCursor) m_defaultCursor = wl_cursor_theme_get_cursor(m_cursorTheme, "arrow");
    if (!m_defaultCursor || m_defaultCursor->image_count == 0) return;

    wl_cursor_image *img = m_defaultCursor->images[0];
    wl_buffer *buf = wl_cursor_image_get_buffer(img);
    if (!buf) return;

    m_cursorSurface = wl_compositor_create_surface(m_compositor);
    wl_surface_attach(m_cursorSurface, buf, 0, 0);
    wl_surface_damage_buffer(m_cursorSurface, 0, 0, static_cast<int32_t>(img->width), static_cast<int32_t>(img->height));
    wl_surface_commit(m_cursorSurface);
}

void DockApp::applyDefaultCursor(uint32_t serial) {
    if (!m_pointer || !m_defaultCursor || !m_cursorSurface || m_defaultCursor->image_count == 0) return;
    wl_cursor_image *img = m_defaultCursor->images[0];
    wl_pointer_set_cursor(m_pointer, serial, m_cursorSurface,
                          static_cast<int32_t>(img->hotspot_x), static_cast<int32_t>(img->hotspot_y));
}


void DockApp::onPointerEnter(uint32_t serial, wl_surface *surface, double x, double y) {
    m_pointerSurface = surface;
    if (surface == m_peekShieldSurface || surface == m_surface ||
        (m_launcher.isOpen() && surface == m_launcher.surface()) ||
        (m_preview.isOpen() && surface == m_preview.surface())) {
        applyDefaultCursor(serial);
    }
    if (surface == m_peekShieldSurface) {
        return;
    }
    if (m_preview.isOpen() && surface == m_preview.surface()) {
        m_pointerInsidePreview = true;
        disarmPreviewCloseTimer();
        disarmHideGraceTimer();
        m_preview.onPointerMotion(x, y);
        return;
    }
    if (m_launcher.isOpen() && surface == m_launcher.surface()) {
        m_launcher.onPointerMotion(x, y);
        return;
    }
    if (m_dockSettings.isOpen() && surface == m_dockSettings.surface()) {
        m_dockSettings.onPointerMotion(x, y);
        return;
    }
    if (surface == m_surface) {
        disarmHideGraceTimer();
        m_pointerInsideDock = true;
        m_mouseX = x;
        m_mouseY = y;
        wakeRender();
    }
}

void DockApp::onPointerLeave(wl_surface *surface) {
    if (m_preview.isOpen() && surface == m_preview.surface()) {
        m_pointerInsidePreview = false;
        m_preview.onPointerLeave();
        armPreviewCloseTimer(220);
    }
    if (m_launcher.isOpen() && surface == m_launcher.surface()) {
        m_launcher.onPointerLeave();
    }
    if (m_dockSettings.isOpen() && surface == m_dockSettings.surface()) {
        m_dockSettings.onPointerLeave();
    }
    if (surface == m_surface) {
        if (m_dragging) {
            finishDrag();
        }
        m_pointerInsideDock = false;
        m_hoveredIdx = -1;
        m_pressedId.clear();
        m_menuHover = -1;
        disarmPreviewOpenTimer();
        if (m_preview.isOpen() && !m_preview.isClosing() && !m_pointerInsidePreview) {
            armPreviewCloseTimer(260);
        }

        const bool menuInteractive = m_menuOpen && !m_menuClosing;
        const bool autoDodge = m_config.auto_hide || (m_maximizedActive && m_config.dodge_maximized);
        if (autoDodge && !m_fullscreenPeek && !(m_fullscreenActive && m_config.hide_on_fullscreen) &&
            !menuInteractive && !m_launcher.isOpen() && !m_preview.isOpen() && m_visibility > 0.1f) {
            // Brief 150ms grace delay so grazing the dock edge never yanks it away
            armHideGraceTimer();
        }
        wakeRender();
    }
    if (m_pointerSurface == surface) {
        m_pointerSurface = nullptr;
    }
}

void DockApp::onPointerMotion(double x, double y) {
    if (m_preview.isOpen() && m_pointerSurface == m_preview.surface()) {
        m_preview.onPointerMotion(x, y);
        return;
    }
    if (m_launcher.isOpen() && m_pointerSurface == m_launcher.surface()) {
        m_launcher.onPointerMotion(x, y);
        return;
    }
    if (m_dockSettings.isOpen() && m_pointerSurface == m_dockSettings.surface()) {
        m_dockSettings.onPointerMotion(x, y);
        return;
    }
    if (m_pointerSurface == m_surface) {
        m_mouseX = x;
        m_mouseY = y;
        if (m_dragging) {
            float curPrimary = isHorizontal() ? float(x) : float(y);
            m_dragPrimaryPos = curPrimary - m_dragPointerOffset;
        } else if (!m_pressedId.empty() && !m_menuOpen) {
            double dp = isHorizontal() ? std::abs(x - m_pressStartX) : std::abs(y - m_pressStartY);
            if (dp >= 10.0) {
                int idx = findItemIndexById(m_pressedId);
                if (idx >= 0 && idx < static_cast<int>(m_items.size()) &&
                    !m_items[idx].isLauncher && !m_items[idx].removing) {
                    startDrag(idx);
                }
            }
        }
        if (m_menuOpen && !m_menuClosing) {
            int hit = -1;
            if (x >= m_menuX && x <= m_menuX + m_menuW && y >= m_menuY && y <= m_menuY + m_menuH) {
                double curY = m_menuY + kMenuPadY;
                for (size_t i = 0; i < m_menuItems.size(); ++i) {
                    if (m_menuItems[i].separatorBefore) curY += kMenuSepH;
                    if (y >= curY && y < curY + kMenuRowH) {
                        hit = static_cast<int>(i);
                        break;
                    }
                    curY += kMenuRowH;
                }
            }
            m_menuHover = hit;
        }
        m_uiDirty = true;
        m_needsRedraw = true;
        requestFrame();
    }
}

void DockApp::onPointerButton(uint32_t serial, uint32_t button, uint32_t state) {
    if (m_peekShieldSurface && m_pointerSurface == m_peekShieldSurface) {
        if (state == WL_POINTER_BUTTON_STATE_PRESSED) {
            if (m_menuOpen && !m_menuClosing) {
                closeContextMenu();
                wakeRender();
            } else {
                // Clicking anywhere on the fullscreen app outside the dock returns straight to the app!
                exitFullscreenPeek(true);
            }
        }
        return;
    }
    if (m_preview.isOpen() && m_pointerSurface == m_preview.surface()) {
        m_preview.onPointerButton(button, state);
        if (!m_preview.isOpen()) m_pointerSurface = nullptr;
        return;
    }
    if (m_launcher.isOpen() && m_pointerSurface == m_launcher.surface()) {
        m_launcher.onPointerButton(button, state);
        if (!m_launcher.isOpen()) m_pointerSurface = nullptr;
        return;
    }
    if (m_dockSettings.isOpen() && m_pointerSurface == m_dockSettings.surface()) {
        m_dockSettings.onPointerButton(button, state, serial, m_seat);
        if (!m_dockSettings.isOpen()) m_pointerSurface = nullptr;
        return;
    }
    if (m_pointerSurface != m_surface) {
        if (state == WL_POINTER_BUTTON_STATE_RELEASED) {
            if (m_dragging) finishDrag();
            m_pressedId.clear();
        }
        return;
    }

    // Handle left-button release (finishes drag-to-reorder OR fires tactile click)
    if (state == WL_POINTER_BUTTON_STATE_RELEASED) {
        if (button == BTN_LEFT && m_dragging) {
            m_pressedId.clear();
            finishDrag();
            return;
        }
        if (button == BTN_LEFT && !m_pressedId.empty()) {
            std::string releasedId = std::move(m_pressedId);
            m_pressedId.clear();
            if (!m_menuOpen && m_hoveredIdx >= 0 && m_hoveredIdx < static_cast<int>(m_items.size()) &&
                m_items[m_hoveredIdx].id == releasedId && !m_items[m_hoveredIdx].removing) {
                handleDockClick(m_hoveredIdx, BTN_LEFT);
            }
            wakeRender();
        }
        return;
    }

    if (state != WL_POINTER_BUTTON_STATE_PRESSED) return;

    if (m_menuOpen && !m_menuClosing) {
        if (button == BTN_LEFT &&
            m_mouseX >= m_menuX && m_mouseX <= m_menuX + m_menuW &&
            m_mouseY >= m_menuY && m_mouseY <= m_menuY + m_menuH) {
            handleContextMenuClick(m_mouseX, m_mouseY);
        } else {
            closeContextMenu();
        }
        wakeRender();
        return;
    }

    if (m_hoveredIdx >= 0 && m_hoveredIdx < static_cast<int>(m_items.size()) && !m_items[m_hoveredIdx].removing) {
        if (button == BTN_LEFT) {
            // Tactile press compression; drag starts if moved >= 10px, click fires on release
            m_pressedId = m_items[m_hoveredIdx].id;
            m_pressStartX = m_mouseX;
            m_pressStartY = m_mouseY;
        } else {
            handleDockClick(m_hoveredIdx, button);
        }
    } else if (button == BTN_RIGHT) {
        openContextMenu(-1, m_mouseX, m_mouseY);
    }
    wakeRender();
}

void DockApp::startDrag(int itemIdx) {
    if (itemIdx < 0 || itemIdx >= static_cast<int>(m_items.size())) return;
    auto &item = m_items[itemIdx];
    if (item.isLauncher || item.removing) return;

    disarmPreviewOpenTimer();
    if (m_preview.isOpen()) m_preview.requestClose();

    const bool horiz = isHorizontal();
    float cursorPrimary = horiz ? float(m_mouseX) : float(m_mouseY);
    float itemPrimary = horiz ? item.cx : item.cy;

    m_dragging = true;
    m_dragOrderChanged = false;
    m_draggedId = item.id;
    m_lastDraggedId = item.id;
    m_pressedId.clear(); // release press squash smoothly into lifted state!
    m_dragPointerOffset = std::clamp(cursorPrimary - itemPrimary, -m_config.icon_size * 0.5f, m_config.icon_size * 0.5f);
    m_dragPrimaryPos = cursorPrimary - m_dragPointerOffset;
    m_dragPrevPrimary = m_dragPrimaryPos;
    m_dragVel = 0.0f;
    m_dragLiftSpring.vel += 2.2f;
    item.offsetSpring.snap(0.0f);
    wakeRender();
}

void DockApp::updateDragReorder(float dt) {
    if (!m_dragging || m_draggedId.empty()) return;
    int dragIdx = findItemIndexById(m_draggedId);
    if (dragIdx < 0 || dragIdx >= static_cast<int>(m_items.size()) || m_items[dragIdx].removing) {
        finishDrag();
        return;
    }

    const bool horiz = isHorizontal();
    const bool draggedPinned = m_items[dragIdx].pinned;

    // Soft elastic clamp to the dragged item's own group bounds (pinned vs unpinned)
    float minBound = 1e9f, maxBound = -1e9f;
    for (const auto &it : m_items) {
        if (it.isLauncher || it.removing || it.pinned != draggedPinned) continue;
        float rc = horiz ? it.restCx : it.restCy;
        minBound = std::min(minBound, rc);
        maxBound = std::max(maxBound, rc);
    }
    if (minBound <= maxBound) {
        float raw = (horiz ? float(m_mouseX) : float(m_mouseY)) - m_dragPointerOffset;
        if (raw < minBound) {
            raw = minBound - (minBound - raw) * 0.25f;
        } else if (raw > maxBound) {
            raw = maxBound + (raw - maxBound) * 0.25f;
        }
        m_dragPrimaryPos = raw;
    }

    float instVel = (dt > 0.0005f) ? ((m_dragPrimaryPos - m_dragPrevPrimary) / dt) : 0.0f;
    float velAlpha = 1.0f - std::exp(-22.0f * dt);
    m_dragVel += (std::clamp(instVel, -3200.0f, 3200.0f) - m_dragVel) * velAlpha;
    m_dragPrevPrimary = m_dragPrimaryPos;

    std::vector<DragSlotInfo> slots;
    slots.reserve(m_items.size());
    for (const auto &it : m_items) {
        slots.push_back({it.pinned, it.isLauncher, it.removing, horiz ? it.restCx : it.restCy});
    }

    int targetIdx = computeDragReorderTargetIdx(slots, dragIdx, m_dragPrimaryPos);
    if (targetIdx == dragIdx) return;

    // Record each item's current pure slot center (without spring offset) so neighbors glide seamlessly!
    std::unordered_map<std::string, float> prevSlot;
    prevSlot.reserve(m_items.size());
    for (const auto &it : m_items) {
        float cur = horiz ? it.cx : it.cy;
        prevSlot[it.id] = cur - it.offsetSpring.val;
    }

    if (targetIdx < dragIdx) {
        std::rotate(m_items.begin() + targetIdx, m_items.begin() + dragIdx, m_items.begin() + dragIdx + 1);
    } else {
        std::rotate(m_items.begin() + dragIdx, m_items.begin() + dragIdx + 1, m_items.begin() + targetIdx + 1);
    }

    // Keep m_config.pinned_apps in exact sync with pinned order
    if (draggedPinned) {
        std::vector<std::string> newPinned;
        for (const auto &it : m_items) {
            if (it.pinned && !it.isLauncher && !it.removing) {
                newPinned.push_back(it.id);
            }
        }
        m_config.pinned_apps = std::move(newPinned);
    }
    m_dragOrderChanged = true;

    // Recompute new slot centers, then inject exact delta into each shifted neighbor's offsetSpring!
    computeLayout();
    for (auto &it : m_items) {
        if (it.id == m_draggedId) continue;
        auto pit = prevSlot.find(it.id);
        if (pit == prevSlot.end()) continue;
        float newSlot = (horiz ? it.cx : it.cy) - it.offsetSpring.val;
        float delta = pit->second - newSlot;
        if (std::abs(delta) > 1.0f) {
            it.offsetSpring.val += delta;
            it.scaleSpring.vel += 1.35f; // subtle elastic jelly nudge as neighbor glides across!
        }
    }
}

void DockApp::finishDrag() {
    if (!m_dragging) return;
    int dragIdx = findItemIndexById(m_draggedId);
    bool wasPinned = false;
    if (dragIdx >= 0 && dragIdx < static_cast<int>(m_items.size())) {
        auto &item = m_items[dragIdx];
        wasPinned = item.pinned;
        const bool horiz = isHorizontal();
        // Temporarily end drag so computeLayout gives the exact resting slot for the dropped icon
        m_dragging = false;
        computeLayout();
        float slotPrimary = (horiz ? item.cx : item.cy) - item.offsetSpring.val;
        item.offsetSpring.val = m_dragPrimaryPos - slotPrimary;
        item.offsetSpring.vel = std::clamp(m_dragVel * 0.35f, -1800.0f, 1800.0f);
    } else {
        m_dragging = false;
    }

    if (m_dragOrderChanged && wasPinned) {
        m_ignoreConfigUntil = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
        saveConfig(m_config);
    }

    m_dragOrderChanged = false;
    m_draggedId.clear();
    m_dragVel = 0.0f;
    updateMinimizedGeometries();
    wakeRender();
}

void DockApp::handleDockClick(int itemIdx, uint32_t button) {
    if (itemIdx < 0 || itemIdx >= static_cast<int>(m_items.size())) return;
    if (m_items[itemIdx].removing) return;

    const std::string itemId = m_items[itemIdx].id;
    disarmPreviewOpenTimer();
    if (m_preview.isOpen()) {
        if (m_items[itemIdx].isLauncher) m_preview.closeImmediate();
        else m_preview.requestClose();
    }
    if (m_items[itemIdx].isLauncher) {
        if (button == BTN_LEFT) {
            m_catalog.rescanIfChanged();
            int edgeMargin = launcherEdgeMargin();
            m_launcher.toggle(
                m_display, m_compositor, m_layerShell, &m_catalog, &m_backdrop, &m_config,
                m_screenW, m_screenH, edgeMargin, m_screenRefreshHz,
                [this](const std::string &id) {
                    return std::any_of(m_config.pinned_apps.begin(), m_config.pinned_apps.end(),
                                       [&](const std::string &p) { return logicIdsMatch(p, id); });
                },
                [this](const std::string &id) {
                    auto it = std::find_if(m_config.pinned_apps.begin(), m_config.pinned_apps.end(),
                                           [&](const std::string &p) { return logicIdsMatch(p, id); });
                    if (it != m_config.pinned_apps.end()) m_config.pinned_apps.erase(it);
                    else m_config.pinned_apps.push_back(id);
                    m_ignoreConfigUntil = std::chrono::steady_clock::now() + std::chrono::milliseconds(400);
                    saveConfig(m_config);
                    rebuildItems();
                    reconfigureLayerSurface();
                    wakeRender();
                },
                [this]() {
                    updateBackdropOverlayWindow();
                    if (m_fullscreenPeek) {
                        updatePeekShieldInputRegion();
                        syncPeekShieldKeyboard();
                    }
                    wakeRender();
                });
            updateBackdropOverlayWindow();
            if (m_fullscreenPeek) {
                updatePeekShieldInputRegion();
                syncPeekShieldKeyboard();
            }
        } else if (button == BTN_RIGHT) {
            openContextMenu(-1, m_items[itemIdx].cx, m_items[itemIdx].cy);
        }
        return;
    }

    if (m_launcher.isOpen()) {
        m_launcher.requestClose();
    }

    if (button == BTN_RIGHT) {
        openContextMenu(itemIdx, m_items[itemIdx].cx, m_items[itemIdx].cy);
        return;
    }

    if (button == BTN_MIDDLE) {
        m_catalog.rescanIfChanged();
        m_catalog.launchById(itemId);
        m_items[itemIdx].bouncePhase = 1.0f;
        if (m_fullscreenPeek) exitFullscreenPeek(false);
        return;
    }

    if (button == BTN_LEFT) {
        std::unordered_map<std::string, WindowLogicInfo> winMap;
        winMap.reserve(m_windows.size());
        for (const auto &[uuid, wp] : m_windows) {
            if (wp) winMap[uuid] = wp->toLogicInfo();
        }

        DockClickDecision dec = decideDockClickAction(
            m_items[itemIdx].windowUuids, winMap, m_stackingOrder, m_showingDesktop,
            m_fullscreenPeek ? m_peekFullscreenUuid : std::string{});

        if (dec.type == DockClickActionType::LaunchApp) {
            m_catalog.rescanIfChanged();
            m_catalog.launchById(itemId);
            m_items[itemIdx].bouncePhase = 1.0f;
            if (m_fullscreenPeek) exitFullscreenPeek(false);
            return;
        }

        auto it = m_windows.find(dec.targetUuid);
        if (it == m_windows.end() || !it->second || !it->second->handle) return;

        // Exit fullscreen peek BEFORE sending window state change so KWin activates/minimizes cleanly
        if (m_fullscreenPeek) {
            exitFullscreenPeek(false);
        }

        switch (dec.type) {
            case DockClickActionType::ExitShowDesktopAndActivate:
                if (m_winMgmt) {
                    org_kde_plasma_window_management_show_desktop(
                        m_winMgmt, ORG_KDE_PLASMA_WINDOW_MANAGEMENT_SHOW_DESKTOP_DISABLED);
                }
                org_kde_plasma_window_set_state(
                    it->second->handle,
                    ORG_KDE_PLASMA_WINDOW_MANAGEMENT_STATE_ACTIVE | ORG_KDE_PLASMA_WINDOW_MANAGEMENT_STATE_MINIMIZED,
                    ORG_KDE_PLASMA_WINDOW_MANAGEMENT_STATE_ACTIVE);
                break;

            case DockClickActionType::UnminimizeAndActivate:
            case DockClickActionType::Activate:
                org_kde_plasma_window_set_state(
                    it->second->handle,
                    ORG_KDE_PLASMA_WINDOW_MANAGEMENT_STATE_ACTIVE | ORG_KDE_PLASMA_WINDOW_MANAGEMENT_STATE_MINIMIZED,
                    ORG_KDE_PLASMA_WINDOW_MANAGEMENT_STATE_ACTIVE);
                break;

            case DockClickActionType::Minimize:
                org_kde_plasma_window_set_state(
                    it->second->handle,
                    ORG_KDE_PLASMA_WINDOW_MANAGEMENT_STATE_MINIMIZED,
                    ORG_KDE_PLASMA_WINDOW_MANAGEMENT_STATE_MINIMIZED);
                break;

            default:
                break;
        }
        if (m_display) wl_display_flush(m_display);
    }
}

void DockApp::openContextMenu(int itemIdx, double x, double y) {
    disarmPreviewOpenTimer();
    if (m_preview.isOpen()) m_preview.requestClose();
    m_menuItems.clear();
    m_menuTargetId.clear();

    if (itemIdx >= 0 && itemIdx < static_cast<int>(m_items.size()) && !m_items[itemIdx].removing) {
        const auto &item = m_items[itemIdx];
        m_menuTargetId = item.id;
        m_menuItems.push_back({"Новое окно", 0, false});

        if (!item.windowUuids.empty()) {
            const char *toggleLbl = (m_showingDesktop || item.minimizedOnly)
                ? "Развернуть"
                : (item.active ? "Свернуть" : "Показать");
            m_menuItems.push_back({toggleLbl, 5, false});
        }

        m_menuItems.push_back({item.pinned ? "Открепить от дока" : "Закрепить в доке", 1, false});

        if (!item.windowUuids.empty()) {
            std::string closeLbl = (item.windowUuids.size() > 1)
                ? ("Закрыть окна (" + std::to_string(item.windowUuids.size()) + ")")
                : "Закрыть окно";
            m_menuItems.push_back({closeLbl, 2, true});
            m_menuItems.push_back({"Убить дерево", 4, false});
        }
    }
    m_menuItems.push_back({"Настройки дока…", 3, !m_menuItems.empty()});

    m_menuW = 196.0;
    double h = kMenuPadY * 2.0;
    for (const auto &mi : m_menuItems) {
        if (mi.separatorBefore) h += kMenuSepH;
        h += kMenuRowH;
    }
    m_menuH = h;

    switch (m_config.position) {
        case DockPosition::Bottom:
            m_menuX = std::clamp(x - m_menuW * 0.5, 6.0, std::max(6.0, m_surfaceW - m_menuW - 6.0));
            m_menuY = std::clamp(double(m_restPillY) - m_menuH - 10.0, 6.0, std::max(6.0, m_surfaceH - m_menuH - 6.0));
            break;
        case DockPosition::Top:
            m_menuX = std::clamp(x - m_menuW * 0.5, 6.0, std::max(6.0, m_surfaceW - m_menuW - 6.0));
            m_menuY = std::clamp(double(m_restPillY + m_restPillH) + 10.0, 6.0, std::max(6.0, m_surfaceH - m_menuH - 6.0));
            break;
        case DockPosition::Left:
            m_menuX = std::clamp(double(m_restPillX + m_restPillW) + 10.0, 6.0, std::max(6.0, m_surfaceW - m_menuW - 6.0));
            m_menuY = std::clamp(y - m_menuH * 0.5, 6.0, std::max(6.0, m_surfaceH - m_menuH - 6.0));
            break;
        case DockPosition::Right:
            m_menuX = std::clamp(double(m_restPillX) - m_menuW - 10.0, 6.0, std::max(6.0, m_surfaceW - m_menuW - 6.0));
            m_menuY = std::clamp(y - m_menuH * 0.5, 6.0, std::max(6.0, m_surfaceH - m_menuH - 6.0));
            break;
    }

    m_menuHover = -1;
    m_menuHoverYSpring.snap(-1.0f);
    m_menuHoverAlpha = 0.0f;
    m_menuSpring.snap(0.0f);
    m_menuSpring.vel = 1.8f; // crisp elastic pop-in impulse
    m_menuAlpha = 0.0f;
    m_menuOpen = true;
    m_menuClosing = false;
    disarmHideGraceTimer();

    if (m_layerSurface) {
        zwlr_layer_surface_v1_set_keyboard_interactivity(
            m_layerSurface, ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_ON_DEMAND);
    }
    updateInputRegion();
    if (m_surface) wl_surface_commit(m_surface);
    if (m_fullscreenPeek) {
        updatePeekShieldInputRegion();
        syncPeekShieldKeyboard();
    }
}

void DockApp::closeContextMenu() {
    if (!m_menuOpen || m_menuClosing) return;
    m_menuClosing = true;
    m_menuHover = -1;
    if (m_layerSurface) {
        zwlr_layer_surface_v1_set_keyboard_interactivity(
            m_layerSurface, ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_NONE);
    }
    updateInputRegion();
    if (m_surface) wl_surface_commit(m_surface);
    if (m_fullscreenPeek) {
        updatePeekShieldInputRegion();
        syncPeekShieldKeyboard();
    }
}

void DockApp::handleContextMenuClick(double, double y) {
    int idx = -1;
    double curY = m_menuY + kMenuPadY;
    for (size_t i = 0; i < m_menuItems.size(); ++i) {
        if (m_menuItems[i].separatorBefore) curY += kMenuSepH;
        if (y >= curY && y < curY + kMenuRowH) {
            idx = static_cast<int>(i);
            break;
        }
        curY += kMenuRowH;
    }
    if (idx < 0 || idx >= static_cast<int>(m_menuItems.size())) {
        closeContextMenu();
        return;
    }
    int action = m_menuItems[idx].action;
    std::string targetId = m_menuTargetId;
    closeContextMenu();

    int target = findItemIndexById(targetId);

    if (action == 0 && target >= 0) {
        m_catalog.rescanIfChanged();
        m_catalog.launchById(m_items[target].id);
        m_items[target].bouncePhase = 1.0f;
        if (m_fullscreenPeek) exitFullscreenPeek(false);
    } else if (action == 5 && target >= 0) {
        handleDockClick(target, BTN_LEFT);
    } else if (action == 1 && !targetId.empty()) {
        auto it = std::find_if(m_config.pinned_apps.begin(), m_config.pinned_apps.end(),
                               [&](const std::string &p) { return logicIdsMatch(p, targetId); });
        if (it != m_config.pinned_apps.end()) m_config.pinned_apps.erase(it);
        else m_config.pinned_apps.push_back(targetId);
        m_ignoreConfigUntil = std::chrono::steady_clock::now() + std::chrono::milliseconds(400);
        saveConfig(m_config);
        rebuildItems();
        reconfigureLayerSurface();
    } else if (action == 2 && target >= 0) {
        for (const auto &u : m_items[target].windowUuids) {
            auto it = m_windows.find(u);
            if (it != m_windows.end() && it->second && it->second->handle) {
                org_kde_plasma_window_close(it->second->handle);
            }
        }
        if (m_display) wl_display_flush(m_display);
    } else if (action == 4 && target >= 0) {
        std::unordered_set<uint32_t> killedPids;
        for (const auto &u : m_items[target].windowUuids) {
            auto it = m_windows.find(u);
            if (it != m_windows.end() && it->second) {
                uint32_t pid = it->second->pid;
                if (pid > 1 && killedPids.insert(pid).second) {
                    killProcessTree(pid);
                } else if (it->second->handle) {
                    org_kde_plasma_window_close(it->second->handle);
                }
            }
        }
        if (m_display) wl_display_flush(m_display);
    } else if (action == 3) {
        if (m_fullscreenPeek) exitFullscreenPeek(false);
        openDockSettings();
    }
}


} // namespace liquiddock
