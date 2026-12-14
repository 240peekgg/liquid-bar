#include "monitor_info.h"

#include <cassert>
#include <cstdio>
#include <vector>

using namespace liquiddock;

static void testMonitorSelectionByNameIndexAndDefault() {
    std::vector<MonitorInfo> mons(3);
    mons[0].name = "HDMI-A-1";
    mons[0].x = 2560; mons[0].y = 0;
    mons[0].width = 1920; mons[0].height = 1080;
    mons[0].refreshHz = 60;

    mons[1].name = "DP-2";
    mons[1].x = 0; mons[1].y = 0;
    mons[1].width = 2560; mons[1].height = 1440;
    mons[1].refreshHz = 240;

    mons[2].name = "DP-3";
    mons[2].x = -1920; mons[2].y = 0;
    mons[2].width = 1920; mons[2].height = 1080;
    mons[2].refreshHz = 144;

    // Empty selector prefers origin (0,0) primary monitor
    assert(selectMonitorIndex(mons, "") == 1);

    // Case-insensitive connector name match
    assert(selectMonitorIndex(mons, "hdmi-a-1") == 0);
    assert(selectMonitorIndex(mons, "DP-3") == 2);
    assert(selectMonitorIndex(mons, "DP-2") == 1);

    // 0-based numeric index selector
    assert(selectMonitorIndex(mons, "0") == 0);
    assert(selectMonitorIndex(mons, "2") == 2);

    // Out-of-range / unknown selector gracefully falls back to primary
    assert(selectMonitorIndex(mons, "99") == 1);
    assert(selectMonitorIndex(mons, "VGA-1") == 1);

    // Empty monitor list returns -1
    assert(selectMonitorIndex({}, "") == -1);

    // When no monitor is at (0,0), prefers highest refresh rate
    mons[1].x = 1920;
    assert(selectMonitorIndex(mons, "") == 1);

    std::printf("[PASS] testMonitorSelectionByNameIndexAndDefault\n");
}

int main() {
    testMonitorSelectionByNameIndexAndDefault();
    std::printf("ALL MONITOR SELECTION TESTS PASSED!\n");
    return 0;
}
