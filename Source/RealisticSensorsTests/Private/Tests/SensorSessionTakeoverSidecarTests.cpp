// Tests for per-session sidecar files across recording sessions — takeover, plain stop,
// and a restart into the same folder.
//
// PURPOSE
// start_recording(force=true) over a running session stops it and starts the next one
// WITHOUT re-initializing the sensors (StartRecording only initializes sensors that are
// not yet initialized). Per-session files are therefore owned by the session hooks
// (ISensorInterface::OnRecordingSessionEnded / OnRecordingSessionStarted), not by init.
// Observed before the hooks: a golden run on S12_Radiometry took over the map's BP
// auto-record session and its seg sensor's instance_map.json stayed in the auto-record
// folder; the Golden session had none, and the auto-record session's map was never
// finalized (every period left open).
//
// These drive the REAL takeover path (the start_recording RPC) on the lifecycle fixture's
// transient world, with the tick wiring the FixedTimestep tests use.
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi \
//     -ExecCmds="Automation RunTests RealisticSensors.WorldSubsystem.Takeover; Quit"

#include "Misc/AutomationTest.h"
#include "../TestWorldHelpers.h"
#include "Api/SensorApiSubsystem.h"
#include "CameraSensors/Segmentation/SemanticSegmentationSensor.h"
#include "Components/StaticMeshComponent.h"
#include "Control/SensorWorldSubsystem.h"
#include "Core/SensorExportUtils.h"
#include "Core/SensorInterfaceUtils.h"
#include "Dom/JsonObject.h"
#include "Engine/StaticMeshActor.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformFileManager.h"
#include "InertialSensors/IMUSensor.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "../TestNullRhiReadback.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    constexpr float Step = 0.125f;
    const TCHAR* OutputRoot = TEXT("RealisticSensorsTests");
    constexpr int64 Open = -1;   // "end_frame is null"

    // Deterministic session names, so a stale folder from an earlier run is deleted
    // up front instead of being read as this run's output.
    void DeleteSessionDir(const TCHAR* SessionName)
    {
        const FString Dir = FPaths::Combine(FSensorInterfaceUtils::ResolveOutputPath(OutputRoot), SessionName);
        IFileManager::Get().DeleteDirectory(*Dir, /*RequireExists*/ false, /*Tree*/ true);
    }

    TSharedPtr<FJsonObject> StartViaRpc(USensorApiSubsystem* Api, const TCHAR* SessionName, bool bForce,
                                        int32& OutCode, FString& OutMsg,
                                        const TCHAR* Mode = TEXT("FixedTimestep"), bool bFresh = false)
    {
        TSharedPtr<FJsonObject> P = MakeShared<FJsonObject>();
        P->SetStringField(TEXT("session_name"), SessionName);
        P->SetStringField(TEXT("mode"), Mode);
        P->SetNumberField(TEXT("timestep_seconds"), Step);
        P->SetStringField(TEXT("output_path"), OutputRoot);
        P->SetBoolField(TEXT("force"), bForce);
        if (bFresh) { P->SetBoolField(TEXT("fresh"), true); }
        OutCode = 0;
        OutMsg.Reset();
        return Api->InvokeMethod(TEXT("start_recording"), P, OutCode, OutMsg);
    }

    // Every read first drains the async export queue, so a file is read as the code last
    // asked for it to be written, whichever write path it took.
    TSharedPtr<FJsonObject> ReadJsonFile(const FString& Path)
    {
        FSensorExportUtils::FlushPendingExports(5.0f);
        FString Text;
        if (!FFileHelper::LoadFileToString(Text, *Path))
        {
            return nullptr;
        }
        TSharedPtr<FJsonObject> Root;
        const TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(Text);
        return FJsonSerializer::Deserialize(Reader, Root) ? Root : nullptr;
    }

    FString ReadText(const FString& Path)
    {
        FSensorExportUtils::FlushPendingExports(5.0f);
        FString Text;
        FFileHelper::LoadFileToString(Text, *Path);
        return Text;
    }

    // A labeled subject, the way a level authors one: RS_Seg with a numeric class (no
    // palette dependency) and an RS_Name so its exported name is stable. ActorName (optional)
    // names the actor itself: the world numbers instances in actor name order.
    AStaticMeshActor* SpawnSegSubject(UWorld* World, const TCHAR* Name, bool bMovable, const TCHAR* ActorName = nullptr)
    {
        FActorSpawnParameters Params;
        if (ActorName) { Params.Name = FName(ActorName); }
        AStaticMeshActor* Actor = World->SpawnActor<AStaticMeshActor>(AStaticMeshActor::StaticClass(), FTransform::Identity, Params);
        if (!Actor) { return nullptr; }
        if (bMovable)
        {
            Actor->GetStaticMeshComponent()->SetMobility(EComponentMobility::Movable);
        }
        Actor->Tags.Add(FName(TEXT("RS_Seg=7")));
        Actor->Tags.Add(FName(*FString::Printf(TEXT("RS_Name=%s"), Name)));
        return Actor;
    }

    USemanticSegmentationSensor* AddSegSensor(RealisticSensorsTests::FControllerFixture& Fx)
    {
        USemanticSegmentationSensor* Seg = NewObject<USemanticSegmentationSensor>(Fx.HostActor);
        Seg->GetCommonSettings().ControlMode = ESensorControlMode::World;
        Seg->Config.bEnableInstanceOutput = true;
        Seg->ImageWidth = 64;
        Seg->ImageHeight = 64;
        Fx.HostActor->AddInstanceComponent(Seg);
        Seg->RegisterComponent();
        FSensorInterfaceUtils::RegisterSensorWithControllers(Seg);   // what its BeginPlay does: the world's sensor list (late-spawn rescans) AND the recorder
        return Seg;
    }

    const TSharedPtr<FJsonObject>* FindActor(const TSharedPtr<FJsonObject>& Map, const FString& Name)
    {
        const TArray<TSharedPtr<FJsonValue>>* Actors = nullptr;
        if (!Map.IsValid() || !Map->TryGetArrayField(TEXT("actors"), Actors)) { return nullptr; }
        for (const TSharedPtr<FJsonValue>& V : *Actors)
        {
            const TSharedPtr<FJsonObject>* Obj = nullptr;
            FString ActorName;
            if (V->TryGetObject(Obj) && (*Obj)->TryGetStringField(TEXT("actor_name"), ActorName)
                && ActorName == Name)
            {
                return Obj;
            }
        }
        return nullptr;
    }

    int64 Num(const TSharedPtr<FJsonObject>& Obj, const TCHAR* Field)
    {
        double V = -999.0;
        return (Obj.IsValid() && Obj->TryGetNumberField(Field, V)) ? static_cast<int64>(V) : -999;
    }

    TArray<int64> InstanceIdsOf(const TSharedPtr<FJsonObject>& Actor)
    {
        TArray<int64> Out;
        const TArray<TSharedPtr<FJsonValue>>* Ids = nullptr;
        if (Actor.IsValid() && Actor->TryGetArrayField(TEXT("instance_ids"), Ids))
        {
            for (const TSharedPtr<FJsonValue>& V : *Ids) { Out.Add(static_cast<int64>(V->AsNumber())); }
        }
        Out.Sort();
        return Out;
    }

    TArray<FString> ReadLines(const FString& Path)
    {
        FSensorExportUtils::FlushPendingExports(5.0f);
        TArray<FString> Lines;
        FFileHelper::LoadFileToStringArray(Lines, *Path);
        return Lines;
    }

    const TCHAR* ImuHeader = TEXT("capture_start_ns,capture_end_ns,accel_x,accel_y,accel_z,gyro_x,gyro_y,gyro_z,hold");
}

// Shared assertions on one actor's record. Macros-free: a small checker bound to the test.
struct FMapChecker
{
    FAutomationTestBase& T;
    FString Label;

    /** A missing or unreadable map is a FAILURE of every check, never a crash or a pass. */
    bool Present(const TSharedPtr<FJsonObject>& Map) const
    {
        if (!Map.IsValid())
        {
            T.AddError(FString::Printf(TEXT("[%s] the map is missing or unreadable"), *Label));
            return false;
        }
        return true;
    }

    const TSharedPtr<FJsonObject>* Actor(const TSharedPtr<FJsonObject>& Map, const TCHAR* Name) const
    {
        if (!Present(Map)) { return nullptr; }
        const TSharedPtr<FJsonObject>* A = FindActor(Map, Name);
        if (!A) { T.AddError(FString::Printf(TEXT("[%s] map lacks %s"), *Label, Name)); }
        return A;
    }

    /** The actor's LAST period is [Start, End) with Reason ("" = null), and it has NumPeriods. */
    void Period(const TSharedPtr<FJsonObject>& Map, const TCHAR* Name,
                int64 Start, int64 End, const TCHAR* Reason, int32 NumPeriods = 1) const
    {
        const TSharedPtr<FJsonObject>* A = Actor(Map, Name);
        if (!A) { return; }
        const TArray<TSharedPtr<FJsonValue>>& Periods = (*A)->GetArrayField(TEXT("periods"));
        if (!T.TestEqual(FString::Printf(TEXT("[%s] %s: period count"), *Label, Name), Periods.Num(), NumPeriods)
            || Periods.Num() == 0)
        {
            return;
        }
        const TSharedPtr<FJsonObject> P = Periods.Last()->AsObject();
        T.TestEqual(FString::Printf(TEXT("[%s] %s: start_frame"), *Label, Name), Num(P, TEXT("start_frame")), Start);
        if (End == Open)
        {
            T.TestTrue(FString::Printf(TEXT("[%s] %s: end_frame is null"), *Label, Name),
                P->HasTypedField<EJson::Null>(TEXT("end_frame")));
        }
        else
        {
            T.TestEqual(FString::Printf(TEXT("[%s] %s: end_frame"), *Label, Name), Num(P, TEXT("end_frame")), End);
        }
        if (FCString::Strlen(Reason) == 0)
        {
            T.TestTrue(FString::Printf(TEXT("[%s] %s: end_reason is null"), *Label, Name),
                P->HasTypedField<EJson::Null>(TEXT("end_reason")));
        }
        else
        {
            FString Got;
            P->TryGetStringField(TEXT("end_reason"), Got);
            T.TestEqual(FString::Printf(TEXT("[%s] %s: end_reason"), *Label, Name), Got, FString(Reason));
        }
    }

    void Registered(const TSharedPtr<FJsonObject>& Map, const TCHAR* Name, int64 Frame) const
    {
        const TSharedPtr<FJsonObject>* A = Actor(Map, Name);
        if (!A) { return; }
        T.TestEqual(FString::Printf(TEXT("[%s] %s: registered_frame"), *Label, Name),
            Num(*A, TEXT("registered_frame")), Frame);
        // Every instance the actor owns carries the same registration frame.
        const TArray<int64> Ids = InstanceIdsOf(*A);
        for (const TSharedPtr<FJsonValue>& V : Map->GetArrayField(TEXT("instances")))
        {
            const TSharedPtr<FJsonObject> Inst = V->AsObject();
            if (Ids.Contains(Num(Inst, TEXT("instance_id"))))
            {
                T.TestEqual(FString::Printf(TEXT("[%s] %s: instance %lld registered_frame"), *Label, Name,
                    Num(Inst, TEXT("instance_id"))), Num(Inst, TEXT("registered_frame")), Frame);
            }
        }
    }

    /** tracked_frames is {First, Last}; First < 0 means it must be null. */
    void Tracked(const TSharedPtr<FJsonObject>& Map, const TCHAR* Name, int64 First, int64 Last) const
    {
        const TSharedPtr<FJsonObject>* A = Actor(Map, Name);
        if (!A) { return; }
        if (First < 0)
        {
            T.TestTrue(FString::Printf(TEXT("[%s] %s: tracked_frames is null"), *Label, Name),
                (*A)->HasTypedField<EJson::Null>(TEXT("tracked_frames")));
            return;
        }
        const TSharedPtr<FJsonObject>* Span = nullptr;
        if (!T.TestTrue(FString::Printf(TEXT("[%s] %s: tracked_frames present"), *Label, Name),
                (*A)->TryGetObjectField(TEXT("tracked_frames"), Span)))
        {
            return;
        }
        T.TestEqual(FString::Printf(TEXT("[%s] %s: tracked first"), *Label, Name), Num(*Span, TEXT("first")), First);
        T.TestEqual(FString::Printf(TEXT("[%s] %s: tracked last"), *Label, Name), Num(*Span, TEXT("last")), Last);
    }

    /** sensor_config.json in the same folder carries the map's instance / actor counts. */
    void ConfigAgrees(const TSharedPtr<FJsonObject>& Map, const FString& SensorDir) const
    {
        if (!Present(Map)) { return; }
        const TSharedPtr<FJsonObject> Config = ReadJsonFile(SensorDir / TEXT("sensor_config.json"));
        const TSharedPtr<FJsonObject>* Sem = nullptr;
        if (!T.TestTrue(FString::Printf(TEXT("[%s] sensor_config.json has semantic_config"), *Label),
                Config.IsValid() && Config->TryGetObjectField(TEXT("semantic_config"), Sem)))
        {
            return;
        }
        T.TestEqual(FString::Printf(TEXT("[%s] config instance_count == map instance_count"), *Label),
            Num(*Sem, TEXT("instance_count")), Num(Map, TEXT("instance_count")));
        T.TestEqual(FString::Printf(TEXT("[%s] config actor_count == map actor_count"), *Label),
            Num(*Sem, TEXT("actor_count")), Num(Map, TEXT("actor_count")));
    }

    void Absent(const TSharedPtr<FJsonObject>& Map, const TCHAR* Name) const
    {
        if (!Present(Map)) { return; }
        T.TestTrue(FString::Printf(TEXT("[%s] %s is not listed"), *Label, Name), FindActor(Map, Name) == nullptr);
    }

    /** Every instance belongs to a listed actor; counts match the arrays. */
    void Consistent(const TSharedPtr<FJsonObject>& Map) const
    {
        if (!Present(Map)) { return; }
        TSet<int64> ActorIds;
        for (const TSharedPtr<FJsonValue>& V : Map->GetArrayField(TEXT("actors")))
        {
            ActorIds.Add(Num(V->AsObject(), TEXT("actor_id")));
        }
        const TArray<TSharedPtr<FJsonValue>>& Instances = Map->GetArrayField(TEXT("instances"));
        for (const TSharedPtr<FJsonValue>& V : Instances)
        {
            T.TestTrue(FString::Printf(TEXT("[%s] instance %lld belongs to a listed actor"), *Label,
                Num(V->AsObject(), TEXT("instance_id"))), ActorIds.Contains(Num(V->AsObject(), TEXT("actor_id"))));
        }
        T.TestEqual(FString::Printf(TEXT("[%s] instance_count"), *Label), Num(Map, TEXT("instance_count")),
            static_cast<int64>(Instances.Num()));
        T.TestEqual(FString::Printf(TEXT("[%s] actor_count"), *Label), Num(Map, TEXT("actor_count")),
            static_cast<int64>(ActorIds.Num()));
    }
};

// ----------------------------------------------------------------------------
// instance_map.json across a takeover and a plain stop
// ----------------------------------------------------------------------------
//
// Session A (5 frames): Survivor, Doomed, Untagged exist at init (A frame 0); LateSpawn
// registers at A frame 3; at frame 4 Doomed is destroyed and Untagged loses its tag.
// B takes over. Then in B (4 frames): BSpawn registers at B frame 2, LateSpawn is
// destroyed at B frame 3; B is stopped plainly; then BSpawn is destroyed AFTER the stop.
//
//  - A's FINAL map (written by the takeover's stop) closes every live period at A's frame
//    count, keeps the event closures, and carries A's tracked spans.
//  - B's map exists in B's folder the moment B starts, restates the live actors in B's
//    numbering, lists nothing closed in A, and sensor_config.json's counts agree with it.
//    B's start is quiet (the takeover stopped A; nothing else runs), so the world numbered
//    again from 1 in name order (RS ADR-0052 decision 12): the live actors' actor_id and
//    instance IDs are 1 and 2, the ones the world's meshes wear, not A's.
//  - Events in B reach B's map within a tick; B's plain stop writes B's final map; an
//    event after the stop does not rewrite it.

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSTakeoverInstanceMapFollowsSessionTest,
    "RealisticSensors.WorldSubsystem.Takeover.InstanceMapFollowsSession",
    TestFlags)

bool FRSTakeoverInstanceMapFollowsSessionTest::RunTest(const FString& Parameters)
{
    // What this test judges (counters, files, session state) needs no GPU; under NullRHI every readback is refused.
    RealisticSensorsTests::ExpectNullRhiReadbackRefusals(*this, /*LostDataLines: its sessions*/ 2);
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = Fx.World ? Fx.World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    USensorApiSubsystem* Api = Fx.World ? Fx.World->GetSubsystem<USensorApiSubsystem>() : nullptr;
    if (!WS || !Api)
    {
        AddError(TEXT("USensorWorldSubsystem / USensorApiSubsystem missing on the transient test world."));
        return false;
    }

    const TCHAR* SessionA = TEXT("TakeoverInstanceMapA");
    const TCHAR* SessionB = TEXT("TakeoverInstanceMapB");
    DeleteSessionDir(SessionA);
    DeleteSessionDir(SessionB);

    AStaticMeshActor* Survivor = SpawnSegSubject(Fx.World, TEXT("Survivor"), /*bMovable*/ true);
    AStaticMeshActor* Doomed = SpawnSegSubject(Fx.World, TEXT("Doomed"), /*bMovable*/ false);
    AStaticMeshActor* Untagged = SpawnSegSubject(Fx.World, TEXT("Untagged"), /*bMovable*/ false);
    if (!Survivor || !Doomed || !Untagged)
    {
        AddError(TEXT("could not spawn the seg subjects"));
        return false;
    }

    USemanticSegmentationSensor* Seg = AddSegSensor(Fx);
    auto Tick = [&Fx](float Dt) { RealisticSensorsTests::TickWorld(Fx.World, Dt); };

    // NOTE: a test seam, not a scenario. Frame numbers have to ADVANCE so a leaked number
    // is distinguishable from a fresh one; with the sensor out of World mode the subsystem
    // still counts frames, tracks actors, dispatches rescans and flushes metadata. The sensor
    // IS still captured (a session captures the set it recorded, whatever the mode says by
    // now; under -nullrhi nothing lands). World mode is restored around every
    // session boundary, which is what the hooks key on.
    auto Seam = [Seg](bool bOn)
    {
        Seg->GetCommonSettings().ControlMode = bOn ? ESensorControlMode::Group : ESensorControlMode::World;
    };

    int32 Code = 0;
    FString Msg;
    if (!StartViaRpc(Api, SessionA, /*bForce*/ false, Code, Msg).IsValid())
    {
        AddError(FString::Printf(TEXT("session A did not start: %d %s"), Code, *Msg));
        return false;
    }
    if (!Seg->IsInitialized())
    {
        AddError(TEXT("the seg sensor did not initialize under this RHI -- nothing below can run."));
        WS->StopRecording();
        return false;
    }
    const FString SegDirA = Seg->GetExportBasePath();

    Seam(true);
    Tick(Step); Tick(Step); Tick(Step);                          // A frames 0..2
    AStaticMeshActor* LateSpawn = SpawnSegSubject(Fx.World, TEXT("LateSpawn"), /*bMovable*/ true);
    Tick(Step);                                                  // registers at 3; frame 3
    Doomed->Destroy();                                           // closes at 4
    Untagged->Tags.Remove(FName(TEXT("RS_Seg=7")));
    WS->NotifyActorMutated(Untagged);                            // the set_actor_tags path; closes at 4
    Tick(Step);                                                  // frame 4
    Seam(false);
    const int64 AFrames = WS->GetCurrentSession().TotalFramesCaptured;
    TestEqual(TEXT("precondition: A captured 5 frames"), AFrames, static_cast<int64>(5));

    // Survivor's and LateSpawn's records in A.
    const TSharedPtr<FJsonObject> MapAMid = ReadJsonFile(SegDirA / TEXT("instance_map.json"));
    const TSharedPtr<FJsonObject>* SurvivorA = FindActor(MapAMid, TEXT("Survivor"));
    if (!SurvivorA)
    {
        AddError(TEXT("precondition: A's map lacks Survivor -- the subjects were not labeled"));
        WS->StopRecording();
        return false;
    }
    const TSharedPtr<FJsonObject>* LateA = FindActor(MapAMid, TEXT("LateSpawn"));
    if (!LateA)
    {
        AddError(TEXT("precondition: A's map lacks LateSpawn -- the spawn was not registered"));
        WS->StopRecording();
        return false;
    }
    const TArray<int64> LateInstancesA = InstanceIdsOf(*LateA);

    // --- the takeover ---
    const TSharedPtr<FJsonObject> Taken = StartViaRpc(Api, SessionB, /*bForce*/ true, Code, Msg);
    if (!Taken.IsValid())
    {
        AddError(FString::Printf(TEXT("takeover did not start session B: %d %s"), Code, *Msg));
        WS->StopRecording();
        return false;
    }
    const FString SegDirB = Seg->GetExportBasePath();
    TestNotEqual(TEXT("the sensor was rerouted to a different folder"), SegDirB, SegDirA);

    // A's FINAL map.
    {
        const FMapChecker C{ *this, TEXT("A final") };
        const TSharedPtr<FJsonObject> MapA = ReadJsonFile(SegDirA / TEXT("instance_map.json"));
        if (!MapA.IsValid()) { AddError(TEXT("A's map is unreadable")); WS->StopRecording(); return false; }
        C.Period(MapA, TEXT("Survivor"), 0, AFrames, TEXT(""));
        C.Period(MapA, TEXT("LateSpawn"), 3, AFrames, TEXT(""));
        C.Period(MapA, TEXT("Doomed"), 0, 4, TEXT("destroyed"));
        C.Period(MapA, TEXT("Untagged"), 0, 4, TEXT("untagged"));
        C.Registered(MapA, TEXT("LateSpawn"), 3);
        C.Tracked(MapA, TEXT("Survivor"), 0, AFrames - 1);
        C.Tracked(MapA, TEXT("LateSpawn"), 3, AFrames - 1);
        C.Consistent(MapA);
        C.ConfigAgrees(MapA, SegDirA);
    }

    // B's opening map.
    const FString MapBPath = SegDirB / TEXT("instance_map.json");
    {
        const FMapChecker C{ *this, TEXT("B start") };
        const TSharedPtr<FJsonObject> MapB = ReadJsonFile(MapBPath);
        if (!MapB.IsValid())
        {
            AddError(FString::Printf(TEXT("session B has no instance_map.json at %s"), *MapBPath));
            WS->StopRecording();
            return false;
        }
        for (const TCHAR* Name : { TEXT("Survivor"), TEXT("LateSpawn") })
        {
            C.Registered(MapB, Name, 0);
            C.Period(MapB, Name, 0, Open, TEXT(""));
            C.Tracked(MapB, Name, -1, -1);
        }
        C.Absent(MapB, TEXT("Doomed"));
        C.Absent(MapB, TEXT("Untagged"));
        C.Consistent(MapB);

        // A quiet start numbers again from 1 in name order (RS ADR-0052 decision 12).
        const TSharedPtr<FJsonObject>* S = FindActor(MapB, TEXT("Survivor"));
        const TSharedPtr<FJsonObject>* L = FindActor(MapB, TEXT("LateSpawn"));
        if (S && L)
        {
            TestTrue(TEXT("[B start] the live actors' actor_ids are 1 and 2 (numbered again)"),
                TSet<int64>{ Num(*S, TEXT("actor_id")), Num(*L, TEXT("actor_id")) }.Includes(TSet<int64>{ 1, 2 }));
            TestTrue(TEXT("[B start] Survivor's instance IDs are the number its mesh wears"), InstanceIdsOf(*S)
                == TArray<int64>{ static_cast<int64>(WS->InstanceIDOfMesh(Survivor->GetStaticMeshComponent())) });
            TestTrue(TEXT("[B start] LateSpawn's too"), InstanceIdsOf(*L)
                == TArray<int64>{ static_cast<int64>(WS->InstanceIDOfMesh(LateSpawn->GetStaticMeshComponent())) });
            TestTrue(TEXT("[B start] the instance IDs are 1 and 2: LateSpawn's is not A's"),
                TSet<int64>{ InstanceIdsOf(*S)[0], InstanceIdsOf(*L)[0] }.Includes(TSet<int64>{ 1, 2 })
                && InstanceIdsOf(*L) != LateInstancesA);
        }

        C.ConfigAgrees(MapB, SegDirB);
    }

    // --- events in B ---
    Seam(true);
    Tick(Step); Tick(Step);                                      // B frames 0..1
    AStaticMeshActor* BSpawn = SpawnSegSubject(Fx.World, TEXT("BSpawn"), /*bMovable*/ true);
    Tick(Step);                                                  // registers at 2; frame 2
    LateSpawn->Destroy();                                        // closes at 3
    Tick(Step);                                                  // flushed; frame 3
    Seam(false);
    const int64 BFrames = WS->GetCurrentSession().TotalFramesCaptured;
    {
        const FMapChecker C{ *this, TEXT("B mid") };
        const TSharedPtr<FJsonObject> MapB = ReadJsonFile(MapBPath);
        C.Registered(MapB, TEXT("BSpawn"), 2);
        C.Period(MapB, TEXT("BSpawn"), 2, Open, TEXT(""));
        C.Period(MapB, TEXT("LateSpawn"), 0, 3, TEXT("destroyed"));
        C.Period(MapB, TEXT("Survivor"), 0, Open, TEXT(""));
        C.Consistent(MapB);
    }

    // --- plain stop: B's final map ---
    WS->StopRecording();
    {
        const FMapChecker C{ *this, TEXT("B final") };
        const TSharedPtr<FJsonObject> MapB = ReadJsonFile(MapBPath);
        C.Period(MapB, TEXT("Survivor"), 0, BFrames, TEXT(""));
        C.Period(MapB, TEXT("BSpawn"), 2, BFrames, TEXT(""));
        C.Period(MapB, TEXT("LateSpawn"), 0, 3, TEXT("destroyed"));
        C.Tracked(MapB, TEXT("Survivor"), 0, BFrames - 1);
        C.Tracked(MapB, TEXT("BSpawn"), 2, BFrames - 1);
        C.Consistent(MapB);
        C.ConfigAgrees(MapB, SegDirB);
    }

    // An event after the stop must not rewrite the closed session's map.
    const FString FinalB = ReadText(MapBPath);
    BSpawn->Destroy();
    Tick(Step);
    TestEqual(TEXT("B's final map is untouched by an event after the stop"), ReadText(MapBPath), FinalB);
    return true;
}

// ----------------------------------------------------------------------------
// A restart into the SAME folder is still a new session
// ----------------------------------------------------------------------------
//
// No path changes, so nothing path-keyed fires; the map must still restart in the new
// session's numbering. (It ran on the one-draw kind's per-actor records until RS ADR-0052
// deleted that kind; the rebase now has one geometry, per component.)

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSTakeoverSameFolderRestartRebasesTest,
    "RealisticSensors.WorldSubsystem.Takeover.SameFolderRestartRebases",
    TestFlags)

bool FRSTakeoverSameFolderRestartRebasesTest::RunTest(const FString& Parameters)
{
    // What this test judges (counters, files, session state) needs no GPU; under NullRHI every readback is refused.
    RealisticSensorsTests::ExpectNullRhiReadbackRefusals(*this, /*LostDataLines: its sessions*/ 1);
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = Fx.World ? Fx.World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    USensorApiSubsystem* Api = Fx.World ? Fx.World->GetSubsystem<USensorApiSubsystem>() : nullptr;
    if (!WS || !Api)
    {
        AddError(TEXT("USensorWorldSubsystem / USensorApiSubsystem missing on the transient test world."));
        return false;
    }

    const TCHAR* Session = TEXT("TakeoverSameFolder");
    DeleteSessionDir(Session);

    AStaticMeshActor* Survivor = SpawnSegSubject(Fx.World, TEXT("Survivor"), /*bMovable*/ true);
    if (!Survivor) { AddError(TEXT("could not spawn the seg subject")); return false; }

    USemanticSegmentationSensor* Seg = AddSegSensor(Fx);
    auto Tick = [&Fx](float Dt) { RealisticSensorsTests::TickWorld(Fx.World, Dt); };

    int32 Code = 0;
    FString Msg;
    if (!StartViaRpc(Api, Session, /*bForce*/ false, Code, Msg).IsValid() || !Seg->IsInitialized())
    {
        AddError(FString::Printf(TEXT("session 1 did not start with an initialized seg sensor: %d %s"), Code, *Msg));
        WS->StopRecording();
        return false;
    }
    const FString SegDir = Seg->GetExportBasePath();
    const FString MapPath = SegDir / TEXT("instance_map.json");

    // Seam as in InstanceMapFollowsSession.
    Seg->GetCommonSettings().ControlMode = ESensorControlMode::Group;
    Tick(Step); Tick(Step); Tick(Step);
    // Its actor name sorts before Survivor's, so a numbering from 1 in name order puts it first.
    AStaticMeshActor* LateSpawn = SpawnSegSubject(Fx.World, TEXT("LateSpawn"), /*bMovable*/ true, TEXT("A_LateSpawn"));
    Tick(Step);                                                  // registers at 3
    Seg->GetCommonSettings().ControlMode = ESensorControlMode::World;

    const TSharedPtr<FJsonObject> Before = ReadJsonFile(MapPath);
    const TSharedPtr<FJsonObject>* LateBefore = FindActor(Before, TEXT("LateSpawn"));
    if (!LateBefore || Num(*LateBefore, TEXT("registered_frame")) != 3)
    {
        AddError(TEXT("precondition: session 1's map does not show LateSpawn registered at frame 3"));
        WS->StopRecording();
        return false;
    }

    // Same session_name: the same folder. Asked fresh: the folder holds session 1's frames, so a plain restart into it
    // is refused (one folder, one recording); fresh deletes them after session 1's stop, and the sensor's path is the
    // same, so nothing path-keyed fires.
    if (!StartViaRpc(Api, Session, /*bForce*/ true, Code, Msg, TEXT("FixedTimestep"), /*bFresh*/ true).IsValid())
    {
        AddError(FString::Printf(TEXT("the restart did not start: %d %s"), Code, *Msg));
        WS->StopRecording();
        return false;
    }
    TestEqual(TEXT("the restart records into the same folder"), Seg->GetExportBasePath(), SegDir);

    const FMapChecker C{ *this, TEXT("restart") };
    const TSharedPtr<FJsonObject> After = ReadJsonFile(MapPath);
    FString Unit;
    TestTrue(TEXT("[restart] a per-mesh map (instance_unit component)"),
        After.IsValid() && After->TryGetStringField(TEXT("instance_unit"), Unit) && Unit == TEXT("component"));
    for (const TCHAR* Name : { TEXT("Survivor"), TEXT("LateSpawn") })
    {
        C.Registered(After, Name, 0);
        C.Period(After, Name, 0, Open, TEXT(""));
        C.Tracked(After, Name, -1, -1);
    }
    // The restart is quiet (the running session was stopped first): the world numbered again from 1 in name order
    // (RS ADR-0052 decision 12). LateSpawn was 2 in session 1 (numbered after Survivor, as a spawn) and its actor name
    // (A_LateSpawn) sorts first, so it is 1 now, and the map holds the number its mesh wears.
    if (const TSharedPtr<FJsonObject>* L = FindActor(After, TEXT("LateSpawn")))
    {
        TestTrue(FString::Printf(TEXT("[restart] precondition: LateSpawn was instance 2 in session 1 (%s)"),
            *FString::JoinBy(InstanceIdsOf(*LateBefore), TEXT(","), [](int64 V) { return FString::Printf(TEXT("%lld"), V); })),
            InstanceIdsOf(*LateBefore) == TArray<int64>{ 2 });
        TestTrue(FString::Printf(TEXT("[restart] numbered again from 1 in name order: LateSpawn's instance IDs are {1} (%s)"),
            *FString::JoinBy(InstanceIdsOf(*L), TEXT(","), [](int64 V) { return FString::Printf(TEXT("%lld"), V); })),
            InstanceIdsOf(*L) == TArray<int64>{ 1 });
        TestTrue(TEXT("[restart] ...the number its mesh wears"), LateSpawn && InstanceIdsOf(*L)
            == TArray<int64>{ static_cast<int64>(WS->InstanceIDOfMesh(LateSpawn->GetStaticMeshComponent())) });
    }
    C.Consistent(After);

    WS->StopRecording();
    return true;
}

// ----------------------------------------------------------------------------
// imu_data.csv: each session's rows in its own file, each file with one header
// ----------------------------------------------------------------------------
//
// A flushes once (header + 2 rows on disk) and holds 1 row buffered at the takeover.
// A stale file sits at B's path before B starts. B flushes every frame, then buffers
// again and is stopped plainly.

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSTakeoverImuCsvFollowsSessionTest,
    "RealisticSensors.WorldSubsystem.Takeover.ImuCsvFollowsSession",
    TestFlags)

bool FRSTakeoverImuCsvFollowsSessionTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = Fx.World ? Fx.World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    USensorApiSubsystem* Api = Fx.World ? Fx.World->GetSubsystem<USensorApiSubsystem>() : nullptr;
    if (!WS || !Api)
    {
        AddError(TEXT("USensorWorldSubsystem / USensorApiSubsystem missing on the transient test world."));
        return false;
    }

    const TCHAR* SessionA = TEXT("TakeoverImuA");
    const TCHAR* SessionB = TEXT("TakeoverImuB");
    DeleteSessionDir(SessionA);
    DeleteSessionDir(SessionB);

    UIMUSensor* Imu = NewObject<UIMUSensor>(Fx.HostActor);
    Imu->GetCommonSettings().ControlMode = ESensorControlMode::World;
    Imu->FlushInterval = 2;
    Fx.HostActor->AddInstanceComponent(Imu);
    Imu->RegisterComponent();
    WS->RegisterSensor(TScriptInterface<ISensorInterface>(Imu));

    auto Tick = [&Fx](float Dt) { RealisticSensorsTests::TickWorld(Fx.World, Dt); };

    int32 Code = 0;
    FString Msg;
    if (!StartViaRpc(Api, SessionA, /*bForce*/ false, Code, Msg).IsValid())
    {
        AddError(FString::Printf(TEXT("session A did not start: %d %s"), Code, *Msg));
        return false;
    }
    const FString CsvA = Imu->GetExportBasePath() / TEXT("imu_data.csv");

    Tick(Step); Tick(Step);                                      // flushed: header + 2 rows
    TestEqual(TEXT("precondition: A's header and first two rows are on disk"), ReadLines(CsvA).Num(), 3);
    Tick(Step);                                                  // 1 row buffered

    // A stale file at B's path, as a previous run of the same session name would leave — with the session
    // marker that run's start wrote (a folder without one is never taken: CanMarkSessionFolder).
    const FString CsvBExpected = CsvA.Replace(SessionA, SessionB);
    FFileHelper::SaveStringToFile(FString(TEXT("stale\nstale\n")), *CsvBExpected);
    FFileHelper::SaveStringToFile(FString(TEXT("m")), *FPaths::Combine(
        FSensorInterfaceUtils::ResolveOutputPath(OutputRoot), SessionB, USensorWorldSubsystem::SessionMarkerFileName));

    if (!StartViaRpc(Api, SessionB, /*bForce*/ true, Code, Msg).IsValid())
    {
        AddError(FString::Printf(TEXT("takeover did not start session B: %d %s"), Code, *Msg));
        WS->StopRecording();
        return false;
    }
    const FString CsvB = Imu->GetExportBasePath() / TEXT("imu_data.csv");
    TestEqual(TEXT("B's CSV is where the stale file was planted"), CsvB, CsvBExpected);

    const TArray<FString> LinesA = ReadLines(CsvA);
    if (TestEqual(TEXT("A's CSV: one header and all 3 of A's rows"), LinesA.Num(), 4))
    {
        TestEqual(TEXT("A's CSV starts with the header"), LinesA[0], FString(ImuHeader));
        TestEqual(TEXT("A's CSV has no second header"), LinesA.FilterByPredicate(
            [](const FString& L) { return L == ImuHeader; }).Num(), 1);
    }

    Imu->FlushInterval = 1;
    Tick(Step);                                                  // B row 1, flushed
    {
        const TArray<FString> LinesB = ReadLines(CsvB);
        if (TestEqual(TEXT("B's CSV: its own header and only B's row (the stale file truncated)"), LinesB.Num(), 2))
        {
            TestEqual(TEXT("B's CSV starts with its own header"), LinesB[0], FString(ImuHeader));
        }
    }

    Imu->FlushInterval = 100;
    Tick(Step); Tick(Step);                                      // 2 rows buffered
    WS->StopRecording();                                         // the stop flushes them
    const TArray<FString> LinesB = ReadLines(CsvB);
    TestEqual(TEXT("B's CSV after a plain stop: header + 3 rows"), LinesB.Num(), 4);
    return true;
}

// ----------------------------------------------------------------------------
// An already-initialized sensor attached mid-session gets that session's map
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSTakeoverAttachInitializedMidSessionTest,
    "RealisticSensors.WorldSubsystem.Takeover.AttachInitializedMidSession",
    TestFlags)

bool FRSTakeoverAttachInitializedMidSessionTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = Fx.World ? Fx.World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    USensorApiSubsystem* Api = Fx.World ? Fx.World->GetSubsystem<USensorApiSubsystem>() : nullptr;
    if (!WS || !Api)
    {
        AddError(TEXT("USensorWorldSubsystem / USensorApiSubsystem missing on the transient test world."));
        return false;
    }
    const TCHAR* SessionA = TEXT("TakeoverAttachA");
    const TCHAR* SessionB = TEXT("TakeoverAttachB");
    DeleteSessionDir(SessionA);
    DeleteSessionDir(SessionB);

    SpawnSegSubject(Fx.World, TEXT("Survivor"), /*bMovable*/ true);
    USemanticSegmentationSensor* Seg = AddSegSensor(Fx);
    auto Tick = [&Fx](float Dt) { RealisticSensorsTests::TickWorld(Fx.World, Dt); };

    int32 Code = 0;
    FString Msg;
    if (!StartViaRpc(Api, SessionA, /*bForce*/ false, Code, Msg).IsValid() || !Seg->IsInitialized())
    {
        AddError(FString::Printf(TEXT("session A did not start with an initialized seg sensor: %d %s"), Code, *Msg));
        WS->StopRecording();
        return false;
    }

    // Detach (the sensor stays initialized), end A, start B without it, run B two frames.
    WS->UnregisterSensor(TScriptInterface<ISensorInterface>(Seg));
    WS->StopRecording();
    if (!StartViaRpc(Api, SessionB, /*bForce*/ false, Code, Msg).IsValid())
    {
        AddError(FString::Printf(TEXT("session B did not start: %d %s"), Code, *Msg));
        return false;
    }
    Tick(Step); Tick(Step);                                               // B frames 0..1
    TestTrue(TEXT("precondition: the detached sensor is still initialized"), Seg->IsInitialized());

    // Attach mid-B.
    WS->RegisterSensor(TScriptInterface<ISensorInterface>(Seg));
    const FString SegDirB = Seg->GetExportBasePath();
    TestTrue(TEXT("the attached sensor was routed into session B"), SegDirB.Contains(SessionB));

    const FMapChecker C{ *this, TEXT("attached") };
    const TSharedPtr<FJsonObject> Map = ReadJsonFile(SegDirB / TEXT("instance_map.json"));
    if (!Map.IsValid())
    {
        AddError(FString::Printf(TEXT("no instance_map.json in session B at %s"), *SegDirB));
        WS->StopRecording();
        return false;
    }
    C.Registered(Map, TEXT("Survivor"), 2);                               // B's frame at attach
    C.Period(Map, TEXT("Survivor"), 2, Open, TEXT(""));
    C.Consistent(Map);
    C.ConfigAgrees(Map, SegDirB);

    WS->StopRecording();
    return true;
}

// ----------------------------------------------------------------------------
// "unresolved": an actor that vanishes with no destroy notification
// ----------------------------------------------------------------------------
//
// NOTE: the seam. The actor leaves the world and becomes garbage with NO UWorld::DestroyActor
// call: taken out of its level's actor list, its components unregistered, it and its
// components marked garbage (what DestroyActor does, without its broadcasts). So its weak key
// stops resolving while OnActorRemoved never reaches the sensor: what a level's unload (and
// the garbage collection after it) does. That is the case "unresolved" is still for; a
// destroy, placed actor or spawned, reaches the sensor and ends "destroyed".
// Ref: UWorld::DestroyActor, Engine/Source/Runtime/Engine/Private/LevelActor.cpp:1034 (RemoveActor),
//      :1052 (UnregisterAllComponents), :1055-1057 (MarkAsGarbage, MarkComponentsAsGarbage) (UE 5.8).

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSTakeoverUnresolvedAndEmptyMapTest,
    "RealisticSensors.WorldSubsystem.Takeover.UnresolvedActorAndEmptyMap",
    TestFlags)

bool FRSTakeoverUnresolvedAndEmptyMapTest::RunTest(const FString& Parameters)
{
    // What this test judges (counters, files, session state) needs no GPU; under NullRHI every readback is refused.
    RealisticSensorsTests::ExpectNullRhiReadbackRefusals(*this, /*LostDataLines: its sessions*/ 1);
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = Fx.World ? Fx.World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    USensorApiSubsystem* Api = Fx.World ? Fx.World->GetSubsystem<USensorApiSubsystem>() : nullptr;
    if (!WS || !Api)
    {
        AddError(TEXT("USensorWorldSubsystem / USensorApiSubsystem missing on the transient test world."));
        return false;
    }
    const TCHAR* SessionA = TEXT("TakeoverGhostA");
    const TCHAR* SessionB = TEXT("TakeoverGhostB");
    DeleteSessionDir(SessionA);
    DeleteSessionDir(SessionB);

    AStaticMeshActor* Ghost = SpawnSegSubject(Fx.World, TEXT("Ghost"), /*bMovable*/ false);
    USemanticSegmentationSensor* Seg = AddSegSensor(Fx);
    auto Tick = [&Fx](float Dt) { RealisticSensorsTests::TickWorld(Fx.World, Dt); };

    int32 Code = 0;
    FString Msg;
    if (!StartViaRpc(Api, SessionA, /*bForce*/ false, Code, Msg).IsValid() || !Seg->IsInitialized())
    {
        AddError(FString::Printf(TEXT("session A did not start with an initialized seg sensor: %d %s"), Code, *Msg));
        WS->StopRecording();
        return false;
    }
    const FString DirA = Seg->GetExportBasePath();

    Seg->GetCommonSettings().ControlMode = ESensorControlMode::Group;     // render-free seam
    Tick(Step); Tick(Step);                                               // frames 0..1
    Fx.World->RemoveActor(Ghost, /*bShouldModifyLevel*/ false);   // the seam above: gone without a destroy
    Ghost->UnregisterAllComponents();
    Ghost->MarkAsGarbage();
    Ghost->MarkComponentsAsGarbage();
    Tick(Step);                                                           // frame 2
    Seg->GetCommonSettings().ControlMode = ESensorControlMode::World;
    {
        const FMapChecker C{ *this, TEXT("A mid") };
        C.Period(ReadJsonFile(DirA / TEXT("instance_map.json")), TEXT("Ghost"), 0, Open, TEXT(""));
    }

    // Takeover: A's final map closes the ghost as unresolved at A's frame count...
    if (!StartViaRpc(Api, SessionB, /*bForce*/ true, Code, Msg).IsValid())
    {
        AddError(FString::Printf(TEXT("takeover did not start session B: %d %s"), Code, *Msg));
        WS->StopRecording();
        return false;
    }
    {
        const FMapChecker C{ *this, TEXT("A final") };
        C.Period(ReadJsonFile(DirA / TEXT("instance_map.json")), TEXT("Ghost"), 0, 3, TEXT("unresolved"));
    }

    // ...and B, with nothing live, still gets a map: an empty one.
    const TSharedPtr<FJsonObject> MapB = ReadJsonFile(Seg->GetExportBasePath() / TEXT("instance_map.json"));
    if (TestTrue(TEXT("[B] an empty session still gets instance_map.json"), MapB.IsValid()))
    {
        TestEqual(TEXT("[B] instance_count 0"), Num(MapB, TEXT("instance_count")), static_cast<int64>(0));
        TestEqual(TEXT("[B] actor_count 0"), Num(MapB, TEXT("actor_count")), static_cast<int64>(0));
        TestEqual(TEXT("[B] actors[] empty"), MapB->GetArrayField(TEXT("actors")).Num(), 0);
        TestEqual(TEXT("[B] instances[] empty"), MapB->GetArrayField(TEXT("instances")).Num(), 0);
    }
    WS->StopRecording();
    return true;
}

// ----------------------------------------------------------------------------
// A failing map write: one Error, retried at most once per second, then lands
// ----------------------------------------------------------------------------
//
// The file is held open by the test with read-only sharing, so the sensor's write fails
// with a sharing violation (Windows) until it is released.

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSTakeoverMapWriteRetryTest,
    "RealisticSensors.WorldSubsystem.Takeover.MapWriteFailureBacksOffAndRecovers",
    TestFlags)

bool FRSTakeoverMapWriteRetryTest::RunTest(const FString& Parameters)
{
    // What this test judges (counters, files, session state) needs no GPU; under NullRHI every readback is refused.
    RealisticSensorsTests::ExpectNullRhiReadbackRefusals(*this, /*LostDataLines: its sessions*/ 1);
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = Fx.World ? Fx.World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    USensorApiSubsystem* Api = Fx.World ? Fx.World->GetSubsystem<USensorApiSubsystem>() : nullptr;
    if (!WS || !Api)
    {
        AddError(TEXT("USensorWorldSubsystem / USensorApiSubsystem missing on the transient test world."));
        return false;
    }
    const TCHAR* Session = TEXT("TakeoverMapRetry");
    DeleteSessionDir(Session);

    SpawnSegSubject(Fx.World, TEXT("Survivor"), /*bMovable*/ false);
    USemanticSegmentationSensor* Seg = AddSegSensor(Fx);
    auto Tick = [&Fx](float Dt) { RealisticSensorsTests::TickWorld(Fx.World, Dt); };

    int32 Code = 0;
    FString Msg;
    if (!StartViaRpc(Api, Session, /*bForce*/ false, Code, Msg).IsValid() || !Seg->IsInitialized())
    {
        AddError(FString::Printf(TEXT("session did not start with an initialized seg sensor: %d %s"), Code, *Msg));
        WS->StopRecording();
        return false;
    }
    const FString MapPath = Seg->GetExportBasePath() / TEXT("instance_map.json");
    Seg->GetCommonSettings().ControlMode = ESensorControlMode::Group;     // render-free seam

    AddExpectedErrorPlain(TEXT("SemanticSegmentationSensor: Failed to write"), EAutomationExpectedErrorFlags::Contains, 1);
    AddExpectedMessagePlain(TEXT("written after 2 failed attempt(s)"), ELogVerbosity::Warning,
        EAutomationExpectedMessageFlags::Contains, 1);

    IPlatformFile& PF = FPlatformFileManager::Get().GetPlatformFile();
    IFileHandle* Held = PF.OpenRead(*MapPath, /*bAllowWrite*/ false);
    if (!Held)
    {
        AddError(TEXT("precondition: could not hold the map file open"));
        WS->StopRecording();
        return false;
    }

    SpawnSegSubject(Fx.World, TEXT("Late"), /*bMovable*/ false);
    Tick(Step);                                   // registers + flush: attempt 1 fails (the one Error)
    Tick(Step);                                   // inside the backoff: no attempt
    RS::AdvanceRetryClockForTest(1.1);            // past the retry interval, without the wait
    Tick(Step);                                   // attempt 2 fails, silently
    delete Held;                                  // release
    Tick(Step);                                   // inside the backoff again: still no write
    {
        const TSharedPtr<FJsonObject> Map = ReadJsonFile(MapPath);
        if (TestTrue(TEXT("inside the backoff the map is still the readable earlier one"), Map.IsValid()))
        {
            TestNull(TEXT("inside the backoff the retry has not run yet"), FindActor(Map, TEXT("Late")));
        }
    }
    RS::AdvanceRetryClockForTest(1.1);            // past the retry interval, without the wait
    Tick(Step);                                   // attempt 3 lands (the Warning, with the count)
    {
        const TSharedPtr<FJsonObject> Map = ReadJsonFile(MapPath);
        if (TestTrue(TEXT("after the backoff the map is readable"), Map.IsValid()))
        {
            TestNotNull(TEXT("after the backoff the map lands with the event"), FindActor(Map, TEXT("Late")));
        }
    }

    Seg->GetCommonSettings().ControlMode = ESensorControlMode::World;
    WS->StopRecording();
    return true;
}

// ----------------------------------------------------------------------------
// A failing IMU write keeps its rows; they land with the next successful flush
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSTakeoverImuKeptRowsTest,
    "RealisticSensors.WorldSubsystem.Takeover.ImuFailedWriteKeepsRows",
    TestFlags)

bool FRSTakeoverImuKeptRowsTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = Fx.World ? Fx.World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    USensorApiSubsystem* Api = Fx.World ? Fx.World->GetSubsystem<USensorApiSubsystem>() : nullptr;
    if (!WS || !Api)
    {
        AddError(TEXT("USensorWorldSubsystem / USensorApiSubsystem missing on the transient test world."));
        return false;
    }
    const TCHAR* Session = TEXT("TakeoverImuKept");
    DeleteSessionDir(Session);

    UIMUSensor* Imu = NewObject<UIMUSensor>(Fx.HostActor);
    Imu->GetCommonSettings().ControlMode = ESensorControlMode::World;
    Imu->FlushInterval = 1;
    Fx.HostActor->AddInstanceComponent(Imu);
    Imu->RegisterComponent();
    WS->RegisterSensor(TScriptInterface<ISensorInterface>(Imu));
    auto Tick = [&Fx](float Dt) { RealisticSensorsTests::TickWorld(Fx.World, Dt); };

    int32 Code = 0;
    FString Msg;
    if (!StartViaRpc(Api, Session, /*bForce*/ false, Code, Msg).IsValid())
    {
        AddError(FString::Printf(TEXT("session did not start: %d %s"), Code, *Msg));
        return false;
    }
    const FString Csv = Imu->GetExportBasePath() / TEXT("imu_data.csv");
    Tick(Step);                                   // header + row 1
    TestEqual(TEXT("precondition: header + 1 row"), ReadLines(Csv).Num(), 2);

    AddExpectedErrorPlain(TEXT("FileSink: Failed to write"), EAutomationExpectedErrorFlags::Contains, 1);
    AddExpectedMessagePlain(TEXT("written after 1 failed attempt(s)"), ELogVerbosity::Warning,
        EAutomationExpectedMessageFlags::Contains, 1);

    IFileHandle* Held = FPlatformFileManager::Get().GetPlatformFile().OpenRead(*Csv, /*bAllowWrite*/ false);
    if (!Held)
    {
        AddError(TEXT("precondition: could not hold the CSV open"));
        WS->StopRecording();
        return false;
    }
    Tick(Step);                                   // row 2: write fails, kept (the one Error)
    Tick(Step);                                   // row 3: inside the retry interval, no attempt
    delete Held;
    Tick(Step);                                   // row 4: still inside it — not retried per frame
    TestEqual(TEXT("a failed write is not retried on every following frame"), ReadLines(Csv).Num(), 2);
    RS::AdvanceRetryClockForTest(1.1);            // past the retry interval, without the wait
    Tick(Step);                                   // row 5: rows 2-5 land (the Warning)
    WS->StopRecording();

    TestEqual(TEXT("every row landed once: header + 5 rows"), ReadLines(Csv).Num(), 6);
    return true;
}

// ----------------------------------------------------------------------------
// IMU: a file that stays unwritable does not grow the buffer without bound
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSTakeoverImuBufferCapTest,
    "RealisticSensors.WorldSubsystem.Takeover.ImuBufferCapDropsOldest",
    TestFlags)

bool FRSTakeoverImuBufferCapTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = Fx.World ? Fx.World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    USensorApiSubsystem* Api = Fx.World ? Fx.World->GetSubsystem<USensorApiSubsystem>() : nullptr;
    if (!WS || !Api)
    {
        AddError(TEXT("USensorWorldSubsystem / USensorApiSubsystem missing on the transient test world."));
        return false;
    }
    const TCHAR* Session = TEXT("TakeoverImuCap");
    DeleteSessionDir(Session);

    UIMUSensor* Imu = NewObject<UIMUSensor>(Fx.HostActor);
    Imu->GetCommonSettings().ControlMode = ESensorControlMode::World;
    Imu->FlushInterval = 0;                       // only the cap or the session end writes
    Imu->MaxBufferedRows = 2;
    Fx.HostActor->AddInstanceComponent(Imu);
    Imu->RegisterComponent();
    WS->RegisterSensor(TScriptInterface<ISensorInterface>(Imu));
    auto Tick = [&Fx](float Dt) { RealisticSensorsTests::TickWorld(Fx.World, Dt); };

    int32 Code = 0;
    FString Msg;
    if (!StartViaRpc(Api, Session, /*bForce*/ false, Code, Msg).IsValid())
    {
        AddError(FString::Printf(TEXT("session did not start: %d %s"), Code, *Msg));
        return false;
    }
    const FString Csv = Imu->GetExportBasePath() / TEXT("imu_data.csv");

    Tick(Step); Tick(Step);                       // rows 1-2 reach the cap: nothing is failing,
    TestEqual(TEXT("a full buffer with no failure is WRITTEN, not dropped"), ReadLines(Csv).Num(), 3);

    AddExpectedErrorPlain(TEXT("FileSink: Failed to write"), EAutomationExpectedErrorFlags::Contains, 1);
    AddExpectedErrorPlain(TEXT("dropping the oldest"), EAutomationExpectedErrorFlags::Contains, 1);
    AddExpectedMessagePlain(TEXT("2 row(s) for"), ELogVerbosity::Warning,
        EAutomationExpectedMessageFlags::Contains, 1);
    // Expected, the held file being the point: once released, the kept rows land after the one failure.
    AddExpectedMessagePlain(TEXT("written after 1 failed attempt(s)"), ELogVerbosity::Warning,
        EAutomationExpectedMessageFlags::Contains, 1);

    IFileHandle* Held = FPlatformFileManager::Get().GetPlatformFile().OpenRead(*Csv, /*bAllowWrite*/ false);
    if (!Held)
    {
        AddError(TEXT("precondition: could not hold the CSV open"));
        WS->StopRecording();
        return false;
    }
    Tick(Step); Tick(Step);                       // rows 3-4 reach the cap: the write fails (one Error)
    Tick(Step); Tick(Step);                       // rows 5-6: failing AND over the cap: 3-4 dropped (one Error)
    delete Held;
    WS->StopRecording();                          // rows 5-6 land (the dropped-count Warning)

    TestEqual(TEXT("header + rows 1-2 + the 2 newest rows the cap kept"), ReadLines(Csv).Num(), 5);

    // The session's account says the same (sensor_config.json session_stats): six rows buffered,
    // four on disk, two lost to the cap.
    const TSharedPtr<FJsonObject> Config = ReadJsonFile(FPaths::GetPath(Csv) / TEXT("sensor_config.json"));
    const TSharedPtr<FJsonObject>* Stats = nullptr;
    if (TestTrue(TEXT("the IMU's config carries session_stats"), Config.IsValid() && Config->TryGetObjectField(TEXT("session_stats"), Stats)))
    {
        TestEqual(TEXT("session_stats: frames_exported"), static_cast<int32>((*Stats)->GetNumberField(TEXT("frames_exported"))), 6);
        TestEqual(TEXT("session_stats: rows_written"), static_cast<int32>((*Stats)->GetNumberField(TEXT("rows_written"))), 4);
        TestEqual(TEXT("session_stats: rows_dropped"), static_cast<int32>((*Stats)->GetNumberField(TEXT("rows_dropped"))), 2);
    }
    return true;
}

// ----------------------------------------------------------------------------
// IMU: the cap never drops rows while writes succeed, whatever FlushInterval is
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSTakeoverImuCapLosesNothingTest,
    "RealisticSensors.WorldSubsystem.Takeover.ImuCapWithoutFailureLosesNothing",
    TestFlags)

bool FRSTakeoverImuCapLosesNothingTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = Fx.World ? Fx.World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    USensorApiSubsystem* Api = Fx.World ? Fx.World->GetSubsystem<USensorApiSubsystem>() : nullptr;
    if (!WS || !Api)
    {
        AddError(TEXT("USensorWorldSubsystem / USensorApiSubsystem missing on the transient test world."));
        return false;
    }
    const TCHAR* Session = TEXT("TakeoverImuCapNoLoss");
    DeleteSessionDir(Session);

    UIMUSensor* Imu = NewObject<UIMUSensor>(Fx.HostActor);
    Imu->GetCommonSettings().ControlMode = ESensorControlMode::World;
    Imu->FlushInterval = 0;                       // only the session end would write
    Imu->MaxBufferedRows = 2;
    Fx.HostActor->AddInstanceComponent(Imu);
    Imu->RegisterComponent();
    WS->RegisterSensor(TScriptInterface<ISensorInterface>(Imu));
    auto Tick = [&Fx](float Dt) { RealisticSensorsTests::TickWorld(Fx.World, Dt); };

    int32 Code = 0;
    FString Msg;
    if (!StartViaRpc(Api, Session, /*bForce*/ false, Code, Msg).IsValid())
    {
        AddError(FString::Printf(TEXT("session did not start: %d %s"), Code, *Msg));
        return false;
    }
    const FString Csv = Imu->GetExportBasePath() / TEXT("imu_data.csv");
    for (int32 i = 0; i < 5; ++i) { Tick(Step); }  // 5 rows through a cap of 2
    WS->StopRecording();
    TestEqual(TEXT("header + all 5 rows"), ReadLines(Csv).Num(), 6);
    return true;
}

// ----------------------------------------------------------------------------
// ControlMode cannot change while the sensor is being recorded
// ----------------------------------------------------------------------------
//
// A sensor that left a running session and came back would have missed every lifecycle
// event in between, so the change is refused (an Error, nothing changed) — for a world
// recording and for a capturing controller alike. Once nothing records it, it works.
// The host actor BEGINS PLAY here so the sensors register themselves and SetControlMode
// re-registers them, as in a running game.

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSTakeoverControlModeRefusedTest,
    "RealisticSensors.WorldSubsystem.Takeover.ControlModeChangeRefusedWhileRecording",
    TestFlags)

bool FRSTakeoverControlModeRefusedTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = Fx.World ? Fx.World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    USensorApiSubsystem* Api = Fx.World ? Fx.World->GetSubsystem<USensorApiSubsystem>() : nullptr;
    if (!WS || !Api)
    {
        AddError(TEXT("USensorWorldSubsystem / USensorApiSubsystem missing on the transient test world."));
        return false;
    }
    const TCHAR* Session = TEXT("TakeoverModeRefused");
    DeleteSessionDir(Session);
    Fx.Controller->bAutoStart = false;
    Fx.Controller->OutputPath = FString(OutputRoot) / TEXT("TakeoverModeRefusedController");

    // One sensor per base class (camera / non-camera), each recorded by the world; one
    // more driven by the controller.
    USemanticSegmentationSensor* Seg = NewObject<USemanticSegmentationSensor>(Fx.HostActor);
    Seg->GetCommonSettings().ControlMode = ESensorControlMode::World;
    Seg->ImageWidth = 64;
    Seg->ImageHeight = 64;
    Fx.HostActor->AddInstanceComponent(Seg);
    Seg->RegisterComponent();
    UIMUSensor* Imu = NewObject<UIMUSensor>(Fx.HostActor);
    Imu->GetCommonSettings().ControlMode = ESensorControlMode::World;
    Fx.HostActor->AddInstanceComponent(Imu);
    Imu->RegisterComponent();
    UIMUSensor* GroupImu = NewObject<UIMUSensor>(Fx.HostActor);
    GroupImu->GetCommonSettings().ControlMode = ESensorControlMode::Group;
    Fx.HostActor->AddInstanceComponent(GroupImu);
    GroupImu->RegisterComponent();
    Fx.HostActor->DispatchBeginPlay();
    TestEqual(TEXT("precondition: the two World sensors self-registered"), WS->GetSensorCount(), 2);

    int32 Code = 0;
    FString Msg;
    if (!StartViaRpc(Api, Session, /*bForce*/ false, Code, Msg).IsValid())
    {
        AddError(FString::Printf(TEXT("session did not start: %d %s"), Code, *Msg));
        return false;
    }
    Fx.Controller->StartCapturing();

    AddExpectedErrorPlain(TEXT("cannot change control mode while"), EAutomationExpectedErrorFlags::Contains, 3);
    Seg->SetControlMode(ESensorControlMode::Group);
    Imu->SetControlMode(ESensorControlMode::Group);
    GroupImu->SetControlMode(ESensorControlMode::World);
    TestTrue(TEXT("refused: the camera sensor stays World"),
        Seg->GetCommonSettings().ControlMode == ESensorControlMode::World);
    TestTrue(TEXT("refused: the IMU stays World"),
        Imu->GetCommonSettings().ControlMode == ESensorControlMode::World);
    TestTrue(TEXT("refused: the controller's sensor stays Group"),
        GroupImu->GetCommonSettings().ControlMode == ESensorControlMode::Group);
    TestEqual(TEXT("refused: both stay registered in the recording"), WS->GetSensorCount(), 2);

    // Nothing records them any more: the same changes go through.
    Fx.Controller->StopCapturing();
    WS->StopRecording();
    Seg->SetControlMode(ESensorControlMode::Group);
    GroupImu->SetControlMode(ESensorControlMode::World);
    TestTrue(TEXT("after the stop the camera sensor becomes Group"),
        Seg->GetCommonSettings().ControlMode == ESensorControlMode::Group);
    TestTrue(TEXT("after the stop the controller's sensor becomes World"),
        GroupImu->GetCommonSettings().ControlMode == ESensorControlMode::World);
    TestEqual(TEXT("...and the subsystem's registrations moved with them"), WS->GetSensorCount(), 2);
    return true;
}

// ----------------------------------------------------------------------------
// A sensor that LEFT the running session: final map at the leave, and no rejoin
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSTakeoverLeftSensorCannotRejoinTest,
    "RealisticSensors.WorldSubsystem.Takeover.LeftSensorCannotRejoinSession",
    TestFlags)

bool FRSTakeoverLeftSensorCannotRejoinTest::RunTest(const FString& Parameters)
{
    // What this test judges (counters, files, session state) needs no GPU; under NullRHI every readback is refused.
    RealisticSensorsTests::ExpectNullRhiReadbackRefusals(*this, /*LostDataLines: its sessions*/ 1);
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = Fx.World ? Fx.World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    USensorApiSubsystem* Api = Fx.World ? Fx.World->GetSubsystem<USensorApiSubsystem>() : nullptr;
    if (!WS || !Api)
    {
        AddError(TEXT("USensorWorldSubsystem / USensorApiSubsystem missing on the transient test world."));
        return false;
    }
    const TCHAR* SessionA = TEXT("TakeoverLeftA");
    const TCHAR* SessionB = TEXT("TakeoverLeftB");
    DeleteSessionDir(SessionA);
    DeleteSessionDir(SessionB);

    SpawnSegSubject(Fx.World, TEXT("Survivor"), /*bMovable*/ true);
    USemanticSegmentationSensor* Seg = AddSegSensor(Fx);
    auto Tick = [&Fx](float Dt) { RealisticSensorsTests::TickWorld(Fx.World, Dt); };

    int32 Code = 0;
    FString Msg;
    if (!StartViaRpc(Api, SessionA, /*bForce*/ false, Code, Msg).IsValid() || !Seg->IsInitialized())
    {
        AddError(FString::Printf(TEXT("session A did not start with an initialized seg sensor: %d %s"), Code, *Msg));
        WS->StopRecording();
        return false;
    }
    const FString MapA = Seg->GetExportBasePath() / TEXT("instance_map.json");

    Seg->GetCommonSettings().ControlMode = ESensorControlMode::Group;     // render-free seam
    Tick(Step); Tick(Step);                                               // frames 0..1
    Seg->GetCommonSettings().ControlMode = ESensorControlMode::World;

    // Leaving mid-session: A's map is final, closed at the leave frame.
    WS->UnregisterSensor(TScriptInterface<ISensorInterface>(Seg));
    {
        const FMapChecker C{ *this, TEXT("A after leave") };
        const TSharedPtr<FJsonObject> Map = ReadJsonFile(MapA);
        C.Period(Map, TEXT("Survivor"), 0, 2, TEXT(""));
        C.Tracked(Map, TEXT("Survivor"), 0, 1);
    }

    // ...and it cannot come back into the same session: registered again it is a member, for the
    // NEXT session — this one neither takes it in nor writes for it.
    const FString Final = ReadText(MapA);
    const TScriptInterface<ISensorInterface> SegIf(Seg);
    AddExpectedMessagePlain(TEXT("left the running recording session"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    WS->RegisterSensor(SegIf);
    TestEqual(TEXT("it is a member again"), WS->GetSensorCount(), 1);
    TestFalse(TEXT("...outside the session it left"), WS->GetCaptureDriver().IsSessionSensor(SegIf));
    Tick(Step);                                                            // session A's frame 2, without it
    TestEqual(TEXT("...and A's final map is untouched"), ReadText(MapA), Final);

    // What this pins: a member registered OUTSIDE the session must not write the closed session's
    // folder — here, when a labelled actor appears and is destroyed and the dispatch reaches the
    // sensor. (It holds while nothing reopens the sensor's records: nothing in the plugin
    // initializes a member outside the running session; the next session's begin does.)
    AStaticMeshActor* Passer = SpawnSegSubject(Fx.World, TEXT("Passer"), /*bMovable*/ true);
    Tick(Step);                                                            // the late-spawn rescan, frame 3
    TestEqual(TEXT("a spawn while it is registered outside the session leaves A's map untouched"), ReadText(MapA), Final);
    Passer->Destroy();
    Tick(Step);                                                            // the destroy dispatch, frame 4
    TestEqual(TEXT("...and so does a destroy"), ReadText(MapA), Final);
    TestFalse(TEXT("...the passer is in none of A's records"), Final.Contains(TEXT("Passer")) || ReadText(MapA).Contains(TEXT("Passer")));

    // The next session takes it as any member — nothing registers it in between.
    WS->StopRecording();
    TestEqual(TEXT("A's stop leaves the final map as the leave wrote it"), ReadText(MapA), Final);
    if (!StartViaRpc(Api, SessionB, /*bForce*/ false, Code, Msg).IsValid())
    {
        AddError(FString::Printf(TEXT("session B did not start: %d %s"), Code, *Msg));
        return false;
    }
    TestEqual(TEXT("still one member"), WS->GetSensorCount(), 1);
    TestTrue(TEXT("the next session takes it"), WS->GetCaptureDriver().IsSessionSensor(SegIf));
    TestTrue(TEXT("...into its own folder"), Seg->GetExportBasePath() / TEXT("instance_map.json") != MapA);
    WS->StopRecording();
    return true;
}

// ----------------------------------------------------------------------------
// Leaving is recognised whatever the ControlMode says now (detach_sensor sets Manual first)
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSTakeoverLeaveInManualModeTest,
    "RealisticSensors.WorldSubsystem.Takeover.LeaveAfterModeSetToManualFinalisesMap",
    TestFlags)

bool FRSTakeoverLeaveInManualModeTest::RunTest(const FString& Parameters)
{
    // What this test judges (counters, files, session state) needs no GPU; under NullRHI every readback is refused.
    RealisticSensorsTests::ExpectNullRhiReadbackRefusals(*this, /*LostDataLines: its sessions*/ 1);
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = Fx.World ? Fx.World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    USensorApiSubsystem* Api = Fx.World ? Fx.World->GetSubsystem<USensorApiSubsystem>() : nullptr;
    if (!WS || !Api)
    {
        AddError(TEXT("USensorWorldSubsystem / USensorApiSubsystem missing on the transient test world."));
        return false;
    }
    const TCHAR* Session = TEXT("TakeoverLeaveManual");
    DeleteSessionDir(Session);

    SpawnSegSubject(Fx.World, TEXT("Survivor"), /*bMovable*/ false);
    USemanticSegmentationSensor* Seg = AddSegSensor(Fx);
    auto Tick = [&Fx](float Dt) { RealisticSensorsTests::TickWorld(Fx.World, Dt); };

    int32 Code = 0;
    FString Msg;
    if (!StartViaRpc(Api, Session, /*bForce*/ false, Code, Msg).IsValid() || !Seg->IsInitialized())
    {
        AddError(FString::Printf(TEXT("session did not start with an initialized seg sensor: %d %s"), Code, *Msg));
        WS->StopRecording();
        return false;
    }
    const FString MapPath = Seg->GetExportBasePath() / TEXT("instance_map.json");
    Seg->GetCommonSettings().ControlMode = ESensorControlMode::Group;     // render-free seam
    Tick(Step); Tick(Step); Tick(Step);                                   // frames 0..2

    // detach_sensor's order: the mode goes to Manual, THEN the sensor is unregistered.
    Seg->GetCommonSettings().ControlMode = ESensorControlMode::Manual;
    WS->UnregisterSensor(TScriptInterface<ISensorInterface>(Seg));
    {
        const FMapChecker C{ *this, TEXT("after leave") };
        C.Period(ReadJsonFile(MapPath), TEXT("Survivor"), 0, 3, TEXT(""));
    }
    WS->StopRecording();
    return true;
}

// ----------------------------------------------------------------------------
// IMU: a sensor replaced under the same name mid-session appends to the session's file
// ----------------------------------------------------------------------------
//
// Two LIVE sensors never share a folder: a host is its RS_Name or full FName, a sensor its full
// component name. The one way two sensors write one CSV in a session
// is a replacement: detach a sensor, then attach a new one under the same name on the same host
// (once GC has freed the FName; here the old component is renamed away to stand in for that).
// The replacement must not truncate what the session already wrote (FFileSink::ClaimTableFile).

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSTakeoverImuSharedPathTest,
    "RealisticSensors.WorldSubsystem.Takeover.ImuReplacedSameNameAppendsMidSession",
    TestFlags)

bool FRSTakeoverImuSharedPathTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = Fx.World ? Fx.World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    USensorApiSubsystem* Api = Fx.World ? Fx.World->GetSubsystem<USensorApiSubsystem>() : nullptr;
    if (!WS || !Api)
    {
        AddError(TEXT("USensorWorldSubsystem / USensorApiSubsystem missing on the transient test world."));
        return false;
    }
    const TCHAR* Session = TEXT("TakeoverImuShared");
    DeleteSessionDir(Session);

    auto AddImu = [&Fx, WS]()
    {
        UIMUSensor* Imu = NewObject<UIMUSensor>(Fx.HostActor, FName(TEXT("SharedImu")));
        Imu->GetCommonSettings().ControlMode = ESensorControlMode::World;
        Imu->FlushInterval = 1;
        Fx.HostActor->AddInstanceComponent(Imu);
        Imu->RegisterComponent();
        WS->RegisterSensor(TScriptInterface<ISensorInterface>(Imu));
        return Imu;
    };
    UIMUSensor* First = AddImu();
    auto Tick = [&Fx](float Dt) { RealisticSensorsTests::TickWorld(Fx.World, Dt); };

    int32 Code = 0;
    FString Msg;
    if (!StartViaRpc(Api, Session, /*bForce*/ false, Code, Msg).IsValid())
    {
        AddError(FString::Printf(TEXT("session did not start: %d %s"), Code, *Msg));
        return false;
    }
    const FString Csv = First->GetExportBasePath() / TEXT("imu_data.csv");
    Tick(Step);                                   // First: header + 1 row
    TestEqual(TEXT("precondition: header + 1 row"), ReadLines(Csv).Num(), 2);

    // detach_sensor's path: Manual, then destroyed (which unregisters it from the session).
    First->GetCommonSettings().ControlMode = ESensorControlMode::Manual;
    WS->UnregisterSensor(TScriptInterface<ISensorInterface>(First));
    First->DestroyComponent();
    First->Rename(*MakeUniqueObjectName(Fx.HostActor, UIMUSensor::StaticClass(), TEXT("SharedImu_Detached")).ToString());

    UIMUSensor* Second = AddImu();                // attached mid-session under the same name
    TestEqual(TEXT("precondition: the replacement writes the same file"),
        Second->GetExportBasePath() / TEXT("imu_data.csv"), Csv);
    Tick(Step);                                   // Second: one row
    WS->StopRecording();

    const TArray<FString> Lines = ReadLines(Csv);
    if (TestEqual(TEXT("the replacement appended: one header, 2 rows"), Lines.Num(), 3))
    {
        TestEqual(TEXT("...and only one header"),
            Lines.FilterByPredicate([](const FString& L) { return L == ImuHeader; }).Num(), 1);
    }
    return true;
}

// ----------------------------------------------------------------------------
// configure_sensor cannot re-route a sensor
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSTakeoverConfigureRoutingRejectedTest,
    "RealisticSensors.WorldSubsystem.Takeover.ConfigureSensorRejectsRoutingKeys",
    TestFlags)

bool FRSTakeoverConfigureRoutingRejectedTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    USensorApiSubsystem* Api = Fx.World ? Fx.World->GetSubsystem<USensorApiSubsystem>() : nullptr;
    if (!Api)
    {
        AddError(TEXT("USensorApiSubsystem missing on the transient test world."));
        return false;
    }
    UIMUSensor* Imu = NewObject<UIMUSensor>(Fx.HostActor);
    Imu->GetCommonSettings().ControlMode = ESensorControlMode::World;
    Imu->FlushInterval = 5;
    Fx.HostActor->AddInstanceComponent(Imu);
    Imu->RegisterComponent();
    const FString SensorId = FString::Printf(TEXT("%s::%s"), *Fx.HostActor->GetName(), *Imu->GetName());

    for (const TCHAR* Key : { TEXT("CommonSettings.ControlMode"), TEXT("CommonSettings.TargetController") })
    {
        TSharedPtr<FJsonObject> Config = MakeShared<FJsonObject>();
        Config->SetNumberField(TEXT("FlushInterval"), 7);   // a legal key alongside: not applied either
        Config->SetStringField(Key, TEXT("Group"));
        TSharedPtr<FJsonObject> P = MakeShared<FJsonObject>();
        P->SetStringField(TEXT("sensor_id"), SensorId);
        P->SetObjectField(TEXT("config"), Config);
        int32 Code = 0;
        FString Msg;
        const TSharedPtr<FJsonObject> R = Api->InvokeMethod(TEXT("configure_sensor"), P, Code, Msg);
        TestFalse(FString::Printf(TEXT("%s: refused"), Key), R.IsValid());
        TestEqual(FString::Printf(TEXT("%s: -32602"), Key), Code, -32602);
        TestTrue(FString::Printf(TEXT("%s: the message names SetControlMode (%s)"), Key, *Msg),
            Msg.Contains(TEXT("SetControlMode")) && Msg.Contains(Key));
    }
    TestTrue(TEXT("the mode is unchanged"), Imu->GetCommonSettings().ControlMode == ESensorControlMode::World);
    TestEqual(TEXT("nothing else in the rejected config was applied"), Imu->FlushInterval, 5);
    return true;
}

// ----------------------------------------------------------------------------
// A controller capture is a session: an initialized sensor switched to Group gets a map
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSTakeoverControllerCaptureMapTest,
    "RealisticSensors.WorldSubsystem.Takeover.ControllerCaptureOpensSessionForInitializedSensor",
    TestFlags)

bool FRSTakeoverControllerCaptureMapTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = Fx.World ? Fx.World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    USensorApiSubsystem* Api = Fx.World ? Fx.World->GetSubsystem<USensorApiSubsystem>() : nullptr;
    if (!WS || !Api)
    {
        AddError(TEXT("USensorWorldSubsystem / USensorApiSubsystem missing on the transient test world."));
        return false;
    }
    const TCHAR* Session = TEXT("TakeoverCtrlCapture");
    DeleteSessionDir(Session);
    DeleteSessionDir(TEXT("TakeoverCtrlCaptureController"));
    Fx.Controller->bAutoStart = false;
    Fx.Controller->OutputPath = FString(OutputRoot) / TEXT("TakeoverCtrlCaptureController");

    SpawnSegSubject(Fx.World, TEXT("Survivor"), /*bMovable*/ false);
    USemanticSegmentationSensor* Seg = NewObject<USemanticSegmentationSensor>(Fx.HostActor);
    Seg->GetCommonSettings().ControlMode = ESensorControlMode::World;
    Seg->Config.bEnableInstanceOutput = true;
    Seg->ImageWidth = 64;
    Seg->ImageHeight = 64;
    Fx.HostActor->AddInstanceComponent(Seg);
    Seg->RegisterComponent();
    Fx.HostActor->DispatchBeginPlay();

    int32 Code = 0;
    FString Msg;
    if (!StartViaRpc(Api, Session, /*bForce*/ false, Code, Msg).IsValid() || !Seg->IsInitialized())
    {
        AddError(FString::Printf(TEXT("session did not start with an initialized seg sensor: %d %s"), Code, *Msg));
        WS->StopRecording();
        return false;
    }
    WS->StopRecording();                          // the world session ends; records closed

    Fx.Controller->StartCapturing();
    Seg->SetControlMode(ESensorControlMode::Group);   // allowed: nothing records it now
    const FString GroupDir = Seg->GetExportBasePath();
    TestTrue(TEXT("the sensor now writes into the controller's folder"),
        GroupDir.Contains(TEXT("TakeoverCtrlCaptureController")));
    {
        const FMapChecker C{ *this, TEXT("controller session") };
        const TSharedPtr<FJsonObject> Map = ReadJsonFile(GroupDir / TEXT("instance_map.json"));
        C.Period(Map, TEXT("Survivor"), 0, Open, TEXT(""));
        C.Consistent(Map);
    }
    Fx.Controller->StopCapturing();
    return true;
}

// ----------------------------------------------------------------------------
// World mode: a lifecycle event's map write is DEFERRED to the tick flush, and a capture
// flushes it first
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSTakeoverDeferredMapFlushTest,
    "RealisticSensors.WorldSubsystem.Takeover.DeferredMapWriteFlushedByTickAndCapture",
    TestFlags)

bool FRSTakeoverDeferredMapFlushTest::RunTest(const FString& Parameters)
{
    // What this test judges (counters, files, session state) needs no GPU; under NullRHI every readback is refused.
    RealisticSensorsTests::ExpectNullRhiReadbackRefusals(*this, /*LostDataLines: its sessions*/ 1);
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = Fx.World ? Fx.World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    USensorApiSubsystem* Api = Fx.World ? Fx.World->GetSubsystem<USensorApiSubsystem>() : nullptr;
    if (!WS || !Api)
    {
        AddError(TEXT("USensorWorldSubsystem / USensorApiSubsystem missing on the transient test world."));
        return false;
    }
    const TCHAR* Session = TEXT("TakeoverDeferred");
    DeleteSessionDir(Session);

    USemanticSegmentationSensor* Seg = AddSegSensor(Fx);
    auto Tick = [&Fx](float Dt) { RealisticSensorsTests::TickWorld(Fx.World, Dt); };

    int32 Code = 0;
    FString Msg;
    if (!StartViaRpc(Api, Session, /*bForce*/ false, Code, Msg, TEXT("Manual")).IsValid() || !Seg->IsInitialized())
    {
        AddError(FString::Printf(TEXT("session did not start with an initialized seg sensor: %d %s"), Code, *Msg));
        WS->StopRecording();
        return false;
    }
    const FString MapPath = Seg->GetExportBasePath() / TEXT("instance_map.json");
    auto Has = [this, &MapPath](const TCHAR* Name)
    {
        const TSharedPtr<FJsonObject> Map = ReadJsonFile(MapPath);
        TestTrue(FString::Printf(TEXT("the map is readable (looking for %s)"), Name), Map.IsValid());
        return FindActor(Map, Name) != nullptr;
    };

    // (1) the capture-start flush
    Seg->RegisterInstanceActor(SpawnSegSubject(Fx.World, TEXT("CaptureFlushed"), /*bMovable*/ false));
    TestFalse(TEXT("World mode: the event's write is deferred, not immediate"), Has(TEXT("CaptureFlushed")));
    Seg->GetCommonSettings().ControlMode = ESensorControlMode::Group;     // render-free seam
    int64 Frame = 0;
    TArray<FSensorCaptureReport> Report;
    bool bFlushed = false;
    double FlushMs = 0.0;
    FString Error;
    TestTrue(TEXT("the manual capture ran"), WS->CaptureManual(Frame, Report, bFlushed, FlushMs, Error));
    TestTrue(TEXT("a capture writes pending metadata BEFORE it captures"), Has(TEXT("CaptureFlushed")));
    Seg->GetCommonSettings().ControlMode = ESensorControlMode::World;

    // (2) the tick flush
    Seg->RegisterInstanceActor(SpawnSegSubject(Fx.World, TEXT("TickFlushed"), /*bMovable*/ false));
    TestFalse(TEXT("deferred again"), Has(TEXT("TickFlushed")));
    Seg->GetCommonSettings().ControlMode = ESensorControlMode::Group;
    Tick(Step);
    TestTrue(TEXT("the world tick writes it"), Has(TEXT("TickFlushed")));
    Seg->GetCommonSettings().ControlMode = ESensorControlMode::World;

    WS->StopRecording();
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
