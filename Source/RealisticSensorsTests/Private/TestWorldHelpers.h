// Helpers for creating a transient UWorld + AActor + USensorController fixture
// for tests that need a real UE world context (any test exercising
// USensorController/USensorWorldSubsystem lifecycle).
#pragma once

#include "CoreMinimal.h"
#include "Engine/World.h"
#include "Engine/Engine.h"
#include "Misc/AutomationTest.h"
#include "Misc/OutputDeviceRedirector.h"
#include "Misc/ScopeLock.h"
#include "UObject/UObjectGlobals.h"
#include "Control/SensorController.h"
#include "Control/SensorWorldSubsystem.h"
#include "Components/MeshComponent.h"
#include "TestSensor.h"

namespace RealisticSensorsTests
{
    /** One engine tick as USensorWorldSubsystem's OnWorldTickStart handler sees it: the previous tick advanced the
     *  world clock by Dt. The engine moves UWorld::TimeSeconds only inside UWorld::Tick, which a broadcast does not run,
     *  and the recording cadence reads that clock, not Dt — so a test tick must move it. */
    inline void TickWorld(UWorld* World, float Dt)
    {
        World->TimeSeconds += Dt;
        FWorldDelegates::OnWorldTickStart.Broadcast(World, LEVELTICK_All, Dt);
    }

    /** Frees the test worlds already destroyed: a full garbage collection. Call it once at the end of a test world's
     *  teardown, after DestroyWorld and DestroyWorldContext, and only where nothing still in use holds an unrooted UObject.
     *  Ref: UWorld::FinishDestroy, Engine/Source/Runtime/Engine/Private/World.cpp:1604 (UE 5.8) — the only release of a
     *  destroyed world's renderer scene (FScene); DestroyWorld does not release it, and ReleaseScene is otherwise called
     *  only from InitWorld and a feature-level change.
     *  NOTE: without it the suite's worlds keep their renderer scenes until the engine's periodic collection (every
     *  61.1 s by default, gc.TimeBetweenPurgingPendingKillObjects), which a suite that runs in under a minute never
     *  reaches; on a real GPU their reserved buffers pile up until the device is removed (seen in the testbed:
     *  the ActorNames group on a GPU, about its 76th test). */
    inline void FreeDestroyedTestWorlds()
    {
        CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
    }

    /** Counts the log lines that contain Needle while in scope, whatever their verbosity — an
     *  expected message is handed on demoted, and a line that must NOT appear is counted too. Usable
     *  on any thread (a device that is not is handed its lines later). */
    struct FTextCapture : public FOutputDevice
    {
        explicit FTextCapture(const TCHAR* InNeedle) : Needle(InNeedle) { GLog->AddOutputDevice(this); }
        virtual ~FTextCapture() override { GLog->RemoveOutputDevice(this); }
        virtual bool CanBeUsedOnMultipleThreads() const override { return true; }
        virtual void Serialize(const TCHAR* V, ELogVerbosity::Type, const FName&) override
        {
            if (FCString::Strstr(V, Needle)) { FScopeLock Guard(&Lock); ++Count; }
        }
        int32 Num() { FScopeLock Guard(&Lock); return Count; }
        const TCHAR* Needle;
        FCriticalSection Lock;
        int32 Count = 0;
    };

    /** The text of the not-held Warning for a held name that actors no running session writes it for
     *  carry too (USensorWorldSubsystem::LogNotHeldName), and of no other line. */
    inline const TCHAR* NotHeldNameText() { return TEXT("shares ONE name with"); }

    /** The fixture world's USensorWorldSubsystem, or nullptr after an Error saying what is missing. The
     *  fixture is deterministic, so a missing world or subsystem is a bug in it, and a test that returned
     *  a pass here would have checked nothing. */
    inline USensorWorldSubsystem* GetSensorWorldSubsystemOrFail(FAutomationTestBase& Test, UWorld* World)
    {
        if (!World)
        {
            Test.AddError(TEXT("FIXTURE: the test fixture provided no UWorld, so nothing was tested. "
                "FControllerFixture creates one with UWorld::CreateWorld; see TestWorldHelpers.h."));
            return nullptr;
        }
        USensorWorldSubsystem* Subsystem = World->GetSubsystem<USensorWorldSubsystem>();
        if (!Subsystem)
        {
            Test.AddError(TEXT("FIXTURE: USensorWorldSubsystem is not present on the fixture's world, so nothing was "
                "tested. Run in the host project's editor target (UnrealEditor-Cmd with the testbed .uproject)."));
        }
        return Subsystem;
    }

    /** RAII fixture: transient UWorld + a single AActor with a USensorController. */
    struct FControllerFixture
    {
        UWorld* World = nullptr;
        FWorldContext* WorldContext = nullptr;
        AActor* HostActor = nullptr;
        USensorController* Controller = nullptr;

        FControllerFixture()
        {
            // Transient world for unit-style tests; not a level. It does get a renderer scene, which only a garbage
            // collection frees (FreeDestroyedTestWorlds, at teardown).
            WorldContext = &GEngine->CreateNewWorldContext(EWorldType::Game);
            World = UWorld::CreateWorld(EWorldType::Game, /*bInformEngineOfWorld*/ false);
            WorldContext->SetCurrentWorld(World);
            World->InitializeActorsForPlay(FURL(), /*bResetTime*/ true);

            HostActor = World->SpawnActor<AActor>();
            check(HostActor);

            Controller = NewObject<USensorController>(HostActor);
            // Tests write under Saved/RealisticSensorsTests, never the real output root a controller defaults to.
            Controller->OutputPath = TEXT("RealisticSensorsTests");
            HostActor->AddInstanceComponent(Controller);
            Controller->RegisterComponent();
        }

        ~FControllerFixture()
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
            FreeDestroyedTestWorlds();
        }

        UTestSensor* SpawnSensorOnHost(ESensorControlMode Mode = ESensorControlMode::Group)
        {
            UTestSensor* Sensor = NewObject<UTestSensor>(HostActor);
            Sensor->GetCommonSettings().ControlMode = Mode;
            HostActor->AddInstanceComponent(Sensor);
            Sensor->RegisterComponent();
            return Sensor;
        }
    };
}

/** A friend of USensorWorldSubsystem: gives the world records that hand out numbers no small scene hands out, so its
 *  tables are BUILT from them (USensorWorldSubsystem::GetLabelTables) and a test can pin how; holds a test's own
 *  instance tables as the world's (RS ADR-0052); reads the loan's state. */
struct FRsLabelTablesTestAccess
{
    /** A record of thermal's private number, as AcquirePrivateStencil makes one: Mesh rests on Number; ClassID 0 is a
     *  mesh no tag labels. The labels change.
     *  @param World    The world's recorder.
     *  @param Mesh     The mesh.
     *  @param Number   Its private number.
     *  @param ClassID  The mesh's class. */
    static void HandOutPrivateNumber(USensorWorldSubsystem& World, UMeshComponent* Mesh, uint8 Number, uint8 ClassID)
    {
        FRsMeshLabel& Rec = World.MeshLabels.FindOrAdd(FObjectKey(Mesh));
        Rec.Mesh = Mesh;
        Rec.Owner = Mesh->GetOwner();
        Rec.bTagged = ClassID != 0;
        Rec.ClassID = ClassID;
        Rec.PrivateStencil = Number;
        ++World.LabelGeneration;
    }

    /** Make an instance tables block the world's, as built at its current label generation (RS ADR-0052): what a
     *  capture with instances records and decodes with, with numbers and draws no small test scene hands out. The
     *  loan list is emptied (a test sensor renders nothing). The next label change builds the world's own again.
     *  @param World            The world's recorder.
     *  @param ClassOfInstance  The class of each number, by number.
     *  @param Draws            1 or 2. */
    static void SetInstanceTables(USensorWorldSubsystem& World, const TArray<uint8>& ClassOfInstance, int32 Draws)
    {
        TSharedRef<FRsInstanceTables> Tables = MakeShared<FRsInstanceTables>();
        Tables->ClassOfInstance = ClassOfInstance;
        Tables->Draws = Draws;
        World.InstanceTables = Tables;
        World.LoanList.Reset();
        World.InstanceTablesGeneration = World.LabelGeneration;
    }

    /** The labels change, as a relabel that changed a class moves them: whatever was built from the tables is built
     *  again at its next read.
     *  @param World  The world's recorder. */
    static void MoveLabelGeneration(USensorWorldSubsystem& World)
    {
        ++World.LabelGeneration;
    }

    /** The next instance number the world hands out, set as if that many had been handed out already (RS ADR-0052):
     *  65,280 real meshes do not fit a unit test.
     *  @param World  The world's recorder; it numbers instances already.
     *  @param Next   The next number. */
    static void SetNextInstanceNumber(USensorWorldSubsystem& World, uint32 Next)
    {
        World.NextInstanceID = Next;
    }

    /** Is a stencil loan out (the flag every world write of label state checks)?
     *  @param World  The world's recorder.
     *  @return true from LendInstanceStencils to ReturnLentStencils. */
    static bool AreStencilsLent(const USensorWorldSubsystem& World)
    {
        return World.bStencilsLent;
    }
};
