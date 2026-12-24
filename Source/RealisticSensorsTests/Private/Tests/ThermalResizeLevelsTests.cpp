// ThermalResizeLevelsTests.cpp — a resized thermal sensor keeps the world's thermal state
// (testbed 2.1c C1a).
//
// A resolution change between sessions shuts a driven sensor down, and its owner's next session
// initializes it again (FSensorInterfaceUtils::ChangeSessionFixedField). A thermal sensor's init
// registers its level keys again (UThermalSensor::RegisterLevelKey -> UThermalWorldSubsystem::
// RegisterLevel) and cold-starts new ones (UThermalWorldSubsystem::RequestColdStart: one
// AdvanceLevels at the current thermal second). The levels are the WORLD's state, not the
// sensor's: RegisterLevel re-seeds an existing key only when its level-consumed material changed
// (LevelEquals), and the ambient key's air temperature (BaseT_C) is not part of that material. So
// a resize must leave every level as it
// was — temperature (bit for bit), pin, material, probe, deep temperature — with or without a
// time-of-day change before it. What a re-init does reset is the
// sensor's OWN history (RS::Thermal::FFrameMemory's previous picture), as for a new sensor; that is not
// asserted here.
//
// Thermal physics is frozen: this test characterizes, it changes nothing.
//
// Also here: two material-mode sensors in one world, each minting a level during its own capture
// walk, end where one sensor does (RealisticSensors.Thermal.ColdStartScope.TwoSensorsOneWorld,
// testbed 2.1f B) — the same world-state-across-sensors question, with this file's level compare.
// The walk is the capture's resolve (ResolveBranchRows, RS ADR-0057); under NullRHI, where the capture
// draws nothing, the test calls it as the capture does.
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi -NoTextureStreaming \
//     -ExecCmds="Automation RunTests RealisticSensors.Thermal.ResizeBetweenSessionsKeepsLevels;Quit"

#include "Misc/AutomationTest.h"
#include "../TestWorldHelpers.h"
#include "../TestNullRhiReadback.h"
#include "../TestSwitchedMaterial.h"
#include "CameraSensors/Segmentation/SemanticPaletteAsset.h"
#include "CameraSensors/Segmentation/ThermalSensor.h"
#include "Components/StaticMeshComponent.h"
#include "Control/SensorWorldSubsystem.h"
#include "Control/ThermalObjectComponent.h"
#include "Control/ThermalWorldSubsystem.h"
#include "Core/SensorInterfaceUtils.h"
#include "Engine/StaticMesh.h"
#include "Engine/StaticMeshActor.h"
#include "HAL/FileManager.h"
#include "Thermal/ThermalLevelKeys.h"
#include "Thermal/ThermalLevelRegistry.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    const TCHAR* ResizeOutputRoot = TEXT("RealisticSensorsTests/ThermalResize");

    FString KeyText(const FThermalLevelKey& Key)
    {
        return FString::Printf(TEXT("(scope=%d, name=%s, class=%u)"), (int32)Key.Scope, *Key.Name.ToString(), Key.ClassId);
    }

    TMap<FThermalLevelKey, FThermalLevel> Snapshot(const UThermalWorldSubsystem& Subsys)
    {
        TArray<TPair<FThermalLevelKey, FThermalLevel>> All;
        Subsys.GetAllLevels(All);
        TMap<FThermalLevelKey, FThermalLevel> Out;
        for (const TPair<FThermalLevelKey, FThermalLevel>& P : All)
        {
            Out.Add(P.Key, P.Value);
        }
        return Out;
    }

    /** The ambient key: RS::Thermal::MakeAmbientKey() is the Class scope at ClassId 0. */
    FThermalLevelKey AmbientKey()
    {
        FThermalLevelKey K;
        K.Scope   = EThermalLevelScope::Class;
        K.ClassId = 0;
        return K;
    }

    /** The two floats hold the same bits (so a NaN on either side fails, and -0 is not +0). */
    bool SameBits(float A, float B)
    {
        return FMemory::Memcmp(&A, &B, sizeof(float)) == 0;
    }

    /** Every level of Before is in After with the same state, and After has no other level. Exact:
     *  T_C bit for bit. Returns the largest |dT_C| seen (for the report).
     *  @param bLastSolveMayRefresh  When true, LastSolvedSolarDilution and LastSolvedTau_s are not
     *                               compared: they describe the most recent solve, and a re-init's
     *                               cold-start advance solves again at the CURRENT hour's air. */
    float ExpectSameLevels(FAutomationTestBase& Test, const TCHAR* When,
        const TMap<FThermalLevelKey, FThermalLevel>& Before, const TMap<FThermalLevelKey, FThermalLevel>& After,
        bool bLastSolveMayRefresh = false)
    {
        float MaxDelta = 0.0f;
        Test.TestEqual(FString::Printf(TEXT("%s: the same number of levels"), When), After.Num(), Before.Num());
        for (const TPair<FThermalLevelKey, FThermalLevel>& B : Before)
        {
            const FThermalLevel* A = After.Find(B.Key);
            const FString K = KeyText(B.Key);
            if (!Test.TestNotNull(FString::Printf(TEXT("%s: level %s still exists"), When, *K), A))
            {
                continue;
            }
            MaxDelta = FMath::Max(MaxDelta, FMath::Abs(A->T_C - B.Value.T_C));
            // Exact: TestEqual's default float tolerance would pass a level that moved.
            auto Same = [&Test, When, &K](const TCHAR* Field, double Was, double Now)
            {
                if (Was != Now)
                {
                    Test.AddError(FString::Printf(TEXT("%s: %s %s changed: %.12g -> %.12g (delta %.6g)"), When, *K, Field, Was, Now, Now - Was));
                }
            };
            // Bit for bit. A re-init used to re-seed the ambient key (class 0) on every init, and a re-seed
            // of a seeded level is not a fixed point: it moved T_C by 8.58e-6 °C (9 ulps) here (testbed
            // 2.1c; the cause was found in 2.1e — see the NOTE in UThermalSensor::BuildAmbientFallbackMID).
            if (!SameBits(A->T_C, B.Value.T_C))
            {
                Test.AddError(FString::Printf(TEXT("%s: %s T_C changed: %.12g -> %.12g (delta %.6g)"),
                    When, *K, (double)B.Value.T_C, (double)A->T_C, (double)(A->T_C - B.Value.T_C)));
            }
            // Not a re-seed detector on its own: the same init's cold-start advance would restore it.
            // LevelEquals and the exact T_deep_C are.
            Same(TEXT("LastThermalSeconds"), B.Value.LastThermalSeconds, A->LastThermalSeconds);
            Same(TEXT("bPinned"), B.Value.bPinned, A->bPinned);
            Same(TEXT("PinnedT_C"), B.Value.PinnedT_C, A->PinnedT_C);
            Same(TEXT("T_deep_C"), B.Value.T_deep_C, A->T_deep_C);
            Same(TEXT("bDeepSeeded"), B.Value.bDeepSeeded, A->bDeepSeeded);
            if (!bLastSolveMayRefresh)
            {
                Same(TEXT("LastSolvedSolarDilution"), B.Value.LastSolvedSolarDilution, A->LastSolvedSolarDilution);
                Same(TEXT("LastSolvedTau_s"), B.Value.LastSolvedTau_s, A->LastSolvedTau_s);
            }
            Same(TEXT("bHasProbe"), B.Value.bHasProbe, A->bHasProbe);
            if (A->EnvProbeLocation != B.Value.EnvProbeLocation)
            {
                Test.AddError(FString::Printf(TEXT("%s: %s EnvProbeLocation changed: %s -> %s"), When, *K,
                    *B.Value.EnvProbeLocation.ToString(), *A->EnvProbeLocation.ToString()));
            }
            Test.TestTrue(FString::Printf(TEXT("%s: %s level-consumed material"), When, *K), A->Mat.LevelEquals(B.Value.Mat));
        }
        return MaxDelta;
    }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalResizeKeepsLevelsTest,
    "RealisticSensors.Thermal.ResizeBetweenSessionsKeepsLevels", TestFlags)

bool FRSThermalResizeKeepsLevelsTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = RealisticSensorsTests::GetSensorWorldSubsystemOrFail(*this, Fx.World);
    UThermalWorldSubsystem* Subsys = Fx.World ? Fx.World->GetSubsystem<UThermalWorldSubsystem>() : nullptr;
    if (!WS || !Subsys)
    {
        AddError(TEXT("a subsystem is missing: the level assertions cannot run"));
        return false;
    }
    const FString OutDir = FSensorInterfaceUtils::ResolveOutputPath(ResizeOutputRoot);
    IFileManager::Get().DeleteDirectory(*OutDir, /*RequireExists*/ false, /*Tree*/ true);
    Subsys->SetTimeOfDayHours(10.0f);

    UThermalSensor* Thermal = NewObject<UThermalSensor>(Fx.HostActor, FName(TEXT("ThermalResize")));
    Thermal->GetCommonSettings().ControlMode = ESensorControlMode::World;
    Thermal->GetCommonSettings().bExportFrameMetadata = false;
    Thermal->Config.SourceMode = EThermalSourceMode::Material;
    Thermal->ImageWidth = 64;
    Thermal->ImageHeight = 48;
    Fx.HostActor->AddInstanceComponent(Thermal);
    Thermal->RegisterComponent();
    FSensorInterfaceUtils::RegisterSensorWithControllers(Thermal);

    // Session A: the sensor initializes (its keys are registered and seeded), the levels advance.
    WS->StartRecording(ERSRecordingMode::EveryFrame, 0.125f, TEXT("ResizeA"), ResizeOutputRoot);
    if (!Thermal->IsInitialized())
    {
        AddError(TEXT("the thermal sensor did not initialize under this RHI -- nothing below can run."));
        WS->StopRecording();
        return false;
    }
    if (!TestTrue(TEXT("precondition: the sensor registered levels"), Subsys->GetLevelCount() > 0))
    {
        WS->StopRecording();
        return false;
    }
    const TMap<FThermalLevelKey, FThermalLevel> Seeded = Snapshot(*Subsys);
    Subsys->AdvanceSeconds(1800.0);
    WS->StopRecording();
    const TMap<FThermalLevelKey, FThermalLevel> Advanced = Snapshot(*Subsys);
    int32 Moved = 0;
    for (const TPair<FThermalLevelKey, FThermalLevel>& P : Advanced)
    {
        const FThermalLevel* S = Seeded.Find(P.Key);
        Moved += (S && P.Value.LastThermalSeconds > S->LastThermalSeconds) ? 1 : 0;
    }
    TestTrue(TEXT("precondition: the levels advanced in session A"), Moved > 0);
    AddInfo(FString::Printf(TEXT("levels: %d (advanced in session A: %d)"), Advanced.Num(), Moved));

    // Control: a session that starts on the sensor as it is (no resize, so no re-init).
    {
        const TMap<FThermalLevelKey, FThermalLevel> Before = Snapshot(*Subsys);
        WS->StartRecording(ERSRecordingMode::EveryFrame, 0.125f, TEXT("ResizeControl"), ResizeOutputRoot);
        const float AtStart = ExpectSameLevels(*this, TEXT("control, a session start without a resize"), Before, Snapshot(*Subsys));
        AddInfo(FString::Printf(TEXT("control: max |dT_C| at a session start without a resize %.9f"), AtStart));
        WS->StopRecording();
    }

    // Case 1: resized with nothing else changed.
    {
        const TMap<FThermalLevelKey, FThermalLevel> Before = Snapshot(*Subsys);
        TestTrue(TEXT("case 1: the resize is accepted between sessions"), Thermal->SetResolution(32, 24));
        TestFalse(TEXT("case 1: the driven sensor waits for its next session"), Thermal->IsInitialized());
        const float AtShutdown = ExpectSameLevels(*this, TEXT("case 1, after the shutdown"), Before, Snapshot(*Subsys));
        WS->StartRecording(ERSRecordingMode::EveryFrame, 0.125f, TEXT("ResizeB"), ResizeOutputRoot);
        TestTrue(TEXT("case 1: the next session initialized it at the new size"), Thermal->IsInitialized()
            && Thermal->ImageWidth == 32 && Thermal->ImageHeight == 24);
        const float AtInit = ExpectSameLevels(*this, TEXT("case 1, after the re-init"), Before, Snapshot(*Subsys));
        AddInfo(FString::Printf(TEXT("case 1: max |dT_C| after shutdown %.9f, after re-init %.9f"), AtShutdown, AtInit));
        Subsys->AdvanceSeconds(1800.0);
        WS->StopRecording();
    }

    // Case 2: the hour (and with it the air temperature the ambient key's material is built with)
    // changes before the resize.
    {
        TestTrue(TEXT("case 2: the hour moves"), Subsys->SetTimeOfDayHours(18.0f));
        const TMap<FThermalLevelKey, FThermalLevel> Before = Snapshot(*Subsys);
        TestTrue(TEXT("case 2: the resize is accepted between sessions"), Thermal->SetResolution(48, 36));
        TestFalse(TEXT("case 2: the driven sensor waits for its next session"), Thermal->IsInitialized());
        WS->StartRecording(ERSRecordingMode::EveryFrame, 0.125f, TEXT("ResizeC"), ResizeOutputRoot);
        TestTrue(TEXT("case 2: the next session initialized it at the new size"), Thermal->IsInitialized()
            && Thermal->ImageWidth == 48 && Thermal->ImageHeight == 36);
        // NOTE: since RS ADR-0048 decision 12 a world with no climate profile runs a default profile's
        // daily air cycle, so the hour change really moves the air here (under the old constant-20 °C
        // struct defaults it did not). The re-init's cold-start advance then solves at the new air and
        // refreshes the two last-solve diagnostics; the STATE (T_C bit for bit, T_deep_C, pins, probes)
        // must still be untouched, and is.
        const float AtInit = ExpectSameLevels(*this, TEXT("case 2, after the re-init"), Before, Snapshot(*Subsys),
                                              /*bLastSolveMayRefresh=*/true);
        AddInfo(FString::Printf(TEXT("case 2: max |dT_C| after re-init %.9f"), AtInit));
        WS->StopRecording();
    }

    IFileManager::Get().DeleteDirectory(*OutDir, /*RequireExists*/ false, /*Tree*/ true);
    return true;
}

// A re-init with NOTHING changed must not re-seed any level (testbed 2.1e). The levels are first moved
// OFF their seed — each is pinned 5 °C above where it sits, released, and left to relax for a short
// advance — so each is mid-relaxation: a level whose cold start the re-init arms jumps back to its
// equilibrium, which no float rounding can hide, while a level left alone takes only the init's dt-0
// advance. The control at the end re-seeds on purpose (ColdStartLevels) and requires the ambient level to
// move, so this test can see a re-seed.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalReinitDoesNotReseedTest,
    "RealisticSensors.Thermal.ReinitUnchangedConfigDoesNotReseed", TestFlags)

bool FRSThermalReinitDoesNotReseedTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = RealisticSensorsTests::GetSensorWorldSubsystemOrFail(*this, Fx.World);
    UThermalWorldSubsystem* Subsys = Fx.World ? Fx.World->GetSubsystem<UThermalWorldSubsystem>() : nullptr;
    if (!WS || !Subsys)
    {
        AddError(TEXT("a subsystem is missing: the level assertions cannot run"));
        return false;
    }
    const FString OutDir = FSensorInterfaceUtils::ResolveOutputPath(ResizeOutputRoot);
    IFileManager::Get().DeleteDirectory(*OutDir, /*RequireExists*/ false, /*Tree*/ true);
    Subsys->SetTimeOfDayHours(10.0f);

    UThermalSensor* Thermal = NewObject<UThermalSensor>(Fx.HostActor, FName(TEXT("ThermalReinit")));
    Thermal->GetCommonSettings().ControlMode = ESensorControlMode::World;
    Thermal->GetCommonSettings().bExportFrameMetadata = false;
    Thermal->Config.SourceMode = EThermalSourceMode::Material;
    Thermal->ImageWidth = 64;
    Thermal->ImageHeight = 48;
    Fx.HostActor->AddInstanceComponent(Thermal);
    Thermal->RegisterComponent();
    FSensorInterfaceUtils::RegisterSensorWithControllers(Thermal);

    WS->StartRecording(ERSRecordingMode::EveryFrame, 0.125f, TEXT("ReinitA"), ResizeOutputRoot);
    if (!Thermal->IsInitialized())
    {
        AddError(TEXT("the thermal sensor did not initialize under this RHI -- nothing below can run."));
        WS->StopRecording();
        return false;
    }
    WS->StopRecording();

    // Off the seed: every level 5 °C warm, then 600 s of relaxation — a third of a Medium level's time
    // constant; even a Fast one (~120 s) is still ~0.03 °C off, far above float rounding.
    for (const TPair<FThermalLevelKey, FThermalLevel>& P : Snapshot(*Subsys))
    {
        Subsys->PinLevel(P.Key, P.Value.T_C + 5.0f);
        Subsys->ReleaseLevel(P.Key);
    }
    Subsys->AdvanceSeconds(600.0);
    const TMap<FThermalLevelKey, FThermalLevel> Before = Snapshot(*Subsys);
    if (!TestTrue(TEXT("precondition: the sensor registered levels"), Before.Num() > 0)
        || !TestNotNull(TEXT("precondition: the ambient level exists"), Before.Find(AmbientKey())))
    {
        return false;
    }

    // The re-init: the same sensor, the same config, shut down between sessions and initialized by the next.
    Thermal->ShutdownSensor();
    TestFalse(TEXT("precondition: the sensor is shut down"), Thermal->IsInitialized());
    WS->StartRecording(ERSRecordingMode::EveryFrame, 0.125f, TEXT("ReinitB"), ResizeOutputRoot);
    TestTrue(TEXT("the next session initialized it again"), Thermal->IsInitialized());
    const TMap<FThermalLevelKey, FThermalLevel> After = Snapshot(*Subsys);
    WS->StopRecording();

    TestEqual(TEXT("the re-init registered no new level and lost none"), After.Num(), Before.Num());
    int32 Compared = 0;
    for (const TPair<FThermalLevelKey, FThermalLevel>& B : Before)
    {
        const FThermalLevel* A = After.Find(B.Key);
        const FString K = KeyText(B.Key);
        if (!TestNotNull(FString::Printf(TEXT("level %s still exists"), *K), A)) { continue; }
        ++Compared;
        if (!SameBits(A->T_C, B.Value.T_C))
        {
            AddError(FString::Printf(TEXT("%s T_C changed across the re-init: %.12g -> %.12g (delta %.6g) — re-seeded"),
                *K, (double)B.Value.T_C, (double)A->T_C, (double)(A->T_C - B.Value.T_C)));
        }
        if (!SameBits(A->T_deep_C, B.Value.T_deep_C))
        {
            AddError(FString::Printf(TEXT("%s T_deep_C changed across the re-init: %.12g -> %.12g"),
                *K, (double)B.Value.T_deep_C, (double)A->T_deep_C));
        }
    }
    AddInfo(FString::Printf(TEXT("levels compared across the re-init: %d"), Compared));

    // The control: a deliberate re-seed of the same state moves the ambient level.
    Subsys->ColdStartLevels();
    const FThermalLevel* Reseeded = Subsys->GetLevel(AmbientKey());
    const FThermalLevel* Held = After.Find(AmbientKey());
    if (TestNotNull(TEXT("control: the ambient level exists"), Reseeded) && Held)
    {
        TestTrue(FString::Printf(TEXT("control: a re-seed moves the ambient level past the seed tolerance (%.6g -> %.6g)"),
                (double)Held->T_C, (double)Reseeded->T_C),
            FMath::Abs(Reseeded->T_C - Held->T_C) > 1e-2f);
    }

    IFileManager::Get().DeleteDirectory(*OutDir, /*RequireExists*/ false, /*Tree*/ true);
    return true;
}

// Two material-mode thermal sensors in ONE world, each minting a level during its own capture walk,
// under a frozen clock (testbed 2.1f B). A level created during a walk is a MEMBER level (ADR-0027 2b:
// a measurable actor rendering through a pooled class MID gets its own key), and its cold start is
// owed while the walk runs and taken when the walk closes. Since 2.1f the "owed, not yet taken" state
// is the WORLD's (UThermalWorldSubsystem::FThermalColdStartScope), not each sensor's, so this pins:
//   * each sensor's walk seeds the key it minted — at T_eq, stamped at the current thermal second,
//     never left at FThermalLevel's 25 C struct default (which a frozen clock would render for ever);
//   * the world ends up bit-for-bit where ONE sensor doing both captures leaves it: every level, every
//     field (the two-sensor world also takes the second sensor's init, whose cold start is a dt-0 step
//     on every level that already advanced).
// The captures run under -nullrhi: nothing renders, but the resolve walk, the member mint and the
// deferral all run (CameraSensorFirstRenderCutTests drives the same path). The mint needs a sun and a
// measurable mesh, so a directional thermal source and engine spheres are spawned; the spheres carry a
// palette class's stencil so their slot resolves to that class's POOLED MID.
//
// RED (planted 2026-10-27, testbed 2.1f B): with the outermost close dropping the owed seed, every
// member level stays at the sentinel and 25 C. NOT caught here, measured: a scope that never opens
// (a member seed is path-free, so seeding mid-walk lands on the same bits), and a sensor that
// replays onto its MIDs before the world seed (the levels are right; only a MID's scalar is wrong,
// and nothing public reads it under -nullrhi).
namespace
{
    const TCHAR* TwoSensorOutputRoot = TEXT("RealisticSensorsTests/ThermalColdStartTwoSensors");

    struct FTwoSensorWorld
    {
        RealisticSensorsTests::FControllerFixture Fx;
        UThermalWorldSubsystem* Subsys = nullptr;
        uint8 ClassId = 0;
        FThermalLevelKey PooledKey;
        /** The spheres' material, made once per world. */
        UMaterial* Switched = nullptr;

        /** The sun, the clock at 10:00, and the first sphere. False (with an error) when the world
         *  cannot hold the rig. */
        bool Build(FAutomationTestBase& Test)
        {
            Subsys = Fx.World ? Fx.World->GetSubsystem<UThermalWorldSubsystem>() : nullptr;
            if (!Subsys) { Test.AddError(TEXT("no thermal world subsystem")); return false; }
            Subsys->SetTimeOfDayHours(10.0f);

            AActor* SunActor = Fx.World->SpawnActor<AActor>();
            UThermalObjectComponent* Sun = NewObject<UThermalObjectComponent>(SunActor);
            Sun->Shape         = EThermalSourceShape::Directional;
            Sun->Temperature_C = 5500.0f;
            Sun->bSkipDynamics = true;
            SunActor->AddInstanceComponent(Sun);
            Sun->RegisterComponent();
            Sun->SetWorldRotation(FRotator(-60.0f, 0.0f, 0.0f));
            return true;
        }

        UThermalSensor* AddSensor(FAutomationTestBase& Test, const TCHAR* Name)
        {
            UThermalSensor* S = NewObject<UThermalSensor>(Fx.HostActor, FName(Name));
            S->GetCommonSettings().ControlMode = ESensorControlMode::Manual;
            S->GetCommonSettings().OutputPath = TwoSensorOutputRoot;
            S->GetCommonSettings().bExportConfigMetadata = false;
            S->GetCommonSettings().bExportFrameMetadata = false;
            S->Config.SourceMode = EThermalSourceMode::Material;
            S->ImageWidth = 16;
            S->ImageHeight = 16;
            Fx.HostActor->AddInstanceComponent(S);
            S->RegisterComponent();
            static_cast<UCameraSensorBase*>(S)->InitializeSensor();
            if (!Test.TestTrue(FString::Printf(TEXT("precondition: %s initialized under this RHI"), Name), S->IsInitialized()))
            {
                return nullptr;
            }
            // The class the spheres are tagged with: the world's data asset's first non-zero class (0 is the
            // ambient key's, which is flat by design and mints no members).
            const USemanticPaletteAsset* Palette = USensorWorldSubsystem::ResolveLabelPalette(S);
            if (ClassId == 0 && Palette)
            {
                for (const FSemanticClassEntry& E : Palette->Classes)
                {
                    if (E.ClassID > 0) { ClassId = static_cast<uint8>(E.ClassID); break; }
                }
                PooledKey = RS::Thermal::MakeClassKey(ClassId);
            }
            Test.TestTrue(TEXT("precondition: the sensor's palette has a non-zero class"), ClassId > 0);
            return S;
        }

        /** An engine sphere, named (so both worlds key it the same), tagged with ClassId (RS_Seg=; the world labels
         *  it while a stencil-mode thermal sensor reads labels, RS ADR-0051), drawn with a material that carries the
         *  thermal switch (material mode leaves an unswitched one out, and mints no level for it: RS ADR-0057). */
        AActor* SpawnSphere(FAutomationTestBase& Test, const TCHAR* Name, const FVector& Location)
        {
            UStaticMesh* Mesh = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Sphere.Sphere"));
            FActorSpawnParameters P;
            P.Name = FName(Name);
            AStaticMeshActor* A = Mesh ? Fx.World->SpawnActor<AStaticMeshActor>(Location, FRotator::ZeroRotator, P) : nullptr;
            if (!A) { Test.AddError(FString::Printf(TEXT("could not spawn %s"), Name)); return nullptr; }
            UStaticMeshComponent* SMC = A->GetStaticMeshComponent();
            SMC->SetMobility(EComponentMobility::Movable);   // before SetStaticMesh: a Static component refuses it
            SMC->SetStaticMesh(Mesh);
#if WITH_EDITOR
            if (!Switched)
            {
                static int32 Made = 0;
                Switched = RealisticSensorsTests::MakeSwitchedMaterial(*FString::Printf(TEXT("RsColdStartSwitched%d"), Made++));
            }
            SMC->SetMaterial(0, Switched);
#endif
            A->Tags.Add(FName(*FString::Printf(TEXT("RS_Seg=%d"), ClassId)));
            return A;
        }

        static void Capture(FAutomationTestBase& Test, UThermalSensor* S, int64 Frame, int64& PreviousNs)
        {
            const FSensorTimingInfo Timing = FSensorTimingInfo::AtCapture(Frame, 1.0 + 0.1 * Frame, PreviousNs);
            PreviousNs = Timing.CaptureEndNs;
            Test.TestTrue(FString::Printf(TEXT("%s: capture %lld ran"), *S->GetName(), Frame),
                          S->PerformCapture(Timing));
        }
    };

    /** The member level of Actor under the pooled key: present, seeded at the CURRENT thermal second,
     *  and not holding the 25 C struct default. */
    void ExpectSeededMember(FAutomationTestBase& Test, const TCHAR* When, const FTwoSensorWorld& W, const AActor* Actor)
    {
        const FThermalLevel* L = W.Subsys->GetLevel(RS::Thermal::MakeMemberKey(W.PooledKey, Actor));
        if (!Test.TestNotNull(FString::Printf(TEXT("%s: the walk minted %s's member level"), When, *Actor->GetName()), L))
        {
            return;
        }
        Test.TestEqual(FString::Printf(TEXT("%s: %s's member level was seeded at the current thermal second"), When, *Actor->GetName()),
                       L->LastThermalSeconds, W.Subsys->GetThermalSeconds());
        Test.TestFalse(FString::Printf(TEXT("%s: %s's member level is not the 25 C struct default (T_C %.9g)"), When, *Actor->GetName(), (double)L->T_C),
                       SameBits(L->T_C, FThermalLevel().T_C));
    }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalColdStartTwoSensorsOneWorldTest,
    "RealisticSensors.Thermal.ColdStartScope.TwoSensorsOneWorld", TestFlags)

bool FRSThermalColdStartTwoSensorsOneWorldTest::RunTest(const FString& Parameters)
{
    // What this test judges (levels) needs no GPU. Under NullRHI the capture draws nothing (its tables have no render
    // resource), so its walk, the resolve, is called directly.
    const FString OutDir = FSensorInterfaceUtils::ResolveOutputPath(TwoSensorOutputRoot);
    auto Walk = [this](UThermalSensor* S, int64 Frame, int64& PreviousNs)
    {
        if (FApp::CanEverRender())
        {
            FTwoSensorWorld::Capture(*this, S, Frame, PreviousNs);
        }
        else
        {
            S->ResolveBranchRows(*S->GetWorld());
        }
    };

    // The answer of ONE sensor: it captures, a second sphere appears, it captures again.
    TMap<FThermalLevelKey, FThermalLevel> OneSensor;
    {
        FTwoSensorWorld W;
        if (!W.Build(*this)) { return false; }
        UThermalSensor* S = W.AddSensor(*this, TEXT("ColdStartOnly"));
        if (!S) { return false; }
        AActor* A = W.SpawnSphere(*this, TEXT("ColdStartSphereA"), FVector(1000.0, 0.0, 0.0));
        if (!A) { return false; }
        const double Clock = W.Subsys->GetThermalSeconds();
        int64 PrevNs = INDEX_NONE;
        Walk(S, 0, PrevNs);
        ExpectSeededMember(*this, TEXT("one sensor, first capture"), W, A);
        AActor* B = W.SpawnSphere(*this, TEXT("ColdStartSphereB"), FVector(1000.0, 500.0, 0.0));
        if (!B) { return false; }
        Walk(S, 1, PrevNs);
        ExpectSeededMember(*this, TEXT("one sensor, second capture"), W, B);
        TestEqual(TEXT("one sensor: the clock stayed frozen"), W.Subsys->GetThermalSeconds(), Clock);
        OneSensor = Snapshot(*W.Subsys);
    }

    // Two sensors: the first one's walk mints A's level, the second one's walk mints B's.
    {
        FTwoSensorWorld W;
        if (!W.Build(*this)) { return false; }
        UThermalSensor* S1 = W.AddSensor(*this, TEXT("ColdStartFirst"));
        UThermalSensor* S2 = W.AddSensor(*this, TEXT("ColdStartSecond"));
        if (!S1 || !S2) { return false; }
        AActor* A = W.SpawnSphere(*this, TEXT("ColdStartSphereA"), FVector(1000.0, 0.0, 0.0));
        if (!A) { return false; }
        const double Clock = W.Subsys->GetThermalSeconds();
        int64 PrevNs1 = INDEX_NONE, PrevNs2 = INDEX_NONE;
        Walk(S1, 0, PrevNs1);
        ExpectSeededMember(*this, TEXT("two sensors, the first one's walk"), W, A);
        AActor* B = W.SpawnSphere(*this, TEXT("ColdStartSphereB"), FVector(1000.0, 500.0, 0.0));
        if (!B) { return false; }
        TestNull(TEXT("precondition: B has no level before the second sensor's walk"),
                 W.Subsys->GetLevel(RS::Thermal::MakeMemberKey(W.PooledKey, B)));
        Walk(S2, 0, PrevNs2);
        ExpectSeededMember(*this, TEXT("two sensors, the second one's walk"), W, B);
        TestEqual(TEXT("two sensors: the clock stayed frozen"), W.Subsys->GetThermalSeconds(), Clock);

        const float MaxDelta = ExpectSameLevels(*this, TEXT("two sensors against one"), OneSensor, Snapshot(*W.Subsys));
        AddInfo(FString::Printf(TEXT("levels: %d; max |dT_C| two sensors against one %.9g"), OneSensor.Num(), MaxDelta));
    }

    IFileManager::Get().DeleteDirectory(*OutDir, /*RequireExists*/ false, /*Tree*/ true);
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
