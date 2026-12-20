#include "core/dock_app.h"
#include "render/dock_cairo_helpers.h"
#include "icon_art.h"

#include <algorithm>
#include <cmath>
#include <iostream>

namespace liquiddock {

namespace {

static const wl_callback_listener kFrameListener = {
    .done = [](void *data, wl_callback *, uint32_t) {
        static_cast<DockApp *>(data)->onFrameDone();
    }
};

} // namespace

void DockApp::clearTintedIconCache() {
    for (auto &[k, surf] : m_tintedIconCache) {
        if (surf) cairo_surface_destroy(surf);
    }
    m_tintedIconCache.clear();
}

cairo_surface_t *DockApp::getDockIconSurface(const DockItem &item) {
    if (!item.isLauncher && m_config.icon_tint_mode == 0)
        return m_catalog.getIconSurface(item.iconName, item.label);

    if (m_cachedTintMode != m_config.icon_tint_mode ||
        std::abs(m_cachedTintR - m_config.icon_tint_r) > 0.003f ||
        std::abs(m_cachedTintG - m_config.icon_tint_g) > 0.003f ||
        std::abs(m_cachedTintB - m_config.icon_tint_b) > 0.003f ||
        std::abs(m_cachedTintStr - m_config.icon_tint_strength) > 0.003f) {
        clearTintedIconCache();
        m_cachedTintMode = m_config.icon_tint_mode;
        m_cachedTintR = m_config.icon_tint_r;
        m_cachedTintG = m_config.icon_tint_g;
        m_cachedTintB = m_config.icon_tint_b;
        m_cachedTintStr = m_config.icon_tint_strength;
    }

    std::string key = item.isLauncher ? "__launcher__" :
                      (item.iconName.empty() ? "__fb_" + item.label : item.iconName);
    if (auto it = m_tintedIconCache.find(key); it != m_tintedIconCache.end()) {
        return it->second;
    }

    if (m_tintedIconCache.size() >= 96) clearTintedIconCache();
    if (item.isLauncher) {
        constexpr int size = 128;
        auto *tile = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, size, size);
        auto *cr = cairo_create(tile);
        drawSearchLauncherIcon(cr, size / 2, size / 2, size, 1.0,
                               m_config.icon_tint_mode, m_config.icon_tint_r,
                               m_config.icon_tint_g, m_config.icon_tint_b,
                               m_config.icon_tint_strength);
        cairo_destroy(cr);
        m_tintedIconCache[key] = tile;
        return tile;
    }
    auto *base = m_catalog.getIconSurface(item.iconName, item.label);
    if (!base) return nullptr;
    cairo_surface_t *tinted = createIos26TintedSurface(
        base, m_config.icon_tint_mode,
        m_config.icon_tint_r, m_config.icon_tint_g, m_config.icon_tint_b,
        m_config.icon_tint_strength);
    if (!tinted) return base;
    m_tintedIconCache[key] = tinted;
    return tinted;
}


void DockApp::renderFallbackPill(cairo_t *cr, float visAlpha) {
    drawRoundedRect(cr, m_pillX, m_pillY, m_pillW, m_pillH, m_config.corner_radius);
    cairo_set_source_rgba(cr, m_config.tint_r * 0.20, m_config.tint_g * 0.21, m_config.tint_b * 0.24,
                          (0.46 + m_config.tint_a * 0.35) * visAlpha);
    cairo_fill_preserve(cr);
    cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.22 * visAlpha);
    cairo_set_line_width(cr, 1.0);
    cairo_stroke(cr);
}

void DockApp::renderDockItem(cairo_t *cr, const DockItem &item, float visAlpha) {
    float pRaw = item.presenceSpring.val;
    float p = std::clamp(pRaw, 0.0f, 1.0f);
    if (p <= 0.01f) return;
    float itemAlpha = visAlpha * p;

    const bool isElevatedDrag = !m_lastDraggedId.empty() && item.id == m_lastDraggedId &&
                                (m_dragging || m_dragLiftSpring.val > 0.01f);
    float dragLift = isElevatedDrag ? std::max(0.0f, m_dragLiftSpring.val) : 0.0f;

    float popScale = std::clamp(0.76f + 0.24f * pRaw, 0.65f, 1.12f) * (1.0f + 0.16f * dragLift);
    float press = item.pressSpring.val;
    float pressSx = std::clamp(1.0f + 0.09f * press, 0.88f, 1.14f);
    float pressSy = std::clamp(1.0f - 0.13f * press, 0.82f, 1.12f);

    JellyScale magJelly = computeSignedJellyScale(item.scaleSpring.vel, 0.020f, 0.055f);
    JellyScale hopJelly = launchBounceJelly(item.bouncePhase);
    float motionVel = (m_dragging && item.id == m_draggedId) ? m_dragVel : item.offsetSpring.vel;
    JellyScale glideJelly = computeJellyScale(motionVel, 0.00018f, 0.09f);

    float iconSx = pressSx * (isHorizontal() ? (magJelly.perp * glideJelly.along) : (magJelly.along * glideJelly.perp)) * hopJelly.perp;
    float iconSy = pressSy * (isHorizontal() ? (magJelly.along * glideJelly.perp) : (magJelly.perp * glideJelly.along)) * hopJelly.along;
    float visW = item.drawSize * popScale * iconSx;
    float visH = item.drawSize * popScale * iconSy;

    float drawCx = item.cx;
    float drawCy = item.cy;
    float floatPx = 9.0f * dragLift;
    if (m_config.position == DockPosition::Bottom) drawCy -= floatPx;
    else if (m_config.position == DockPosition::Top) drawCy += floatPx;
    else if (m_config.position == DockPosition::Left) drawCx += floatPx;
    else drawCx -= floatPx;

    if (dragLift > 0.02f) {
        cairo_save(cr);
        cairo_translate(cr, item.cx, item.cy + (isHorizontal() ? 4.0 : 0.0));
        cairo_scale(cr, visW * 0.52, visH * 0.24);
        cairo_pattern_t *sh = cairo_pattern_create_radial(0, 0, 0.1, 0, 0, 1.0);
        cairo_pattern_add_color_stop_rgba(sh, 0.0, 0.0, 0.0, 0.0, 0.42 * std::clamp(dragLift, 0.0f, 1.0f) * itemAlpha);
        cairo_pattern_add_color_stop_rgba(sh, 1.0, 0.0, 0.0, 0.0, 0.0);
        cairo_set_source(cr, sh);
        cairo_arc(cr, 0, 0, 1.0, 0, 2 * M_PI);
        cairo_fill(cr);
        cairo_pattern_destroy(sh);
        cairo_restore(cr);
    }

    if (auto *icon = getDockIconSurface(item)) {
        if (auto *art = iconArt(icon)) {
            const double width = visW * iconFill, height = visH * iconFill;
            // Keep both paints local. An integer clip avoids rasterizing a mask
            // for fractional coordinates on every animated frame.
            auto paint = [&](cairo_surface_t *surface, double cx, double cy, double span,
                             double alpha, cairo_filter_t filter) {
                const double sx = width / span, sy = height / span;
                const double x = drawCx - cx * sx, y = drawCy - cy * sy;
                const double left = std::floor(x) - 1, top = std::floor(y) - 1;
                cairo_save(cr);
                cairo_rectangle(cr, left, top,
                                std::ceil(x + cairo_image_surface_get_width(surface) * sx) + 1 - left,
                                std::ceil(y + cairo_image_surface_get_height(surface) * sy) + 1 - top);
                cairo_clip(cr);
                cairo_translate(cr, x, y);
                cairo_scale(cr, sx, sy);
                cairo_set_source_surface(cr, surface, 0, 0);
                cairo_pattern_set_filter(cairo_get_source(cr), filter);
                cairo_paint_with_alpha(cr, alpha);
                cairo_restore(cr);
            };
            paint(icon, art->centerX, art->centerY, art->span, itemAlpha,
                  m_animating ? CAIRO_FILTER_GOOD : CAIRO_FILTER_BEST);
            if (item.hoverBloom.val > 0.015f) {
                if (auto *light = art->highlights(icon)) {
                    const double core = cairo_image_surface_get_width(light) * 0.5;
                    paint(light, core, core, core, itemAlpha * item.hoverBloom.val * 0.72, CAIRO_FILTER_BILINEAR);
                }
            }
        }
    }

    if (m_config.show_indicators && item.runningGlow > 0.01f) {
        double runA = std::clamp(double(item.runningGlow), 0.0, 1.0) * (1.0 - 0.65 * std::clamp(double(dragLift), 0.0, 1.0));
        double glowRaw = std::max(0.0, double(item.activeGlowSpring.val));
        double glow = std::clamp(glowRaw, 0.0, 1.0);
        double dim = std::clamp(double(item.minDim), 0.0, 1.0);

        const double inset = (m_config.padding_y + m_restIconSize * (1 - iconFill) * 0.5) * 0.5;
        double dotX = item.cx;
        double dotY = item.cy;
        if (m_config.position == DockPosition::Bottom) dotY = m_pillY + m_pillH - inset;
        else if (m_config.position == DockPosition::Top) dotY = m_pillY + inset;
        else if (m_config.position == DockPosition::Left) dotX = m_pillX + inset;
        else dotX = m_pillX + m_pillW - inset;

        int winCount = static_cast<int>(item.windowUuids.size());
        int dotCount = std::clamp(winCount, 1, 3);
        double thickness = (3.4 - 0.5 * dim + 0.5 * glow) * (0.65 + 0.35 * runA);
        double baseAlpha = 0.74 - 0.34 * dim;
        double dotAlpha = baseAlpha + (0.98 - baseAlpha) * glow;

        double ir = 1.0, ig = 1.0, ib = 1.0;
        if (item.demandsAttention && !item.active) {
            double seconds = std::chrono::duration<double>(m_lastFrameTime.time_since_epoch()).count();
            double pulse = 0.5 + 0.5 * std::sin(seconds * 5.2);
            ir = 1.0;
            ig = 0.62 + 0.34 * pulse;
            ib = 0.28 + 0.40 * pulse;
            dotAlpha = std::max(dotAlpha, 0.72 + 0.26 * pulse);
        }

        if (dotCount <= 1) {
            double length = thickness + 6.5 * glowRaw;
            double wPill = isHorizontal() ? length : thickness;
            double hPill = isHorizontal() ? thickness : length;
            drawRoundedRect(cr, dotX - wPill * 0.5, dotY - hPill * 0.5, wPill, hPill, thickness * 0.5);
            cairo_set_source_rgba(cr, ir, ig, ib, dotAlpha * runA * itemAlpha);
            cairo_fill(cr);
        } else {
            double dSize = std::max(2.6, thickness * 0.92);
            double gap = 2.6;
            double centerLen = dSize + 3.4 * glowRaw;
            double totalSpan = (dotCount - 1) * (dSize + gap) + centerLen;
            double cursor = -totalSpan * 0.5;
            for (int k = 0; k < dotCount; ++k) {
                bool isCenter = (k == dotCount / 2);
                double segLen = isCenter ? centerLen : dSize;
                double segAlpha = isCenter ? dotAlpha : (dotAlpha * (0.62 + 0.20 * glow));
                double ox = isHorizontal() ? (dotX + cursor + segLen * 0.5) : dotX;
                double oy = isHorizontal() ? dotY : (dotY + cursor + segLen * 0.5);
                double wPill = isHorizontal() ? segLen : dSize;
                double hPill = isHorizontal() ? dSize : segLen;
                drawRoundedRect(cr, ox - wPill * 0.5, oy - hPill * 0.5, wPill, hPill, dSize * 0.5);
                cairo_set_source_rgba(cr, ir, ig, ib, segAlpha * runA * itemAlpha);
                cairo_fill(cr);
                cursor += segLen + gap;
            }
        }
    }
}

void DockApp::renderTooltip(cairo_t *cr, float visAlpha, bool drawFallbackPill) {
    int tipIdx = (m_hoveredIdx >= 0) ? m_hoveredIdx : findItemIndexById(m_lastTooltipId);
    if (m_tooltipAlpha <= 0.015f || m_tooltipText.empty() ||
        tipIdx < 0 || tipIdx >= static_cast<int>(m_items.size())) {
        m_tooltipW = 0.0f;
        m_tooltipH = 0.0f;
        return;
    }

    if (m_tooltipText != m_measuredTooltipText) {
        measurePangoText(cr, m_tooltipText.c_str(), "Adwaita Sans Medium 9.5", m_measuredTooltipW, m_measuredTooltipH);
        m_measuredTooltipText = m_tooltipText;
    }
    int tw = m_measuredTooltipW;
    int th = m_measuredTooltipH;

    float exactW = static_cast<float>(tw + 20.0);
    m_tooltipTargetW = exactW;
    if (m_tooltipWSpring.val < 0.0f) m_tooltipWSpring.snap(exactW);
    if (std::abs(m_tooltipWSpring.val - exactW) > 0.5f) {
        m_animating = true;
    }

    float pop = m_tooltipSlideSpring.val;
    float popScale = std::clamp(0.84f + 0.16f * pop, 0.72f, 1.08f);
    JellyScale glideJelly = computeJellyScale(m_tooltipCxSpring.vel, 0.00028f, 0.14f);
    JellyScale popJelly = computeSignedJellyScale(m_tooltipSlideSpring.vel, 0.015f, 0.06f);
    float tipSx = popScale * (isHorizontal() ? (glideJelly.along * popJelly.perp) : (glideJelly.perp * popJelly.along));
    float tipSy = popScale * (isHorizontal() ? (glideJelly.perp * popJelly.along) : (glideJelly.along * popJelly.perp));

    float baseW = std::max(24.0f, m_tooltipWSpring.val);
    float baseH = static_cast<float>(th + 10.0);
    m_tooltipW = baseW * tipSx;
    m_tooltipH = baseH * tipSy;
    const auto &hov = m_items[tipIdx];

    float slideDist = (1.0f - pop) * 14.0f;

    if (m_config.position == DockPosition::Bottom) {
        float anchorCx = (m_tooltipCxSpring.val >= 0.0f) ? m_tooltipCxSpring.val : hov.cx;
        m_tooltipX = std::clamp(anchorCx - m_tooltipW * 0.5f, 4.0f, m_surfaceW - m_tooltipW - 4.0f);
        float anchorBottom = (m_tooltipYSpring.val >= 0.0f) ? m_tooltipYSpring.val : (hov.cy - hov.drawSize * 0.5f - 10.0f);
        float restingY = std::max(4.0f, anchorBottom - m_tooltipH);
        m_tooltipY = restingY + slideDist;
    } else if (m_config.position == DockPosition::Top) {
        float anchorCx = (m_tooltipCxSpring.val >= 0.0f) ? m_tooltipCxSpring.val : hov.cx;
        m_tooltipX = std::clamp(anchorCx - m_tooltipW * 0.5f, 4.0f, m_surfaceW - m_tooltipW - 4.0f);
        float anchorTop = (m_tooltipYSpring.val >= 0.0f) ? m_tooltipYSpring.val : (hov.cy + hov.drawSize * 0.5f + 10.0f);
        float restingY = std::min(m_surfaceH - m_tooltipH - 4.0f, anchorTop);
        m_tooltipY = restingY - slideDist;
    } else if (m_config.position == DockPosition::Left) {
        float anchorX = (m_tooltipYSpring.val >= 0.0f) ? m_tooltipYSpring.val : (hov.cx + hov.drawSize * 0.5f + 10.0f);
        float restingX = std::min(m_surfaceW - m_tooltipW - 4.0f, anchorX);
        m_tooltipX = restingX - slideDist;
        float anchorCy = (m_tooltipCxSpring.val >= 0.0f) ? m_tooltipCxSpring.val : hov.cy;
        m_tooltipY = std::clamp(anchorCy - m_tooltipH * 0.5f, 4.0f, m_surfaceH - m_tooltipH - 4.0f);
    } else {
        float anchorX = (m_tooltipYSpring.val >= 0.0f) ? m_tooltipYSpring.val : (hov.cx - hov.drawSize * 0.5f - 10.0f);
        float restingX = std::max(4.0f, anchorX - m_tooltipW);
        m_tooltipX = restingX + slideDist;
        float anchorCy = (m_tooltipCxSpring.val >= 0.0f) ? m_tooltipCxSpring.val : hov.cy;
        m_tooltipY = std::clamp(anchorCy - m_tooltipH * 0.5f, 4.0f, m_surfaceH - m_tooltipH - 4.0f);
    }

    if (drawFallbackPill) {
        drawRoundedRect(cr, m_tooltipX, m_tooltipY, m_tooltipW, m_tooltipH, 8.0);
        cairo_set_source_rgba(cr, 0.11, 0.11, 0.12, 0.90 * m_tooltipAlpha * visAlpha);
        cairo_fill_preserve(cr);
        cairo_set_source_rgba(cr, 1, 1, 1, 0.12 * m_tooltipAlpha * visAlpha);
        cairo_set_line_width(cr, 1.0);
        cairo_stroke(cr);
    }

    cairo_save(cr);
    drawRoundedRect(cr, m_tooltipX + 2.0, m_tooltipY, std::max(1.0f, m_tooltipW - 4.0f), m_tooltipH, 7.0);
    cairo_clip(cr);
    double textX = m_tooltipX + (m_tooltipW - tw) * 0.5;
    double textY = m_tooltipY + (m_tooltipH - th) * 0.5;
    drawPangoText(cr, m_tooltipText.c_str(), textX, textY + 1.0,
                  "Adwaita Sans Medium 9.5", 0.0, 0.0, 0.0, 0.45 * m_tooltipAlpha * visAlpha);
    drawPangoText(cr, m_tooltipText.c_str(), textX, textY,
                  "Adwaita Sans Medium 9.5", 0.96, 0.96, 0.98, 0.96 * m_tooltipAlpha * visAlpha);
    cairo_restore(cr);
}

void DockApp::renderContextMenu(cairo_t *cr, float visAlpha, bool drawFallbackPill) {
    if (!m_menuOpen || m_menuAlpha <= 0.01f) {
        m_menuDrawW = 0.0f;
        m_menuDrawH = 0.0f;
        return;
    }

    double ma = std::clamp(double(m_menuAlpha), 0.0, 1.0) * visAlpha;
    float ms = m_menuSpring.val;
    float baseScale = std::clamp(0.86f + 0.14f * ms, 0.74f, 1.08f);
    JellyScale mJelly = computeSignedJellyScale(m_menuSpring.vel, 0.016f, 0.06f);
    m_menuDrawScaleX = baseScale * (isHorizontal() ? mJelly.perp : mJelly.along);
    m_menuDrawScaleY = baseScale * (isHorizontal() ? mJelly.along : mJelly.perp);
    m_menuDrawW = float(m_menuW) * m_menuDrawScaleX;
    m_menuDrawH = float(m_menuH) * m_menuDrawScaleY;

    float mSlide = (1.0f - ms) * 10.0f;
    m_menuDrawX = float(m_menuX) + (float(m_menuW) - m_menuDrawW) * 0.5f;
    m_menuDrawY = float(m_menuY) + (float(m_menuH) - m_menuDrawH) * 0.5f;
    if (m_config.position == DockPosition::Bottom) m_menuDrawY += mSlide;
    else if (m_config.position == DockPosition::Top) m_menuDrawY -= mSlide;
    else if (m_config.position == DockPosition::Left) m_menuDrawX -= mSlide;
    else m_menuDrawX += mSlide;

    cairo_save(cr);
    cairo_translate(cr, m_menuDrawX + m_menuDrawW * 0.5, m_menuDrawY + m_menuDrawH * 0.5);
    cairo_scale(cr, m_menuDrawScaleX, m_menuDrawScaleY);
    cairo_translate(cr, -m_menuW * 0.5, -m_menuH * 0.5);

    double menuR = std::min(double(m_config.corner_radius), 18.0);
    drawRoundedRect(cr, 0.0, 0.0, m_menuW, m_menuH, menuR);
    if (drawFallbackPill) {
        cairo_set_source_rgba(cr, m_config.tint_r * 0.20, m_config.tint_g * 0.21, m_config.tint_b * 0.24,
                              (0.56 + m_config.tint_a * 0.35) * ma);
        cairo_fill_preserve(cr);
    }
    cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.14 * ma);
    cairo_set_line_width(cr, 1.0);
    cairo_stroke(cr);

    if (m_menuHoverAlpha > 0.01f && m_menuHoverYSpring.val >= 0.0f) {
        bool isKill = (m_menuHover >= 0 && m_menuHover < static_cast<int>(m_menuItems.size()) &&
                       m_menuItems[m_menuHover].action == 4);
        JellyScale hJelly = computeJellyScale(m_menuHoverYSpring.vel, 0.00032f, 0.14f);
        double hw = (m_menuW - 10.0) * hJelly.perp;
        double hh = (kMenuRowH - 2.0) * hJelly.along;
        double hx = (m_menuW - hw) * 0.5;
        double hy = double(m_menuHoverYSpring.val) + ((kMenuRowH - 2.0) - hh) * 0.5;
        drawRoundedRect(cr, hx, hy, hw, hh, 6.0);
        if (isKill) cairo_set_source_rgba(cr, 0.90, 0.32, 0.32, 0.28 * ma * m_menuHoverAlpha);
        else cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.16 * ma * m_menuHoverAlpha);
        cairo_fill(cr);
    }

    double curY = kMenuPadY;
    for (size_t i = 0; i < m_menuItems.size(); ++i) {
        if (m_menuItems[i].separatorBefore) {
            double sy = curY + kMenuSepH * 0.5;
            cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.12 * ma);
            cairo_set_line_width(cr, 1.0);
            cairo_move_to(cr, 12.0, sy);
            cairo_line_to(cr, m_menuW - 12.0, sy);
            cairo_stroke(cr);
            curY += kMenuSepH;
        }
        bool isKill = (m_menuItems[i].action == 4);
        drawPangoText(cr, m_menuItems[i].label.c_str(), 13.0, curY + 6.5,
                      "Adwaita Sans 9.5", 0.0, 0.0, 0.0, 0.45 * ma);
        if (isKill) {
            drawPangoText(cr, m_menuItems[i].label.c_str(), 13.0, curY + 5.5,
                          "Adwaita Sans 9.5", 0.98, 0.72, 0.72, 0.98 * ma);
        } else {
            drawPangoText(cr, m_menuItems[i].label.c_str(), 13.0, curY + 5.5,
                          "Adwaita Sans 9.5", 0.96, 0.97, 0.99, 0.98 * ma);
        }
        curY += kMenuRowH;
    }
    cairo_restore(cr);
}

void DockApp::renderUiToCairo(bool drawFallbackPill) {
    if (!m_uiSurface || m_uiSurfW != m_surfaceW || m_uiSurfH != m_surfaceH) {
        if (m_uiSurface) cairo_surface_destroy(m_uiSurface);
        m_uiSurface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, m_surfaceW, m_surfaceH);
        m_uiSurfW = m_surfaceW;
        m_uiSurfH = m_surfaceH;
    }

    cairo_t *cr = cairo_create(m_uiSurface);
    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    cairo_set_source_rgba(cr, 0, 0, 0, 0);
    cairo_paint(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_OVER);

    const float visAlpha = visibilityOpacity(m_visibility);
    if (visAlpha > 0.01f) {
        if (drawFallbackPill) renderFallbackPill(cr, visAlpha);

        if (m_separatorPos > 0.0f && m_separatorAlpha > 0.01f) {
            cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.24 * m_separatorAlpha * visAlpha);
            cairo_set_line_width(cr, 1.0);
            const double half = m_restIconSize * iconFill * 0.43;
            const double center = isHorizontal() ? m_pillY + m_pillH * 0.5 : m_pillX + m_pillW * 0.5;
            if (isHorizontal()) {
                cairo_move_to(cr, m_separatorPos, center - half);
                cairo_line_to(cr, m_separatorPos, center + half);
            } else {
                cairo_move_to(cr, center - half, m_separatorPos);
                cairo_line_to(cr, center + half, m_separatorPos);
            }
            cairo_stroke(cr);
        }

        int topDragIdx = -1;
        for (size_t i = 0; i < m_items.size(); ++i) {
            if (!m_lastDraggedId.empty() && m_items[i].id == m_lastDraggedId &&
                (m_dragging || m_dragLiftSpring.val > 0.01f)) {
                topDragIdx = static_cast<int>(i);
                continue;
            }
            renderDockItem(cr, m_items[i], visAlpha);
        }
        if (topDragIdx >= 0 && topDragIdx < static_cast<int>(m_items.size())) {
            renderDockItem(cr, m_items[topDragIdx], visAlpha);
        }

        renderTooltip(cr, visAlpha, drawFallbackPill);
        renderContextMenu(cr, visAlpha, drawFallbackPill);
    }

    cairo_destroy(cr);
    cairo_surface_flush(m_uiSurface);
    m_glassRenderer.uploadUiBgraPremul(
        cairo_image_surface_get_data(m_uiSurface), m_uiSurfW, m_uiSurfH);
    m_uiDirty = false;
}

void DockApp::render() {
    if (!m_configured || !m_surface || !m_glassRenderer.isReady()) return;

    auto now = std::chrono::steady_clock::now();
    float dt = std::chrono::duration<float>(now - m_lastFrameTime).count();
    m_lastFrameTime = now;

    updateAnimations(dt);
    updateMinimizedGeometries();
    bool inputChanged = updateInputRegion();

    // When dock is completely hidden (auto-hide / maximized / fullscreen), stop all GPU work!
    const bool hiddenNow = isDockHidden();
    m_backdrop.setDockPaused(hiddenNow);
    if (hiddenNow) {
        if (m_hiddenCleared) {
            // CRITICAL: Still commit pending input-region transitions (e.g. fullscreen <-> maximized)!
            if (inputChanged) {
                wl_surface_commit(m_surface);
                if (m_display) wl_display_flush(m_display);
            }
            m_needsRedraw = false;
            return;
        }
        m_hiddenCleared = true;
        updateBackdropOverlayWindow();
        renderUiToCairo(false);
        m_lastUiHadFallback = false;
        m_uiDirty = true;
        GlassStateSnapshot emptySnap = buildGlassSnapshot();
        syncGlassState(emptySnap);
        if (!m_glassRenderer.renderFrame(emptySnap, nullptr, 0, false)) requestRestart();
        m_needsRedraw = false;
        return;
    }
    if (m_hiddenCleared) {
        m_hiddenCleared = false;
        updateBackdropOverlayWindow();
    }

    int bw = 0, bh = 0;
    if (m_backdrop.copyLatestFrame(m_backdropCopy, bw, bh, m_backdropGen)) {
        m_glassRenderer.uploadBackdropRgba(m_backdropCopy.data(), bw, bh);
    }

    const bool useBuiltinGlass = !m_kwinGlassActive && m_config.glass_enabled && m_glassRenderer.hasBackdrop();
    const bool needFallback = !m_kwinGlassActive && !useBuiltinGlass;

    if (m_uiDirty || !m_uiSurface || m_uiSurfW != m_surfaceW || m_uiSurfH != m_surfaceH ||
        (needFallback != m_lastUiHadFallback)) {
        renderUiToCairo(needFallback);
        m_lastUiHadFallback = needFallback;
    }

    GlassStateSnapshot snap = buildGlassSnapshot();
    syncGlassState(snap);

    const float visAlpha = visibilityOpacity(m_visibility);
    GlassPillDraw pills[3];
    int pillCount = 0;
    if (useBuiltinGlass && visAlpha > 0.01f) {
        if (m_pillW > 4.0f && m_pillH > 4.0f) {
            float snow = m_config.snow_enabled ? 1.0f : 0.0f;
            pills[pillCount++] = {m_pillX, m_pillY, m_pillW, m_pillH, m_config.corner_radius, visAlpha, snow};
        }
        if (m_tooltipAlpha > 0.02f && m_tooltipW > 4.0f && m_tooltipH > 4.0f) {
            pills[pillCount++] = {m_tooltipX, m_tooltipY, m_tooltipW, m_tooltipH, 8.0f, m_tooltipAlpha * visAlpha, 0.0f};
        }
        if (m_menuOpen && m_menuAlpha > 0.01f && m_menuDrawW > 4.0f && m_menuDrawH > 4.0f) {
            float menuR = std::min(m_config.corner_radius, 18.0f);
            pills[pillCount++] = {m_menuDrawX, m_menuDrawY, m_menuDrawW, m_menuDrawH, menuR, m_menuAlpha * visAlpha, 0.0f};
        }
    }

    // Arm wl_surface_frame BEFORE vkQueuePresentKHR so the callback attaches atomically to this commit!
    if (m_animating) {
        requestFrame(false);
    }

    if (!m_glassRenderer.renderFrame(snap, pills, pillCount, useBuiltinGlass)) requestRestart();
    m_needsRedraw = false;
}

void DockApp::requestFrame(bool commit) {
    if (!m_surface || m_frameCallback) return;
    m_frameCallback = wl_surface_frame(m_surface);
    m_frameCallbackTime = std::chrono::steady_clock::now();
    wl_callback_add_listener(m_frameCallback, &kFrameListener, this);
    if (commit) wl_surface_commit(m_surface);
}

void DockApp::wakeRender() {
    m_uiDirty = true;
    m_needsRedraw = true;
    if (!m_configured || !m_surface) return;

    // Recover immediately if a previous wl_surface_frame callback was throttled/stalled
    // during fullscreen direct-scanout!
    if (m_frameCallback) {
        auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - m_frameCallbackTime).count();
        if (elapsedMs >= 80) {
            wl_callback_destroy(m_frameCallback);
            m_frameCallback = nullptr;
            render();
            return;
        }
        return;
    }

    // If waking from completely hidden, render immediately so the reveal starts with zero latency
    if (m_hiddenCleared) {
        render();
        return;
    }
    requestFrame();
}

void DockApp::onFrameDone() {
    if (m_frameCallback) {
        wl_callback_destroy(m_frameCallback);
        m_frameCallback = nullptr;
    }
    if (m_needsRedraw || m_animating) {
        render();
    }
}


} // namespace liquiddock
