#include "platform/local_time.h"

#include <cstdlib>
#include <format>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>

namespace lss::platform::local_time {

namespace {

constexpr std::uint64_t kTicksPerSecond = 10'000'000;
constexpr std::int64_t  kTicksPerMinute = 60 * static_cast<std::int64_t>(kTicksPerSecond);

std::uint64_t Ticks(const FILETIME& time) noexcept
{
    ULARGE_INTEGER ticks{};
    ticks.LowPart  = time.dwLowDateTime;
    ticks.HighPart = time.dwHighDateTime;
    return ticks.QuadPart;
}

/// Now in UTC and in local time (local = UTC if the zone cannot be read), with the UTC moment's ticks.
void Both(SYSTEMTIME& utc, SYSTEMTIME& local, std::uint64_t& ticks) noexcept
{
    FILETIME now{};
    GetSystemTimePreciseAsFileTime(&now);
    ticks = Ticks(now);
    FileTimeToSystemTime(&now, &utc);
    if (!SystemTimeToTzSpecificLocalTime(nullptr, &utc, &local))
    {
        local = utc;
    }
}

}  // namespace

Moment Now() noexcept
{
    SYSTEMTIME    utc{}, local{};
    std::uint64_t ticks = 0;
    Both(utc, local, ticks);
    // A zone's distance from UTC is whole minutes, so the tick within the second is the UTC moment's.
    return {local.wYear, local.wMonth, local.wDay, local.wHour, local.wMinute, local.wSecond,
            static_cast<std::uint32_t>(ticks % kTicksPerSecond)};
}

std::wstring UtcOffsetText()
{
    SYSTEMTIME    utc{}, local{};
    std::uint64_t ticks = 0;
    Both(utc, local, ticks);
    FILETIME utcTime{}, localTime{};
    if (!SystemTimeToFileTime(&utc, &utcTime) || !SystemTimeToFileTime(&local, &localTime))
    {
        return L"UTC";
    }
    const auto minutes = (static_cast<std::int64_t>(Ticks(localTime)) - static_cast<std::int64_t>(Ticks(utcTime))) / kTicksPerMinute;
    const auto away    = std::llabs(minutes);
    return std::format(L"UTC{}{:02}:{:02}", minutes < 0 ? L'-' : L'+', away / 60, away % 60);
}

}  // namespace lss::platform::local_time
