// Host-side tests for the log files' names and cycling (platform/log_file_rules.h): which names are log files, their
// order, the names made for a session, and which files a new session deletes.

#include "platform/log_file_rules.h"

#include <cstdio>
#include <string>
#include <vector>

namespace lss::test {
inline int g_failures = 0;
inline int Report()
{
    std::printf(g_failures == 0 ? "log_file_rules: all passed\n" : "log_file_rules: %d failure(s)\n", g_failures);
    return g_failures == 0 ? 0 : 1;
}
}  // namespace lss::test

#define EXPECT(condition)                                                    \
    do                                                                       \
    {                                                                        \
        if (!(condition))                                                    \
        {                                                                    \
            std::printf("  FAILED line %d: %s\n", __LINE__, #condition);     \
            ++lss::test::g_failures;                                         \
        }                                                                    \
    } while (false)

namespace {

using namespace lss::platform::log_file_rules;

void TestNames()
{
    std::puts("log files: only the exact patterns are log files");
    EXPECT(KeyOf(L"LocalSplitScreen-2026.11.24_15-30-12.log").has_value());
    EXPECT(KeyOf(L"LocalSplitScreen-2026.11.24_15-30-12-2.log").has_value());
    EXPECT(KeyOf(L"LocalSplitScreen-2026.11.24_15-30-12-99.log").has_value());
    EXPECT(!KeyOf(L"LocalSplitScreen-2026.11.24_15-30-12-1.log"));
    EXPECT(!KeyOf(L"LocalSplitScreen-2026.11.24_15-30-12-02.log"));
    EXPECT(!KeyOf(L"LocalSplitScreen-2026.11.24_15-30-12-100.log"));
    EXPECT(!KeyOf(L"LocalSplitScreen-2026.11.24_15-30-12_2.log"));
    EXPECT(!KeyOf(L"LocalSplitScreen-2026.11.24_15-30-12-.log"));
    EXPECT(!KeyOf(L"LocalSplitScreen-2026.11.24_153012.log"));    // the two patterns mixed
    EXPECT(!KeyOf(L"LocalSplitScreen-2026-11-24_15-30-12.log"));  // a separator off
    EXPECT(!KeyOf(L"LocalSplitScreen-2026.11.24-15-30-12.log"));
    EXPECT(!KeyOf(L"LocalSplitScreen-2026.11.24_15.30.12.log"));
    EXPECT(!KeyOf(L"LocalSplitScreen-2026.11.24_15-30-1.log"));   // a digit short
    EXPECT(!KeyOf(L"LocalSplitScreen-2026.1.24_15-30-12.log"));
    EXPECT(!KeyOf(L"LocalSplitScreen-2026.11.24_15-30-123.log"));  // a digit long
    EXPECT(!KeyOf(L"LocalSplitScreen-2026.11.2a_15-30-12.log"));
    EXPECT(!KeyOf(L"LocalSplitScreen-2026.11.24_15-30-12.txt"));
    // The earlier pattern a previous build wrote, still read so its files are cycled.
    EXPECT(KeyOf(L"LocalSplitScreen-20261124-153012.log").has_value());
    EXPECT(KeyOf(L"LocalSplitScreen-20261124-153012-2.log").has_value());
    EXPECT(KeyOf(L"LocalSplitScreen-20261124-153012-99.log").has_value());
    EXPECT(!KeyOf(L"LocalSplitScreen-20261124-153012-1.log"));   // the first of a second carries no number
    EXPECT(!KeyOf(L"LocalSplitScreen-20261124-153012-0.log"));
    EXPECT(!KeyOf(L"LocalSplitScreen-20261124-153012-.log"));
    EXPECT(!KeyOf(L"LocalSplitScreen-20261124-153012-x.log"));
    EXPECT(!KeyOf(L"LocalSplitScreen-20261124-153012-02.log"));  // never a name the mod writes
    EXPECT(!KeyOf(L"LocalSplitScreen-20261124-153012-007.log"));
    EXPECT(!KeyOf(L"LocalSplitScreen-20261124-153012-100.log"));  // beyond the most a second names
    EXPECT(!KeyOf(L"LocalSplitScreen-20261124_153012.log"));
    EXPECT(!KeyOf(L"LocalSplitScreen-2026112-153012.log"));      // a digit short
    EXPECT(!KeyOf(L"LocalSplitScreen-20261124-15301.log"));
    EXPECT(!KeyOf(L"LocalSplitScreen-20261124-1530123.log"));    // a digit long
    EXPECT(!KeyOf(L"LocalSplitScreen-2026112a-153012.log"));
    EXPECT(!KeyOf(L"LocalSplitScreen-20261124-153012.log.bak"));
    EXPECT(!KeyOf(L"LocalSplitScreen-20261124-153012.txt"));
    EXPECT(!KeyOf(L"localsplitscreen-20261124-153012.log"));     // the case is the mod's own
    EXPECT(!KeyOf(L"UE4SS-20261124-153012.log"));
    EXPECT(!KeyOf(L"LocalSplitScreen.ini"));
    EXPECT(!KeyOf(L"LocalSplitScreen-.log"));
    EXPECT(!KeyOf(L""));
    EXPECT(!KeyOf(L"LocalSplitScreen-20261124-153012-1234567890.log"));  // more digits than a number holds
}

void TestNameOf()
{
    std::puts("log files: a session's name, and back");
    EXPECT(NameOf(20261124153012, 1) == L"LocalSplitScreen-2026.11.24_15-30-12.log");
    EXPECT(NameOf(20261124153012, 2) == L"LocalSplitScreen-2026.11.24_15-30-12-2.log");
    EXPECT(NameOf(20260101000005, 1) == L"LocalSplitScreen-2026.01.01_00-00-05.log");
    {
        const auto key = KeyOf(L"LocalSplitScreen-20261124-153012-3.log");  // the earlier pattern, the same key
        EXPECT(key && key->stamp == 20261124153012 && key->second == 3);
    }
    for (std::uint32_t second = 1; second <= kMaxSecond; ++second)
    {
        const auto key = KeyOf(NameOf(20261124235959, second));
        EXPECT(key && key->stamp == 20261124235959 && key->second == second);
    }
}

void TestOrder()
{
    std::puts("log files: newest first by time, then by the same second's number, across both patterns");
    const std::vector<std::wstring> names{
        L"LocalSplitScreen-2026.11.24_15-30-12.log",    L"notes.txt",
        L"LocalSplitScreen-2026.11.23_23-59-59.log",    L"LocalSplitScreen-2026.11.24_15-30-12-2.log",
        L"LocalSplitScreen-2026.11.24_15-30-12-10.log", L"LocalSplitScreen-2025.12.31_12-00-00.log",
        L"LocalSplitScreen-2026.11.24_15-30-13.log",    L"LocalSplitScreen-20261124-090000.log",
    };
    const auto sorted = NewestFirst(names);
    EXPECT(sorted.size() == 7);
    EXPECT(sorted[0] == L"LocalSplitScreen-2026.11.24_15-30-13.log");
    EXPECT(sorted[1] == L"LocalSplitScreen-2026.11.24_15-30-12-10.log");  // 10 after 2: by number, not by text
    EXPECT(sorted[2] == L"LocalSplitScreen-2026.11.24_15-30-12-2.log");
    EXPECT(sorted[3] == L"LocalSplitScreen-2026.11.24_15-30-12.log");
    EXPECT(sorted[4] == L"LocalSplitScreen-20261124-090000.log");         // the earlier pattern, by its time
    EXPECT(sorted[5] == L"LocalSplitScreen-2026.11.23_23-59-59.log");     // across midnight
    EXPECT(sorted[6] == L"LocalSplitScreen-2025.12.31_12-00-00.log");     // across a year
}

void TestToDelete()
{
    std::puts("log files: a new session keeps the newest and deletes only log files beyond them");
    EXPECT(ToDelete({}, 9).empty());
    EXPECT(ToDelete({L"other.log", L"LocalSplitScreen.ini"}, 0).empty());  // never a foreign file, even with nothing kept
    std::vector<std::wstring> names;
    for (int day = 1; day <= 25; ++day)
    {
        names.push_back(NameOf(20261100000000ull + static_cast<std::uint64_t>(day) * 1000000 + 120000, 1));
    }
    names.push_back(L"UE4SS.log");
    names.push_back(L"LocalSplitScreen-20261199-999999.txt");
    names.push_back(L"LocalSplitScreen-2026.11.99_99-99-99.txt");
    const auto gone = ToDelete(names, 9);
    EXPECT(gone.size() == 16);
    EXPECT(gone.front() == NameOf(20261116120000, 1));  // the newest deleted is the 10th newest
    EXPECT(gone.back() == NameOf(20261101120000, 1));
    for (const auto& name : gone)
    {
        EXPECT(KeyOf(name).has_value());
    }
    EXPECT(ToDelete(names, 25).empty());
    EXPECT(ToDelete(names, 30).empty());
    EXPECT(ToDelete(names, 0).size() == 25);
}

}  // namespace

int main()
{
    TestNames();
    TestNameOf();
    TestOrder();
    TestToDelete();
    return lss::test::Report();
}
