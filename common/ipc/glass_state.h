#pragma once

#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <fcntl.h>
#include <new>
#include <string>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

namespace liquiddock {

static constexpr uint32_t kGlassStateMagic = 0x4C47444B; // "LGDK"
static constexpr uint32_t kGlassStateVersion = 1;

// Shared memory layout between liquid-dock (writer) and external readers (e.g. liquid-clock / KWin).
// Fixed-size, lock-free C++20 seqlock (seq odd = write in progress, even = stable snapshot).
struct alignas(64) GlassSharedState {
    uint32_t magic = 0;
    uint32_t version = 0;
    std::atomic<uint32_t> seq{0};
    std::atomic<uint64_t> kwin_heartbeat{0}; // incremented by KWin effect each painted frame

    // Pill rectangle in logical coordinates relative to the dock window's top-left.
    float pill_x = 0.0f;
    float pill_y = 0.0f;
    float pill_w = 0.0f;
    float pill_h = 0.0f;

    // Optional secondary tooltip pill (active when tooltip_alpha > 0.001)
    float tooltip_x = 0.0f;
    float tooltip_y = 0.0f;
    float tooltip_w = 0.0f;
    float tooltip_h = 0.0f;
    float tooltip_radius = 0.0f;
    float tooltip_alpha = 0.0f;

    // Optical parameters (matching almazium-ddnet glass.glsl)
    float corner_radius = 22.0f;
    float bevel_width = 24.0f;
    float refraction_strength = 0.72f;
    float blur_radius = 12.0f;
    float frost = 0.65f;
    float dispersion = 0.45f;
    float tint_r = 0.90f;
    float tint_g = 0.94f;
    float tint_b = 1.00f;
    float tint_a = 0.16f;
    float rim_intensity = 1.0f;
    float opacity = 1.0f;
    uint32_t enabled = 1;
    float clock_bg_r = 0.0f;
    float clock_bg_g = 0.0f;
    float clock_bg_b = 0.0f;
    uint32_t clock_bg_valid = 0;
    uint32_t reserved = 0;
};

static_assert(std::atomic<uint32_t>::is_always_lock_free, "Seqlock seq must be lock-free for cross-process SHM");
static_assert(std::atomic<uint64_t>::is_always_lock_free, "Heartbeat must be lock-free for cross-process SHM");

inline std::string glassStatePath() {
    const char *xdg = std::getenv("XDG_RUNTIME_DIR");
    if (xdg && xdg[0] != '\0') {
        return std::string(xdg) + "/liquid-dock-glass.shm";
    }
    return "/tmp/liquid-dock-glass-" + std::to_string(getuid()) + ".shm";
}

inline GlassSharedState *mapGlassState(bool create) {
    std::string path = glassStatePath();
    int flags = create ? (O_RDWR | O_CREAT) : O_RDWR;
    int fd = ::open(path.c_str(), flags, 0600);
    if (fd < 0) return nullptr;

    struct stat st{};
    if (fstat(fd, &st) < 0) {
        ::close(fd);
        return nullptr;
    }
    const bool needsGrow = static_cast<size_t>(st.st_size) < sizeof(GlassSharedState);
    if (needsGrow) {
        if (!create) {
            ::close(fd);
            return nullptr;
        }
        if (ftruncate(fd, sizeof(GlassSharedState)) < 0) {
            ::close(fd);
            return nullptr;
        }
    }

    void *ptr = mmap(nullptr, sizeof(GlassSharedState), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    ::close(fd);
    if (ptr == MAP_FAILED) return nullptr;

    auto *existing = static_cast<GlassSharedState *>(ptr);
    if (create && (needsGrow || existing->magic != kGlassStateMagic || existing->version != kGlassStateVersion)) {
        // Construct via placement-new rather than std::memset over std::atomic (strict C++20 lifetime, zero UB).
        auto *state = ::new (ptr) GlassSharedState{};
        state->magic = kGlassStateMagic;
        state->version = kGlassStateVersion;
        std::atomic_thread_fence(std::memory_order_release);
        state->seq.store(2, std::memory_order_release);
        return state;
    }
    return existing;
}

inline void unmapGlassState(GlassSharedState *state) {
    if (state) {
        munmap(state, sizeof(GlassSharedState));
    }
}

struct GlassStateSnapshot {
    float pill_x = 0.0f, pill_y = 0.0f, pill_w = 0.0f, pill_h = 0.0f;
    float tooltip_x = 0.0f, tooltip_y = 0.0f, tooltip_w = 0.0f, tooltip_h = 0.0f, tooltip_radius = 0.0f, tooltip_alpha = 0.0f;
    float corner_radius = 22.0f, bevel_width = 24.0f, refraction_strength = 0.72f, blur_radius = 12.0f;
    float frost = 0.65f, dispersion = 0.45f;
    float tint_r = 0.90f, tint_g = 0.94f, tint_b = 1.00f, tint_a = 0.16f;
    float rim_intensity = 1.0f, opacity = 1.0f;
    uint32_t enabled = 1;
};

inline bool readGlassSnapshot(const GlassSharedState *state, GlassStateSnapshot &out) {
    if (!state) return false;
    for (int tries = 0; tries < 8; ++tries) {
        uint32_t s1 = state->seq.load(std::memory_order_acquire);
        if (s1 == 0 || (s1 & 1u)) continue;
        if (state->magic != kGlassStateMagic || state->version != kGlassStateVersion) {
            return false;
        }
        out.pill_x = state->pill_x;
        out.pill_y = state->pill_y;
        out.pill_w = state->pill_w;
        out.pill_h = state->pill_h;
        out.tooltip_x = state->tooltip_x;
        out.tooltip_y = state->tooltip_y;
        out.tooltip_w = state->tooltip_w;
        out.tooltip_h = state->tooltip_h;
        out.tooltip_radius = state->tooltip_radius;
        out.tooltip_alpha = state->tooltip_alpha;
        out.corner_radius = state->corner_radius;
        out.bevel_width = state->bevel_width;
        out.refraction_strength = state->refraction_strength;
        out.blur_radius = state->blur_radius;
        out.frost = state->frost;
        out.dispersion = state->dispersion;
        out.tint_r = state->tint_r;
        out.tint_g = state->tint_g;
        out.tint_b = state->tint_b;
        out.tint_a = state->tint_a;
        out.rim_intensity = state->rim_intensity;
        out.opacity = state->opacity;
        out.enabled = state->enabled;

        // Prevent any payload read above from being reordered after the second sequence load.
        std::atomic_thread_fence(std::memory_order_acquire);
        uint32_t s2 = state->seq.load(std::memory_order_relaxed);
        if (s1 == s2) return true;
    }
    return false;
}

inline void writeGlassSnapshot(GlassSharedState *state, const GlassStateSnapshot &in) {
    if (!state) return;
    uint32_t s = state->seq.load(std::memory_order_relaxed);
    if (s & 1u) ++s;

    // Publish odd sequence number and fence BEFORE writing any payload fields so readers
    // never observe a partially-updated snapshot with an old even sequence number.
    state->seq.store(s + 1, std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_release);

    state->pill_x = in.pill_x;
    state->pill_y = in.pill_y;
    state->pill_w = in.pill_w;
    state->pill_h = in.pill_h;
    state->tooltip_x = in.tooltip_x;
    state->tooltip_y = in.tooltip_y;
    state->tooltip_w = in.tooltip_w;
    state->tooltip_h = in.tooltip_h;
    state->tooltip_radius = in.tooltip_radius;
    state->tooltip_alpha = in.tooltip_alpha;
    state->corner_radius = in.corner_radius;
    state->bevel_width = in.bevel_width;
    state->refraction_strength = in.refraction_strength;
    state->blur_radius = in.blur_radius;
    state->frost = in.frost;
    state->dispersion = in.dispersion;
    state->tint_r = in.tint_r;
    state->tint_g = in.tint_g;
    state->tint_b = in.tint_b;
    state->tint_a = in.tint_a;
    state->rim_intensity = in.rim_intensity;
    state->opacity = in.opacity;
    state->enabled = in.enabled;

    // Release store ensures all payload writes become visible before the even sequence number.
    state->seq.store(s + 2, std::memory_order_release);
}

} // namespace liquiddock
