// Host-side tests for rail_scene_rules (views/rail_scene_rules.h): the rail cameras that take the whole screen, found by
// their camera manager's level state through the shared lookups (world/state_marks_rules.h).

#include "views/rail_scene_rules.h"

#include <cstdio>

namespace {

int g_failures = 0;

int Report()
{
    std::printf(g_failures == 0 ? "rail_scene_rules: all passed\n" : "rail_scene_rules: %d failure(s)\n", g_failures);
    return g_failures == 0 ? 0 : 1;
}

#define EXPECT(cond)                                                       \
    do                                                                     \
    {                                                                      \
        if (!(cond))                                                       \
        {                                                                  \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);    \
            ++g_failures;                                                  \
        }                                                                  \
    } while (0)

using namespace lss::views::rail_scene_rules;
using lss::world::state_marks_rules::ByState;
using lss::world::state_marks_rules::InArea;

void TestPresident()
{
    // The heliport's rail on President Shinra: its camera manager's state, in either case.
    const Rail* president = ByState(kRails, L"scg140_80_CameraManager_HPPresident");
    EXPECT(president != nullptr);
    EXPECT(president != nullptr && president->area == L"140-SBIL0");
    EXPECT(ByState(kRails, L"SCG140_80_CAMERAMANAGER_HPPRESIDENT") == president);
    // The manager's states around it: before its box, after the walk out, after the scene.
    EXPECT(ByState(kRails, L"scg140_80_CameraManager_HPPresident_Init") == nullptr);
    EXPECT(ByState(kRails, L"scg140_80_CameraManager_HPPresident_End") == nullptr);
    EXPECT(ByState(kRails, L"") == nullptr);
}

void TestAreas()
{
    EXPECT(InArea(kRails, L"140-SBIL0"));
    EXPECT(InArea(kRails, L"140-sbil0"));
    EXPECT(!InArea(kRails, L"080-SLU5B"));
    EXPECT(!InArea(kRails, L""));
}

}  // namespace

int main()
{
    TestPresident();
    TestAreas();
    return Report();
}
