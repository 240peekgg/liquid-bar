#pragma once
#include <cstdint>
#include <cstring>
#include <atomic>
#include <string>
#include <cstdlib>
#include <unistd.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>

namespace liquiddock {

static constexpr uint32_t kGlassStateMagic = 0x4C47444B; // "LGDK"
static constexpr uint32_t kGlassStateVersion = 1;

// Shared memory layout between liquid-dock (writer) and kwin-effect-liquidglass (reader).
// Fixed-size, lock-free seqlock (seq odd = writing, even = stable).
struct alignas(64) GlassSharedState {
    uint32_t magic;
    uint32_t version;
    std::atomic<uint32_t> seq;
    std::atomic<uint64_t> kwin_heartbeat; // incremented by KWin effect each painted frame

    // Pill rectangle in logical coordinates relative to the dock window's top-left (frameGeometry.topLeft()).
    float pill_x;
    float pill_y;
    float pill_w;
    float pill_h;

    // Optional secondary tooltip pill (active when tooltip_a > 0.001)
    float tooltip_x;
    float tooltip_y;
    float tooltip_w;
    float tooltip_h;
    float tooltip_radius;
    float tooltip_alpha;

    // Optical parameters (matching almazium-ddnet glass.glsl)
    float corner_radius;       // logical px (e.g. 22.0)
    float bevel_width;         // logical px, range = OPTICS.z * EXTRA.w (e.g. 22.0)
    float refraction_strength; // 0.0 .. 1.0 (maps to OPTICS.x * OPTICS.y / 21.0)
    float blur_radius;         // 0.0 .. 26.0 (clickGuiGaussian radius)
    float frost;               // 0.0 .. 1.0 (mix between sharp scene and linear blur)
    float dispersion;          // 0.0 .. 1.0 (7-band spectral chromatic aberration)
    float tint_r;              // 0.0 .. 1.0
    float tint_g;              // 0.0 .. 1.0
    float tint_b;              // 0.0 .. 1.0
    float tint_a;              // 0.0 .. 1.0 (exponential transmission strength)
    float rim_intensity;       // 0.0 .. 2.0 (directional rim light multiplier)
    float opacity;             // 0.0 .. 1.0 (overall glass alpha, e.g. for auto-hide fade)
    uint32_t enabled;          // 1 = render glass, 0 = skip
    float clock_bg_r;          // wallpaper color sampled by dock for independent liquid-clock process
    float clock_bg_g;
    float clock_bg_b;
    uint32_t clock_bg_valid;
    uint32_t reserved;
};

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
    if (static_cast<size_t>(st.st_size) < sizeof(GlassSharedState)) {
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

    auto *state = static_cast<GlassSharedState *>(ptr);
    if (create && (state->magic != kGlassStateMagic || state->version != kGlassStateVersion)) {
        std::memset(static_cast<void *>(state), 0, sizeof(GlassSharedState));
        state->magic = kGlassStateMagic;
        state->version = kGlassStateVersion;
        state->corner_radius = 22.0f;
        state->bevel_width = 24.0f;
        state->refraction_strength = 0.72f;
        state->blur_radius = 12.0f;
        state->frost = 0.65f;
        state->dispersion = 0.45f;
        state->tint_r = 0.90f;
        state->tint_g = 0.94f;
        state->tint_b = 1.00f;
        state->tint_a = 0.16f;
        state->rim_intensity = 1.0f;
        state->opacity = 1.0f;
        state->enabled = 1;
        state->seq.store(2, std::memory_order_release);
    }
    return state;
}

inline void unmapGlassState(GlassSharedState *state) {
    if (state) {
        munmap(state, sizeof(GlassSharedState));
    }
}

struct GlassStateSnapshot {
    float pill_x, pill_y, pill_w, pill_h;
    float tooltip_x, tooltip_y, tooltip_w, tooltip_h, tooltip_radius, tooltip_alpha;
    float corner_radius, bevel_width, refraction_strength, blur_radius;
    float frost, dispersion;
    float tint_r, tint_g, tint_b, tint_a;
    float rim_intensity, opacity;
    uint32_t enabled;
};

inline bool readGlassSnapshot(const GlassSharedState *state, GlassStateSnapshot &out) {
    if (!state || state->magic != kGlassStateMagic || state->version != kGlassStateVersion) {
        return false;
    }
    for (int tries = 0; tries < 4; ++tries) {
        uint32_t s1 = state->seq.load(std::memory_order_acquire);
        if (s1 & 1u) continue;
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
    state->seq.store(s + 1, std::memory_order_release);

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

    state->seq.store(s + 2, std::memory_order_release);
}

} // namespace liquiddock
