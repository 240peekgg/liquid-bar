#include "core/dock_app.h"
#include "render/dock_cairo_helpers.h"

#include <algorithm>
#include <cmath>

namespace liquiddock {

bool DockApp::pointerInIconBand() const {
    const float cursorCross = isHorizontal() ? float(m_mouseY) : float(m_mouseX);
    const bool hoverActive = m_pointerInsideDock && !m_menuOpen && !m_dragging && m_visibility > 0.25f;

    bool inCrossBand = false;
    if (hoverActive && m_restPillW > 4.0f && m_restPillH > 4.0f) {
        float magHead = m_config.icon_size * std::max(0.0f, m_config.magnification - 1.0f) + 14.0f;
        switch (m_config.position) {
            case DockPosition::Bottom:
                inCrossBand = (cursorCross >= m_pillY - magHead && cursorCross <= float(m_surfaceH));
                break;
            case DockPosition::Top:
                inCrossBand = (cursorCross >= 0.0f && cursorCross <= m_pillY + m_pillH + magHead);
                break;
            case DockPosition::Left:
                inCrossBand = (cursorCross >= 0.0f && cursorCross <= m_pillX + m_pillW + magHead);
                break;
            case DockPosition::Right:
                inCrossBand = (cursorCross >= m_pillX - magHead && cursorCross <= float(m_surfaceW));
                break;
        }
    }

    return inCrossBand;
}

// Input can arrive in batches between frames. Hit-test the displayed centers
// at the latest pointer position, independently of the tooltip animation.
int DockApp::itemUnderPointer() const {
    if (!pointerInIconBand()) return -1;
    const bool horiz = isHorizontal();
    const float cursorPrimary = horiz ? float(m_mouseX) : float(m_mouseY);
    int result = -1;
    float bestDist = 1e9f;
    for (size_t i = 0; i < m_items.size(); ++i) {
        bool interactive = !m_items[i].removing && m_items[i].presenceSpring.val >= 0.35f;
        float curPrimary = horiz ? m_items[i].cx : m_items[i].cy;
        if (interactive) {
            float dPrimary = std::abs(cursorPrimary - curPrimary);
            float hitHalf = (m_items[i].drawSize + m_config.icon_spacing) * 0.56f;
            if (dPrimary <= hitHalf && dPrimary < bestDist) {
                bestDist = dPrimary;
                result = static_cast<int>(i);
            }
        }
    }
    return result;
}

void DockApp::updateAnimations(float rawDt) {
    float dt = safeAnimDt(rawDt, m_animating, m_screenRefreshHz);
    bool stillMoving = false;

    const bool menuInteractive = m_menuOpen && !m_menuClosing;
    const bool fsSuppressed = (std::chrono::steady_clock::now() < m_suppressFsHideUntil);
    const bool fullscreenHide = m_fullscreenActive && m_config.hide_on_fullscreen && !m_fullscreenPeek && !fsSuppressed;
    const bool dodgeHide = !m_fullscreenPeek && !m_dragging &&
                           dodgeEnabled() &&
                           !m_pointerInsideDock && !m_hideGraceActive && !menuInteractive &&
                           !m_launcher.isOpen() && !m_preview.isOpen();
    const bool shouldHide = fullscreenHide || dodgeHide;

    // Elastic iOS 26/27 Liquid Glass spring for dock reveal & crisp settle for hide
    // Tight settle thresholds keep the full bounce visible while sleeping promptly once sub-pixel!
    float targetVis = shouldHide ? 0.0f : 1.0f;
    if (shouldHide) {
        m_visSpring.step(targetVis, fullscreenHide ? 0.24f : 0.28f, 0.92f, dt, 0.004f, 0.025f, stillMoving);
    } else {
        m_visSpring.step(targetVis, 0.40f, 0.58f, dt, 0.003f, 0.025f, stillMoving);
    }
    m_visibility = std::clamp(m_visSpring.val, 0.0f, 1.0f);

    // Elastic context menu spring + jelly hover droplet
    if (menuInteractive) {
        m_menuSpring.step(1.0f, 0.30f, 0.56f, dt, 0.004f, 0.03f, stillMoving);
        m_menuAlpha = expApproach(m_menuAlpha, 1.0f, 24.0f, dt, 0.008f, stillMoving);
    } else if (m_menuOpen) {
        m_menuSpring.step(0.0f, 0.22f, 0.92f, dt, 0.006f, 0.03f, stillMoving);
        m_menuAlpha = expApproach(m_menuAlpha, 0.0f, 26.0f, dt, 0.008f, stillMoving);
    }
    if (m_menuClosing && m_menuAlpha <= 0.008f && m_menuSpring.val <= 0.04f) {
        m_menuOpen = false;
        m_menuClosing = false;
        m_menuTargetId.clear();
        m_menuSpring.snap(0.0f);
        m_menuAlpha = 0.0f;
        m_menuHoverAlpha = 0.0f;
    }
    if (menuInteractive && m_pointerInsideDock) m_menuHover = menuItemAt(m_mouseX, m_mouseY);
    if (menuInteractive && m_menuHover >= 0 && m_menuHover < static_cast<int>(m_menuItems.size())) {
        float targetHY = static_cast<float>(kMenuPadY);
        for (int i = 0; i <= m_menuHover; ++i) {
            if (m_menuItems[i].separatorBefore) targetHY += static_cast<float>(kMenuSepH);
            if (i < m_menuHover) targetHY += static_cast<float>(kMenuRowH);
        }
        if (m_menuHoverYSpring.val < 0.0f || m_menuHoverAlpha < 0.05f) {
            m_menuHoverYSpring.snap(targetHY);
        } else {
            m_menuHoverYSpring.step(targetHY, 0.22f, 0.56f, dt, 0.40f, 3.0f, stillMoving);
        }
        m_menuHoverAlpha = expApproach(m_menuHoverAlpha, 1.0f, 24.0f, dt, 0.01f, stillMoving);
    } else {
        m_menuHoverAlpha = expApproach(m_menuHoverAlpha, 0.0f, 24.0f, dt, 0.01f, stillMoving);
    }

    // Spring-driven item add/remove, squishy press, and elastic active indicator
    bool pruned = false;
    bool anyAttention = false;
    for (auto &item : m_items) {
        if (item.removing) {
            item.presenceSpring.step(0.0f, 0.26f, 0.92f, dt, 0.005f, 0.025f, stillMoving);
        } else {
            item.presenceSpring.step(1.0f, 0.36f, 0.58f, dt, 0.004f, 0.025f, stillMoving);
        }

        float targetRun = (!item.windowUuids.empty() && !item.removing) ? 1.0f : 0.0f;
        item.runningGlow = expApproach(item.runningGlow, targetRun, 14.0f, dt, 0.01f, stillMoving);

        float targetGlow = (item.active && !item.removing) ? 1.0f : 0.0f;
        item.activeGlowSpring.step(targetGlow, 0.28f, 0.58f, dt, 0.008f, 0.04f, stillMoving);

        float targetMinDim = (item.minimizedOnly && !item.active && !item.removing) ? 1.0f : 0.0f;
        item.minDim = expApproach(item.minDim, targetMinDim, 12.0f, dt, 0.01f, stillMoving);

        // Underdamped squishy press & elastic jelly rebound on release!
        float targetPress = (!m_pressedId.empty() && item.id == m_pressedId && !item.removing) ? 1.0f : 0.0f;
        item.pressSpring.step(targetPress, targetPress > 0.5f ? 0.16f : 0.26f,
                              targetPress > 0.5f ? 0.72f : 0.46f, dt, 0.005f, 0.035f, stillMoving);

        // Buttery elastic reorder glide for swapped neighbors & dropped icon snap-in!
        if (!m_dragging || item.id != m_draggedId) {
            item.offsetSpring.step(0.0f, 0.28f, 0.60f, dt, 0.25f, 2.5f, stillMoving);
        }

        if (item.demandsAttention && !item.removing && !item.active && m_visibility > 0.05f) {
            anyAttention = true;
        }
    }
    m_dragLiftSpring.step(m_dragging ? 1.0f : 0.0f, m_dragging ? 0.24f : 0.26f,
                          m_dragging ? 0.56f : 0.68f, dt, 0.004f, 0.025f, stillMoving);
    if (!m_dragging && m_dragLiftSpring.val <= 0.005f) {
        m_lastDraggedId.clear();
    }
    if (m_dragging) {
        stillMoving |= updateDragReorder(dt);
    }
    // Never keep the dock spinning at 240Hz indefinitely just for an unread badge pulse;
    // the periodic 500ms timer ticks the subtle attention pulse with ~0% CPU instead!
    m_hasAttentionItem = anyAttention;

    for (size_t i = 0; i < m_items.size(); ) {
        if (m_items[i].removing && m_items[i].presenceSpring.val <= 0.005f) {
            if (m_lastTooltipId == m_items[i].id) {
                m_lastTooltipId.clear();
            }
            m_items.erase(m_items.begin() + static_cast<ptrdiff_t>(i));
            pruned = true;
        } else {
            ++i;
        }
    }
    if (pruned) {
        m_uiDirty = true;
    }

    const bool horiz = isHorizontal();
    const float cursorPrimary = horiz ? float(m_mouseX) : float(m_mouseY);
    const bool inCrossBand = pointerInIconBand();
    for (size_t i = 0; i < m_items.size(); ++i) {
        bool interactive = !m_items[i].removing && m_items[i].presenceSpring.val >= 0.35f;
        float restPrimary = horiz ? m_items[i].restCx : m_items[i].restCy;
        float targetScale = 1.0f;

        if (inCrossBand && interactive && m_config.magnification > 1.005f) {
            targetScale = computeMagnificationScale(
                cursorPrimary, restPrimary, m_config.magnification, m_config.magnification_radius);
        }

        // Lively buoyant spring magnification (iOS/macOS glass bead elasticity!)
        m_items[i].scaleSpring.step(targetScale, 0.26f, 0.58f, dt, 0.0025f, 0.03f, stillMoving);

        if (m_items[i].bouncePhase > 0.0f) {
            m_items[i].bouncePhase = std::max(0.0f, m_items[i].bouncePhase - dt * 1.40f);
            stillMoving = true;
        }
    }

    // Step elastic pill primary span spring (drives Liquid Glass pill breathing & cross-axis jelly squish!)
    float desiredPillPrimary = 0.0f;
    {
        int sepAfterIdx = -1;
        float unpinnedP = 0.0f;
        for (size_t i = 0; i < m_items.size(); ++i) {
            float p = std::clamp(m_items[i].presenceSpring.val, 0.0f, 1.0f);
            if (!m_items[i].pinned) unpinnedP = std::max(unpinnedP, p);
            if (sepAfterIdx < 0 && i + 1 < m_items.size() && m_items[i].pinned && !m_items[i + 1].pinned) {
                sepAfterIdx = static_cast<int>(i);
            }
        }
        float sepGap = (sepAfterIdx >= 0) ? (14.0f * unpinnedP) : 0.0f;
        for (size_t i = 0; i < m_items.size(); ++i) {
            float p = std::clamp(m_items[i].presenceSpring.val, 0.0f, 1.0f);
            float s = std::max(0.75f, m_items[i].scaleSpring.val);
            desiredPillPrimary += (m_config.icon_size * s) * p;
            if (i > 0) desiredPillPrimary += m_config.icon_spacing * p;
        }
        desiredPillPrimary += sepGap + m_config.padding_x * 2.0f;
    }
    if (m_pillSpanSpring.val <= 1.0f) {
        m_pillSpanSpring.snap(desiredPillPrimary);
    } else {
        m_pillSpanSpring.step(desiredPillPrimary, 0.32f, 0.58f, dt, 0.35f, 2.5f, stillMoving);
    }

    // Recompute layout immediately so tooltip tracking uses current-frame coordinates (zero 1-frame lag!)
    computeLayout();

    m_hoveredIdx = itemUnderPointer();
    if (m_hoveredIdx < 0 || m_items[m_hoveredIdx].id != m_previewDismissedId) {
        m_previewDismissedId.clear();
    }

    // Manage multi-window hover preview trigger (550ms intentional hover; instant switch when already open)
    if (m_hoveredIdx >= 0 && m_hoveredIdx < static_cast<int>(m_items.size()) &&
        m_pressedId.empty() && m_previewDismissedId.empty() && !m_launcher.isOpen() && m_visibility > 0.55f &&
        !m_items[m_hoveredIdx].isLauncher && m_items[m_hoveredIdx].windowUuids.size() >= 2) {
        const std::string &hovId = m_items[m_hoveredIdx].id;
        disarmPreviewCloseTimer();
        if (m_preview.isOpen()) {
            if (m_preview.appId() != hovId || m_preview.isClosing()) {
                disarmPreviewOpenTimer();
                openPreviewForItem(m_hoveredIdx);
            }
        } else if (m_previewPendingId != hovId) {
            armPreviewOpenTimer(hovId);
        }
    } else {
        if (!m_previewPendingId.empty()) {
            disarmPreviewOpenTimer();
        }
        if (m_preview.isOpen() && !m_preview.isClosing() && !m_pointerInsidePreview && !m_previewCloseArmed) {
            armPreviewCloseTimer(260);
        }
    }

    updateTooltipTracking(dt, stillMoving);

    if (stillMoving || m_animating) m_uiDirty = true;
    m_animating = stillMoving;
}

void DockApp::updateTooltipTracking(float dt, bool &stillMoving) {
    const bool menuInteractive = m_menuOpen && !m_menuClosing;
    const bool previewSuppressesTip =
        m_preview.isOpen() && !m_preview.isClosing() &&
        m_hoveredIdx >= 0 && m_hoveredIdx < static_cast<int>(m_items.size()) &&
        m_items[m_hoveredIdx].id == m_preview.appId();
    float targetTip = (m_config.show_tooltips && m_hoveredIdx >= 0 && !menuInteractive && !m_launcher.isOpen() &&
                       !previewSuppressesTip && m_visibility > 0.45f) ? 1.0f : 0.0f;

    if (m_hoveredIdx >= 0 && m_hoveredIdx < static_cast<int>(m_items.size())) {
        const auto &hov = m_items[m_hoveredIdx];
        const float base = m_config.icon_size;
        const float p = std::clamp(hov.presenceSpring.val, 0.0f, 1.0f);
        const float restingLift = (hov.drawSize - base) * 0.46f * p;
        float baseCenterY = m_pillY + m_pillH * 0.5f;
        float baseCenterX = m_pillX + m_pillW * 0.5f;

        float targetAnchorPrimary = isHorizontal() ? hov.cx : hov.cy;
        float targetCross = 0.0f;
        if (m_config.position == DockPosition::Bottom) {
            float steadyCy = baseCenterY - restingLift;
            targetCross = std::max(4.0f, steadyCy - hov.drawSize * 0.5f - 10.0f);
        } else if (m_config.position == DockPosition::Top) {
            float steadyCy = baseCenterY + restingLift;
            targetCross = steadyCy + hov.drawSize * 0.5f + 10.0f;
        } else if (m_config.position == DockPosition::Left) {
            float steadyCx = baseCenterX + restingLift;
            targetCross = steadyCx + hov.drawSize * 0.5f + 10.0f;
        } else {
            float steadyCx = baseCenterX - restingLift;
            targetCross = std::max(4.0f, steadyCx - hov.drawSize * 0.5f - 10.0f);
        }

        if (hov.id != m_lastTooltipId) {
            if (m_tooltipAlpha < 0.08f || m_tooltipCxSpring.val < 0.0f) {
                m_tooltipCxSpring.snap(targetAnchorPrimary);
                m_tooltipYSpring.snap(targetCross);
                m_tooltipWSpring.snap(-1.0f);
                m_tooltipSlideSpring.snap(0.0f);
                m_tooltipSlideSpring.vel = 1.6f;
            }
            m_lastTooltipId = hov.id;
        }
        m_tooltipText = hov.label;
        m_tooltipCxSpring.step(targetAnchorPrimary, 0.24f, 0.58f, dt, 0.40f, 3.5f, stillMoving);
        if (m_tooltipYSpring.val < 0.0f) {
            m_tooltipYSpring.snap(targetCross);
        } else {
            m_tooltipYSpring.step(targetCross, 0.26f, 0.64f, dt, 0.40f, 3.0f, stillMoving);
        }
        if (m_tooltipTargetW > 4.0f) {
            if (m_tooltipWSpring.val < 0.0f) {
                m_tooltipWSpring.snap(m_tooltipTargetW);
            } else {
                m_tooltipWSpring.step(m_tooltipTargetW, 0.28f, 0.58f, dt, 0.45f, 3.0f, stillMoving);
            }
        }
    } else if (m_tooltipAlpha <= 0.01f) {
        m_lastTooltipId.clear();
        m_tooltipCxSpring.snap(-1.0f);
        m_tooltipYSpring.snap(-1.0f);
        m_tooltipWSpring.snap(-1.0f);
    }

    float tipAlphaRate = (targetTip > m_tooltipAlpha) ? 20.0f : 24.0f;
    m_tooltipAlpha = expApproach(m_tooltipAlpha, targetTip, tipAlphaRate, dt, 0.008f, stillMoving);

    float targetSlide = (targetTip > 0.5f) ? 1.0f : 0.0f;
    if (targetSlide > 0.5f) {
        m_tooltipSlideSpring.step(1.0f, 0.30f, 0.56f, dt, 0.003f, 0.02f, stillMoving);
    } else {
        m_tooltipSlideSpring.step(0.0f, 0.22f, 0.90f, dt, 0.006f, 0.02f, stillMoving);
    }
}

void DockApp::computeLayout() {
    const bool horiz = isHorizontal();
    const float base = m_config.icon_size;
    const float spacing = m_config.icon_spacing;
    const float edgeMargin = m_config.margin_edge;

    int sepAfterIdx = -1;
    float unpinnedPresence = 0.0f;
    for (size_t i = 0; i < m_items.size(); ++i) {
        float p = std::clamp(m_items[i].presenceSpring.val, 0.0f, 1.0f);
        if (!m_items[i].pinned) {
            unpinnedPresence = std::max(unpinnedPresence, p);
        }
        if (sepAfterIdx < 0 && i + 1 < m_items.size() && m_items[i].pinned && !m_items[i + 1].pinned) {
            sepAfterIdx = static_cast<int>(i);
        }
    }
    const float sepGap = (sepAfterIdx >= 0) ? (14.0f * unpinnedPresence) : 0.0f;
    m_separatorAlpha = (sepAfterIdx >= 0) ? unpinnedPresence : 0.0f;

    float totalPrimary = 0.0f;
    float restTotalPrimary = 0.0f;
    for (size_t i = 0; i < m_items.size(); ++i) {
        float p = std::clamp(m_items[i].presenceSpring.val, 0.0f, 1.0f);
        float s = std::max(0.75f, m_items[i].scaleSpring.val);
        m_items[i].drawSize = base * s;
        totalPrimary += m_items[i].drawSize * p;
        restTotalPrimary += base * p;
        if (i > 0) {
            totalPrimary += spacing * p;
            restTotalPrimary += spacing * p;
        }
    }
    totalPrimary += sepGap;
    restTotalPrimary += sepGap;

    const float rawPillPrimary = totalPrimary + m_config.padding_x * 2.0f;
    const float springPillPrimary = (m_pillSpanSpring.val > 4.0f) ? m_pillSpanSpring.val : rawPillPrimary;
    const float restPillPrimary = restTotalPrimary + m_config.padding_x * 2.0f;
    const float pillCross = base + m_config.padding_y * 2.0f;

    // Combine real-time Liquid Glass jelly deformation from BOTH reveal spring AND width-morph spring!
    JellyScale visJelly = computeSignedJellyScale(m_visSpring.vel, 0.015f, 0.048f);
    JellyScale spanJelly = computeSignedJellyScale(m_pillSpanSpring.vel, 0.00050f, 0.052f);
    float pillPrimary = std::max({40.0f, totalPrimary + m_config.padding_x, springPillPrimary * visJelly.perp});
    float jellyCross = std::max(28.0f, pillCross * visJelly.along * spanJelly.perp);

    // m_visSpring.val naturally overshoots ~1.07 on reveal so the dock bounces smoothly past rest!
    const float hideOffset = (1.0f - m_visSpring.val) * (pillCross + edgeMargin + 18.0f);
    const float crossAdjust = (pillCross - jellyCross) * 0.5f;

    if (horiz) {
        m_pillW = pillPrimary;
        m_pillH = jellyCross;
        m_pillX = (m_surfaceW - m_pillW) * 0.5f;
        m_restPillW = restPillPrimary;
        m_restPillH = pillCross;
        m_restPillX = (m_surfaceW - m_restPillW) * 0.5f;
        if (m_config.position == DockPosition::Bottom) {
            m_restPillY = m_surfaceH - pillCross - edgeMargin;
            m_pillY = m_restPillY + crossAdjust + hideOffset;
        } else {
            m_restPillY = edgeMargin;
            m_pillY = m_restPillY + crossAdjust - hideOffset;
        }
    } else {
        m_pillW = jellyCross;
        m_pillH = pillPrimary;
        m_pillY = (m_surfaceH - m_pillH) * 0.5f;
        m_restPillW = pillCross;
        m_restPillH = restPillPrimary;
        m_restPillY = (m_surfaceH - m_restPillH) * 0.5f;
        if (m_config.position == DockPosition::Left) {
            m_restPillX = edgeMargin;
            m_pillX = m_restPillX + crossAdjust - hideOffset;
        } else {
            m_restPillX = m_surfaceW - pillCross - edgeMargin;
            m_pillX = m_restPillX + crossAdjust + hideOffset;
        }
    }

    // Center icon row inside the live pill (even when pill width springs slightly ahead/behind)
    float iconRowStart = (horiz ? (m_surfaceW - rawPillPrimary) * 0.5f : (m_surfaceH - rawPillPrimary) * 0.5f) + m_config.padding_x;
    float cursor = iconRowStart;
    float restCursor = (horiz ? m_restPillX : m_restPillY) + m_config.padding_x;
    m_separatorPos = -1.0f;

    for (size_t i = 0; i < m_items.size(); ++i) {
        float p = std::clamp(m_items[i].presenceSpring.val, 0.0f, 1.0f);
        if (i > 0) {
            cursor += spacing * p;
            restCursor += spacing * p;
        }
        float slotSpan = m_items[i].drawSize * p;
        float restSlotSpan = base * p;
        float bounce = launchBounceHeight(m_items[i].bouncePhase, base);
        float lift = (m_items[i].drawSize - base) * 0.46f * p + bounce;

        if (horiz) {
            float slotCx = cursor + slotSpan * 0.5f;
            m_items[i].cx = (m_dragging && m_items[i].id == m_draggedId)
                ? m_dragPrimaryPos
                : (slotCx + m_items[i].offsetSpring.val);
            m_items[i].restCx = restCursor + restSlotSpan * 0.5f;
            m_items[i].restCy = m_restPillY + m_restPillH * 0.5f;
            float baseCenterY = m_pillY + m_pillH * 0.5f;
            m_items[i].cy = (m_config.position == DockPosition::Bottom)
                ? (baseCenterY - lift)
                : (baseCenterY + lift);
        } else {
            float slotCy = cursor + slotSpan * 0.5f;
            m_items[i].cy = (m_dragging && m_items[i].id == m_draggedId)
                ? m_dragPrimaryPos
                : (slotCy + m_items[i].offsetSpring.val);
            m_items[i].restCy = restCursor + restSlotSpan * 0.5f;
            m_items[i].restCx = m_restPillX + m_restPillW * 0.5f;
            float baseCenterX = m_pillX + m_pillW * 0.5f;
            m_items[i].cx = (m_config.position == DockPosition::Left)
                ? (baseCenterX + lift)
                : (baseCenterX - lift);
        }

        cursor += slotSpan;
        restCursor += restSlotSpan;
        if (static_cast<int>(i) == sepAfterIdx && sepGap > 0.5f) {
            // Center the separator exactly between the last pinned icon and the first unpinned icon
            // (accounting for the icon_spacing added before item i+1!)
            float nextP = (i + 1 < m_items.size()) ? std::clamp(m_items[i + 1].presenceSpring.val, 0.0f, 1.0f) : 1.0f;
            m_separatorPos = cursor + (sepGap + spacing * nextP) * 0.5f;
            cursor += sepGap;
            restCursor += sepGap;
        }
    }
}


GlassStateSnapshot DockApp::buildGlassSnapshot() const {
    GlassStateSnapshot snap{};
    snap.pill_x = m_pillX;
    snap.pill_y = m_pillY;
    snap.pill_w = m_pillW;
    snap.pill_h = m_pillH;
    snap.tooltip_x = m_tooltipX;
    snap.tooltip_y = m_tooltipY;
    snap.tooltip_w = m_tooltipW;
    snap.tooltip_h = m_tooltipH;
    snap.tooltip_radius = 9.0f;
    snap.tooltip_alpha = m_tooltipAlpha;
    snap.corner_radius = m_config.corner_radius;
    snap.bevel_width = m_config.bevel_width;
    snap.refraction_strength = m_config.refraction_strength;
    snap.blur_radius = m_config.blur_radius;
    snap.frost = m_config.frost;
    snap.dispersion = m_config.dispersion;
    snap.tint_r = m_config.tint_r;
    snap.tint_g = m_config.tint_g;
    snap.tint_b = m_config.tint_b;
    snap.tint_a = m_config.tint_a;
    snap.rim_intensity = m_config.rim_intensity;
    snap.opacity = visibilityOpacity(m_visibility);
    snap.enabled = m_config.glass_enabled ? 1u : 0u;
    return snap;
}

void DockApp::syncGlassState(const GlassStateSnapshot &snap) {
    if (!m_glassState) return;
    auto now = std::chrono::steady_clock::now();
    uint64_t hb = m_glassState->kwin_heartbeat.load(std::memory_order_relaxed);
    if (hb != m_lastHeartbeat) {
        m_lastHeartbeat = hb;
        m_lastHeartbeatTime = now;
        m_kwinGlassActive = true;
    } else if (std::chrono::duration<double>(now - m_lastHeartbeatTime).count() > 2.0) {
        m_kwinGlassActive = false;
    }
    writeGlassSnapshot(m_glassState, snap);
}


} // namespace liquiddock
