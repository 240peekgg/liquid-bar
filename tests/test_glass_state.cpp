#include "glass_state.h"

#include <atomic>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <thread>

using namespace liquiddock;

static void testSeqlockPlacementInitAndRoundTrip() {
    alignas(64) unsigned char storage[sizeof(GlassSharedState)]{};
    auto *state = ::new (static_cast<void *>(storage)) GlassSharedState{};
    state->magic = kGlassStateMagic;
    state->version = kGlassStateVersion;
    state->seq.store(2, std::memory_order_release);

    GlassStateSnapshot w{};
    w.pill_x = 120.5f;
    w.pill_y = 14.0f;
    w.pill_w = 640.0f;
    w.pill_h = 62.0f;
    w.corner_radius = 22.0f;
    w.refraction_strength = 0.88f;
    w.opacity = 0.95f;
    w.enabled = 1;
    writeGlassSnapshot(state, w);

    GlassStateSnapshot r{};
    assert(readGlassSnapshot(state, r));
    assert(std::abs(r.pill_x - 120.5f) < 1e-5f);
    assert(std::abs(r.pill_w - 640.0f) < 1e-5f);
    assert(std::abs(r.refraction_strength - 0.88f) < 1e-5f);
    assert(r.enabled == 1);
    assert((state->seq.load(std::memory_order_acquire) & 1u) == 0u);

    std::printf("[PASS] testSeqlockPlacementInitAndRoundTrip\n");
}

static void testSeqlockConcurrentConsistency() {
    alignas(64) unsigned char storage[sizeof(GlassSharedState)]{};
    auto *state = ::new (static_cast<void *>(storage)) GlassSharedState{};
    state->magic = kGlassStateMagic;
    state->version = kGlassStateVersion;
    state->seq.store(2, std::memory_order_release);

    std::atomic<bool> done{false};
    constexpr int kIterations = 250000;

    std::thread writer([&]() {
        for (int i = 1; i <= kIterations; ++i) {
            float v = static_cast<float>(i);
            GlassStateSnapshot s{};
            s.pill_x = v;
            s.pill_y = v * 2.0f;
            s.pill_w = v * 3.0f;
            s.pill_h = v * 4.0f;
            s.tooltip_x = v + 1.0f;
            s.opacity = v * 0.5f;
            s.enabled = static_cast<uint32_t>(i & 1);
            writeGlassSnapshot(state, s);
        }
        done.store(true, std::memory_order_release);
    });

    uint64_t okReads = 0;
    std::thread reader([&]() {
        GlassStateSnapshot r{};
        while (!done.load(std::memory_order_acquire)) {
            if (readGlassSnapshot(state, r) && r.pill_x > 0.0f) {
                // Every field must come from the exact same write generation (zero torn reads!)
                assert(r.pill_y == r.pill_x * 2.0f);
                assert(r.pill_w == r.pill_x * 3.0f);
                assert(r.pill_h == r.pill_x * 4.0f);
                assert(r.tooltip_x == r.pill_x + 1.0f);
                assert(r.opacity == r.pill_x * 0.5f);
                assert(r.enabled == (static_cast<uint32_t>(r.pill_x) & 1u));
                ++okReads;
            }
        }
    });

    writer.join();
    reader.join();
    assert(okReads > 0);
    std::printf("[PASS] testSeqlockConcurrentConsistency (%llu torn-free reads)\n",
                static_cast<unsigned long long>(okReads));
}

int main() {
    testSeqlockPlacementInitAndRoundTrip();
    testSeqlockConcurrentConsistency();
    std::printf("ALL GLASS STATE SEQLOCK TESTS PASSED!\n");
    return 0;
}
