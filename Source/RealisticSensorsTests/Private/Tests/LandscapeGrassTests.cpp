// LandscapeGrassTests.cpp — deterministic landscape grass (RS ADR-0036), on a synthetic grassy landscape.
//
//   EngineFreeze             ENGINE-PINNED. The cvar semantics deterministic mode relies on, exercised on
//                            the engine's own UpdateGrass: a negative create band creates nothing; the
//                            held keep-alive discards nothing over many frames; every held cvar is back
//                            at stop. Each half has a control proving the engine WOULD create / discard.
//                            Fails on any engine other than the re-verified Major.Minor.Patch list
//                            (5.9.0) until the semantics are re-read on that engine.
//   IncrementalMatchesOracle the resident set after a capture is the ORACLE's (flush, then a force-sync
//                            build at that pose with the engine's own bands) — for every pose, whatever
//                            order the poses are visited in.
//   SameFrameFallback        a second capture in the same engine frame (the incremental trim cannot tell
//                            kept from stale by frame there) takes the flush path and still matches.
//   RefusesHigherPriority    a held cvar set at console priority: deterministic is refused with a clear
//                            error — by the control, by StartRecording, and by start_recording BEFORE
//                            its takeover (the running session survives) — and nothing is held.
//   RefusedStartKeepsSharedNameReport
//                            ...and that refused start leaves the actor-name report the replies carry
//                            (`actor_names`, FRsNameReport) as the running session had it.
//   RefusedHoldKeepsRunningSession
//                            a held cvar whose write does not land (known only by writing): StartRecording
//                            over a running session is refused BEFORE the stop, and the session runs on.
//   RpcRefusedHoldKeepsRunningSession
//                            ...and over the start_recording RPC (force; fresh into the running folder too): the
//                            running session runs on and its folder keeps its files.
//   FreshRefusedHoldClearsNothing
//                            ...and through the C++ door, fresh into the running folder: the result says nothing
//                            was cleared (bClearedExisting false) and the folder keeps its file.
//   RestartHandsHoldOver     StartRecording over a running session: deterministic over deterministic keeps
//                            the hold unbroken, engine releases it, and the last stop restores everything.
//   RefusedHandoverKeepsHold a deterministic restart refused by a write that does not land: the running
//                            session keeps its hold (same holder, cvars as before), its stop restores.
//   RestartCarriesMemberSeed the member-level seed stays once per world across a StartRecording restart.
//   NoOpWithoutLandscape     no landscape grass: deterministic holds nothing, records "none", describes
//                            nothing (the frame record is absent), exactly as engine mode does.
//   ApiParamAndEcho          start_recording validates landscape_grass (-32602 before any takeover), matches
//                            it ignoring case ("Deterministic" is deterministic) and echoes the session
//                            record; previous_session carries the old one.
//   FrameMetadataOnlyWithGrass  the per-frame `landscape_grass` object is written only when present.
//   ControllerCaptureWarns   a controller (Group) capture while a world session owns grass warns, once.
//   ConfigFollowsRecordedSession  a camera's `landscape_grass` config record is the session's for a sensor
//                            the world session HOLDS, whatever its mode says by now (detach sets Manual
//                            first); a sensor no world session holds is "uncovered" while grass is owned.
//   CubeConfigCarriesGrassAndProjection  the cube sensor (grass is built around it as around a camera,
//                            but it is a USensorBase) writes the same `landscape_grass` record, and
//                            `projection: "cubemap"`.
//   EmptyCameraListBuildsNothing  no camera sensor → nothing resident (an empty camera list would make
//                            the engine build the WHOLE landscape with instance culling off).
//   EngineTouchSameFrame     an engine grass tick near a live viewport in the capture's own frame cannot
//                            keep grass alive: the discard band is held below zero too.
//   HoldFailureMarksFrames   a held cvar changed at console priority mid-session: frames record held=false,
//                            the Error is logged once.
//   OneHolderPerProcess      a second world's deterministic session is refused while one holds; whatever
//                            the stop/teardown order, the process ends unheld.
//   RestoresPriority         a held cvar last set below SetByCode gets its value AND its SetBy back.
//   SeedOnlyWhereHidden      the member seed is refused (Warning) where a camera could see its grass.
//   GlobalCaptureRecordsGrass  a world capture on a grassy world: only CAMERA sensor positions build
//                            grass, the frame's record reaches the sensors (TimingInfo), and thermal and
//                            segmentation write it into their frame metadata.
//   PieStopRestores          a real PIE session on the editor's startup map, with the hand-built grassy
//                            landscape spawned into the PIE world: deterministic recording holds the cvars
//                            up to the frame PIE is asked to end, and ending PIE restores them (value and
//                            priority). The map's own
//                            content may record (the testbed's Showcase: its BP_SensorWorldSubsystem starts a session under
//                            the relative "RealisticSensors"), so relative output paths resolve under the
//                            tests' root, Saved/RealisticSensorsTests, for the whole PIE session.
//
// OneHolderPerProcess and PieStopRestores judge RS's own log lines only — RS's categories, an ensure
// failed in RS's source — and not another plugin's (FRSJudgesOwnLogLinesTest; the rule is tested by
//   JudgesRsLinesOnly        which lines outside RS's log categories count as RS's.)
//
// The fixture builds the landscape by hand — components with a grass type and synthetic grass maps
// (flat heights, full weight) — so no editor landscape tools, material compile or GPU grass-map
// render is needed, and it runs under -nullrhi. Every fixture first proves that the engine grows grass on it
// (GrassLandscape::RequireGrass); a test on a landscape without grass errors.
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi \
//     -ExecCmds="Automation RunTests RealisticSensors.LandscapeGrass; Quit"

#include "Misc/AutomationTest.h"
#include "CameraSensors/SceneCaptureCubeSensor.h"
#include "../TestThermalFrames.h"
#include "../TestWorldHelpers.h"
#include "../TestJudgesOwnLogLines.h"
#include "Api/SensorApiSubsystem.h"
#include "Control/LandscapeGrassControl.h"
#include "Control/SensorWorldSubsystem.h"
#include "Core/RsNameLedger.h"
#include "Core/SensorInterfaceUtils.h"
#include "Core/SensorMetadata.h"
#include "Dom/JsonObject.h"
#include "Engine/StaticMesh.h"
#include "Engine/Texture2D.h"
#include "HAL/IConsoleManager.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Landscape.h"
#include "LandscapeComponent.h"
#include "LandscapeGrassType.h"
#include "Misc/EngineVersion.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "../TestCameraSensor.h"
#include "CameraSensors/Segmentation/ThermalSensor.h"
#include "CameraSensors/Segmentation/SemanticSegmentationSensor.h"
#include "Tests/AutomationEditorCommon.h"
#include "Editor.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    using RealisticSensorsTests::FRSJudgesOwnLogLinesTest;
    using RealisticSensorsTests::ERsLineOutsideRsCategories;
    using RealisticSensorsTests::ClassifyOutsideRsCategories;

    const TCHAR* const HeldCVars[] = {
        TEXT("grass.GuardBandMultiplier"), TEXT("grass.GuardBandDiscardMultiplier"),
        TEXT("grass.MinTimeToKeepGrass"), TEXT("grass.MinFramesToKeepGrass") };

    /** Restores GFrameNumber: the tests step it to drive the engine's frame-count conditions. */
    struct FFrameNumberGuard
    {
        uint32 Saved = GFrameNumber;
        ~FFrameNumberGuard() { GFrameNumber = Saved; }
    };

    uint32 SetByOf(const TCHAR* Name)
    {
        IConsoleVariable* V = IConsoleManager::Get().FindConsoleVariable(Name);
        return V ? (uint32(V->GetFlags()) & uint32(ECVF_SetByMask)) : 0xFFFFFFFFu;
    }

    TMap<FString, FString> ReadHeld()
    {
        TMap<FString, FString> Out;
        for (const TCHAR* N : HeldCVars)
        {
            IConsoleVariable* V = IConsoleManager::Get().FindConsoleVariable(N);
            Out.Add(N, V ? V->GetString() : TEXT("<missing>"));
        }
        return Out;
    }

    /** A hand-built grassy landscape in World: NxN components of 63 quads (63 m at scale 100), one grass
     *  variety (a cube, 300 per 10 m², end cull 20 m → must-have 26 m, discard 28 m), synthetic grass
     *  maps (no material, no GPU). Must go into a GAME world: an editor world's landscape tick re-derives
     *  each component's grass types from its material (LandscapeSubsystem.cpp `!bIsGameWorld`), and this
     *  landscape has none. */
    namespace GrassLandscape
    {
        constexpr int32 N = 4;
        constexpr int32 Quads = 63;
        constexpr double Scale = 100.0;

        ALandscape* Spawn(UWorld* World)
        {
            ALandscape* Landscape = World->SpawnActor<ALandscape>(FVector::ZeroVector, FRotator::ZeroRotator);
            check(Landscape);
            Landscape->SetActorScale3D(FVector(Scale));
            Landscape->ComponentSizeQuads = Quads;
            Landscape->SubsectionSizeQuads = Quads;
            Landscape->NumSubsections = 1;

            ULandscapeGrassType* GrassType = NewObject<ULandscapeGrassType>(GetTransientPackage());
            FGrassVariety& V = GrassType->GrassVarieties.AddDefaulted_GetRef();
            V.GrassMesh = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube"));
            V.GrassDensity.Default = 300.0f;        V.GrassDensityQuality.Default = 300.0f;
            V.StartCullDistance.Default = 1000;     V.StartCullDistanceQuality.Default = 1000;
            V.EndCullDistance.Default = 2000;       V.EndCullDistanceQuality.Default = 2000;

            const int32 Verts = Quads + 1;
            // A flat heightmap: registering a component makes the engine hash its heightmap's source.
            TArray64<uint8> Flat;
            Flat.SetNumZeroed(int64(Verts) * Verts * 4);
            for (int64 i = 0; i < Flat.Num(); i += 4) { Flat[i + 2] = 128; }   // BGRA: R is the height's high byte
            UTexture2D* Heightmap = NewObject<UTexture2D>(Landscape, NAME_None, RF_Transient);
            Heightmap->Source.Init(Verts, Verts, 1, 1, TSF_BGRA8, Flat.GetData());

            for (int32 X = 0; X < N; ++X)
            {
                for (int32 Y = 0; Y < N; ++Y)
                {
                    ULandscapeComponent* C = NewObject<ULandscapeComponent>(Landscape, NAME_None, RF_Transient);
                    C->SetSectionBase(FIntPoint(X * Quads, Y * Quads));
                    C->ComponentSizeQuads = Quads;
                    C->SubsectionSizeQuads = Quads;
                    C->NumSubsections = 1;
                    C->CachedLocalBox = FBox(FVector(0, 0, -1), FVector(Quads, Quads, 1));
                    C->SetRelativeTransform(FTransform(FQuat::Identity,
                        FVector(X * Quads * Scale, Y * Quads * Scale, 0.0), FVector(Scale)));
                    C->UpdateComponentToWorld();
                    C->UpdateBounds();
                    C->SetNamedGrassTypes({ { FName(TEXT("G")), GrassType } });

                    // Synthetic grass map: Verts² heights at mid-range (z = 0), then the weights.
                    FLandscapeComponentGrassData& D = *C->GrassData;
                    D.NumElements = Verts * Verts;
                    D.HeightWeightData.SetNumZeroed(Verts * Verts * 3);
                    uint16* H = reinterpret_cast<uint16*>(D.HeightWeightData.GetData());
                    for (int32 i = 0; i < Verts * Verts; ++i) { H[i] = 32768; }
                    D.WeightOffsets.Add(FName(TEXT("G")), Verts * Verts * 2);
                    FMemory::Memset(D.HeightWeightData.GetData() + Verts * Verts * 2, 255, Verts * Verts);
                    Landscape->LandscapeComponents.Add(C);
                    // Registered, as a real landscape's are: UE 5.9's UpdateGrass skips a component that is not.
                    // Hidden, so no scene proxy is made: there is no render data to draw.
                    C->SetHeightmap(Heightmap);
                    C->SetVisibility(false);
                    C->RegisterComponent();
                }
            }
            return Landscape;
        }

        /** Errors the running test unless the engine builds grass instances on Landscape at a camera over it: a test that
         *  finds no grass resident can otherwise pass on a landscape that never grows any. Leaves none resident. Call
         *  before anything holds the grass cvars. */
        void RequireGrass(ALandscape* Landscape)
        {
            Landscape->UpdateGrass({ FVector(3150, 3150, 200) }, /*bForceSync=*/true);
            const FRSLandscapeGrassFrame Grown = FRSLandscapeGrassControl::Describe(Landscape->GetWorld());
            Landscape->FlushGrassComponents(nullptr, /*bFlushGrassMaps=*/false);
            FAutomationTestBase* Test = FAutomationTestFramework::Get().GetCurrentTest();
            if (Test && (Grown.Components <= 0 || Grown.Instances <= 0))
            {
                Test->AddError(FString::Printf(TEXT("FIXTURE: the hand-built landscape grows no grass (%d components, %lld "
                    "instances at a camera over it), so this test judges nothing"), Grown.Components, int64(Grown.Instances)));
            }
        }
    }

    /** The controller fixture's world plus GrassLandscape. grass.MaxInstancesPerComponent 1024 (the
     *  engine's floor) splits each component into 4x4 subsections of 15.75 m, so the 26–28 m band
     *  between creating and keeping holds subsections a history could leave behind. */
    struct FGrassWorld : RealisticSensorsTests::FControllerFixture
    {
        IConsoleVariable* MaxPerComp = IConsoleManager::Get().FindConsoleVariable(TEXT("grass.MaxInstancesPerComponent"));

        ALandscape* Landscape = nullptr;

        explicit FGrassWorld(bool bWithGrass = true)
        {
            if (!bWithGrass) { return; }
            if (MaxPerComp) { MaxPerComp->Set(TEXT("1024"), ECVF_SetByCode); }
            Landscape = GrassLandscape::Spawn(World);
            GrassLandscape::RequireGrass(Landscape);
        }

        ~FGrassWorld()
        {
            if (Landscape)
            {
                Landscape->FlushGrassComponents(nullptr, /*bFlushGrassMaps=*/false);
                if (MaxPerComp) { MaxPerComp->Unset(ECVF_SetByCode); }   // value AND priority back
            }
        }

        /** Engine-default bands (whatever the process holds), flush, force-sync build at Cams. */
        FRSLandscapeGrassFrame Oracle(const TArray<FVector>& Cams)
        {
            Landscape->FlushGrassComponents(nullptr, false);
            Landscape->UpdateGrass(Cams, /*bForceSync=*/true);
            return FRSLandscapeGrassControl::Describe(World);
        }

        int32 Comps() const { return FRSLandscapeGrassControl::Describe(World).Components; }
    };

    // Positions (cm) on the 252 m square: the centre of a corner component, the middle, an edge, far
    // off it; and a pair 27 m apart (PD → PE): the subsection holding PD ([1575, 3150] in x) lies 27 m
    // from PE — outside the 26 m create band, inside the 28 m discard band — so a trim that kept the
    // discard band would carry it into PE's frame, and only a history would have built it.
    const FVector PA(3150, 3150, 200), PB(12600, 12600, 200), PC(22000, 3000, 200), PFar(1.0e6, 1.0e6, 200);
    const FVector PD(3000, 3000, 200), PE(5850, 3000, 200);
}

// ------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLandscapeGrassEngineFreezeTest,
    "RealisticSensors.LandscapeGrass.EngineFreeze", TestFlags)

bool FRSLandscapeGrassEngineFreezeTest::RunTest(const FString& Parameters)
{
    // THE PIN. Every semantic below was read from the engine's LandscapeGrass.cpp (ADR-0036). Another
    // engine may keep the names and change the meaning; re-read the cited lines, re-run this test,
    // then add the version — never add it to make the test pass. Pinned to the PATCH level, so a
    // hotfix fails here loudly: a hotfix keeps Major.Minor and the BuildId, and can still touch grass.
    // NOTE: the RUNNING engine's version (FEngineVersion::Current), not ENGINE_*_VERSION: a module
    // compiled against one hotfix's headers loads into the next (same BuildId), and the semantics live in the
    // engine's Landscape module, not in ours.
    // Re-verified on 5.9.0 (CL 61469031; 2026-12-28) against 5.8.4: UpdateGrass now skips a landscape component that is
    // not registered (an ensure), and ULandscapeSubsystem::RegenerateGrass waits while every component is being
    // re-registered. The bands, the keep-alive, the trim, the caps, the tick interval and the tick's cameras are
    // unchanged; UnrealClient.cpp's view registration too. The reads on 5.8.2 to 5.8.4 are in ADR-0036.
    static const TCHAR* VerifiedEngines[] = { TEXT("5.9.0") };
    const FEngineVersion& Running = FEngineVersion::Current();
    const FString RunningVersion = FString::Printf(TEXT("%u.%u.%u"), Running.GetMajor(), Running.GetMinor(), Running.GetPatch());
    bool bVerified = false;
    FString VerifiedList;
    for (const TCHAR* V : VerifiedEngines)
    {
        bVerified |= RunningVersion == V;
        VerifiedList += (VerifiedList.IsEmpty() ? TEXT("") : TEXT(", ")) + FString(V);
    }
    if (!bVerified)
    {
        AddError(FString::Printf(TEXT("engine %s: deterministic landscape grass was verified on %s only — re-verify "
            "ADR-0036's cited grass semantics on this engine, then add it to this pin"), *Running.ToString(), *VerifiedList));
    }

    FFrameNumberGuard FrameGuard;
    FGrassWorld Fx;
    const TMap<FString, FString> Before = ReadHeld();
    TMap<FString, uint32> BeforeSetBy;
    for (const TCHAR* N : HeldCVars) { BeforeSetBy.Add(N, SetByOf(N)); }

    // (1) CREATE BAND. Control first: with the engine's bands, the engine's own amortised call at a
    //     camera over the grass creates components.
    Fx.Landscape->UpdateGrass({ PA });
    const int32 EngineCreated = Fx.Comps();
    TestTrue(TEXT("control: the engine's amortised UpdateGrass creates grass at a camera over it"), EngineCreated > 0);
    Fx.Landscape->FlushGrassComponents(nullptr, false);

    FRSLandscapeGrassControl Control;
    FString Err;
    if (!TestTrue(FString::Printf(TEXT("deterministic session begins (%s)"), *Err),
                  Control.BeginSession(Fx.World, ERSLandscapeGrassMode::Deterministic, Err)))
    {
        return false;
    }
    for (int32 i = 0; i < 10; ++i)
    {
        GFrameNumber += 1;
        Fx.Landscape->UpdateGrass({ PA, PB, PC });   // what ULandscapeSubsystem::Tick calls
    }
    TestEqual(TEXT("held: a negative create band means the engine's tick creates NOTHING"), Fx.Comps(), 0);

    // (2) KEEP-ALIVE. RS builds at PA; the engine's tick then runs with its camera far away for many
    //     frames. Held: nothing is discarded.
    GFrameNumber += 1;
    const FRSLandscapeGrassFrame Built = Control.PrepareCapture(Fx.World, { PA });
    TestTrue(TEXT("RS's build made grass"), Built.Components > 0);
    for (int32 i = 0; i < Built.Components + 5; ++i)
    {
        GFrameNumber += 1000;   // far past MinFramesToKeepGrass x the tick interval
        Fx.Landscape->UpdateGrass({ PFar });
    }
    const FRSLandscapeGrassFrame After = FRSLandscapeGrassControl::Describe(Fx.World);
    TestEqual(TEXT("held: the keep-alive means the engine's tick discards NOTHING (components)"), After.Components, Built.Components);
    TestEqual(TEXT("held: ... and the set is unchanged (hash)"), After.SetHash, Built.SetHash);

    // (3) RESTORE AT STOP — the value and the original SetBy priority.
    Control.EndSession();
    const TMap<FString, FString> AfterStop = ReadHeld();
    for (const TCHAR* N : HeldCVars)
    {
        TestEqual(FString::Printf(TEXT("%s restored at stop"), N), AfterStop[N], Before[N]);
        TestEqual(FString::Printf(TEXT("%s priority restored at stop"), N), SetByOf(N), BeforeSetBy[N]);
    }

    // Control for (2): with the engine's bands and a zero keep-alive time, the same far-camera ticks
    // DO discard — so (2) held only because of the hold.
    IConsoleVariable* KeepTime = IConsoleManager::Get().FindConsoleVariable(TEXT("grass.MinTimeToKeepGrass"));
    KeepTime->Set(TEXT("0"), ECVF_SetByCode);
    for (int32 i = 0; i < Built.Components + 5; ++i)
    {
        GFrameNumber += 1000;
        Fx.Landscape->UpdateGrass({ PFar });
    }
    TestEqual(TEXT("control: unheld, the engine's tick discards the grass a far camera no longer touches"), Fx.Comps(), 0);
    KeepTime->Unset(ECVF_SetByCode);
    return true;
}

// ------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLandscapeGrassIncrementalOracleTest,
    "RealisticSensors.LandscapeGrass.IncrementalMatchesOracle", TestFlags)

bool FRSLandscapeGrassIncrementalOracleTest::RunTest(const FString& Parameters)
{
    FFrameNumberGuard FrameGuard;
    FGrassWorld Fx;
    const TArray<TArray<FVector>> Poses = { { PA }, { PB }, { PC }, { PA, PC }, { PFar }, { PB, PA }, { PD }, { PE } };

    TArray<FRSLandscapeGrassFrame> Oracle;
    for (const TArray<FVector>& P : Poses) { Oracle.Add(Fx.Oracle(P)); }
    Fx.Landscape->FlushGrassComponents(nullptr, false);
    TestTrue(TEXT("the poses are distinguishable (A and B build different sets)"), Oracle[0].SetHash != Oracle[1].SetHash);
    TestEqual(TEXT("a far pose builds nothing"), Oracle[4].Components, 0);

    // Three visiting orders, each in a fresh session with a history from the previous one.
    const TArray<TArray<int32>> Orders = { { 0, 1, 2, 3, 4, 5, 6, 7 }, { 7, 6, 5, 4, 3, 2, 1, 0 }, { 2, 0, 5, 6, 7, 1, 4, 3, 0, 2 } };
    for (int32 o = 0; o < Orders.Num(); ++o)
    {
        FRSLandscapeGrassControl Control;
        FString Err;
        if (!TestTrue(TEXT("session begins"), Control.BeginSession(Fx.World, ERSLandscapeGrassMode::Deterministic, Err))) { return false; }
        // A control's FIRST owned capture also builds the member-level seed (far from every camera,
        // culled from view, trimmed by the next build), so that frame is oracle + seed by design:
        // take it as a warm-up, as a session's warm-up frame does.
        GFrameNumber += 1;
        Control.PrepareCapture(Fx.World, { PFar });
        for (const int32 k : Orders[o])
        {
            GFrameNumber += 1;
            const FRSLandscapeGrassFrame F = Control.PrepareCapture(Fx.World, Poses[k]);
            TestFalse(TEXT("an ordinary capture takes the incremental path"), Control.LastBuildFlushed());
            TestEqual(FString::Printf(TEXT("order %d pose %d: the resident set is the oracle's (hash)"), o, k), F.SetHash, Oracle[k].SetHash);
            TestEqual(FString::Printf(TEXT("order %d pose %d: ... (components)"), o, k), F.Components, Oracle[k].Components);
            TestEqual(FString::Printf(TEXT("order %d pose %d: ... (instances)"), o, k), F.Instances, Oracle[k].Instances);
        }
        Control.EndSession();
    }
    return true;
}

// ------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLandscapeGrassSameFrameTest,
    "RealisticSensors.LandscapeGrass.SameFrameFallback", TestFlags)

bool FRSLandscapeGrassSameFrameTest::RunTest(const FString& Parameters)
{
    FFrameNumberGuard FrameGuard;
    FGrassWorld Fx;
    const FRSLandscapeGrassFrame OracleC = Fx.Oracle({ PC });
    Fx.Landscape->FlushGrassComponents(nullptr, false);

    FRSLandscapeGrassControl Control;
    FString Err;
    if (!TestTrue(TEXT("session begins"), Control.BeginSession(Fx.World, ERSLandscapeGrassMode::Deterministic, Err))) { return false; }
    GFrameNumber += 1;
    Control.PrepareCapture(Fx.World, { PA });
    // SAME engine frame: PA's subsections were touched this frame, so the trim cannot see them as stale.
    const FRSLandscapeGrassFrame F = Control.PrepareCapture(Fx.World, { PC });
    TestTrue(TEXT("a second capture in the same frame takes the flush path"), Control.LastBuildFlushed());
    TestEqual(TEXT("... and its set is the oracle's (hash)"), F.SetHash, OracleC.SetHash);
    TestEqual(TEXT("... (components)"), F.Components, OracleC.Components);
    GFrameNumber += 1;
    const FRSLandscapeGrassFrame G = Control.PrepareCapture(Fx.World, { PC });
    TestFalse(TEXT("the next frame's capture is incremental again"), Control.LastBuildFlushed());
    TestEqual(TEXT("... with the same set"), G.SetHash, OracleC.SetHash);
    Control.EndSession();
    return true;
}

// ------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLandscapeGrassRefusedStartKeepsSharedNamesTest,
    "RealisticSensors.LandscapeGrass.RefusedStartKeepsSharedNameReport", TestFlags)

bool FRSLandscapeGrassRefusedStartKeepsSharedNamesTest::RunTest(const FString& Parameters)
{
    // A start refused for landscape grass leaves the running session untouched (RefusesHigherPriority):
    // that includes the actor-name report the replies carry (`actor_names`, built from the running
    // session's begin: FRsNameReport; the timestep refusal is RealisticSensors.Names.Report.
    // RefusedStartLeavesTheReportUntouched).
    FGrassWorld Fx;
    USensorWorldSubsystem* WS = Fx.World->GetSubsystem<USensorWorldSubsystem>();
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    auto SpawnTracked = [&Fx](const TCHAR* Name)
    {
        FActorSpawnParameters P;
        P.Name = FName(Name);
        AActor* A = Fx.World->SpawnActor<AActor>(AActor::StaticClass(), FTransform::Identity, P);
        A->Tags.Add(FName(TEXT("RS_Name=GrassTwin")));
        A->Tags.Add(FName(TEXT("RS_Track")));
        return A;
    };
    /** The `shared` entry's actor_count for the pair in the running session's report; -1 when none. */
    auto SharedActorCount = [WS]()
    {
        const TSharedRef<FJsonObject> Report = FRsNameReport::Build(WS->GetNameLedger(), WS->GetWorld(),
            WS->GetNameLedger().GetSessionBeganSeq(WS->GetCaptureDriver().GetLastSessionKey()));
        const TArray<TSharedPtr<FJsonValue>>* Shared = nullptr;
        int32 Count = -1;
        if (Report->TryGetArrayField(TEXT("shared"), Shared) && Shared->Num() == 1) { (*Shared)[0]->AsObject()->TryGetNumberField(TEXT("actor_count"), Count); }
        return Report->GetIntegerField(TEXT("shared_count")) == 1 ? Count : -1;
    };
    SpawnTracked(TEXT("GrassTwin_A"));
    SpawnTracked(TEXT("GrassTwin_B"));

    // The name ledger's clash Error, once for the name (FRsNameLedger::Note).
    AddExpectedErrorPlain(TEXT("are both written under the name"), EAutomationExpectedErrorFlags::Contains, 1);
    TestTrue(TEXT("an engine session runs"),
        WS->StartRecording(ERSRecordingMode::Manual, 0.1f, TEXT("GrassSharedNames"), TEXT("RealisticSensorsTests"),
                           ERSLandscapeGrassMode::Engine));
    const FString Running = WS->GetCurrentSession().SessionId;
    const uint64 RunningKey = WS->GetCaptureDriver().GetSessionKey();
    TestEqual(TEXT("precondition: the pair is reported shared"), SharedActorCount(), 2);

    IConsoleVariable* V = IConsoleManager::Get().FindConsoleVariable(TEXT("grass.MinTimeToKeepGrass"));
    const FString SavedValue = V->GetString();
    V->Set(*SavedValue, ECVF_SetByConsole);   // as a console command would: deterministic cannot hold it
    AddExpectedErrorPlain(TEXT("StartRecording refused"), EAutomationExpectedErrorFlags::Contains, 1);
    TestFalse(TEXT("StartRecording(deterministic) over it is refused"),
        WS->StartRecording(ERSRecordingMode::Manual, 0.1f, TEXT("GrassSharedNames2"), TEXT("RealisticSensorsTests"),
                           ERSLandscapeGrassMode::Deterministic));
    V->Unset(ECVF_SetByConsole);
    TestTrue(TEXT("the running session was not stopped"), WS->IsRecording() && WS->GetCurrentSession().SessionId == Running);
    TestTrue(TEXT("...and the replies still report from its begin"), WS->GetCaptureDriver().GetLastSessionKey() == RunningKey);

    TestEqual(TEXT("the report is as it was"), SharedActorCount(), 2);
    // ...and a third actor of that name written now joins the two (no second Error: once per name).
    WS->RegisterTrackedActor(SpawnTracked(TEXT("GrassTwin_C")));
    TestEqual(TEXT("the arrival joins the two"), SharedActorCount(), 3);

    WS->StopRecording();
    return true;
}

// ------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLandscapeGrassRefusesPriorityTest,
    "RealisticSensors.LandscapeGrass.RefusesHigherPriority", TestFlags)

bool FRSLandscapeGrassRefusesPriorityTest::RunTest(const FString& Parameters)
{
    FGrassWorld Fx;
    USensorWorldSubsystem* WS = Fx.World->GetSubsystem<USensorWorldSubsystem>();
    USensorApiSubsystem* Api = Fx.World->GetSubsystem<USensorApiSubsystem>();
    if (!WS || !Api) { AddError(TEXT("world subsystems missing")); return false; }

    IConsoleVariable* V = IConsoleManager::Get().FindConsoleVariable(TEXT("grass.MinTimeToKeepGrass"));
    const EConsoleVariableFlags SavedFlags = V->GetFlags();
    const FString SavedValue = V->GetString();
    V->Set(*SavedValue, ECVF_SetByConsole);   // as a console command would (only Temp and Console outrank Code)
    const TMap<FString, FString> Before = ReadHeld();

    FString Why;
    TestFalse(TEXT("CanOwnGrass refuses a held cvar set at console priority"), FRSLandscapeGrassControl::CanOwnGrass(Why));
    TestTrue(TEXT("... and names it"), Why.Contains(TEXT("grass.MinTimeToKeepGrass")));

    FRSLandscapeGrassControl Control;
    FString Err;
    TestFalse(TEXT("BeginSession(deterministic) is refused"), Control.BeginSession(Fx.World, ERSLandscapeGrassMode::Deterministic, Err));
    TestFalse(TEXT("... and owns nothing"), Control.IsOwning());
    TestTrue(TEXT("... nothing is held"), ReadHeld().OrderIndependentCompareEqual(Before));

    AddExpectedErrorPlain(TEXT("StartRecording refused"), EAutomationExpectedErrorFlags::Contains, 2);
    TestFalse(TEXT("StartRecording(deterministic) is refused"),
        WS->StartRecording(ERSRecordingMode::Manual, 0.1f, TEXT("GrassRefusedBP"), TEXT("RealisticSensorsTests"),
                           ERSLandscapeGrassMode::Deterministic));
    TestTrue(TEXT("... with a reason naming the cvar"), WS->GetLastStartRefusal().Contains(TEXT("grass.MinTimeToKeepGrass")));
    TestFalse(TEXT("... and no session runs"), WS->IsRecording());

    // The Blueprint/C++ path refuses BEFORE it stops a running session, too.
    TestTrue(TEXT("an engine session runs"),
        WS->StartRecording(ERSRecordingMode::Manual, 0.1f, TEXT("GrassRunningBP"), TEXT("RealisticSensorsTests"),
                           ERSLandscapeGrassMode::Engine));
    const FString RunningBP = WS->GetCurrentSession().SessionId;
    TestFalse(TEXT("StartRecording(deterministic) over it is refused"),
        WS->StartRecording(ERSRecordingMode::Manual, 0.1f, TEXT("GrassRefusedBP2"), TEXT("RealisticSensorsTests"),
                           ERSLandscapeGrassMode::Deterministic));
    TestTrue(TEXT("... and the running session was NOT stopped"),
             WS->IsRecording() && WS->GetCurrentSession().SessionId == RunningBP);
    WS->StopRecording();

    // The RPC refuses BEFORE its takeover: a running (engine) session survives the refused request.
    TestTrue(TEXT("an engine session starts"),
        WS->StartRecording(ERSRecordingMode::Manual, 0.1f, TEXT("GrassRunning"), TEXT("RealisticSensorsTests"),
                           ERSLandscapeGrassMode::Engine));
    const FString RunningId = WS->GetCurrentSession().SessionId;
    TSharedPtr<FJsonObject> P = MakeShared<FJsonObject>();
    P->SetStringField(TEXT("mode"), TEXT("Manual"));
    P->SetStringField(TEXT("session_name"), TEXT("GrassRefusedRpc"));
    P->SetStringField(TEXT("output_path"), TEXT("RealisticSensorsTests"));
    P->SetBoolField(TEXT("force"), true);
    P->SetStringField(TEXT("landscape_grass"), TEXT("deterministic"));
    int32 Code = 0;
    FString Msg;
    const TSharedPtr<FJsonObject> Reply = Api->InvokeMethod(TEXT("start_recording"), P, Code, Msg);
    TestFalse(TEXT("start_recording(deterministic) is refused"), Reply.IsValid());
    TestEqual(TEXT("... with -32602"), Code, -32602);
    TestTrue(TEXT("... naming the cvar"), Msg.Contains(TEXT("grass.MinTimeToKeepGrass")));
    TestTrue(TEXT("... and the running session was NOT taken over"),
             WS->IsRecording() && WS->GetCurrentSession().SessionId == RunningId);
    WS->StopRecording();

    V->Unset(ECVF_SetByConsole);
    TestEqual(TEXT("cleanup: the cvar's priority is back"), uint32(V->GetFlags()) & uint32(ECVF_SetByMask),
              uint32(SavedFlags) & uint32(ECVF_SetByMask));
    FString After;
    TestTrue(TEXT("cleanup: the cvar is ownable again"), FRSLandscapeGrassControl::CanOwnGrass(After));
    return true;
}

// ------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLandscapeGrassRefusedHoldKeepsRunningTest,
    "RealisticSensors.LandscapeGrass.RefusedHoldKeepsRunningSession", TestFlags)

bool FRSLandscapeGrassRefusedHoldKeepsRunningTest::RunTest(const FString& Parameters)
{
    // The one refusal CanBegin cannot see: a held cvar whose write does not land (here a change
    // callback that puts the old value back, as a cvar sink that clamps would). It is known only by
    // writing, so StartRecording takes the new session's hold BEFORE it stops the running one; it
    // used to stop the running session first and then be refused, leaving no session at all.
    FGrassWorld Fx;
    USensorWorldSubsystem* WS = Fx.World->GetSubsystem<USensorWorldSubsystem>();
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }

    IConsoleVariable* V = IConsoleManager::Get().FindConsoleVariable(TEXT("grass.MinTimeToKeepGrass"));
    const FString Original = V->GetString();
    const uint32 OriginalSetBy = SetByOf(TEXT("grass.MinTimeToKeepGrass"));
    const TMap<FString, FString> Before = ReadHeld();
    bool bReverting = false;
    const FDelegateHandle Revert = V->OnChangedDelegate().AddLambda([&bReverting, Original](IConsoleVariable* Var)
    {
        if (bReverting || Var->GetFloat() < 1.0e8f) { return; }   // only the held keep-alive is undone
        TGuardValue<bool> Guard(bReverting, true);
        Var->Set(*Original, ECVF_SetByCode);
    });

    TestTrue(TEXT("an engine session runs"),
        WS->StartRecording(ERSRecordingMode::Manual, 0.1f, TEXT("GrassHoldRunning"), TEXT("RealisticSensorsTests"),
                           ERSLandscapeGrassMode::Engine));
    const FString Running = WS->GetCurrentSession().SessionId;

    AddExpectedErrorPlain(TEXT("StartRecording refused"), EAutomationExpectedErrorFlags::Contains, 1);
    TestFalse(TEXT("StartRecording(deterministic) over it is refused: the keep-alive write does not land"),
        WS->StartRecording(ERSRecordingMode::Manual, 0.1f, TEXT("GrassHoldRefused"), TEXT("RealisticSensorsTests"),
                           ERSLandscapeGrassMode::Deterministic));
    TestTrue(TEXT("... with a reason naming the cvar"), WS->GetLastStartRefusal().Contains(TEXT("grass.MinTimeToKeepGrass")));
    TestTrue(TEXT("... and the running session was NOT stopped"),
             WS->IsRecording() && WS->GetCurrentSession().SessionId == Running);
    TestEqual(TEXT("... and it still records engine grass"), WS->GetLandscapeGrassRecord(), FString(TEXT("engine")));
    TestTrue(TEXT("... and nothing is held"), ReadHeld().OrderIndependentCompareEqual(Before));

    V->OnChangedDelegate().Remove(Revert);
    WS->StopRecording();
    TestEqual(TEXT("cleanup: the cvar's value is back"), V->GetString(), Original);
    TestEqual(TEXT("cleanup: the cvar's priority is back"), SetByOf(TEXT("grass.MinTimeToKeepGrass")), OriginalSetBy);
    return true;
}

// ------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLandscapeGrassRpcRefusedHoldKeepsRunningTest,
    "RealisticSensors.LandscapeGrass.RpcRefusedHoldKeepsRunningSession", TestFlags)

bool FRSLandscapeGrassRpcRefusedHoldKeepsRunningTest::RunTest(const FString& Parameters)
{
    // RefusedHoldKeepsRunningSession over the RPC. The start_recording handler used to stop the running session
    // itself (and, for a fresh start into that session's folder, delete the folder) before StartRecording's grass
    // write could be refused, leaving no session. Now the one start (StartRecordingSession) begins the hold before its
    // stop: refused, the running session runs on and its folder keeps its files. CanBegin passes (the write is
    // refused by a change callback), so the handler's own grass check lets the call through.
    FGrassWorld Fx;
    USensorWorldSubsystem* WS = Fx.World->GetSubsystem<USensorWorldSubsystem>();
    USensorApiSubsystem* Api = Fx.World->GetSubsystem<USensorApiSubsystem>();
    if (!WS || !Api) { AddError(TEXT("world subsystems missing")); return false; }

    IConsoleVariable* V = IConsoleManager::Get().FindConsoleVariable(TEXT("grass.MinTimeToKeepGrass"));
    const FString Original = V->GetString();
    const TMap<FString, FString> Before = ReadHeld();
    bool bReverting = false;
    const FDelegateHandle Revert = V->OnChangedDelegate().AddLambda([&bReverting, Original](IConsoleVariable* Var)
    {
        if (bReverting || Var->GetFloat() < 1.0e8f) { return; }   // only the held keep-alive is undone
        TGuardValue<bool> Guard(bReverting, true);
        Var->Set(*Original, ECVF_SetByCode);
    });

    const TCHAR* RunningName = TEXT("GrassRpcHoldRunning");
    const FString RunningDir = USensorWorldSubsystem::ResolveSessionOutputPath(TEXT("RealisticSensorsTests"), RunningName);
    USensorWorldSubsystem::ClearSessionFolder(RunningDir);
    TestTrue(TEXT("an engine session runs"),
        WS->StartRecording(ERSRecordingMode::Manual, 0.1f, RunningName, TEXT("RealisticSensorsTests"),
                           ERSLandscapeGrassMode::Engine));
    const FString Running = WS->GetCurrentSession().SessionId;
    const FString Kept = FPaths::Combine(RunningDir, TEXT("kept.txt"));
    FFileHelper::SaveStringToFile(TEXT("x"), *Kept);

    auto Start = [Api](const TCHAR* Session, bool bFresh, int32& Code, FString& Msg)
    {
        TSharedPtr<FJsonObject> P = MakeShared<FJsonObject>();
        P->SetStringField(TEXT("mode"), TEXT("Manual"));
        P->SetStringField(TEXT("session_name"), Session);
        P->SetStringField(TEXT("output_path"), TEXT("RealisticSensorsTests"));
        P->SetBoolField(TEXT("force"), true);
        P->SetBoolField(TEXT("fresh"), bFresh);
        P->SetStringField(TEXT("landscape_grass"), TEXT("deterministic"));
        return Api->InvokeMethod(TEXT("start_recording"), P, Code, Msg);
    };
    int32 Code = 0;
    FString Msg;
    AddExpectedErrorPlain(TEXT("StartRecording refused"), EAutomationExpectedErrorFlags::Contains, 2);

    TestFalse(TEXT("start_recording(deterministic, force) over it is refused: the keep-alive write does not land"),
              Start(TEXT("GrassRpcHoldRefused"), /*bFresh*/ false, Code, Msg).IsValid());
    TestEqual(TEXT("... with -32602"), Code, -32602);
    TestTrue(FString::Printf(TEXT("... naming the cvar (%s)"), *Msg), Msg.Contains(TEXT("grass.MinTimeToKeepGrass")));
    TestTrue(TEXT("... and the running session was NOT stopped"),
             WS->IsRecording() && WS->GetCurrentSession().SessionId == Running);
    TestTrue(TEXT("... and nothing is held"), ReadHeld().OrderIndependentCompareEqual(Before));

    TestFalse(TEXT("start_recording(deterministic, force, fresh) into the running session's folder is refused"),
              Start(RunningName, /*bFresh*/ true, Code, Msg).IsValid());
    TestEqual(TEXT("... with -32602"), Code, -32602);
    TestTrue(TEXT("... and the running session was NOT stopped"),
             WS->IsRecording() && WS->GetCurrentSession().SessionId == Running);
    TestTrue(TEXT("... and its folder was NOT deleted"), FPaths::FileExists(Kept));
    TestTrue(TEXT("... and nothing is held"), ReadHeld().OrderIndependentCompareEqual(Before));

    V->OnChangedDelegate().Remove(Revert);
    WS->StopRecording();
    USensorWorldSubsystem::ClearSessionFolder(RunningDir);
    return true;
}

// ------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLandscapeGrassFreshRefusedHoldClearsNothingTest,
    "RealisticSensors.LandscapeGrass.FreshRefusedHoldClearsNothing", TestFlags)

bool FRSLandscapeGrassFreshRefusedHoldClearsNothingTest::RunTest(const FString& Parameters)
{
    // The C++ door (StartRecordingSession), fresh into the running session's own folder with a grass write that does
    // not land: the delete waits for the stop, the hold is refused before it, so nothing was deleted and the result
    // must say so (bClearedExisting false), the folder keeps its file and the running session runs on.
    FGrassWorld Fx;
    USensorWorldSubsystem* WS = Fx.World->GetSubsystem<USensorWorldSubsystem>();
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }

    IConsoleVariable* V = IConsoleManager::Get().FindConsoleVariable(TEXT("grass.MinTimeToKeepGrass"));
    const FString Original = V->GetString();
    bool bReverting = false;
    const FDelegateHandle Revert = V->OnChangedDelegate().AddLambda([&bReverting, Original](IConsoleVariable* Var)
    {
        if (bReverting || Var->GetFloat() < 1.0e8f) { return; }   // only the held keep-alive is undone
        TGuardValue<bool> Guard(bReverting, true);
        Var->Set(*Original, ECVF_SetByCode);
    });

    const TCHAR* RunningName = TEXT("GrassFreshHoldRunning");
    const FString RunningDir = USensorWorldSubsystem::ResolveSessionOutputPath(TEXT("RealisticSensorsTests"), RunningName);
    USensorWorldSubsystem::ClearSessionFolder(RunningDir);
    TestTrue(TEXT("an engine session runs"),
        WS->StartRecording(ERSRecordingMode::Manual, 0.1f, RunningName, TEXT("RealisticSensorsTests"),
                           ERSLandscapeGrassMode::Engine));
    const FString Running = WS->GetCurrentSession().SessionId;
    const FString Kept = FPaths::Combine(RunningDir, TEXT("kept.txt"));
    FFileHelper::SaveStringToFile(TEXT("x"), *Kept);

    FRSStartRecordingRequest Request;
    Request.Mode = ERSRecordingMode::Manual;
    Request.Timestep = 0.1f;
    Request.SessionName = RunningName;
    Request.OutputPath = TEXT("RealisticSensorsTests");
    Request.LandscapeGrass = ERSLandscapeGrassMode::Deterministic;
    Request.bFresh = true;
    AddExpectedErrorPlain(TEXT("StartRecording refused"), EAutomationExpectedErrorFlags::Contains, 1);
    const FRSStartRecordingResult R = WS->StartRecordingSession(Request);
    TestFalse(TEXT("the fresh deterministic start into the running folder is refused"), R.bStarted);
    TestEqual(TEXT("... for the grass"), R.Refusal, ERSStartRefusal::LandscapeGrass);
    TestFalse(TEXT("... and the result says nothing was cleared"), R.bClearedExisting);
    TestFalse(TEXT("... no session was stopped"), R.Stopped.IsSet());
    TestTrue(TEXT("... the folder keeps its file"), FPaths::FileExists(Kept));
    TestTrue(TEXT("... and the running session runs on"),
             WS->IsRecording() && WS->GetCurrentSession().SessionId == Running);

    V->OnChangedDelegate().Remove(Revert);
    WS->StopRecording();
    USensorWorldSubsystem::ClearSessionFolder(RunningDir);
    return true;
}

// ------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLandscapeGrassRestartHandsHoldOverTest,
    "RealisticSensors.LandscapeGrass.RestartHandsHoldOver", TestFlags)

bool FRSLandscapeGrassRestartHandsHoldOverTest::RunTest(const FString& Parameters)
{
    // StartRecording over a running session begins the new session's grass before it stops the old
    // one. Deterministic over deterministic hands the hold over unbroken (the originals it saved come
    // with it); engine over deterministic releases it at the old session's stop; deterministic over
    // engine holds. Whatever the order, the last stop gives back every held cvar's value and priority.
    FGrassWorld Fx;
    USensorWorldSubsystem* WS = Fx.World->GetSubsystem<USensorWorldSubsystem>();
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }

    const TMap<FString, FString> Before = ReadHeld();
    TMap<FString, uint32> BeforeSetBy;
    for (const TCHAR* N : HeldCVars) { BeforeSetBy.Add(N, SetByOf(N)); }
    auto Start = [WS](const TCHAR* Name, ERSLandscapeGrassMode Mode)
    {
        return WS->StartRecording(ERSRecordingMode::Manual, 0.1f, Name, TEXT("RealisticSensorsTests"), Mode);
    };

    TestTrue(TEXT("a deterministic session starts"), Start(TEXT("GrassHandA"), ERSLandscapeGrassMode::Deterministic));
    const TMap<FString, FString> Frozen = ReadHeld();
    TestFalse(TEXT("... and holds the cvars"), Frozen.OrderIndependentCompareEqual(Before));

    TestTrue(TEXT("deterministic over deterministic starts"), Start(TEXT("GrassHandB"), ERSLandscapeGrassMode::Deterministic));
    TestTrue(TEXT("... the hold is unbroken"), ReadHeld().OrderIndependentCompareEqual(Frozen));
    TestTrue(TEXT("... and owned by the new session"), WS->IsLandscapeGrassOwned());
    TestEqual(TEXT("... which records it"), WS->GetLandscapeGrassRecord(), FString(TEXT("deterministic")));

    TestTrue(TEXT("engine over deterministic starts"), Start(TEXT("GrassHandC"), ERSLandscapeGrassMode::Engine));
    TestTrue(TEXT("... and the cvars are given back"), ReadHeld().OrderIndependentCompareEqual(Before));
    TestFalse(TEXT("... nothing is owned"), WS->IsLandscapeGrassOwned());

    TestTrue(TEXT("deterministic over engine starts"), Start(TEXT("GrassHandD"), ERSLandscapeGrassMode::Deterministic));
    TestTrue(TEXT("... and holds the cvars"), ReadHeld().OrderIndependentCompareEqual(Frozen));
    TestTrue(TEXT("... owned"), WS->IsLandscapeGrassOwned());

    WS->StopRecording();
    TestTrue(TEXT("the last stop gives every value back"), ReadHeld().OrderIndependentCompareEqual(Before));
    for (const TCHAR* N : HeldCVars)
    {
        TestEqual(FString::Printf(TEXT("... and %s's priority"), N), SetByOf(N), BeforeSetBy[N]);
    }
    FString Why;
    TestTrue(TEXT("the process is free to hold again"), FRSLandscapeGrassControl::CanBegin(Fx.World, Why));
    return true;
}

// ------------------------------------------------------------------------------------------------

// NOTE: its second world (Other) is alive beside the first, so whatever another plugin logs when a
// second world is created is logged here too (FRSJudgesOwnLogLinesTest).
IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FRSLandscapeGrassRefusedHandoverKeepsHoldTest, FRSJudgesOwnLogLinesTest,
    "RealisticSensors.LandscapeGrass.RefusedHandoverKeepsHold", TestFlags)

bool FRSLandscapeGrassRefusedHandoverKeepsHoldTest::RunTest(const FString& Parameters)
{
    WatchRsLines();
    ON_SCOPE_EXIT { StopWatchingRsLines(); };
    // Deterministic over a running deterministic session, refused by a held cvar whose write does not
    // land. An INTACT hold is handed over without a write, so a refused handover needs a hold that is
    // already broken: here the keep-alive is set to 7 at SetByCode (below RS's priority, so CanBegin
    // still passes) and a change callback puts 7 back whenever it is set to the held value, as a
    // clamping cvar sink would. The running session keeps its hold: the same holder (another world is
    // still refused), every cvar as it was before the attempt, and at its stop the ORIGINALS back.
    FGrassWorld Fx;
    FGrassWorld Other;
    USensorWorldSubsystem* WS = Fx.World->GetSubsystem<USensorWorldSubsystem>();
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }

    const TMap<FString, FString> Before = ReadHeld();
    TMap<FString, uint32> BeforeSetBy;
    for (const TCHAR* N : HeldCVars) { BeforeSetBy.Add(N, SetByOf(N)); }

    TestTrue(TEXT("a deterministic session runs"),
        WS->StartRecording(ERSRecordingMode::Manual, 0.1f, TEXT("GrassHandoverRunning"), TEXT("RealisticSensorsTests"),
                           ERSLandscapeGrassMode::Deterministic));
    const FString Running = WS->GetCurrentSession().SessionId;

    IConsoleVariable* V = IConsoleManager::Get().FindConsoleVariable(TEXT("grass.MinTimeToKeepGrass"));
    V->Set(TEXT("7"), ECVF_SetByCode);   // the running hold is broken at RS's own priority
    bool bReverting = false;
    const FDelegateHandle Revert = V->OnChangedDelegate().AddLambda([&bReverting](IConsoleVariable* Var)
    {
        if (bReverting || Var->GetFloat() < 1.0e8f) { return; }
        TGuardValue<bool> Guard(bReverting, true);
        Var->Set(TEXT("7"), ECVF_SetByCode);
    });
    const TMap<FString, FString> BeforeAttempt = ReadHeld();

    AddExpectedErrorPlain(TEXT("StartRecording refused"), EAutomationExpectedErrorFlags::Contains, 1);
    TestFalse(TEXT("deterministic over it is refused: the keep-alive write does not land"),
        WS->StartRecording(ERSRecordingMode::Manual, 0.1f, TEXT("GrassHandoverRefused"), TEXT("RealisticSensorsTests"),
                           ERSLandscapeGrassMode::Deterministic));
    const FString Refusal = WS->GetLastStartRefusal();
    TestTrue(FString::Printf(TEXT("... the reason names the cvar (%s)"), *Refusal), Refusal.Contains(TEXT("grass.MinTimeToKeepGrass")));
    TestFalse(TEXT("... and does not say nothing is held: the running session holds"), Refusal.Contains(TEXT("nothing is held")));
    TestTrue(TEXT("... it says the running session keeps its hold"), Refusal.Contains(TEXT("keeps its hold")));
    TestTrue(TEXT("the running session was not stopped"), WS->IsRecording() && WS->GetCurrentSession().SessionId == Running);
    TestTrue(TEXT("... it still owns the grass"), WS->IsLandscapeGrassOwned());
    TestTrue(TEXT("... every held cvar is as it was before the attempt"), ReadHeld().OrderIndependentCompareEqual(BeforeAttempt));
    FString Why;
    TestFalse(TEXT("... and it is still the process's one holder: another world is refused"),
              FRSLandscapeGrassControl::CanBegin(Other.World, Why));

    V->OnChangedDelegate().Remove(Revert);
    WS->StopRecording();
    TestTrue(TEXT("its stop gives the ORIGINAL values back"), ReadHeld().OrderIndependentCompareEqual(Before));
    for (const TCHAR* N : HeldCVars)
    {
        TestEqual(FString::Printf(TEXT("... and %s's priority"), N), SetByOf(N), BeforeSetBy[N]);
    }
    TestTrue(TEXT("the process is free to hold again"), FRSLandscapeGrassControl::CanBegin(Other.World, Why));
    return true;
}

// ------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLandscapeGrassRestartCarriesSeedTest,
    "RealisticSensors.LandscapeGrass.RestartCarriesMemberSeed", TestFlags)

bool FRSLandscapeGrassRestartCarriesSeedTest::RunTest(const FString& Parameters)
{
    // The member-level seed is once per WORLD (its first owned capture). StartRecording over a running
    // session begins the next session's grass on a new control, which carries the flag: the restarted
    // session's first capture does not seed again.
    FFrameNumberGuard FrameGuard;
    FGrassWorld Fx;
    USensorWorldSubsystem* WS = Fx.World->GetSubsystem<USensorWorldSubsystem>();
    if (!WS) { AddError(TEXT("world subsystem missing")); return false; }

    UTestCameraSensor* Cam = NewObject<UTestCameraSensor>(Fx.HostActor, FName(TEXT("GrassSeedCam")));
    Cam->GetCommonSettings().ControlMode = ESensorControlMode::World;
    Cam->GetCommonSettings().bExportConfigMetadata = false;
    Cam->GetCommonSettings().bExportFrameMetadata = false;
    Cam->ImageWidth = 16;
    Cam->ImageHeight = 16;
    Fx.HostActor->AddInstanceComponent(Cam);
    Cam->RegisterComponent();
    Cam->SetWorldLocation(PA);   // a corner: the far corner's component is out of every camera's reach
    WS->RegisterSensor(TScriptInterface<ISensorInterface>(Cam));

    RealisticSensorsTests::FTextCapture Seeded(TEXT("member-level seed built around"));
    if (!TestTrue(TEXT("a deterministic session starts"),
        WS->StartRecording(ERSRecordingMode::FixedTimestep, 0.1f, TEXT("GrassSeedA"), TEXT("RealisticSensorsTests"),
                           ERSLandscapeGrassMode::Deterministic))) { return false; }
    GFrameNumber += 1;
    RealisticSensorsTests::TickWorld(Fx.World, 0.1f);
    TestEqual(TEXT("PRECONDITION: the world's first owned capture seeds the member level"), Seeded.Num(), 1);

    if (!TestTrue(TEXT("deterministic over it starts"),
        WS->StartRecording(ERSRecordingMode::FixedTimestep, 0.1f, TEXT("GrassSeedB"), TEXT("RealisticSensorsTests"),
                           ERSLandscapeGrassMode::Deterministic))) { return false; }
    GFrameNumber += 1;
    RealisticSensorsTests::TickWorld(Fx.World, 0.1f);
    TestEqual(TEXT("PRECONDITION: the restarted session captured"), WS->GetCurrentSession().TotalFramesCaptured, static_cast<int64>(1));
    TestEqual(TEXT("the restarted session's first capture does not seed again (once per world)"), Seeded.Num(), 1);
    WS->StopRecording();
    return true;
}

// ------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLandscapeGrassNoOpTest,
    "RealisticSensors.LandscapeGrass.NoOpWithoutLandscape", TestFlags)

bool FRSLandscapeGrassNoOpTest::RunTest(const FString& Parameters)
{
    FGrassWorld Fx(/*bWithGrass=*/false);
    USensorWorldSubsystem* WS = Fx.World->GetSubsystem<USensorWorldSubsystem>();
    if (!WS) { AddError(TEXT("world subsystem missing")); return false; }
    const TMap<FString, FString> Before = ReadHeld();

    TestFalse(TEXT("the fixture world has no landscape grass"), FRSLandscapeGrassControl::WorldHasLandscapeGrass(Fx.World));
    for (const ERSLandscapeGrassMode M : { ERSLandscapeGrassMode::Engine, ERSLandscapeGrassMode::Deterministic })
    {
        const FString Name = FRSLandscapeGrassControl::ModeName(M);
        TestTrue(FString::Printf(TEXT("%s: the session starts"), *Name),
            WS->StartRecording(ERSRecordingMode::Manual, 0.1f, TEXT("GrassNoOp"), TEXT("RealisticSensorsTests"), M));
        TestEqual(FString::Printf(TEXT("%s: the session records \"none\""), *Name), WS->GetLandscapeGrassRecord(), FString(TEXT("none")));
        TestFalse(FString::Printf(TEXT("%s: grass is not owned"), *Name), WS->IsLandscapeGrassOwned());
        TestTrue(FString::Printf(TEXT("%s: no grass cvar is touched"), *Name), ReadHeld().OrderIndependentCompareEqual(Before));
        TestFalse(FString::Printf(TEXT("%s: the frame record is absent"), *Name), FRSLandscapeGrassControl::Describe(Fx.World).bPresent);
        TestEqual(FString::Printf(TEXT("%s: a non-session (controller/Manual) sensor records \"none\" too"), *Name),
                  WS->GetLandscapeGrassRecordFor(false), FString(TEXT("none")));
        WS->StopRecording();
    }
    return true;
}

// ------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLandscapeGrassApiTest,
    "RealisticSensors.LandscapeGrass.ApiParamAndEcho", TestFlags)

bool FRSLandscapeGrassApiTest::RunTest(const FString& Parameters)
{
    FGrassWorld Fx;
    USensorWorldSubsystem* WS = Fx.World->GetSubsystem<USensorWorldSubsystem>();
    USensorApiSubsystem* Api = Fx.World->GetSubsystem<USensorApiSubsystem>();
    if (!WS || !Api) { AddError(TEXT("world subsystems missing")); return false; }

    auto Start = [&](const TCHAR* Session, const TCHAR* Grass, int32& Code, FString& Msg)
    {
        TSharedPtr<FJsonObject> P = MakeShared<FJsonObject>();
        P->SetStringField(TEXT("mode"), TEXT("Manual"));
        P->SetStringField(TEXT("session_name"), Session);
        P->SetStringField(TEXT("output_path"), TEXT("RealisticSensorsTests"));
        P->SetBoolField(TEXT("force"), true);
        if (Grass) { P->SetStringField(TEXT("landscape_grass"), Grass); }
        return Api->InvokeMethod(TEXT("start_recording"), P, Code, Msg);
    };

    int32 Code = 0;
    FString Msg, Echo;
    TSharedPtr<FJsonObject> R = Start(TEXT("GrassApiEngine"), TEXT("engine"), Code, Msg);
    TestTrue(TEXT("engine: started"), R.IsValid());
    TestTrue(TEXT("engine: echoed"), R.IsValid() && R->TryGetStringField(TEXT("landscape_grass"), Echo) && Echo == TEXT("engine"));

    R = Start(TEXT("GrassApiBad"), TEXT("bogus"), Code, Msg);
    TestFalse(TEXT("an unknown value is refused"), R.IsValid());
    TestEqual(TEXT("... with -32602"), Code, -32602);
    TestTrue(TEXT("... before any takeover: the engine session still runs"),
             WS->IsRecording() && WS->GetLandscapeGrassRecord() == TEXT("engine"));

    // The value matches ignoring case, as the params check matches the schema's enum: "Deterministic"
    // is deterministic (it used to pass the check and then be refused by the handler's own parse).
    R = Start(TEXT("GrassApiDet"), TEXT("Deterministic"), Code, Msg);
    TestTrue(FString::Printf(TEXT("Deterministic: started (%d %s)"), Code, *Msg), R.IsValid());
    TestTrue(TEXT("deterministic: echoed"), R.IsValid() && R->TryGetStringField(TEXT("landscape_grass"), Echo) && Echo == TEXT("deterministic"));
    const TSharedPtr<FJsonObject>* Prev = nullptr;
    TestTrue(TEXT("previous_session carries the taken-over session's record"),
        R.IsValid() && R->TryGetObjectField(TEXT("previous_session"), Prev)
        && (*Prev)->TryGetStringField(TEXT("landscape_grass"), Echo) && Echo == TEXT("engine"));
    TestTrue(TEXT("deterministic: grass is owned"), WS->IsLandscapeGrassOwned());
    TestEqual(TEXT("a session sensor's config records the session's mode"), WS->GetLandscapeGrassRecordFor(true), FString(TEXT("deterministic")));
    TestEqual(TEXT("a controller/Manual sensor's config records uncovered while a world session owns grass"),
              WS->GetLandscapeGrassRecordFor(false), FString(TEXT("uncovered")));

    // Absent → the server default (cvar rs.Capture.LandscapeGrass, 0 = engine).
    R = Start(TEXT("GrassApiDefault"), nullptr, Code, Msg);
    TestTrue(TEXT("absent: engine by default"), R.IsValid() && R->TryGetStringField(TEXT("landscape_grass"), Echo) && Echo == TEXT("engine"));
    WS->StopRecording();
    return true;
}

// ------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLandscapeGrassFrameMetadataTest,
    "RealisticSensors.LandscapeGrass.FrameMetadataOnlyWithGrass", TestFlags)

bool FRSLandscapeGrassFrameMetadataTest::RunTest(const FString& Parameters)
{
    auto Parse = [](const FSensorMetadataBuilder& B)
    {
        TSharedPtr<FJsonObject> O;
        const TSharedRef<TJsonReader<>> Rd = TJsonReaderFactory<>::Create(B.ToJSON(false));
        FJsonSerializer::Deserialize(Rd, O);
        return O;
    };
    FSensorMetadataBuilder Without;
    FRSLandscapeGrassControl::AddFrameMetadata(FRSLandscapeGrassFrame(), Without);
    const TSharedPtr<FJsonObject> A = Parse(Without);
    TestFalse(TEXT("no landscape grass: no `landscape_grass` key"), A.IsValid() && A->HasField(TEXT("landscape_grass")));

    FRSLandscapeGrassFrame F;
    F.bPresent = true; F.SetHash = 0xFEDCBA9876543210ULL; F.Components = 7; F.Instances = 12345;
    FSensorMetadataBuilder With;
    FRSLandscapeGrassControl::AddFrameMetadata(F, With);
    const TSharedPtr<FJsonObject> B = Parse(With);
    const TSharedPtr<FJsonObject>* G = nullptr;
    if (!TestTrue(TEXT("landscape grass: the key is written"), B.IsValid() && B->TryGetObjectField(TEXT("landscape_grass"), G))) { return false; }
    TestEqual(TEXT("set_hash is a 16-digit hex string (a uint64 does not survive a JSON double)"),
              (*G)->GetStringField(TEXT("set_hash")), FString(TEXT("fedcba9876543210")));
    TestEqual(TEXT("components"), (int32)(*G)->GetNumberField(TEXT("components")), 7);
    TestEqual(TEXT("instances"), (int64)(*G)->GetNumberField(TEXT("instances")), (int64)12345);
    return true;
}

// ------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLandscapeGrassControllerWarnsTest,
    "RealisticSensors.LandscapeGrass.ControllerCaptureWarns", TestFlags)

bool FRSLandscapeGrassControllerWarnsTest::RunTest(const FString& Parameters)
{
    FGrassWorld Fx;
    USensorWorldSubsystem* WS = Fx.World->GetSubsystem<USensorWorldSubsystem>();
    if (!WS) { AddError(TEXT("world subsystem missing")); return false; }
    Fx.Controller->RegisterSensor(TScriptInterface<ISensorInterface>(Fx.SpawnSensorOnHost(ESensorControlMode::Group)));

    AddExpectedMessagePlain(TEXT("does NOT cover controller (Group) captures"), ELogVerbosity::Warning,
                            EAutomationExpectedMessageFlags::Contains, 1);
    TestTrue(TEXT("a deterministic world session starts"),
        WS->StartRecording(ERSRecordingMode::Manual, 0.1f, TEXT("GrassGroup"), TEXT("RealisticSensorsTests"),
                           ERSLandscapeGrassMode::Deterministic));
    Fx.Controller->StartCapturing();   // CaptureNow needs a controller session
    Fx.Controller->CaptureNow();
    Fx.Controller->CaptureNow();   // once per world session, not per capture
    Fx.Controller->StopCapturing();
    WS->StopRecording();
    return true;
}

// ------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLandscapeGrassConfigOwnerTest,
    "RealisticSensors.LandscapeGrass.ConfigFollowsRecordedSession", TestFlags)

bool FRSLandscapeGrassConfigOwnerTest::RunTest(const FString& Parameters)
{
    FGrassWorld Fx;
    USensorWorldSubsystem* WS = Fx.World->GetSubsystem<USensorWorldSubsystem>();
    if (!WS) { AddError(TEXT("world subsystem missing")); return false; }

    auto AddCam = [&](const TCHAR* Name, ESensorControlMode Mode)
    {
        UTestCameraSensor* S = NewObject<UTestCameraSensor>(Fx.HostActor, FName(Name));
        S->GetCommonSettings().ControlMode = Mode;
        S->GetCommonSettings().bExportConfigMetadata = false;
        S->GetCommonSettings().bExportFrameMetadata = false;
        S->ImageWidth = 16;
        S->ImageHeight = 16;
        Fx.HostActor->AddInstanceComponent(S);
        S->RegisterComponent();
        if (Mode == ESensorControlMode::World) { WS->RegisterSensor(TScriptInterface<ISensorInterface>(S)); }
        if (Mode == ESensorControlMode::Group) { Fx.Controller->RegisterSensor(TScriptInterface<ISensorInterface>(S)); }
        return S;
    };
    // The `landscape_grass` a camera writes into sensor_config.json.
    auto GrassOf = [](const UCameraSensorBase* Camera)
    {
        FSensorMetadataBuilder Builder;
        Camera->PopulateConfigMetadata(Builder);
        TSharedPtr<FJsonObject> Root;
        FString Grass = TEXT("<absent>");
        if (FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Builder.ToJSON()), Root) && Root.IsValid())
        {
            Root->TryGetStringField(TEXT("landscape_grass"), Grass);
        }
        return Grass;
    };
    UTestCameraSensor* Held = AddCam(TEXT("GrassHeld"), ESensorControlMode::World);
    UTestCameraSensor* Group = AddCam(TEXT("GrassGroup"), ESensorControlMode::Group);
    UTestCameraSensor* Loose = AddCam(TEXT("GrassLoose"), ESensorControlMode::Manual);

    if (!TestTrue(TEXT("a deterministic world session starts"),
        WS->StartRecording(ERSRecordingMode::Manual, 0.1f, TEXT("GrassConfigOwner"), TEXT("RealisticSensorsTests"),
                           ERSLandscapeGrassMode::Deterministic))) { return false; }
    TestTrue(TEXT("precondition: the session owns the grass and holds the World sensor"),
        WS->IsLandscapeGrassOwned() && WS->GetCaptureDriver().IsSessionSensor(TScriptInterface<ISensorInterface>(Held)));
    TestEqual(TEXT("a sensor the world session records"), GrassOf(Held), FString(TEXT("deterministic")));
    TestEqual(TEXT("a controller (Group) sensor is uncovered"), GrassOf(Group), FString(TEXT("uncovered")));
    TestEqual(TEXT("a Manual sensor nothing records is uncovered"), GrassOf(Loose), FString(TEXT("uncovered")));

    // detach_sensor sets Manual before the sensor leaves, and a sensor restates its config as it
    // leaves: the session still holds it, so the record is still the session's.
    Held->GetCommonSettings().ControlMode = ESensorControlMode::Manual;
    TestEqual(TEXT("mode set to Manual while the session holds it: still the session's record"),
        GrassOf(Held), FString(TEXT("deterministic")));
    Held->GetCommonSettings().ControlMode = ESensorControlMode::Group;
    TestEqual(TEXT("...and with the mode set to Group"), GrassOf(Held), FString(TEXT("deterministic")));
    Held->GetCommonSettings().ControlMode = ESensorControlMode::World;

    WS->StopRecording();
    TestEqual(TEXT("after the stop nothing owns the grass: engine"), GrassOf(Loose), FString(TEXT("engine")));
    return true;
}

// ------------------------------------------------------------------------------------------------

// The cube derives from USensorBase, so its sensor_config.json lacked two fields every camera
// writes: who owns landscape grass for the session (the world recorder builds grass around a cube
// as around a camera, so the record is the same rule), and which projection its images are in.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLandscapeGrassCubeConfigTest,
    "RealisticSensors.LandscapeGrass.CubeConfigCarriesGrassAndProjection", TestFlags)

bool FRSLandscapeGrassCubeConfigTest::RunTest(const FString& Parameters)
{
    // One string field of the config the cube writes; "<absent>" without it.
    auto FieldOf = [](const USceneCaptureCubeSensor* Cube, const TCHAR* Key)
    {
        FSensorMetadataBuilder Builder;
        static_cast<const ISensorInterface*>(Cube)->PopulateConfigMetadata(Builder);
        TSharedPtr<FJsonObject> Root;
        FString Value = TEXT("<absent>");
        if (FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Builder.ToJSON()), Root) && Root.IsValid())
        {
            Root->TryGetStringField(Key, Value);
        }
        return Value;
    };
    auto AddCube = [](RealisticSensorsTests::FControllerFixture& Fx, const TCHAR* Name, ESensorControlMode Mode)
    {
        USceneCaptureCubeSensor* Cube = NewObject<USceneCaptureCubeSensor>(Fx.HostActor, FName(Name));
        Cube->GetCommonSettings().ControlMode = Mode;
        Cube->GetCommonSettings().bExportConfigMetadata = false;
        Cube->GetCommonSettings().bExportFrameMetadata = false;
        Cube->FaceResolution = 16;
        Fx.HostActor->AddInstanceComponent(Cube);
        Cube->RegisterComponent();
        return Cube;
    };

    {
        // A world with landscape grass, and a deterministic session that owns it.
        FGrassWorld Fx;
        USensorWorldSubsystem* WS = Fx.World->GetSubsystem<USensorWorldSubsystem>();
        if (!WS) { AddError(TEXT("world subsystem missing")); return false; }
        USceneCaptureCubeSensor* Held = AddCube(Fx, TEXT("GrassCubeHeld"), ESensorControlMode::World);
        WS->RegisterSensor(TScriptInterface<ISensorInterface>(Held));
        USceneCaptureCubeSensor* Loose = AddCube(Fx, TEXT("GrassCubeLoose"), ESensorControlMode::Manual);

        TestEqual(TEXT("the cube's projection"), FieldOf(Held, TEXT("projection")), FString(TEXT("cubemap")));
        TestEqual(TEXT("no session: the engine owns the grass"), FieldOf(Held, TEXT("landscape_grass")), FString(TEXT("engine")));

        if (!TestTrue(TEXT("a deterministic world session starts"),
            WS->StartRecording(ERSRecordingMode::Manual, 0.1f, TEXT("GrassCubeConfig"), TEXT("RealisticSensorsTests"),
                               ERSLandscapeGrassMode::Deterministic))) { return false; }
        TestTrue(TEXT("precondition: the session owns the grass and holds the World cube"),
            WS->IsLandscapeGrassOwned() && WS->GetCaptureDriver().IsSessionSensor(TScriptInterface<ISensorInterface>(Held)));
        TestEqual(TEXT("a cube the world session records"), FieldOf(Held, TEXT("landscape_grass")), FString(TEXT("deterministic")));
        TestEqual(TEXT("a Manual cube nothing records is uncovered"), FieldOf(Loose, TEXT("landscape_grass")), FString(TEXT("uncovered")));
        // detach_sensor sets Manual before the sensor leaves: still the session's record.
        Held->GetCommonSettings().ControlMode = ESensorControlMode::Manual;
        TestEqual(TEXT("mode set to Manual while the session holds it: still the session's record"),
            FieldOf(Held, TEXT("landscape_grass")), FString(TEXT("deterministic")));
        Held->GetCommonSettings().ControlMode = ESensorControlMode::World;
        WS->StopRecording();
        TestEqual(TEXT("after the stop nothing owns the grass: engine"), FieldOf(Loose, TEXT("landscape_grass")), FString(TEXT("engine")));
    }
    {
        // A world with no landscape grass at all.
        RealisticSensorsTests::FControllerFixture Fx;
        USceneCaptureCubeSensor* Cube = AddCube(Fx, TEXT("NoGrassCube"), ESensorControlMode::Manual);
        TestEqual(TEXT("a world without landscape grass"), FieldOf(Cube, TEXT("landscape_grass")), FString(TEXT("none")));
        TestEqual(TEXT("...and the projection is written there too"), FieldOf(Cube, TEXT("projection")), FString(TEXT("cubemap")));
    }
    return true;
}

// ------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLandscapeGrassEmptyCamerasTest,
    "RealisticSensors.LandscapeGrass.EmptyCameraListBuildsNothing", TestFlags)

bool FRSLandscapeGrassEmptyCamerasTest::RunTest(const FString& Parameters)
{
    FFrameNumberGuard FrameGuard;
    FGrassWorld Fx;
    FRSLandscapeGrassControl Control;
    FString Err;
    if (!TestTrue(TEXT("session begins"), Control.BeginSession(Fx.World, ERSLandscapeGrassMode::Deterministic, Err))) { return false; }
    GFrameNumber += 1;
    Control.PrepareCapture(Fx.World, { PA });   // something resident first
    AddExpectedMessagePlain(TEXT("no camera sensor in the world session"), ELogVerbosity::Warning,
                            EAutomationExpectedMessageFlags::Contains, 1);
    GFrameNumber += 1;
    const FRSLandscapeGrassFrame F = Control.PrepareCapture(Fx.World, {});
    TestEqual(TEXT("no camera sensor: nothing is resident (not the whole landscape)"), F.Components, 0);
    TestEqual(TEXT("... no instances"), F.Instances, (int64)0);
    TestTrue(TEXT("... and the hold is intact"), F.bOwned && F.bHeld);
    GFrameNumber += 1;
    Control.PrepareCapture(Fx.World, {});   // warned once per session
    Control.EndSession();
    return true;
}

// ------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLandscapeGrassEngineTouchTest,
    "RealisticSensors.LandscapeGrass.EngineTouchSameFrame", TestFlags)

bool FRSLandscapeGrassEngineTouchTest::RunTest(const FString& Parameters)
{
    // A live viewport's grass tick runs in the SAME engine frame as a capture that follows it (the
    // tick is in GEngine->Tick; a FixedTimestep capture or an RPC can land in that frame). A touch
    // re-dates a component to that frame, and RS's trim keeps everything dated in the current frame.
    FFrameNumberGuard FrameGuard;
    FGrassWorld Fx;
    const FRSLandscapeGrassFrame OracleC = Fx.Oracle({ PC });
    Fx.Landscape->FlushGrassComponents(nullptr, false);

    FRSLandscapeGrassControl Control;
    FString Err;
    if (!TestTrue(TEXT("session begins"), Control.BeginSession(Fx.World, ERSLandscapeGrassMode::Deterministic, Err))) { return false; }
    GFrameNumber += 1;
    Control.PrepareCapture(Fx.World, { PFar });   // warm-up (the member seed)
    GFrameNumber += 1;
    Control.PrepareCapture(Fx.World, { PA });     // PA's grass resident, dated this frame
    GFrameNumber += 1;
    Fx.Landscape->UpdateGrass({ PA });            // the engine's tick, viewport at PA, the NEXT frame
    const FRSLandscapeGrassFrame F = Control.PrepareCapture(Fx.World, { PC });   // same frame as that tick
    TestFalse(TEXT("an ordinary capture (the previous build was an earlier frame)"), Control.LastBuildFlushed());
    TestEqual(TEXT("the engine's same-frame touch kept nothing: the set is PC's oracle (hash)"), F.SetHash, OracleC.SetHash);
    TestEqual(TEXT("... (components)"), F.Components, OracleC.Components);
    Control.EndSession();
    return true;
}

// ------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLandscapeGrassHoldFailureTest,
    "RealisticSensors.LandscapeGrass.HoldFailureMarksFrames", TestFlags)

bool FRSLandscapeGrassHoldFailureTest::RunTest(const FString& Parameters)
{
    FFrameNumberGuard FrameGuard;
    FGrassWorld Fx;
    FRSLandscapeGrassControl Control;
    FString Err;
    if (!TestTrue(TEXT("session begins"), Control.BeginSession(Fx.World, ERSLandscapeGrassMode::Deterministic, Err))) { return false; }
    GFrameNumber += 1;
    TestTrue(TEXT("an intact hold: held"), Control.PrepareCapture(Fx.World, { PA }).bHeld);

    IConsoleVariable* V = IConsoleManager::Get().FindConsoleVariable(TEXT("grass.MinTimeToKeepGrass"));
    V->Set(TEXT("5"), ECVF_SetByConsole);   // a console command mid-session
    AddExpectedErrorPlain(TEXT("deterministic hold FAILED"), EAutomationExpectedErrorFlags::Contains, 1);
    GFrameNumber += 1;
    const FRSLandscapeGrassFrame F = Control.PrepareCapture(Fx.World, { PB });
    TestTrue(TEXT("the frame is still a deterministic-session frame"), F.bOwned);
    TestFalse(TEXT("... but it records held=false"), F.bHeld);
    GFrameNumber += 1;
    TestFalse(TEXT("the next one too (the Error is logged once)"), Control.PrepareCapture(Fx.World, { PC }).bHeld);

    FSensorMetadataBuilder B;
    FRSLandscapeGrassControl::AddFrameMetadata(F, B);
    TestTrue(TEXT("the metadata carries held:false"), B.ToJSON(false).Contains(TEXT("\"held\":false")));
    V->Unset(ECVF_SetByConsole);
    Control.EndSession();
    return true;
}

// ------------------------------------------------------------------------------------------------

// NOTE: it needs its two worlds alive at once — that IS the rule under test — so whatever another
// plugin logs when a second world is created is logged here too (FRSJudgesOwnLogLinesTest).
IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FRSLandscapeGrassOneHolderTest, FRSJudgesOwnLogLinesTest,
    "RealisticSensors.LandscapeGrass.OneHolderPerProcess", TestFlags)

bool FRSLandscapeGrassOneHolderTest::RunTest(const FString& Parameters)
{
    WatchRsLines();
    ON_SCOPE_EXIT { StopWatchingRsLines(); };
    const TMap<FString, FString> Before = ReadHeld();
    TMap<FString, uint32> BeforeSetBy;
    for (const TCHAR* N : HeldCVars) { BeforeSetBy.Add(N, SetByOf(N)); }
    auto Unheld = [&](const TCHAR* When)
    {
        TestTrue(FString::Printf(TEXT("%s: every grass cvar is back"), When), ReadHeld().OrderIndependentCompareEqual(Before));
        for (const TCHAR* N : HeldCVars) { TestEqual(FString::Printf(TEXT("%s: %s priority back"), When, N), SetByOf(N), BeforeSetBy[N]); }
    };

    FGrassWorld A;
    FGrassWorld B;
    {
        FRSLandscapeGrassControl CA, CB;
        FString Err;
        TestTrue(TEXT("world A holds"), CA.BeginSession(A.World, ERSLandscapeGrassMode::Deterministic, Err));
        FString Why;
        TestFalse(TEXT("world B cannot begin while A holds"), FRSLandscapeGrassControl::CanBegin(B.World, Why));
        TestTrue(TEXT("... and is told why"), Why.Contains(TEXT("another world")));
        TestFalse(TEXT("world B's deterministic session is refused"), CB.BeginSession(B.World, ERSLandscapeGrassMode::Deterministic, Err));
        TestTrue(TEXT("world B may still record engine"), CB.BeginSession(B.World, ERSLandscapeGrassMode::Engine, Err));
        CB.EndSession();   // B stopping first must not release A's hold
        TestFalse(TEXT("B's stop left A's hold in place"), FRSLandscapeGrassControl::CanBegin(B.World, Why));
        CA.EndSession();
        Unheld(TEXT("A stopped"));
        TestTrue(TEXT("now world B holds"), CB.BeginSession(B.World, ERSLandscapeGrassMode::Deterministic, Err));
    }   // CB torn down while HOLDING (a world destroyed mid-session)
    Unheld(TEXT("B destroyed while holding"));
    FString Why;
    TestTrue(TEXT("and the process is free again"), FRSLandscapeGrassControl::CanBegin(A.World, Why));
    return true;
}

// ------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLandscapeGrassRestoresPriorityTest,
    "RealisticSensors.LandscapeGrass.RestoresPriority", TestFlags)

bool FRSLandscapeGrassRestoresPriorityTest::RunTest(const FString& Parameters)
{
    // A held cvar last set BELOW SetByCode (an ini's [SystemSettings]) must come back with that value
    // AND that priority — a later ini-level write must still apply.
    FGrassWorld Fx;
    IConsoleVariable* V = IConsoleManager::Get().FindConsoleVariable(TEXT("grass.MinFramesToKeepGrass"));
    const FString Original = V->GetString();
    V->Set(TEXT("31"), ECVF_SetBySystemSettingsIni);
    FRSLandscapeGrassControl Control;
    FString Err;
    TestTrue(TEXT("session begins"), Control.BeginSession(Fx.World, ERSLandscapeGrassMode::Deterministic, Err));
    GFrameNumber += 1;
    Control.PrepareCapture(Fx.World, { PA });
    Control.EndSession();
    TestEqual(TEXT("the value is back"), V->GetString(), FString(TEXT("31")));
    TestEqual(TEXT("the priority is back (SetBySystemSettingsIni, not SetByCode)"),
              SetByOf(TEXT("grass.MinFramesToKeepGrass")), uint32(ECVF_SetBySystemSettingsIni));
    V->Unset(ECVF_SetBySystemSettingsIni);
    TestEqual(TEXT("cleanup"), V->GetString(), Original);
    return true;
}

// ------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLandscapeGrassGlobalCaptureTest,
    "RealisticSensors.LandscapeGrass.GlobalCaptureRecordsGrass", TestFlags)

bool FRSLandscapeGrassGlobalCaptureTest::RunTest(const FString& Parameters)
{
    FFrameNumberGuard FrameGuard;
    FGrassWorld Fx;
    USensorWorldSubsystem* WS = Fx.World->GetSubsystem<USensorWorldSubsystem>();
    if (!WS) { AddError(TEXT("world subsystem missing")); return false; }
    const FRSLandscapeGrassFrame OracleA = Fx.Oracle({ PA });
    Fx.Landscape->FlushGrassComponents(nullptr, false);

    // Two co-located CAMERA sensors at PA (one camera after de-duplication), and a non-camera sensor at
    // PC on another actor: its position must build nothing.
    auto AddCam = [&](const TCHAR* Name)
    {
        UTestCameraSensor* S = NewObject<UTestCameraSensor>(Fx.HostActor, FName(Name));
        S->GetCommonSettings().ControlMode = ESensorControlMode::World;
        S->GetCommonSettings().bExportConfigMetadata = false;
        S->GetCommonSettings().bExportFrameMetadata = false;
        S->ImageWidth = 16;
        S->ImageHeight = 16;
        Fx.HostActor->AddInstanceComponent(S);
        S->RegisterComponent();
        S->SetWorldLocation(PA);   // the fixture's host has no root: place the component itself
        WS->RegisterSensor(TScriptInterface<ISensorInterface>(S));
        return S;
    };
    UTestCameraSensor* C1 = AddCam(TEXT("GrassCam1"));
    UTestCameraSensor* C2 = AddCam(TEXT("GrassCam2"));
    AActor* Far = Fx.World->SpawnActor<AActor>();
    USceneComponent* FarRoot = NewObject<USceneComponent>(Far);
    Far->SetRootComponent(FarRoot);
    FarRoot->RegisterComponent();
    Far->SetActorLocation(PC);
    UTestSensor* Imu = NewObject<UTestSensor>(Far, TEXT("GrassImu"));
    Imu->GetCommonSettings().ControlMode = ESensorControlMode::World;
    Imu->GetCommonSettings().bExportConfigMetadata = false;
    Far->AddInstanceComponent(Imu);
    Imu->SetupAttachment(FarRoot);
    Imu->RegisterComponent();
    WS->RegisterSensor(TScriptInterface<ISensorInterface>(Imu));

    if (!TestTrue(TEXT("a deterministic FixedTimestep session starts"),
        WS->StartRecording(ERSRecordingMode::FixedTimestep, 0.1f, TEXT("GrassGlobal"), TEXT("RealisticSensorsTests"),
                           ERSLandscapeGrassMode::Deterministic))) { return false; }
    // Two world ticks of one step each: two global captures.
    GFrameNumber += 1;
    RealisticSensorsTests::TickWorld(Fx.World, 0.1f);   // the world's first owned capture: also the member seed
    GFrameNumber += 1;
    RealisticSensorsTests::TickWorld(Fx.World, 0.1f);
    TestEqual(TEXT("precondition: each tick captured"), WS->GetCurrentSession().TotalFramesCaptured, static_cast<int64>(2));
    const FRSLandscapeGrassFrame G = C1->LastGrass;
    TestTrue(TEXT("the frame's record reached the camera sensor (owned, held)"), G.bPresent && G.bOwned && G.bHeld);
    TestEqual(TEXT("built around the CAMERA position only (hash = PA's oracle, not PA+PC)"), G.SetHash, OracleA.SetHash);
    TestEqual(TEXT("... (components)"), G.Components, OracleA.Components);
    TestEqual(TEXT("every sensor of the frame carries the same session-wide record"), C2->LastGrass.SetHash, G.SetHash);

    // The frame's record, into thermal and segmentation frame metadata.
    FSensorTimingInfo T;
    T.FrameNumber = 1;
    T.LandscapeGrass = G;
    const FString Hash = FString::Printf(TEXT("%016llx"), G.SetHash);
    FSensorMetadataBuilder SegJson;
    static_cast<UCameraSensorBase*>(NewObject<USemanticSegmentationSensor>(Fx.HostActor))->PopulateFrameMetadata(T, SegJson);
    const TPair<const TCHAR*, FString> Written[] = {
        { TEXT("thermal"), RealisticSensorsTests::DeliveredThermalMetadata(*NewObject<UTestQueuedThermalSensor>(Fx.HostActor), T) },
        { TEXT("segmentation"), SegJson.ToJSON(false) } };
    for (const TPair<const TCHAR*, FString>& W : Written)
    {
        const FString& J = W.Value;
        TestTrue(FString::Printf(TEXT("%s frame metadata carries the frame's landscape_grass set_hash"), W.Key),
                 J.Contains(TEXT("\"landscape_grass\"")) && J.Contains(Hash) && J.Contains(TEXT("\"held\":true")));
    }
    // NOTE: the two cameras' queues are fakes (UTestCameraSensor) that nothing lands: the session
    // end's flush cannot reach them, so its drain would read their captures as in flight past a flush
    // and drop both frames ("flush timed out" in the same millisecond: no flush ran). That is the
    // fixture, on any RHI, not the product. Land them, as a real flush would.
    for (UTestCameraSensor* C : { C1, C2 })
    {
        for (FReadbackEntrySnapshot& E : C->FakeQueue.Entries) { E.bComplete = true; }
    }
    WS->StopRecording();
    return true;
}

// ------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLandscapeGrassSeedHiddenTest,
    "RealisticSensors.LandscapeGrass.SeedOnlyWhereHidden", TestFlags)

bool FRSLandscapeGrassSeedHiddenTest::RunTest(const FString& Parameters)
{
    // The member seed builds grass around the landscape component farthest from the cameras; it must
    // be drawn by nobody. On a landscape too small to hide it (here: the fixture's 252 m square seen
    // from its middle with a 4x cull distance, reach ~229 m) the seed is refused, with a Warning.
    FFrameNumberGuard FrameGuard;
    FGrassWorld Fx;
    IConsoleVariable* Scale = IConsoleManager::Get().FindConsoleVariable(TEXT("grass.CullDistanceScale"));
    Scale->Set(TEXT("4"), ECVF_SetByCode);
    const FRSLandscapeGrassFrame OracleB = Fx.Oracle({ PB });
    Fx.Landscape->FlushGrassComponents(nullptr, false);
    FRSLandscapeGrassControl Control;
    FString Err;
    TestTrue(TEXT("session begins"), Control.BeginSession(Fx.World, ERSLandscapeGrassMode::Deterministic, Err));
    AddExpectedMessagePlain(TEXT("no member-level seed"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    GFrameNumber += 1;
    const FRSLandscapeGrassFrame F = Control.PrepareCapture(Fx.World, { PB });
    TestEqual(TEXT("the first owned capture holds NO seed grass (hash = PB's oracle)"), F.SetHash, OracleB.SetHash);
    Control.EndSession();
    Fx.Landscape->FlushGrassComponents(nullptr, false);
    Scale->Unset(ECVF_SetByCode);
    return true;
}

// ------------------------------------------------------------------------------------------------
// A REAL PIE session on the editor's startup map (the project's EditorStartupMap), with
// GrassLandscape spawned into the PIE world once it is up: the startup map needs no grass of its own,
// and the editor map is never touched. FAILS if the PIE world still has no landscape grass: a pass
// there would have checked nothing.

namespace
{
    TMap<FString, FString> GPieBefore;
    TMap<FString, uint32> GPieBeforeSetBy;
    double GPieWaitStart = 0.0;
    constexpr double PieWaitLimitS = 300.0;   // a consumer's startup map may be large; PIE start/stop are latent
    int32 GPieFramesSeen = 0;
    // NOTE: the startup map's own content may start a session in its first frames (the testbed's
    // Showcase: its BP_SensorWorldSubsystem does, one frame after PIE starts), and a session start stops the running one.
    // Started earlier, the test's session was stopped by it and the cvars were back before PIE ended, so the
    // end check passed without exercising PIE stop (2.2d-1 review). Started after, the test's session takes over.
    constexpr int32 PieSettleFrames = 10;
    // What PIE end saw, from FEditorDelegates::PrePIEEnded (EndPlayMap's first line, before any EndPlay): the
    // session must still hold grass THEN, or PIE stop restored nothing and the end check passes on nothing.
    FDelegateHandle GPieEndHandle;
    bool GPieEndSeen = false;
    bool GPieHeldAtEnd = false;
    float GPieBandAtEnd = 0.0f;
}

DEFINE_LATENT_AUTOMATION_COMMAND_ONE_PARAMETER(FRSGrassPieStartRecording, FAutomationTestBase*, Test);
bool FRSGrassPieStartRecording::Update()
{
    UWorld* Pie = GEditor ? GEditor->PlayWorld.Get() : nullptr;
    if (!Pie)
    {
        if (FPlatformTime::Seconds() - GPieWaitStart > PieWaitLimitS)
        {
            Test->AddError(TEXT("PIE never started (no PlayWorld after 300 s)"));
            return true;
        }
        return false;   // PIE not up yet: keep waiting
    }
    if (++GPieFramesSeen < PieSettleFrames)
    {
        return false;   // let the map's own content start first (PieSettleFrames)
    }
    GPieWaitStart = FPlatformTime::Seconds();
    GrassLandscape::RequireGrass(GrassLandscape::Spawn(Pie));
    if (!FRSLandscapeGrassControl::WorldHasLandscapeGrass(Pie))
    {
        Test->AddError(TEXT("FIXTURE: the PIE world has no landscape grass after GrassLandscape::Spawn, so PIE stop "
                            "was not exercised and nothing was tested."));
        return true;
    }
    USensorWorldSubsystem* WS = Pie->GetSubsystem<USensorWorldSubsystem>();
    Test->TestTrue(TEXT("PIE: a deterministic session starts"),
        WS && WS->StartRecording(ERSRecordingMode::Manual, 0.1f, TEXT("GrassPie"), TEXT("RealisticSensorsTests"),
                                 ERSLandscapeGrassMode::Deterministic));
    Test->TestTrue(TEXT("PIE: grass is owned"), WS && WS->IsLandscapeGrassOwned());
    Test->TestEqual(TEXT("PIE: the create band is held"),
                    FCString::Atof(*ReadHeld()[TEXT("grass.GuardBandMultiplier")]), FRSLandscapeGrassControl::FrozenCreateBand);
    GPieEndHandle = FEditorDelegates::PrePIEEnded.AddLambda([](bool)
    {
        UWorld* P = GEditor ? GEditor->PlayWorld.Get() : nullptr;
        USensorWorldSubsystem* S = P ? P->GetSubsystem<USensorWorldSubsystem>() : nullptr;
        GPieEndSeen = true;
        GPieHeldAtEnd = S && S->IsLandscapeGrassOwned();
        GPieBandAtEnd = FCString::Atof(*ReadHeld()[TEXT("grass.GuardBandMultiplier")]);
    });
    return true;
}

/** The test's last command. It ends what the test set up — the output-root override and the
 *  RS-line watch — when it is done, AND in its destructor: a test that aborts empties its latent
 *  queue without running this command, and the override would then redirect every later test's
 *  relative output. Restore is safe to run twice. */
class FRSGrassPieCheckRestored : public IAutomationLatentCommand
{
public:
    explicit FRSGrassPieCheckRestored(FRSJudgesOwnLogLinesTest* InTest) : Test(InTest) {}
    virtual ~FRSGrassPieCheckRestored() override { Restore(); }
    virtual bool Update() override;

private:
    void Restore()
    {
        if (bRestored)
        {
            return;
        }
        bRestored = true;
        FEditorDelegates::PrePIEEnded.Remove(GPieEndHandle);
        GPieEndHandle.Reset();
        Test->StopWatchingRsLines();
        FSensorInterfaceUtils::SetRelativeRootOverrideForTest(FString());
    }

    FRSJudgesOwnLogLinesTest* Test;
    bool bRestored = false;
};

bool FRSGrassPieCheckRestored::Update()
{
    if (GEditor && GEditor->PlayWorld)
    {
        if (FPlatformTime::Seconds() - GPieWaitStart > PieWaitLimitS)
        {
            Test->AddError(TEXT("PIE never ended"));
            Restore();
            return true;
        }
        return false;   // PIE still ending
    }
    // PIE (and every session in it) has ended.
    ON_SCOPE_EXIT { Restore(); };
    if (GPieEndHandle.IsValid())   // armed: the deterministic session started
    {
        if (!GPieEndSeen || !GPieHeldAtEnd)
        {
            Test->AddError(TEXT("the test's deterministic session no longer held grass when PIE ended, so PIE stop "
                                "was not exercised and nothing was tested"));
        }
        Test->TestEqual(TEXT("PIE end: the create band was still held"), GPieBandAtEnd, FRSLandscapeGrassControl::FrozenCreateBand);
    }
    Test->TestTrue(TEXT("after PIE stop every grass cvar is back"), ReadHeld().OrderIndependentCompareEqual(GPieBefore));
    for (const TCHAR* N : HeldCVars)
    {
        Test->TestEqual(FString::Printf(TEXT("after PIE stop %s priority back"), N), SetByOf(N), GPieBeforeSetBy[N]);
    }
    return true;
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FRSLandscapeGrassPieTest, FRSJudgesOwnLogLinesTest,
    "RealisticSensors.LandscapeGrass.PieStopRestores", TestFlags)

bool FRSLandscapeGrassPieTest::RunTest(const FString& Parameters)
{
    WatchRsLines();   // until FRSGrassPieCheckRestored, the last command
    GPieBefore = ReadHeld();
    GPieBeforeSetBy.Reset();
    for (const TCHAR* N : HeldCVars) { GPieBeforeSetBy.Add(N, SetByOf(N)); }
    if (FCString::Atof(*GPieBefore[TEXT("grass.GuardBandMultiplier")]) == FRSLandscapeGrassControl::FrozenCreateBand)
    {
        AddError(TEXT("FIXTURE: the grass cvars already hold the frozen values before PIE starts (an earlier hold "
                      "was never released), so a restore could not be told from none and nothing was tested"));
        StopWatchingRsLines();
        return true;
    }
    GPieWaitStart = FPlatformTime::Seconds();
    GPieFramesSeen = 0;
    GPieEndSeen = GPieHeldAtEnd = false;
    GPieBandAtEnd = 0.0f;
    // NOTE: the startup map's content may record by itself at PIE start (the testbed's Showcase, through its
    // BP_SensorWorldSubsystem, under the relative "RealisticSensors": the REAL output root that stage runs and rsviewer read).
    // Relative output paths resolve under the tests' root instead until FRSGrassPieCheckRestored clears it
    // (when it runs, or when it is destroyed unrun: an aborted test).
    FSensorInterfaceUtils::SetRelativeRootOverrideForTest(FSensorInterfaceUtils::ResolveOutputPath(TEXT("RealisticSensorsTests")));
    ADD_LATENT_AUTOMATION_COMMAND(FStartPIECommand(false));
    ADD_LATENT_AUTOMATION_COMMAND(FRSGrassPieStartRecording(this));
    ADD_LATENT_AUTOMATION_COMMAND(FEndPlayMapCommand());   // ends PIE WITHOUT stopping the session
    ADD_LATENT_AUTOMATION_COMMAND(FRSGrassPieCheckRestored(this));
    return true;
}

// ------------------------------------------------------------------------------------------------
// The rule the two tests above judge log lines by (FRSJudgesOwnLogLinesTest), on the engine's own
// line shapes. Its live controls — an RS Error and an RS ensure injected into both tests turn them
// red, a foreign Error and a foreign ensure do not — are runs, not a test: an injected ensure is a
// fault in the suite.

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLandscapeGrassJudgesRsLinesTest,
    "RealisticSensors.LandscapeGrass.JudgesRsLinesOnly", TestFlags)

bool FRSLandscapeGrassJudgesRsLinesTest::RunTest(const FString& Parameters)
{
    const FName OutputDevice(TEXT("LogOutputDevice"));
    const FName Temp(TEXT("LogTemp"));
    auto Is = [](const FName& Category, const TCHAR* Text) { return ClassifyOutsideRsCategories(Category, Text); };

    TestTrue(TEXT("an ensure in RS's runtime module is RS's"),
        Is(OutputDevice, TEXT("Ensure condition failed: bSessionActive  [File:D:\\Proj\\Plugins\\RealisticSensors\\Source\\RealisticSensors\\Private\\Control\\SensorCaptureDriver.cpp] [Line: 612]"))
            == ERsLineOutsideRsCategories::Ensure);
    TestTrue(TEXT("...with forward slashes too, and in the test module"),
        Is(OutputDevice, TEXT("Ensure condition failed: false [File:/build/x/Plugins/RealisticSensors/Source/RealisticSensorsTests/Private/Tests/LandscapeGrassTests.cpp] [Line: 1]"))
            == ERsLineOutsideRsCategories::Ensure);
    TestTrue(TEXT("...and with a path that starts at the plugin's Source folder (no leading separator)"),
        Is(OutputDevice, TEXT("Ensure condition failed: bSessionActive [File:Source/RealisticSensors/Private/Control/SensorCaptureDriver.cpp] [Line: 612]"))
            == ERsLineOutsideRsCategories::Ensure
        && Is(OutputDevice, TEXT("Ensure condition failed: false [File:Source\\RealisticSensorsTests\\Private\\Tests\\LandscapeGrassTests.cpp] [Line: 1]"))
            == ERsLineOutsideRsCategories::Ensure);
    TestTrue(TEXT("...but not a folder that merely ENDS in Source (the module folder must start the path or follow a separator)"),
        Is(OutputDevice, TEXT("Ensure condition failed: x [File:D:\\Proj\\Plugins\\Other\\NotSource/RealisticSensors/A.cpp] [Line: 1]"))
            == ERsLineOutsideRsCategories::NotRs);
    TestTrue(TEXT("an ensure in another plugin is not"),
        Is(OutputDevice, TEXT("Ensure condition failed: !Server  [File:D:\\Proj\\Plugins\\Tempo\\TempoCore\\Source\\TempoCore\\Private\\TempoCoreServer.cpp] [Line: 40]"))
            == ERsLineOutsideRsCategories::NotRs);
    TestTrue(TEXT("...nor one in a module whose NAME merely starts with RealisticSensors"),
        Is(OutputDevice, TEXT("Ensure condition failed: Node  [File:D:\\Proj\\Plugins\\RealisticSensorsBridges\\RealisticSensorsROS\\Source\\RealisticSensorsROS\\Private\\RosNode.cpp] [Line: 9]"))
            == ERsLineOutsideRsCategories::NotRs);
    TestTrue(TEXT("a call-stack line through RS's source is not an ensure of RS's (a foreign ensure lists RS frames)"),
        Is(OutputDevice, TEXT("[Callstack] 0x000001ba1b839c2a UnrealEditor-RealisticSensorsTests.dll!FRSLandscapeGrassOneHolderTest::RunTest() [D:\\Proj\\Plugins\\RealisticSensors\\Source\\RealisticSensorsTests\\Private\\Tests\\LandscapeGrassTests.cpp:830]"))
            == ERsLineOutsideRsCategories::NotRs);
    TestTrue(TEXT("an ensure line under another category is not read as one"),
        Is(Temp, TEXT("Ensure condition failed: x [File:D:\\Proj\\Plugins\\RealisticSensors\\Source\\RealisticSensors\\Private\\A.cpp] [Line: 1]"))
            == ERsLineOutsideRsCategories::NotRs);
    TestTrue(TEXT("RS's LogTemp line is known by its first word"),
        Is(Temp, TEXT("UBandedClimateProfile 'P': band region is degenerate")) == ERsLineOutsideRsCategories::LogTemp);
    TestTrue(TEXT("any other LogTemp line is not RS's"),
        Is(Temp, TEXT("an Error that is not RS's")) == ERsLineOutsideRsCategories::NotRs);
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
