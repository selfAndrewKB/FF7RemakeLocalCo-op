// Host-side tests for solo_stretch_rules (players/solo_stretch_rules.h): the story stretches the game plays with player
// 1's character alone, found by a level state and an area. Run without the game. The case is the 64th floor's vent crawl
// (research/RE-vent-crawl-two.md).

#include "players/solo_stretch_rules.h"

#include <cstdio>

namespace lss::test {
inline int g_failures = 0;
inline int Report()
{
    std::printf(g_failures == 0 ? "solo_stretch_rules: all passed\n" : "solo_stretch_rules: %d failure(s)\n", g_failures);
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

using namespace lss::players::solo_stretch_rules;

const Stretch* ByState(std::wstring_view state) { return lss::world::state_marks_rules::ByState(kStretches, state); }
bool InArea(std::wstring_view area) { return lss::world::state_marks_rules::InArea(kStretches, area); }

void TestTheVentCrawlIsFoundByBarretsParkedState()
{
    const Stretch* vent = ByState(L"scg140_40_AI_Barret_duct");
    EXPECT(vent != nullptr);
    EXPECT(vent != nullptr && vent->area == L"140-SBIL0");
    // The game compares names without case.
    EXPECT(ByState(L"SCG140_40_AI_BARRET_DUCT") == vent);
}

void TestTheStatesAroundTheCrawlAreNotStretches()
{
    // Barret's restroom wait before the vent and his release after it; Tifa's own duct state ends at the crawl's start,
    // so it cannot mark the whole stretch.
    EXPECT(ByState(L"scg140_40_AI_Barret_Toilet_Wait") == nullptr);
    EXPECT(ByState(L"scg140_40_AI_Barret_64F_init") == nullptr);
    EXPECT(ByState(L"scg140_40_AI_Tifa_duct") == nullptr);
    EXPECT(ByState(L"") == nullptr);
}

void TestTheWalkRunsOnlyInTheStretchesAreas()
{
    EXPECT(InArea(L"140-SBIL0"));
    EXPECT(InArea(L"140-sbil0"));
    EXPECT(!InArea(L"080-SLU5B"));
    EXPECT(!InArea(L""));
}

}  // namespace

int main()
{
    TestTheVentCrawlIsFoundByBarretsParkedState();
    TestTheStatesAroundTheCrawlAreNotStretches();
    TestTheWalkRunsOnlyInTheStretchesAreas();
    return lss::test::Report();
}
