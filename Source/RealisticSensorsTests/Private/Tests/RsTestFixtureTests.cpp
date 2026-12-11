// RsTestFixtureTests.cpp — the test fixtures themselves: a test world is gone when its fixture is.
//
//   TestFixtures.DestroyedWorldIsFreed  the world of FControllerFixture, FGameLevel and FEditorLevel no longer exists
//                                       once the fixture's scope ends: its teardown ran a garbage collection
//                                       (FreeDestroyedTestWorlds), the only thing that frees a destroyed world's
//                                       renderer scene. Without it about a hundred worlds' scenes piled up in the
//                                       ActorNames group and a real GPU removed the device.

#include "Misc/AutomationTest.h"
#include "../ActorNameTestHelpers.h"
#include "../TestWorldHelpers.h"
#include "UObject/WeakObjectPtrTemplates.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRsTestFixtureWorldFreedTest,
    "RealisticSensors.TestFixtures.DestroyedWorldIsFreed", TestFlags)

bool FRsTestFixtureWorldFreedTest::RunTest(const FString& Parameters)
{
    // NOTE: IsValid(bEvenIfGarbage = true) is false only once the object no longer exists, that is after a real
    // collection. DestroyWorld unroots the world (RemoveFromRoot, ClearFlags(RF_Standalone)) but does not free it.
    TWeakObjectPtr<UWorld> Controller;
    {
        RealisticSensorsTests::FControllerFixture Fx;
        Controller = Fx.World;
        TestTrue(TEXT("precondition: FControllerFixture made a world"), Controller.IsValid());
    }
    TestFalse(TEXT("FControllerFixture's world is freed when the fixture ends"), Controller.IsValid(/*bEvenIfGarbage*/ true));

    TWeakObjectPtr<UWorld> Game;
    {
        RsNameTestHelpers::FGameLevel Lv;
        Lv.InitializeForPlay();
        Lv.BeginPlay();
        Game = Lv.World;
        TestTrue(TEXT("precondition: FGameLevel made a world"), Game.IsValid());
    }
    TestFalse(TEXT("FGameLevel's world is freed when the fixture ends"), Game.IsValid(/*bEvenIfGarbage*/ true));

    TWeakObjectPtr<UWorld> Editor;
    {
        RsNameTestHelpers::FEditorLevel Lv;
        Editor = Lv.World;
        TestTrue(TEXT("precondition: FEditorLevel made a world"), Editor.IsValid());
    }
    TestFalse(TEXT("FEditorLevel's world is freed when the fixture ends"), Editor.IsValid(/*bEvenIfGarbage*/ true));
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
