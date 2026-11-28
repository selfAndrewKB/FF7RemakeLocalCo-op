#pragma once

// This computer's local time for what the mod stamps (its log files' names and lines, a bug report's name), as UE4SS
// stamps UE4SS.log, so the two logs read alike; and the local zone's distance from UTC, written once with each stamp's
// source so a log or report from another time zone still lines up. Any thread.

#include <cstdint>
#include <string>

namespace lss::platform::local_time {

/// A moment in local time, to the 100 ns tick within its second.
struct Moment
{
    std::uint16_t year = 0, month = 0, day = 0, hour = 0, minute = 0, second = 0;
    std::uint32_t ticks = 0;  // 100 ns within the second
};

/// Now in local time (UTC if the zone cannot be read).
Moment Now() noexcept;

/// The local zone's distance from UTC now, as "UTC-05:00" ("UTC" if the zone cannot be read).
std::wstring UtcOffsetText();

}  // namespace lss::platform::local_time
