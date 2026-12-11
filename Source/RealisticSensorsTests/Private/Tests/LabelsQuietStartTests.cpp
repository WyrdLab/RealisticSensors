// LabelsQuietStartTests.cpp — the world numbers its instances again at a quiet recording start (RS ADR-0052 decision
// 12; the owner's answer to the stage 2 design, question 12).
//
// PURPOSE
// Instance numbers are handed out, never reused, so a host that spawns and destroys labelled actors would reach two
// draws, and in a long run the limit, in a world that never held that many. When a recording session starts (the world
// recorder's or a controller's: FSensorCaptureDriver::BeginSession) and the start is QUIET (no other session runs in the
// world; no instance reader holds a frame captured and not yet delivered; none writes its own folder outside a session),
// the world numbers its instances again from 1 in actor name order before the session opens in its sensors, every
// instance reader rebuilds its records, and the draws go back to one at 255 numbers or fewer. A start that is not quiet
// keeps the numbers.
//
//   Labels.Numbers.QuietSessionStartNumbersAgain
//       A world session; an actor destroyed and one spawned in it (the spawn numbered 4, after the others). The next
//       session numbers again from 1 in name order: the world's numbers and actor ids, the session's instance_map.json,
//       and its TrackedActors frame 0's per-component instance_id all say the spawn is 1.
//   Labels.Numbers.SessionStartBesideALiveSessionKeepsNumbers
//       A controller's session started while the world's runs, and the world's started while a controller's runs,
//       each with an actor numbered out of name order: the numbers are kept, both sensors read them, and the start says
//       why in one Log line. The controller's start with nothing else running numbers again (a controller's start is
//       one too).
//   Labels.Numbers.SessionStartWithAFrameInFlightKeepsNumbers
//       A controller's segmentation sensor captured between its sessions, its frame not yet delivered: the world's
//       session start keeps the numbers and says which sensor holds a frame. Once the frame is delivered, the next start
//       numbers again.
//   Labels.Numbers.SpawnAndDestroyOverManySessionsStaysAtTheLiveCountAndOneDraw
//       Thirty world sessions, each spawning ten labelled actors and destroying them (300 numbers handed out in all,
//       past 255): every session starts at the live count, its spawns take the numbers after it, and the world draws once.
//   Labels.Numbers.QuietSessionStartPutsTheDrawsBackToOne
//       A controller session in a world past 255 numbers draws twice (its two survivors sort last: 256 and 257); the
//       others destroyed, the next quiet start draws once: its capture enqueues no second draw, and its frame decodes
//       from the class render alone with the new tables (the survivors 1 and 2). With bStartInstancesInTwoDraws set, a
//       quiet start over the same two numbers draws twice.
//   Labels.Numbers.QuietSessionStartNumbersASpawnOfTheSameTickInNameOrder
//       An actor spawned just before a quiet start, with no dispatch between: the start dispatches it first, so it takes
//       its place in name order (1), as a fresh start of the same scene gives it.
//   Labels.Numbers.SessionStartBesideAHandDrivenReaderKeepsNumbers
//       A Manual segmentation sensor with instances (its records open outside any session) keeps the numbers at every
//       start, and a Warning (once per start, where every other reason is a Log line) names it; once it is shut down,
//       the next start numbers again.
//   Labels.Numbers.ReaderStartedBeforeItsOwnersSessionKeepsNumbersOnce
//       A World segmentation sensor with instances started by hand before the world's first recording (its records
//       open): that recording takes it in, so its start keeps the numbers on a Log line that says so, not the Warning
//       for a sensor no session takes in; its records close with that recording, and the next start numbers again with
//       no shutdown.
//   Labels.Numbers.ReaderOutsideAQuietStartWritesItsMapAtItsNextCapture
//       A controller's sensor between its sessions, rebuilt by the world's quiet start: its next capture writes its
//       instance_map.json again with the new numbers, with one Warning; a second capture says nothing more.
//   Labels.Numbers.NumberingStoppedInsideARecordingSweepsAtOnce
//       (RS ADR-0052 decision 14's sweep, with the quiet start's TrackedActors.) In a world recording the last sensor
//       with instances leaves: both actors' registrations go at once, and that recording's next frame lists them; an
//       actor is untagged and a new sensor with instances numbers again (the other actor takes the untagged one's
//       number): the untagged actor holds no registration, and no frame of that recording or the next writes an
//       instance id under two actors.
//   Labels.Numbers.LastReaderLeavingSweepsAtOnceWhateverSessionRuns
//       The last sensor with instances leaving sweeps at once whatever session runs: during a controller's session
//       alone, and a world recording started inside that session lists no stale component in its frame 0; and inside a
//       world recording with a controller's session in it, where the registration goes at the leave, not at either
//       session's end.
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi -NoTextureStreaming \
//     -ExecCmds="Automation RunTests RealisticSensors.Labels.Numbers;Quit"

#include "Misc/AutomationTest.h"
#include "../TestWorldHelpers.h"
#include "../TestSinkFakes.h"
#include "../TestPolledSensors.h"
#include "../TestNullRhiReadback.h"
#include "CameraSensors/Segmentation/SemanticSegmentationSensor.h"
#include "Components/StaticMeshComponent.h"
#include "Control/SensorController.h"
#include "Control/SensorWorldSubsystem.h"
#include "Core/SensorExportUtils.h"
#include "Core/SensorInterfaceUtils.h"
#include "Dom/JsonObject.h"
#include "Engine/StaticMeshActor.h"
#include "HAL/FileManager.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    using RealisticSensorsTests::FRecordingSink;
    using RealisticSensorsTests::TScopedSink;

    /** The line a start that keeps the numbers logs, and the one a quiet start logs. */
    const TCHAR* const KeptText = TEXT("the world keeps its instance numbers");
    const TCHAR* const NumberedAgainText = TEXT("the world numbered its instances again from 1");

    /** One test's world sessions and controller under Saved/RealisticSensorsTests/LabelsQuiet/<Name>, deleted before
     *  and after. */
    struct FQuietRig
    {
        RealisticSensorsTests::FControllerFixture& Fx;
        USensorWorldSubsystem* WS = nullptr;
        FString Root;

        FQuietRig(RealisticSensorsTests::FControllerFixture& InFx, const TCHAR* Name) : Fx(InFx)
        {
            WS = Fx.World ? Fx.World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
            Root = FPaths::Combine(FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir()),
                TEXT("RealisticSensorsTests"), TEXT("LabelsQuiet"), Name);
            IFileManager::Get().DeleteDirectory(*Root, /*RequireExists*/ false, /*Tree*/ true);
            Fx.Controller->bAutoStart = false;
            Fx.Controller->OutputPath = Root / TEXT("Controller");
        }

        ~FQuietRig()
        {
            if (WS && WS->IsRecording()) { WS->StopRecording(); }
            if (Fx.Controller->IsCapturing()) { Fx.Controller->StopCapturing(); }
            IFileManager::Get().DeleteDirectory(*Root, /*RequireExists*/ false, /*Tree*/ true);
        }

        /** A static mesh actor named Name (the world numbers in actor name order), tagged with Class and RS_Name=Name. */
        UStaticMeshComponent* Spawn(const FString& Name, int32 Class)
        {
            FActorSpawnParameters Params;
            Params.Name = FName(*Name);
            AStaticMeshActor* A = Fx.World->SpawnActor<AStaticMeshActor>(AStaticMeshActor::StaticClass(), FTransform::Identity, Params);
            if (!A) { return nullptr; }
            A->GetStaticMeshComponent()->SetMobility(EComponentMobility::Movable);
            A->Tags.Add(FName(*FString::Printf(TEXT("RS_Seg=%d"), Class)));
            A->Tags.Add(FName(*FString::Printf(TEXT("RS_Name=%s"), *Name)));
            return A->GetStaticMeshComponent();
        }

        /** A segmentation sensor with instances that the world recorder drives (World mode), in its list as BeginPlay
         *  would put it; started by the world's first session. */
        USemanticSegmentationSensor* AddWorldSeg(const TCHAR* Name)
        {
            USemanticSegmentationSensor* S = NewObject<USemanticSegmentationSensor>(Fx.HostActor, FName(Name));
            S->GetCommonSettings().ControlMode = ESensorControlMode::World;
            S->Config.bEnableInstanceOutput = true;
            S->ImageWidth = 32;
            S->ImageHeight = 32;
            Fx.HostActor->AddInstanceComponent(S);
            S->RegisterComponent();
            FSensorInterfaceUtils::RegisterSensorWithControllers(S);
            return S;
        }

        /** A segmentation sensor with instances and fake readback queues that the fixture's controller drives (Group),
         *  writing into Sink only; started by the controller's first session. */
        UTestQueuedSegSensor* AddControllerSeg(const TCHAR* Name, FName Sink)
        {
            UTestQueuedSegSensor* S = NewObject<UTestQueuedSegSensor>(Fx.HostActor, FName(Name));
            FSensorCommonSettings& Common = S->GetCommonSettings();
            Common.ControlMode = ESensorControlMode::Group;
            Common.Sinks = { Sink };
            Common.bExportConfigMetadata = false;
            Common.bExportFrameMetadata = false;
            S->Config.bEnableInstanceOutput = true;
            S->bFakeInstancePass = true;
            S->bEnableVisualizationRT = false;
            S->ImageWidth = 8;
            S->ImageHeight = 2;
            Fx.HostActor->AddInstanceComponent(S);
            S->RegisterComponent();
            Fx.Controller->Sinks = { Sink };
            Fx.Controller->RegisterSensor(TScriptInterface<ISensorInterface>(S));
            return S;
        }

        bool StartWorld(const FString& Session)
        {
            return WS->StartRecording(ERSRecordingMode::Manual, 0.033f, Session, Root);
        }

        uint32 Number(const UMeshComponent* Mesh) const { return WS->InstanceIDOfMesh(Mesh); }
    };

    /** The actor id Sensor's records give the instance Mesh wears; 0 when it holds none. */
    uint32 ActorIdOf(const USensorWorldSubsystem* WS, const USemanticSegmentationSensor* Sensor, const UMeshComponent* Mesh)
    {
        const FInstanceInfo* Info = Sensor->GetInstanceMap().Find(WS->InstanceIDOfMesh(Mesh));
        return Info ? Info->ActorID : 0;
    }

    TSharedPtr<FJsonObject> ReadJson(const FString& Path)
    {
        FSensorExportUtils::FlushPendingExports(5.0f);
        FString Text;
        TSharedPtr<FJsonObject> Root;
        if (!FFileHelper::LoadFileToString(Text, *Path) || !FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Text), Root))
        {
            return nullptr;
        }
        return Root;
    }

    /** name -> the instance ids an instance_map.json gives its actor (actor_name, instance_ids), and name -> actor_id. */
    void ReadMap(const TSharedPtr<FJsonObject>& Map, TMap<FString, TArray<int64>>& OutIds, TMap<FString, int64>& OutActorIds)
    {
        const TArray<TSharedPtr<FJsonValue>>* Actors = nullptr;
        if (!Map.IsValid() || !Map->TryGetArrayField(TEXT("actors"), Actors)) { return; }
        for (const TSharedPtr<FJsonValue>& V : *Actors)
        {
            const TSharedPtr<FJsonObject> A = V->AsObject();
            FString Name;
            double ActorId = 0.0;
            const TArray<TSharedPtr<FJsonValue>>* Ids = nullptr;
            if (!A.IsValid() || !A->TryGetStringField(TEXT("actor_name"), Name)) { continue; }
            A->TryGetNumberField(TEXT("actor_id"), ActorId);
            OutActorIds.Add(Name, static_cast<int64>(ActorId));
            TArray<int64>& Out = OutIds.Add(Name);
            if (A->TryGetArrayField(TEXT("instance_ids"), Ids))
            {
                for (const TSharedPtr<FJsonValue>& Id : *Ids) { Out.Add(static_cast<int64>(Id->AsNumber())); }
            }
        }
    }

    /** name -> the instance_id of each component a TrackedActors frame writes for its actor. */
    TMap<FString, TArray<int64>> ReadTrackedIds(const TSharedPtr<FJsonObject>& Frame)
    {
        TMap<FString, TArray<int64>> Out;
        const TArray<TSharedPtr<FJsonValue>>* Actors = nullptr;
        if (!Frame.IsValid() || !Frame->TryGetArrayField(TEXT("actors"), Actors)) { return Out; }
        for (const TSharedPtr<FJsonValue>& V : *Actors)
        {
            const TSharedPtr<FJsonObject> A = V->AsObject();
            FString Name;
            const TArray<TSharedPtr<FJsonValue>>* Components = nullptr;
            if (!A.IsValid() || !A->TryGetStringField(TEXT("name"), Name)) { continue; }
            TArray<int64>& Ids = Out.Add(Name);
            if (A->TryGetArrayField(TEXT("components"), Components))
            {
                for (const TSharedPtr<FJsonValue>& C : *Components)
                {
                    double Id = 0.0;
                    if (C->AsObject().IsValid() && C->AsObject()->TryGetNumberField(TEXT("instance_id"), Id)) { Ids.Add(static_cast<int64>(Id)); }
                }
            }
        }
        return Out;
    }

    /** A Manual segmentation sensor with instances, started and shut down by the test (its own folder under Root). */
    USemanticSegmentationSensor* AddHandSeg(FQuietRig& Rig, const TCHAR* Name)
    {
        USemanticSegmentationSensor* S = NewObject<USemanticSegmentationSensor>(Rig.Fx.HostActor, FName(Name));
        S->GetCommonSettings().ControlMode = ESensorControlMode::Manual;
        S->GetCommonSettings().OutputPath = Rig.Root / Name;
        S->Config.bEnableInstanceOutput = true;
        S->ImageWidth = 32;
        S->ImageHeight = 32;
        Rig.Fx.HostActor->AddInstanceComponent(S);
        S->RegisterComponent();
        return S;
    }

    /** One Manual capture of the world recorder's session and its TrackedActors frame's component ids by actor name;
     *  OutFrame is -1 when the capture failed. */
    TMap<FString, TArray<int64>> CaptureTrackedIds(FQuietRig& Rig, const FString& Session, int64& OutFrame)
    {
        OutFrame = -1;
        TArray<FSensorCaptureReport> Report;
        bool bFlushed = false;
        double FlushMs = 0.0;
        FString Error;
        int64 Frame = -1;
        if (!Rig.WS->CaptureManual(Frame, Report, bFlushed, FlushMs, Error))
        {
            return {};
        }
        OutFrame = Frame;
        return ReadTrackedIds(ReadJson(Rig.Root / Session / TEXT("TrackedActors") / FString::Printf(TEXT("%06lld.json"), Frame)));
    }

    /** The instance ids listed under more than one actor in a frame's component ids. */
    TArray<int64> IdsUnderTwoActors(const TMap<FString, TArray<int64>>& Tracked)
    {
        TMap<int64, int32> Count;
        for (const TPair<FString, TArray<int64>>& Pair : Tracked)
        {
            TSet<int64> Once;
            for (const int64 Id : Pair.Value) { Once.Add(Id); }
            for (const int64 Id : Once) { ++Count.FindOrAdd(Id); }
        }
        TArray<int64> Out;
        for (const TPair<int64, int32>& Pair : Count) { if (Pair.Value > 1) { Out.Add(Pair.Key); } }
        return Out;
    }

    /** A capture's timing outside any session (bSynchronous: delivered inside the capture). */
    FSensorTimingInfo OutsideTiming(int64 Frame, bool bSynchronous)
    {
        FSensorTimingInfo T = FSensorTimingInfo::AtCapture(Frame, 1.0 + 0.1 * Frame, INDEX_NONE);
        T.bSynchronous = bSynchronous;
        return T;
    }

    /** A distinct colour per class, so a pixel coloured from the wrong class shows. */
    FColor LutColor(int32 ClassID)
    {
        return FColor(static_cast<uint8>(ClassID), static_cast<uint8>((ClassID * 37 + 11) & 0xFF), static_cast<uint8>(255 - ClassID), 255);
    }

    const FSensorOutputRecord* FindImage(const FRecordingSink& Sink, const TCHAR* Channel, int64 Frame)
    {
        return Sink.Records.FindByPredicate([Channel, Frame](const FSensorOutputRecord& R)
        {
            return R.HasFrame() && R.FrameNumber == Frame && R.Channel == Channel && R.GetKind() == ESensorRecordKind::LdrImage;
        });
    }
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLabelsQuietStartNumbersAgainTest,
    "RealisticSensors.Labels.Numbers.QuietSessionStartNumbersAgain", TestFlags)

bool FRSLabelsQuietStartNumbersAgainTest::RunTest(const FString& Parameters)
{
    // Session 2 captures once for its TrackedActors frame; under NullRHI the segmentation sensor's readbacks are refused.
    RealisticSensorsTests::ExpectNullRhiReadbackRefusals(*this, /*LostDataLines: session 2*/ 1);
    RealisticSensorsTests::FControllerFixture Fx;
    FQuietRig Rig(Fx, TEXT("NumbersAgain"));
    UStaticMeshComponent* A = Rig.Spawn(TEXT("QuietA"), 7);
    UStaticMeshComponent* B = Rig.Spawn(TEXT("QuietB"), 8);
    UStaticMeshComponent* C = Rig.Spawn(TEXT("QuietC"), 9);
    if (!Rig.WS || !A || !B || !C) { AddError(TEXT("rig setup failed")); return false; }
    USemanticSegmentationSensor* Seg = Rig.AddWorldSeg(TEXT("QuietSeg"));

    if (!TestTrue(TEXT("precondition: session 1 started"), Rig.StartWorld(TEXT("Quiet1"))) || !Seg->IsInitialized()) { return false; }
    TestTrue(TEXT("precondition: numbered in name order from 1"), Rig.Number(A) == 1 && Rig.Number(B) == 2 && Rig.Number(C) == 3);
    A->GetOwner()->Destroy();
    UStaticMeshComponent* AB = Rig.Spawn(TEXT("QuietAB"), 7);
    Rig.WS->DispatchPendingRescans();   // what every capture and tick start does first
    if (!TestEqual(TEXT("precondition: the spawn takes the next number, after the others"), static_cast<int32>(Rig.Number(AB)), 4)) { return false; }
    Rig.WS->StopRecording();

    RealisticSensorsTests::FTextCapture Again(NumberedAgainText);
    if (!TestTrue(TEXT("precondition: session 2 started"), Rig.StartWorld(TEXT("Quiet2")))) { return false; }
    TestEqual(TEXT("the start was quiet: one line says the world numbered again"), Again.Num(), 1);
    TestEqual(TEXT("the world numbers again from 1 in name order: the spawn (QuietAB) is 1"), static_cast<int32>(Rig.Number(AB)), 1);
    TestEqual(TEXT("...QuietB 2"), static_cast<int32>(Rig.Number(B)), 2);
    TestEqual(TEXT("...QuietC 3"), static_cast<int32>(Rig.Number(C)), 3);
    TestEqual(TEXT("actor ids from 1 in name order too: the spawn's is 1"), static_cast<int32>(ActorIdOf(Rig.WS, Seg, AB)), 1);
    TestEqual(TEXT("...QuietC's 3"), static_cast<int32>(ActorIdOf(Rig.WS, Seg, C)), 3);
    TestEqual(TEXT("the instance tables hold the three numbers"), Rig.WS->GetInstanceTables()->ClassOfInstance.Num(), 4);

    // The map the session opened with: what its first frame draws.
    TMap<FString, TArray<int64>> MapIds;
    TMap<FString, int64> MapActorIds;
    ReadMap(ReadJson(Seg->GetExportBasePath() / TEXT("instance_map.json")), MapIds, MapActorIds);
    TestTrue(TEXT("session 2's instance_map.json: QuietAB is instance 1, actor 1"),
        MapIds.FindRef(TEXT("QuietAB")) == TArray<int64>{ 1 } && MapActorIds.FindRef(TEXT("QuietAB")) == 1);
    TestTrue(TEXT("...QuietB instance 2, QuietC instance 3"),
        MapIds.FindRef(TEXT("QuietB")) == TArray<int64>{ 2 } && MapIds.FindRef(TEXT("QuietC")) == TArray<int64>{ 3 });
    TestFalse(TEXT("...and the destroyed QuietA is not in it"), MapIds.Contains(TEXT("QuietA")));

    // TrackedActors' per-component instance_id follows from the session's first frame.
    int64 Frame = -1;
    TArray<FSensorCaptureReport> Report;
    bool bFlushed = false;
    double FlushMs = 0.0;
    FString Error;
    if (!TestTrue(FString::Printf(TEXT("precondition: one capture (%s)"), *Error), Rig.WS->CaptureManual(Frame, Report, bFlushed, FlushMs, Error)))
    {
        return false;
    }
    const TMap<FString, TArray<int64>> Tracked = ReadTrackedIds(ReadJson(
        Rig.Root / TEXT("Quiet2") / TEXT("TrackedActors") / FString::Printf(TEXT("%06lld.json"), Frame)));
    TestTrue(FString::Printf(TEXT("TrackedActors frame %lld: QuietAB's component is instance 1"), Frame),
        Tracked.FindRef(TEXT("QuietAB")) == TArray<int64>{ 1 });
    TestTrue(TEXT("...QuietB's 2, QuietC's 3"),
        Tracked.FindRef(TEXT("QuietB")) == TArray<int64>{ 2 } && Tracked.FindRef(TEXT("QuietC")) == TArray<int64>{ 3 });
    Rig.WS->StopRecording();
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLabelsBesideALiveSessionKeepsTest,
    "RealisticSensors.Labels.Numbers.SessionStartBesideALiveSessionKeepsNumbers", TestFlags)

bool FRSLabelsBesideALiveSessionKeepsTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FRecordingSink> Fake(TEXT("rs_test_labels_quiet_beside"));
    FQuietRig Rig(Fx, TEXT("Beside"));
    UStaticMeshComponent* B = Rig.Spawn(TEXT("BesideB"), 7);
    UStaticMeshComponent* C = Rig.Spawn(TEXT("BesideC"), 8);
    if (!Rig.WS || !B || !C) { AddError(TEXT("rig setup failed")); return false; }
    USemanticSegmentationSensor* WorldSeg = Rig.AddWorldSeg(TEXT("BesideWorldSeg"));
    UTestQueuedSegSensor* GroupSeg = Rig.AddControllerSeg(TEXT("BesideGroupSeg"), Fake.Name);

    // A controller's session while the world's runs.
    if (!TestTrue(TEXT("precondition: the world's session started"), Rig.StartWorld(TEXT("Beside1"))) || !WorldSeg->IsInitialized())
    {
        return false;
    }
    UStaticMeshComponent* A = Rig.Spawn(TEXT("BesideA"), 9);
    Rig.WS->DispatchPendingRescans();
    if (!TestTrue(TEXT("precondition: BesideA numbered after the others (3), not in name order"),
        Rig.Number(A) == 3 && Rig.Number(B) == 1 && Rig.Number(C) == 2)) { return false; }
    {
        RealisticSensorsTests::FTextCapture Kept(KeptText);
        RealisticSensorsTests::FTextCapture Why(TEXT("another session runs in this world"));
        RealisticSensorsTests::FTextCapture InSession(TEXT("'BesideWorldSeg' writes its instance map in a running session"));
        RealisticSensorsTests::FTextCapture Outside(TEXT("writes its instance map outside a session"));
        Fx.Controller->StartCapturing();
        if (!TestTrue(TEXT("precondition: the controller's session started its sensor"), GroupSeg->IsInitialized())) { return false; }
        TestTrue(TEXT("the controller's start beside the world's keeps the numbers, and says why"), Kept.Num() == 1 && Why.Num() == 1);
        TestTrue(FString::Printf(TEXT("...naming the world's sensor as in a running session, not outside one (%d, %d)"),
            InSession.Num(), Outside.Num()), InSession.Num() == 1 && Outside.Num() == 0);
    }
    TestTrue(TEXT("...BesideA keeps 3, BesideB 1, BesideC 2"), Rig.Number(A) == 3 && Rig.Number(B) == 1 && Rig.Number(C) == 2);
    TestTrue(TEXT("...and the controller's sensor reads them"), GroupSeg->GetInstanceMap().Contains(3) && GroupSeg->GetInstanceMap().Num() == 3);
    Fx.Controller->StopCapturing();
    Rig.WS->StopRecording();

    // With nothing running, the controller's own start is quiet: it numbers again.
    Fx.Controller->StartCapturing();
    TestTrue(TEXT("a controller's quiet start numbers again in name order: BesideA 1, BesideB 2, BesideC 3"),
        Rig.Number(A) == 1 && Rig.Number(B) == 2 && Rig.Number(C) == 3);

    // The world's session while the controller's runs.
    UStaticMeshComponent* AA = Rig.Spawn(TEXT("BesideAA"), 9);
    Rig.WS->DispatchPendingRescans();
    if (!TestEqual(TEXT("precondition: BesideAA numbered after the others (4), not in name order"), static_cast<int32>(Rig.Number(AA)), 4)) { return false; }
    {
        RealisticSensorsTests::FTextCapture Kept(KeptText);
        RealisticSensorsTests::FTextCapture Why(TEXT("another session runs in this world"));
        if (!TestTrue(TEXT("precondition: the world's session started"), Rig.StartWorld(TEXT("Beside2")))) { return false; }
        TestTrue(TEXT("the world's start beside the controller's keeps the numbers, and says why"), Kept.Num() == 1 && Why.Num() == 1);
    }
    TestTrue(TEXT("...BesideAA keeps 4, BesideA 1"), Rig.Number(AA) == 4 && Rig.Number(A) == 1);
    TestTrue(TEXT("...the world's sensor opened its session with them"),
        WorldSeg->GetInstanceMap().Contains(4) && ActorIdOf(Rig.WS, WorldSeg, AA) != 0);
    TestTrue(TEXT("...and the controller's sensor still reads them"), GroupSeg->GetInstanceMap().Contains(4));
    Rig.WS->StopRecording();
    Fx.Controller->StopCapturing();
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLabelsFrameInFlightKeepsTest,
    "RealisticSensors.Labels.Numbers.SessionStartWithAFrameInFlightKeepsNumbers", TestFlags)

bool FRSLabelsFrameInFlightKeepsTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FRecordingSink> Fake(TEXT("rs_test_labels_quiet_flight"));
    FQuietRig Rig(Fx, TEXT("Flight"));
    UStaticMeshComponent* A = Rig.Spawn(TEXT("FlightA"), 7);
    UStaticMeshComponent* B = Rig.Spawn(TEXT("FlightB"), 8);
    if (!Rig.WS || !A || !B) { AddError(TEXT("rig setup failed")); return false; }
    UTestQueuedSegSensor* Seg = Rig.AddControllerSeg(TEXT("FlightSeg"), Fake.Name);

    Fx.Controller->StartCapturing();
    if (!TestTrue(TEXT("precondition: the controller's session started its sensor"), Seg->IsInitialized())) { return false; }
    TestTrue(TEXT("precondition: FlightA 1, FlightB 2"), Rig.Number(A) == 1 && Rig.Number(B) == 2);
    A->GetOwner()->Destroy();
    Fx.Controller->StopCapturing();

    // Captured between its sessions, driven directly: the frame waits in its readback queue.
    Seg->PerformCapture(OutsideTiming(0, /*bSynchronous*/ false));
    if (!TestTrue(TEXT("precondition: the sensor holds a frame captured and not yet delivered"), Seg->HoldsUndeliveredFrame())) { return false; }
    {
        RealisticSensorsTests::FTextCapture Kept(KeptText);
        RealisticSensorsTests::FTextCapture Why(TEXT("holds a frame captured and not yet delivered"));
        if (!TestTrue(TEXT("precondition: the world's session started"), Rig.StartWorld(TEXT("Flight1")))) { return false; }
        TestTrue(TEXT("a start with a reader's frame in flight keeps the numbers, and says why"), Kept.Num() == 1 && Why.Num() == 1);
    }
    TestEqual(TEXT("...FlightB keeps 2"), static_cast<int32>(Rig.Number(B)), 2);
    Rig.WS->StopRecording();

    // The frame lands and a synchronous capture delivers it and itself: nothing is in flight.
    Seg->Land(0);
    Seg->bSynchronousFlushLands = true;
    Seg->PerformCapture(OutsideTiming(1, /*bSynchronous*/ true));
    if (!TestFalse(TEXT("precondition: delivered, nothing in flight"), Seg->HoldsUndeliveredFrame())) { return false; }
    TestTrue(TEXT("precondition: both frames reached the sink"),
        FindImage(*Fake, TEXT("raw"), 0) != nullptr && FindImage(*Fake, TEXT("raw"), 1) != nullptr);
    {
        RealisticSensorsTests::FTextCapture Again(NumberedAgainText);
        if (!TestTrue(TEXT("precondition: the world's next session started"), Rig.StartWorld(TEXT("Flight2")))) { return false; }
        TestEqual(TEXT("with nothing in flight the next start is quiet"), Again.Num(), 1);
    }
    TestEqual(TEXT("...FlightB is 1"), static_cast<int32>(Rig.Number(B)), 1);
    TestTrue(TEXT("...and the sensor's records read it"), Seg->GetInstanceMap().Num() == 1 && Seg->GetInstanceMap().Contains(1));
    Rig.WS->StopRecording();
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLabelsManySessionsOneDrawTest,
    "RealisticSensors.Labels.Numbers.SpawnAndDestroyOverManySessionsStaysAtTheLiveCountAndOneDraw", TestFlags)

bool FRSLabelsManySessionsOneDrawTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    FQuietRig Rig(Fx, TEXT("ManySessions"));
    UStaticMeshComponent* Keep1 = Rig.Spawn(TEXT("Keep1"), 7);
    UStaticMeshComponent* Keep2 = Rig.Spawn(TEXT("Keep2"), 8);
    if (!Rig.WS || !Keep1 || !Keep2) { AddError(TEXT("rig setup failed")); return false; }
    USemanticSegmentationSensor* Seg = Rig.AddWorldSeg(TEXT("ManySeg"));

    constexpr int32 Sessions = 30;
    constexpr int32 SpawnsPerSession = 10;
    int32 HandedOut = 0;
    int32 Bad = 0;
    for (int32 s = 0; s < Sessions; ++s)
    {
        if (!Rig.StartWorld(FString::Printf(TEXT("Many%02d"), s)) || !Seg->IsInitialized())
        {
            AddError(FString::Printf(TEXT("session %d did not start its sensor"), s));
            return false;
        }
        // Sampled at the start, and printed as sampled: the session's spawns below change the map and the tables.
        const uint32 Keep1At = Rig.Number(Keep1), Keep2At = Rig.Number(Keep2);
        const int32 MapAt = Seg->GetInstanceMap().Num();
        const int32 TableAt = Rig.WS->GetInstanceTables()->ClassOfInstance.Num();
        const int32 DrawsAt = Rig.WS->InstanceDraws();
        const bool bAtLiveCount = Keep1At == 1 && Keep2At == 2 && MapAt == 2 && TableAt == 3 && DrawsAt == 1;
        TArray<UStaticMeshComponent*> Spawned;
        for (int32 j = 0; j < SpawnsPerSession; ++j)
        {
            Spawned.Add(Rig.Spawn(FString::Printf(TEXT("Churn%02d_%02d"), s, j), 9));
        }
        Rig.WS->DispatchPendingRescans();
        uint32 Highest = 0;
        for (const UStaticMeshComponent* M : Spawned)
        {
            Highest = FMath::Max(Highest, M ? Rig.Number(M) : 0u);
        }
        HandedOut += SpawnsPerSession;
        const bool bSpawnsNext = Highest == 2 + SpawnsPerSession;
        if ((!bAtLiveCount || !bSpawnsNext) && Bad++ == 0)
        {
            AddError(FString::Printf(TEXT("session %d: at its start, at the live count with one draw: %s (Keep1 %u, Keep2 %u, "
                "map %d, instance table %d, draws %d; want 1, 2, 2, 3, 1); its spawns' highest number %u, want %d"), s,
                bAtLiveCount ? TEXT("yes") : TEXT("NO"), Keep1At, Keep2At, MapAt, TableAt, DrawsAt, Highest,
                2 + SpawnsPerSession));
        }
        for (UStaticMeshComponent* M : Spawned)
        {
            if (M) { M->GetOwner()->Destroy(); }
        }
        Rig.WS->StopRecording();
    }
    TestEqual(TEXT("every session started at the live count with one draw, its spawns numbered after it"), Bad, 0);
    TestTrue(FString::Printf(TEXT("the loop handed out more than 255 numbers in all (%d)"), HandedOut + 2), HandedOut + 2 > 255);
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLabelsQuietStartDrawsOnceTest,
    "RealisticSensors.Labels.Numbers.QuietSessionStartPutsTheDrawsBackToOne", TestFlags)

bool FRSLabelsQuietStartDrawsOnceTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FRecordingSink> Fake(TEXT("rs_test_labels_quiet_draws"));
    FQuietRig Rig(Fx, TEXT("DrawsBack"));
    // The survivors sort LAST: numbered 256 and 257 before, 1 and 2 after, so a frame decoded with the old tables reads
    // the destroyed meshes' numbers (no class) where the new ones read the survivors' classes.
    TArray<AActor*> Spawned;
    for (int32 j = 0; j < 255; ++j)
    {
        UStaticMeshComponent* M = Rig.Spawn(FString::Printf(TEXT("DrawsMany%03d"), j), 9);
        if (M) { Spawned.Add(M->GetOwner()); }
    }
    UStaticMeshComponent* A = Rig.Spawn(TEXT("ZzDrawsA"), 7);
    UStaticMeshComponent* B = Rig.Spawn(TEXT("ZzDrawsB"), 8);
    if (!Rig.WS || !A || !B || Spawned.Num() != 255) { AddError(TEXT("rig setup failed")); return false; }
    UTestQueuedSegSensor* Seg = Rig.AddControllerSeg(TEXT("DrawsSeg"), Fake.Name);

    Fx.Controller->StartCapturing();
    if (!TestTrue(TEXT("precondition: the controller's session started its sensor"), Seg->IsInitialized())) { return false; }
    if (!TestTrue(FString::Printf(TEXT("precondition: the survivors are 256 and 257 (%u, %u) and the world draws twice (%d)"),
            Rig.Number(A), Rig.Number(B), Rig.WS->InstanceDraws()),
        Rig.Number(A) == 256 && Rig.Number(B) == 257 && Rig.WS->InstanceDraws() == 2))
    {
        return false;
    }
    Fx.Controller->CaptureNow();
    TestEqual(TEXT("precondition: a capture in this session enqueues its second draw"), Seg->FakeInstanceQueue.Entries.Num(), 1);
    TArray<int64> Before;
    Seg->CapturedTimings.GetKeys(Before);
    for (const int64 F : Before) { Seg->Land(F); Seg->LandInstance(F); }
    for (AActor* Actor : Spawned) { Actor->Destroy(); }
    Fx.Controller->StopCapturing();   // the drain exports its frame
    TestEqual(TEXT("precondition: still two draws while the reader lives between sessions"), Rig.WS->InstanceDraws(), 2);

    Fx.Controller->StartCapturing();
    TestEqual(TEXT("a quiet start draws once again: two numbers live"), Rig.WS->InstanceDraws(), 1);
    TestTrue(FString::Printf(TEXT("...ZzDrawsA 1, ZzDrawsB 2 (%u, %u)"), Rig.Number(A), Rig.Number(B)),
        Rig.Number(A) == 1 && Rig.Number(B) == 2);
    Fake->Records.Reset();   // session 1's frame has the same number as the new session's first
    Seg->SetClassColors(LutColor);
    Seg->StencilPattern = { 1, 2, 0, 1, 2, 0, 2, 1 };
    Seg->FakeInstanceQueue.Entries.Reset();
    Seg->CapturedTimings.Reset();
    Fx.Controller->CaptureNow();
    TArray<int64> After;
    Seg->CapturedTimings.GetKeys(After);
    if (!TestEqual(TEXT("precondition: one capture in the new session"), After.Num(), 1)) { return false; }
    TestEqual(TEXT("its capture enqueues no second draw"), Seg->FakeInstanceQueue.Entries.Num(), 0);
    Seg->Land(After[0]);
    Fx.Controller->StopCapturing();   // the drain exports it

    // The frame decodes from the class render alone: each pixel's low byte is its number, its class the world's.
    const FSensorOutputRecord* Raw = FindImage(*Fake, TEXT("raw"), After[0]);
    const FSensorOutputRecord* Inst = FindImage(*Fake, TEXT("raw_instance"), After[0]);
    if (!TestTrue(TEXT("the new session's frame has its class and instance pictures"), Raw && Inst
        && Raw->Payload->GetLdr().Num() == 16 && Inst->Payload->GetLdr().Num() == 16))
    {
        return false;
    }
    const uint8 ClassOf[3] = { 0, 7, 8 };
    int32 Wrong = 0;
    for (int32 i = 0; i < 16; ++i)
    {
        const uint8 Number = Seg->StencilAt(i);
        const uint8 Class = ClassOf[Number];
        const FColor WantInst = Class ? FColor(Class, 0, Number, 255) : FColor(0, 0, 0, 255);
        Wrong += Raw->Payload->GetLdr()[i] != FColor(Class, Class, Class, 255) || Inst->Payload->GetLdr()[i] != WantInst ? 1 : 0;
    }
    TestEqual(TEXT("...every pixel decodes to its number's class and number"), Wrong, 0);

    // Unless the world's setting starts with two: a quiet start reads it again.
    Rig.WS->bStartInstancesInTwoDraws = true;
    Fx.Controller->StartCapturing();
    TestEqual(TEXT("with bStartInstancesInTwoDraws set, a quiet start over two numbers draws twice"), Rig.WS->InstanceDraws(), 2);
    Seg->FakeInstanceQueue.Entries.Reset();
    Seg->CapturedTimings.Reset();
    Fx.Controller->CaptureNow();
    TestEqual(TEXT("...and its capture enqueues the second draw"), Seg->FakeInstanceQueue.Entries.Num(), 1);
    TArray<int64> Third;
    Seg->CapturedTimings.GetKeys(Third);
    for (const int64 F : Third) { Seg->Land(F); Seg->LandInstance(F); }
    Fx.Controller->StopCapturing();
    Rig.WS->bStartInstancesInTwoDraws = false;
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLabelsQuietStartSameTickSpawnTest,
    "RealisticSensors.Labels.Numbers.QuietSessionStartNumbersASpawnOfTheSameTickInNameOrder", TestFlags)

bool FRSLabelsQuietStartSameTickSpawnTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    FQuietRig Rig(Fx, TEXT("SameTick"));
    UStaticMeshComponent* B = Rig.Spawn(TEXT("TickB"), 7);
    UStaticMeshComponent* C = Rig.Spawn(TEXT("TickC"), 8);
    if (!Rig.WS || !B || !C) { AddError(TEXT("rig setup failed")); return false; }
    USemanticSegmentationSensor* Seg = Rig.AddWorldSeg(TEXT("TickSeg"));
    if (!TestTrue(TEXT("precondition: session 1 started"), Rig.StartWorld(TEXT("Tick1"))) || !Seg->IsInitialized()) { return false; }
    Rig.WS->StopRecording();

    // Spawned and the session started in one go: no tick, no capture, no dispatch between.
    UStaticMeshComponent* A = Rig.Spawn(TEXT("TickA"), 9);
    if (!A || !TestEqual(TEXT("precondition: the spawn is not labelled before a dispatch"), static_cast<int32>(Rig.Number(A)), 0))
    {
        return false;
    }
    if (!TestTrue(TEXT("precondition: session 2 started"), Rig.StartWorld(TEXT("Tick2")))) { return false; }
    TestTrue(FString::Printf(TEXT("the start numbers the spawn in name order: TickA 1, TickB 2, TickC 3 (got %u, %u, %u)"),
        Rig.Number(A), Rig.Number(B), Rig.Number(C)), Rig.Number(A) == 1 && Rig.Number(B) == 2 && Rig.Number(C) == 3);
    TestTrue(TEXT("...and the session's map holds it as 1"), Seg->GetInstanceMap().Contains(1)
        && Seg->GetInstanceMap()[1].ActorID == static_cast<uint32>(ActorIdOf(Rig.WS, Seg, A)) && ActorIdOf(Rig.WS, Seg, A) == 1);
    Rig.WS->StopRecording();
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLabelsHandDrivenReaderKeepsTest,
    "RealisticSensors.Labels.Numbers.SessionStartBesideAHandDrivenReaderKeepsNumbers", TestFlags)

bool FRSLabelsHandDrivenReaderKeepsTest::RunTest(const FString& Parameters)
{
    // The keep line is a Warning when a sensor started outside any recording keeps the numbers, once per start, and
    // names the sensor and its control mode (RS ADR-0052).
    AddExpectedMessagePlain(TEXT("A sensor started outside any recording ('HandSeg', control mode Manual) keeps the "
        "numbers for every recording in this world"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    RealisticSensorsTests::FControllerFixture Fx;
    FQuietRig Rig(Fx, TEXT("HandDriven"));
    UStaticMeshComponent* B = Rig.Spawn(TEXT("HandB"), 7);
    UStaticMeshComponent* C = Rig.Spawn(TEXT("HandC"), 8);
    if (!Rig.WS || !B || !C) { AddError(TEXT("rig setup failed")); return false; }
    USemanticSegmentationSensor* WorldSeg = Rig.AddWorldSeg(TEXT("HandWorldSeg"));

    // A Manual sensor, started by its caller: its records stay open (its own folder) until it is shut down.
    USemanticSegmentationSensor* Hand = NewObject<USemanticSegmentationSensor>(Fx.HostActor, FName(TEXT("HandSeg")));
    Hand->GetCommonSettings().ControlMode = ESensorControlMode::Manual;
    Hand->GetCommonSettings().OutputPath = Rig.Root / TEXT("Hand");
    Hand->Config.bEnableInstanceOutput = true;
    Hand->ImageWidth = 32;
    Hand->ImageHeight = 32;
    Fx.HostActor->AddInstanceComponent(Hand);
    Hand->RegisterComponent();
    static_cast<ISensorInterface*>(Hand)->InitializeSensor();
    if (!TestTrue(TEXT("precondition: the hand-driven sensor started, its records open"), Hand->AreInstanceRecordsOpen())) { return false; }
    UStaticMeshComponent* A = Rig.Spawn(TEXT("HandA"), 9);
    Rig.WS->DispatchPendingRescans();
    if (!TestEqual(TEXT("precondition: HandA numbered after the others"), static_cast<int32>(Rig.Number(A)), 3)) { return false; }

    {
        RealisticSensorsTests::FTextCapture Kept(KeptText);
        RealisticSensorsTests::FTextCapture Why(TEXT("writes its instance map outside a session (until that sensor shuts down)"));
        if (!TestTrue(TEXT("precondition: the world's session started"), Rig.StartWorld(TEXT("Hand1"))) || !WorldSeg->IsInitialized())
        {
            return false;
        }
        TestTrue(FString::Printf(TEXT("a start beside a hand-driven reader keeps the numbers, and the line names the reason "
            "(%d, %d)"), Kept.Num(), Why.Num()), Kept.Num() == 1 && Why.Num() == 1);
    }
    TestEqual(TEXT("...HandA keeps 3"), static_cast<int32>(Rig.Number(A)), 3);
    Rig.WS->StopRecording();

    static_cast<ISensorInterface*>(Hand)->ShutdownSensor();
    {
        RealisticSensorsTests::FTextCapture Again(NumberedAgainText);
        if (!TestTrue(TEXT("precondition: the next session started"), Rig.StartWorld(TEXT("Hand2")))) { return false; }
        TestEqual(TEXT("with the hand-driven sensor shut down, the next start is quiet"), Again.Num(), 1);
    }
    TestTrue(FString::Printf(TEXT("...HandA 1, HandB 2, HandC 3 (got %u, %u, %u)"), Rig.Number(A), Rig.Number(B), Rig.Number(C)),
        Rig.Number(A) == 1 && Rig.Number(B) == 2 && Rig.Number(C) == 3);
    Rig.WS->StopRecording();
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLabelsStartedBeforeOwnersSessionTest,
    "RealisticSensors.Labels.Numbers.ReaderStartedBeforeItsOwnersSessionKeepsNumbersOnce", TestFlags)

bool FRSLabelsStartedBeforeOwnersSessionTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    FQuietRig Rig(Fx, TEXT("Early"));
    UStaticMeshComponent* B = Rig.Spawn(TEXT("EarlyB"), 7);
    UStaticMeshComponent* C = Rig.Spawn(TEXT("EarlyC"), 8);
    if (!Rig.WS || !B || !C) { AddError(TEXT("rig setup failed")); return false; }

    // A World sensor started by hand before its owner's first recording: its records are open, and the world's
    // recording takes it in.
    USemanticSegmentationSensor* Early = Rig.AddWorldSeg(TEXT("EarlySeg"));
    Early->GetCommonSettings().OutputPath = Rig.Root / TEXT("EarlyByHand");
    static_cast<ISensorInterface*>(Early)->InitializeSensor();
    if (!TestTrue(TEXT("precondition: started by hand, its records open"), Early->AreInstanceRecordsOpen())) { return false; }
    UStaticMeshComponent* A = Rig.Spawn(TEXT("EarlyA"), 9);
    Rig.WS->DispatchPendingRescans();
    if (!TestEqual(TEXT("precondition: EarlyA numbered after the others"), static_cast<int32>(Rig.Number(A)), 3)) { return false; }

    {
        RealisticSensorsTests::FTextCapture Kept(KeptText);
        RealisticSensorsTests::FTextCapture Warned(TEXT("keeps the numbers for every recording in this world"));
        RealisticSensorsTests::FTextCapture Why(TEXT("'EarlySeg' was started before this session, which takes it in"));
        if (!TestTrue(TEXT("precondition: the world's first session started"), Rig.StartWorld(TEXT("Early1")))) { return false; }
        TestEqual(TEXT("the first start keeps the numbers (the sensor's records are open)"), Kept.Num(), 1);
        TestEqual(TEXT("...on a Log line, not the Warning for a sensor no session takes in"), Warned.Num(), 0);
        TestEqual(TEXT("...naming the sensor as taken in by this session"), Why.Num(), 1);
    }
    TestEqual(TEXT("...EarlyA keeps 3"), static_cast<int32>(Rig.Number(A)), 3);
    Rig.WS->StopRecording();
    TestFalse(TEXT("its records closed with the recording, with no shutdown"), Early->AreInstanceRecordsOpen());

    {
        RealisticSensorsTests::FTextCapture Again(NumberedAgainText);
        if (!TestTrue(TEXT("precondition: the next session started"), Rig.StartWorld(TEXT("Early2")))) { return false; }
        TestEqual(TEXT("the next start numbers again, the sensor still started"), Again.Num(), 1);
    }
    TestTrue(FString::Printf(TEXT("...EarlyA 1, EarlyB 2, EarlyC 3 (got %u, %u, %u)"), Rig.Number(A), Rig.Number(B), Rig.Number(C)),
        Rig.Number(A) == 1 && Rig.Number(B) == 2 && Rig.Number(C) == 3);
    Rig.WS->StopRecording();
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLabelsOutsideReaderWritesMapTest,
    "RealisticSensors.Labels.Numbers.ReaderOutsideAQuietStartWritesItsMapAtItsNextCapture", TestFlags)

bool FRSLabelsOutsideReaderWritesMapTest::RunTest(const FString& Parameters)
{
    AddExpectedMessagePlain(TEXT("this capture writes instance_map.json again with the new numbers"), ELogVerbosity::Warning,
        EAutomationExpectedMessageFlags::Contains, 1);
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FRecordingSink> Fake(TEXT("rs_test_labels_quiet_outside"));
    FQuietRig Rig(Fx, TEXT("Outside"));
    UStaticMeshComponent* Zed = Rig.Spawn(TEXT("Zed"), 7);
    if (!Rig.WS || !Zed) { AddError(TEXT("rig setup failed")); return false; }
    UTestQueuedSegSensor* Seg = Rig.AddControllerSeg(TEXT("OutsideSeg"), Fake.Name);
    Fx.Controller->StartCapturing();
    if (!TestTrue(TEXT("precondition: the controller's session started its sensor, Zed 1"), Seg->IsInitialized()
        && Rig.Number(Zed) == 1)) { return false; }
    Fx.Controller->StopCapturing();
    UStaticMeshComponent* Aaa = Rig.Spawn(TEXT("Aaa"), 8);
    Rig.WS->DispatchPendingRescans();

    // The world's quiet start; the controller's sensor is not in it.
    if (!TestTrue(TEXT("precondition: the world's session started"), Rig.StartWorld(TEXT("Outside1")))) { return false; }
    if (!TestTrue(FString::Printf(TEXT("precondition: numbered again, Aaa 1, Zed 2 (got %u, %u)"), Rig.Number(Aaa), Rig.Number(Zed)),
        Rig.Number(Aaa) == 1 && Rig.Number(Zed) == 2)) { return false; }

    // Captured by hand outside its sessions: the map that matches its pictures is written first.
    Fake->Records.Reset();
    Seg->bSynchronousFlushLands = true;
    Seg->PerformCapture(OutsideTiming(0, /*bSynchronous*/ true));
    const FSensorOutputRecord* Map = Fake->Records.FindByPredicate([](const FSensorOutputRecord& R)
    {
        return !R.HasFrame() && R.FileStem == TEXT("instance_map");
    });
    TSharedPtr<FJsonObject> Root;
    if (!TestTrue(TEXT("its next capture writes instance_map.json"), Map
        && FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Map->Payload->GetText()), Root) && Root.IsValid()))
    {
        Rig.WS->StopRecording();
        return false;
    }
    TMap<FString, TArray<int64>> Ids;
    TMap<FString, int64> ActorIds;
    ReadMap(Root, Ids, ActorIds);
    TestTrue(TEXT("...with the new numbers: Aaa 1, Zed 2"),
        Ids.FindRef(TEXT("Aaa")) == TArray<int64>{ 1 } && Ids.FindRef(TEXT("Zed")) == TArray<int64>{ 2 });
    const int32 MapsBefore = Fake->Records.FilterByPredicate([](const FSensorOutputRecord& R)
    {
        return !R.HasFrame() && R.FileStem == TEXT("instance_map");
    }).Num();
    Seg->PerformCapture(OutsideTiming(1, /*bSynchronous*/ true));
    TestEqual(TEXT("a second capture writes no map again (and says nothing: one Warning in all)"),
        Fake->Records.FilterByPredicate([](const FSensorOutputRecord& R) { return !R.HasFrame() && R.FileStem == TEXT("instance_map"); }).Num(),
        MapsBefore);
    Rig.WS->StopRecording();
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLabelsSweptAtOnceInRecordingTest,
    "RealisticSensors.Labels.Numbers.NumberingStoppedInsideARecordingSweepsAtOnce", TestFlags)

bool FRSLabelsSweptAtOnceInRecordingTest::RunTest(const FString& Parameters)
{
    // RS ADR-0052 decision 14's sweep is made when the last instance reader leaves, inside the world recorder's
    // recording too (TrackedActors lists the parts that went): no stale registration is left for a numbering that
    // begins again in the same recording to collide with.
    RealisticSensorsTests::FControllerFixture Fx;
    FQuietRig Rig(Fx, TEXT("StaleSwept"));
    UStaticMeshComponent* A = Rig.Spawn(TEXT("SweptA"), 7);
    UStaticMeshComponent* B = Rig.Spawn(TEXT("SweptB"), 8);
    if (!Rig.WS || !A || !B) { AddError(TEXT("rig setup failed")); return false; }
    A->GetOwner()->Tags.Add(FName(TEXT("RS_Track")));   // both tracked whoever numbers them
    B->GetOwner()->Tags.Add(FName(TEXT("RS_Track")));
    USemanticSegmentationSensor* First = AddHandSeg(Rig, TEXT("SweptFirst"));
    USemanticSegmentationSensor* Second = AddHandSeg(Rig, TEXT("SweptSecond"));
    ON_SCOPE_EXIT
    {
        for (USemanticSegmentationSensor* S : { First, Second })
        {
            if (S->IsInitialized()) { static_cast<ISensorInterface*>(S)->ShutdownSensor(); }
        }
    };
    const auto TrackedIdsOf = [&Rig](const UStaticMeshComponent* Mesh)
    {
        TArray<int64> Ids;
        if (const FTrackedComponentSet* Set = Rig.WS->TrackedComponents.Find(Mesh->GetOwner()))
        {
            for (const FTrackedComponent& C : Set->Components) { Ids.Add(static_cast<int64>(C.InstanceID)); }
        }
        return Ids;
    };

    if (!TestTrue(TEXT("precondition: recording 1 started"), Rig.StartWorld(TEXT("Swept1")))) { return false; }
    static_cast<ISensorInterface*>(First)->InitializeSensor();
    if (!TestTrue(TEXT("precondition: numbered in name order, SweptA 1 and SweptB 2"), Rig.Number(A) == 1 && Rig.Number(B) == 2))
    {
        return false;
    }
    int64 Frame = -1;
    TMap<FString, TArray<int64>> Tracked = CaptureTrackedIds(Rig, TEXT("Swept1"), Frame);
    TestTrue(TEXT("precondition: recording 1's first frame writes SweptA under 1"), Tracked.FindRef(TEXT("SweptA")) == TArray<int64>{ 1 });
    static_cast<ISensorInterface*>(First)->ShutdownSensor();
    TestTrue(FString::Printf(TEXT("the last reader left during the recording: SweptA's registration went at once (it lists %d)"),
            TrackedIdsOf(A).Num()),
        TrackedIdsOf(A).IsEmpty());
    TestTrue(TEXT("...and SweptB's"), TrackedIdsOf(B).IsEmpty());
    A->GetOwner()->Tags.Remove(FName(TEXT("RS_Seg=7")));
    Rig.WS->NotifyActorMutated(A->GetOwner());   // what set_actor_tags does
    static_cast<ISensorInterface*>(Second)->InitializeSensor();
    if (!TestTrue(TEXT("precondition: a new reader numbers again: SweptB takes 1, SweptA has none"), Rig.Number(B) == 1 && Rig.Number(A) == 0))
    {
        return false;
    }
    TestTrue(TEXT("the untagged SweptA holds no registration while SweptB holds 1"),
        TrackedIdsOf(A).IsEmpty() && TrackedIdsOf(B) == TArray<int64>{ 1 });
    Tracked = CaptureTrackedIds(Rig, TEXT("Swept1"), Frame);
    TestTrue(FString::Printf(TEXT("recording 1's frame %lld writes SweptB under 1"), Frame), Tracked.FindRef(TEXT("SweptB")) == TArray<int64>{ 1 });
    TestTrue(TEXT("...and no instance id under two actors"), IdsUnderTwoActors(Tracked).IsEmpty());
    Rig.WS->StopRecording();
    TestTrue(TEXT("recording 1 ended: SweptA holds no registration"), TrackedIdsOf(A).IsEmpty());
    TestTrue(TEXT("...SweptB's stays under its number, 1"), TrackedIdsOf(B) == TArray<int64>{ 1 });

    if (!TestTrue(TEXT("precondition: recording 2 started"), Rig.StartWorld(TEXT("Swept2")))) { return false; }
    Tracked = CaptureTrackedIds(Rig, TEXT("Swept2"), Frame);
    if (!TestTrue(TEXT("precondition: recording 2 captured"), Frame >= 0)) { return false; }
    TestTrue(FString::Printf(TEXT("TrackedActors frame %lld lists no component for SweptA"), Frame), Tracked.FindRef(TEXT("SweptA")).IsEmpty());
    TestTrue(TEXT("...and SweptB's under 1"), Tracked.FindRef(TEXT("SweptB")) == TArray<int64>{ 1 });
    TestTrue(TEXT("...and no instance id under two actors"), IdsUnderTwoActors(Tracked).IsEmpty());
    Rig.WS->StopRecording();
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSLabelsSweepWhateverSessionTest,
    "RealisticSensors.Labels.Numbers.LastReaderLeavingSweepsAtOnceWhateverSessionRuns", TestFlags)

bool FRSLabelsSweepWhateverSessionTest::RunTest(const FString& Parameters)
{
    // RS ADR-0052 decision 14's sweep is made when the last instance reader leaves, whatever session runs: a
    // controller's, the world recorder's (whose TrackedActors lists what went), or both.
    RealisticSensorsTests::FControllerFixture Fx;
    FQuietRig Rig(Fx, TEXT("SweepCtrl"));
    UStaticMeshComponent* A = Rig.Spawn(TEXT("CtrlA"), 7);
    if (!Rig.WS || !A) { AddError(TEXT("rig setup failed")); return false; }
    A->GetOwner()->Tags.Add(FName(TEXT("RS_Track")));
    USemanticSegmentationSensor* First = AddHandSeg(Rig, TEXT("CtrlFirst"));
    USemanticSegmentationSensor* Second = AddHandSeg(Rig, TEXT("CtrlSecond"));
    ON_SCOPE_EXIT
    {
        for (USemanticSegmentationSensor* S : { First, Second })
        {
            if (S->IsInitialized()) { static_cast<ISensorInterface*>(S)->ShutdownSensor(); }
        }
    };

    const auto TrackedIdOfA = [&Rig, A]() -> int64
    {
        const FTrackedComponentSet* Set = Rig.WS->TrackedComponents.Find(A->GetOwner());
        const FTrackedComponent* Found = Set ? Set->Components.FindByPredicate(
            [A](const FTrackedComponent& C) { return C.Component.Get() == A; }) : nullptr;
        return Found ? static_cast<int64>(Found->InstanceID) : -1;
    };

    // A controller's session spans the last reader's leave and a world recording's start.
    static_cast<ISensorInterface*>(First)->InitializeSensor();
    if (!TestEqual(TEXT("precondition: CtrlA numbered 1"), static_cast<int32>(Rig.Number(A)), 1)) { return false; }
    Fx.Controller->StartCapturing();
    if (!TestTrue(TEXT("precondition: the controller's session runs"), Fx.Controller->IsCapturing())) { return false; }
    static_cast<ISensorInterface*>(First)->ShutdownSensor();
    if (!TestTrue(TEXT("precondition: recording 1 started inside the controller's session"), Rig.StartWorld(TEXT("Ctrl1")))) { return false; }
    int64 Frame = -1;
    const TMap<FString, TArray<int64>> Tracked = CaptureTrackedIds(Rig, TEXT("Ctrl1"), Frame);
    if (!TestTrue(TEXT("precondition: recording 1 captured"), Frame >= 0)) { return false; }
    TestTrue(FString::Printf(TEXT("TrackedActors frame %lld lists no component for CtrlA (it lists %d)"), Frame,
            Tracked.FindRef(TEXT("CtrlA")).Num()),
        Tracked.FindRef(TEXT("CtrlA")).IsEmpty());
    Rig.WS->StopRecording();
    Fx.Controller->StopCapturing();

    // Inside a world recording with a controller's session in it, the leave sweeps at once.
    if (!TestTrue(TEXT("precondition: recording 2 started"), Rig.StartWorld(TEXT("Ctrl2")))) { return false; }
    static_cast<ISensorInterface*>(Second)->InitializeSensor();
    const int64 Number = static_cast<int64>(Rig.Number(A));
    if (!TestTrue(TEXT("precondition: CtrlA tracked under its number"), Number > 0 && TrackedIdOfA() == Number)) { return false; }
    Fx.Controller->StartCapturing();
    static_cast<ISensorInterface*>(Second)->ShutdownSensor();
    TestEqual(TEXT("the last reader left inside recording 2 and the controller's session: CtrlA's registration went at once"),
        TrackedIdOfA(), static_cast<int64>(-1));
    Fx.Controller->StopCapturing();
    Rig.WS->StopRecording();
    TestEqual(TEXT("...and it does not come back when both sessions end"), TrackedIdOfA(), static_cast<int64>(-1));
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
