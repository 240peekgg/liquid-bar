#include "dock_anim.h"

#include <cassert>
#include <cmath>
#include <cstdio>
#include <limits>
#include <vector>

using namespace liquiddock;

struct SimItem {
    bool pinned = true;
    float presence = 1.0f;
    bool removing = false;
    float drawSize = 46.0f;
    float cx = 0.0f;
};

struct LayoutOut {
    float pillW = 0.0f;
    float sepGap = 0.0f;
    std::vector<float> cxs;
};

static LayoutOut computeSimLayout(const std::vector<SimItem> &items, float surfaceW,
                                  float spacing = 10.0f, float padX = 14.0f) {
    int sepAfterIdx = -1;
    float unpinnedP = 0.0f;
    for (size_t i = 0; i < items.size(); ++i) {
        if (!items[i].pinned) unpinnedP = std::max(unpinnedP, items[i].presence);
        if (sepAfterIdx < 0 && i + 1 < items.size() && items[i].pinned && !items[i + 1].pinned) {
            sepAfterIdx = static_cast<int>(i);
        }
    }
    float sepGap = (sepAfterIdx >= 0) ? (14.0f * unpinnedP) : 0.0f;

    float total = 0.0f;
    for (size_t i = 0; i < items.size(); ++i) {
        float p = std::clamp(items[i].presence, 0.0f, 1.0f);
        total += items[i].drawSize * p;
        if (i > 0) total += spacing * p;
    }
    total += sepGap;

    LayoutOut out;
    out.pillW = total + padX * 2.0f;
    out.sepGap = sepGap;
    float pillX = (surfaceW - out.pillW) * 0.5f;
    float cursor = pillX + padX;
    out.cxs.resize(items.size());
    for (size_t i = 0; i < items.size(); ++i) {
        float p = std::clamp(items[i].presence, 0.0f, 1.0f);
        if (i > 0) cursor += spacing * p;
        float slot = items[i].drawSize * p;
        out.cxs[i] = cursor + slot * 0.5f;
        cursor += slot;
        if (static_cast<int>(i) == sepAfterIdx && sepGap > 0.5f) {
            cursor += sepGap;
        }
    }
    return out;
}

static void testSafeDt() {
    // Waking up from 5s idle at 240Hz must NOT jump 50ms
    float dtIdle = safeAnimDt(5.0f, false, 240);
    assert(dtIdle > 0.003f && dtIdle <= 0.0045f);

    // Mid-animation frame drop capped at 33ms
    float dtDrop = safeAnimDt(0.25f, true, 240);
    assert(std::abs(dtDrop - 0.033f) < 1e-5f);

    // NaN / negative dt safety
    float dtNan = safeAnimDt(std::numeric_limits<float>::quiet_NaN(), true, 240);
    assert(std::isfinite(dtNan) && dtNan > 0.0f);
    float dtNeg = safeAnimDt(-1.0f, false, 60);
    assert(std::isfinite(dtNeg) && dtNeg > 0.0f);
    std::printf("[PASS] testSafeDt\n");
}

static void testExpApproachMonotonicAndRateIndependent() {
    auto simulate = [](int hz) {
        float v = 0.0f;
        float dt = 1.0f / static_cast<float>(hz);
        int steps = hz / 2; // 0.5s
        float prev = v;
        for (int i = 0; i < steps; ++i) {
            bool moving = false;
            v = expApproach(v, 1.0f, 12.5f, dt, 0.001f, moving);
            assert(std::isfinite(v));
            assert(v >= prev - 1e-6f);
            assert(v <= 1.0f + 1e-6f);
            prev = v;
        }
        return v;
    };
    float v60 = simulate(60);
    float v144 = simulate(144);
    float v240 = simulate(240);
    assert(std::abs(v60 - v240) < 0.005f);
    assert(std::abs(v144 - v240) < 0.005f);
    assert(v240 > 0.995f);
    std::printf("[PASS] testExpApproachMonotonicAndRateIndependent (60Hz=%.4f 144Hz=%.4f 240Hz=%.4f)\n",
                v60, v144, v240);
}

static void testSmoothItemAddRemoveReopen() {
    const float surfaceW = 1024.0f;
    std::vector<SimItem> items(7); // 7 pinned items
    LayoutOut before = computeSimLayout(items, surfaceW);

    // Add 1 new unpinned window with presence = 0
    items.push_back(SimItem{false, 0.0f, false, 46.0f, 0.0f});
    LayoutOut frame0 = computeSimLayout(items, surfaceW);

    // Zero teleport on insertion frame!
    assert(std::abs(frame0.pillW - before.pillW) < 1e-4f);
    assert(std::abs(frame0.sepGap) < 1e-4f);
    for (size_t i = 0; i < 7; ++i) {
        assert(std::abs(frame0.cxs[i] - before.cxs[i]) < 1e-4f);
    }

    // Animate 240Hz open
    float dt = 1.0f / 240.0f;
    LayoutOut prev = frame0;
    float maxPillDelta = 0.0f;
    float maxNeighborDelta = 0.0f;
    for (int f = 0; f < 240; ++f) {
        bool moving = false;
        items.back().presence = expApproach(items.back().presence, 1.0f, 12.5f, dt, 0.004f, moving);
        LayoutOut cur = computeSimLayout(items, surfaceW);
        float dPill = cur.pillW - prev.pillW;
        assert(dPill >= -1e-4f); // monotonic growth
        maxPillDelta = std::max(maxPillDelta, std::abs(dPill));
        for (size_t i = 0; i < 7; ++i) {
            maxNeighborDelta = std::max(maxNeighborDelta, std::abs(cur.cxs[i] - prev.cxs[i]));
        }
        prev = cur;
        if (!moving) break;
    }
    assert(items.back().presence == 1.0f);
    assert(maxPillDelta < 4.0f);
    assert(maxNeighborDelta < 2.0f);
    assert(std::abs(prev.sepGap - 14.0f) < 1e-4f);

    // Begin closing, then re-open mid-flight (presence ~0.45) -> must reverse cleanly with zero jump
    items.back().removing = true;
    for (int f = 0; f < 15; ++f) {
        bool moving = false;
        items.back().presence = expApproach(items.back().presence, 0.0f, 14.5f, dt, 0.004f, moving);
    }
    float midP = items.back().presence;
    assert(midP > 0.2f && midP < 0.8f);
    LayoutOut beforeReopen = computeSimLayout(items, surfaceW);
    items.back().removing = false;
    {
        bool moving = false;
        items.back().presence = expApproach(items.back().presence, 1.0f, 12.5f, dt, 0.004f, moving);
        LayoutOut afterReopen = computeSimLayout(items, surfaceW);
        assert(std::abs(afterReopen.pillW - beforeReopen.pillW) < 4.0f);
    }

    // Complete smooth close and verify prune causes < 0.5px jump
    items.back().removing = true;
    while (true) {
        bool moving = false;
        items.back().presence = expApproach(items.back().presence, 0.0f, 14.5f, dt, 0.004f, moving);
        LayoutOut cur = computeSimLayout(items, surfaceW);
        assert(cur.pillW <= prev.pillW + 4.0f);
        prev = cur;
        if (items.back().presence <= 0.004f) break;
    }
    items.pop_back();
    LayoutOut afterPrune = computeSimLayout(items, surfaceW);
    assert(std::abs(afterPrune.pillW - before.pillW) < 1e-4f);
    assert(std::abs(afterPrune.pillW - prev.pillW) < 0.5f);

    std::printf("[PASS] testSmoothItemAddRemoveReopen (maxPillDelta=%.2fpx maxNeighborDelta=%.2fpx)\n",
                maxPillDelta, maxNeighborDelta);
}

static void testStableSurfaceSpanNoResizeTwitch() {
    int span = computeStablePrimarySpan(8, 46.0f, 10.0f, 14.0f, 1.45f, 0, false, 2560);
    // Opening 1, 2, 3, 4 windows must NOT trigger a single Wayland surface resize!
    for (int count = 9; count <= 12; ++count) {
        int next = computeStablePrimarySpan(count, 46.0f, 10.0f, 14.0f, 1.45f, span, true, 2560);
        assert(next == span);
    }
    // Closing back to 8 while animating must NOT shrink mid-flight
    int whileAnim = computeStablePrimarySpan(8, 46.0f, 10.0f, 14.0f, 1.45f, span, true, 2560);
    assert(whileAnim == span);
    std::printf("[PASS] testStableSurfaceSpanNoResizeTwitch (stable span=%dpx for 8..12 items)\n", span);
}

static void testLauncherOpenCloseFromIdle() {
    // Open from idle (rawDt = 3.0s)
    float anim = 0.0f;
    bool animating = false;
    float dt0 = safeAnimDt(3.0f, animating, 240);
    anim = expApproach(anim, 1.0f, 16.0f, dt0, 0.004f, animating);
    assert(anim > 0.01f && anim < 0.10f); // smooth start, no pop!

    for (int f = 0; f < 300 && animating; ++f) {
        animating = false;
        float prev = anim;
        anim = expApproach(anim, 1.0f, 16.0f, 1.0f / 240.0f, 0.004f, animating);
        assert(anim >= prev);
    }
    assert(anim == 1.0f);

    // Close after 10 seconds idle: must NOT teleport 37% on frame 1!
    animating = false;
    float dtClose0 = safeAnimDt(10.0f, animating, 240);
    anim = expApproach(anim, 0.0f, 20.0f, dtClose0, 0.008f, animating);
    assert(anim > 0.90f && anim < 0.99f);
    std::printf("[PASS] testLauncherOpenCloseFromIdle (close frame1 alpha=%.3f)\n", anim);
}

static void testMagnificationAndLaunchBounce() {
    // Magnification evaluated on resting centers is symmetric, smooth, and bounded
    float sCenter = computeMagnificationScale(500.0f, 500.0f, 1.42f, 120.0f);
    float sEdge = computeMagnificationScale(620.0f, 500.0f, 1.42f, 120.0f);
    float sMidL = computeMagnificationScale(440.0f, 500.0f, 1.42f, 120.0f);
    float sMidR = computeMagnificationScale(560.0f, 500.0f, 1.42f, 120.0f);
    assert(std::abs(sCenter - 1.42f) < 1e-4f);
    assert(std::abs(sEdge - 1.0f) < 1e-4f);
    assert(std::abs(sMidL - sMidR) < 1e-5f);
    assert(sMidL > 1.20f && sMidL < 1.22f);

    // Damped two-hop launch bounce starts at 0, peaks cleanly, ends at 0, and stays non-negative
    assert(std::abs(launchBounceHeight(1.0f, 46.0f)) < 1e-4f);
    assert(std::abs(launchBounceHeight(0.0f, 46.0f)) < 1e-4f);
    float peak1 = launchBounceHeight(1.0f - 0.29f, 46.0f);
    float valley = launchBounceHeight(1.0f - 0.58f, 46.0f);
    float peak2 = launchBounceHeight(1.0f - 0.79f, 46.0f);
    assert(peak1 > peak2 && peak2 > 3.0f);
    assert(valley < 0.1f);

    // Visibility opacity stays crisp while sliding and reaches 0 cleanly
    assert(visibilityOpacity(0.0f) == 0.0f);
    assert(visibilityOpacity(1.0f) == 1.0f);
    assert(visibilityOpacity(0.8f) == 1.0f);
    assert(visibilityOpacity(0.4f) > 0.4f && visibilityOpacity(0.4f) < 0.7f);
    std::printf("[PASS] testMagnificationAndLaunchBounce\n");
}

static void testSpringFrameRateIndependenceAndOvershoot() {
    auto simSpring = [](int hz, float totalSec, float response, float damping, float &maxValOut) {
        Spring1D s;
        s.snap(0.0f);
        float dt = 1.0f / static_cast<float>(hz);
        int steps = static_cast<int>(std::lround(totalSec * static_cast<float>(hz)));
        maxValOut = 0.0f;
        for (int i = 0; i < steps; ++i) {
            bool moving = false;
            float v = s.step(1.0f, response, damping, dt, 0.0001f, 0.0005f, moving);
            assert(std::isfinite(v));
            assert(std::isfinite(s.vel));
            maxValOut = std::max(maxValOut, v);
        }
        return s;
    };

    // Underdamped iOS Liquid Glass spring (response=0.34s, damping=0.58)
    float max60 = 0.0f, max144 = 0.0f, max240 = 0.0f;
    Spring1D s60 = simSpring(60, 0.25f, 0.34f, 0.58f, max60);
    Spring1D s144 = simSpring(144, 0.25f, 0.34f, 0.58f, max144);
    Spring1D s240 = simSpring(240, 0.25f, 0.34f, 0.58f, max240);

    // Closed-form analytical spring must match across 60/144/240Hz to < 1e-3!
    assert(std::abs(s60.val - s240.val) < 1e-3f);
    assert(std::abs(s144.val - s240.val) < 1e-3f);
    assert(std::abs(s60.vel - s240.vel) < 5e-3f);
    // Must visibly overshoot (> 1.05) for lively jelly feel
    assert(max240 > 1.06f && max240 < 1.25f);

    // Settles cleanly to 1.0 by 1.2s
    float maxFull = 0.0f;
    Spring1D settled = simSpring(240, 1.2f, 0.34f, 0.58f, maxFull);
    assert(std::abs(settled.val - 1.0f) < 1e-3f);
    assert(std::abs(settled.vel) < 1e-2f);

    // Critically damped (damping=1.0) must NOT overshoot
    float maxCrit = 0.0f;
    Spring1D crit = simSpring(240, 1.0f, 0.30f, 1.0f, maxCrit);
    assert(maxCrit <= 1.0005f);
    assert(std::abs(crit.val - 1.0f) < 1e-3f);

    // Overdamped (damping=1.35) must NOT overshoot and settle monotonically
    float maxOver = 0.0f;
    Spring1D over = simSpring(240, 1.5f, 0.30f, 1.35f, maxOver);
    assert(maxOver <= 1.0005f);
    assert(std::abs(over.val - 1.0f) < 5e-3f);

    // Mid-flight target reversal preserves velocity continuously without jump
    Spring1D rev;
    rev.snap(0.0f);
    bool moving = false;
    for (int i = 0; i < 24; ++i) {
        rev.step(1.0f, 0.34f, 0.60f, 1.0f / 240.0f, 0.001f, 0.005f, moving);
    }
    assert(rev.vel > 1.0f);
    float posBefore = rev.val;
    rev.step(0.0f, 0.34f, 0.60f, 1.0f / 240.0f, 0.001f, 0.005f, moving);
    // Inertial carry-through on the very next frame (no instant teleport backwards)
    assert(std::abs(rev.val - posBefore) < 0.05f);
    assert(rev.val >= posBefore - 0.01f);

    // NaN safety
    Spring1D bad;
    bad.val = std::numeric_limits<float>::quiet_NaN();
    bad.vel = std::numeric_limits<float>::infinity();
    bool badMoving = false;
    float recovered = bad.step(1.0f, 0.3f, 0.6f, 0.01f, 0.001f, 0.005f, badMoving);
    assert(std::isfinite(recovered) && std::abs(recovered - 1.0f) < 1e-5f);

    std::printf("[PASS] testSpringFrameRateIndependenceAndOvershoot (peak=%.4f 60Hz=%.4f 240Hz=%.4f)\n",
                max240, s60.val, s240.val);
}

static void testJellyVolumePreservation() {
    // Unsigned velocity jelly
    for (float v : {0.0f, 0.5f, 2.5f, -6.0f, 50.0f, -200.0f}) {
        JellyScale j = computeJellyScale(v, 0.18f, 0.14f);
        assert(std::isfinite(j.along) && std::isfinite(j.perp));
        assert(std::abs(j.along * j.perp - 1.0f) < 1e-5f);
        assert(j.along >= 1.0f && j.along <= 1.1401f);
        assert(j.perp <= 1.0f && j.perp >= (1.0f / 1.1401f));
    }

    // Signed directional jelly
    JellyScale pos = computeSignedJellyScale(5.0f, 0.22f, 0.10f);
    JellyScale neg = computeSignedJellyScale(-5.0f, 0.22f, 0.10f);
    assert(pos.along > 1.05f && pos.perp < 0.96f);
    assert(neg.along < 0.95f && neg.perp > 1.05f);
    assert(std::abs(pos.along * pos.perp - 1.0f) < 1e-5f);
    assert(std::abs(neg.along * neg.perp - 1.0f) < 1e-5f);

    // Launch bounce jelly preserves area/volume across entire phase
    for (int i = 0; i <= 100; ++i) {
        float phase = static_cast<float>(i) / 100.0f;
        JellyScale bj = launchBounceJelly(phase);
        assert(std::isfinite(bj.along) && std::isfinite(bj.perp));
        assert(std::abs(bj.along * bj.perp - 1.0f) < 1e-5f);
    }

    // NaN safety
    JellyScale jNan = computeJellyScale(std::numeric_limits<float>::quiet_NaN(), 0.2f, 0.1f);
    assert(jNan.along == 1.0f && jNan.perp == 1.0f);

    std::printf("[PASS] testJellyVolumePreservation\n");
}

static void testPopupGeometry() {
    PopupTransform beforeFirstFrame;
    assert(beforeFirstFrame.localX(50) < 0 && beforeFirstFrame.localY(50) < 0);
    for (double scale : {0.8, 1.0, 1.05}) {
        PopupTransform popup{32, 17, scale, 1.0 / scale};
        assert(std::abs(popup.localX(32 + 89 * scale) - 89) < 0.001);
        assert(std::abs(popup.localY(17 + 125 / scale) - 125) < 0.001);
        assert(popup.localX(31) < 0);
    }
    for (float menu : {196.f, 198.f}) {
        for (float size : {24.f, 46.f, 96.f}) {
            float span = dockCrossSpan(size, 1.42f, 8, 8, menu);
            assert(span >= size + 16 + 8 + menu + 16);
        }
    }
}

static void testBloomHandoff() {
    for (int duration : {80, 210, 500}) {
        Spring1D light;
        bool moving = false;
        for (int i = 0; i < duration; i += 5)
            stepHoverBloom(light, true, 0.005f, moving, duration);
        assert(std::abs(light.val - 0.90f) < 0.002f);
    }
    for (int hz : {60, 120, 144, 240}) {
        Spring1D old{1.f, 0.f}, next;
        const float dt = 1.f / hz;
        bool moving = false;
        for (int frame = 1; frame <= hz; ++frame) {
            moving = false;
            const float previous = next.val;
            stepHoverBloom(old, false, dt, moving);
            stepHoverBloom(next, true, dt, moving);
            assert(next.val >= previous && next.val <= 1.f);
            assert(next.val - previous < 7.f * dt);
            assert(std::abs(next.val + old.val - 1.f) < 0.001f);
            if (frame == 1) assert(next.val < 0.05f && old.val > 0.95f);
            if (frame == hz / 10) assert(next.val > 0.48f && next.val < 0.60f);
        }
        assert(!moving && old.val == 0.f && next.val == 1.f);
        // Scrub repeatedly across the boundary, then leave the dock.
        for (int frame = 0; frame < hz; ++frame) {
            float previous = next.val;
            stepHoverBloom(next, (frame / (hz / 20)) % 2, dt, moving);
            assert(next.val >= 0.f && next.val <= 1.f);
            assert(std::abs(next.val - previous) < 7.f * dt);
        }
        for (int frame = 0; frame < hz; ++frame) {
            moving = false;
            stepHoverBloom(next, false, dt, moving);
        }
        assert(!moving && next.val == 0.f && next.vel == 0.f);
    }
}

int main() {
    testBloomHandoff();
    testPopupGeometry();
    testSafeDt();
    testExpApproachMonotonicAndRateIndependent();
    testSmoothItemAddRemoveReopen();
    testStableSurfaceSpanNoResizeTwitch();
    testLauncherOpenCloseFromIdle();
    testMagnificationAndLaunchBounce();
    testSpringFrameRateIndependenceAndOvershoot();
    testJellyVolumePreservation();
    std::printf("ALL ANIMATION TESTS PASSED!\n");
    return 0;
}
