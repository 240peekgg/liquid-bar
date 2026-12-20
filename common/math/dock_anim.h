#pragma once

#include <algorithm>
#include <cmath>

namespace liquiddock {

// Map pointer coordinates back through the last presented slide and scale.
struct PopupTransform {
    double x = 0, y = 0, scaleX = 0, scaleY = 0;
    double localX(double px) const { return scaleX > 0 ? (px - x) / scaleX : -1; }
    double localY(double py) const { return scaleY > 0 ? (py - y) / scaleY : -1; }
};

inline float dockCrossSpan(float size, float magnification, float pad, float margin, float menuSpan) {
    // Leave room for the larger of the tooltip animation and the full context menu.
    return size + 2 * pad + margin + std::max(size * (magnification - 1) + 148, menuSpan + 22);
}

// Compute a safe, teleport-free frame delta time.
// When waking up from idle (wasAnimating == false), clamps to 1 nominal frame
// so the very first frame never jumps 50ms into the animation.
inline float safeAnimDt(float rawDt, bool wasAnimating, int refreshHz) {
    int hz = std::clamp(refreshHz, 60, 360);
    float nominal = 1.0f / static_cast<float>(hz);
    if (!std::isfinite(rawDt) || rawDt <= 0.0f) return nominal;
    if (!wasAnimating) {
        return std::min(rawDt, nominal);
    }
    return std::clamp(rawDt, 0.001f, 0.033f);
}

// Frame-rate independent, strictly monotonic exponential approach.
// Useful for pure opacity fades where overshoot above 1.0 / below 0.0 is undesired.
inline float expApproach(float current, float target, float lambda, float dt, float eps, bool &moving) {
    if (!std::isfinite(current) || !std::isfinite(target)) return target;
    float diff = target - current;
    if (std::abs(diff) <= eps) {
        return target;
    }
    float alpha = 1.0f - std::exp(-std::max(0.0f, lambda) * std::max(0.0f, dt));
    float next = current + diff * alpha;
    if (std::abs(target - next) <= eps) {
        return target;
    }
    moving = true;
    return next;
}

// Exact closed-form analytical 2nd-order damped harmonic oscillator (Apple SwiftUI spring parameterization).
// - responseSec: natural period scale in seconds (smaller = snappier, e.g. 0.24..0.44s)
// - dampingRatio (zeta):
//     < 1.0 : underdamped jelly/elastic bounce (e.g. 0.54..0.72 for iOS 26/27 Liquid Glass feel)
//     = 1.0 : critically damped (inertial smooth settle, zero overshoot)
//     > 1.0 : overdamped
// Because this uses the exact analytical solution rather than Euler steps, trajectories are
// bit-for-bit frame-rate independent across 60 Hz, 144 Hz, and 240 Hz and unconditionally stable!
struct Spring1D {
    float val = 0.0f;
    float vel = 0.0f;

    void snap(float v) {
        val = v;
        vel = 0.0f;
    }

    float step(float target, float responseSec, float dampingRatio, float dt,
               float posEps, float velEps, bool &moving) {
        if (!std::isfinite(val) || !std::isfinite(vel) || !std::isfinite(target)) {
            snap(std::isfinite(target) ? target : 0.0f);
            return val;
        }
        float x0 = val - target;
        if (std::abs(x0) <= posEps && std::abs(vel) <= velEps) {
            val = target;
            vel = 0.0f;
            return val;
        }

        constexpr float kTwoPi = 6.28318530717958647692f;
        float resp = std::max(0.04f, responseSec);
        float zeta = std::clamp(dampingRatio, 0.15f, 2.5f);
        float omega = kTwoPi / resp;
        float t = std::max(0.0f, dt);

        float x = x0;
        float v = vel;

        if (zeta < 0.999f) {
            // Underdamped elastic / jelly oscillation
            float omegaD = omega * std::sqrt(1.0f - zeta * zeta);
            float expTerm = std::exp(-zeta * omega * t);
            float cosTerm = std::cos(omegaD * t);
            float sinTerm = std::sin(omegaD * t);
            float A = x0;
            float B = (vel + zeta * omega * x0) / omegaD;
            x = expTerm * (A * cosTerm + B * sinTerm);
            v = expTerm * ((-zeta * omega * A + omegaD * B) * cosTerm +
                           (-zeta * omega * B - omegaD * A) * sinTerm);
        } else if (zeta <= 1.001f) {
            // Critically damped
            float expTerm = std::exp(-omega * t);
            float A = x0;
            float B = vel + omega * x0;
            x = expTerm * (A + B * t);
            v = expTerm * (B - omega * (A + B * t));
        } else {
            // Overdamped
            float root = std::sqrt(zeta * zeta - 1.0f);
            float r1 = -omega * (zeta - root);
            float r2 = -omega * (zeta + root);
            float c2 = (vel - r1 * x0) / (r2 - r1);
            float c1 = x0 - c2;
            float e1 = std::exp(r1 * t);
            float e2 = std::exp(r2 * t);
            x = c1 * e1 + c2 * e2;
            v = c1 * r1 * e1 + c2 * r2 * e2;
        }

        val = target + x;
        vel = v;
        if (std::abs(val - target) <= posEps && std::abs(vel) <= velEps) {
            val = target;
            vel = 0.0f;
            return val;
        }
        moving = true;
        return val;
    }
};

// The same critically damped response on both icons preserves total light
// during a handoff. Reversals keep the current intensity and its velocity.
inline void stepHoverBloom(Spring1D &light, bool hovered, float dt, bool &moving, int transitionMs = 210) {
    if (!hovered && !light.val && !light.vel) return;
    // A critically damped step reaches 90% at omega*t = 3.88972.
    float response = transitionMs * (0.001f * 6.2831853f / 3.88972f);
    light.step(hovered ? 1.f : 0.f, response, 1.f, dt, 0.008f, 0.13f, moving);
}

// Volume-preserving Liquid Glass jelly squash-and-stretch factor from scalar velocity.
// Returns {scaleAlongMotion, scalePerpendicular} such that along * perp == 1.0.
struct JellyScale {
    float along = 1.0f;
    float perp = 1.0f;
};

inline JellyScale computeJellyScale(float velocity, float sensitivity, float maxDeform = 0.12f) {
    if (!std::isfinite(velocity) || sensitivity <= 0.0f || maxDeform <= 0.0f) {
        return {1.0f, 1.0f};
    }
    // Smooth saturation via tanh so fast flicks feel rich and liquid without distorting excessively
    float raw = std::abs(velocity) * sensitivity;
    float stretch = maxDeform * std::tanh(raw);
    float along = 1.0f + stretch;
    float perp = 1.0f / along;
    return {along, perp};
}

// Signed squash-and-stretch from directional spring motion (e.g. rising vs overshooting/settling):
// positive signedForce stretches along primary axis, negative squashes perpendicularly, conserving volume.
inline JellyScale computeSignedJellyScale(float signedVelocity, float sensitivity, float maxDeform = 0.10f) {
    if (!std::isfinite(signedVelocity) || sensitivity <= 0.0f || maxDeform <= 0.0f) {
        return {1.0f, 1.0f};
    }
    float deform = maxDeform * std::tanh(signedVelocity * sensitivity);
    float along = std::clamp(1.0f + deform, 1.0f - maxDeform, 1.0f + maxDeform);
    float perp = 1.0f / along;
    return {along, perp};
}

inline float easeOutCubic(float t) {
    t = std::clamp(t, 0.0f, 1.0f);
    float inv = 1.0f - t;
    return 1.0f - inv * inv * inv;
}

inline float smoothstep01(float t) {
    t = std::clamp(t, 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

// Smooth opacity curve for dock show/hide so the glass stays solid while sliding
// and dissolves cleanly right as it crosses the monitor edge.
inline float visibilityOpacity(float visibility) {
    return smoothstep01(std::clamp(visibility * 1.32f, 0.0f, 1.0f));
}

// Raised-cosine magnification curve evaluated against each icon's unmagnified resting center
// (prevents cursor-edge feedback oscillation).
inline float computeMagnificationScale(float cursorPrimary, float restPrimary,
                                       float magnification, float radius) {
    if (magnification <= 1.005f || radius <= 1.0f) return 1.0f;
    float d = std::abs(cursorPrimary - restPrimary);
    if (d >= radius) return 1.0f;
    float u = d / radius;
    float curve = 0.5f * (1.0f + std::cos(u * 3.14159265358979323846f));
    return 1.0f + (magnification - 1.0f) * curve;
}

// Smooth damped two-hop launch bounce (phase decays 1.0 -> 0.0).
inline float launchBounceHeight(float phase, float baseIconSize) {
    if (phase <= 0.0f) return 0.0f;
    float t = 1.0f - std::clamp(phase, 0.0f, 1.0f); // 0 -> 1
    constexpr float kPi = 3.14159265358979323846f;
    if (t < 0.58f) {
        float u = t / 0.58f;
        float h = std::sin(u * kPi);
        return h * h * (baseIconSize * 0.30f);
    } else {
        float u = (t - 0.58f) / 0.42f;
        float h = std::sin(u * kPi);
        return h * h * (baseIconSize * 0.13f);
    }
}

// Volume-preserving squash-and-stretch accompanying the launch bounce (anticipatory dip, midair stretch, landing squish)
inline JellyScale launchBounceJelly(float phase) {
    if (phase <= 0.001f) return {1.0f, 1.0f};
    float t = 1.0f - std::clamp(phase, 0.0f, 1.0f);
    constexpr float kPi = 3.14159265358979323846f;
    float deform = 0.0f;
    if (t < 0.58f) {
        float u = t / 0.58f;
        // Stretch while rising/falling near edges of hop, slight squash at landing
        deform = 0.09f * std::sin(u * 2.0f * kPi) * (1.0f - 0.3f * u);
    } else {
        float u = (t - 0.58f) / 0.42f;
        deform = 0.045f * std::sin(u * 2.0f * kPi) * (1.0f - u);
    }
    float sy = 1.0f + deform;
    float sx = 1.0f / sy;
    return {sy, sx}; // along = vertical (sy), perp = horizontal (sx)
}

// Quantized layer-surface primary span helper to prevent compositor resize twitches
// every time a single window opens or closes.
inline int computeStablePrimarySpan(int itemCount, float iconSize, float iconSpacing,
                                    float paddingX, float magnification,
                                    int currentSpan, bool isAnimating, int maxScreenSpan) {
    int count = std::max(1, itemCount);
    float maxIcon = iconSize * magnification;
    float baseSpan = count * (iconSize + iconSpacing) + paddingX * 2.0f + 28.0f;
    float magExtra = (maxIcon - iconSize) * 3.0f + 48.0f;
    float needed = std::max(380.0f, baseSpan + magExtra);

    // Add generous headroom for +4 opening windows and quantize to 256px chunks
    float withHeadroom = needed + (iconSize + iconSpacing) * 4.0f;
    int quantized = static_cast<int>(std::ceil(withHeadroom / 256.0f)) * 256;
    quantized = std::clamp(quantized, 512, std::max(512, maxScreenSpan));

    if (currentSpan <= 0) return quantized;
    // Grow immediately only if current surface is getting close to needed span
    if (needed + 48.0f > static_cast<float>(currentSpan)) {
        return std::max(quantized, std::min(maxScreenSpan, static_cast<int>(std::ceil(needed + 192.0f))));
    }
    // Only shrink when idle AND significantly oversized, so animations never resize mid-flight
    if (!isAnimating && currentSpan - quantized >= 384) {
        return quantized;
    }
    return currentSpan;
}

} // namespace liquiddock
