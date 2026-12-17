#include "core/notify_app.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <ctime>

namespace liquidnotify {

namespace {

static const wl_callback_listener kFrameL = {
    .done = [](void *d, wl_callback *cb, uint32_t) { static_cast<LiquidNotifyApp *>(d)->onFrameDone(cb); }
};

} // namespace

void LiquidNotifyApp::onFrameDone(wl_callback *cb) {
    if (cb == m_frameCb) {
        wl_callback_destroy(m_frameCb);
        m_frameCb = nullptr;
        m_framePending = false;
        if ((m_dirty || hasActiveAnimation()) && m_running) {
            renderNow();
        }
    } else if (cb) {
        wl_callback_destroy(cb);
    }
}

void LiquidNotifyApp::measureCardHeight(NotifCard &card) {
    cairo_surface_t *tmp = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 8, 8);
    cairo_t *cr = cairo_create(tmp);
    PangoLayout *l = pango_cairo_create_layout(cr);
    pango_cairo_context_set_font_options(pango_layout_get_context(l), m_fontOpts);

    int padL = card.iconSurf ? kPadLeftIcon : kPadLeftNoIcon;
    int textW = kCardW - padL - kPadRight;
    int h = kPadTop;

    // App name row
    h += 18;

    // Title row (strictly single line)
    if (!card.summary.empty()) {
        pango_layout_set_single_paragraph_mode(l, TRUE);
        pango_layout_set_font_description(l, m_fdTitle);
        pango_layout_set_width(l, textW * PANGO_SCALE);
        pango_layout_set_height(l, -1);
        pango_layout_set_ellipsize(l, PANGO_ELLIPSIZE_END);
        pango_layout_set_text(l, card.summary.c_str(), -1);
        int tw = 0, th = 0;
        pango_layout_get_pixel_size(l, &tw, &th);
        h += std::max(18, th) + 4;
    }

    // Body (strictly capped to kBodyMaxH total pixels across ALL paragraphs!)
    if (!card.body.empty()) {
        pango_layout_set_single_paragraph_mode(l, FALSE);
        pango_layout_set_font_description(l, m_fdBody);
        pango_layout_set_width(l, textW * PANGO_SCALE);
        pango_layout_set_wrap(l, PANGO_WRAP_WORD_CHAR);
        pango_layout_set_ellipsize(l, PANGO_ELLIPSIZE_END);
        pango_layout_set_height(l, kBodyMaxH * PANGO_SCALE);
        pango_layout_set_text(l, card.body.c_str(), -1);
        int bw = 0, bh = 0;
        pango_layout_get_pixel_size(l, &bw, &bh);
        h += std::min(kBodyMaxH, std::max(16, bh)) + 6;
    }

    if (card.progressValue >= 0) h += 14;
    if (!card.actions.empty()) h += 36;

    h += kPadBottom;
    // Ensure icon height (36px) also has clean vertical room
    int minH = card.iconSurf ? 74 : 68;
    card.naturalHeight = card.height = std::clamp(h, minH, 192);

    g_object_unref(l);
    cairo_destroy(cr);
    cairo_surface_destroy(tmp);
}

void LiquidNotifyApp::layoutCards() {
    // Stack bottom-to-top inside m_surfH (newest at bottom = closest to bottom-right corner)
    int count = 0;
    int needed = 0;
    for (const auto &card : m_cards) {
        if (card.dismissing) continue;
        ++count;
        needed += card.naturalHeight;
    }
    if (!count) return;
    const int available = m_surfH - 8 - (count - 1) * kCardGap;
    const int limit = needed > available ? std::max(68, available / count) : m_surfH;
    double curBottom = double(m_surfH) - 4.0;
    for (int i = static_cast<int>(m_cards.size()) - 1; i >= 0; --i) {
        if (m_cards[i].dismissing) continue;
        m_cards[i].height = std::min(limit, m_cards[i].naturalHeight);
        double targetY = curBottom - double(m_cards[i].height);
        m_cards[i].yPos.setTarget(targetY);
        curBottom = targetY - double(kCardGap);
    }
}

bool LiquidNotifyApp::hasActiveAnimation() const {
    for (const auto &c : m_cards) {
        if (c.offsetX.isMoving() || c.yPos.isMoving()) return true;
        if (!c.dismissing && c.alpha < 0.995) return true;
        if (c.dismissing && c.alpha > 0.005) return true;
    }
    return false;
}

void LiquidNotifyApp::tickAnimations(double dtSec) {
    dtSec = std::clamp(dtSec, 0.001, 0.033);
    // Crisp macOS-like critically damped slide physics (zero cartoon bounce!)
    constexpr double kStiff = 340.0;
    constexpr double kDamp  = 37.0;

    for (size_t i = 0; i < m_cards.size();) {
        auto &c = m_cards[i];
        c.offsetX.step(dtSec, kStiff, kDamp);
        c.yPos.step(dtSec, kStiff, kDamp);

        if (c.dismissing) {
            c.alpha = std::max(0.0, c.alpha - dtSec * 5.2);
            if (c.alpha <= 0.01 && c.offsetX.pos > double(kCardW) * 0.65) {
                emitDbusClosed(c.id, c.closeReason);
                m_cards.erase(m_cards.begin() + static_cast<ptrdiff_t>(i));
                continue;
            }
        } else {
            c.alpha = std::min(1.0, c.alpha + dtSec * 7.5);
            // Countdown pauses automatically while cursor hovers card!
            if (!c.hovered && !c.sticky) {
                c.remainMs -= dtSec * 1000.0;
                if (c.remainMs <= 0.0) {
                    dismissCard(i, 1);
                }
            }
        }
        ++i;
    }
}

void LiquidNotifyApp::scheduleRender() {
    if (!m_configured) { m_dirty = true; return; }
    if (!m_framePending) {
        renderNow();
    } else {
        m_dirty = true;
    }
}

void LiquidNotifyApp::renderNow() {
    if (!m_configured || !m_renderer.isReady() || !m_uiSurf) return;
    m_dirty = false;

    auto now = std::chrono::steady_clock::now();
    if (m_lastFrameTime.time_since_epoch().count() > 0) {
        double dt = std::chrono::duration<double>(now - m_lastFrameTime).count();
        tickAnimations(dt);
    }
    m_lastFrameTime = now;

    if (m_windowsDirty || (m_cards.empty() && !m_idleCleared)) updateOverlayWindows();

    // Idle shutdown of GPU & PipeWire capture when 0 cards remain!
    if (m_cards.empty()) {
        if (!m_idleCleared) {
            cairo_t *cr = cairo_create(m_uiSurf);
            cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
            cairo_set_source_rgba(cr, 0, 0, 0, 0);
            cairo_paint(cr);
            cairo_destroy(cr);
            cairo_surface_flush(m_uiSurf);
            m_renderer.uploadUiBgraPremul(cairo_image_surface_get_data(m_uiSurf), m_surfW, m_surfH);

            GlassStateSnapshot optics{};
            if (!m_renderer.renderFrame(optics, nullptr, 0, false)) requestRestart();
            updateInputRegion();
            m_backdrop.setDockPaused(true);
            m_idleCleared = true;
        }
        return;
    }

    // Always reload dock config live if user tweaked sliders in Dock Settings
    reloadConfigIfChanged();

    // Grab latest live backdrop (wallpaper + live windows behind bottom-right!)
    int bw = 0, bh = 0;
    if (m_backdrop.copyLatestFrame(m_backdropBuf, bw, bh, m_backdropGen)) {
        m_renderer.uploadBackdropRgba(m_backdropBuf.data(), bw, bh);
    }

    const bool useGlass = m_cfg.glass_enabled && m_renderer.hasBackdrop();
    const float cardR = std::clamp(m_cfg.corner_radius, 8.0f, 28.0f);

    // Build Vulkan Liquid Glass pills & Cairo foreground typography/icons
    std::vector<GlassPillDraw> pills;
    pills.reserve(m_cards.size());

    cairo_t *cr = cairo_create(m_uiSurf);
    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    cairo_set_source_rgba(cr, 0, 0, 0, 0);
    cairo_paint(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
    cairo_set_font_options(cr, m_fontOpts);

    PangoLayout *layout = pango_cairo_create_layout(cr);
    pango_cairo_context_set_font_options(pango_layout_get_context(layout), m_fontOpts);

    for (auto &c : m_cards) {
        double cx = double(m_surfW - kCardW) + c.offsetX.pos;
        double cy = c.yPos.pos;
        double a = std::clamp(c.alpha, 0.0, 1.0);
        if (a <= 0.01 || cx >= double(m_surfW)) continue;

        pills.push_back({
            static_cast<float>(cx), static_cast<float>(cy),
            static_cast<float>(kCardW), static_cast<float>(c.height),
            cardR, static_cast<float>(a), 0.0f
        });

        cairo_save(cr);
        drawRoundedRect(cr, cx, cy, kCardW, c.height, cardR);
        cairo_clip(cr);

        // ZERO dark box over live Vulkan Liquid Glass so bevel refraction, 7-band dispersion,
        // and specular rim match the dock bar 1:1! Fallback fill only if backdrop hasn't arrived yet.
        if (!useGlass) {
            cairo_set_source_rgba(cr, 0.075, 0.082, 0.100, 0.86 * a);
            cairo_paint(cr);
        }

        // Helper for crisp readable text over pure transparent Liquid Glass (subtle 1px shadow)
        auto showTextShadowed = [&](double tx, double ty, double r, double g, double b, double alpha) {
            cairo_set_source_rgba(cr, 0.0, 0.0, 0.0, 0.38 * alpha);
            cairo_move_to(cr, tx, ty + 1.0);
            pango_cairo_show_layout(cr, layout);
            cairo_set_source_rgba(cr, r, g, b, alpha);
            cairo_move_to(cr, tx, ty);
            pango_cairo_show_layout(cr, layout);
        };

        // App icon / contact avatar (clean 36x36 rounded squircle, generous edge breathing room)
        double textX = cx + double(kPadLeftNoIcon);
        if (c.iconSurf) {
            double ix = cx + 16.0;
            double iy = cy + double(kPadTop) + 2.0;
            double isz = 36.0;
            cairo_save(cr);
            drawRoundedRect(cr, ix, iy, isz, isz, 9.0);
            cairo_clip(cr);
            int sw = cairo_image_surface_get_width(c.iconSurf);
            int sh = cairo_image_surface_get_height(c.iconSurf);
            if (sw > 0 && sh > 0) {
                cairo_translate(cr, ix, iy);
                cairo_scale(cr, isz / sw, isz / sh);
                cairo_set_source_surface(cr, c.iconSurf, 0, 0);
                cairo_paint_with_alpha(cr, a);
            }
            cairo_restore(cr);
            textX = cx + double(kPadLeftIcon);
        }

        double textW = (cx + double(kCardW - kPadRight)) - textX;
        double curY = cy + double(kPadTop);

        // Top row: subtle urgency dot (ONLY for critical=2) + app name + quiet time (or hover 'x')
        double appX = textX;
        if (c.urgency == 2) {
            cairo_arc(cr, appX + 3.5, curY + 7.5, 3.0, 0, 2 * M_PI);
            cairo_set_source_rgba(cr, 0.96, 0.62, 0.34, 0.92 * a);
            cairo_fill(cr);
            appX += 11.0;
        }
        pango_layout_set_single_paragraph_mode(layout, TRUE);
        pango_layout_set_font_description(layout, m_fdApp);
        pango_layout_set_width(layout, static_cast<int>(std::max(40.0, textW - 44.0) * PANGO_SCALE));
        pango_layout_set_height(layout, -1);
        pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_END);
        pango_layout_set_text(layout, c.appName.c_str(), -1);
        showTextShadowed(appX, curY, 0.92, 0.94, 0.98, 0.78 * a);

        // Right side of top row: quiet timestamp at rest, subtle 'x' on hover
        if (c.hovered) {
            double bx = cx + double(kCardW - kPadRight) - 6.0;
            double by = cy + double(kPadTop) + 6.0;
            if (c.hoverClose) {
                cairo_arc(cr, bx, by, 10.0, 0, 2 * M_PI);
                cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.16 * a);
                cairo_fill(cr);
            }
            cairo_set_source_rgba(cr, 0.96, 0.97, 1.0, (c.hoverClose ? 1.0 : 0.75) * a);
            cairo_set_line_width(cr, 1.35);
            cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
            cairo_move_to(cr, bx - 3.5, by - 3.5); cairo_line_to(cr, bx + 3.5, by + 3.5);
            cairo_move_to(cr, bx + 3.5, by - 3.5); cairo_line_to(cr, bx - 3.5, by + 3.5);
            cairo_stroke(cr);
        } else {
            pango_layout_set_width(layout, -1);
            pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_NONE);
            pango_layout_set_text(layout, c.timeStr.c_str(), -1);
            int tw = 0, th = 0;
            pango_layout_get_pixel_size(layout, &tw, &th);
            showTextShadowed(cx + double(kCardW - kPadRight) - tw, curY, 0.92, 0.94, 0.98, 0.60 * a);
        }
        curY += 18.0;

        // Title (strictly single line, high-contrast crisp off-white)
        if (!c.summary.empty()) {
            pango_layout_set_single_paragraph_mode(layout, TRUE);
            pango_layout_set_font_description(layout, m_fdTitle);
            pango_layout_set_width(layout, static_cast<int>(textW * PANGO_SCALE));
            pango_layout_set_height(layout, -1);
            pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_END);
            pango_layout_set_text(layout, c.summary.c_str(), -1);
            int tw = 0, th = 0;
            pango_layout_get_pixel_size(layout, &tw, &th);
            showTextShadowed(textX, curY, 0.98, 0.99, 1.0, 0.98 * a);
            curY += std::max(18, th) + 4.0;
        }

        // Body (strictly clipped to kBodyMaxH total height across all paragraphs, never reaches card edge!)
        if (!c.body.empty()) {
            double reservedBot = double(kPadBottom) + (c.progressValue >= 0 ? 14.0 : 0.0) +
                                 (!c.actions.empty() ? 36.0 : 0.0);
            int availBodyH = std::clamp(static_cast<int>((cy + c.height - reservedBot) - curY), 16, kBodyMaxH);
            pango_layout_set_single_paragraph_mode(layout, FALSE);
            pango_layout_set_font_description(layout, m_fdBody);
            pango_layout_set_width(layout, static_cast<int>(textW * PANGO_SCALE));
            pango_layout_set_wrap(layout, PANGO_WRAP_WORD_CHAR);
            pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_END);
            pango_layout_set_height(layout, availBodyH * PANGO_SCALE);
            if (c.height < c.naturalHeight) {
                auto compact = c.body;
                std::replace_if(compact.begin(), compact.end(),
                                [](char ch) { return ch == '\n' || ch == '\r'; }, ' ');
                pango_layout_set_text(layout, compact.c_str(), -1);
            } else {
                pango_layout_set_text(layout, c.body.c_str(), -1);
            }
            int bw2 = 0, bh2 = 0;
            pango_layout_get_pixel_size(layout, &bw2, &bh2);
            showTextShadowed(textX, curY, 0.93, 0.95, 0.98, 0.92 * a);
            curY += std::min(availBodyH, std::max(16, bh2)) + 6.0;
        }

        // Optional slim progress bar (ONLY if app actually sent hints["value"])
        if (c.progressValue >= 0) {
            double barY = curY + 2.0;
            drawRoundedRect(cr, textX, barY, textW, 3.5, 1.75);
            cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.14 * a);
            cairo_fill(cr);
            double fillW = textW * (std::clamp(c.progressValue, 0, 100) / 100.0);
            if (fillW > 2.0) {
                drawRoundedRect(cr, textX, barY, fillW, 3.5, 1.75);
                cairo_set_source_rgba(cr, 0.95, 0.97, 1.0, 0.86 * a);
                cairo_fill(cr);
            }
            curY += 14.0;
        }

        // Optional action buttons (clean subtle pills with generous bottom padding)
        if (!c.actions.empty()) {
            pango_layout_set_single_paragraph_mode(layout, TRUE);
            pango_layout_set_font_description(layout, m_fdBtn);
            pango_layout_set_height(layout, -1);
            double btnY = cy + c.height - double(kPadBottom) - 25.0;
            double gap = 7.0;
            int nAct = static_cast<int>(c.actions.size());
            double btnW = (textW - gap * (nAct - 1)) / double(nAct);
            for (int ai = 0; ai < nAct; ++ai) {
                auto &act = c.actions[ai];
                double bx = textX + ai * (btnW + gap);
                act.rx = bx; act.ry = btnY; act.rw = btnW; act.rh = 25.0;
                drawRoundedRect(cr, bx, btnY, btnW, 25.0, 8.0);
                bool hov = (c.hoverActionIdx == ai);
                cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, (hov ? 0.20 : 0.11) * a);
                cairo_fill(cr);

                pango_layout_set_width(layout, static_cast<int>(std::max(20.0, btnW - 12.0) * PANGO_SCALE));
                pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_END);
                pango_layout_set_text(layout, act.label.c_str(), -1);
                int lw = 0, lh = 0;
                pango_layout_get_pixel_size(layout, &lw, &lh);
                cairo_set_source_rgba(cr, 0.96, 0.97, 1.0, (hov ? 1.0 : 0.90) * a);
                cairo_move_to(cr, bx + (btnW - lw) * 0.5, btnY + (25.0 - lh) * 0.5);
                pango_cairo_show_layout(cr, layout);
            }
        }

        cairo_restore(cr);
    }

    g_object_unref(layout);
    cairo_destroy(cr);
    cairo_surface_flush(m_uiSurf);

    // Exact 1:1 dock bar glass config from ~/.config/liquid-dock/config.ini (ZERO clamping/overrides!)
    GlassStateSnapshot optics{};
    optics.corner_radius = cardR;
    optics.bevel_width = m_cfg.bevel_width;
    optics.refraction_strength = m_cfg.refraction_strength;
    optics.blur_radius = m_cfg.blur_radius;
    optics.frost = m_cfg.frost;
    optics.dispersion = m_cfg.dispersion;
    optics.tint_r = m_cfg.tint_r;
    optics.tint_g = m_cfg.tint_g;
    optics.tint_b = m_cfg.tint_b;
    optics.tint_a = m_cfg.tint_a;
    optics.rim_intensity = m_cfg.rim_intensity;

    m_renderer.uploadUiBgraPremul(cairo_image_surface_get_data(m_uiSurf), m_surfW, m_surfH);
    updateInputRegion();

    // Request next vsync frame ONLY while animating (240Hz slide/reflow, zero waste when settled!)
    if (m_frameCb) { wl_callback_destroy(m_frameCb); m_frameCb = nullptr; }
    if (hasActiveAnimation()) {
        m_frameCb = wl_surface_frame(m_surface);
        wl_callback_add_listener(m_frameCb, &kFrameL, this);
        m_framePending = true;
    }

    if (!m_renderer.renderFrame(optics, pills.data(), static_cast<int>(pills.size()), useGlass && !pills.empty())) requestRestart();
}

} // namespace liquidnotify
