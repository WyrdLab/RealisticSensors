// PackedWorldTests.cpp — the one Warning a camera sensor gives when it starts in a world packed by FastGeo
// (Core/PackedWorld.h): when there is a line, what each kind of sensor's line says, and how packed levels are counted.
//
//   RealisticSensors.PackedWorld.Line.NoneWhenNotPacked
//       WarningLine gives no line for 0 packed levels (nor for a negative count), whatever the kind.
//
//   RealisticSensors.PackedWorld.Line.EachKindSaysItsOwn
//       With packed levels every kind's line starts with the sensor's name and "this world is packed by FastGeo",
//       states the count and that packed objects carry no labels; each kind adds its own and no other kind's: the
//       label sensor names its unlabelled pixels, branch mode that it draws them by their material's kind (and where
//       an unswitched one is caught), material mode its meaningless
//       temperatures, stencil mode the missing temperature, and a picture sensor nothing more.
//
//   RealisticSensors.PackedWorld.Count.LevelsWithTheContainerOnly
//       CountPackedLevels on an editor world: 0 with no container class (the packing plugin not loaded) whatever the
//       level holds; 0 for a level with no user data or with another class's; 1 once the persistent level holds the
//       container (a stand-in class here); 0 for no world; a class that is not asset user data counts 0.
//
//   RealisticSensors.PackedWorld.Kind.ThermalFollowsTheMode
//       A thermal sensor's kind follows its source mode: Branch, Material and Stencil each give their own.
//
// The line in a real packed world (present per sensor, absent when the packing is off) is proven by engine logs, not
// here: the real container class exists only where the packing plugin is loaded.
//
// HOW TO RUN
//   See the header of WorldLabelTablesTests.cpp. Substitute the filter RealisticSensors.PackedWorld.

#include "Misc/AutomationTest.h"
#include "Core/PackedWorld.h"
#include "CameraSensors/Segmentation/ThermalSensor.h"
#include "Engine/Engine.h"
#include "Engine/Level.h"
#include "Engine/World.h"
#include "TestPackedContainer.h"
#include "TestWorldHelpers.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    using RS::PackedWorld::ESensorKind;

    const ESensorKind AllKinds[] = { ESensorKind::Picture, ESensorKind::Labels, ESensorKind::ThermalBranch,
        ESensorKind::ThermalMaterial, ESensorKind::ThermalLookup };

    /** An editor world (no play), torn down at the end of the scope. */
    struct FPackedWorldFixture
    {
        UWorld* World = nullptr;
        FWorldContext* WorldContext = nullptr;

        FPackedWorldFixture()
        {
            WorldContext = &GEngine->CreateNewWorldContext(EWorldType::Editor);
            World = UWorld::CreateWorld(EWorldType::Editor, /*bInformEngineOfWorld*/ false);
            WorldContext->SetCurrentWorld(World);
        }

        ~FPackedWorldFixture()
        {
            if (World)
            {
                World->BeginTearingDown();
                World->DestroyWorld(false);
            }
            if (WorldContext)
            {
                GEngine->DestroyWorldContext(World);
            }
            RealisticSensorsTests::FreeDestroyedTestWorlds();
        }
    };
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSPackedWorldLineNoneWhenNotPackedTest,
    "RealisticSensors.PackedWorld.Line.NoneWhenNotPacked",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FRSPackedWorldLineNoneWhenNotPackedTest::RunTest(const FString& Parameters)
{
    for (ESensorKind Kind : AllKinds)
    {
        TestTrue(FString::Printf(TEXT("kind %d, 0 packed levels: no line"), static_cast<int32>(Kind)),
            RS::PackedWorld::WarningLine(Kind, TEXT("Cam"), 0).IsEmpty());
        TestTrue(FString::Printf(TEXT("kind %d, a negative count: no line"), static_cast<int32>(Kind)),
            RS::PackedWorld::WarningLine(Kind, TEXT("Cam"), -1).IsEmpty());
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSPackedWorldLineEachKindSaysItsOwnTest,
    "RealisticSensors.PackedWorld.Line.EachKindSaysItsOwn",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FRSPackedWorldLineEachKindSaysItsOwnTest::RunTest(const FString& Parameters)
{
    // Each kind's own words, and the kind they belong to.
    struct FOwn { ESensorKind Kind; const TCHAR* Words; };
    const FOwn Own[] = {
        { ESensorKind::Labels, TEXT("leaves their pixels unlabelled, with no class and no instance") },
        { ESensorKind::ThermalBranch, TEXT("branch mode draws them by their material's kind") },
        { ESensorKind::ThermalMaterial, TEXT("so their temperatures mean nothing") },
        { ESensorKind::ThermalLookup, TEXT("gives their pixels no temperature (NaN)") },
    };
    for (ESensorKind Kind : AllKinds)
    {
        const FString Line = RS::PackedWorld::WarningLine(Kind, TEXT("Cam"), 3);
        const FString What = FString::Printf(TEXT("kind %d: "), static_cast<int32>(Kind));
        TestTrue(What + TEXT("starts with the sensor and the world's state"),
            Line.StartsWith(TEXT("Cam: this world is packed by FastGeo (3 loaded levels hold packed objects): ")));
        TestTrue(What + TEXT("no labels"), Line.Contains(TEXT("packed objects carry no labels")));
        for (const FOwn& O : Own)
        {
            TestEqual(What + FString::Printf(TEXT("says \"%s\" exactly when it is that kind"), O.Words),
                Line.Contains(O.Words), O.Kind == Kind);
        }
        if (Kind == ESensorKind::Picture)
        {
            TestTrue(What + TEXT("a picture sensor says nothing more"),
                Line.EndsWith(TEXT("packed objects carry no labels")));
        }
    }
    // The branch-mode line, whole.
    TestEqual(TEXT("branch mode, whole line"), RS::PackedWorld::WarningLine(ESensorKind::ThermalBranch, TEXT("T"), 1),
        FString(TEXT("T: this world is packed by FastGeo (1 loaded levels hold packed objects): packed objects carry "
            "no labels; branch mode draws them by their material's kind, none with a temperature of its own or a held "
            "one; one whose material has no thermal switch is drawn in its own look, which is no temperature: check the "
            "map's materials in the editor (the scene tool's dry run lists them as 'unswitched' in scene_result.json); "
            "with untagged objects hidden they are not drawn")));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSPackedWorldCountLevelsWithTheContainerOnlyTest,
    "RealisticSensors.PackedWorld.Count.LevelsWithTheContainerOnly",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FRSPackedWorldCountLevelsWithTheContainerOnlyTest::RunTest(const FString& Parameters)
{
    if (!TestNotNull(TEXT("precondition: an engine for the world context"), GEngine))
    {
        return false;
    }
    FPackedWorldFixture Fixture;
    UWorld* World = Fixture.World;
    if (!TestNotNull(TEXT("precondition: a world"), World)
        || !TestNotNull(TEXT("precondition: its level"), World->PersistentLevel.Get()))
    {
        return false;
    }
    UClass* Container = UTestPackedContainer::StaticClass();
    ULevel* Level = World->PersistentLevel;

    TestEqual(TEXT("no user data: 0"), RS::PackedWorld::CountPackedLevels(World, Container), 0);
    Level->AddAssetUserData(NewObject<UTestOtherLevelUserData>(Level));
    TestEqual(TEXT("another class's user data: 0"), RS::PackedWorld::CountPackedLevels(World, Container), 0);
    Level->AddAssetUserData(NewObject<UTestPackedContainer>(Level));
    TestEqual(TEXT("the container on the persistent level: 1"),
        RS::PackedWorld::CountPackedLevels(World, Container), 1);
    TestEqual(TEXT("no container class (the packing plugin not loaded): 0"),
        RS::PackedWorld::CountPackedLevels(World, nullptr), 0);
    TestEqual(TEXT("a class that is not asset user data: 0"),
        RS::PackedWorld::CountPackedLevels(World, UWorld::StaticClass()), 0);
    TestEqual(TEXT("no world: 0"), RS::PackedWorld::CountPackedLevels(nullptr, Container), 0);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSPackedWorldKindThermalFollowsTheModeTest,
    "RealisticSensors.PackedWorld.Kind.ThermalFollowsTheMode",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FRSPackedWorldKindThermalFollowsTheModeTest::RunTest(const FString& Parameters)
{
    UThermalSensor* Sensor = NewObject<UThermalSensor>(GetTransientPackage(), NAME_None, RF_Transient);
    const struct { EThermalSourceMode Mode; ESensorKind Kind; } Cases[] = {
        { EThermalSourceMode::Branch, ESensorKind::ThermalBranch },
        { EThermalSourceMode::Material, ESensorKind::ThermalMaterial },
        { EThermalSourceMode::Stencil, ESensorKind::ThermalLookup },
    };
    for (const auto& C : Cases)
    {
        Sensor->Config.SourceMode = C.Mode;
        TestEqual(FString::Printf(TEXT("mode %d"), static_cast<int32>(C.Mode)),
            static_cast<int32>(Sensor->GetPackedWorldKind()), static_cast<int32>(C.Kind));
    }
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
