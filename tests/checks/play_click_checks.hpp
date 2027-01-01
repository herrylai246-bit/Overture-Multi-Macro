#pragma once

#include "../../src/automation/PlayClick.hpp"

template <typename Check>
void playClickChecks(Check check) {
    const PlayClickPoint full = playClientClick(2560, 1369);
    check(full.valid && full.x == 350 && full.y == 1266,
          "2560x1369 Play click is the measured full-client fraction");
    const PlayClickPoint wide = playClientClick(2551, 599);
    check(wide.valid && wide.x == 349 && wide.y == 554,
          "2551x599 Play click stays on the same full-client fraction");
    const PlayClickPoint tall = playClientClick(800, 1360);
    check(tall.valid && tall.x == 109 && tall.y == 1258,
          "800x1360 Play click stays on the same full-client fraction");
    const PlayClickPoint shortWide = playClientClick(800, 599);
    check(shortWide.valid && shortWide.x == 109 && shortWide.y == 554,
          "800x599 uses the same Play fraction");
    check(!playClientClick(32, 32).valid, "a tiny client has no Play click");
}
