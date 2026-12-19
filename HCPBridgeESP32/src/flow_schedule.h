#pragma once
#include <cmath>
#include <cstdint>
#include <ctime>

// Pure scheduling/math helpers; no network, Arduino or flash dependency.
namespace FlowSchedule {
constexpr double pi = 3.14159265358979323846;
inline bool leap(int y) { return y % 4 == 0 && (y % 100 != 0 || y % 400 == 0); }
// Accept MM-DD and imported YYYY-MM-DD values, ignoring the year.
inline int monthDayKey(const char *date) {
    if (!date) return 0;
    int length = 0;
    while (length <= 10 && date[length]) ++length;
    if (length == 10 && date[4] == '-') date += 5;
    else if (length != 5) return 0;

    if (date[2] != '-') return 0;
    for (int i = 0; i < 5; ++i) {
        if (i != 2 && (date[i] < '0' || date[i] > '9')) return 0;
    }
    const int month = (date[0] - '0') * 10 + date[1] - '0';
    const int day = (date[3] - '0') * 10 + date[4] - '0';
    const int days[] = {31, 29, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if (month < 1 || month > 12 || day < 1 || day > days[month - 1]) return 0;
    return month * 100 + day;
}
inline bool inAnnualRange(int today, int from, int to) {
    if (!from || !to) return false;
    return from <= to ? today >= from && today <= to : today >= from || today <= to;
}
inline int64_t civilDay(int y, unsigned m, unsigned d) {
    y -= m <= 2;
    const int era = (y >= 0 ? y : y - 399) / 400;
    const unsigned year = unsigned(y - era * 400);
    const unsigned day = (153 * (m > 2 ? m - 3 : m + 9) + 2) / 5 + d - 1;
    return int64_t(era) * 146097 + year * 365 + year / 4 - year / 100 + day - 719468;
}
// NOAA fractional-year approximation, apparent horizon 90.833 degrees.
// https://gml.noaa.gov/grad/solcalc/solareqns.PDF
// UTC minutes may lie outside 0..1440. Polar day/night returns false.
inline bool solarMinutes(int year, int dayOfYear, double latitude, double longitude, bool rise, double &minutes) {
    if (!std::isfinite(latitude) || !std::isfinite(longitude) || std::abs(latitude) >= 90 || std::abs(longitude) > 180) return false;
    double gamma = 2 * pi / (leap(year) ? 366 : 365) * (dayOfYear - 1);
    double equation = 229.18 * (0.000075 + 0.001868 * cos(gamma) - 0.032077 * sin(gamma) - 0.014615 * cos(2 * gamma) - 0.040849 * sin(2 * gamma));
    double declination = 0.006918 - 0.399912 * cos(gamma) + 0.070257 * sin(gamma) - 0.006758 * cos(2 * gamma) + 0.000907 * sin(2 * gamma) - 0.002697 * cos(3 * gamma) + 0.00148 * sin(3 * gamma);
    double lat = latitude * pi / 180;
    double angle = cos(90.833 * pi / 180) / (cos(lat) * cos(declination)) - tan(lat) * tan(declination);
    if (angle < -1 || angle > 1) return false;
    double hourAngle = acos(angle) * 180 / pi;
    minutes = 720 - 4 * (longitude + (rise ? hourAngle : -hourAngle)) - equation;
    return true;
}
inline int64_t solarEpoch(const tm &date, double lat, double lon, bool rise) {
    double minutes;
    if (!solarMinutes(date.tm_year + 1900, date.tm_yday + 1, lat, lon, rise, minutes)) return 0;
    return civilDay(date.tm_year + 1900, date.tm_mon + 1, date.tm_mday) * 86400 + int64_t(std::llround(minutes * 60));
}
inline int64_t dailyEpoch(tm date, int hour, int minute) {
    date.tm_hour = hour; date.tm_min = minute; date.tm_sec = 0; date.tm_isdst = -1;
    time_t target = mktime(&date);
    // libc applies the configured POSIX zone. Never normalize an absent spring
    // hour into a different execution time.
    if (target == time_t(-1) || date.tm_hour != hour || date.tm_min != minute) return 0;
    return target;
}
// At most 90 seconds of normal worker delay are caught up. Startup, large NTP
// corrections and backwards jumps never replay missed actions.
inline bool crossed(int64_t previous, int64_t now, int64_t target) {
    return previous > 0 && now > previous && now - previous <= 90 && target > previous && target <= now;
}
inline bool claim(int64_t previous, int64_t now, int64_t target, int64_t key, int64_t &highWater) {
    if (key <= highWater || !crossed(previous, now, target)) return false;
    highWater = key;
    return true;
}
}
