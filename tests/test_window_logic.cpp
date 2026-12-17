#include "dock_window_logic.h"

#include <cassert>
#include <cstdio>
#include <unordered_map>
#include <vector>

using namespace liquiddock;

static WindowLogicInfo makeWin(const std::string &uuid, const std::string &appId,
                               uint32_t state, int x, int y, int w, int h,
                               bool ready = true, bool hasParent = false) {
    WindowLogicInfo wi;
    wi.uuid = uuid;
    wi.appId = appId;
    wi.state = state;
    wi.x = x;
    wi.y = y;
    wi.w = w;
    wi.h = h;
    wi.ready = ready;
    wi.hasParent = hasParent;
    return wi;
}

static void testMaximizedIsNeverFullscreen() {
    // Normal maximized app fills 0,0,2560x1440 when exclusive_zone == 0: MUST NOT be fullscreen!
    auto maxFirefox = makeWin("w-ff", "firefox", WinState::Active | WinState::Maximized | WinState::Minimizable,
                              0, 0, 2560, 1440);
    assert(!isWindowFullscreen(maxFirefox, 2560, 1440));

    auto occ = computeScreenOcclusion({maxFirefox}, {"w-ff"}, false, 2560, 1440);
    assert(!occ.fullscreenActive);
    assert(occ.maximizedActive);

    // Explicit Fullscreen flag (even with Maximized bit also set, e.g. Firefox F11) IS fullscreen!
    auto f11Firefox = makeWin("w-ff", "firefox",
                              WinState::Active | WinState::Maximized | WinState::Fullscreen,
                              0, 0, 2560, 1440);
    assert(isWindowFullscreen(f11Firefox, 2560, 1440));
    auto occF11 = computeScreenOcclusion({f11Firefox}, {"w-ff"}, false, 2560, 1440);
    assert(occF11.fullscreenActive);

    // Borderless fullscreen game (covers monitor WITHOUT Maximized flag) IS fullscreen!
    auto borderlessGame = makeWin("w-game", "ddnet", WinState::Active, 0, 0, 2560, 1440);
    assert(isWindowFullscreen(borderlessGame, 2560, 1440));
    auto occGame = computeScreenOcclusion({borderlessGame}, {"w-game"}, false, 2560, 1440);
    assert(occGame.fullscreenActive);
    assert(!occGame.maximizedActive);

    std::printf("[PASS] testMaximizedIsNeverFullscreen\n");
}

static void testAltTabOverFullscreenUnlocksDock() {
    auto game = makeWin("w-game", "sober", WinState::Fullscreen, 0, 0, 2560, 1440);
    auto chat = makeWin("w-tg", "org.telegram.desktop", WinState::Active | WinState::Minimizable,
                        400, 200, 900, 700);

    // User Alt-Tabbed from fullscreen game to floating Telegram -> dock MUST NOT be locked out!
    auto occ = computeScreenOcclusion({game, chat}, {"w-game", "w-tg"}, false, 2560, 1440);
    assert(!occ.fullscreenActive);
    assert(!occ.maximizedActive);

    // User clicks back on fullscreen game -> game becomes Active -> dock hides again!
    game.state |= WinState::Active;
    chat.state &= ~WinState::Active;
    auto occBack = computeScreenOcclusion({game, chat}, {"w-tg", "w-game"}, false, 2560, 1440);
    assert(occBack.fullscreenActive);

    // User minimizes fullscreen game -> neither fullscreen nor maximized!
    game.state = WinState::Fullscreen | WinState::Minimized;
    auto occMin = computeScreenOcclusion({game, chat}, {"w-game", "w-tg"}, false, 2560, 1440);
    assert(!occMin.fullscreenActive);

    std::printf("[PASS] testAltTabOverFullscreenUnlocksDock\n");
}

static void testMetaDShowDesktopOverridesOcclusionAndClick() {
    auto game = makeWin("w-game", "sober", WinState::Active | WinState::Fullscreen, 0, 0, 2560, 1440);
    auto ff = makeWin("w-ff", "firefox", WinState::Maximized, 0, 0, 2560, 1440);
    auto tg = makeWin("w-tg", "org.telegram.desktop", WinState::Minimizable, 100, 100, 800, 600);

    // Meta+D (Show Desktop = true): dock must ALWAYS unhide (fullscreenActive=false, maximizedActive=false)
    auto occDesktop = computeScreenOcclusion({game, ff, tg}, {"w-ff", "w-tg", "w-game"}, true, 2560, 1440);
    assert(!occDesktop.fullscreenActive);
    assert(!occDesktop.maximizedActive);

    std::unordered_map<std::string, WindowLogicInfo> wmap{
        {game.uuid, game}, {ff.uuid, ff}, {tg.uuid, tg}
    };
    std::vector<std::string> stack{"w-ff", "w-tg", "w-game"};

    // CRITICAL: Clicking an app during Meta+D — EVEN IF KWin left its Active bit set — MUST
    // exit Show Desktop and activate it, NEVER minimize it!
    auto decGame = decideDockClickAction({"w-game"}, wmap, stack, /*showingDesktop=*/true);
    assert(decGame.type == DockClickActionType::ExitShowDesktopAndActivate);
    assert(decGame.targetUuid == "w-game");

    auto decTg = decideDockClickAction({"w-tg"}, wmap, stack, /*showingDesktop=*/true);
    assert(decTg.type == DockClickActionType::ExitShowDesktopAndActivate);
    assert(decTg.targetUuid == "w-tg");

    // Exiting Meta+D back to normal: clicking active game now minimizes it cleanly
    auto decNormal = decideDockClickAction({"w-game"}, wmap, stack, /*showingDesktop=*/false);
    assert(decNormal.type == DockClickActionType::Minimize);
    assert(decNormal.targetUuid == "w-game");

    std::printf("[PASS] testMetaDShowDesktopOverridesOcclusionAndClick\n");
}

static void testMinimizeUnminimizeAndMultiWindowOrder() {
    auto ff1 = makeWin("w-ff-1", "firefox", WinState::Minimized | WinState::Minimizable, 0, 0, 1200, 800);
    auto ff2 = makeWin("w-ff-2", "firefox", WinState::Minimizable, 50, 50, 1200, 800);
    auto ff3 = makeWin("w-ff-3", "firefox", WinState::Minimizable, 80, 80, 1200, 800);
    auto other = makeWin("w-other", "org.kde.dolphin", WinState::Active | WinState::Minimizable, 200, 200, 900, 600);

    std::unordered_map<std::string, WindowLogicInfo> wmap{
        {ff1.uuid, ff1}, {ff2.uuid, ff2}, {ff3.uuid, ff3}, {other.uuid, other}
    };
    // Stacking order: ff1 (bottom, minimized), ff2, ff3 (topmost firefox), other (active)
    std::vector<std::string> stack{"w-ff-1", "w-ff-2", "w-ff-3", "w-other"};

    // Even if itemUuids arrived in arbitrary hash order {"w-ff-1", "w-ff-2", "w-ff-3"},
    // clicking Firefox MUST activate topmost visible window w-ff-3 (NOT minimized w-ff-1)!
    auto decRaise = decideDockClickAction({"w-ff-1", "w-ff-2", "w-ff-3"}, wmap, stack, false);
    assert(decRaise.type == DockClickActionType::Activate);
    assert(decRaise.targetUuid == "w-ff-3");

    // Transient race: if a window somehow has both Active and Minimized set, NEVER minimize it -> Unminimize!
    WindowLogicInfo weird = makeWin("w-weird", "kate", WinState::Active | WinState::Minimized, 0, 0, 800, 600);
    wmap[weird.uuid] = weird;
    auto decWeird = decideDockClickAction({"w-weird"}, wmap, {"w-weird"}, false);
    assert(decWeird.type == DockClickActionType::UnminimizeAndActivate);
    assert(decWeird.targetUuid == "w-weird");

    // Non-minimizable modal child dialog active: minimize top-level parent instead of doing nothing!
    auto parent = makeWin("w-parent", "obs", WinState::Minimizable, 0, 0, 1400, 900, true, false);
    auto modal = makeWin("w-modal", "obs", WinState::Active, 200, 200, 400, 300, true, true);
    wmap[parent.uuid] = parent;
    wmap[modal.uuid] = modal;
    auto decModal = decideDockClickAction({"w-modal", "w-parent"}, wmap, {"w-parent", "w-modal"}, false);
    assert(decModal.type == DockClickActionType::Minimize);
    assert(decModal.targetUuid == "w-parent");

    // Unpinned empty -> LaunchApp
    auto decEmpty = decideDockClickAction({}, wmap, stack, false);
    assert(decEmpty.type == DockClickActionType::LaunchApp);

    std::printf("[PASS] testMinimizeUnminimizeAndMultiWindowOrder\n");
}

static void testIgnoredShellWindowsAndUnreadyWindows() {
    auto dock = makeWin("w-dock", "dock", WinState::Active, 0, 0, 2560, 1440);
    auto launcher = makeWin("w-launch", "liquid-launcher", WinState::Active, 0, 0, 480, 490);
    auto plasma = makeWin("w-plasma", "org.kde.plasmashell", 0, 0, 0, 2560, 1440);
    auto unready = makeWin("w-init", "firefox", WinState::Fullscreen, 0, 0, 2560, 1440, /*ready=*/false);
    auto telegram = makeWin("w-tg", "org.telegram.desktop", WinState::Active, 100, 100, 800, 600);

    assert(isIgnoredDockWindow(dock));
    assert(isIgnoredDockWindow(launcher));
    assert(isIgnoredDockWindow(plasma));
    assert(!isIgnoredDockWindow(telegram));

    auto occ = computeScreenOcclusion({dock, launcher, plasma, unready}, {"w-plasma", "w-dock", "w-init"}, false, 2560, 1440);
    assert(!occ.fullscreenActive);
    assert(!occ.maximizedActive);

    std::printf("[PASS] testIgnoredShellWindowsAndUnreadyWindows\n");
}

static void testFullscreenMetaPeekLogic() {
    // Fullscreen game loses Active bit when our LAYER_OVERLAY peek shield grabs focus to unlock mouse:
    // computeScreenOcclusion MUST still report fullscreenActive=true + fullscreenUuid="w-game"!
    auto game = makeWin("w-game", "sober", WinState::Fullscreen | WinState::Minimizable, 0, 0, 2560, 1440);
    auto tg = makeWin("w-tg", "org.telegram.desktop", WinState::Minimizable, 100, 100, 800, 600);
    auto shield = makeWin("w-shield", "liquid-dock-peek", WinState::Active, 0, 0, 2560, 1440);

    assert(isIgnoredDockWindow(shield));
    auto occ = computeScreenOcclusion({tg, game, shield}, {"w-tg", "w-game", "w-shield"}, false, 2560, 1440);
    assert(occ.fullscreenActive);
    assert(occ.fullscreenUuid == "w-game");

    std::unordered_map<std::string, WindowLogicInfo> wmap{{game.uuid, game}, {tg.uuid, tg}};
    std::vector<std::string> stack{"w-tg", "w-game"};

    // Clicking the fullscreen game's own icon during peek minimizes it
    auto decGame = decideDockClickAction({"w-game"}, wmap, stack, false, occ.fullscreenUuid);
    assert(decGame.type == DockClickActionType::Minimize);
    assert(decGame.targetUuid == "w-game");

    // Clicking another app during peek activates that app cleanly
    auto decTg = decideDockClickAction({"w-tg"}, wmap, stack, false, occ.fullscreenUuid);
    assert(decTg.type == DockClickActionType::Activate);
    assert(decTg.targetUuid == "w-tg");

    std::printf("[PASS] testFullscreenMetaPeekLogic\n");
}

static void testMultiWindowScrollCyclingAndPreviewIgnored() {
    auto t1 = makeWin("term-1", "liquid-term", WinState::Active | WinState::Minimizable, 0, 0, 900, 600);
    auto t2 = makeWin("term-2", "liquid-term", WinState::Minimizable, 40, 40, 900, 600);
    auto t3 = makeWin("term-3", "liquid-term", WinState::Minimized | WinState::Minimizable, 80, 80, 900, 600);
    auto prev = makeWin("w-prev", "liquid-preview", 0, 100, 1000, 480, 208);

    assert(isIgnoredDockWindow(prev));

    std::unordered_map<std::string, WindowLogicInfo> wmap{{t1.uuid, t1}, {t2.uuid, t2}, {t3.uuid, t3}};
    // Cycling forward walks term-1 -> term-2 -> term-3 -> term-1 deterministically
    std::string next1 = pickNextCycledWindowUuid({"term-3", "term-1", "term-2"}, wmap, +1);
    assert(next1 == "term-2");

    // Reverse from term-1 wraps cleanly to term-3
    std::string prev1 = pickNextCycledWindowUuid({"term-3", "term-1", "term-2"}, wmap, -1);
    assert(prev1 == "term-3");

    // If term-2 is now active, forward moves to term-3 (even if minimized)
    wmap["term-1"].state &= ~WinState::Active;
    wmap["term-2"].state |= WinState::Active;
    std::string next2 = pickNextCycledWindowUuid({"term-1", "term-2", "term-3"}, wmap, +1);
    assert(next2 == "term-3");

    std::printf("[PASS] testMultiWindowScrollCyclingAndPreviewIgnored\n");
}

static void testDragReorderBoundsAndSwaps() {
    // [0: launcher], [1..3: pinned], [4..5: unpinned]
    std::vector<DragSlotInfo> slots = {
        {true,  true,  false, 100.0f}, // launcher
        {true,  false, false, 160.0f}, // pinned A
        {true,  false, false, 220.0f}, // pinned B
        {true,  false, false, 280.0f}, // pinned C
        {false, false, false, 360.0f}, // unpinned X
        {false, false, false, 420.0f}, // unpinned Y
    };

    // Launcher can never be reordered
    assert(computeDragReorderTargetIdx(slots, 0, 250.0f) == 0);

    // Dragging pinned B right past pinned C -> moves to index 3, NEVER crosses separator into unpinned!
    assert(computeDragReorderTargetIdx(slots, 2, 295.0f) == 3);
    assert(computeDragReorderTargetIdx(slots, 2, 500.0f) == 3);

    // Dragging pinned B left past pinned A -> moves to index 1, NEVER crosses launcher at index 0!
    assert(computeDragReorderTargetIdx(slots, 2, 150.0f) == 1);
    assert(computeDragReorderTargetIdx(slots, 2, 10.0f) == 1);

    // Staying between neighbors -> no swap
    assert(computeDragReorderTargetIdx(slots, 2, 210.0f) == 2);
    assert(computeDragReorderTargetIdx(slots, 2, 251.0f) == 2);
    assert(computeDragReorderTargetIdx(slots, 2, 260.0f) == 3);
    assert(computeDragReorderTargetIdx(slots, 3, 249.0f) == 3);
    assert(computeDragReorderTargetIdx(slots, 3, 240.0f) == 2);
    assert(computeDragReorderTargetIdx(slots, 1, 280.0f) == 3);
    slots[2].removing = true;
    assert(computeDragReorderTargetIdx(slots, 1, 230.0f) == 1);
    assert(computeDragReorderTargetIdx(slots, 1, 260.0f) == 3);

    // Unpinned Y can move left past X (index 4), NEVER into pinned (index 3)!
    assert(computeDragReorderTargetIdx(slots, 5, 350.0f) == 4);
    assert(computeDragReorderTargetIdx(slots, 5, 100.0f) == 4);

    std::printf("[PASS] testDragReorderBoundsAndSwaps\n");
}

static void testGameBackdrop() {
    auto game = makeWin("game", "com.mojang.minecraft", WinState::Active | WinState::Fullscreen,
                        0, 0, 2560, 1440);
    auto chat = makeWin("chat", "telegram", 0, 600, 750, 900, 690);
    auto occ = computeScreenOcclusion({chat, game}, {"chat", "game"}, false, 2560, 1440);
    assert(occ.fullscreenUuid == game.uuid);
    assert(canCaptureBackdrop(game, occ.fullscreenUuid));
    assert(!canCaptureBackdrop(chat, occ.fullscreenUuid));

    // Fully hidden -> Meta before the first frame -> visible -> hidden again.
    assert(!needsWindowBackdrop(false, true, false, false));
    assert(needsWindowBackdrop(false, true, true, false));
    assert(needsWindowBackdrop(false, false, false, false));
    assert(!needsWindowBackdrop(false, true, false, false));
    assert(needsWindowBackdrop(false, true, false, true));
    assert(!needsWindowBackdrop(true, false, true, true));

    // Alt+Tab can leave a borderless game visible under a floating window.
    game.state = 0;
    chat.state = WinState::Active;
    occ = computeScreenOcclusion({game, chat}, {"game", "chat"}, false, 2560, 1440);
    assert(occ.fullscreenUuid.empty());
    assert(canCaptureBackdrop(game, occ.fullscreenUuid));
    assert(canCaptureBackdrop(chat, occ.fullscreenUuid));
    game.state = WinState::Minimized;
    assert(!canCaptureBackdrop(game, occ.fullscreenUuid));
    game.state = WinState::SkipTaskbar;
    assert(!canCaptureBackdrop(game, occ.fullscreenUuid));
}

static void testForegroundDodge() {
    auto browser = makeWin("b", "browser", WinState::Maximized, 0, 0, 1920, 1080);
    auto chat = makeWin("c", "chat", WinState::Active, 140, 50, 700, 500);
    auto occ = [&](std::vector<std::string> order) {
        return computeScreenOcclusion({browser, chat}, order, false, 1920, 1080);
    };
    assert(!occ({"b", "c"}).maximizedActive);
    chat.state = 0;
    assert(!occ({"b", "c"}).maximizedActive);
    assert(occ({"c", "b"}).maximizedActive);
    browser.state |= WinState::Active;
    chat.state = WinState::Active;
    assert(!occ({"b", "c"}).maximizedActive);
    browser.state = 0;
    browser.x = -1000;
    assert(!isWindowFullscreen(browser, 1920, 1080));
    chat.state = 0;
    assert(pickNextCycledWindowUuid({"c", "b"}, {{"b", browser}, {"c", chat}}, -1) == "c");
}

int main() {
    testForegroundDodge();
    testGameBackdrop();
    testMaximizedIsNeverFullscreen();
    testAltTabOverFullscreenUnlocksDock();
    testMetaDShowDesktopOverridesOcclusionAndClick();
    testMinimizeUnminimizeAndMultiWindowOrder();
    testIgnoredShellWindowsAndUnreadyWindows();
    testFullscreenMetaPeekLogic();
    testMultiWindowScrollCyclingAndPreviewIgnored();
    testDragReorderBoundsAndSwaps();
    std::printf("ALL WINDOW LOGIC TESTS PASSED!\n");
    return 0;
}
