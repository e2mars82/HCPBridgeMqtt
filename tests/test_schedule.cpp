#include "../HCPBridgeESP32/src/flow_schedule.h"
#include <cassert>
#include <iostream>
#include <cstdlib>

int main() {
    using namespace FlowSchedule;
    assert(civilDay(1970, 1, 1) == 0);
    assert(civilDay(2024, 3, 1) - civilDay(2024, 2, 28) == 2);
    assert(civilDay(2025, 3, 1) - civilDay(2025, 2, 28) == 1);
    assert(leap(2000) && !leap(2100));
    // Berlin, near the equinox and summer solstice: UTC, loose five-minute
    // tolerances for this deliberately approximate solar model.
    double rise, set;
    assert(solarMinutes(2026, 80, 52.52, 13.405, true, rise));
    assert(solarMinutes(2026, 80, 52.52, 13.405, false, set));
    assert(std::abs(rise - 308) < 5 && std::abs(set - 1041) < 5);
    assert(solarMinutes(2026, 172, 52.52, 13.405, true, rise));
    assert(solarMinutes(2026, 172, 52.52, 13.405, false, set));
    assert(std::abs(rise - 163) < 5 && std::abs(set - 1173) < 5);
    assert(!solarMinutes(2026, 172, 78.22, 15.65, true, rise)); // polar day
    assert(!solarMinutes(2026, 355, 78.22, 15.65, false, set)); // polar night
    assert(!solarMinutes(2026, 80, 91, 0, true, rise));
    assert(solarMinutes(2026, 80, 0, 179, true, rise) && rise < 0); // prior UTC day
    assert(solarMinutes(2026, 80, 0, -179, false, set) && set > 1440);
    assert(!crossed(0, 100, 100)); // startup must not replay
    assert(crossed(100, 101, 101));
    assert(crossed(100, 125, 110)); // worker HTTP delay caught up
    assert(!crossed(100, 200, 110)); // large clock jump
    assert(!crossed(200, 100, 150));
    int64_t highWater = 0;
    assert(claim(100, 120, 110, 110, highWater));
    assert(!claim(100, 120, 110, 110, highWater)); // no duplicate after backwards correction
    assert(claim(120, 150, 140, 140, highWater));
    // Solar offset crossing midnight retains the source day's identity.
    tm date = {}; date.tm_year = 126; date.tm_mon = 5; date.tm_mday = 21; date.tm_yday = 171;
    int64_t target = solarEpoch(date, 52.52, 13.405, true) - 12 * 3600;
    int64_t day = civilDay(2026, 6, 21), previousDay = day - 1;
    assert(target / 86400 == previousDay);
    highWater = 0;
    assert(claim(target - 1, target, target, day, highWater));
    assert(!claim(target - 1, target + 1, target, day, highWater));
    // Exercise libc's gap/fold handling using its US zone rules on the host.
#ifdef _WIN32
    _putenv("TZ=EST5EDT"); _tzset();
#else
    setenv("TZ", "EST5EDT,M3.2.0,M11.1.0", 1); tzset();
#endif
    date = {}; date.tm_year = 126; date.tm_mon = 2; date.tm_mday = 8;
    assert(dailyEpoch(date, 2, 30) == 0); // missing spring hour
    assert(dailyEpoch(date, 3, 30) > 0);
    date.tm_mon = 10; date.tm_mday = 1;
    target = dailyEpoch(date, 1, 30); assert(target > 0);
    highWater = 0; day = civilDay(2026, 11, 1);
    assert(claim(target - 1, target, target, day, highWater));
    assert(!claim(target + 3599, target + 3600, target + 3600, day, highWater));
    std::cout << "PASS: calendar, solar references, poles, UTC boundaries, offsets, clock jumps, DST gaps/folds and deduplication\n";
}
