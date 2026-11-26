// Host-side tests for the story-talk lookup (world/story_talk_rules.h over the generated world/story_talk_table.h). Run
// without the game.

#include "world/story_talk_rules.h"

#include <cstdio>
#include <iterator>
#include <set>
#include <string>
#include <utility>

namespace lss::test {
inline int g_failures = 0;
inline int Report()
{
    std::printf(g_failures == 0 ? "story_talk_rules: all passed\n" : "story_talk_rules: %d failure(s)\n", g_failures);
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

using namespace lss::world;

/// The table holds the story talks, each once (the census's, less the inns' rest, whose every answer comes back).
void TableWhole()
{
    EXPECT(std::size(story_talk_table::kEntries) == 127);
    std::set<std::pair<std::wstring, std::wstring>> seen;
    for (const story_talk_table::Entry& entry : story_talk_table::kEntries)
    {
        EXPECT(seen.emplace(entry.object, entry.state).second);
    }
}

/// The collaborator's first talk is a story talk, his later ones are not; an inn's rest repeats; a story talk whose No
/// comes back stays one.
void WhichTalks()
{
    EXPECT(story_talk_rules::Listed(L"oba140_40_63F_Collaborators", L"scg140_40_63F_Collaborators_63_30_INIT"));
    EXPECT(!story_talk_rules::Listed(L"oba140_40_63F_Collaborators", L"scg140_40_63F_Collaborators_Talk2135_INIT"));
    EXPECT(!story_talk_rules::Listed(L"oba140_40_63F_Collaborators", L"scg140_40_63F_Collaborators_Talk2140_INIT"));
    // An inn's rest comes back on Yes and on No: it repeats (both innkeepers); so does the minigame terminal's.
    EXPECT(!story_talk_rules::Listed(L"oba080_SLU5A_50_InnMasterWM", L"scg080_SLU5B_40_NpcShopInn_IconInit"));
    EXPECT(!story_talk_rules::Listed(L"oba080_SLU5B_40_NpcShopInn", L"scg080_SLU5B_40_NpcShopInn_IconInit"));
    EXPECT(!story_talk_rules::Listed(L"oblPoint220_GMK_Minigame_Terminal", L"scg220_GMK_Minigame_TerminalOn_Init"));
    // Madam M's story talks: the one that comes back only on No (Yes plays the story) stays one.
    EXPECT(story_talk_rules::Listed(L"oba080_SLU5B_40_NPCMadamMam", L"scg080_SLU5B_40_PV_SLU5B_3390_Init"));
    EXPECT(story_talk_rules::Listed(L"oba080_SLU5B_40_NPCMadamMam", L"scg080_SLU5B_40_PV_SLU5B_3270_Button"));
}

/// Names compare without case; another object in a listed state is not listed.
void NamesCompare()
{
    EXPECT(story_talk_rules::Listed(L"OBA140_40_63F_COLLABORATORS", L"scg140_40_63f_collaborators_63_30_init"));
    EXPECT(!story_talk_rules::Listed(L"oba140_40_63F_Collaborator", L"scg140_40_63F_Collaborators_63_30_INIT"));
    EXPECT(!story_talk_rules::Listed(L"oba140_40_63F_MaleEmployees1", L"scg140_40_63F_Collaborators_63_30_INIT"));
    EXPECT(!story_talk_rules::Listed(L"", L""));
}

}  // namespace

int main()
{
    TableWhole();
    WhichTalks();
    NamesCompare();
    return lss::test::Report();
}
