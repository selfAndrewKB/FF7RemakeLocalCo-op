#pragma once

// The log files' names and their cycling (platform/log_file.h), as pure rules: a name is
// "LocalSplitScreen-YYYY.MM.DD_HH-MM-SS.log" in local time, or "LocalSplitScreen-YYYY.MM.DD_HH-MM-SS-N.log" for a later
// session started in the same second (N from 2 to 99, no leading zero), exactly as NameOf writes them. The earlier
// pattern, "LocalSplitScreen-YYYYMMDD-HHMMSS[-N].log", is still read, so files a previous build wrote are ordered and
// cycled with the rest. Anything else in the folder is never one of them, so never deleted. The newest are the greatest
// (time, N) pairs.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace lss::platform::log_file_rules {

inline constexpr std::wstring_view kPrefix    = L"LocalSplitScreen-";
inline constexpr std::wstring_view kExtension = L".log";
inline constexpr std::uint32_t     kMaxSecond = 99;  // the most sessions one second may name

/// A log file's place in time: its local stamp (YYYYMMDDHHMMSS as a number) and its same-second number (1 without one).
struct Key
{
    std::uint64_t stamp  = 0;
    std::uint32_t second = 1;
    bool operator<(const Key& other) const noexcept
    {
        return stamp != other.stamp ? stamp < other.stamp : second < other.second;
    }
};

/// The digits of `text` as a number; nothing if `text` is empty, longer than 9 digits or holds anything else.
inline std::optional<std::uint64_t> Digits(std::wstring_view text) noexcept
{
    if (text.empty() || text.size() > 9)
    {
        return std::nullopt;
    }
    std::uint64_t value = 0;
    for (const wchar_t c : text)
    {
        if (c < L'0' || c > L'9')
        {
            return std::nullopt;
        }
        value = value * 10 + static_cast<std::uint64_t>(c - L'0');
    }
    return value;
}

/// The stamp (YYYYMMDDHHMMSS) a name's body starts with and the characters it takes: "YYYY.MM.DD_HH-MM-SS", or the
/// earlier "YYYYMMDD-HHMMSS"; nothing for any other start.
inline std::optional<std::pair<std::uint64_t, std::size_t>> StampOf(std::wstring_view body) noexcept
{
    constexpr std::size_t kLength = 19;  // "YYYY.MM.DD_HH-MM-SS"
    if (body.size() >= kLength && body[4] == L'.' && body[7] == L'.' && body[10] == L'_' && body[13] == L'-' &&
        body[16] == L'-')
    {
        const auto year = Digits(body.substr(0, 4));
        if (!year)
        {
            return std::nullopt;
        }
        std::uint64_t stamp = *year;
        for (const std::size_t at : {5u, 8u, 11u, 14u, 17u})  // month, day, hour, minute, second: two digits each
        {
            const auto part = Digits(body.substr(at, 2));
            if (!part)
            {
                return std::nullopt;
            }
            stamp = stamp * 100 + *part;
        }
        return std::pair{stamp, kLength};
    }
    constexpr std::size_t kEarlierLength = 15;  // "YYYYMMDD-HHMMSS"
    if (body.size() >= kEarlierLength && body[8] == L'-')
    {
        const auto date = Digits(body.substr(0, 8));
        const auto time = Digits(body.substr(9, 6));
        if (date && time)
        {
            return std::pair{*date * 1000000 + *time, kEarlierLength};
        }
    }
    return std::nullopt;
}

/// The key of a log file's name (no folder); nothing for any other name.
inline std::optional<Key> KeyOf(std::wstring_view name) noexcept
{
    if (name.size() <= kPrefix.size() + kExtension.size() || !name.starts_with(kPrefix) || !name.ends_with(kExtension))
    {
        return std::nullopt;
    }
    const std::wstring_view body = name.substr(kPrefix.size(), name.size() - kPrefix.size() - kExtension.size());
    // The stamp, then optionally "-N".
    const auto stamp = StampOf(body);
    if (!stamp)
    {
        return std::nullopt;
    }
    const auto [time, length] = *stamp;
    Key key{time, 1};
    if (body.size() == length)
    {
        return key;
    }
    if (body[length] != L'-')
    {
        return std::nullopt;
    }
    const std::wstring_view number = body.substr(length + 1);
    const auto              second = Digits(number);
    if (!second || number.front() == L'0' || *second < 2 || *second > kMaxSecond)
    {
        return std::nullopt;
    }
    key.second = static_cast<std::uint32_t>(*second);
    return key;
}

/// The file name for a session started at `stamp` (YYYYMMDDHHMMSS) as the `second`-th of that second (1: no number).
inline std::wstring NameOf(std::uint64_t stamp, std::uint32_t second)
{
    std::wstring digits = std::to_wstring(stamp);
    digits.insert(0, digits.size() < 14 ? 14 - digits.size() : 0, L'0');
    std::wstring name(kPrefix);
    name += digits.substr(0, 4);
    name += L'.';
    name += digits.substr(4, 2);
    name += L'.';
    name += digits.substr(6, 2);
    name += L'_';
    name += digits.substr(8, 2);
    name += L'-';
    name += digits.substr(10, 2);
    name += L'-';
    name += digits.substr(12, 2);
    if (second > 1)
    {
        name += L'-';
        name += std::to_wstring(second);
    }
    name += kExtension;
    return name;
}

/// The log files among `names`, newest first; other names left out.
inline std::vector<std::wstring> NewestFirst(const std::vector<std::wstring>& names)
{
    std::vector<std::pair<Key, std::wstring>> logs;
    for (const auto& name : names)
    {
        if (const auto key = KeyOf(name))
        {
            logs.emplace_back(*key, name);
        }
    }
    std::sort(logs.begin(), logs.end(), [](const auto& a, const auto& b) { return b.first < a.first; });
    std::vector<std::wstring> sorted;
    sorted.reserve(logs.size());
    for (auto& log : logs)
    {
        sorted.push_back(std::move(log.second));
    }
    return sorted;
}

/// The log files among `names` to delete so that `keep` remain: all but the newest `keep`.
inline std::vector<std::wstring> ToDelete(const std::vector<std::wstring>& names, std::size_t keep)
{
    auto sorted = NewestFirst(names);
    if (sorted.size() <= keep)
    {
        return {};
    }
    return {sorted.begin() + static_cast<std::ptrdiff_t>(keep), sorted.end()};
}

}  // namespace lss::platform::log_file_rules
