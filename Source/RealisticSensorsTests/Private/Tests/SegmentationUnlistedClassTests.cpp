// SegmentationUnlistedClassTests.cpp — a class the palette does not list is labelled with a Warning (RS ADR-0050
// decision 6).
//
// PURPOSE
// The colourised output paints each pixel with its class's palette colour, and a class the palette has no entry for
// is black there. Stage map S09 labels 50, 60-64, 100, 200, 210 and 220, the default palette (CARLA) lists 0-28, so
// S09's colourised pictures were all black and nothing said why. A started sensor with a palette now says it ONCE per
// class number per start, naming the class, one actor that carries it and the palette; no picture changes.
//
//   Segmentation.UnlistedClass.WarnsOncePerClass
//       the scan at start: an actor tag (50, on two actors) and a component tag (60) each warn once; a listed class (7)
//       does not.
//   Segmentation.UnlistedClass.RescanWarnsOnceAgainAfterRestart
//       the per-actor rescan: a spawned actor's unlisted class (70) warns once; a second rescan and a full rescan do
//       not warn again; a restart (shutdown, then start) warns again, from the scan at start.
//   Segmentation.UnlistedClass.SilentWithoutPaletteOrClassZero
//       no palette: no Warning; class 0: no Warning.
//   Segmentation.UnlistedClass.ComponentTagByPerActorRescan
//       the per-actor rescan's component-tag route: a spawned actor whose mesh carries an unlisted class warns once.
//   Segmentation.UnlistedClass.ClassZeroSilentWhenThePaletteOmitsIt
//       class 0 does not warn with a palette that does not list 0 (the default palette lists 0, so the test above
//       could not tell the class-0 rule from the palette lookup).
//   Segmentation.UnlistedClass.SilentForAnActorWithNoMesh
//       an actor tag on an actor with no mesh labels nothing, so it does not warn: at the scan at start and at the
//       per-actor rescan.
//
// HOW TO RUN
//   See the header of WorldLabelTablesTests.cpp. Substitute the filter RealisticSensors.Segmentation.UnlistedClass.

#include "Misc/AutomationTest.h"
#include "Control/SensorWorldSubsystem.h"
#include "../TestWorldHelpers.h"
#include "CameraSensors/Segmentation/SemanticPaletteAsset.h"
#include "CameraSensors/Segmentation/SemanticSegmentationSensor.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/StaticMeshActor.h"
#include "EngineUtils.h"
#include "HAL/FileManager.h"
#include "Misc/Paths.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    /** The Warning's words, shared by every class number. */
    const TCHAR* const UnlistedText = TEXT("is not in its palette");

    /** "class <N> " as the Warning names it. */
    FString ClassText(int32 ClassID) { return FString::Printf(TEXT("class %d (on actor"), ClassID); }

    /** A labelled actor spawned in the fixture's world with one tag. */
    AStaticMeshActor* SpawnTagged(RealisticSensorsTests::FControllerFixture& Fx, const TCHAR* Tag, bool bComponentTag = false)
    {
        AStaticMeshActor* A = Fx.World->SpawnActor<AStaticMeshActor>();
        if (!A) { return nullptr; }
        if (bComponentTag) { A->GetStaticMeshComponent()->ComponentTags.Add(FName(Tag)); }
        else { A->Tags.Add(FName(Tag)); }
        return A;
    }

    /** A Manual segmentation sensor with instances on the fixture's host, its folder under
     *  Saved/RealisticSensorsTests/UnlistedClass/<Name>, the default palette (CARLA, 0-28). */
    USemanticSegmentationSensor* MakeSeg(RealisticSensorsTests::FControllerFixture& Fx, const TCHAR* Name)
    {
        const FString Dir = FPaths::Combine(FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir()),
            TEXT("RealisticSensorsTests"), TEXT("UnlistedClass"), Name);
        IFileManager::Get().DeleteDirectory(*Dir, /*RequireExists*/ false, /*Tree*/ true);
        USemanticSegmentationSensor* S = NewObject<USemanticSegmentationSensor>(Fx.HostActor, FName(Name));
        S->GetCommonSettings().ControlMode = ESensorControlMode::Manual;
        S->GetCommonSettings().OutputPath = Dir;
        S->Config.bEnableInstanceOutput = true;
        S->ImageWidth = 32;
        S->ImageHeight = 32;
        Fx.HostActor->AddInstanceComponent(S);
        S->RegisterComponent();
        return S;
    }

    void Init(USemanticSegmentationSensor* S) { static_cast<ISensorInterface*>(S)->InitializeSensor(); }
    void Shutdown(USemanticSegmentationSensor* S)
    {
        const FString Dir = S->GetCommonSettings().OutputPath;
        static_cast<ISensorInterface*>(S)->ShutdownSensor();
        IFileManager::Get().DeleteDirectory(*Dir, /*RequireExists*/ false, /*Tree*/ true);
    }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSSegUnlistedClassWarnsOncePerClassTest,
    "RealisticSensors.Segmentation.UnlistedClass.WarnsOncePerClass", TestFlags)

bool FRSSegUnlistedClassWarnsOncePerClassTest::RunTest(const FString& Parameters)
{
    AddExpectedMessagePlain(UnlistedText, ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 2);
    RealisticSensorsTests::FControllerFixture Fx;
    SpawnTagged(Fx, TEXT("RS_Seg=50"));
    SpawnTagged(Fx, TEXT("RS_Seg=50"));
    SpawnTagged(Fx, TEXT("RS_Seg=60"), /*bComponentTag*/ true);
    SpawnTagged(Fx, TEXT("RS_Seg=7"));
    USemanticSegmentationSensor* Seg = MakeSeg(Fx, TEXT("SegScan"));
    if (!TestNotNull(TEXT("precondition: the world's default palette is there"), USensorWorldSubsystem::ResolveLabelPalette(Seg))) { return false; }

    RealisticSensorsTests::FTextCapture Any(UnlistedText);
    const FString Text50 = ClassText(50), Text60 = ClassText(60), Text7 = ClassText(7);
    RealisticSensorsTests::FTextCapture Class50(*Text50);
    RealisticSensorsTests::FTextCapture Class60(*Text60);
    RealisticSensorsTests::FTextCapture Class7(*Text7);
    Init(Seg);
    TestTrue(TEXT("precondition: the sensor starts"), Seg->IsInitialized());
    TestEqual(TEXT("class 50, on two actors: one Warning"), Class50.Num(), 1);
    TestEqual(TEXT("class 60, a component tag: one Warning"), Class60.Num(), 1);
    TestEqual(TEXT("class 7, listed: none"), Class7.Num(), 0);
    TestEqual(TEXT("two Warnings in all"), Any.Num(), 2);
    Shutdown(Seg);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSSegUnlistedClassRescanWarnsOnceAgainAfterRestartTest,
    "RealisticSensors.Segmentation.UnlistedClass.RescanWarnsOnceAgainAfterRestart", TestFlags)

bool FRSSegUnlistedClassRescanWarnsOnceAgainAfterRestartTest::RunTest(const FString& Parameters)
{
    AddExpectedMessagePlain(UnlistedText, ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 2);
    RealisticSensorsTests::FControllerFixture Fx;
    SpawnTagged(Fx, TEXT("RS_Seg=7"));
    USemanticSegmentationSensor* Seg = MakeSeg(Fx, TEXT("SegRescan"));
    const FString Text70 = ClassText(70);
    RealisticSensorsTests::FTextCapture Class70(*Text70);

    Init(Seg);
    TestEqual(TEXT("at start, nothing unlisted: no Warning"), Class70.Num(), 0);

    AStaticMeshActor* Spawned = SpawnTagged(Fx, TEXT("RS_Seg=70"));
    Seg->RescanActor(Spawned);
    TestEqual(TEXT("a spawned actor's unlisted class, by the per-actor rescan: one Warning"), Class70.Num(), 1);
    Seg->RescanActor(Spawned);
    Seg->Rescan();
    TestEqual(TEXT("...not again: a second rescan and a full rescan"), Class70.Num(), 1);

    Shutdown(Seg);
    Init(Seg);
    TestEqual(TEXT("after a restart, the scan at start warns again"), Class70.Num(), 2);
    Shutdown(Seg);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSSegUnlistedClassSilentWithoutPaletteOrClassZeroTest,
    "RealisticSensors.Segmentation.UnlistedClass.SilentWithoutPaletteOrClassZero", TestFlags)

bool FRSSegUnlistedClassSilentWithoutPaletteOrClassZeroTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    SpawnTagged(Fx, TEXT("RS_Seg=0"));
    SpawnTagged(Fx, TEXT("RS_Seg=50"));
    RealisticSensorsTests::FTextCapture Any(UnlistedText);

    // A world with no data asset (RS ADR-0051: the asset is the world's, a sensor's empty setting means it).
    USensorWorldSubsystem* WS = Fx.World->GetSubsystem<USensorWorldSubsystem>();
    USemanticPaletteAsset* const Carla = WS->GetLabelPalette();
    FString Why;
    TestTrue(TEXT("precondition: the world takes no asset"), WS->SetLabelDefinition(nullptr, TEXT("RS_Seg="), Why));
    USemanticSegmentationSensor* NoPalette = MakeSeg(Fx, TEXT("SegNoPalette"));
    Init(NoPalette);
    TestTrue(TEXT("precondition: the sensor without a palette starts"), NoPalette->IsInitialized());
    TestEqual(TEXT("no palette: no Warning, class 50 included"), Any.Num(), 0);
    Shutdown(NoPalette);
    TestTrue(TEXT("precondition: the world takes its asset back"), WS->SetLabelDefinition(Carla, TEXT("RS_Seg="), Why));

    // Class 0 only: the class-50 actor untagged first.
    for (TActorIterator<AStaticMeshActor> It(Fx.World); It; ++It)
    {
        It->Tags.RemoveAll([](const FName& T) { return T == FName(TEXT("RS_Seg=50")); });
    }
    USemanticSegmentationSensor* WithPalette = MakeSeg(Fx, TEXT("SegClassZero"));
    Init(WithPalette);
    TestEqual(TEXT("class 0, with a palette: no Warning"), Any.Num(), 0);
    Shutdown(WithPalette);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSSegUnlistedClassComponentTagRescanTest,
    "RealisticSensors.Segmentation.UnlistedClass.ComponentTagByPerActorRescan", TestFlags)

bool FRSSegUnlistedClassComponentTagRescanTest::RunTest(const FString& Parameters)
{
    AddExpectedMessagePlain(UnlistedText, ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    RealisticSensorsTests::FControllerFixture Fx;
    SpawnTagged(Fx, TEXT("RS_Seg=7"));
    USemanticSegmentationSensor* Seg = MakeSeg(Fx, TEXT("SegComponentRescan"));
    const FString Text80 = ClassText(80);
    RealisticSensorsTests::FTextCapture Class80(*Text80);
    Init(Seg);
    AStaticMeshActor* Spawned = SpawnTagged(Fx, TEXT("RS_Seg=80"), /*bComponentTag*/ true);
    Seg->RescanActor(Spawned);
    TestEqual(TEXT("a component tag's unlisted class, by the per-actor rescan: one Warning"), Class80.Num(), 1);
    TestEqual(TEXT("...and the mesh carries it"), Spawned->GetStaticMeshComponent()->CustomDepthStencilValue, 80);
    Shutdown(Seg);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSSegUnlistedClassZeroWithoutZeroTest,
    "RealisticSensors.Segmentation.UnlistedClass.ClassZeroSilentWhenThePaletteOmitsIt", TestFlags)

bool FRSSegUnlistedClassZeroWithoutZeroTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    SpawnTagged(Fx, TEXT("RS_Seg=0"));
    SpawnTagged(Fx, TEXT("RS_Seg=7"));
    USemanticPaletteAsset* NoZero = NewObject<USemanticPaletteAsset>(GetTransientPackage());
    NoZero->PaletteName = TEXT("SevenOnly");
    FSemanticClassEntry Seven;
    Seven.ClassID = 7;
    Seven.ClassName = TEXT("Seven");
    NoZero->Classes.Add(Seven);
    RealisticSensorsTests::FTextCapture Any(UnlistedText);

    FString Why;
    TestTrue(TEXT("precondition: the world takes the asset"),
        Fx.World->GetSubsystem<USensorWorldSubsystem>()->SetLabelDefinition(NoZero, TEXT("RS_Seg="), Why));
    USemanticSegmentationSensor* Seg = MakeSeg(Fx, TEXT("SegNoZero"));
    Init(Seg);
    TestTrue(TEXT("precondition: the sensor starts"), Seg->IsInitialized());
    TestEqual(TEXT("class 0, which this palette does not list: no Warning"), Any.Num(), 0);
    Shutdown(Seg);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSSegUnlistedClassNoMeshTest,
    "RealisticSensors.Segmentation.UnlistedClass.SilentForAnActorWithNoMesh", TestFlags)

bool FRSSegUnlistedClassNoMeshTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    AActor* NoMesh = Fx.World->SpawnActor<AActor>();
    if (!TestNotNull(TEXT("precondition: an actor with no mesh"), NoMesh)) { return false; }
    NoMesh->Tags.Add(FName(TEXT("RS_Seg=90")));
    RealisticSensorsTests::FTextCapture Any(UnlistedText);

    USemanticSegmentationSensor* Seg = MakeSeg(Fx, TEXT("SegNoMesh"));
    Init(Seg);
    TestEqual(TEXT("the scan at start: an actor with no mesh labels nothing, and does not warn"), Any.Num(), 0);
    Seg->RescanActor(NoMesh);
    TestEqual(TEXT("...nor at the per-actor rescan"), Any.Num(), 0);
    Shutdown(Seg);
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
