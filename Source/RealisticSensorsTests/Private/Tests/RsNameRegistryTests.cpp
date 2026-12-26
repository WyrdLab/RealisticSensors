// RsNameRegistryTests.cpp
#include "Misc/AutomationTest.h"
#include "Api/SensorApiSubsystem.h"
#include "Core/RsNameRegistry.h"
#include "Core/RsNameLedger.h"
#include "Core/SensorExportUtils.h"
#include "Core/SensorFileSink.h"
#include "Core/SensorMetadata.h"
#include "Core/SensorSink.h"
#include "CameraSensors/CameraSensorBase.h"
#include "Control/PropertyTrackerActor.h"
#include "Control/SensorCaptureDriver.h"   // FSensorExportClaims::FolderKey
#include "Control/SensorController.h"
#include "Control/SensorWorldSubsystem.h"
#include "Control/ThermalWorldSubsystem.h"
#include "Components/StaticMeshComponent.h"
#include "Core/SensorInterfaceUtils.h"
#include "HAL/FileManager.h"
#include "Interfaces/IPluginManager.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Engine/StaticMeshActor.h"
#include "Thermal/MaterialThermal.h"
#include "Thermal/ThermalLevelKeys.h"
#include "Thermal/ThermalLevelRegistry.h"
#include "Utilities/RsActorNames.h"
#include "../ActorNameTestHelpers.h"
#include "../TestEndPlayNameWriter.h"
#include "../TestSensor.h"
#include "../TestSensorHost.h"
#include "../TestWorldHelpers.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    using namespace RsNameTestHelpers;
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    /** A write as a test makes one: one namespace unless a test says otherwise. */
    FRsNameWrite TestWrite(ERsNameWriter Writer, ERsNameOwner Owner, uint64 Key = 0,
        const TCHAR* Namespace = TEXT("folder|names-test"))
    {
        FRsNameWrite Write;
        Write.Writer = Writer;
        Write.Owner = Owner;
        Write.SessionKey = Key;
        Write.Namespace = Namespace;
        return Write;
    }

    const FRsNameLedgerObject* ObjectOf(const FRsNameLedger& Ledger, const AActor* Actor)
    {
        const FString Path = Actor->GetPathName();
        return Ledger.GetObjects().FindByPredicate([&Path](const FRsNameLedgerObject& O) { return O.Path == Path; });
    }
    FString EntriesOf(const FRsNameLedgerObject* O)   // "tracked_actor/world:Tower|…" in write order
    {
        if (!O) { return TEXT("<none>"); }
        TArray<FString> Out;
        for (const FRsNameLedgerEntry& E : O->Entries)
        {
            Out.Add(FString::Printf(TEXT("%s/%s:%s"), FRsNameRegistry::WriterKey(E.Writer), FRsNameRegistry::OwnerKey(E.Owner), *E.Name));
        }
        return FString::Join(Out, TEXT("|"));
    }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRsNamesRegistryNameRuleTest,
    "RealisticSensors.Names.Registry.BothDoorsGiveTheExportName", TestFlags)

bool FRsNamesRegistryNameRuleTest::RunTest(const FString& Parameters)
{
    FGameLevel Lv;
    // The unsafe RS_Name falls back to the FName with ONE Error for the actor, however many reads
    // (FSensorExportUtils::GetRsActorName warns once per actor).
    AddExpectedErrorPlain(TEXT("not a safe folder name"), EAutomationExpectedErrorFlags::Contains, 1);
    AActor* Named    = SpawnActor(Lv.World, TEXT("N_Tower"), TEXT("Tower"), { TEXT("RS_Name:Tower") });
    AActor* Untagged = SpawnActor(Lv.World, TEXT("N_Shed"),  TEXT("Shed"));
    AActor* Unsafe   = SpawnActor(Lv.World, TEXT("N_Bad"),   TEXT("Bad"),   { TEXT("RS_Name:a/b") });
    AActor* Multi    = SpawnActor(Lv.World, TEXT("N_Two"),   TEXT("Two"),   { TEXT("RS_Name:First"), TEXT("RS_Name:Second") });

    const FRsNameWrite Write = TestWrite(ERsNameWriter::TrackedActor, ERsNameOwner::World);
    struct FCase { AActor* Actor; const TCHAR* Want; };
    for (const FCase& C : { FCase{ Named, TEXT("Tower") }, FCase{ Untagged, TEXT("N_Shed") },
                            FCase{ Unsafe, TEXT("N_Bad") }, FCase{ Multi, TEXT("First") } })
    {
        TestEqualSensitive(FString::Printf(TEXT("%s: writing"), C.Want), FRsNameRegistry::NameForWriting(C.Actor, Write), FString(C.Want));
        TestEqualSensitive(FString::Printf(TEXT("%s: lookup"), C.Want), FRsNameRegistry::NameForLookup(C.Actor), FString(C.Want));
    }
    TestEqualSensitive(TEXT("a null actor"), FRsNameRegistry::NameForLookup(nullptr), FString(TEXT("Unknown")));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRsNamesRegistryKeysTest,
    "RealisticSensors.Names.Registry.WriterAndOwnerKeys", TestFlags)

bool FRsNamesRegistryKeysTest::RunTest(const FString& Parameters)
{
    const TCHAR* Want[] = { TEXT("sensor_host"), TEXT("tracked_actor"), TEXT("property_tracker"),
                            TEXT("segmentation_instance"), TEXT("thermal_stencil") };
    static_assert(UE_ARRAY_COUNT(Want) == static_cast<int32>(ERsNameWriter::Count), "one key per writer");
    for (int32 i = 0; i < static_cast<int32>(ERsNameWriter::Count); ++i)
    {
        TestEqualSensitive(FString::Printf(TEXT("writer %d"), i), FString(FRsNameRegistry::WriterKey(static_cast<ERsNameWriter>(i))), FString(Want[i]));
    }
    TestEqualSensitive(TEXT("world"), FString(FRsNameRegistry::OwnerKey(ERsNameOwner::World)), FString(TEXT("world")));
    TestEqualSensitive(TEXT("controller"), FString(FRsNameRegistry::OwnerKey(ERsNameOwner::Controller)), FString(TEXT("controller")));
    TestEqualSensitive(TEXT("manual"), FString(FRsNameRegistry::OwnerKey(ERsNameOwner::Manual)), FString(TEXT("manual")));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRsNamesRegistryOwnerTest,
    "RealisticSensors.Names.Registry.OwnerOfAWrite", TestFlags)

bool FRsNamesRegistryOwnerTest::RunTest(const FString& Parameters)
{
    FGameLevel Lv;
    USensorWorldSubsystem* WS = Lv.World->GetSubsystem<USensorWorldSubsystem>();
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    WS->Sinks = { FName(RS::FileSinkName) };
    Lv.InitializeForPlay();
    Lv.BeginPlay();
    const ISensorCaptureDriverOwner* WorldOwner = WS;

    const FRsNameWrite Manual = FRsNameRegistry::WriteBySensor(ERsNameWriter::SensorHost, nullptr);
    TestTrue(TEXT("no sensor, no driver: Manual, key 0, nobody"),
        Manual.Owner == ERsNameOwner::Manual && Manual.SessionKey == 0 && Manual.By == nullptr);

    const FRsNameWrite Idle = FRsNameRegistry::WriteBy(ERsNameWriter::TrackedActor, WS->GetCaptureDriver(), *WS);
    TestTrue(TEXT("the world's driver with no session: World, key 0, the world recorder"),
        Idle.Owner == ERsNameOwner::World && Idle.SessionKey == 0 && Idle.By == WorldOwner);

    TestTrue(TEXT("the session started"), StartManual(WS, TEXT("Names_OwnerOfAWrite")));
    const FRsNameWrite Running = FRsNameRegistry::WriteBy(ERsNameWriter::TrackedActor, WS->GetCaptureDriver(), *WS);
    TestTrue(TEXT("a running world session: World, its key"),
        Running.Owner == ERsNameOwner::World && Running.SessionKey == WS->GetCaptureDriver().GetSessionKey() && Running.SessionKey != 0);
    TestEqualSensitive(TEXT("...in the session root's namespace"), Running.Namespace,
        FSensorExportClaims::FolderKey(WS->GetCaptureDriver().GetSessionRoot()));
    WS->StopRecording();
    DeleteSession(TEXT("Names_OwnerOfAWrite"));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRsNamesRegistryWriteBySensorTest,
    "RealisticSensors.Names.Registry.WriteBySensorFollowsTheSession", TestFlags)

bool FRsNamesRegistryWriteBySensorTest::RunTest(const FString& Parameters)
{
    // A World sensor's write: in its own folder under no session's key while no session holds it;
    // the running world session's key, root and owner once that session holds it.
    FGameLevel Lv;
    USensorWorldSubsystem* WS = Lv.World->GetSubsystem<USensorWorldSubsystem>();
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    WS->Sinks = { FName(RS::FileSinkName) };
    UThermalSensor* Thermal = MakeThermalRig(Lv.World, TEXT("WBS_Rig"), ESensorControlMode::World, EThermalSourceMode::Material);
    Lv.InitializeForPlay();
    WS->RegisterSensor(TScriptInterface<ISensorInterface>(Thermal));
    const ISensorCaptureDriverOwner* WorldOwner = WS;

    const FRsNameWrite Idle = FRsNameRegistry::WriteBySensor(ERsNameWriter::SensorHost, Thermal);
    TestTrue(TEXT("no session: World (its mode's owner), key 0, nobody"),
        Idle.Owner == ERsNameOwner::World && Idle.SessionKey == 0 && Idle.By == nullptr);
    TestEqualSensitive(TEXT("...in its own folder's namespace"), Idle.Namespace,
        FSensorExportClaims::FolderKey(Thermal->GetExportBasePath()));

    TestTrue(TEXT("the session started"), StartManual(WS, TEXT("Names_WriteBySensor")));
    if (!TestTrue(TEXT("precondition: the world session holds the sensor"), WS->GetCaptureDriver().HoldsInRunningSession(Thermal)))
    {
        WS->StopRecording();
        DeleteSession(TEXT("Names_WriteBySensor"));
        return false;
    }
    const FRsNameWrite Held = FRsNameRegistry::WriteBySensor(ERsNameWriter::SensorHost, Thermal);
    TestTrue(TEXT("a running world session holds it: World, the session's key, the world recorder"),
        Held.Owner == ERsNameOwner::World && Held.SessionKey == WS->GetCaptureDriver().GetSessionKey()
        && Held.SessionKey != 0 && Held.By == WorldOwner);
    TestEqualSensitive(TEXT("...in the session root's namespace"), Held.Namespace,
        FSensorExportClaims::FolderKey(WS->GetCaptureDriver().GetSessionRoot()));
    WS->StopRecording();
    DeleteSession(TEXT("Names_WriteBySensor"));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRsNamesLedgerRecordsTest,
    "RealisticSensors.Names.Ledger.AWriteIsRecordedOnce", TestFlags)

bool FRsNamesLedgerRecordsTest::RunTest(const FString& Parameters)
{
    FGameLevel Lv;
    USensorWorldSubsystem* WS = Lv.World->GetSubsystem<USensorWorldSubsystem>();
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    WS->Sinks = { FName(RS::FileSinkName) };
    AActor* Tower = SpawnActor(Lv.World, TEXT("L_Tower"), TEXT("Tower"), { TEXT("RS_Track"), TEXT("RS_Name:Tower") });
    AActor* Shed  = SpawnActor(Lv.World, TEXT("L_Shed"),  TEXT("Shed"),  { TEXT("RS_Track") });
    Lv.InitializeForPlay();
    Lv.BeginPlay();
    TestTrue(TEXT("the session started"), StartManual(WS, TEXT("Names_LedgerRecords")));

    int64 Frame = 0; TArray<FSensorCaptureReport> Report; bool bFlushed = false; double FlushMs = 0.0; FString Error;
    for (int32 i = 0; i < 3; ++i)
    {
        TestTrue(TEXT("a capture ran"), WS->CaptureManual(Frame, Report, bFlushed, FlushMs, Error));
    }
    const FRsNameLedger& Ledger = WS->GetNameLedger();
    TestEqualSensitive(TEXT("the named actor: one entry for three captures"), EntriesOf(ObjectOf(Ledger, Tower)), FString(TEXT("tracked_actor/world:Tower")));
    TestEqualSensitive(TEXT("the untagged one, under its internal name"), EntriesOf(ObjectOf(Ledger, Shed)), FString(TEXT("tracked_actor/world:L_Shed")));
    const FRsNameLedgerObject* ShedObject = ObjectOf(Ledger, Shed);
    TestTrue(TEXT("...and its entry was written unnamed: untagged"), ShedObject && ShedObject->Entries.Num() == 1
        && ShedObject->Entries[0].bUnnamed && ShedObject->Entries[0].Problems == TEXT("untagged"));
    const FRsNameLedgerObject* TowerObject = ObjectOf(Ledger, Tower);
    TestTrue(TEXT("...in the session root's namespace"), TowerObject && TowerObject->Entries.Num() == 1
        && TowerObject->Entries[0].Namespace == WS->GetCaptureDriver().GetNameNamespace());
    TestEqual(TEXT("the paths were built once per object, not per capture"), Ledger.GetSlowPathCount(), 2);

    WS->StopRecording();
    DeleteSession(TEXT("Names_LedgerRecords"));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRsNamesLedgerOverlapTest,
    "RealisticSensors.Names.Ledger.SharedOnlyWhileBothExist", TestFlags)

bool FRsNamesLedgerOverlapTest::RunTest(const FString& Parameters)
{
    FGameLevel Lv;
    USensorWorldSubsystem* WS = Lv.World->GetSubsystem<USensorWorldSubsystem>();
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    Lv.InitializeForPlay();
    Lv.BeginPlay();
    const FRsNameWrite Write = TestWrite(ERsNameWriter::TrackedActor, ERsNameOwner::World);

    // A respawn: the first is destroyed before the second is written under the same name.
    AActor* Old = SpawnActor(Lv.World, TEXT("O_Car1"), TEXT("Car1"), { TEXT("RS_Name:Car") });
    FRsNameRegistry::NameForWriting(Old, Write);
    Old->Destroy();
    AActor* New = SpawnActor(Lv.World, TEXT("O_Car2"), TEXT("Car2"), { TEXT("RS_Name:Car") });
    FRsNameRegistry::NameForWriting(New, Write);
    TestEqual(TEXT("a name passed on, with no overlap, is not shared"), WS->GetNameLedger().CountSharedNames(), 0);

    // Two that exist at once, in another namespace each: not shared (Q-C).
    AActor* C = SpawnActor(Lv.World, TEXT("O_BusC"), TEXT("BusC"), { TEXT("RS_Name:Bus") });
    AActor* D = SpawnActor(Lv.World, TEXT("O_BusD"), TEXT("BusD"), { TEXT("RS_Name:Bus") });
    FRsNameRegistry::NameForWriting(C, TestWrite(ERsNameWriter::SensorHost, ERsNameOwner::Controller, 0, TEXT("folder|root-c")));
    FRsNameRegistry::NameForWriting(D, TestWrite(ERsNameWriter::SensorHost, ERsNameOwner::Controller, 0, TEXT("folder|root-d")));
    TestEqual(TEXT("one name in two namespaces is not shared"), WS->GetNameLedger().CountSharedNames(), 0);

    // Two that exist at once, in one namespace: shared, and ONE live Error per name — for Van, for the
    // two names a sink spells alike below (keyed by the second's name, Drone_1, and by the spelling in
    // the sink's namespace), for two names a sink spells as one bare token, and for an unrelated pair
    // under that token.
    AddExpectedErrorPlain(TEXT("are both written under the name"), EAutomationExpectedErrorFlags::Contains, 4);
    AActor* A = SpawnActor(Lv.World, TEXT("O_VanA"), TEXT("VanA"), { TEXT("RS_Name:Van") });
    AActor* B = SpawnActor(Lv.World, TEXT("O_VanB"), TEXT("VanB"), { TEXT("RS_Name:van") });
    FRsNameRegistry::NameForWriting(A, Write);
    FRsNameRegistry::NameForWriting(B, Write);
    TestEqual(TEXT("two written while both exist, case ignored: shared"), WS->GetNameLedger().CountSharedNames(), 1);

    // In a name-addressed sink's namespace, names are compared as the sink spells them (section 0 of
    // the plan, the sink's spelling): two names it spells alike are one name there...
    auto SinkWrite = [](const TCHAR* Root, const TCHAR* SpelledHost)
    {
        FRsNameWrite W = TestWrite(ERsNameWriter::SensorHost, ERsNameOwner::Controller, 0, Root);
        W.AddressSinks.Add({ FName(TEXT("topic")), SpelledHost });
        return W;
    };
    AActor* E = SpawnActor(Lv.World, TEXT("O_DroneE"), TEXT("DroneE"), { TEXT("RS_Name:Drone-1") });
    AActor* F = SpawnActor(Lv.World, TEXT("O_DroneF"), TEXT("DroneF"), { TEXT("RS_Name:Drone_1") });
    FRsNameRegistry::NameForWriting(E, SinkWrite(TEXT("folder|root-e"), TEXT("/topic/Drone_1/Sensor")));
    FRsNameRegistry::NameForWriting(F, SinkWrite(TEXT("folder|root-f"), TEXT("/topic/Drone_1/Sensor")));
    TestEqual(TEXT("two names a sink spells alike, in its namespace: shared"), WS->GetNameLedger().CountSharedNames(), 2);

    // A third object under that spelling, named like the first: no Error was logged for its NAME
    // (Drone-1), and none is for it — the spelling's Error said the group. One shared name still.
    AActor* E2 = SpawnActor(Lv.World, TEXT("O_DroneE2"), TEXT("DroneE2"), { TEXT("RS_Name:Drone-1") });
    FRsNameRegistry::NameForWriting(E2, SinkWrite(TEXT("folder|root-e2"), TEXT("/topic/Drone_1/Sensor")));
    TestEqual(TEXT("a third under the spelling: no second Error, the same shared name"), WS->GetNameLedger().CountSharedNames(), 2);

    // ...and two names it spells apart are two.
    AActor* G = SpawnActor(Lv.World, TEXT("O_TruckG"), TEXT("TruckG"), { TEXT("RS_Name:Truck-1") });
    AActor* H = SpawnActor(Lv.World, TEXT("O_TruckH"), TEXT("TruckH"), { TEXT("RS_Name:Truck_2") });
    FRsNameRegistry::NameForWriting(G, SinkWrite(TEXT("folder|root-g"), TEXT("/topic/Truck_1/Sensor")));
    FRsNameRegistry::NameForWriting(H, SinkWrite(TEXT("folder|root-h"), TEXT("/topic/Truck_2/Sensor")));
    TestEqual(TEXT("two names a sink spells apart: not shared"), WS->GetNameLedger().CountSharedNames(), 2);

    // A sink that spells a host as a bare token: the spelling's Error is keyed in the sink's
    // namespace, so it does not stand for an unrelated pair written under that token as a NAME.
    AActor* J = SpawnActor(Lv.World, TEXT("O_MotoJ"), TEXT("MotoJ"), { TEXT("RS_Name:Moto-1") });
    AActor* K = SpawnActor(Lv.World, TEXT("O_MotoK"), TEXT("MotoK"), { TEXT("RS_Name:Moto.1") });
    FRsNameRegistry::NameForWriting(J, SinkWrite(TEXT("folder|root-j"), TEXT("Moto_1")));
    FRsNameRegistry::NameForWriting(K, SinkWrite(TEXT("folder|root-k"), TEXT("Moto_1")));
    AActor* L = SpawnActor(Lv.World, TEXT("O_MotoL"), TEXT("MotoL"), { TEXT("RS_Name:Moto_1") });
    AActor* M = SpawnActor(Lv.World, TEXT("O_MotoM"), TEXT("MotoM"), { TEXT("RS_Name:Moto_1") });
    FRsNameRegistry::NameForWriting(L, Write);
    FRsNameRegistry::NameForWriting(M, Write);
    TestEqual(TEXT("the bare-token pair and the unrelated pair: two more shared names, each with its Error"),
        WS->GetNameLedger().CountSharedNames(), 4);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRsNamesLedgerDestroyedTest,
    "RealisticSensors.Names.Ledger.DestroyedActorsLastWritesDoNotRevive", TestFlags)

bool FRsNamesLedgerDestroyedTest::RunTest(const FString& Parameters)
{
    // The world's actor-destroyed delegate runs BEFORE the actor's Destroyed() / RouteEndPlay
    // (LevelActor.cpp:921-926), and a host's sensors emit their final records in EndPlay: those writes
    // must not bring it back to life. UTestEndPlayNameWriter writes its owner's name from its EndPlay,
    // exactly where a sensor's final record does. (Not a second actor-destroyed handler: a multicast
    // delegate calls its handlers in REVERSE order of subscription, MulticastDelegateBase.h:299-300, so
    // a handler the test adds would run BEFORE the ledger's.)
    FGameLevel Lv;
    USensorWorldSubsystem* WS = Lv.World->GetSubsystem<USensorWorldSubsystem>();
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    Lv.InitializeForPlay();
    Lv.BeginPlay();
    const FRsNameWrite Write = TestWrite(ERsNameWriter::SensorHost, ERsNameOwner::World);

    AActor* Old = SpawnActor(Lv.World, TEXT("D_Rover1"), TEXT("Rover1"), { TEXT("RS_Name:Rover") });
    AActor* Unwritten = SpawnActor(Lv.World, TEXT("D_Probe1"), TEXT("Probe1"), { TEXT("RS_Name:Probe") });
    for (AActor* Host : { Old, Unwritten })
    {
        UTestEndPlayNameWriter* Writer = NewObject<UTestEndPlayNameWriter>(Host);
        Writer->Write = Write;
        Host->AddInstanceComponent(Writer);
        Writer->RegisterComponent();
        // A component registered on an actor that has begun play begins play itself
        // (AActor::HandleRegisterComponentWithWorld): its EndPlay will run.
        if (!TestTrue(TEXT("precondition: the writer has begun play"), Writer->HasBegunPlay())) { return false; }
    }
    FRsNameRegistry::NameForWriting(Old, Write);
    const int32 SlowBeforeDestroy = WS->GetNameLedger().GetSlowPathCount();
    Old->Destroy();                              // NoteDestroyed, then its EndPlay writes its name again
    TestEqual(TEXT("its EndPlay write found its key (it stays mapped): no path built"), WS->GetNameLedger().GetSlowPathCount(), SlowBeforeDestroy);
    Unwritten->Destroy();                        // first written by its own EndPlay: born gone
    const int32 SlowBeforeLate = WS->GetNameLedger().GetSlowPathCount();
    FRsNameRegistry::NameForWriting(Old, Write); // a late write to the known key of a gone object
    TestEqual(TEXT("...and so did the late write"), WS->GetNameLedger().GetSlowPathCount(), SlowBeforeLate);

    const FRsNameLedgerObject* OldObject = ObjectOf(WS->GetNameLedger(), Old);
    const FRsNameLedgerObject* ProbeObject = ObjectOf(WS->GetNameLedger(), Unwritten);
    TestTrue(TEXT("precondition: the EndPlay writes happened"), OldObject && ProbeObject);
    TestTrue(TEXT("the destroyed host stays gone after its final writes"), OldObject && OldObject->GoneSeq != MAX_uint64);
    TestTrue(TEXT("an actor first written while it is destroyed is gone from its first entry"), ProbeObject && ProbeObject->GoneSeq != MAX_uint64);

    AActor* New = SpawnActor(Lv.World, TEXT("D_Rover2"), TEXT("Rover2"), { TEXT("RS_Name:Rover") });
    AActor* NewProbe = SpawnActor(Lv.World, TEXT("D_Probe2"), TEXT("Probe2"), { TEXT("RS_Name:Probe") });
    FRsNameRegistry::NameForWriting(New, Write);
    FRsNameRegistry::NameForWriting(NewProbe, Write);
    TestEqual(TEXT("respawned under the same names: nothing shared"), WS->GetNameLedger().CountSharedNames(), 0);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRsNamesLedgerSessionTest,
    "RealisticSensors.Names.Ledger.ARunningSessionHoldsTheName", TestFlags)

bool FRsNamesLedgerSessionTest::RunTest(const FString& Parameters)
{
    FGameLevel Lv;
    USensorWorldSubsystem* WS = Lv.World->GetSubsystem<USensorWorldSubsystem>();
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    WS->Sinks = { FName(RS::FileSinkName) };
    AActor* Tower = SpawnActor(Lv.World, TEXT("S_Tower"), TEXT("Tower"), { TEXT("RS_Track"), TEXT("RS_Name:Tower") });
    AActor* Free  = SpawnActor(Lv.World, TEXT("S_Free"),  TEXT("Free"),  { TEXT("RS_Name:Free") });
    Lv.InitializeForPlay();
    Lv.BeginPlay();
    FRsNameRegistry::NameForWriting(Tower, TestWrite(ERsNameWriter::SensorHost, ERsNameOwner::Manual));   // a write before the session
    const uint64 SeqBefore = WS->GetNameLedger().GetSeq();
    TestTrue(TEXT("the session started"), StartManual(WS, TEXT("Names_LedgerSession")));
    const uint64 Key = WS->GetCaptureDriver().GetSessionKey();
    TestEqual(TEXT("the session's begin is noted before any of its writes"), WS->GetNameLedger().GetSessionBeganSeq(Key), SeqBefore);
    int64 Frame = 0; TArray<FSensorCaptureReport> Report; bool bFlushed = false; double FlushMs = 0.0; FString Error;
    TestTrue(TEXT("a capture ran"), WS->CaptureManual(Frame, Report, bFlushed, FlushMs, Error));

    FString Held;
    TestTrue(TEXT("the tracked actor is held"), WS->GetNameLedger().IsHeldByRunningSession(Tower, &Held));
    TestEqualSensitive(TEXT("...under the name written"), Held, FString(TEXT("Tower")));
    TestFalse(TEXT("an actor nothing wrote is not held"), WS->GetNameLedger().IsHeldByRunningSession(Free));
    FRsNameRegistry::NameForWriting(Free, TestWrite(ERsNameWriter::SensorHost, ERsNameOwner::Manual));
    TestFalse(TEXT("a Manual write holds nothing (S9)"), WS->GetNameLedger().IsHeldByRunningSession(Free));

    // The latest write wins: written as A, then B, then A again in the running session, it is held as A
    // (A's entry was created first; its latest write is the last).
    AActor* Mover = SpawnActor(Lv.World, TEXT("S_Mover"), TEXT("Mover"), { TEXT("RS_Name:MoverA") });
    const FRsNameWrite RunningWrite = TestWrite(ERsNameWriter::SensorHost, ERsNameOwner::World, Key);
    for (const TCHAR* Tag : { TEXT("RS_Name:MoverA"), TEXT("RS_Name:MoverB"), TEXT("RS_Name:MoverA") })
    {
        Mover->Tags = { FName(Tag) };
        FRsNameRegistry::NameForWriting(Mover, RunningWrite);
    }
    const FRsNameLedgerEntry* MoverHeld = WS->GetNameLedger().FindHeldEntry(Mover);
    TestEqualSensitive(TEXT("written A, B, then A again: held as A"), MoverHeld ? MoverHeld->Name : FString(), FString(TEXT("MoverA")));

    WS->StopRecording();
    TestFalse(TEXT("after the stop nothing is held"), WS->GetNameLedger().IsHeldByRunningSession(Tower));
    DeleteSession(TEXT("Names_LedgerSession"));
    return true;
}

namespace
{
    /** The actor names in a thermal sensor's sensor_config.json `stencil_allocations`, sorted; empty
     *  when it has none. Read through the camera base, where PopulateConfigMetadata is public. */
    TArray<FString> StencilAllocationNames(const UThermalSensor* Thermal)
    {
        FSensorMetadataBuilder Builder;
        static_cast<const UCameraSensorBase*>(Thermal)->PopulateConfigMetadata(Builder);
        TArray<FString> Names;
        const TSharedPtr<FJsonObject> Root = ParseJson(Builder.ToJSON());
        const TArray<TSharedPtr<FJsonValue>>* Allocations = nullptr;
        if (Root.IsValid() && Root->TryGetArrayField(TEXT("stencil_allocations"), Allocations))
        {
            for (const TSharedPtr<FJsonValue>& V : *Allocations) { Names.Add(V->AsObject()->GetStringField(TEXT("actor_name"))); }
        }
        Names.Sort();
        return Names;
    }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRsNamesLedgerStencilSessionsTest,
    "RealisticSensors.Names.Ledger.StencilActorHeldInEachSession", TestFlags)

bool FRsNamesLedgerStencilSessionsTest::RunTest(const FString& Parameters)
{
    // A stencil allocation made in one session is not redone at the next session's start (only a
    // rescan redoes it), while that session's sensor_config.json restates it: the session start
    // records it again, under the new session's key and the name the tags give then
    // (UThermalSensor::OnRecordingSessionStarted). A sensor that writes no config records nothing.
    FGameLevel Lv;
    USensorWorldSubsystem* WS = Lv.World->GetSubsystem<USensorWorldSubsystem>();
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    WS->Sinks = { FName(RS::FileSinkName) };
    UThermalSensor* Thermal = MakeThermalRig(Lv.World, TEXT("TH_Rig"), ESensorControlMode::World, EThermalSourceMode::Stencil);
    // The stencil-only actor: the thermal tag on a mesh; no RS_Track, no RS_Seg, no RS_Name.
    AStaticMeshActor* Pipe = SpawnActor<AStaticMeshActor>(Lv.World, TEXT("TH_Pipe"), TEXT("Pipe"), { TEXT("RS_Thermal=45.0") });
    Lv.InitializeForPlay();
    Lv.BeginPlay();                                   // the World sensor registers with the world subsystem
    auto Stop = [WS]()
    {
        WS->StopRecording();
        DeleteSession(TEXT("Names_Stencil1"));
        DeleteSession(TEXT("Names_Stencil2"));
        DeleteSession(TEXT("Names_Stencil3"));
    };

    TestTrue(TEXT("session 1 started"), StartManual(WS, TEXT("Names_Stencil1")));
    if (!TestTrue(TEXT("precondition: session 1 holds the thermal sensor, initialized"),
            WS->GetCaptureDriver().HoldsInRunningSession(Thermal) && Thermal->IsInitialized()))
    {
        Stop();
        return false;
    }
    Thermal->RescanActor(Pipe);                       // the allocation is made by a rescan in a test world
    // Without an allocation the assertions below would hold nothing: say so and fail.
    if (!TestEqual(TEXT("precondition: the rescan allocated a stencil for the pipe"),
            FString::Join(StencilAllocationNames(Thermal), TEXT("|")), FString(TEXT("TH_Pipe"))))
    {
        Stop();
        return false;
    }
    const FRsNameLedgerEntry* Held1 = WS->GetNameLedger().FindHeldEntry(Pipe);
    TestTrue(TEXT("session 1 holds the stencil-only actor"),
        Held1 && Held1->Writer == ERsNameWriter::ThermalStencil && Held1->SessionKey == WS->GetCaptureDriver().GetSessionKey());
    WS->StopRecording();

    // A raw tag edit between the sessions, which nobody tells the plugin about: no rescan.
    Pipe->Tags.Add(FName(TEXT("RS_Name:PipeX")));
    TestTrue(TEXT("session 2 started"), StartManual(WS, TEXT("Names_Stencil2")));
    if (!TestTrue(TEXT("precondition: session 2 holds the thermal sensor"), WS->GetCaptureDriver().HoldsInRunningSession(Thermal)))
    {
        Stop();
        return false;
    }
    const FRsNameLedgerEntry* Held2 = WS->GetNameLedger().FindHeldEntry(Pipe);
    TestTrue(TEXT("session 2 holds it again, under its own key (the session-start re-record)"),
        Held2 && Held2->Writer == ERsNameWriter::ThermalStencil && Held2->SessionKey == WS->GetCaptureDriver().GetSessionKey());
    TestEqualSensitive(TEXT("...under the name its tags give now"), Held2 ? Held2->Name : FString(), FString(TEXT("PipeX")));
    // NOTE: this reads the allocation in memory; it does not prove the session-start config write
    // (the session-end restatement rewrites the file anyway). Only a sink that counts config
    // records could.
    TestEqualSensitive(TEXT("the config carries that name"), FString::Join(StencilAllocationNames(Thermal), TEXT("|")), FString(TEXT("PipeX")));
    WS->StopRecording();

    // A sensor that writes no sensor_config.json writes no allocation name (its only carrier): a
    // lookup, at the session start and at an allocation alike — the pipe is not held.
    Thermal->GetCommonSettings().bExportConfigMetadata = false;
    TestTrue(TEXT("session 3 started"), StartManual(WS, TEXT("Names_Stencil3")));
    if (!TestTrue(TEXT("precondition: session 3 holds the thermal sensor"), WS->GetCaptureDriver().HoldsInRunningSession(Thermal)))
    {
        Stop();
        return false;
    }
    Thermal->RescanActor(Pipe);
    const uint64 Key3 = WS->GetCaptureDriver().GetSessionKey();
    const FString PipePath = Pipe->GetPathName();
    const FRsNameLedgerObject* PipeObject = WS->GetNameLedger().GetObjects().FindByPredicate(
        [&PipePath](const FRsNameLedgerObject& O) { return O.Path == PipePath; });
    TestFalse(TEXT("with no config: no thermal_stencil entry of session 3"), PipeObject && PipeObject->Entries.ContainsByPredicate(
        [Key3](const FRsNameLedgerEntry& E) { return E.Writer == ERsNameWriter::ThermalStencil && E.SessionKey == Key3; }));
    TestFalse(TEXT("...and the pipe is not held"), WS->GetNameLedger().IsHeldByRunningSession(Pipe));
    TestEqualSensitive(TEXT("...while the allocation still carries today's name"),
        FString::Join(StencilAllocationNames(Thermal), TEXT("|")), FString(TEXT("PipeX")));
    Stop();
    return true;
}

namespace
{
    /** The text of SetRsName's refusal line. */
    const TCHAR* const LockRefusedText = TEXT("SetRsName: REFUSED");

    FString TagsText(const AActor* Actor)
    {
        TArray<FString> Tags;
        for (const FName& Tag : Actor->Tags) { Tags.Add(Tag.ToString()); }
        return FString::Join(Tags, TEXT("|"));
    }

    /** One set_actor_tags request, as a client sends it. */
    TSharedPtr<FJsonObject> SetActorTags(USensorApiSubsystem* Api, const AActor* Actor, const TCHAR* Mode,
        const TCHAR* Tag, int32& OutCode, FString& OutMsg)
    {
        TSharedPtr<FJsonObject> P = MakeShared<FJsonObject>();
        P->SetStringField(TEXT("actor_id"), Actor->GetName());
        P->SetStringField(TEXT("mode"), Mode);
        P->SetArrayField(TEXT("tags"), { MakeShared<FJsonValueString>(Tag) });
        OutCode = 0;
        OutMsg.Reset();
        return Api->InvokeMethod(TEXT("set_actor_tags"), P, OutCode, OutMsg);
    }

    int32 CountEntries(const FRsNameLedgerObject* O, ERsNameWriter Writer)
    {
        return O ? O->Entries.FilterByPredicate([Writer](const FRsNameLedgerEntry& E) { return E.Writer == Writer; }).Num() : 0;
    }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRsNamesLockSetRsNameTest,
    "RealisticSensors.Names.Lock.SetRsNameRefusedWhileHeld", TestFlags)

bool FRsNamesLockSetRsNameTest::RunTest(const FString& Parameters)
{
    // S9: a name a running World or Controller session has written is locked, by every route that
    // changes RS_Name. The refusal names who holds it, and keeps the advice of where such an actor
    // CAN be named.
    FGameLevel Lv;
    USensorWorldSubsystem* WS = Lv.World->GetSubsystem<USensorWorldSubsystem>();
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    WS->Sinks = { FName(RS::FileSinkName) };
    Lv.InitializeForPlay();
    Lv.BeginPlay();
    AActor* Tower = SpawnActor(Lv.World, TEXT("LK_Tower"), TEXT("Tower"), { TEXT("RS_Track"), TEXT("RS_Name:Tower") });   // created at runtime
    TestTrue(TEXT("the session started"), StartManual(WS, TEXT("Names_LockSetRsName")));
    int64 Frame = 0; TArray<FSensorCaptureReport> Report; bool bFlushed = false; double FlushMs = 0.0; FString CaptureError;
    TestTrue(TEXT("a capture ran"), WS->CaptureManual(Frame, Report, bFlushed, FlushMs, CaptureError));
    if (!TestTrue(TEXT("precondition: the running session holds the tracked actor"), WS->GetNameLedger().IsHeldByRunningSession(Tower)))
    {
        WS->StopRecording();
        DeleteSession(TEXT("Names_LockSetRsName"));
        return false;
    }

    AddExpectedErrorPlain(LockRefusedText, EAutomationExpectedErrorFlags::Contains, 2);
    FString Assigned, Err;
    TestFalse(TEXT("a held name: refused"), FRsActorNames::SetRsName(Tower, TEXT("Tower2"), false, Assigned, Err));
    TestTrue(FString::Printf(TEXT("...naming the name, who holds it and where to name such an actor (it says: %s)"), *Err),
        Err.Contains(TEXT("Tower")) && Err.Contains(TEXT("SensorWorldSubsystem")) && Err.Contains(TEXT("before the plugin reads it")));
    TestEqualSensitive(TEXT("...its tags untouched"), TagsText(Tower), FString(TEXT("RS_Track|RS_Name:Tower")));

    // ONE rule for both routes (set_actor_tags compares with the HELD name too): after a direct tag
    // edit away from the held name, the edited name is refused, and the held name is given back.
    Tower->Tags = { FName(TEXT("RS_Track")), FName(TEXT("RS_Name:Moved")) };
    TestFalse(TEXT("after a direct edit, the edited name: refused"), FRsActorNames::SetRsName(Tower, TEXT("Moved"), false, Assigned, Err));
    TestTrue(FString::Printf(TEXT("...and the held name is given back (error: %s)"), *Err),
        FRsActorNames::SetRsName(Tower, TEXT("Tower"), false, Assigned, Err));
    TestEqualSensitive(TEXT("...the actor carries it"), TagsText(Tower), FString(TEXT("RS_Track|RS_Name:Tower")));

    WS->StopRecording();
    TestTrue(FString::Printf(TEXT("after the stop the name is free (error: %s)"), *Err),
        FRsActorNames::SetRsName(Tower, TEXT("Tower2"), false, Assigned, Err));
    TestEqualSensitive(TEXT("...and the actor carries it"), TagsText(Tower), FString(TEXT("RS_Track|RS_Name:Tower2")));
    DeleteSession(TEXT("Names_LockSetRsName"));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRsNamesLockSetActorTagsTest,
    "RealisticSensors.Names.Lock.SetActorTagsRefusedWhileHeld", TestFlags)

bool FRsNamesLockSetActorTagsTest::RunTest(const FString& Parameters)
{
    // The same lock through the RPC: the tags are restored and the call fails before the plugin is
    // told of an edit. An edit that leaves the name alone is not a rename.
    FGameLevel Lv;
    USensorWorldSubsystem* WS = Lv.World->GetSubsystem<USensorWorldSubsystem>();
    USensorApiSubsystem* Api = Lv.World->GetSubsystem<USensorApiSubsystem>();
    if (!WS || !Api) { AddError(TEXT("USensorWorldSubsystem or USensorApiSubsystem missing")); return false; }
    WS->Sinks = { FName(RS::FileSinkName) };
    Lv.InitializeForPlay();
    Lv.BeginPlay();
    AActor* Tower = SpawnActor(Lv.World, TEXT("LK_Tower"), TEXT("Tower"), { TEXT("RS_Track"), TEXT("RS_Name:Tower") });
    // A sensor that sees every edit the plugin is told of (NotifyActorMutated rescans it for the actor).
    AActor* Watch = SpawnActor(Lv.World, TEXT("LK_Watch"), TEXT("Watch"));
    UTestSensor* Watcher = NewObject<UTestSensor>(Watch, FName(TEXT("Watcher")));
    Watcher->GetCommonSettings().ControlMode = ESensorControlMode::Manual;
    Watcher->GetCommonSettings().bExportConfigMetadata = false;
    Watch->AddInstanceComponent(Watcher);
    Watcher->RegisterComponent();
    auto RescansOfTower = [Watcher, Tower]() { return Watcher->RescannedActors.FilterByPredicate([Tower](const AActor* A) { return A == Tower; }).Num(); };
    TestTrue(TEXT("the session started"), StartManual(WS, TEXT("Names_LockSetActorTags")));
    int64 Frame = 0; TArray<FSensorCaptureReport> Report; bool bFlushed = false; double FlushMs = 0.0; FString CaptureError;
    TestTrue(TEXT("a capture ran"), WS->CaptureManual(Frame, Report, bFlushed, FlushMs, CaptureError));
    if (!TestTrue(TEXT("precondition: the running session holds the tracked actor"), WS->GetNameLedger().IsHeldByRunningSession(Tower)))
    {
        WS->StopRecording();
        DeleteSession(TEXT("Names_LockSetActorTags"));
        return false;
    }

    int32 Code = 0;
    FString Msg;
    // A new name, and the name taken away (the actor would be written under its internal name).
    struct FCase { const TCHAR* Mode; const TCHAR* Tag; };
    const int32 RescansBefore = RescansOfTower();
    for (const FCase& C : { FCase{ TEXT("set"), TEXT("RS_Name:Tower2") }, FCase{ TEXT("remove"), TEXT("RS_Name:Tower") } })
    {
        const TArray<FName> Before = Tower->Tags;
        const TSharedPtr<FJsonObject> R = SetActorTags(Api, Tower, C.Mode, C.Tag, Code, Msg);
        TestFalse(FString::Printf(TEXT("[%s %s] a held name: refused"), C.Mode, C.Tag), R.IsValid());
        TestEqual(FString::Printf(TEXT("[%s %s] ...as invalid params"), C.Mode, C.Tag), Code, -32602);
        TestTrue(FString::Printf(TEXT("[%s %s] ...naming the name and who holds it (it says: %s)"), C.Mode, C.Tag, *Msg),
            Msg.Contains(TEXT("Tower")) && Msg.Contains(TEXT("SensorWorldSubsystem")));
        TestTrue(FString::Printf(TEXT("[%s %s] ...its tags unchanged (they are: %s)"), C.Mode, C.Tag, *TagsText(Tower)), Tower->Tags == Before);
    }
    TestEqual(TEXT("...refused before the plugin is told of an edit: no rescan"), RescansOfTower(), RescansBefore);
    const TSharedPtr<FJsonObject> Unrelated = SetActorTags(Api, Tower, TEXT("merge"), TEXT("Unrelated"), Code, Msg);
    TestTrue(FString::Printf(TEXT("an edit that leaves the name alone is allowed (error: %s)"), *Msg), Unrelated.IsValid());
    TestEqual(TEXT("...and the plugin is told of it (the watcher's control)"), RescansOfTower(), RescansBefore + 1);

    WS->StopRecording();
    const TSharedPtr<FJsonObject> After = SetActorTags(Api, Tower, TEXT("set"), TEXT("RS_Name:Tower2"), Code, Msg);
    TestTrue(FString::Printf(TEXT("after the stop the same request succeeds (error: %s)"), *Msg), After.IsValid());
    TestEqualSensitive(TEXT("...and the actor carries the new name"), TagsText(Tower), FString(TEXT("RS_Track|Unrelated|RS_Name:Tower2")));
    DeleteSession(TEXT("Names_LockSetActorTags"));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRsNamesLockManualHostTest,
    "RealisticSensors.Names.Lock.ManualHostIsNotLocked", TestFlags)

bool FRsNamesLockManualHostTest::RunTest(const FString& Parameters)
{
    // S9: a Manual sensor's host is not locked — no session holds a Manual sensor, and each of its
    // records reads the name its host has then.
    FGameLevel Lv;
    USensorWorldSubsystem* WS = Lv.World->GetSubsystem<USensorWorldSubsystem>();
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    FScopedRecordKeepingSink Sink(TEXT("names_lock_manual"));
    Lv.InitializeForPlay();
    Lv.BeginPlay();
    AActor* Bench = SpawnActor(Lv.World, TEXT("LK_Bench"), TEXT("Bench"), { TEXT("RS_Name:Bench") });
    UTestSensor* Probe = NewObject<UTestSensor>(Bench, FName(TEXT("Probe")));
    Probe->GetCommonSettings().ControlMode = ESensorControlMode::Manual;
    Probe->GetCommonSettings().bExportConfigMetadata = false;
    Probe->GetCommonSettings().Sinks = { Sink.Name };
    Probe->bExportMetadataOnCapture = true;
    Bench->AddInstanceComponent(Probe);
    Probe->RegisterComponent();
    ISensorInterface* ProbeLife = Probe;
    ProbeLife->InitializeSensor();
    ProbeLife->PerformCapture(FSensorTimingInfo::AtCapture(0, 1.0, INDEX_NONE));
    const FRsNameLedgerObject* BenchObject = ObjectOf(WS->GetNameLedger(), Bench);
    if (!TestTrue(TEXT("precondition: the initialized Manual sensor emitted a record under its host's name, and it is recorded"),
            Probe->IsInitialized() && Sink->Records.Num() > 0 && Sink->Records.Last().HostName == TEXT("Bench")
            && CountEntries(BenchObject, ERsNameWriter::SensorHost) > 0))
    {
        ProbeLife->ShutdownSensor();
        return false;
    }
    TestFalse(TEXT("...and no running session holds it"), WS->GetNameLedger().IsHeldByRunningSession(Bench));

    FString Assigned, Err;
    TestTrue(FString::Printf(TEXT("a Manual sensor's host is renamed (error: %s)"), *Err),
        FRsActorNames::SetRsName(Bench, TEXT("Bench2"), false, Assigned, Err));
    TestEqualSensitive(TEXT("...and carries the new name"), TagsText(Bench), FString(TEXT("RS_Name:Bench2")));
    ProbeLife->ShutdownSensor();
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRsNamesLockHostNameTest,
    "RealisticSensors.Names.Lock.HostNameIsTheFolders", TestFlags)

bool FRsNamesLockHostNameTest::RunTest(const FString& Parameters)
{
    // S13: a driven sensor's host name is read ONCE, when the session admits the sensor, and every
    // record of the session carries it — sensor_config.json written while the sensor initializes, a
    // frame, the session's end — whatever a DIRECT tag edit (the route the lock cannot see) does to the
    // tags meanwhile. The ledger records that name too, at the join.
    FGameLevel Lv;
    USensorWorldSubsystem* WS = Lv.World->GetSubsystem<USensorWorldSubsystem>();
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    FScopedRecordKeepingSink Sink(TEXT("names_lock_host"));
    WS->Sinks = { FName(RS::FileSinkName), Sink.Name };
    Lv.InitializeForPlay();
    Lv.BeginPlay();
    ATestSensorHost* Host = Lv.World->SpawnActor<ATestSensorHost>(ATestSensorHost::StaticClass(), FTransform::Identity);
    if (!TestNotNull(TEXT("the host spawned"), Host)) { return false; }
    Host->Tags.Add(FName(TEXT("RS_Name:Rover")));
    Host->Cam->GetCommonSettings().bExportConfigMetadata = true;   // sensor_config.json, written at init
    Host->Cam->bExportMetadataOnCapture = true;
    // Between the admission (its folder) and the join (its InitializeSensor ran), a direct edit.
    Host->Cam->OnBeforeInitialize = [Host]() { Host->Tags = { FName(TEXT("RS_Name:Early")) }; };
    TestTrue(TEXT("the session started"), StartManual(WS, TEXT("Names_LockHostName")));
    Host->Cam->OnBeforeInitialize = nullptr;
    const uint64 Key = WS->GetCaptureDriver().GetSessionKey();
    if (!TestTrue(FString::Printf(TEXT("precondition: the session holds the sensor, in the folder of the name it had (it is: %s)"),
            *Host->Cam->GetExportBasePath()),
            Host->Cam->IsInitialized() && WS->GetCaptureDriver().HoldsInRunningSession(Host->Cam)
            && Host->Cam->GetExportBasePath().EndsWith(TEXT("Rover/Cam"), ESearchCase::CaseSensitive)))
    {
        WS->StopRecording();
        DeleteSession(TEXT("Names_LockHostName"));
        return false;
    }
    const FRsNameLedgerEntry* Held = WS->GetNameLedger().FindHeldEntry(Host);
    TestEqualSensitive(TEXT("the ledger holds the folder's name"), Held ? Held->Name : FString(), FString(TEXT("Rover")));

    Host->Tags = { FName(TEXT("RS_Name:Moved")) };
    int64 Frame = 0; TArray<FSensorCaptureReport> Report; bool bFlushed = false; double FlushMs = 0.0; FString CaptureError;
    TestTrue(TEXT("a capture ran"), WS->CaptureManual(Frame, Report, bFlushed, FlushMs, CaptureError));
    const FString CamName = Host->Cam->GetSensorName();
    const int32 FrameIndex = Sink->Records.FindLastByPredicate(
        [&CamName](const FSensorOutputRecord& R) { return R.HasFrame() && R.SensorName == CamName; });
    if (!TestTrue(TEXT("precondition: the capture emitted a frame record"), FrameIndex != INDEX_NONE))
    {
        for (const FSensorOutputRecord& R : Sink->Records)
        {
            AddInfo(FString::Printf(TEXT("got %s/%s frame %lld host %s"), *R.SensorName, *R.GetRelativeFilePath(), R.FrameNumber, *R.HostName));
        }
    }
    TestEqualSensitive(TEXT("the next record's host is the folder's name"),
        FrameIndex != INDEX_NONE ? Sink->Records[FrameIndex].HostName : FString(), FString(TEXT("Rover")));
    WS->StopRecording();

    // Every record of the session: the config at init, at the session's start and end, the frame.
    TArray<FString> Hosts;
    int32 Configs = 0;
    for (const FSensorOutputRecord& R : Sink->Records)
    {
        if (R.SessionKey == Key && R.SensorName == Host->Cam->GetSensorName())
        {
            Hosts.AddUnique(R.HostName);
            Configs += R.FileStem == TEXT("sensor_config") ? 1 : 0;
        }
    }
    TestTrue(FString::Printf(TEXT("precondition: the session's records include its sensor_config.json writes (%d)"), Configs), Configs >= 2);
    TestEqualSensitive(TEXT("every record of the session carries the folder's name"), FString::Join(Hosts, TEXT("|")), FString(TEXT("Rover")));
    DeleteSession(TEXT("Names_LockHostName"));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRsNamesLockRefusedSensorTest,
    "RealisticSensors.Names.Lock.RefusedSensorIsNotWritten", TestFlags)

bool FRsNamesLockRefusedSensorTest::RunTest(const FString& Parameters)
{
    // Choice 8 of the plan: a sensor refused for its folder writes nothing, so nothing is recorded
    // for its host — the host write is the join's, which a refused sensor never reaches.
    FGameLevel Lv;
    USensorWorldSubsystem* WS = Lv.World->GetSubsystem<USensorWorldSubsystem>();
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    WS->Sinks = { FName(RS::FileSinkName) };
    Lv.InitializeForPlay();
    Lv.BeginPlay();
    ATestSensorHost* A = Lv.World->SpawnActor<ATestSensorHost>(ATestSensorHost::StaticClass(), FTransform::Identity);
    ATestSensorHost* B = Lv.World->SpawnActor<ATestSensorHost>(ATestSensorHost::StaticClass(), FTransform::Identity);
    if (!TestTrue(TEXT("the hosts spawned"), A && B)) { return false; }
    A->Tags.Add(FName(TEXT("RS_Name:Twin")));
    B->Tags.Add(FName(TEXT("RS_Name:Twin")));
    AddExpectedErrorPlain(TEXT("REFUSED for this session"), EAutomationExpectedErrorFlags::Contains, 1);
    TestTrue(TEXT("the session started"), StartManual(WS, TEXT("Names_LockRefused")));
    const bool bARefused = WS->FindSessionFolderRefusal(A->Cam) != nullptr;
    const bool bBRefused = WS->FindSessionFolderRefusal(B->Cam) != nullptr;
    if (!TestTrue(TEXT("precondition: exactly one of the two is refused"), bARefused != bBRefused))
    {
        WS->StopRecording();
        DeleteSession(TEXT("Names_LockRefused"));
        return false;
    }
    const ATestSensorHost* Admitted = bARefused ? B : A;
    const ATestSensorHost* Refused = bARefused ? A : B;
    int64 Frame = 0; TArray<FSensorCaptureReport> Report; bool bFlushed = false; double FlushMs = 0.0; FString CaptureError;
    TestTrue(TEXT("a capture ran"), WS->CaptureManual(Frame, Report, bFlushed, FlushMs, CaptureError));

    const FRsNameLedger& Ledger = WS->GetNameLedger();
    TestEqual(TEXT("the admitted host: one sensor_host entry"), CountEntries(ObjectOf(Ledger, Admitted), ERsNameWriter::SensorHost), 1);
    TestEqual(FString::Printf(TEXT("the refused host: none (it has: %s)"), *EntriesOf(ObjectOf(Ledger, Refused))),
        CountEntries(ObjectOf(Ledger, Refused), ERsNameWriter::SensorHost), 0);
    TestEqual(TEXT("...so the name is not shared"), Ledger.CountSharedNames(), 0);
    WS->StopRecording();
    DeleteSession(TEXT("Names_LockRefused"));
    return true;
}

// ----------------------------------------------------------------------------
// Step 4: the audit asks the writers — what MIGHT write is its scope (the tagger stamps it), what
// WILL write is what it refuses (owner's decision 2026-10-19, Q-B), in the namespace the write
// would land in (Q-C)
// ----------------------------------------------------------------------------

namespace
{
    /** Writers as "sensor_host,thermal_stencil", in enum order: what a prediction says of one actor. */
    FString PredictedWriters(bool (*Predict)(ERsNameWriter, const AActor*, const FRsWorldSensors&), const AActor* Actor,
        const FRsWorldSensors& Sensors)
    {
        TArray<FString> Out;
        for (int32 i = 0; i < static_cast<int32>(ERsNameWriter::Count); ++i)
        {
            if (Predict(static_cast<ERsNameWriter>(i), Actor, Sensors)) { Out.Add(FRsNameRegistry::WriterKey(static_cast<ERsNameWriter>(i))); }
        }
        return FString::Join(Out, TEXT(","));
    }

    /** A UTestSensor named Cam on Host, in Mode, writing no config. Not registered with any owner. */
    UTestSensor* AddPredictCam(AActor* Host, ESensorControlMode Mode)
    {
        UTestSensor* Sensor = NewObject<UTestSensor>(Host, TEXT("Cam"));
        Sensor->GetCommonSettings().ControlMode = Mode;
        Sensor->GetCommonSettings().bExportConfigMetadata = false;
        Host->AddInstanceComponent(Sensor);
        Sensor->RegisterComponent();
        return Sensor;
    }

    /** A Sensor Controller on Host writing under RealisticSensorsTests/Names/<Leaf> to Sinks. */
    USensorController* AddPredictController(AActor* Host, const TCHAR* Leaf, const TArray<FName>& Sinks)
    {
        USensorController* Controller = NewObject<USensorController>(Host);
        Controller->OutputPath = FString(TEXT("RealisticSensorsTests/Names")) / Leaf;
        Controller->Sinks = Sinks;
        Host->AddInstanceComponent(Controller);
        Controller->RegisterComponent();
        return Controller;
    }

    const FRsActorNameRow* AuditRowOf(const FRsActorNameAudit& Audit, const AActor* Actor)
    {
        return Audit.Rows.FindByPredicate([Actor](const FRsActorNameRow& Row) { return Row.Actor.Get() == Actor; });
    }

    FRsWorldSensors SensorsOfLevel(const UWorld* World)
    {
        TArray<AActor*> Actors;
        FRsActorNames::CollectWorldActors(World, Actors);
        return FRsWorldSensors::Gather(Actors);
    }

    /** The sentence the audit says of play-time sensors (S6), in its JSON and on the console. */
    const TCHAR* const JudgedAtEndText = TEXT("sensors that exist only during play are judged at the end of the render");
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRsNamesPredictEachWriterTest,
    "RealisticSensors.Names.Predict.EachWriter", TestFlags)

bool FRsNamesPredictEachWriterTest::RunTest(const FString& Parameters)
{
    // One case per row of the plan's table: an editor world, the actor, the level's sensors, and what
    // each writer MIGHT (the scope) and WILL (the refusal) write of the actor. Every other writer: no.
    auto Expect = [this](const TCHAR* What, const AActor* Actor, const FRsWorldSensors& Sensors, const TCHAR* Might, const TCHAR* Will)
    {
        TestEqualSensitive(FString::Printf(TEXT("%s: might"), What), PredictedWriters(&FRsNameRegistry::MightWrite, Actor, Sensors), FString(Might));
        TestEqualSensitive(FString::Printf(TEXT("%s: will"), What), PredictedWriters(&FRsNameRegistry::WillWrite, Actor, Sensors), FString(Will));
        TestEqual(FString::Printf(TEXT("%s: MightAnyWrite"), What), FRsNameRegistry::MightAnyWrite(Actor, Sensors), FCString::Strlen(Might) > 0);
        TestEqual(FString::Printf(TEXT("%s: WillAnyWrite"), What), FRsNameRegistry::WillAnyWrite(Actor, Sensors), FCString::Strlen(Will) > 0);
    };

    // A sensor component, any mode — WILL only when it is driven: World, Manual, or Group with a
    // controller the level holds (section 0: "not driven: no predicted write"; a controller can
    // arrive at play, so it MIGHT).
    for (const ESensorControlMode Mode : { ESensorControlMode::World, ESensorControlMode::Group, ESensorControlMode::Manual })
    {
        FEditorLevel Lv;
        AActor* Host = SpawnActor(Lv.World, TEXT("PE_Host"), TEXT("PE_Host"));
        AddPredictCam(Host, Mode);
        const bool bDriven = Mode != ESensorControlMode::Group;
        Expect(*FString::Printf(TEXT("a sensor host (mode %d)"), static_cast<int32>(Mode)), Host, SensorsOfLevel(Lv.World),
            TEXT("sensor_host"), bDriven ? TEXT("sensor_host") : TEXT(""));
        if (!bDriven)
        {
            AddPredictController(Host, TEXT("PE_Root"), { FName(RS::FileSinkName) });
            Expect(TEXT("a Group sensor host with its controller"), Host, SensorsOfLevel(Lv.World), TEXT("sensor_host"), TEXT("sensor_host"));
        }
    }
    // RS_Track: the world subsystem's class default writes TrackedActors.
    {
        FEditorLevel Lv;
        if (!TestTrue(TEXT("precondition: the class default writes TrackedActors"), GetDefault<USensorWorldSubsystem>()->bExportActorMetadata)) { return false; }
        AActor* Tracked = SpawnActor(Lv.World, TEXT("PE_Tracked"), TEXT("PE_Tracked"), { TEXT("RS_Track") });
        Expect(TEXT("RS_Track"), Tracked, SensorsOfLevel(Lv.World), TEXT("tracked_actor"), TEXT("tracked_actor"));
    }
    // A property tracker: captured, and excluded from capture (the flag can change at play).
    {
        FEditorLevel Lv;
        APropertyTrackerActor* Captured = SpawnActor<APropertyTrackerActor>(Lv.World, TEXT("PE_Captured"), TEXT("PE_Captured"));
        APropertyTrackerActor* Excluded = SpawnActor<APropertyTrackerActor>(Lv.World, TEXT("PE_Excluded"), TEXT("PE_Excluded"));
        Excluded->bExcludeFromCapture = true;
        const FRsWorldSensors Sensors = SensorsOfLevel(Lv.World);
        Expect(TEXT("a captured property tracker"), Captured, Sensors, TEXT("property_tracker"), TEXT("property_tracker"));
        Expect(TEXT("a property tracker excluded from capture"), Excluded, Sensors, TEXT("property_tracker"), TEXT(""));
    }
    // RS_Seg on a mesh, and a mesh that shows a stencil with no tag (no label, RS ADR-0051): no segmentation sensor in
    // the level — the class default writes no instance map (bEnableInstanceOutput false).
    {
        FEditorLevel Lv;
        if (!TestFalse(TEXT("precondition: the class default writes no instance map"), FSemanticSegConfig().bEnableInstanceOutput)) { return false; }
        AStaticMeshActor* Tagged = SpawnActor<AStaticMeshActor>(Lv.World, TEXT("PE_SegTagged"), TEXT("PE_SegTagged"), { TEXT("RS_Seg=7") });
        AStaticMeshActor* Labelled = SpawnActor<AStaticMeshActor>(Lv.World, TEXT("PE_SegLabelled"), TEXT("PE_SegLabelled"));
        Labelled->GetStaticMeshComponent()->SetRenderCustomDepth(true);
        Labelled->GetStaticMeshComponent()->SetCustomDepthStencilValue(5);
        const FRsWorldSensors Sensors = SensorsOfLevel(Lv.World);
        Expect(TEXT("RS_Seg on a mesh, no sensor"), Tagged, Sensors, TEXT("segmentation_instance"), TEXT(""));
        Expect(TEXT("a mesh that shows a stencil, no sensor"), Labelled, Sensors, TEXT(""), TEXT(""));
        // ...beside a segmentation sensor that writes instance maps: it will.
        AActor* Rig = SpawnActor(Lv.World, TEXT("PE_SegRig"), TEXT("PE_SegRig"), { TEXT("RS_Name:PE_SegRig") });
        USemanticSegmentationSensor* Seg = MakeSegSensor(Rig, ESensorControlMode::World);
        Expect(TEXT("RS_Seg on a mesh, a sensor with instance output"), Tagged, SensorsOfLevel(Lv.World), TEXT("segmentation_instance"), TEXT("segmentation_instance"));
        Expect(TEXT("a mesh that shows a stencil, a sensor with instance output"), Labelled, SensorsOfLevel(Lv.World), TEXT(""), TEXT(""));
        // ...a mesh tagged with the WORLD's own prefix: might, and will only with instance output on; another prefix
        // labels nothing.
        AStaticMeshActor* Own = SpawnActor<AStaticMeshActor>(Lv.World, TEXT("PE_SegOwn"), TEXT("PE_SegOwn"), { TEXT("PE_Seg=7") });
        Expect(TEXT("a prefix that is not the world's"), Own, SensorsOfLevel(Lv.World), TEXT(""), TEXT(""));
        const FScopedWorldLabelPrefix OwnPrefix(TEXT("PE_Seg="));
        Expect(TEXT("the world's own prefix, instance output on"), Own, SensorsOfLevel(Lv.World), TEXT("segmentation_instance"), TEXT("segmentation_instance"));
        Seg->Config.bEnableInstanceOutput = false;
        Expect(TEXT("the world's own prefix, instance output off"), Own, SensorsOfLevel(Lv.World), TEXT("segmentation_instance"), TEXT(""));
        Seg->Config.bEnableInstanceOutput = true;
        Seg->GetCommonSettings().ControlMode = ESensorControlMode::Manual;
        Expect(TEXT("the world's own prefix, a Manual sensor"), Own, SensorsOfLevel(Lv.World), TEXT("segmentation_instance"), TEXT("segmentation_instance"));
    }
    // RS_Thermal on a mesh: no thermal sensor in the level.
    {
        FEditorLevel Lv;
        AStaticMeshActor* Hot = SpawnActor<AStaticMeshActor>(Lv.World, TEXT("PE_Hot"), TEXT("PE_Hot"), { TEXT("RS_Thermal=45.0") });
        AActor* Bare = SpawnActor(Lv.World, TEXT("PE_Bare"), TEXT("PE_Bare"), { TEXT("RS_Thermal=45.0") });
        AStaticMeshActor* OwnHot = SpawnActor<AStaticMeshActor>(Lv.World, TEXT("PE_OwnHot"), TEXT("PE_OwnHot"), { TEXT("PE_Thermal=45.0") });
        Expect(TEXT("RS_Thermal on a mesh, no thermal sensor"), Hot, SensorsOfLevel(Lv.World), TEXT("thermal_stencil"), TEXT(""));
        Expect(TEXT("RS_Thermal, no mesh"), Bare, SensorsOfLevel(Lv.World), TEXT(""), TEXT(""));
        Expect(TEXT("its own thermal prefix on a mesh, no thermal sensor"), OwnHot, SensorsOfLevel(Lv.World), TEXT(""), TEXT(""));
        // A Stencil sensor of the default prefix: it allocates a stencil for the mesh. A private number is no label
        // (RS ADR-0051), so no segmentation sensor registers the mesh for it.
        UThermalSensor* Thermal = MakeThermalRig(Lv.World, TEXT("PE_ThermalRig"), ESensorControlMode::World, EThermalSourceMode::Stencil);
        Expect(TEXT("RS_Thermal on a mesh, a Stencil sensor that writes its config"), Hot, SensorsOfLevel(Lv.World),
            TEXT("thermal_stencil"), TEXT("thermal_stencil"));
        Thermal->GetCommonSettings().bExportConfigMetadata = false;
        Expect(TEXT("RS_Thermal on a mesh, a Stencil sensor that writes no config"), Hot, SensorsOfLevel(Lv.World),
            TEXT("thermal_stencil"), TEXT(""));
        Expect(TEXT("RS_Thermal, no mesh, a Stencil sensor"), Bare, SensorsOfLevel(Lv.World), TEXT(""), TEXT(""));
        // Its own prefix on a mesh, a Stencil sensor of that prefix.
        Thermal->Config.ThermalTagPrefix = TEXT("PE_Thermal=");
        Thermal->GetCommonSettings().bExportConfigMetadata = true;
        Expect(TEXT("its own thermal prefix, a Stencil sensor of it that writes its config"), OwnHot, SensorsOfLevel(Lv.World),
            TEXT("thermal_stencil"), TEXT("thermal_stencil"));
        Thermal->GetCommonSettings().bExportConfigMetadata = false;
        Expect(TEXT("its own thermal prefix, a Stencil sensor of it that writes no config"), OwnHot, SensorsOfLevel(Lv.World),
            TEXT("thermal_stencil"), TEXT(""));
        // ...and the default thermal tag on a mesh stays a might whatever the sensor's prefix.
        Expect(TEXT("RS_Thermal on a mesh, a Stencil sensor of another prefix"), Hot, SensorsOfLevel(Lv.World), TEXT("thermal_stencil"), TEXT(""));
        // A Material-mode sensor allocates no stencil.
        Thermal->Config.SourceMode = EThermalSourceMode::Material;
        Thermal->GetCommonSettings().bExportConfigMetadata = true;
        Expect(TEXT("its own thermal prefix, a Material sensor of it"), OwnHot, SensorsOfLevel(Lv.World), TEXT(""), TEXT(""));
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRsNamesPredictAuditScopeTest,
    "RealisticSensors.Names.Predict.AuditScopeIsMightWrite", TestFlags)

bool FRsNamesPredictAuditScopeTest::RunTest(const FString& Parameters)
{
    // One level holding every kind of the table at once, beside sensors of their own settings: for
    // EVERY actor of it, a row of the `exported` audit exactly when a writer MIGHT write it, and
    // `play_time_only_route` exactly when one might and none will.
    FEditorLevel Lv;
    AActor* UndrivenHost = SpawnActor(Lv.World, TEXT("PS_Host"), TEXT("PS_Host"));
    AddPredictCam(UndrivenHost, ESensorControlMode::Group);   // no controller in the level: not driven
    SpawnActor(Lv.World, TEXT("PS_Tracked"), TEXT("PS_Tracked"), { TEXT("RS_Track") });
    SpawnActor<APropertyTrackerActor>(Lv.World, TEXT("PS_Tracker"), TEXT("PS_Tracker"));
    SpawnActor<APropertyTrackerActor>(Lv.World, TEXT("PS_Excluded"), TEXT("PS_Excluded"))->bExcludeFromCapture = true;
    SpawnActor<AStaticMeshActor>(Lv.World, TEXT("PS_SegTagged"), TEXT("PS_SegTagged"), { TEXT("RS_Seg=7") });
    SpawnActor<AStaticMeshActor>(Lv.World, TEXT("PS_SegOwn"), TEXT("PS_SegOwn"), { TEXT("PS_Seg=7") });
    SpawnActor<AStaticMeshActor>(Lv.World, TEXT("PS_Hot"), TEXT("PS_Hot"), { TEXT("RS_Thermal=45.0") });
    SpawnActor<AStaticMeshActor>(Lv.World, TEXT("PS_OwnHot"), TEXT("PS_OwnHot"), { TEXT("PS_Thermal=45.0") });
    SpawnActor(Lv.World, TEXT("PS_Bare"), TEXT("PS_Bare"), { TEXT("RS_Thermal=45.0") });
    SpawnActor(Lv.World, TEXT("PS_Plain"), TEXT("PS_Plain"));
    // A segmentation sensor with instance output OFF (PS_SegOwn's prefix is not the world's: no writer), a Stencil
    // sensor of its own prefix that writes its config.
    USemanticSegmentationSensor* WorldSeg = MakeSegSensor(
        SpawnActor(Lv.World, TEXT("PS_SegRig"), TEXT("PS_SegRig"), { TEXT("RS_Name:PS_SegRig") }), ESensorControlMode::World);
    WorldSeg->Config.bEnableInstanceOutput = false;
    MakeThermalRig(Lv.World, TEXT("PS_ThermalRig"), ESensorControlMode::World, EThermalSourceMode::Stencil)->Config.ThermalTagPrefix = TEXT("PS_Thermal=");
    // A Group segmentation sensor that writes instance maps and a Group Stencil sensor that writes its
    // config, labelling a mesh of the world's prefix / allocating for a mesh of its own prefix — and NO controller in
    // the level: not driven, so neither WILL write its mesh (it might: a controller can arrive at play).
    MakeSegSensor(SpawnActor(Lv.World, TEXT("PS_GSegRig"), TEXT("PS_GSegRig"), { TEXT("RS_Name:PS_GSegRig") }), ESensorControlMode::Group);
    UThermalSensor* GroupThermal = MakeThermalRig(Lv.World, TEXT("PS_GThermalRig"), ESensorControlMode::Group, EThermalSourceMode::Stencil);
    GroupThermal->Config.ThermalTagPrefix = TEXT("PS_GThermal=");
    AStaticMeshActor* GroupLabelled = SpawnActor<AStaticMeshActor>(Lv.World, TEXT("PS_GSegMesh"), TEXT("PS_GSegMesh"), { TEXT("RS_Seg=7") });
    AStaticMeshActor* GroupAllocated = SpawnActor<AStaticMeshActor>(Lv.World, TEXT("PS_GHot"), TEXT("PS_GHot"), { TEXT("PS_GThermal=45.0") });

    TArray<AActor*> Actors;
    FRsActorNames::CollectWorldActors(Lv.World, Actors);
    const FRsWorldSensors Sensors = FRsWorldSensors::Gather(Actors);
    // For every actor and writer: WILL exactly when a namespace is predicted (an undriven sensor —
    // PS_Host's Group camera, no controller — neither).
    TArray<FRsPredictedNamespace> Where;
    for (const AActor* Actor : Actors)
    {
        for (int32 W = 0; W < static_cast<int32>(ERsNameWriter::Count); ++W)
        {
            const ERsNameWriter Writer = static_cast<ERsNameWriter>(W);
            FRsNameRegistry::PredictNamespaces(Writer, Actor, Sensors, Where);
            TestEqual(FString::Printf(TEXT("'%s', %s: WillWrite exactly when a namespace is predicted"), *Actor->GetName(), FRsNameRegistry::WriterKey(Writer)),
                FRsNameRegistry::WillWrite(Writer, Actor, Sensors), Where.Num() > 0);
        }
    }
    // The undriven Group segmentation and thermal sensors: might, not will, no namespace.
    TArray<FString> Namespaces;
    TestTrue(TEXT("the mesh an undriven Group segmentation sensor labels: it might write it, not will"),
        FRsNameRegistry::MightWrite(ERsNameWriter::SegmentationInstance, GroupLabelled, Sensors)
        && !FRsNameRegistry::WillWrite(ERsNameWriter::SegmentationInstance, GroupLabelled, Sensors));
    FRsNameRegistry::PredictNamespaces(GroupLabelled, Sensors, Namespaces);
    TestEqual(TEXT("...and no namespace"), Namespaces.Num(), 0);
    TestTrue(TEXT("the mesh an undriven Group Stencil sensor allocates for: it might write it, not will"),
        FRsNameRegistry::MightWrite(ERsNameWriter::ThermalStencil, GroupAllocated, Sensors)
        && !FRsNameRegistry::WillWrite(ERsNameWriter::ThermalStencil, GroupAllocated, Sensors));
    FRsNameRegistry::PredictNamespaces(GroupAllocated, Sensors, Namespaces);
    TestEqual(TEXT("...and no namespace"), Namespaces.Num(), 0);

    const FRsActorNameAudit Audit = FRsActorNames::AuditWorld(Lv.World, TEXT("exported"), false);
    if (!TestTrue(FString::Printf(TEXT("the audit ran (error: %s)"), *Audit.Error), Audit.Error.IsEmpty())) { return false; }
    for (const AActor* Undriven : { static_cast<const AActor*>(UndrivenHost), static_cast<const AActor*>(GroupLabelled),
                                    static_cast<const AActor*>(GroupAllocated) })
    {
        const FRsActorNameRow* Row = AuditRowOf(Audit, Undriven);
        TestTrue(FString::Printf(TEXT("'%s', written only by an undriven Group sensor: a row, play_time_only_route, not a problem"), *Undriven->GetName()),
            Row && Row->bUntagged && Row->bPlayTimeOnlyRoute && !Row->HasProblem(false));
    }
    int32 Rows = 0, PlayTimeOnly = 0, NotRows = 0;
    for (const AActor* Actor : Actors)
    {
        const bool bMight = FRsNameRegistry::MightAnyWrite(Actor, Sensors);
        const bool bWill = FRsNameRegistry::WillAnyWrite(Actor, Sensors);
        const FRsActorNameRow* Row = AuditRowOf(Audit, Actor);
        TestEqual(FString::Printf(TEXT("'%s': a row exactly when a writer might write it"), *Actor->GetName()), Row != nullptr, bMight);
        if (Row)
        {
            TestEqual(FString::Printf(TEXT("'%s': play_time_only_route exactly when one might and none will"), *Actor->GetName()),
                Row->bPlayTimeOnlyRoute, bMight && !bWill);
            ++Rows;
            PlayTimeOnly += Row->bPlayTimeOnlyRoute ? 1 : 0;
        }
        else
        {
            ++NotRows;
        }
    }
    // Neither side empty, so the two equalities above are not about nothing.
    TestTrue(FString::Printf(TEXT("rows %d, of them play-time only %d, not rows %d: all three kinds are there"), Rows, PlayTimeOnly, NotRows),
        Rows > PlayTimeOnly && PlayTimeOnly > 0 && NotRows > 0);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRsNamesAuditPlayTimeOnlyTest,
    "RealisticSensors.Names.Audit.PlayTimeOnlyRouteIsListedNotAProblem", TestFlags)

bool FRsNamesAuditPlayTimeOnlyTest::RunTest(const FString& Parameters)
{
    // An untagged mesh actor whose only route is the RS_Seg default, and no segmentation sensor in
    // the level: the tagger stamps it (a play-time sensor would write it), the audit lists it with
    // play_time_only_route, and it is not a problem — the end of the render judges it (Q-B).
    FEditorLevel Lv;
    AStaticMeshActor* Crate = SpawnActor<AStaticMeshActor>(Lv.World, TEXT("PA_Crate"), TEXT("PA_Crate"), { TEXT("RS_Seg=7") });
    {
        const FRsActorNameAudit Audit = FRsActorNames::AuditWorld(Lv.World, TEXT("exported"), false);
        const FRsActorNameRow* Row = AuditRowOf(Audit, Crate);
        if (!TestNotNull(TEXT("it is a row of the exported audit"), Row)) { return false; }
        TestTrue(TEXT("...untagged, play_time_only_route, not a problem"), Row->bUntagged && Row->bPlayTimeOnlyRoute && !Row->HasProblem(false));
        TestTrue(TEXT("...Preview plans its stamp"), Row->Plan == ERsActorNamePlan::Stamp && Row->StampValue == TEXT("PA_Crate"));
        TestTrue(TEXT("the audit is clean"), Audit.IsClean());
        TestEqual(TEXT("...the verdict"), FString(Audit.GetVerdict()), FString(TEXT("clean")));
        const TSharedPtr<FJsonObject> Json = ParseJson(Audit.ToJson());
        const TArray<TSharedPtr<FJsonValue>>* JsonRows = nullptr;
        bool bWireSaysIt = false;
        if (Json.IsValid() && Json->TryGetArrayField(TEXT("rows"), JsonRows))
        {
            for (const TSharedPtr<FJsonValue>& V : *JsonRows)
            {
                const TSharedPtr<FJsonObject> O = V->AsObject();
                bWireSaysIt |= O->GetStringField(TEXT("path")) == Crate->GetPathName() && O->GetBoolField(TEXT("play_time_only_route"));
            }
        }
        TestTrue(TEXT("...and its JSON row says play_time_only_route"), bWireSaysIt);
    }
    // A segmentation sensor of the level that writes instance maps: the same row WILL be written.
    MakeSegSensor(SpawnActor(Lv.World, TEXT("PA_SegRig"), TEXT("PA_SegRig"), { TEXT("RS_Name:PA_SegRig") }), ESensorControlMode::World);
    {
        const FRsActorNameAudit Audit = FRsActorNames::AuditWorld(Lv.World, TEXT("exported"), false);
        const FRsActorNameRow* Row = AuditRowOf(Audit, Crate);
        TestTrue(TEXT("beside a sensor with instance output: untagged, a problem"),
            Row && Row->bUntagged && !Row->bPlayTimeOnlyRoute && Row->HasProblem(false));
        TestFalse(TEXT("...the audit is not clean"), Audit.IsClean());
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRsNamesAuditGroupCopiesTest,
    "RealisticSensors.Names.Audit.GroupCopiesUnderOwnRootsAreNotShared", TestFlags)

bool FRsNamesAuditGroupCopiesTest::RunTest(const FString& Parameters)
{
    // Q-C in the audit: a write lands in the namespace of the sensor that makes it — a Group sensor's
    // in its controller's root. Three copies of one host (a controller, a Group sensor, one RS_Name),
    // files only: each under its own root, nothing is `shared`; under one root, every row is.
    FEditorLevel Lv;
    const FName Files(RS::FileSinkName);
    TArray<AActor*> Drones;
    TArray<USensorController*> Controllers;
    for (int32 i = 0; i < 3; ++i)
    {
        AActor* Drone = SpawnActor(Lv.World, *FString::Printf(TEXT("GC_Drone_C_%d"), i), TEXT("Drone"), { TEXT("RS_Name:Drone") });
        Controllers.Add(AddPredictController(Drone, *FString::Printf(TEXT("Root%d"), i), { Files }));
        AddPredictCam(Drone, ESensorControlMode::Group);
        Drones.Add(Drone);
    }
    {
        const FRsActorNameAudit Audit = FRsActorNames::AuditWorld(Lv.World, TEXT("exported"), false);
        for (const AActor* Drone : Drones)
        {
            const FRsActorNameRow* Row = AuditRowOf(Audit, Drone);
            TestTrue(FString::Printf(TEXT("own roots: '%s' is not `shared`, and shares its name (problems: %s)"), *Drone->GetName(),
                    Row && Row->bShared ? TEXT("shared") : TEXT("")),
                Row && !Row->bShared && Row->bSharedWithUnexported && Row->SharedWithCount == 2);
        }
        TestEqual(TEXT("own roots: no `shared` row"), Audit.NumShared, 0);
    }
    for (USensorController* Controller : Controllers) { Controller->OutputPath = TEXT("RealisticSensorsTests/Names/Root0"); }
    {
        const FRsActorNameAudit Audit = FRsActorNames::AuditWorld(Lv.World, TEXT("exported"), false);
        for (const AActor* Drone : Drones)
        {
            const FRsActorNameRow* Row = AuditRowOf(Audit, Drone);
            TestTrue(FString::Printf(TEXT("one root: '%s' is `shared`"), *Drone->GetName()), Row && Row->bShared && !Row->bSharedWithUnexported);
        }
    }
    // Own roots again, and a name-addressed sink in every controller's list: the sink's namespace is
    // world-wide (the export claims' line, ADR-0039), so the three are `shared` there.
    {
        FScopedNameAddressedSink Topics(TEXT("names_audit_group_topics"));
        for (int32 i = 0; i < Controllers.Num(); ++i)
        {
            Controllers[i]->OutputPath = FString::Printf(TEXT("RealisticSensorsTests/Names/Root%d"), i);
            Controllers[i]->Sinks = { Files, Topics.Name };
        }
        const FRsActorNameAudit Audit = FRsActorNames::AuditWorld(Lv.World, TEXT("exported"), false);
        for (const AActor* Drone : Drones)
        {
            const FRsActorNameRow* Row = AuditRowOf(Audit, Drone);
            TestTrue(FString::Printf(TEXT("own roots and a name-addressed sink: '%s' is `shared`"), *Drone->GetName()),
                Row && Row->bShared && !Row->bSharedWithUnexported);
        }
        for (USensorController* Controller : Controllers) { Controller->Sinks = { Files }; }
    }

    // A Group segmentation sensor writes its instance map in ITS controller's root: two meshes it
    // labels, both `Crate`, are `shared` there; a third `Crate` that only the world session writes
    // (RS_Track) is alone in the world session's namespace.
    {
        FEditorLevel SegLv;
        AActor* SegHost = SpawnActor(SegLv.World, TEXT("GC_SegHost"), TEXT("GC_SegHost"), { TEXT("RS_Name:GC_SegHost") });
        AddPredictController(SegHost, TEXT("RootSeg"), { Files });
        MakeSegSensor(SegHost, ESensorControlMode::Group);
        AStaticMeshActor* CrateA = SpawnActor<AStaticMeshActor>(SegLv.World, TEXT("GC_CrateA"), TEXT("Crate"), { TEXT("RS_Seg=7"), TEXT("RS_Name:Crate") });
        AStaticMeshActor* CrateB = SpawnActor<AStaticMeshActor>(SegLv.World, TEXT("GC_CrateB"), TEXT("Crate"), { TEXT("RS_Seg=7"), TEXT("RS_Name:Crate") });
        AActor* CrateTracked = SpawnActor(SegLv.World, TEXT("GC_CrateTracked"), TEXT("Crate"), { TEXT("RS_Track"), TEXT("RS_Name:Crate") });
        TArray<FString> Namespaces;
        FRsNameRegistry::PredictNamespaces(CrateA, SensorsOfLevel(SegLv.World), Namespaces);
        TestTrue(FString::Printf(TEXT("precondition: a labelled crate lands in the controller's root only (it says: %s)"), *FString::Join(Namespaces, TEXT(", "))),
            Namespaces.Num() == 1 && Namespaces[0] == FSensorExportClaims::FolderKey(FSensorInterfaceUtils::ResolveOutputPath(TEXT("RealisticSensorsTests/Names/RootSeg"))));
        const FRsActorNameAudit Audit = FRsActorNames::AuditWorld(SegLv.World, TEXT("exported"), false);
        for (const AActor* Crate : { static_cast<const AActor*>(CrateA), static_cast<const AActor*>(CrateB) })
        {
            const FRsActorNameRow* Row = AuditRowOf(Audit, Crate);
            TestTrue(FString::Printf(TEXT("'%s', labelled by the Group sensor: `shared` in its root"), *Crate->GetName()), Row && Row->bShared);
        }
        const FRsActorNameRow* TrackedRow = AuditRowOf(Audit, CrateTracked);
        TestTrue(TEXT("the crate only the world session writes: not `shared` — shared_with_unexported"),
            TrackedRow && !TrackedRow->bShared && TrackedRow->bSharedWithUnexported);
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRsNamesAuditJudgedAtEndTest,
    "RealisticSensors.Names.Audit.SaysPlayTimeSensorsAreJudgedAtTheEnd", TestFlags)

bool FRsNamesAuditJudgedAtEndTest::RunTest(const FString& Parameters)
{
    // The audit sees the level, not what play adds: it says so in its JSON and on the console (S6).
    FEditorLevel Lv;
    SpawnActor(Lv.World, TEXT("PJ_Tracked"), TEXT("PJ_Tracked"), { TEXT("RS_Track"), TEXT("RS_Name:PJ_Tracked") });
    const FRsActorNameAudit Audit = FRsActorNames::AuditWorld(Lv.World, TEXT("exported"), false);
    const TSharedPtr<FJsonObject> Json = ParseJson(Audit.ToJson());
    FString Said;
    const bool bCarried = Json.IsValid() && Json->TryGetStringField(TEXT("judged_at_end"), Said);
    TestTrue(FString::Printf(TEXT("the JSON carries judged_at_end with the sentence (it says: %s)"), *Said),
        bCarried && Said.Equals(JudgedAtEndText, ESearchCase::CaseSensitive));
    struct FCapture : public FOutputDevice
    {
        TArray<FString> Lines;
        virtual void Serialize(const TCHAR* V, ELogVerbosity::Type, const FName&) override { Lines.Add(V); }
    } Out;
    FRsActorNames::PrintAudit(Audit, Out);
    TestTrue(FString::Printf(TEXT("PrintAudit prints it (it says: %s)"), *FString::Join(Out.Lines, TEXT(" / "))),
        Out.Lines.ContainsByPredicate([](const FString& Line) { return Line.Contains(JudgedAtEndText, ESearchCase::CaseSensitive); }));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRsNamesAuditSinkSpellingTest,
    "RealisticSensors.Names.Audit.SinkSpellingIsOneName", TestFlags)

bool FRsNamesAuditSinkSpellingTest::RunTest(const FString& Parameters)
{
    // In a name-addressed sink's namespace two hosts the sink spells alike are one name to it (section
    // 0; FRsNameLedger::EntriesClash): `Drone-1` and `Drone_1` are one topic token. Group copies, each
    // controller under its own root, with a topic-spelling sink in its list: both rows `shared`, each
    // listing the other; `Drone-1` and `Drone-2` are two tokens: neither.
    FEditorLevel Lv;
    FScopedNameAddressedSink Topics(TEXT("names_audit_spelling_topics"), /*bSpellsLikeATopic*/ true);
    AActor* Dash = SpawnActor(Lv.World, TEXT("SP_Dash"), TEXT("SP_Dash"), { TEXT("RS_Name:Drone-1") });
    AActor* Underscore = SpawnActor(Lv.World, TEXT("SP_Underscore"), TEXT("SP_Underscore"), { TEXT("RS_Name:Drone_1") });
    for (AActor* Host : { Dash, Underscore })
    {
        AddPredictController(Host, *Host->GetName(), { Topics.Name });
        AddPredictCam(Host, ESensorControlMode::Group);
    }
    TArray<FRsPredictedNamespace> Where;
    FRsNameRegistry::PredictNamespaces(ERsNameWriter::SensorHost, Dash, SensorsOfLevel(Lv.World), Where);
    const FRsPredictedNamespace* InSink = Where.FindByPredicate([](const FRsPredictedNamespace& P) { return P.Namespace.StartsWith(TEXT("sink|")); });
    TestTrue(FString::Printf(TEXT("precondition: the host's write is in the sink's namespace, spelled by the sink (it says: %s)"),
            InSink ? *InSink->SpelledHost : TEXT("<none>")),
        InSink && InSink->Namespace == TEXT("sink|names_audit_spelling_topics")
        && InSink->SpelledHost == FString::Printf(TEXT("/topic/Drone_1/%s"), FRsNameRegistry::HostSpellingProbeSensor()));
    {
        const FRsActorNameAudit Audit = FRsActorNames::AuditWorld(Lv.World, TEXT("exported"), false);
        const FRsActorNameRow* DashRow = AuditRowOf(Audit, Dash);
        const FRsActorNameRow* UnderscoreRow = AuditRowOf(Audit, Underscore);
        TestTrue(TEXT("`Drone-1` and `Drone_1`, one topic token: both `shared`"),
            DashRow && DashRow->bShared && UnderscoreRow && UnderscoreRow->bShared);
        TestTrue(TEXT("...each listing the other"), DashRow && DashRow->SharedWithCount == 1 && DashRow->SharedWith.Num() == 1
            && DashRow->SharedWith[0] == Underscore->GetPathName());
    }
    Underscore->Tags = { FName(TEXT("RS_Name:Drone-2")) };
    {
        const FRsActorNameAudit Audit = FRsActorNames::AuditWorld(Lv.World, TEXT("exported"), false);
        const FRsActorNameRow* DashRow = AuditRowOf(Audit, Dash);
        const FRsActorNameRow* OtherRow = AuditRowOf(Audit, Underscore);
        TestTrue(TEXT("`Drone-1` and `Drone-2`, two tokens: neither shares"),
            DashRow && !DashRow->bShared && DashRow->SharedWithCount == 0 && OtherRow && !OtherRow->bShared);
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRsNamesAuditControllerKeyTest,
    "RealisticSensors.Names.Audit.PredictedControllerKeyIsTheDriversNamespace", TestFlags)

bool FRsNamesAuditControllerKeyTest::RunTest(const FString& Parameters)
{
    // The namespace the audit predicts for a Group sensor's host write is the one the controller's
    // driver records when its session runs (FSensorCaptureDriver::GetNameNamespace) — compared with
    // the real driver, not with the same formula.
    RealisticSensorsTests::FControllerFixture Fx;
    AActor* Host = SpawnActor(Fx.World, TEXT("CK_Drone"), TEXT("CK_Drone"), { TEXT("RS_Name:CK_Drone") });
    USensorController* Controller = AddPredictController(Host, TEXT("RootKey"), { FName(RS::FileSinkName) });
    UTestSensor* Cam = AddPredictCam(Host, ESensorControlMode::Group);
    Controller->RegisterSensor(TScriptInterface<ISensorInterface>(Cam));
    TArray<FRsPredictedNamespace> Where;
    FRsNameRegistry::PredictNamespaces(ERsNameWriter::SensorHost, Host, SensorsOfLevel(Fx.World), Where);
    Controller->StartCapturing();
    const FString Recorded = Controller->GetCaptureDriver().GetNameNamespace();
    Controller->StopCapturing();
    IFileManager::Get().DeleteDirectory(*FSensorInterfaceUtils::ResolveOutputPath(TEXT("RealisticSensorsTests/Names/RootKey")),
        /*RequireExists*/ false, /*Tree*/ true);
    TestTrue(FString::Printf(TEXT("the predicted key is the driver's (predicted: %s, driver: %s)"),
            Where.Num() ? *Where[0].Namespace : TEXT("<none>"), *Recorded),
        Where.Num() == 1 && !Recorded.IsEmpty() && Where[0].Namespace == Recorded);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRsNamesPredictLiveRecorderTest,
    "RealisticSensors.Names.Predict.GameWorldReadsTheLiveRecorder", TestFlags)

bool FRsNamesPredictLiveRecorderTest::RunTest(const FString& Parameters)
{
    // In a GAME world (a session-start audit, a packaged Check) the predictions read the world's own
    // recorder: its bExportActorMetadata (TrackedActors and the property trackers' names in it) and its
    // Sinks; in an editor world, the class default's.
    FScopedNameAddressedSink Topics(TEXT("names_predict_live_topics"));
    const FString SinkNamespace = TEXT("sink|names_predict_live_topics");
    FGameLevel Lv;
    USensorWorldSubsystem* WS = Lv.World->GetSubsystem<USensorWorldSubsystem>();
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    AActor* Tracked = SpawnActor(Lv.World, TEXT("LR_Tracked"), TEXT("LR_Tracked"), { TEXT("RS_Track") });
    APropertyTrackerActor* Tracker = SpawnActor<APropertyTrackerActor>(Lv.World, TEXT("LR_Tracker"), TEXT("LR_Tracker"));
    AActor* Host = SpawnActor(Lv.World, TEXT("LR_Host"), TEXT("LR_Host"));
    AddPredictCam(Host, ESensorControlMode::World);
    const FRsWorldSensors Sensors = SensorsOfLevel(Lv.World);
    auto InSink = [&]()
    {
        TArray<FString> Namespaces;
        FRsNameRegistry::PredictNamespaces(Host, Sensors, Namespaces);
        return Namespaces.Contains(SinkNamespace);
    };
    if (!TestFalse(TEXT("precondition: the class default lists no such sink"), GetDefault<USensorWorldSubsystem>()->Sinks.Contains(Topics.Name))) { return false; }
    WS->Sinks = { FName(RS::FileSinkName) };
    TestFalse(TEXT("the recorder lists only files: no sink namespace"), InSink());
    WS->Sinks = { FName(RS::FileSinkName), Topics.Name };
    TestTrue(TEXT("the recorder lists the name-addressed sink: its namespace is predicted"), InSink());
    WS->bExportActorMetadata = true;
    TestTrue(TEXT("the recorder writes TrackedActors: RS_Track will be written"), FRsNameRegistry::WillWrite(ERsNameWriter::TrackedActor, Tracked, Sensors));
    TestTrue(TEXT("...and a captured property tracker's name in it"), FRsNameRegistry::WillWrite(ERsNameWriter::PropertyTracker, Tracker, Sensors));
    WS->bExportActorMetadata = false;
    TestFalse(TEXT("the recorder writes no TrackedActors: RS_Track will not be written"), FRsNameRegistry::WillWrite(ERsNameWriter::TrackedActor, Tracked, Sensors));
    TestTrue(TEXT("...though it might (the scope)"), FRsNameRegistry::MightWrite(ERsNameWriter::TrackedActor, Tracked, Sensors));
    TestFalse(TEXT("...nor a property tracker's name: it is a key of that file"), FRsNameRegistry::WillWrite(ERsNameWriter::PropertyTracker, Tracker, Sensors));
    TestTrue(TEXT("...though it might (the scope)"), FRsNameRegistry::MightWrite(ERsNameWriter::PropertyTracker, Tracker, Sensors));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRsNamesPredictReservedTrackerTest,
    "RealisticSensors.Names.Predict.ReservedTrackerNameIsNotWritten", TestFlags)

bool FRsNamesPredictReservedTrackerTest::RunTest(const FString& Parameters)
{
    // A property tracker under the plugin's own `properties` key `rs` (any case) is refused by the
    // session before its name is recorded (RS ADR-0047 decision 2): the prediction says the same
    // (USensorWorldSubsystem::IsReservedPropertiesKey), so two such trackers are no clash in the audit.
    // Beside them, two trackers under a project name still are.
    FEditorLevel Lv;
    APropertyTrackerActor* Lower = SpawnActor<APropertyTrackerActor>(Lv.World, TEXT("RT_TrackerLower"), TEXT("RT_TrackerLower"), { TEXT("RS_Name:rs") });
    APropertyTrackerActor* Upper = SpawnActor<APropertyTrackerActor>(Lv.World, TEXT("RT_TrackerUpper"), TEXT("RT_TrackerUpper"), { TEXT("RS_Name:RS") });
    APropertyTrackerActor* GaugeA = SpawnActor<APropertyTrackerActor>(Lv.World, TEXT("RT_GaugeA"), TEXT("RT_GaugeA"), { TEXT("RS_Name:RT_Gauge") });
    APropertyTrackerActor* GaugeB = SpawnActor<APropertyTrackerActor>(Lv.World, TEXT("RT_GaugeB"), TEXT("RT_GaugeB"), { TEXT("RS_Name:RT_Gauge") });
    const FRsWorldSensors Sensors = SensorsOfLevel(Lv.World);
    if (!TestTrue(TEXT("precondition: the recorder writes TrackedActors"), GetDefault<USensorWorldSubsystem>()->bExportActorMetadata)) { return false; }

    for (const APropertyTrackerActor* Tracker : { Lower, Upper })
    {
        TArray<FRsPredictedNamespace> Where;
        FRsNameRegistry::PredictNamespaces(ERsNameWriter::PropertyTracker, Tracker, Sensors, Where);
        TestFalse(FString::Printf(TEXT("'%s': a tracker under rs will not be written"), *Tracker->GetName()),
            FRsNameRegistry::WillWrite(ERsNameWriter::PropertyTracker, Tracker, Sensors));
        TestEqual(FString::Printf(TEXT("'%s': ...and no namespace is predicted"), *Tracker->GetName()), Where.Num(), 0);
        TestTrue(FString::Printf(TEXT("'%s': ...though it might (the scope)"), *Tracker->GetName()),
            FRsNameRegistry::MightWrite(ERsNameWriter::PropertyTracker, Tracker, Sensors));
    }
    TestTrue(TEXT("a tracker under a project name will be written"), FRsNameRegistry::WillWrite(ERsNameWriter::PropertyTracker, GaugeA, Sensors));

    const FRsActorNameAudit Audit = FRsActorNames::AuditWorld(Lv.World, TEXT("exported"), false);
    for (const APropertyTrackerActor* Tracker : { Lower, Upper })
    {
        const FRsActorNameRow* Row = AuditRowOf(Audit, Tracker);
        TestTrue(FString::Printf(TEXT("'%s': the audit reports no clash for two trackers under rs"), *Tracker->GetName()), Row && !Row->bShared);
    }
    TestTrue(TEXT("two trackers under one project name: both `shared`"),
        AuditRowOf(Audit, GaugeA) && AuditRowOf(Audit, GaugeA)->bShared && AuditRowOf(Audit, GaugeB) && AuditRowOf(Audit, GaugeB)->bShared);
    return true;
}

// ----------------------------------------------------------------------------
// Step 5: the report — what a world's writers wrote, judged from its ledger (S7, S8, S10): built by
// FRsNameReport::Build, handed off by FRsNameReports when the world ends
// ----------------------------------------------------------------------------

namespace
{
    /** A list of the report, or of its "warnings" when Warnings: empty when it has no such list. */
    const TArray<TSharedPtr<FJsonValue>>& ListOf(const TSharedPtr<FJsonObject>& Report, const TCHAR* Name, bool bWarnings = false)
    {
        static const TArray<TSharedPtr<FJsonValue>> None;
        const TSharedPtr<FJsonObject>* Warnings = nullptr;
        const TSharedPtr<FJsonObject>* From = &Report;
        if (bWarnings)
        {
            if (!Report.IsValid() || !Report->TryGetObjectField(TEXT("warnings"), Warnings)) { return None; }
            From = Warnings;
        }
        const TArray<TSharedPtr<FJsonValue>>* List = nullptr;
        return From->IsValid() && (*From)->TryGetArrayField(Name, List) ? *List : None;
    }
    const TArray<TSharedPtr<FJsonValue>>& WarningsOf(const TSharedPtr<FJsonObject>& Report, const TCHAR* Kind)
    {
        return ListOf(Report, Kind, /*bWarnings*/ true);
    }
    /** An int field of the report; -1 when it has none. */
    int32 IntOf(const TSharedPtr<FJsonObject>& O, const TCHAR* Field)
    {
        int32 Value = -1;
        return O.IsValid() && O->TryGetNumberField(Field, Value) ? Value : -1;
    }
    /** A string field; "<none>" when it has none. */
    FString StrOf(const TSharedPtr<FJsonObject>& O, const TCHAR* Field)
    {
        FString Value;
        return O.IsValid() && O->TryGetStringField(Field, Value) ? Value : FString(TEXT("<none>"));
    }
    /** A string array field as "a|b", or the "actor" of each object of an object array; "<none>". */
    FString JoinedOf(const TSharedPtr<FJsonObject>& O, const TCHAR* Field)
    {
        const TArray<TSharedPtr<FJsonValue>>* List = nullptr;
        if (!O.IsValid() || !O->TryGetArrayField(Field, List)) { return TEXT("<none>"); }
        TArray<FString> Out;
        for (const TSharedPtr<FJsonValue>& V : *List)
        {
            Out.Add(V->Type == EJson::Object ? StrOf(V->AsObject(), TEXT("actor")) : V->AsString());
        }
        return FString::Join(Out, TEXT("|"));
    }
    TSharedPtr<FJsonObject> First(const TArray<TSharedPtr<FJsonValue>>& List)
    {
        return List.Num() > 0 ? List[0]->AsObject() : nullptr;
    }
    /** Two paths as JoinedOf gives them, in either order. */
    bool IsPair(const FString& Joined, const AActor* A, const AActor* B)
    {
        return Joined == A->GetPathName() + TEXT("|") + B->GetPathName() || Joined == B->GetPathName() + TEXT("|") + A->GetPathName();
    }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRsNamesReportUnnamedTest,
    "RealisticSensors.Names.Report.Unnamed", TestFlags)

bool FRsNamesReportUnnamedTest::RunTest(const FString& Parameters)
{
    FGameLevel Lv;
    USensorWorldSubsystem* WS = Lv.World->GetSubsystem<USensorWorldSubsystem>();
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    Lv.InitializeForPlay();
    Lv.BeginPlay();
    AActor* Shed = SpawnActor(Lv.World, TEXT("RU_Shed"), TEXT("Shed"), { TEXT("RS_Track") });
    FRsNameRegistry::NameForWriting(Shed, TestWrite(ERsNameWriter::TrackedActor, ERsNameOwner::World));

    const TSharedRef<FJsonObject> Report = FRsNameReport::Build(WS->GetNameLedger(), Lv.World, 0);
    TestEqualSensitive(TEXT("schema"), StrOf(Report, TEXT("schema")), FString(TEXT("2026-10-19.1")));
    TestEqualSensitive(TEXT("world"), StrOf(Report, TEXT("world")), Lv.World->GetPathName());
    TestEqual(TEXT("since_seq: the whole ledger"), IntOf(Report, TEXT("since_seq")), 0);
    TestEqual(TEXT("one object written"), IntOf(Report, TEXT("objects")), 1);
    TestEqual(TEXT("unnamed_count"), IntOf(Report, TEXT("unnamed_count")), 1);
    const TSharedPtr<FJsonObject> Row = First(ListOf(Report, TEXT("unnamed")));
    TestEqualSensitive(TEXT("unnamed[0].actor: its path"), StrOf(Row, TEXT("actor")), Shed->GetPathName());
    TestEqualSensitive(TEXT("...name: its internal name"), StrOf(Row, TEXT("name")), FString(TEXT("RU_Shed")));
    TestEqualSensitive(TEXT("...writers"), JoinedOf(Row, TEXT("writers")), FString(TEXT("tracked_actor")));
    TestEqualSensitive(TEXT("...owners"), JoinedOf(Row, TEXT("owners")), FString(TEXT("world")));
    bool bSpawned = false;
    TestTrue(TEXT("...spawned"), Row.IsValid() && Row->TryGetBoolField(TEXT("spawned"), bSpawned) && bSpawned);
    TestEqualSensitive(TEXT("...problems"), StrOf(Row, TEXT("problems")), FString(TEXT("untagged")));
    TestEqualSensitive(TEXT("...reason: empty for a spawned actor"), StrOf(Row, TEXT("reason")), FString());
    TestEqual(TEXT("nothing shared"), IntOf(Report, TEXT("shared_count")), 0);
    TestEqual(TEXT("no warnings"), IntOf(Report, TEXT("warning_count")), 0);
    bool bJudged = false;
    TestTrue(TEXT("with the world: thermal keys judged"), Report->TryGetBoolField(TEXT("thermal_keys_judged"), bJudged) && bJudged);

    const TSharedRef<FJsonObject> NoWorld = FRsNameReport::Build(WS->GetNameLedger(), nullptr, 0);
    TestTrue(TEXT("without a world: thermal keys not judged, and it says so"),
        NoWorld->TryGetBoolField(TEXT("thermal_keys_judged"), bJudged) && !bJudged);
    TestEqual(TEXT("...the ledger's lists the same"), IntOf(NoWorld, TEXT("unnamed_count")), 1);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRsNamesReportUnnamedIsStickyTest,
    "RealisticSensors.Names.Report.UnnamedIsSticky", TestFlags)

bool FRsNamesReportUnnamedIsStickyTest::RunTest(const FString& Parameters)
{
    // Data written under an internal name is in the render whatever the actor is named later: an
    // object is unnamed when ANY of its reported entries was written unnamed (the standing is kept
    // per entry), and the later name is a rename.
    FGameLevel Lv;
    USensorWorldSubsystem* WS = Lv.World->GetSubsystem<USensorWorldSubsystem>();
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    Lv.InitializeForPlay();
    Lv.BeginPlay();
    const FRsNameWrite Write = TestWrite(ERsNameWriter::TrackedActor, ERsNameOwner::World, 0x5E55'0031);
    AActor* Gate = SpawnActor(Lv.World, TEXT("L_Gate"), TEXT("Gate"), { TEXT("RS_Track") });
    FRsNameRegistry::NameForWriting(Gate, Write);
    Gate->Tags.Add(FName(TEXT("RS_Name:Gate")));
    FRsNameRegistry::NameForWriting(Gate, Write);

    const TSharedRef<FJsonObject> Report = FRsNameReport::Build(WS->GetNameLedger(), Lv.World, 0);
    TestEqual(TEXT("written untagged, then named: still unnamed_count 1"), IntOf(Report, TEXT("unnamed_count")), 1);
    const TSharedPtr<FJsonObject> Row = First(ListOf(Report, TEXT("unnamed")));
    TestEqualSensitive(TEXT("...under the internal name it was written under"), StrOf(Row, TEXT("name")), FString(TEXT("L_Gate")));
    TestEqualSensitive(TEXT("...untagged"), StrOf(Row, TEXT("problems")), FString(TEXT("untagged")));
    TestEqualSensitive(TEXT("...and renamed lists both names, in the order written"),
        JoinedOf(First(WarningsOf(Report, TEXT("renamed"))), TEXT("names")), FString(TEXT("L_Gate|Gate")));

    // A report from after the unnamed write: the object is reported (its named entry), and not unnamed.
    const uint64 Since = WS->GetNameLedger().GetSeq();
    FRsNameRegistry::NameForWriting(Gate, Write);   // a repeat of the named entry: its LastSeq moves past Since
    TestEqual(TEXT("since a seq after the unnamed write: not unnamed"),
        IntOf(FRsNameReport::Build(WS->GetNameLedger(), Lv.World, Since), TEXT("unnamed_count")), 0);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRsNamesReportSharedTest,
    "RealisticSensors.Names.Report.SharedIsAnError", TestFlags)

bool FRsNamesReportSharedTest::RunTest(const FString& Parameters)
{
    FGameLevel Lv;
    USensorWorldSubsystem* WS = Lv.World->GetSubsystem<USensorWorldSubsystem>();
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    Lv.InitializeForPlay();
    Lv.BeginPlay();
    AActor* A = SpawnActor(Lv.World, TEXT("RS_VanA"), TEXT("VanA"), { TEXT("RS_Name:Van") });
    AActor* B = SpawnActor(Lv.World, TEXT("RS_VanB"), TEXT("VanB"), { TEXT("RS_Name:Van") });
    // ONE live Error for the clash, the moment the second is written (FRsNameLedger::Note).
    AddExpectedErrorPlain(TEXT("are both written under the name"), EAutomationExpectedErrorFlags::Contains, 1);
    const FRsNameWrite Write = TestWrite(ERsNameWriter::TrackedActor, ERsNameOwner::World);
    FRsNameRegistry::NameForWriting(A, Write);
    FRsNameRegistry::NameForWriting(B, Write);

    const TSharedRef<FJsonObject> Report = FRsNameReport::Build(WS->GetNameLedger(), Lv.World, 0);
    TestEqual(TEXT("shared_count"), IntOf(Report, TEXT("shared_count")), 1);
    const TSharedPtr<FJsonObject> Shared = First(ListOf(Report, TEXT("shared")));
    TestEqualSensitive(TEXT("shared[0].name"), StrOf(Shared, TEXT("name")), FString(TEXT("Van")));
    TestEqualSensitive(TEXT("shared[0].namespace"), StrOf(Shared, TEXT("namespace")), Write.Namespace);
    TestTrue(FString::Printf(TEXT("shared[0].actors: both (got %s)"), *JoinedOf(Shared, TEXT("actors"))), IsPair(JoinedOf(Shared, TEXT("actors")), A, B));
    const TArray<TSharedPtr<FJsonValue>>* Actors = nullptr;
    const TSharedPtr<FJsonObject> FirstActor = Shared.IsValid() && Shared->TryGetArrayField(TEXT("actors"), Actors) && Actors->Num() > 0
        ? (*Actors)[0]->AsObject() : nullptr;
    TestEqualSensitive(TEXT("...each with its writers"), JoinedOf(FirstActor, TEXT("writers")), FString(TEXT("tracked_actor")));
    TestEqualSensitive(TEXT("...and owners"), JoinedOf(FirstActor, TEXT("owners")), FString(TEXT("world")));
    TestEqual(TEXT("CountSharedNames reads the report"), WS->GetNameLedger().CountSharedNames(), 1);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRsNamesReportNamespacesTest,
    "RealisticSensors.Names.Report.NamespacesAreSeparate", TestFlags)

bool FRsNamesReportNamespacesTest::RunTest(const FString& Parameters)
{
    // Q-C: one name in two namespaces is two names. No Error either (none declared).
    FGameLevel Lv;
    USensorWorldSubsystem* WS = Lv.World->GetSubsystem<USensorWorldSubsystem>();
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    Lv.InitializeForPlay();
    Lv.BeginPlay();
    AActor* A = SpawnActor(Lv.World, TEXT("RN_VanA"), TEXT("VanA"), { TEXT("RS_Name:Van") });
    AActor* B = SpawnActor(Lv.World, TEXT("RN_VanB"), TEXT("VanB"), { TEXT("RS_Name:Van") });
    FRsNameRegistry::NameForWriting(A, TestWrite(ERsNameWriter::SensorHost, ERsNameOwner::Controller, 0, TEXT("folder|root-a")));
    FRsNameRegistry::NameForWriting(B, TestWrite(ERsNameWriter::SensorHost, ERsNameOwner::Controller, 0, TEXT("folder|root-b")));
    const TSharedRef<FJsonObject> Report = FRsNameReport::Build(WS->GetNameLedger(), Lv.World, 0);
    TestEqual(TEXT("shared_count"), IntOf(Report, TEXT("shared_count")), 0);
    TestEqual(TEXT("both reported as objects"), IntOf(Report, TEXT("objects")), 2);
    TestEqual(TEXT("no warnings"), IntOf(Report, TEXT("warning_count")), 0);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRsNamesReportRespawnTest,
    "RealisticSensors.Names.Report.RespawnIsNotShared", TestFlags)

bool FRsNamesReportRespawnTest::RunTest(const FString& Parameters)
{
    FGameLevel Lv;
    USensorWorldSubsystem* WS = Lv.World->GetSubsystem<USensorWorldSubsystem>();
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    Lv.InitializeForPlay();
    Lv.BeginPlay();
    const FRsNameWrite Write = TestWrite(ERsNameWriter::TrackedActor, ERsNameOwner::World);
    AActor* Old = SpawnActor(Lv.World, TEXT("RR_Car1"), TEXT("Car1"), { TEXT("RS_Name:Car") });
    FRsNameRegistry::NameForWriting(Old, Write);
    Old->Destroy();
    AActor* New = SpawnActor(Lv.World, TEXT("RR_Car2"), TEXT("Car2"), { TEXT("RS_Name:Car") });
    FRsNameRegistry::NameForWriting(New, Write);
    const TSharedRef<FJsonObject> Report = FRsNameReport::Build(WS->GetNameLedger(), Lv.World, 0);
    TestEqual(TEXT("a name passed on, with no overlap: shared_count 0"), IntOf(Report, TEXT("shared_count")), 0);
    TestEqual(TEXT("...two objects"), IntOf(Report, TEXT("objects")), 2);
    TestEqual(TEXT("...and no warning"), IntOf(Report, TEXT("warning_count")), 0);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRsNamesReportTrackerTest,
    "RealisticSensors.Names.Report.TrackerBesideActorIsAWarning", TestFlags)

bool FRsNamesReportTrackerTest::RunTest(const FString& Parameters)
{
    // Q-A: a property tracker and an actor under one name are a Warning, never shared.
    FGameLevel Lv;
    USensorWorldSubsystem* WS = Lv.World->GetSubsystem<USensorWorldSubsystem>();
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    Lv.InitializeForPlay();
    Lv.BeginPlay();
    AActor* Tracker = SpawnActor<APropertyTrackerActor>(Lv.World, TEXT("RT_PumpTracker"), TEXT("PumpTracker"), { TEXT("RS_Name:Pump") });
    AActor* Pump = SpawnActor(Lv.World, TEXT("RT_Pump"), TEXT("Pump"), { TEXT("RS_Track"), TEXT("RS_Name:Pump") });
    const uint64 Key = 0x5E55'0001;   // one world session's writes
    FRsNameRegistry::NameForWriting(Tracker, TestWrite(ERsNameWriter::PropertyTracker, ERsNameOwner::World, Key));
    FRsNameRegistry::NameForWriting(Pump, TestWrite(ERsNameWriter::TrackedActor, ERsNameOwner::World, Key));
    const TSharedRef<FJsonObject> Report = FRsNameReport::Build(WS->GetNameLedger(), Lv.World, 0);
    TestEqual(TEXT("shared_count"), IntOf(Report, TEXT("shared_count")), 0);
    TestEqual(TEXT("one warning"), IntOf(Report, TEXT("warning_count")), 1);
    const TSharedPtr<FJsonObject> W = First(WarningsOf(Report, TEXT("tracker_and_actor")));
    TestEqualSensitive(TEXT("tracker_and_actor[0].name"), StrOf(W, TEXT("name")), FString(TEXT("Pump")));
    TestEqualSensitive(TEXT("...namespace"), StrOf(W, TEXT("namespace")), FString(TEXT("folder|names-test")));
    TestEqualSensitive(TEXT("...tracker"), StrOf(W, TEXT("tracker")), Tracker->GetPathName());
    TestEqualSensitive(TEXT("...actor"), StrOf(W, TEXT("actor")), Pump->GetPathName());
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRsNamesReportUnwrittenTest,
    "RealisticSensors.Names.Report.UnwrittenSharerIsAWarning", TestFlags)

bool FRsNamesReportUnwrittenTest::RunTest(const FString& Parameters)
{
    // A placed actor nothing wrote, under a written name: an ambiguous lookup (S8), a Warning. The
    // other actors' names are read SILENTLY (choice 11): the third one's unsafe RS_Name would log
    // ONE Error through the lookup door, and no Error is declared here, so that would fail the test.
    // A thermal level is registered, so the thermal half (each actor's thermal key) walks the unsafe
    // one too: it logs nothing either.
    FGameLevel Lv;
    USensorWorldSubsystem* WS = Lv.World->GetSubsystem<USensorWorldSubsystem>();
    UThermalWorldSubsystem* Thermal = Lv.World->GetSubsystem<UThermalWorldSubsystem>();
    if (!WS || !Thermal) { AddError(TEXT("a world subsystem is missing")); return false; }
    AActor* Placed = SpawnActor(Lv.World, TEXT("RW_VanPlaced"), TEXT("VanPlaced"), { TEXT("RS_Name:Van") });
    SpawnActor(Lv.World, TEXT("RW_Unsafe"), TEXT("Unsafe"), { TEXT("RS_Name:a/b") });
    Lv.InitializeForPlay();
    Lv.BeginPlay();
    FThermalLevelKey LevelKey;
    LevelKey.Scope = EThermalLevelScope::ActorOverride;
    LevelKey.Name = FName(TEXT("RW_Kiln"));   // keys no actor of this world
    Thermal->RegisterLevel(LevelKey, FMaterialThermal(), FVector::ZeroVector);
    AActor* Written = SpawnActor(Lv.World, TEXT("RW_Van"), TEXT("Van"), { TEXT("RS_Name:van") });
    FRsNameRegistry::NameForWriting(Written, TestWrite(ERsNameWriter::TrackedActor, ERsNameOwner::World));

    const TSharedRef<FJsonObject> Report = FRsNameReport::Build(WS->GetNameLedger(), Lv.World, 0);
    TestEqual(TEXT("shared_count: the placed one wrote nothing"), IntOf(Report, TEXT("shared_count")), 0);
    TestEqual(TEXT("one warning"), IntOf(Report, TEXT("warning_count")), 1);
    bool bJudged = false;
    TestTrue(TEXT("precondition: the thermal keys were judged"), Report->TryGetBoolField(TEXT("thermal_keys_judged"), bJudged) && bJudged);
    const TSharedPtr<FJsonObject>* Counts = nullptr;
    TestTrue(TEXT("warning_counts: one shared_with_unwritten"), Report->TryGetObjectField(TEXT("warning_counts"), Counts)
        && IntOf(*Counts, TEXT("shared_with_unwritten")) == 1 && IntOf(*Counts, TEXT("thermal_key")) == 0);
    const TSharedPtr<FJsonObject> W = First(WarningsOf(Report, TEXT("shared_with_unwritten")));
    TestEqualSensitive(TEXT("shared_with_unwritten[0].name: the written name"), StrOf(W, TEXT("name")), FString(TEXT("van")));
    TestEqualSensitive(TEXT("...actor: the written one"), StrOf(W, TEXT("actor")), Written->GetPathName());
    TestEqualSensitive(TEXT("...others: the placed one, case ignored"), JoinedOf(W, TEXT("others")), Placed->GetPathName());
    TestEqual(TEXT("...other_count"), IntOf(W, TEXT("other_count")), 1);
    TestEqual(TEXT("without the world, not judged"), IntOf(FRsNameReport::Build(WS->GetNameLedger(), nullptr, 0), TEXT("warning_count")), 0);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRsNamesReportRenamedTest,
    "RealisticSensors.Names.Report.RenamedIsAWarning", TestFlags)

bool FRsNamesReportRenamedTest::RunTest(const FString& Parameters)
{
    // S8: one object written under two names in one render.
    FGameLevel Lv;
    USensorWorldSubsystem* WS = Lv.World->GetSubsystem<USensorWorldSubsystem>();
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    Lv.InitializeForPlay();
    Lv.BeginPlay();
    // Renamed between two sessions.
    AActor* Rover = SpawnActor(Lv.World, TEXT("RM_Rover"), TEXT("Rover"), { TEXT("RS_Name:Rover1") });
    FRsNameRegistry::NameForWriting(Rover, TestWrite(ERsNameWriter::SensorHost, ERsNameOwner::World, 0x5E55'0011));
    Rover->Tags = { FName(TEXT("RS_Name:Rover2")) };
    FRsNameRegistry::NameForWriting(Rover, TestWrite(ERsNameWriter::SensorHost, ERsNameOwner::World, 0x5E55'0012));

    const TSharedRef<FJsonObject> Report = FRsNameReport::Build(WS->GetNameLedger(), Lv.World, 0);
    TestEqual(TEXT("one warning"), IntOf(Report, TEXT("warning_count")), 1);
    const TSharedPtr<FJsonObject> W = First(WarningsOf(Report, TEXT("renamed")));
    TestEqualSensitive(TEXT("renamed[0].actor"), StrOf(W, TEXT("actor")), Rover->GetPathName());
    TestEqualSensitive(TEXT("...names, in the order written"), JoinedOf(W, TEXT("names")), FString(TEXT("Rover1|Rover2")));
    bool bDuring = true;
    TestTrue(TEXT("...between sessions: during_session false"), W.IsValid() && W->TryGetBoolField(TEXT("during_session"), bDuring) && !bDuring);

    // Renamed inside one session (a direct tag edit the lock cannot see).
    AActor* Probe = SpawnActor(Lv.World, TEXT("RM_Probe"), TEXT("Probe"), { TEXT("RS_Name:ProbeX") });
    FRsNameRegistry::NameForWriting(Probe, TestWrite(ERsNameWriter::SensorHost, ERsNameOwner::World, 0x5E55'0013));
    Probe->Tags = { FName(TEXT("RS_Name:ProbeY")) };
    FRsNameRegistry::NameForWriting(Probe, TestWrite(ERsNameWriter::SensorHost, ERsNameOwner::World, 0x5E55'0013));
    const TSharedRef<FJsonObject> Report2 = FRsNameReport::Build(WS->GetNameLedger(), Lv.World, 0);
    const TArray<TSharedPtr<FJsonValue>>& Renamed = WarningsOf(Report2, TEXT("renamed"));
    const TSharedPtr<FJsonObject> W2 = Renamed.Num() == 2 ? Renamed[1]->AsObject() : nullptr;
    TestEqualSensitive(TEXT("the second: names"), JoinedOf(W2, TEXT("names")), FString(TEXT("ProbeX|ProbeY")));
    bDuring = false;
    TestTrue(TEXT("...two names under one session key: during_session true"), W2.IsValid() && W2->TryGetBoolField(TEXT("during_session"), bDuring) && bDuring);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRsNamesReportSinceTest,
    "RealisticSensors.Names.Report.SinceASeq", TestFlags)

bool FRsNamesReportSinceTest::RunTest(const FString& Parameters)
{
    FGameLevel Lv;
    USensorWorldSubsystem* WS = Lv.World->GetSubsystem<USensorWorldSubsystem>();
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    Lv.InitializeForPlay();
    Lv.BeginPlay();
    const FRsNameWrite Write = TestWrite(ERsNameWriter::TrackedActor, ERsNameOwner::World);
    AActor* Shed1 = SpawnActor(Lv.World, TEXT("RQ_Shed1"), TEXT("Shed1"));
    AActor* Shed2 = SpawnActor(Lv.World, TEXT("RQ_Shed2"), TEXT("Shed2"));
    FRsNameRegistry::NameForWriting(Shed1, Write);
    const uint64 Since = WS->GetNameLedger().GetSeq();
    FRsNameRegistry::NameForWriting(Shed2, Write);

    const TSharedRef<FJsonObject> Report = FRsNameReport::Build(WS->GetNameLedger(), Lv.World, Since);
    TestEqual(TEXT("since_seq is written"), IntOf(Report, TEXT("since_seq")), static_cast<int32>(Since));
    TestEqual(TEXT("only the object written after it"), IntOf(Report, TEXT("objects")), 1);
    TestEqual(TEXT("unnamed_count"), IntOf(Report, TEXT("unnamed_count")), 1);
    TestEqualSensitive(TEXT("...Shed2 only"), StrOf(First(ListOf(Report, TEXT("unnamed"))), TEXT("actor")), Shed2->GetPathName());

    FRsNameRegistry::NameForWriting(Shed1, Write);   // its entry's LastSeq moves past Since
    TestEqual(TEXT("an entry written again after it is reported again"),
        IntOf(FRsNameReport::Build(WS->GetNameLedger(), Lv.World, Since), TEXT("unnamed_count")), 2);

    // Clashes and renames pair what was written after Since against EVERYTHING the ledger holds: the
    // report judges what the live Error judged (the "before Step 5" revision of the plan).
    AActor* OldVan = SpawnActor(Lv.World, TEXT("RQ_OldVan"), TEXT("OldVan"), { TEXT("RS_Name:Van") });
    AActor* Rover = SpawnActor(Lv.World, TEXT("RQ_Rover"), TEXT("Rover"), { TEXT("RS_Name:Rover1") });
    FRsNameRegistry::NameForWriting(OldVan, Write);
    FRsNameRegistry::NameForWriting(Rover, TestWrite(ERsNameWriter::SensorHost, ERsNameOwner::World, 0x5E55'0021));
    const uint64 Boundary = WS->GetNameLedger().GetSeq();
    AddExpectedErrorPlain(TEXT("are both written under the name"), EAutomationExpectedErrorFlags::Contains, 1);
    AActor* NewVan = SpawnActor(Lv.World, TEXT("RQ_NewVan"), TEXT("NewVan"), { TEXT("RS_Name:Van") });
    FRsNameRegistry::NameForWriting(NewVan, Write);
    Rover->Tags = { FName(TEXT("RS_Name:Rover2")) };
    FRsNameRegistry::NameForWriting(Rover, TestWrite(ERsNameWriter::SensorHost, ERsNameOwner::World, 0x5E55'0022));
    const TSharedRef<FJsonObject> Later = FRsNameReport::Build(WS->GetNameLedger(), Lv.World, Boundary);
    TestEqual(TEXT("a Van written after Since and one written before it, both alive: shared"), IntOf(Later, TEXT("shared_count")), 1);
    const TSharedPtr<FJsonObject> Van = First(ListOf(Later, TEXT("shared")));
    TestTrue(FString::Printf(TEXT("...with both actors, the older one too (got %s)"), *JoinedOf(Van, TEXT("actors"))), IsPair(JoinedOf(Van, TEXT("actors")), OldVan, NewVan));
    TestEqual(TEXT("...actor_count, the full count"), IntOf(Van, TEXT("actor_count")), 2);
    const TSharedPtr<FJsonObject> Renamed = First(WarningsOf(Later, TEXT("renamed")));
    TestEqualSensitive(TEXT("a rename across Since: renamed lists both names, in the order written"), JoinedOf(Renamed, TEXT("names")), FString(TEXT("Rover1|Rover2")));
    TestEqual(TEXT("...and the objects are the ones written after Since only"), IntOf(Later, TEXT("objects")), 2);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRsNamesReportSinkSpellingTest,
    "RealisticSensors.Names.Report.SinkSpellingIsOneName", TestFlags)

bool FRsNamesReportSinkSpellingTest::RunTest(const FString& Parameters)
{
    // In a name-addressed sink's namespace the report groups by the sink's spelling (section 0 of the
    // plan): "Drone-1" and "Drone_1", one topic token, are one shared name there — and two in their
    // own folders.
    FGameLevel Lv;
    USensorWorldSubsystem* WS = Lv.World->GetSubsystem<USensorWorldSubsystem>();
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    Lv.InitializeForPlay();
    Lv.BeginPlay();
    auto SinkWrite = [](const TCHAR* Root)
    {
        FRsNameWrite W = TestWrite(ERsNameWriter::SensorHost, ERsNameOwner::Controller, 0, Root);
        W.AddressSinks.Add({ FName(TEXT("topic")), TEXT("/topic/Drone_1/Sensor") });
        return W;
    };
    AddExpectedErrorPlain(TEXT("are both written under the name"), EAutomationExpectedErrorFlags::Contains, 1);
    AActor* E = SpawnActor(Lv.World, TEXT("RK_DroneE"), TEXT("DroneE"), { TEXT("RS_Name:Drone-1") });
    AActor* F = SpawnActor(Lv.World, TEXT("RK_DroneF"), TEXT("DroneF"), { TEXT("RS_Name:Drone_1") });
    FRsNameRegistry::NameForWriting(E, SinkWrite(TEXT("folder|root-e")));
    FRsNameRegistry::NameForWriting(F, SinkWrite(TEXT("folder|root-f")));

    const TSharedRef<FJsonObject> Report = FRsNameReport::Build(WS->GetNameLedger(), Lv.World, 0);
    TestEqual(TEXT("shared_count: one, in the sink's namespace"), IntOf(Report, TEXT("shared_count")), 1);
    const TSharedPtr<FJsonObject> Shared = First(ListOf(Report, TEXT("shared")));
    TestEqualSensitive(TEXT("shared[0].namespace"), StrOf(Shared, TEXT("namespace")), FString(TEXT("sink|topic")));
    TestEqualSensitive(TEXT("...name: the first entry's"), StrOf(Shared, TEXT("name")), FString(TEXT("Drone-1")));
    TestEqualSensitive(TEXT("...spelled: the sink's spelling"), StrOf(Shared, TEXT("spelled")), FString(TEXT("/topic/Drone_1/Sensor")));
    TestTrue(FString::Printf(TEXT("...actors: both (got %s)"), *JoinedOf(Shared, TEXT("actors"))), IsPair(JoinedOf(Shared, TEXT("actors")), E, F));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRsNamesReportThermalKeyTest,
    "RealisticSensors.Names.Report.ThermalKeyIsAWarning", TestFlags)

bool FRsNamesReportThermalKeyTest::RunTest(const FString& Parameters)
{
    // S8: a thermal level keyed by a name another object is written under. A level's key names no
    // actor: every live actor whose key it is reads that level (RS::Thermal::MakeActorKeyName's
    // NOTE). A thermal key is world-wide: two writes in two namespaces share nothing, and the
    // Warning still holds.
    FGameLevel Lv;
    USensorWorldSubsystem* WS = Lv.World->GetSubsystem<USensorWorldSubsystem>();
    UThermalWorldSubsystem* Thermal = Lv.World->GetSubsystem<UThermalWorldSubsystem>();
    if (!WS || !Thermal) { AddError(TEXT("a world subsystem is missing")); return false; }
    Lv.InitializeForPlay();
    Lv.BeginPlay();
    AActor* Kiln = SpawnActor(Lv.World, TEXT("RH_Kiln"), TEXT("Kiln"), { TEXT("RS_Name:Kiln") });
    FRsNameRegistry::NameForWriting(Kiln, TestWrite(ERsNameWriter::SensorHost, ERsNameOwner::Manual, 0, TEXT("folder|root-kiln")));
    FThermalLevelKey Key;
    Key.Scope = EThermalLevelScope::ActorOverride;
    Key.Name = RS::Thermal::MakeActorKeyName(Kiln);
    Thermal->RegisterLevel(Key, FMaterialThermal(), Kiln->GetActorLocation());
    TestEqual(TEXT("an object written under its own level's key: no warning"),
        IntOf(FRsNameReport::Build(WS->GetNameLedger(), Lv.World, 0), TEXT("warning_count")), 0);

    AActor* Oven = SpawnActor(Lv.World, TEXT("RH_Oven"), TEXT("Oven"), { TEXT("RS_Name:Kiln") });
    FRsNameRegistry::NameForWriting(Oven, TestWrite(ERsNameWriter::SensorHost, ERsNameOwner::Manual, 0, TEXT("folder|root-oven")));
    const TSharedRef<FJsonObject> Report = FRsNameReport::Build(WS->GetNameLedger(), Lv.World, 0);
    TestEqual(TEXT("shared_count: two namespaces"), IntOf(Report, TEXT("shared_count")), 0);
    const TArray<TSharedPtr<FJsonValue>>& Keys = WarningsOf(Report, TEXT("thermal_key"));
    TestEqual(TEXT("two thermal_key warnings: each object, beside the other actor that keys the level"), Keys.Num(), 2);
    TArray<FString> Pairs;
    for (const TSharedPtr<FJsonValue>& V : Keys)
    {
        Pairs.Add(StrOf(V->AsObject(), TEXT("name")) + TEXT(":") + StrOf(V->AsObject(), TEXT("actor")) + TEXT(">") + StrOf(V->AsObject(), TEXT("thermal_actor")));
    }
    TestTrue(FString::Printf(TEXT("...the oven beside the kiln (got %s)"), *FString::Join(Pairs, TEXT(" "))),
        Pairs.Contains(TEXT("Kiln:") + Oven->GetPathName() + TEXT(">") + Kiln->GetPathName()));
    TestTrue(TEXT("...and the kiln beside the oven"), Pairs.Contains(TEXT("Kiln:") + Kiln->GetPathName() + TEXT(">") + Oven->GetPathName()));
    TestEqual(TEXT("warning_count"), IntOf(Report, TEXT("warning_count")), 2);
    return true;
}

// ----------------------------------------------------------------------------
// Ported from RealisticSensors.Export.SharedActorName.* (the world recorder's shared-name list,
// deleted): the rules that survive, on the ledger's ONE clash Error per name and the report.
// ----------------------------------------------------------------------------

namespace
{
    /** An actor with a movable root. NameTag: a whole tag ("RS_Name=Dup"), or null for none. */
    AActor* SpawnNamed(UWorld* World, const TCHAR* ActorName, const TCHAR* NameTag, bool bTracked)
    {
        AActor* A = SpawnActor(World, ActorName, nullptr);
        if (NameTag) { A->Tags.Add(FName(NameTag)); }
        if (bTracked) { A->Tags.Add(FName(TEXT("RS_Track"))); }
        return A;
    }

    /** A labeled static-mesh actor a segmentation sensor registers (class 7 by a numeric tag). */
    AStaticMeshActor* SpawnSegmented(UWorld* World, const TCHAR* ActorName, const TCHAR* NameTag)
    {
        FActorSpawnParameters P;
        P.Name = FName(ActorName);
        AStaticMeshActor* A = World->SpawnActor<AStaticMeshActor>(AStaticMeshActor::StaticClass(), FTransform::Identity, P);
        A->Tags.Add(FName(TEXT("RS_Seg=7")));
        if (NameTag) { A->Tags.Add(FName(NameTag)); }
        return A;
    }

    /** A segmentation sensor the WORLD session drives, not initialized: the session start does that. */
    USemanticSegmentationSensor* AddWorldSegSensor(USensorWorldSubsystem* WS, AActor* Host, bool bAutoTrackInstances)
    {
        USemanticSegmentationSensor* Seg = MakeSegSensor(Host, ESensorControlMode::World, TEXT("PortSeg"));
        Seg->Config.bAutoTrackInstances = bAutoTrackInstances;
        WS->RegisterSensor(TScriptInterface<ISensorInterface>(Seg));
        return Seg;
    }

    /** A Manual segmentation sensor writing under Dir (absolute). */
    USemanticSegmentationSensor* AddManualSegSensor(AActor* Host, const FString& Dir)
    {
        USemanticSegmentationSensor* Seg = MakeSegSensor(Host, ESensorControlMode::Manual, TEXT("PortSeg"));
        Seg->GetCommonSettings().OutputPath = Dir;
        return Seg;
    }

    UTestSensor* AddWorldTestSensor(USensorWorldSubsystem* WS, AActor* Host, const TCHAR* Name)
    {
        UTestSensor* S = NewObject<UTestSensor>(Host, FName(Name));
        S->GetCommonSettings().ControlMode = ESensorControlMode::World;
        S->GetCommonSettings().bExportConfigMetadata = false;
        Host->AddInstanceComponent(S);
        S->RegisterComponent();
        WS->RegisterSensor(TScriptInterface<ISensorInterface>(S));
        return S;
    }

    /** One copy of a "drone" Blueprint: its own controller, writing files under RealisticSensorsTests/<RootLeaf>. */
    struct FPortRig
    {
        AActor* Actor = nullptr;
        USensorController* Controller = nullptr;
        UTestSensor* Sensor = nullptr;
    };
    FPortRig MakePortRig(UWorld* World, const TCHAR* ActorName, const TCHAR* NameTag, const TCHAR* RootLeaf)
    {
        FPortRig Rig;
        Rig.Actor = SpawnNamed(World, ActorName, NameTag, /*bTracked*/ false);
        Rig.Controller = NewObject<USensorController>(Rig.Actor);
        Rig.Controller->OutputPath = FString(TEXT("RealisticSensorsTests")) / RootLeaf;
        Rig.Controller->Sinks = { FName(RS::FileSinkName) };
        Rig.Actor->AddInstanceComponent(Rig.Controller);
        Rig.Controller->RegisterComponent();
        Rig.Sensor = NewObject<UTestSensor>(Rig.Actor, FName(TEXT("Cam")));
        Rig.Sensor->GetCommonSettings().ControlMode = ESensorControlMode::Group;
        Rig.Sensor->GetCommonSettings().bExportConfigMetadata = false;
        Rig.Actor->AddInstanceComponent(Rig.Sensor);
        Rig.Sensor->RegisterComponent();
        Rig.Controller->RegisterSensor(TScriptInterface<ISensorInterface>(Rig.Sensor));
        return Rig;
    }

    /** One synchronous capture of a Manual session; its files are on disk when it returns true. */
    bool CaptureOnce(USensorWorldSubsystem* WS)
    {
        int64 Frame = 0; TArray<FSensorCaptureReport> Report; bool bFlushed = false; double FlushMs = 0.0; FString Error;
        return WS->CaptureManual(Frame, Report, bFlushed, FlushMs, Error) && bFlushed;
    }

    TSharedPtr<FJsonObject> InvokeRpc(USensorApiSubsystem* Api, const TCHAR* Method, const TSharedPtr<FJsonObject>& Params = nullptr)
    {
        int32 Code = 0;
        FString Msg;
        return Api->InvokeMethod(Method, Params.IsValid() ? Params : MakeShared<FJsonObject>(), Code, Msg);
    }

    /** A reply's `actor_names`, or null. */
    TSharedPtr<FJsonObject> ActorNamesOf(const TSharedPtr<FJsonObject>& Reply)
    {
        const TSharedPtr<FJsonObject>* Report = nullptr;
        return Reply.IsValid() && Reply->TryGetObjectField(TEXT("actor_names"), Report) ? *Report : nullptr;
    }

    /** The report's `shared` entry whose name is Name (case ignored), or null. */
    TSharedPtr<FJsonObject> SharedNamed(const TSharedPtr<FJsonObject>& Report, const TCHAR* Name)
    {
        for (const TSharedPtr<FJsonValue>& V : ListOf(Report, TEXT("shared")))
        {
            if (StrOf(V->AsObject(), TEXT("name")).Equals(Name, ESearchCase::IgnoreCase)) { return V->AsObject(); }
        }
        return nullptr;
    }

    /** The `actor_name` of every actor in an instance_map.json, sorted; empty when it does not read. */
    TArray<FString> ActorNamesInMap(const FString& MapPath)
    {
        TArray<FString> Names;
        FString Json;
        const TArray<TSharedPtr<FJsonValue>>* Actors = nullptr;
        const TSharedPtr<FJsonObject> Root = FFileHelper::LoadFileToString(Json, *MapPath) ? ParseJson(Json) : nullptr;
        if (Root.IsValid() && Root->TryGetArrayField(TEXT("actors"), Actors))
        {
            for (const TSharedPtr<FJsonValue>& V : *Actors) { Names.Add(V->AsObject()->GetStringField(TEXT("actor_name"))); }
        }
        Names.Sort();
        return Names;
    }

    FString PortDir(const TCHAR* Leaf)
    {
        return FPaths::Combine(FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir()), TEXT("RealisticSensorsTests"), Leaf);
    }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRsNamesReportTrackedPairTest,
    "RealisticSensors.Names.Report.TrackedPairAtSessionStart", TestFlags)

bool FRsNamesReportTrackedPairTest::RunTest(const FString& Parameters)
{
    // The duplicate-in-the-editor case: the copy keeps the original's RS_Name. Both are tracked and
    // both records are written under the one name; ONE Error says it, and the replies report it.
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = Fx.World ? Fx.World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    USensorApiSubsystem* Api = Fx.World ? Fx.World->GetSubsystem<USensorApiSubsystem>() : nullptr;
    if (!WS || !Api) { AddError(TEXT("world subsystems missing")); return false; }
    WS->Sinks = { FName(RS::FileSinkName) };
    DeleteSession(TEXT("Names_TrackedPair"));
    AActor* A = SpawnNamed(Fx.World, TEXT("Crate_A"), TEXT("RS_Name:Crate"), /*bTracked*/ true);
    AActor* B = SpawnNamed(Fx.World, TEXT("Crate_B"), TEXT("RS_Name:Crate"), /*bTracked*/ true);

    AddExpectedErrorPlain(ClashText, EAutomationExpectedErrorFlags::Contains, 1);
    FLineCapture Errors({ ClashText });
    TSharedPtr<FJsonObject> P = MakeShared<FJsonObject>();
    P->SetStringField(TEXT("session_name"), TEXT("Names_TrackedPair"));
    P->SetStringField(TEXT("mode"), TEXT("Manual"));
    P->SetStringField(TEXT("output_path"), TEXT("RealisticSensorsTests"));
    const TSharedPtr<FJsonObject> Start = InvokeRpc(Api, TEXT("start_recording"), P);
    if (!TestTrue(TEXT("the session started"), Start.IsValid())) { return false; }
    if (TestEqual(TEXT("ONE clash Error"), Errors.Lines.Num(), 1))
    {
        const FString& E = Errors.Lines[0];
        for (const FString& Needle : { FString(TEXT("'Crate'")), A->GetPathName(), B->GetPathName(),
                                       FString(TEXT("cannot be told apart by name")), FString(TEXT("Give each its own RS_Name")) })
        {
            TestTrue(FString::Printf(TEXT("the Error says \"%s\""), *Needle), E.Contains(Needle));
        }
    }
    TestEqual(TEXT("nothing is refused: both are tracked"), WS->GetTrackedActorCount(), 2);
    if (TestTrue(TEXT("a capture ran and its files are on disk"), CaptureOnce(WS)))
    {
        TestEqual(TEXT("both records are written, under the one name"), TrackedNamesOfFrame0(TEXT("Names_TrackedPair")),
            TArray<FString>{ TEXT("Crate"), TEXT("Crate") });
    }
    for (const TCHAR* Method : { TEXT("start_recording"), TEXT("get_recording_status") })
    {
        const TSharedPtr<FJsonObject> Report = ActorNamesOf(FCString::Strcmp(Method, TEXT("start_recording")) == 0 ? Start : InvokeRpc(Api, TEXT("get_recording_status")));
        const TSharedPtr<FJsonObject> Crate = SharedNamed(Report, TEXT("Crate"));
        TestEqual(FString::Printf(TEXT("%s: one shared name"), Method), IntOf(Report, TEXT("shared_count")), 1);
        TestTrue(FString::Printf(TEXT("%s: 'Crate', both actors"), Method), Crate.IsValid() && IsPair(JoinedOf(Crate, TEXT("actors")), A, B));
        TestEqual(FString::Printf(TEXT("%s: actor_count"), Method), IntOf(Crate, TEXT("actor_count")), 2);
        TestTrue(FString::Printf(TEXT("%s: in the session root's namespace"), Method), StrOf(Crate, TEXT("namespace")).StartsWith(TEXT("folder|")));
    }
    WS->StopRecording();
    TestEqual(TEXT("after the stop the status still reports it"), IntOf(ActorNamesOf(InvokeRpc(Api, TEXT("get_recording_status"))), TEXT("shared_count")), 1);
    DeleteSession(TEXT("Names_TrackedPair"));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRsNamesReportCaseTest,
    "RealisticSensors.Names.Report.NamesDifferingByCase", TestFlags)

bool FRsNamesReportCaseTest::RunTest(const FString& Parameters)
{
    // Two folders on a case-sensitive disk, one on Windows; one actor to every name lookup.
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = Fx.World ? Fx.World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    AActor* A = SpawnNamed(Fx.World, TEXT("CaseHost_A"), TEXT("RS_Name=Truck"), /*bTracked*/ true);
    AActor* B = SpawnNamed(Fx.World, TEXT("CaseHost_B"), TEXT("RS_Name=truck"), /*bTracked*/ true);
    AddExpectedErrorPlain(ClashText, EAutomationExpectedErrorFlags::Contains, 1);
    TestTrue(TEXT("the session started"), StartManual(WS, TEXT("Names_Case")));
    const TSharedRef<FJsonObject> Report = SessionReportOf(WS);
    TestEqual(TEXT("one shared name, not one per spelling"), IntOf(Report, TEXT("shared_count")), 1);
    const TSharedPtr<FJsonObject> Truck = SharedNamed(Report, TEXT("TRUCK"));
    TestTrue(TEXT("...both actors"), Truck.IsValid() && IsPair(JoinedOf(Truck, TEXT("actors")), A, B));
    TestTrue(TEXT("...named as one of them spells it"), StrOf(Truck, TEXT("name")) == TEXT("Truck") || StrOf(Truck, TEXT("name")) == TEXT("truck"));
    WS->StopRecording();
    DeleteSession(TEXT("Names_Case"));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRsNamesReportMidSessionTest,
    "RealisticSensors.Names.Report.MidSessionArrival", TestFlags)

bool FRsNamesReportMidSessionTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = Fx.World ? Fx.World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    USensorApiSubsystem* Api = Fx.World ? Fx.World->GetSubsystem<USensorApiSubsystem>() : nullptr;
    if (!WS || !Api) { AddError(TEXT("world subsystems missing")); return false; }
    AActor* First = SpawnNamed(Fx.World, TEXT("Late_A"), TEXT("RS_Name=Late"), /*bTracked*/ true);
    FLineCapture Errors({ ClashText });
    TestTrue(TEXT("the session started"), StartManual(WS, TEXT("Names_MidSession")));
    TestEqual(TEXT("one written: nothing to say"), Errors.Lines.Num(), 0);
    // A spawned actor's tags are read ONE TICK after it spawns: it is taken in, and written, then.
    AActor* Second = SpawnNamed(Fx.World, TEXT("Late_B"), TEXT("RS_Name=Late"), /*bTracked*/ true);
    TestEqual(TEXT("not judged before its tags are read"), Errors.Lines.Num(), 0);
    AddExpectedErrorPlain(ClashText, EAutomationExpectedErrorFlags::Contains, 1);
    RealisticSensorsTests::TickWorld(Fx.World, 0.1f);
    TestEqual(TEXT("the late arrival is tracked"), WS->GetTrackedActorCount(), 2);
    if (TestEqual(TEXT("ONE Error, at its arrival"), Errors.Lines.Num(), 1))
    {
        TestTrue(TEXT("...naming both"), Errors.Lines[0].Contains(First->GetPathName()) && Errors.Lines[0].Contains(Second->GetPathName()));
    }
    const TSharedPtr<FJsonObject> Late = SharedNamed(ActorNamesOf(InvokeRpc(Api, TEXT("get_recording_status"))), TEXT("Late"));
    TestTrue(TEXT("the status reply reports the pair"), Late.IsValid() && IsPair(JoinedOf(Late, TEXT("actors")), First, Second));
    WS->StopRecording();
    DeleteSession(TEXT("Names_MidSession"));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRsNamesReportDistinctTest,
    "RealisticSensors.Names.Report.DistinctNamesAreQuiet", TestFlags)

bool FRsNamesReportDistinctTest::RunTest(const FString& Parameters)
{
    // Untagged: each under its own FName. Tagged apart: each under its own RS_Name. An unexpected
    // Error fails the test by itself.
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = Fx.World ? Fx.World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    USensorApiSubsystem* Api = Fx.World ? Fx.World->GetSubsystem<USensorApiSubsystem>() : nullptr;
    if (!WS || !Api) { AddError(TEXT("world subsystems missing")); return false; }
    SpawnNamed(Fx.World, TEXT("Plain_0"), nullptr, /*bTracked*/ true);
    SpawnNamed(Fx.World, TEXT("Plain_1"), nullptr, /*bTracked*/ true);
    SpawnNamed(Fx.World, TEXT("Tagged_0"), TEXT("RS_Name=Left"), /*bTracked*/ true);
    SpawnNamed(Fx.World, TEXT("Tagged_1"), TEXT("RS_Name=Right"), /*bTracked*/ true);
    TestTrue(TEXT("the session started"), StartManual(WS, TEXT("Names_Distinct")));
    TestEqual(TEXT("all four are tracked"), WS->GetTrackedActorCount(), 4);
    const TSharedPtr<FJsonObject> Report = ActorNamesOf(InvokeRpc(Api, TEXT("get_recording_status")));
    TestTrue(TEXT("the report is written all the same"), Report.IsValid());
    TestEqual(TEXT("...nothing shared"), IntOf(Report, TEXT("shared_count")), 0);
    WS->StopRecording();
    DeleteSession(TEXT("Names_Distinct"));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRsNamesReportSequentialTest,
    "RealisticSensors.Names.Report.SequentialReuseIsQuiet", TestFlags)

bool FRsNamesReportSequentialTest::RunTest(const FString& Parameters)
{
    // What a sequencer spawnable does in a series: one name per segment, the old actor gone before
    // the new one appears — a name passed on (S7), not shared.
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = Fx.World ? Fx.World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    AActor* Segment1 = SpawnNamed(Fx.World, TEXT("Vehicle_run1"), TEXT("RS_Name=Vehicle"), /*bTracked*/ true);
    TestTrue(TEXT("the session started"), StartManual(WS, TEXT("Names_Sequential")));
    RealisticSensorsTests::TickWorld(Fx.World, 0.1f);
    Segment1->Destroy();
    const int32 TrackedBefore = WS->GetTrackedActorCount();
    SpawnNamed(Fx.World, TEXT("Vehicle_run2"), TEXT("RS_Name=Vehicle"), /*bTracked*/ true);
    RealisticSensorsTests::TickWorld(Fx.World, 0.1f);
    TestEqual(TEXT("the successor was tracked"), WS->GetTrackedActorCount(), TrackedBefore + 1);
    TestEqual(TEXT("a name written by one live actor at a time is not shared"), IntOf(SessionReportOf(WS), TEXT("shared_count")), 0);
    WS->StopRecording();
    DeleteSession(TEXT("Names_Sequential"));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRsNamesReportHostAndTrackedTest,
    "RealisticSensors.Names.Report.SensorHostAndTrackedActor", TestFlags)

bool FRsNamesReportHostAndTrackedTest::RunTest(const FString& Parameters)
{
    // The host's name is a folder and the records' host name; the tracked actor's is TrackedActors'
    // `name`, in the same session root: a reader joining them by name gets the wrong pose.
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = Fx.World ? Fx.World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    AActor* Host = SpawnNamed(Fx.World, TEXT("Rig_Host"), TEXT("RS_Name=Rig"), /*bTracked*/ false);
    AActor* Tracked = SpawnNamed(Fx.World, TEXT("Rig_Copy"), TEXT("RS_Name=Rig"), /*bTracked*/ true);
    UTestSensor* Cam = AddWorldTestSensor(WS, Host, TEXT("Cam"));
    AddExpectedErrorPlain(ClashText, EAutomationExpectedErrorFlags::Contains, 1);
    TestTrue(TEXT("the session started"), StartManual(WS, TEXT("Names_HostAndTracked")));
    const TSharedPtr<FJsonObject> Rig = SharedNamed(SessionReportOf(WS), TEXT("Rig"));
    TestTrue(TEXT("the host and the tracked actor are shared under the name"), Rig.IsValid() && IsPair(JoinedOf(Rig, TEXT("actors")), Host, Tracked));
    TestTrue(TEXT("the sensor is recorded, not refused"), Cam->IsInitialized() && WS->FindSessionFolderRefusal(Cam) == nullptr);
    WS->StopRecording();
    DeleteSession(TEXT("Names_HostAndTracked"));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRsNamesReportHostJoinsTest,
    "RealisticSensors.Names.Report.SensorHostJoinsMidSession", TestFlags)

bool FRsNamesReportHostJoinsTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = Fx.World ? Fx.World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    AActor* Tracked = SpawnNamed(Fx.World, TEXT("Mast_Copy"), TEXT("RS_Name=Mast"), /*bTracked*/ true);
    AActor* Host = SpawnNamed(Fx.World, TEXT("Mast_Host"), TEXT("RS_Name=Mast"), /*bTracked*/ false);
    // Nothing writes the host yet: no clash; the start says the name as shared with an actor it does not write.
    AddExpectedMessagePlain(TEXT("shares ONE name with"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    TestTrue(TEXT("the session started"), StartManual(WS, TEXT("Names_HostJoins")));
    TSharedRef<FJsonObject> Report = SessionReportOf(WS);
    TestEqual(TEXT("at the start: nothing shared"), IntOf(Report, TEXT("shared_count")), 0);
    const TSharedPtr<FJsonObject> Unwritten = First(WarningsOf(Report, TEXT("shared_with_unwritten")));
    TestTrue(TEXT("...the tracked one beside the unwritten host"), StrOf(Unwritten, TEXT("actor")) == Tracked->GetPathName()
        && JoinedOf(Unwritten, TEXT("others")) == Host->GetPathName());
    // attach_sensor's path: the running WORLD session takes the sensor in, and writes its host's name.
    AddExpectedErrorPlain(ClashText, EAutomationExpectedErrorFlags::Contains, 1);
    UTestSensor* Cam = AddWorldTestSensor(WS, Host, TEXT("Cam"));
    TestTrue(TEXT("the sensor joined the running session"), Cam->IsInitialized() && WS->FindSessionFolderRefusal(Cam) == nullptr);
    Report = SessionReportOf(WS);
    TestTrue(TEXT("...now both are written: shared"), IsPair(JoinedOf(SharedNamed(Report, TEXT("Mast")), TEXT("actors")), Host, Tracked));
    TestEqual(TEXT("...and no unwritten sharer is left"), WarningsOf(Report, TEXT("shared_with_unwritten")).Num(), 0);
    WS->StopRecording();
    DeleteSession(TEXT("Names_HostJoins"));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRsNamesReportWorldAndControllerHostTest,
    "RealisticSensors.Names.Report.WorldHostAndControllerHostAreSeparateNamespaces", TestFlags)

bool FRsNamesReportWorldAndControllerHostTest::RunTest(const FString& Parameters)
{
    // One actor recorded by the world session, its twin by its own controller under its own root,
    // files only: two namespaces (Q-C), so nothing is shared, whichever starts first. A controller's
    // RUNNING session holds its host's name (the ledger's one rule for "held"): the not-held Warning
    // says the twin only while its controller does not run — once, world first.
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = Fx.World ? Fx.World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    WS->Sinks = { FName(RS::FileSinkName) };
    AActor* WorldHost = SpawnNamed(Fx.World, TEXT("Drone_C_0"), TEXT("RS_Name=Drone"), /*bTracked*/ false);
    UTestSensor* WorldCam = AddWorldTestSensor(WS, WorldHost, TEXT("Cam"));
    const FPortRig Rig = MakePortRig(Fx.World, TEXT("Drone_C_1"), TEXT("RS_Name=Drone"), TEXT("Names_TwinRoot"));
    AddExpectedMessagePlain(TEXT("shares ONE name with"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    FLineCapture NotHeld({ TEXT("shares ONE name with") });
    auto BothRecord = [&](const TCHAR* Order, int32 SaidSoFar)
    {
        TestTrue(FString::Printf(TEXT("[%s] both sensors are recorded"), Order), WorldCam->IsInitialized() && WS->FindSessionFolderRefusal(WorldCam) == nullptr
            && Rig.Sensor->IsInitialized() && Rig.Controller->FindFolderRefusal(Rig.Sensor) == nullptr);
        TestEqual(FString::Printf(TEXT("[%s] nothing shared"), Order), IntOf(SessionReportOf(WS), TEXT("shared_count")), 0);
        TestEqual(FString::Printf(TEXT("[%s] the not-held Warnings so far"), Order), NotHeld.Lines.Num(), SaidSoFar);
    };
    TestTrue(TEXT("the world session started"), StartManual(WS, TEXT("Names_TwinWorld1")));
    Rig.Controller->StartCapturing();
    BothRecord(TEXT("world first"), 1);
    Rig.Controller->StopCapturing();
    WS->StopRecording();
    Rig.Controller->StartCapturing();
    TestTrue(TEXT("the second world session started"), StartManual(WS, TEXT("Names_TwinWorld2")));
    BothRecord(TEXT("controller first: its session holds the twin, so it is not said"), 1);
    WS->StopRecording();
    Rig.Controller->StopCapturing();
    for (const TCHAR* Session : { TEXT("Names_TwinWorld1"), TEXT("Names_TwinWorld2"), TEXT("Names_TwinRoot") }) { DeleteSession(Session); }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRsNamesReportSegPairTest,
    "RealisticSensors.Names.Report.SegmentationRegisteredPair", TestFlags)

bool FRsNamesReportSegPairTest::RunTest(const FString& Parameters)
{
    // No session and no tracking: a Manual sensor's registration alone puts `actor_name` into its
    // instance_map.json — one namespace, its own folder.
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = Fx.World ? Fx.World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    const FString Dir = PortDir(TEXT("Names_SegPair"));
    IFileManager::Get().DeleteDirectory(*Dir, /*RequireExists*/ false, /*Tree*/ true);
    AStaticMeshActor* A = SpawnSegmented(Fx.World, TEXT("Pallet_A"), TEXT("RS_Name=Pallet"));
    AStaticMeshActor* B = SpawnSegmented(Fx.World, TEXT("Pallet_B"), TEXT("RS_Name=Pallet"));
    AStaticMeshActor* Other = SpawnSegmented(Fx.World, TEXT("Barrel_A"), TEXT("RS_Name=Barrel"));
    USemanticSegmentationSensor* Seg = AddManualSegSensor(Fx.HostActor, Dir);
    ISensorInterface* Life = Seg;
    AddExpectedErrorPlain(ClashText, EAutomationExpectedErrorFlags::Contains, 1);
    FLineCapture Errors({ ClashText });
    Life->InitializeSensor();
    TArray<AActor*> Registered;
    Seg->GetRegisteredActors(Registered);
    TestTrue(TEXT("all three are registered: nothing is refused"), Registered.Num() == 3 && Registered.Contains(Other));
    TestEqual(TEXT("ONE clash Error"), Errors.Lines.Num(), 1);
    const TSharedRef<FJsonObject> Report = FRsNameReport::Build(WS->GetNameLedger(), Fx.World, 0);
    TestEqual(TEXT("one shared name"), IntOf(Report, TEXT("shared_count")), 1);
    TestTrue(TEXT("...the pair's"), IsPair(JoinedOf(SharedNamed(Report, TEXT("Pallet")), TEXT("actors")), A, B));
    Seg->Rescan();
    TestEqual(TEXT("a rescan writes the same names again: not said again"), Errors.Lines.Num(), 1);
    Life->ShutdownSensor();
    IFileManager::Get().DeleteDirectory(*Dir, /*RequireExists*/ false, /*Tree*/ true);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRsNamesReportOneErrorPerNameTest,
    "RealisticSensors.Names.Report.OneErrorPerName", TestFlags)

bool FRsNamesReportOneErrorPerNameTest::RunTest(const FString& Parameters)
{
    // Not one Error per frame, nor per repeated write, nor per arrival: ONE per name for the world's
    // life (FRsNameLedger::Note). A third writer joins the report's count instead.
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = Fx.World ? Fx.World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    constexpr float Step = 0.125f;
    AActor* A = SpawnNamed(Fx.World, TEXT("Drum_A"), TEXT("RS_Name=Drum"), /*bTracked*/ true);
    AActor* B = SpawnNamed(Fx.World, TEXT("Drum_B"), TEXT("RS_Name=Drum"), /*bTracked*/ true);
    AddExpectedErrorPlain(ClashText, EAutomationExpectedErrorFlags::Contains, 1);
    FLineCapture Errors({ ClashText });
    TestTrue(TEXT("the session started"),
        WS->StartRecording(ERSRecordingMode::FixedTimestep, Step, TEXT("Names_OncePerName"), TEXT("RealisticSensorsTests")));
    TestEqual(TEXT("one Error for the shared name"), Errors.Lines.Num(), 1);
    for (int32 i = 0; i < 5; ++i) { RealisticSensorsTests::TickWorld(Fx.World, Step); }
    TestTrue(TEXT("frames were captured"), WS->GetCurrentSession().TotalFramesCaptured >= 3);
    WS->RegisterTrackedActor(B);
    const FRsNameWrite Tracked = FRsNameRegistry::WriteBy(ERsNameWriter::TrackedActor, WS->GetCaptureDriver(), *WS);
    FRsNameRegistry::NameForWriting(A, Tracked);
    FRsNameRegistry::NameForWriting(B, Tracked);
    TestEqual(TEXT("five frames and repeated writes later: still one"), Errors.Lines.Num(), 1);
    AActor* C = SpawnNamed(Fx.World, TEXT("Drum_C"), TEXT("RS_Name=Drum"), /*bTracked*/ true);
    RealisticSensorsTests::TickWorld(Fx.World, Step);
    TestEqual(TEXT("a third writer: no second Error"), Errors.Lines.Num(), 1);
    const TSharedPtr<FJsonObject> Drum = SharedNamed(SessionReportOf(WS), TEXT("Drum"));
    TestEqual(TEXT("...the report counts the three"), IntOf(Drum, TEXT("actor_count")), 3);
    TestTrue(TEXT("...and names the third"), JoinedOf(Drum, TEXT("actors")).Contains(C->GetPathName()));
    WS->StopRecording();
    DeleteSession(TEXT("Names_OncePerName"));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRsNamesReportSecondSessionTest,
    "RealisticSensors.Names.Report.SecondSessionReportsAgain", TestFlags)

bool FRsNamesReportSecondSessionTest::RunTest(const FString& Parameters)
{
    // Each session's reply reports the pair its writes make; the Error is the world's, once. A pair
    // retagged between sessions is still a clash of the RENDER's data while both live (Q-E): B was
    // written under the name in sessions 1 and 2 — and the third reply says B was renamed.
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = Fx.World ? Fx.World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    AActor* A = SpawnNamed(Fx.World, TEXT("Cone_A"), TEXT("RS_Name=Cone"), /*bTracked*/ true);
    AActor* B = SpawnNamed(Fx.World, TEXT("Cone_B"), TEXT("RS_Name=Cone"), /*bTracked*/ true);
    AddExpectedErrorPlain(ClashText, EAutomationExpectedErrorFlags::Contains, 1);
    FLineCapture Errors({ ClashText });
    TestTrue(TEXT("session 1 started"), StartManual(WS, TEXT("Names_Session")));
    TestEqual(TEXT("session 1 reports the pair"), IntOf(SessionReportOf(WS), TEXT("shared_count")), 1);
    WS->StopRecording();
    TestTrue(TEXT("session 2 started"), StartManual(WS, TEXT("Names_Session")));
    TestEqual(TEXT("session 2's reply reports the pair again"), IntOf(SessionReportOf(WS), TEXT("shared_count")), 1);
    TestEqual(TEXT("...with no second Error"), Errors.Lines.Num(), 1);
    WS->StopRecording();
    B->Tags.Remove(FName(TEXT("RS_Name=Cone")));
    B->Tags.Add(FName(TEXT("RS_Name=Cone_2")));
    TestTrue(TEXT("session 3 started"), StartManual(WS, TEXT("Names_Session")));
    const TSharedRef<FJsonObject> Third = SessionReportOf(WS);
    TestTrue(TEXT("session 3: A's write pairs with B's earlier ones in the root they share"),
        IntOf(Third, TEXT("shared_count")) == 1 && IsPair(JoinedOf(SharedNamed(Third, TEXT("Cone")), TEXT("actors")), A, B));
    const TSharedPtr<FJsonObject> Renamed = First(WarningsOf(Third, TEXT("renamed")));
    TestTrue(TEXT("...and B is renamed"), StrOf(Renamed, TEXT("actor")) == B->GetPathName() && JoinedOf(Renamed, TEXT("names")) == TEXT("Cone|Cone_2"));
    TestEqual(TEXT("...both still tracked"), WS->GetTrackedActorCount(), 2);
    WS->StopRecording();
    DeleteSession(TEXT("Names_Session"));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRsNamesReportSegAfterStopTest,
    "RealisticSensors.Names.Report.SegmentationAfterWorldStopIsAnotherNamespace", TestFlags)

bool FRsNamesReportSegAfterStopTest::RunTest(const FString& Parameters)
{
    // Tracked in a world session (its root), never segmented; a Manual segmentation sensor registers a
    // different actor of that name in ITS folder afterwards: two namespaces, nothing shared (Q-C).
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = Fx.World ? Fx.World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    const FString Dir = PortDir(TEXT("Names_SegAfterStopSeg"));   // not the session's root
    IFileManager::Get().DeleteDirectory(*Dir, /*RequireExists*/ false, /*Tree*/ true);
    AActor* Tracked = SpawnNamed(Fx.World, TEXT("Cart_Tracked"), TEXT("RS_Name=Cart"), /*bTracked*/ true);
    TestTrue(TEXT("the session started"), StartManual(WS, TEXT("Names_SegAfterStop")));
    TestEqual(TEXT("precondition: it is tracked"), WS->GetTrackedActorCount(), 1);
    WS->StopRecording();
    AStaticMeshActor* Segmented = SpawnSegmented(Fx.World, TEXT("Cart_Segmented"), TEXT("RS_Name=Cart"));
    USemanticSegmentationSensor* Seg = AddManualSegSensor(Fx.HostActor, Dir);
    ISensorInterface* Life = Seg;
    Life->InitializeSensor();
    TArray<AActor*> Registered;
    Seg->GetRegisteredActors(Registered);
    TestTrue(TEXT("precondition: the sensor registered the segmented actor only"), Registered.Num() == 1 && Registered[0] == Segmented && IsValid(Tracked));
    TestEqual(TEXT("two namespaces: nothing shared"), IntOf(FRsNameReport::Build(WS->GetNameLedger(), Fx.World, 0), TEXT("shared_count")), 0);
    Life->ShutdownSensor();
    DeleteSession(TEXT("Names_SegAfterStop"));
    IFileManager::Get().DeleteDirectory(*Dir, /*RequireExists*/ false, /*Tree*/ true);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRsNamesReportTrackersTest,
    "RealisticSensors.Names.Report.PropertyTrackersUnderOneName", TestFlags)

bool FRsNamesReportTrackersTest::RunTest(const FString& Parameters)
{
    // A tracker's name is the KEY its values are written under in TrackedActors `properties`: two
    // trackers under one name write one key — a clash among trackers. Two actors of that name clash
    // among actors. A tracker beside an actor of its name is a Warning (Q-A), never shared. ONE Error
    // for the name, which both pairs carry.
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = Fx.World ? Fx.World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    USensorApiSubsystem* Api = Fx.World ? Fx.World->GetSubsystem<USensorApiSubsystem>() : nullptr;
    if (!WS || !Api) { AddError(TEXT("world subsystems missing")); return false; }
    auto SpawnTracker = [&Fx](const TCHAR* ActorName, const TCHAR* NameTag, bool bExcluded)
    {
        APropertyTrackerActor* T = SpawnActor<APropertyTrackerActor>(Fx.World, ActorName, nullptr, { NameTag });
        T->bExcludeFromCapture = bExcluded;
        return T;
    };
    APropertyTrackerActor* A = SpawnTracker(TEXT("Meter_A"), TEXT("RS_Name=Meter"), false);
    APropertyTrackerActor* B = SpawnTracker(TEXT("Meter_B"), TEXT("RS_Name=Meter"), false);
    WS->RegisterPropertyTracker(A);
    WS->RegisterPropertyTracker(B);
    AActor* ActorA = SpawnNamed(Fx.World, TEXT("Dial_ActorA"), TEXT("RS_Name=Meter"), /*bTracked*/ true);
    AActor* ActorB = SpawnNamed(Fx.World, TEXT("Dial_ActorB"), TEXT("RS_Name=Meter"), /*bTracked*/ true);
    APropertyTrackerActor* GaugeTracker = SpawnTracker(TEXT("Gauge_Tracker"), TEXT("RS_Name=Gauge"), false);
    WS->RegisterPropertyTracker(GaugeTracker);
    AActor* Gauge = SpawnNamed(Fx.World, TEXT("Gauge_Actor"), TEXT("RS_Name=Gauge"), /*bTracked*/ true);

    AddExpectedErrorPlain(ClashText, EAutomationExpectedErrorFlags::Contains, 1);
    FLineCapture Errors({ ClashText });
    TestTrue(TEXT("the session started"), StartManual(WS, TEXT("Names_Trackers")));
    TestEqual(TEXT("ONE Error at the start: the name, whichever pair met it first"), Errors.Lines.Num(), 1);
    TSharedRef<FJsonObject> Report = SessionReportOf(WS);
    TestEqual(TEXT("one shared name: Meter (trackers among trackers, actors among actors)"), IntOf(Report, TEXT("shared_count")), 1);
    const TSharedPtr<FJsonObject> Meter = SharedNamed(Report, TEXT("Meter"));
    const FString MeterActors = JoinedOf(Meter, TEXT("actors"));
    TestTrue(FString::Printf(TEXT("...its four writers (got %s)"), *MeterActors), IntOf(Meter, TEXT("actor_count")) == 4
        && MeterActors.Contains(A->GetPathName()) && MeterActors.Contains(B->GetPathName())
        && MeterActors.Contains(ActorA->GetPathName()) && MeterActors.Contains(ActorB->GetPathName()));
    TestTrue(TEXT("Gauge is not shared: a tracker beside its actor"), !SharedNamed(Report, TEXT("Gauge")).IsValid());
    bool bGaugePair = false;
    for (const TSharedPtr<FJsonValue>& V : WarningsOf(Report, TEXT("tracker_and_actor")))
    {
        bGaugePair |= StrOf(V->AsObject(), TEXT("tracker")) == GaugeTracker->GetPathName() && StrOf(V->AsObject(), TEXT("actor")) == Gauge->GetPathName();
    }
    TestTrue(TEXT("...it is a tracker_and_actor Warning"), bGaugePair);
    TestTrue(TEXT("a running session holds a tracker under its name"), HeldUnderAnother(WS, A, TEXT("Gauge")));

    // One that registers while the session runs is written: no second Error, one more in the count.
    APropertyTrackerActor* C = SpawnTracker(TEXT("Meter_C"), TEXT("RS_Name=Meter"), false);
    WS->RegisterPropertyTracker(C);
    TestEqual(TEXT("a tracker registered mid-session: no second Error"), Errors.Lines.Num(), 1);
    TestEqual(TEXT("...one more writer of the name"), IntOf(SharedNamed(SessionReportOf(WS), TEXT("Meter")), TEXT("actor_count")), 5);
    // One excluded from capture writes nothing.
    APropertyTrackerActor* D = SpawnTracker(TEXT("Meter_D"), TEXT("RS_Name=Meter"), true);
    WS->RegisterPropertyTracker(D);
    TestEqual(TEXT("a tracker excluded from capture is not written"), IntOf(SharedNamed(SessionReportOf(WS), TEXT("Meter")), TEXT("actor_count")), 5);
    WS->StopRecording();
    // TrackedActors off: no tracker's name, and no tracked actor's, is written.
    WS->bExportActorMetadata = false;
    TestTrue(TEXT("a session without TrackedActors started"), StartManual(WS, TEXT("Names_Trackers")));
    TestEqual(TEXT("...writes neither"), IntOf(SessionReportOf(WS), TEXT("objects")), 0);
    WS->StopRecording();
    DeleteSession(TEXT("Names_Trackers"));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRsNamesReportCrowdTest,
    "RealisticSensors.Names.Report.CrowdIsOneErrorPerName", TestFlags)

bool FRsNamesReportCrowdTest::RunTest(const FString& Parameters)
{
    // A third writer is not a second Error; nor is a twentieth. The report counts every one and names
    // the first MaxActorsListed.
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = Fx.World ? Fx.World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    USensorApiSubsystem* Api = Fx.World ? Fx.World->GetSubsystem<USensorApiSubsystem>() : nullptr;
    if (!WS || !Api) { AddError(TEXT("world subsystems missing")); return false; }
    constexpr int32 PathCap = FRsNameReport::MaxActorsListed;
    constexpr int32 Crowd = PathCap + 4;
    for (int32 i = 0; i < 3; ++i) { SpawnNamed(Fx.World, *FString::Printf(TEXT("Trio_%d"), i), TEXT("RS_Name=Trio"), true); }
    for (int32 i = 0; i < Crowd; ++i) { SpawnNamed(Fx.World, *FString::Printf(TEXT("Placed_%d"), i), TEXT("RS_Name=Crowd"), true); }
    AddExpectedErrorPlain(ClashText, EAutomationExpectedErrorFlags::Contains, 2);
    FLineCapture Errors({ ClashText });
    TestTrue(TEXT("the session started"), StartManual(WS, TEXT("Names_Crowd")));
    TestEqual(TEXT("one Error per shared NAME"), Errors.Lines.Num(), 2);
    TSharedRef<FJsonObject> Report = SessionReportOf(WS);
    TestEqual(TEXT("two names shared"), IntOf(Report, TEXT("shared_count")), 2);
    TestEqual(TEXT("the trio: count 3"), IntOf(SharedNamed(Report, TEXT("Trio")), TEXT("actor_count")), 3);
    const TSharedPtr<FJsonObject> Placed = SharedNamed(Report, TEXT("Crowd"));
    TArray<FString> Listed;
    JoinedOf(Placed, TEXT("actors")).ParseIntoArray(Listed, TEXT("|"));
    TestTrue(TEXT("the crowd: every actor counted, the first paths listed"), IntOf(Placed, TEXT("actor_count")) == Crowd && Listed.Num() == PathCap);
    TestEqual(TEXT("nothing is refused: all are tracked"), WS->GetTrackedActorCount(), 3 + Crowd);
    SpawnNamed(Fx.World, TEXT("Placed_Late"), TEXT("RS_Name=Crowd"), true);
    RealisticSensorsTests::TickWorld(Fx.World, 0.1f);
    TestEqual(TEXT("an arrival under the crowd's name: no more Errors"), Errors.Lines.Num(), 2);
    TestEqual(TEXT("...one more in the status reply's count"),
        IntOf(SharedNamed(ActorNamesOf(InvokeRpc(Api, TEXT("get_recording_status"))), TEXT("Crowd")), TEXT("actor_count")), Crowd + 1);
    WS->StopRecording();
    DeleteSession(TEXT("Names_Crowd"));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRsNamesReportSegInitByStartTest,
    "RealisticSensors.Names.Report.SegmentationSensorInitializedByTheStart", TestFlags)

bool FRsNamesReportSegInitByStartTest::RunTest(const FString& Parameters)
{
    // The session start initializes a World segmentation sensor, which registers a same-named pair:
    // ONE Error, however many writes of the pair follow.
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = Fx.World ? Fx.World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    WS->Sinks = { FName(RS::FileSinkName) };
    DeleteSession(TEXT("Names_SegInitByStart"));
    AStaticMeshActor* A = SpawnSegmented(Fx.World, TEXT("Rack_A"), TEXT("RS_Name=Rack"));
    AStaticMeshActor* B = SpawnSegmented(Fx.World, TEXT("Rack_B"), TEXT("RS_Name=Rack"));
    USemanticSegmentationSensor* Seg = AddWorldSegSensor(WS, Fx.HostActor, /*bAutoTrackInstances*/ false);
    AddExpectedErrorPlain(ClashText, EAutomationExpectedErrorFlags::Contains, 1);
    FLineCapture Errors({ ClashText });
    TestTrue(TEXT("the session started"), StartManual(WS, TEXT("Names_SegInitByStart")));
    if (!TestTrue(TEXT("the session initialized the sensor"), Seg->IsInitialized())) { WS->StopRecording(); return false; }
    TestEqual(TEXT("exactly one clash Error"), Errors.Lines.Num(), 1);
    const TSharedRef<FJsonObject> Report = SessionReportOf(WS);
    TestEqual(TEXT("...one shared name: the pair in the session root only"), IntOf(Report, TEXT("shared_count")), 1);
    const TSharedPtr<FJsonObject> Rack = SharedNamed(Report, TEXT("Rack"));
    TestTrue(TEXT("...the pair is shared"), IsPair(JoinedOf(Rack, TEXT("actors")), A, B));
    // The registrations the sensor makes while BeginSession initializes it are the session's: it is
    // taken in (AssignSensorExportPath) before it is initialized, so every write carries the key.
    const uint64 Key = WS->GetCaptureDriver().GetSessionKey();
    for (const AActor* Each : { static_cast<const AActor*>(A), static_cast<const AActor*>(B) })
    {
        const FRsNameLedgerObject* O = ObjectOf(WS->GetNameLedger(), Each);
        TestTrue(FString::Printf(TEXT("%s: every entry carries the session's key and root"), *Each->GetName()),
            O && O->Entries.Num() > 0 && !O->Entries.ContainsByPredicate([Key, WS](const FRsNameLedgerEntry& E)
            {
                return E.SessionKey != Key || E.Namespace != WS->GetCaptureDriver().GetNameNamespace();
            }));
    }
    WS->StopRecording();
    DeleteSession(TEXT("Names_SegInitByStart"));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRsNamesReportAutoTrackedSegTest,
    "RealisticSensors.Names.Report.AutoTrackedSegmentationPairIsOneError", TestFlags)

bool FRsNamesReportAutoTrackedSegTest::RunTest(const FString& Parameters)
{
    // The default bAutoTrackInstances: the pair reaches the output twice — in the instance map and in
    // TrackedActors. One Error.
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = Fx.World ? Fx.World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    WS->Sinks = { FName(RS::FileSinkName) };
    DeleteSession(TEXT("Names_AutoTracked"));
    AStaticMeshActor* A = SpawnSegmented(Fx.World, TEXT("Trolley_A"), TEXT("RS_Name=Trolley"));
    AStaticMeshActor* B = SpawnSegmented(Fx.World, TEXT("Trolley_B"), TEXT("RS_Name=Trolley"));
    A->GetStaticMeshComponent()->SetMobility(EComponentMobility::Movable);
    B->GetStaticMeshComponent()->SetMobility(EComponentMobility::Movable);
    USemanticSegmentationSensor* Seg = AddWorldSegSensor(WS, Fx.HostActor, /*bAutoTrackInstances*/ true);
    AddExpectedErrorPlain(ClashText, EAutomationExpectedErrorFlags::Contains, 1);
    FLineCapture Errors({ ClashText });
    TestTrue(TEXT("the session started"), StartManual(WS, TEXT("Names_AutoTracked")));
    if (!TestTrue(TEXT("the session initialized the sensor"), Seg->IsInitialized())) { WS->StopRecording(); return false; }
    TestEqual(TEXT("precondition: both are tracked"), WS->GetTrackedActorCount(), 2);
    TestEqual(TEXT("one Error for the pair, however many outputs name it"), Errors.Lines.Num(), 1);
    const TSharedPtr<FJsonObject> Trolley = SharedNamed(SessionReportOf(WS), TEXT("Trolley"));
    TestTrue(TEXT("...shared, each actor once"), IntOf(Trolley, TEXT("actor_count")) == 2 && IsPair(JoinedOf(Trolley, TEXT("actors")), A, B));
    WS->StopRecording();
    DeleteSession(TEXT("Names_AutoTracked"));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRsNamesReportRefusedStartTest,
    "RealisticSensors.Names.Report.RefusedStartLeavesTheReportUntouched", TestFlags)

bool FRsNamesReportRefusedStartTest::RunTest(const FString& Parameters)
{
    // A refused StartRecording (a bad timestep) leaves the running session and its report as they
    // were: the replies still build from ITS begin.
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = Fx.World ? Fx.World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    SpawnNamed(Fx.World, TEXT("UnitA"), TEXT("RS_Name=Unit"), true);
    SpawnNamed(Fx.World, TEXT("UnitB"), TEXT("RS_Name=Unit"), true);
    AddExpectedErrorPlain(ClashText, EAutomationExpectedErrorFlags::Contains, 1);
    TestTrue(TEXT("the session started"), StartManual(WS, TEXT("Names_RefusedStart")));
    const FString Running = WS->GetCurrentSession().SessionId;
    const uint64 Key = WS->GetCaptureDriver().GetSessionKey();
    AddExpectedMessagePlain(TEXT("StartRecording refused"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    TestFalse(TEXT("a start with a zero timestep is refused"),
        WS->StartRecording(ERSRecordingMode::FixedTimestep, 0.0f, TEXT("Names_RefusedStart2"), TEXT("RealisticSensorsTests")));
    TestTrue(TEXT("the running session is untouched"), WS->IsRecording() && WS->GetCurrentSession().SessionId == Running
        && WS->GetCaptureDriver().GetLastSessionKey() == Key);
    TestEqual(TEXT("the report is as it was"), IntOf(SharedNamed(SessionReportOf(WS), TEXT("Unit")), TEXT("actor_count")), 2);
    SpawnNamed(Fx.World, TEXT("UnitC"), TEXT("RS_Name=Unit"), true);
    RealisticSensorsTests::TickWorld(Fx.World, 0.1f);
    TestEqual(TEXT("an arrival joins the two"), IntOf(SharedNamed(SessionReportOf(WS), TEXT("Unit")), TEXT("actor_count")), 3);
    WS->StopRecording();
    DeleteSession(TEXT("Names_RefusedStart"));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRsNamesReportTrackedOffTest,
    "RealisticSensors.Names.Report.TrackedActorsOffIsQuiet", TestFlags)

bool FRsNamesReportTrackedOffTest::RunTest(const FString& Parameters)
{
    // With TrackedActors off an RS_Track actor's name is written nowhere: nothing recorded, at the
    // start or for a late arrival. An unexpected Error fails the test by itself.
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = Fx.World ? Fx.World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    WS->bExportActorMetadata = false;
    SpawnNamed(Fx.World, TEXT("Buoy_A"), TEXT("RS_Name=Buoy"), true);
    SpawnNamed(Fx.World, TEXT("Buoy_B"), TEXT("RS_Name=Buoy"), true);
    TestTrue(TEXT("the session started"), StartManual(WS, TEXT("Names_TrackedOff")));
    SpawnNamed(Fx.World, TEXT("Buoy_C"), TEXT("RS_Name=Buoy"), true);
    AActor* D = SpawnNamed(Fx.World, TEXT("Buoy_D"), TEXT("RS_Name=Buoy"), true);
    RealisticSensorsTests::TickWorld(Fx.World, 0.1f);
    WS->RegisterTrackedActor(D);
    TestTrue(TEXT("precondition: the late actors went through RegisterTrackedActor"), WS->GetTrackedActorCount() >= 2);
    TestEqual(TEXT("nothing written"), IntOf(SessionReportOf(WS), TEXT("objects")), 0);
    WS->StopRecording();
    DeleteSession(TEXT("Names_TrackedOff"));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRsNamesReportFailedInitHostTest,
    "RealisticSensors.Names.Report.HostOfASensorThatFailedToInitializeIsNotWritten", TestFlags)

bool FRsNamesReportFailedInitHostTest::RunTest(const FString& Parameters)
{
    // A sensor the session took in that did not initialize writes nothing: its host's name is not
    // recorded — it is a live actor under a written name, said once by the not-held Warning.
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = Fx.World ? Fx.World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    SpawnNamed(Fx.World, TEXT("Pole_Copy"), TEXT("RS_Name=Pole"), true);
    AActor* Host = SpawnNamed(Fx.World, TEXT("Pole_Host"), TEXT("RS_Name=Pole"), false);
    auto AddDead = [WS](AActor* On, const TCHAR* Name)
    {
        UTestSensor* Dead = NewObject<UTestSensor>(On, FName(Name));
        Dead->GetCommonSettings().ControlMode = ESensorControlMode::World;
        Dead->GetCommonSettings().bExportConfigMetadata = false;
        Dead->bInitializeFails = true;
        On->AddInstanceComponent(Dead);
        Dead->RegisterComponent();
        WS->RegisterSensor(TScriptInterface<ISensorInterface>(Dead));
        return Dead;
    };
    UTestSensor* Dead = AddDead(Host, TEXT("Cam"));
    AddExpectedMessagePlain(TEXT("shares ONE name with"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    TestTrue(TEXT("the session started"), StartManual(WS, TEXT("Names_FailedInit")));
    TestTrue(TEXT("precondition: the sensor was taken in (not refused) and is not initialized"),
        WS->FindSessionFolderRefusal(Dead) == nullptr && !Dead->IsInitialized());
    TestNull(TEXT("its host is not in the ledger"), ObjectOf(WS->GetNameLedger(), Host));
    AActor* Host2 = SpawnNamed(Fx.World, TEXT("Pole_Host2"), TEXT("RS_Name=Pole"), false);
    UTestSensor* Dead2 = AddDead(Host2, TEXT("Cam2"));
    TestTrue(TEXT("precondition: the late sensor was taken in too, and is not initialized"),
        WS->FindSessionFolderRefusal(Dead2) == nullptr && !Dead2->IsInitialized());
    TestNull(TEXT("...nor is that one's host"), ObjectOf(WS->GetNameLedger(), Host2));
    TestEqual(TEXT("nothing shared"), IntOf(SessionReportOf(WS), TEXT("shared_count")), 0);
    WS->StopRecording();
    DeleteSession(TEXT("Names_FailedInit"));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRsNamesReportRetagBetweenSessionsTest,
    "RealisticSensors.Names.Report.RetagBetweenSessionsRenamesTheSegmentationRecord", TestFlags)

bool FRsNamesReportRetagBetweenSessionsTest::RunTest(const FString& Parameters)
{
    // A retag between two sessions of a sensor that stays initialized: the next session's
    // instance_map carries the new name (RebaseRecordsToSession), and that session's report says the
    // object was renamed. Each session writes under its own root: the old pair is not this one's.
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = Fx.World ? Fx.World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    WS->Sinks = { FName(RS::FileSinkName) };
    for (const TCHAR* Session : { TEXT("Names_Retag1"), TEXT("Names_Retag2") }) { DeleteSession(Session); }
    SpawnSegmented(Fx.World, TEXT("Crate_A"), TEXT("RS_Name:Crate"));
    AStaticMeshActor* B = SpawnSegmented(Fx.World, TEXT("Crate_B"), TEXT("RS_Name:Crate"));
    USemanticSegmentationSensor* Seg = AddWorldSegSensor(WS, Fx.HostActor, /*bAutoTrackInstances*/ false);
    AddExpectedErrorPlain(ClashText, EAutomationExpectedErrorFlags::Contains, 1);
    TestTrue(TEXT("session 1 started"), StartManual(WS, TEXT("Names_Retag1")));
    if (!TestTrue(TEXT("the session initialized the sensor"), Seg->IsInitialized())) { WS->StopRecording(); return false; }
    const FString Map1 = Seg->GetExportBasePath() / TEXT("instance_map.json");
    WS->StopRecording();
    TestTrue(FString::Printf(TEXT("precondition: session 1's map names both 'Crate' (%s)"), *Map1),
        ActorNamesInMap(Map1) == TArray<FString>{ TEXT("Crate"), TEXT("Crate") });
    B->Tags.Remove(FName(TEXT("RS_Name:Crate")));
    B->Tags.Add(FName(TEXT("RS_Name:Crate_2")));
    TestTrue(TEXT("session 2 started"), StartManual(WS, TEXT("Names_Retag2")));
    const FString Map2 = Seg->GetExportBasePath() / TEXT("instance_map.json");
    const TSharedRef<FJsonObject> Report = SessionReportOf(WS);
    TestEqual(TEXT("session 2: nothing shared in its root"), IntOf(Report, TEXT("shared_count")), 0);
    const TSharedPtr<FJsonObject> Renamed = First(WarningsOf(Report, TEXT("renamed")));
    TestTrue(TEXT("...and B was renamed"), StrOf(Renamed, TEXT("actor")) == B->GetPathName() && JoinedOf(Renamed, TEXT("names")) == TEXT("Crate|Crate_2"));
    WS->StopRecording();
    TestTrue(TEXT("precondition: session 2 writes its own map"), Map2 != Map1);
    const TArray<FString> Names2 = ActorNamesInMap(Map2);
    TestTrue(FString::Printf(TEXT("session 2's map carries the current names (it carries: %s)"), *FString::Join(Names2, TEXT(", "))),
        Names2 == TArray<FString>{ TEXT("Crate"), TEXT("Crate_2") });
    for (const TCHAR* Session : { TEXT("Names_Retag1"), TEXT("Names_Retag2") }) { DeleteSession(Session); }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRsNamesReportReactivatedTest,
    "RealisticSensors.Names.Report.ReactivatedSegmentationActorIsShared", TestFlags)

bool FRsNamesReportReactivatedTest::RunTest(const FString& Parameters)
{
    // A Manual segmentation sensor writes A under Tote, closes its period (untagged), and registers
    // B under Tote while A lives: a clash of the sensor's map's data — said as B is written. Taking
    // A back (tagged again) writes nothing new: still the one Error, still shared.
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = Fx.World ? Fx.World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    const FString Dir = PortDir(TEXT("Names_Reactivated"));
    IFileManager::Get().DeleteDirectory(*Dir, /*RequireExists*/ false, /*Tree*/ true);
    AStaticMeshActor* A = SpawnSegmented(Fx.World, TEXT("Tote_A"), TEXT("RS_Name=Tote"));
    USemanticSegmentationSensor* Seg = AddManualSegSensor(Fx.HostActor, Dir);
    FSensorInterfaceUtils::RegisterSensorWithControllers(Seg);
    ISensorInterface* Life = Seg;
    Life->InitializeSensor();
    A->Tags.Remove(FName(TEXT("RS_Seg=7")));
    Seg->RescanActor(A);
    AddExpectedErrorPlain(ClashText, EAutomationExpectedErrorFlags::Contains, 1);
    FLineCapture Errors({ ClashText });
    AStaticMeshActor* B = SpawnSegmented(Fx.World, TEXT("Tote_B"), TEXT("RS_Name=Tote"));
    Seg->RegisterInstanceActor(B);
    TestEqual(TEXT("B written under the name A was written under, A alive: ONE Error"), Errors.Lines.Num(), 1);
    A->Tags.Add(FName(TEXT("RS_Seg=7")));
    Seg->RescanActor(A);
    TArray<AActor*> Registered;
    Seg->GetRegisteredActors(Registered);
    TestTrue(TEXT("precondition: the sensor has both active again"), Registered.Num() == 2 && Registered.Contains(A) && Registered.Contains(B));
    TestEqual(TEXT("the reactivation: no second Error"), Errors.Lines.Num(), 1);
    TestTrue(TEXT("...the pair is shared"), IsPair(JoinedOf(SharedNamed(FRsNameReport::Build(WS->GetNameLedger(), Fx.World, 0), TEXT("Tote")), TEXT("actors")), A, B));
    Life->ShutdownSensor();
    FSensorInterfaceUtils::UnregisterSensorFromControllers(Seg);
    IFileManager::Get().DeleteDirectory(*Dir, /*RequireExists*/ false, /*Tree*/ true);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRsNamesReportReactivatedWithSessionTest,
    "RealisticSensors.Names.Report.ReactivatedActorIsWrittenWithTheSession", TestFlags)

bool FRsNamesReportReactivatedWithSessionTest::RunTest(const FString& Parameters)
{
    // An actor a World segmentation sensor closed (untagged) in one session is NOT re-read at the next
    // session's start (RebaseRecordsToSession reads active actors only). Taken back mid-session, it is
    // back in that session's instance map: the reactivation writes its name with the session's key.
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = Fx.World ? Fx.World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    WS->Sinks = { FName(RS::FileSinkName) };
    AStaticMeshActor* Tote = SpawnSegmented(Fx.World, TEXT("Tote_Back"), TEXT("RS_Name=ToteBack"));
    USemanticSegmentationSensor* Seg = AddWorldSegSensor(WS, Fx.HostActor, /*bAutoTrackInstances*/ false);
    TestTrue(TEXT("session 1 started"), StartManual(WS, TEXT("Names_Reactivated1")));
    if (!TestTrue(TEXT("the session initialized the sensor"), Seg->IsInitialized())) { WS->StopRecording(); return false; }
    Tote->Tags.Remove(FName(TEXT("RS_Seg=7")));
    Seg->RescanActor(Tote);
    WS->StopRecording();

    TestTrue(TEXT("session 2 started"), StartManual(WS, TEXT("Names_Reactivated2")));
    const uint64 Key2 = WS->GetCaptureDriver().GetSessionKey();
    auto HasSessionEntry = [&]()
    {
        const FRsNameLedgerObject* O = ObjectOf(WS->GetNameLedger(), Tote);
        return O && O->Entries.ContainsByPredicate([Key2](const FRsNameLedgerEntry& E)
        {
            return E.SessionKey == Key2 && E.Writer == ERsNameWriter::SegmentationInstance;
        });
    };
    TestFalse(TEXT("precondition: closed, it is not written by session 2's start"), HasSessionEntry());
    Tote->Tags.Add(FName(TEXT("RS_Seg=7")));
    Seg->RescanActor(Tote);
    TArray<AActor*> Registered;
    Seg->GetRegisteredActors(Registered);
    TestTrue(TEXT("precondition: the sensor took it back"), Registered.Contains(Tote));
    TestTrue(TEXT("the reactivation wrote its name with session 2's key"), HasSessionEntry());
    FString Held;
    TestTrue(TEXT("...so session 2 holds the name"), WS->GetNameLedger().IsHeldByRunningSession(Tote, &Held) && Held == TEXT("ToteBack"));
    WS->StopRecording();
    for (const TCHAR* Session : { TEXT("Names_Reactivated1"), TEXT("Names_Reactivated2") }) { DeleteSession(Session); }
    return true;
}

// ----------------------------------------------------------------------------
// The hand-off at the world's end, and the replies about a session
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRsNamesReportHandedOffAtWorldEndTest,
    "RealisticSensors.Names.Report.HandedOffAtWorldEnd", TestFlags)

bool FRsNamesReportHandedOffAtWorldEndTest::RunTest(const FString& Parameters)
{
    int32 Before = 0;
    {
        FGameLevel Lv;
        USensorWorldSubsystem* WS = Lv.World->GetSubsystem<USensorWorldSubsystem>();
        if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
        WS->Sinks = { FName(RS::FileSinkName) };
        Lv.InitializeForPlay();
        Lv.BeginPlay();
        SpawnActor(Lv.World, TEXT("RE_Shed"), TEXT("Shed"), { TEXT("RS_Track") });
        TestTrue(TEXT("the session started"), StartManual(WS, TEXT("Names_ReportHandOff")));
        int64 Frame = 0; TArray<FSensorCaptureReport> Captured; bool bFlushed = false; double FlushMs = 0.0; FString Error;
        TestTrue(TEXT("a capture ran"), WS->CaptureManual(Frame, Captured, bFlushed, FlushMs, Error));

        // As UWorld::EndPlay calls it (World.cpp:6208-6211), after every actor's EndPlay; UWorld::EndPlay
        // itself returns early for a test world that did not fully begin play.
        Before = FRsNameReports::GetWorldsEnded();
        static_cast<UWorldSubsystem*>(WS)->OnWorldEndPlay(*Lv.World);
        TestEqual(TEXT("one report handed off"), FRsNameReports::GetWorldsEnded(), Before + 1);
        TestFalse(TEXT("the world session was stopped first"), WS->IsRecording());
        const TSharedPtr<FJsonObject> Ended = ParseJson(FRsNameReports::EndedSince(Before));
        TestEqual(TEXT("worlds_ended"), IntOf(Ended, TEXT("worlds_ended")), Before + 1);
        TestEqual(TEXT("since"), IntOf(Ended, TEXT("since")), Before);
        TestEqual(TEXT("dropped"), IntOf(Ended, TEXT("dropped")), 0);
        const TArray<TSharedPtr<FJsonValue>>& Reports = ListOf(Ended, TEXT("reports"));
        TestEqual(TEXT("one report after Before"), Reports.Num(), 1);
        TestEqual(TEXT("...with the unnamed tracked actor"), IntOf(First(Reports), TEXT("unnamed_count")), 1);
        if (WS->IsRecording()) { WS->StopRecording(); }
    }
    TestEqual(TEXT("destroying the world afterwards hands off nothing more"), FRsNameReports::GetWorldsEnded(), Before + 1);
    DeleteSession(TEXT("Names_ReportHandOff"));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRsNamesReportHandedOffAtDeinitializeTest,
    "RealisticSensors.Names.Report.HandedOffAtDeinitialize", TestFlags)

bool FRsNamesReportHandedOffAtDeinitializeTest::RunTest(const FString& Parameters)
{
    const int32 Before = FRsNameReports::GetWorldsEnded();
    {
        // FGameLevel's destructor routes the actors' EndPlay and destroys the world, with no
        // OnWorldEndPlay: Deinitialize hands the report off.
        FGameLevel Lv;
        USensorWorldSubsystem* WS = Lv.World->GetSubsystem<USensorWorldSubsystem>();
        if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
        Lv.InitializeForPlay();
        Lv.BeginPlay();
        AActor* Shed = SpawnActor(Lv.World, TEXT("RD_Shed"), TEXT("Shed"));
        FRsNameRegistry::NameForWriting(Shed, TestWrite(ERsNameWriter::TrackedActor, ERsNameOwner::World));
    }
    TestEqual(TEXT("one report handed off"), FRsNameReports::GetWorldsEnded(), Before + 1);
    const TSharedPtr<FJsonObject> Ended = ParseJson(FRsNameReports::EndedSince(Before));
    const TArray<TSharedPtr<FJsonValue>>& Reports = ListOf(Ended, TEXT("reports"));
    TestEqual(TEXT("...one report after Before"), Reports.Num(), 1);
    TestEqual(TEXT("...with the unnamed actor"), IntOf(First(Reports), TEXT("unnamed_count")), 1);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRsNamesReportWorldsStartedTest,
    "RealisticSensors.Names.Report.WorldsStartedAreCounted", TestFlags)

bool FRsNamesReportWorldsStartedTest::RunTest(const FString& Parameters)
{
    const int32 Started = FRsNameReports::GetWorldsStarted();
    const int32 Ended = FRsNameReports::GetWorldsEnded();
    {
        FGameLevel Lv;
        TestEqual(TEXT("a game world's start is counted"), FRsNameReports::GetWorldsStarted(), Started + 1);
        TestEqual(TEXT("...and it has not ended"), FRsNameReports::GetWorldsEnded(), Ended);
    }
    TestEqual(TEXT("its destruction is counted as its end"), FRsNameReports::GetWorldsEnded(), Ended + 1);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRsNamesReportPreviewWorldsTest,
    "RealisticSensors.Names.Report.PreviewWorldsAreNotCounted", TestFlags)

bool FRsNamesReportPreviewWorldsTest::RunTest(const FString& Parameters)
{
    // render_api reads the two counters process-wide: a GamePreview world (an asset preview) keeps
    // its ledger, and raises neither counter.
    const int32 Started = FRsNameReports::GetWorldsStarted();
    const int32 Ended = FRsNameReports::GetWorldsEnded();
    {
        FWorldContext& Context = GEngine->CreateNewWorldContext(EWorldType::GamePreview);
        UWorld* World = UWorld::CreateWorld(EWorldType::GamePreview, /*bInformEngineOfWorld*/ false);
        Context.SetCurrentWorld(World);
        TestNotNull(TEXT("precondition: a GamePreview world has the subsystem (a game world)"), World->GetSubsystem<USensorWorldSubsystem>());
        TestEqual(TEXT("its start is not counted"), FRsNameReports::GetWorldsStarted(), Started);
        World->BeginTearingDown();
        World->DestroyWorld(false);
        GEngine->DestroyWorldContext(World);
        RealisticSensorsTests::FreeDestroyedTestWorlds();
    }
    TestEqual(TEXT("...nor its end"), FRsNameReports::GetWorldsEnded(), Ended);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRsNamesReportRepliesTest,
    "RealisticSensors.Names.Report.RepliesAreAboutTheSession", TestFlags)

bool FRsNamesReportRepliesTest::RunTest(const FString& Parameters)
{
    // A reply is about ITS session: built from that session's first sequence number, so what an
    // earlier session wrote is not in it (B16 of the plan's review). Set up as
    // RealisticSensors.Export.UnsafeRsNameRefused: the RPC through Api->InvokeMethod.
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = Fx.World ? Fx.World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    USensorApiSubsystem* Api = Fx.World ? Fx.World->GetSubsystem<USensorApiSubsystem>() : nullptr;
    if (!WS || !Api) { AddError(TEXT("world subsystems missing")); return false; }
    WS->Sinks = { FName(RS::FileSinkName) };
    auto Invoke = [Api](const TCHAR* Method)
    {
        int32 Code = 0;
        FString Msg;
        return Api->InvokeMethod(Method, MakeShared<FJsonObject>(), Code, Msg);
    };
    auto ActorNames = [](const TSharedPtr<FJsonObject>& Reply)
    {
        const TSharedPtr<FJsonObject>* Report = nullptr;
        return Reply.IsValid() && Reply->TryGetObjectField(TEXT("actor_names"), Report) ? *Report : TSharedPtr<FJsonObject>();
    };

    AActor* Shed1 = SpawnActor(Fx.World, TEXT("RA_Shed1"), TEXT("Shed1"), { TEXT("RS_Track") });
    TestTrue(TEXT("session 1 started"), StartManual(WS, TEXT("Names_Replies")));
    const TSharedPtr<FJsonObject> Stop1 = ActorNames(Invoke(TEXT("stop_recording")));
    TestEqualSensitive(TEXT("session 1's stop reply: Shed1"), StrOf(First(ListOf(Stop1, TEXT("unnamed"))), TEXT("actor")), Shed1->GetPathName());
    Shed1->Destroy();

    AActor* Shed2 = SpawnActor(Fx.World, TEXT("RA_Shed2"), TEXT("Shed2"), { TEXT("RS_Track") });
    DeleteSession(TEXT("Names_Replies"));
    TSharedPtr<FJsonObject> P = MakeShared<FJsonObject>();
    P->SetStringField(TEXT("session_name"), TEXT("Names_Replies"));
    P->SetStringField(TEXT("mode"), TEXT("Manual"));
    P->SetStringField(TEXT("output_path"), TEXT("RealisticSensorsTests"));
    int32 Code = 0;
    FString Msg;
    const TSharedPtr<FJsonObject> Start2 = ActorNames(Api->InvokeMethod(TEXT("start_recording"), P, Code, Msg));
    if (!TestTrue(FString::Printf(TEXT("session 2 started (%s)"), *Msg), WS->IsRecording())) { return false; }
    const uint64 Key2 = WS->GetCaptureDriver().GetSessionKey();
    const int32 Began2 = static_cast<int32>(WS->GetNameLedger().GetSessionBeganSeq(Key2));
    TestEqual(TEXT("start_recording: since session 2 began"), IntOf(Start2, TEXT("since_seq")), Began2);
    TestEqualSensitive(TEXT("...and Shed2 only"), StrOf(First(ListOf(Start2, TEXT("unnamed"))), TEXT("actor")), Shed2->GetPathName());
    const TSharedPtr<FJsonObject> Status = ActorNames(Invoke(TEXT("get_recording_status")));
    TestEqual(TEXT("get_recording_status: since session 2 began"), IntOf(Status, TEXT("since_seq")), Began2);
    const TSharedPtr<FJsonObject> Stop2 = ActorNames(Invoke(TEXT("stop_recording")));
    TestEqual(TEXT("session 2's stop reply: since session 2 began"), IntOf(Stop2, TEXT("since_seq")), Began2);
    TestTrue(TEXT("precondition: session 2 began after session 1's writes"), Began2 > 0);
    TestEqual(TEXT("...one unnamed actor"), IntOf(Stop2, TEXT("unnamed_count")), 1);
    TestEqualSensitive(TEXT("...Shed2 only"), StrOf(First(ListOf(Stop2, TEXT("unnamed"))), TEXT("actor")), Shed2->GetPathName());
    TestEqual(TEXT("with no session running, the status still reports from the last session's begin"),
        IntOf(ActorNames(Invoke(TEXT("get_recording_status"))), TEXT("since_seq")), Began2);
    DeleteSession(TEXT("Names_Replies"));
    return true;
}

// ============================================================================
// The guards (S2, S1, S12) and the timing (S13)
// ============================================================================

namespace
{
    /** The plugin's base directory, absolute; empty if the plugin is not found. */
    FString PluginBaseDir()
    {
        const TSharedPtr<IPlugin> Plugin = IPluginManager::Get().FindPlugin(TEXT("RealisticSensors"));
        return Plugin.IsValid() ? FPaths::ConvertRelativePathToFull(Plugin->GetBaseDir()) : FString();
    }

    // The guards below key every occurrence by the FUNCTION it sits in, never by the file (testbed 2.1e,
    // report item #39): a file split or move leaves them green while the rule they guard still holds,
    // and a new call site fails them wherever it is written. The scan is a brace walk over the source
    // text, not a C++ parser; when a file's braces do not balance it fails the test (CountInPluginSource)
    // rather than guess.

    bool IsIdentChar(TCHAR C) { return FChar::IsAlnum(C) || C == TEXT('_'); }

    /** Src with comments, the insides of string and character literals and preprocessor lines (with
     *  their continuations) turned to spaces. Newlines are kept, so offsets still match Src. */
    FString BlankNonCode(const FString& Src)
    {
        FString Out = Src;
        const int32 N = Src.Len();
        bool bLineStart = true;
        int32 i = 0;
        auto Blank = [&Out](int32 From, int32 To)
        {
            for (int32 k = From; k < To; ++k) { if (Out[k] != TEXT('\n')) { Out[k] = TEXT(' '); } }
        };
        while (i < N)
        {
            const TCHAR C = Src[i];
            if (bLineStart && (C == TEXT(' ') || C == TEXT('\t'))) { ++i; continue; }
            if (bLineStart && C == TEXT('#'))
            {
                int32 j = i;
                while (j < N && Src[j] != TEXT('\n'))
                {
                    if (Src[j] == TEXT('\\') && j + 1 < N && Src[j + 1] == TEXT('\n')) { j += 2; continue; }
                    if (Src[j] == TEXT('/') && j + 1 < N && Src[j + 1] == TEXT('*')) { break; }   // the comment branch blanks it
                    ++j;
                }
                Blank(i, j);
                i = j;
                bLineStart = false;
                continue;
            }
            bLineStart = false;
            if (C == TEXT('/') && i + 1 < N && Src[i + 1] == TEXT('/'))
            {
                int32 j = i;
                while (j < N && Src[j] != TEXT('\n')) { ++j; }
                Blank(i, j);
                i = j;
            }
            else if (C == TEXT('/') && i + 1 < N && Src[i + 1] == TEXT('*'))
            {
                int32 j = Src.Find(TEXT("*/"), ESearchCase::CaseSensitive, ESearchDir::FromStart, i + 2);
                j = (j == INDEX_NONE) ? N : j + 2;
                Blank(i, j);
                i = j;
            }
            else if (C == TEXT('"') || C == TEXT('\''))
            {
                int32 j = i + 1;
                while (j < N && Src[j] != C && Src[j] != TEXT('\n')) { j += (Src[j] == TEXT('\\')) ? 2 : 1; }
                Blank(i + 1, FMath::Min(j, N));
                i = j + 1;
            }
            else
            {
                bLineStart = (C == TEXT('\n'));
                ++i;
            }
        }
        return Out;
    }

    /** Skips Text's balanced Open..Close group starting at At (Text[At] == Open); returns the index after it. */
    int32 SkipGroup(const FString& Text, int32 At, TCHAR Open, TCHAR Close)
    {
        int32 Depth = 0;
        for (int32 k = At; k < Text.Len(); ++k)
        {
            Depth += (Text[k] == Open) ? 1 : (Text[k] == Close) ? -1 : 0;
            if (Depth == 0) { return k + 1; }
        }
        return Text.Len();
    }

    /** True when Text starts with Word as a whole identifier. */
    bool StartsWithWord(const FString& Text, const TCHAR* Word)
    {
        const int32 L = FCString::Strlen(Word);
        return Text.StartsWith(Word, ESearchCase::CaseSensitive) && (Text.Len() == L || !IsIdentChar(Text[L]));
    }

    /** A scope's header (the text before its '{') without what can precede a declaration: an access
     *  specifier, a UE reflection macro, a template parameter list. */
    FString StripHeader(FString H)
    {
        static const TCHAR* Prefixes[] = { TEXT("UFUNCTION"), TEXT("UPROPERTY"), TEXT("UCLASS"), TEXT("USTRUCT"), TEXT("UENUM"),
            TEXT("UINTERFACE"), TEXT("UMETA"), TEXT("GENERATED_BODY"), TEXT("GENERATED_UCLASS_BODY"), TEXT("GENERATED_USTRUCT_BODY"),
            TEXT("UE_DEPRECATED") };
        for (bool bChanged = true; bChanged;)
        {
            bChanged = false;
            H.TrimStartAndEndInline();
            for (const TCHAR* Access : { TEXT("public"), TEXT("private"), TEXT("protected") })
            {
                if (!StartsWithWord(H, Access)) { continue; }
                const FString Rest = H.Mid(FCString::Strlen(Access)).TrimStart();
                if (Rest.StartsWith(TEXT(":")) && !Rest.StartsWith(TEXT("::"))) { H = Rest.Mid(1); bChanged = true; }
            }
            for (const TCHAR* Macro : Prefixes)
            {
                if (!StartsWithWord(H, Macro)) { continue; }
                const FString Rest = H.Mid(FCString::Strlen(Macro)).TrimStart();
                if (Rest.StartsWith(TEXT("("))) { H = Rest.Mid(SkipGroup(Rest, 0, TEXT('('), TEXT(')'))); bChanged = true; }
            }
            if (StartsWithWord(H, TEXT("template")))
            {
                const FString Rest = H.Mid(8).TrimStart();
                if (Rest.StartsWith(TEXT("<"))) { H = Rest.Mid(SkipGroup(Rest, 0, TEXT('<'), TEXT('>'))); bChanged = true; }
            }
        }
        return H;
    }

    FString FirstWord(const FString& H)
    {
        int32 k = 0;
        while (k < H.Len() && IsIdentChar(H[k])) { ++k; }
        return H.Left(k);
    }

    /** The (possibly qualified) name before H's first '(', spaces around '::' dropped; empty if none. */
    FString FunctionNameOf(const FString& H)
    {
        const int32 Paren = H.Find(TEXT("("));
        if (Paren == INDEX_NONE) { return FString(); }
        int32 End = Paren;
        while (End > 0 && FChar::IsWhitespace(H[End - 1])) { --End; }
        int32 Begin = End;
        while (Begin > 0 && (IsIdentChar(H[Begin - 1]) || H[Begin - 1] == TEXT(':') || H[Begin - 1] == TEXT('~') || FChar::IsWhitespace(H[Begin - 1])))
        {
            // A space belongs to the name only beside a '::' (`A :: B`); otherwise it ends it.
            if (FChar::IsWhitespace(H[Begin - 1]))
            {
                int32 b = Begin - 1;
                while (b > 0 && FChar::IsWhitespace(H[b - 1])) { --b; }
                const bool bBesideScope = (b > 0 && H[b - 1] == TEXT(':')) || (H[Begin] == TEXT(':'));
                if (!bBesideScope) { break; }
            }
            --Begin;
        }
        FString Name = H.Mid(Begin, End - Begin).Replace(TEXT(" "), TEXT("")).Replace(TEXT("\t"), TEXT("")).Replace(TEXT("\n"), TEXT("")).Replace(TEXT("\r"), TEXT(""));
        while (Name.StartsWith(TEXT(":"))) { Name.RightChopInline(1); }
        return (!Name.IsEmpty() && (FChar::IsAlpha(Name[0]) || Name[0] == TEXT('_') || Name[0] == TEXT('~'))) ? Name : FString();
    }

    /** The name a class/struct/union header declares: its last identifier before a ':' or '<',
     *  skipping an export macro (`*_API`) and `final`. */
    FString ClassNameOf(const FString& H)
    {
        FString Name;
        int32 k = FirstWord(H).Len();
        while (k < H.Len())
        {
            const TCHAR C = H[k];
            if (C == TEXT(':') || C == TEXT('<')) { break; }
            if (!IsIdentChar(C)) { ++k; continue; }
            int32 e = k;
            while (e < H.Len() && IsIdentChar(H[e])) { ++e; }
            const FString Word = H.Mid(k, e - k);
            if (!Word.EndsWith(TEXT("_API"), ESearchCase::CaseSensitive) && Word != TEXT("final") && Word != TEXT("alignas")) { Name = Word; }
            k = e;
        }
        return Name.IsEmpty() ? FString(TEXT("(anonymous)")) : Name;
    }

    /** Adds to Out, per FUNCTION of Code (BlankNonCode's output), how often Needle occurs in it as a
     *  whole name (not preceded by an identifier character): a call inside a function counts under that
     *  function's name (`Class::Function` for a member, a lambda's under the function holding it); the
     *  name's own declaration counts as `<Class>::<name> (declaration)` and its definition's header as
     *  `<Class>::<name> (definition)`. Returns false, with OutError, when the file's braces do not balance. */
    bool CountPerFunction(const FString& Code, const TCHAR* Needle, TMap<FString, int32>& Out, FString& OutError)
    {
        enum class EKind : uint8 { Function, Class, Other };
        struct FScope { EKind Kind; FString Name; };
        TArray<FScope> Stack;
        const int32 NeedleLen = FCString::Strlen(Needle);
        FString NeedleName = Needle;
        NeedleName.RemoveFromEnd(TEXT("("));
        int32 StmtStart = 0;
        int32 Pending = 0;     // occurrences in the statement read so far, owned by what ends it

        auto InnermostFunction = [&Stack]() -> const FString*
        {
            for (int32 s = Stack.Num() - 1; s >= 0; --s) { if (Stack[s].Kind == EKind::Function) { return &Stack[s].Name; } }
            return nullptr;
        };
        auto ClassPath = [&Stack]()
        {
            FString Path;
            for (const FScope& S : Stack) { if (S.Kind == EKind::Class) { Path += (Path.IsEmpty() ? TEXT("") : TEXT("::")) + S.Name; } }
            return Path;
        };
        auto Resolve = [&](bool bStatementEnd)
        {
            if (Pending == 0) { return; }
            if (const FString* Fn = InnermostFunction()) { Out.FindOrAdd(*Fn) += Pending; }
            else if (bStatementEnd)
            {
                const FString Path = ClassPath();
                Out.FindOrAdd((Path.IsEmpty() ? FString() : Path + TEXT("::")) + NeedleName + TEXT(" (declaration)")) += Pending;
            }
            else { Out.FindOrAdd(TEXT("(outside any function)")) += Pending; }
            Pending = 0;
        };

        for (int32 i = 0; i < Code.Len(); ++i)
        {
            if ((i == 0 || !IsIdentChar(Code[i - 1])) && FCString::Strncmp(&Code[i], Needle, NeedleLen) == 0)
            {
                ++Pending;
                i += NeedleLen - 1;
                continue;
            }
            const TCHAR C = Code[i];
            if (C == TEXT('{'))
            {
                const FString H = StripHeader(Code.Mid(StmtStart, i - StmtStart));
                const FString Word = FirstWord(H);
                const int32 Paren = H.Find(TEXT("("));
                FScope Scope{ EKind::Other, FString() };
                if (InnermostFunction() == nullptr)
                {
                    if (Word == TEXT("class") || Word == TEXT("struct") || Word == TEXT("union"))
                    {
                        Scope = { EKind::Class, ClassNameOf(H) };
                    }
                    else if (Paren != INDEX_NONE && Word != TEXT("namespace") && Word != TEXT("enum") && Word != TEXT("extern")
                        && Word != TEXT("if") && Word != TEXT("else") && Word != TEXT("for") && Word != TEXT("while") && Word != TEXT("do")
                        && Word != TEXT("switch") && Word != TEXT("catch") && Word != TEXT("return") && !H.Left(Paren).Contains(TEXT("=")) && !H.Left(Paren).Contains(TEXT("[")))
                    {
                        const FString Fn = FunctionNameOf(H);
                        const FString Path = ClassPath();
                        if (!Fn.IsEmpty()) { Scope = { EKind::Function, (Fn.Contains(TEXT("::")) || Path.IsEmpty()) ? Fn : Path + TEXT("::") + Fn }; }
                    }
                }
                if (Scope.Kind == EKind::Function && Pending > 0)
                {
                    Out.FindOrAdd(Scope.Name + TEXT(" (definition)")) += Pending;
                    Pending = 0;
                }
                Resolve(/*bStatementEnd*/ false);
                Stack.Add(Scope);
                StmtStart = i + 1;
            }
            else if (C == TEXT(';'))
            {
                Resolve(/*bStatementEnd*/ true);
                StmtStart = i + 1;
            }
            else if (C == TEXT('}'))
            {
                Resolve(/*bStatementEnd*/ false);
                if (Stack.IsEmpty())
                {
                    OutError = FString::Printf(TEXT("a '}' closes nothing at offset %d"), i);
                    return false;
                }
                Stack.Pop();
                StmtStart = i + 1;
            }
        }
        if (!Stack.IsEmpty())
        {
            OutError = FString::Printf(TEXT("%d scope(s) still open at the end of the file"), Stack.Num());
            return false;
        }
        return true;
    }

    /** Per function of every .h and .cpp under Source/RealisticSensors, how often Needle occurs there
     *  (CountPerFunction). OutFiles: how many files were read (a walk that read nothing must not
     *  pass). A file whose braces do not balance is an error of Test's: its occurrences cannot be placed. */
    TMap<FString, int32> CountInPluginSource(FAutomationTestBase& Test, const TCHAR* Needle, int32& OutFiles)
    {
        TMap<FString, int32> Counts;
        TArray<FString> Files;
        const FString Dir = FPaths::Combine(PluginBaseDir(), TEXT("Source"), TEXT("RealisticSensors"));
        IFileManager::Get().FindFilesRecursive(Files, *Dir, TEXT("*.h"), /*Files*/ true, /*Directories*/ false, /*bClearFileNames*/ false);
        IFileManager::Get().FindFilesRecursive(Files, *Dir, TEXT("*.cpp"), /*Files*/ true, /*Directories*/ false, /*bClearFileNames*/ false);
        OutFiles = 0;
        for (const FString& File : Files)
        {
            FString Text;
            if (!FFileHelper::LoadFileToString(Text, *File)) { continue; }
            ++OutFiles;
            FString Error;
            if (!CountPerFunction(BlankNonCode(Text), Needle, Counts, Error))
            {
                Test.AddError(FString::Printf(TEXT("%s: cannot place the occurrences of %s: %s"), *File, Needle, *Error));
            }
        }
        return Counts;
    }

    /** One error per function whose count differs from the allowed one; true when none does. */
    bool SameCounts(FAutomationTestBase& Test, const TCHAR* Needle, const TMap<FString, int32>& Allowed, const TMap<FString, int32>& Found)
    {
        TSet<FString> Functions;
        for (const TPair<FString, int32>& Pair : Allowed) { Functions.Add(Pair.Key); }
        for (const TPair<FString, int32>& Pair : Found) { Functions.Add(Pair.Key); }
        bool bSame = true;
        for (const FString& Function : Functions)
        {
            const int32 Want = Allowed.FindRef(Function);
            const int32 Got = Found.FindRef(Function);
            if (Want != Got)
            {
                Test.AddError(FString::Printf(TEXT("%s in %s: %d, the list allows %d. A new caller is added to the list on purpose, with "
                    "its reason (owner, 2026-10-19, S2); a caller that went is taken off it."), Needle, *Function, Got, Want));
                bSame = false;
            }
        }
        return bSame;
    }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRsNamesGuardLookupCallersTest,
    "RealisticSensors.Names.Guard.LookupCallersAreListed", TestFlags)

bool FRsNamesGuardLookupCallersTest::RunTest(const FString& Parameters)
{
    // Every caller of a LOOKUP door, with why it is not a write. A new caller fails this test until it
    // is added here on purpose (owner, 2026-10-19, S2). Declarations and definitions count too. Both
    // doors (choice 11): NameForLookup, and the silent FRsActorNames::GetRsName with its Blueprint
    // wrapper (GetRsActorName does not match). Keyed by the function each call sits in, so a file split
    // or move does not touch this list (testbed 2.1e #39).
    const TMap<FString, int32> AllowedNameForLookup = {
        { TEXT("FRsNameRegistry::NameForLookup (declaration)"),   1 },
        { TEXT("FRsNameRegistry::NameForLookup (definition)"),    1 },
        { TEXT("FRsNameRegistry::NameForWriting"),                1 }, // NameForWriting computes the name through it
        { TEXT("FSensorCaptureDriver::AssignSensorExportPath"),   1 }, // the host's name for the folder and the claim keys, read once at admission (cached; the join write reuses it)
        { TEXT("USensorWorldSubsystem::RegisterPropertyTracker"), 1 }, // a log line: a property tracker registered
        { TEXT("USensorWorldSubsystem::UnregisterPropertyTracker"), 1 }, // a log line: a property tracker unregistered
        { TEXT("USensorWorldSubsystem::RefuseReservedTrackerName"), 1 }, // the name a tracker WOULD be written under, read before it is: one under `rs` is refused and never recorded (RS ADR-0047 decision 2)
        { TEXT("USemanticSegmentationSensor::RegisteredName"),    1 }, // a registration while the map's records are closed (choice 12)
        { TEXT("UThermalSensor::AllocationName"),                 1 }, // a stencil of a sensor that writes no sensor_config.json (choice 12)
        { TEXT("UThermalSensor::RecordHeatFromUse"),              1 }, // heat_from_use of a thermal frame's metadata: it repeats the name TrackedActors writes, and holds nobody to it (RS ADR-0061)
    };
    const TMap<FString, int32> AllowedSilentGetRsName = {
        { TEXT("FRsActorNames::GetRsName (declaration)"),         1 },
        { TEXT("FRsActorNames::GetRsName (definition)"),          1 },
        { TEXT("URsActorNameLibrary::GetRsName (declaration)"),   1 }, // the Blueprint wrapper's declaration
        { TEXT("URsActorNameLibrary::GetRsName (definition)"),    1 }, // the wrapper's definition
        { TEXT("URsActorNameLibrary::GetRsName"),                 1 }, // the wrapper's call
        { TEXT("IndexedNameOf"),                                  1 }, // the not-held name index (FActorExportNameIndex) reads every actor of the world
        { TEXT("MakeSetActorTags"),                               1 }, // set_actor_tags' lock: the name the call leaves against the held name
        { TEXT("FRsNameReport::Build"),                           1 }, // the report's unwritten sharers
        { TEXT("AddSensorNamespaces"),                            1 }, // PredictNamespaces: how a sink spells a host, asked by the audit (a prediction spends no bad-tag Error)
        { TEXT("FRsNameRegistry::WillWrite"),                     1 }, // a property tracker under the reserved `rs` is not predicted written, as the session refuses it (RS ADR-0047 decision 2; a prediction spends no bad-tag Error)
    };
    int32 Files = 0;
    const TMap<FString, int32> Lookups = CountInPluginSource(*this, TEXT("NameForLookup("), Files);
    if (!TestTrue(FString::Printf(TEXT("the plugin's source was read (%d files)"), Files), Files > 50)) { return false; }
    TestTrue(TEXT("NameForLookup: every caller is listed, with its count"), SameCounts(*this, TEXT("NameForLookup("), AllowedNameForLookup, Lookups));
    const TMap<FString, int32> Silent = CountInPluginSource(*this, TEXT("GetRsName("), Files);
    TestTrue(TEXT("GetRsName: every caller is listed, with its count"), SameCounts(*this, TEXT("GetRsName("), AllowedSilentGetRsName, Silent));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRsNamesGuardTagReadersTest,
    "RealisticSensors.Names.Guard.NoTagReadsOutsideTheReaders", TestFlags)

bool FRsNamesGuardTagReadersTest::RunTest(const FString& Parameters)
{
    // The RS_Name tags are read in these functions only, and as often as listed: anything else asks the
    // registry's doors (S1, S2). A new read fails this test until it is counted here on purpose, with
    // its reason; one that goes is taken off. Declarations and definitions count too. Keyed by
    // function, not file (testbed 2.1e #39).
    const TMap<FString, int32> AllowedReadRsNameTags = {
        { TEXT("FSensorExportUtils::ReadRsNameTags (declaration)"), 1 },
        { TEXT("FSensorExportUtils::ReadRsNameTags (definition)"),  1 },
        { TEXT("FSensorExportUtils::GetRsActorName"),             1 }, // GetRsActorName's read through it
        { TEXT("FRsActorNames::JudgeActor"),                      1 },
        { TEXT("FRsActorNames::GetRsName"),                       1 }, // the silent GetRsName
        { TEXT("FRsActorNames::Audit"),                           1 }, // Audit's row
        { TEXT("FRsActorNames::SetRsName"),                       3 }, // Set RS Name's three: the other actors' names, its own numbered form, its current name
        { TEXT("RS::Thermal::MakeActorKeyNameSilent"),            1 }, // the thermal level key, unsanitized, outside the registry by S1
    };
    const TMap<FString, int32> AllowedGetRsActorName = {
        { TEXT("FSensorExportUtils::GetRsActorName (declaration)"), 1 },
        { TEXT("FSensorExportUtils::GetRsActorName (definition)"),  1 },
        { TEXT("FRsNameRegistry::NameForLookup"),                 1 }, // the export-name rule, the one place a name to write is read
        { TEXT("RS::Thermal::MakeActorKeyName"),                  1 }, // the thermal level key, unsanitized, outside the registry by S1
        { TEXT("FActorFilters::Matches"),                         1 }, // find_actors' rs_name filter: a lookup, not data (S1)
        { TEXT("FindActorByEitherName"),                          1 }, // get_thermal_inputs', set_thermal_use's and the thermal prints' actor lookup: a lookup, not data (S1)
        { TEXT("MakeGetThermalInputs"),                           1 }, // get_thermal_inputs' rs_name reply: a reply, not data (S1)
        { TEXT("FindWireTarget"),                                 1 }, // a wired spawnable's binding finds its actor by RS_Name: a lookup
    };
    int32 Files = 0;
    const TMap<FString, int32> Reads = CountInPluginSource(*this, TEXT("ReadRsNameTags("), Files);
    if (!TestTrue(FString::Printf(TEXT("the plugin's source was read (%d files)"), Files), Files > 50)) { return false; }
    TestTrue(TEXT("ReadRsNameTags: every reader is listed, with its count (anything else asks NameForLookup / NameForWriting)"),
        SameCounts(*this, TEXT("ReadRsNameTags("), AllowedReadRsNameTags, Reads));
    const TMap<FString, int32> Gets = CountInPluginSource(*this, TEXT("GetRsActorName("), Files);
    TestTrue(TEXT("GetRsActorName: every reader is listed, with its count (anything else asks NameForLookup / NameForWriting)"),
        SameCounts(*this, TEXT("GetRsActorName("), AllowedGetRsActorName, Gets));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRsNamesGuardAdrTableTest,
    "RealisticSensors.Names.Guard.AdrTableNamesEveryWriter", TestFlags)

bool FRsNamesGuardAdrTableTest::RunTest(const FString& Parameters)
{
    // ADR-0024 holds ONE hand-written table of the writers; it names the same set as ERsNameWriter
    // (owner, 2026-10-19, S12): the first column's backticked keys under `## The writers`. The wire
    // schema repeats the keys as the enum of actor_names_report's unnamed[].writers: it names the
    // same set too.
    const FString Path = FPaths::Combine(PluginBaseDir(), TEXT("docs"), TEXT("adr"), TEXT("0024-actor-identity-by-rs-name-tag.md"));
    TArray<FString> Lines;
    if (!TestTrue(FString::Printf(TEXT("ADR-0024 was read (%s)"), *Path), FFileHelper::LoadFileToStringArray(Lines, *Path))) { return false; }
    TSet<FString> InTable;
    bool bUnderHeading = false, bInTable = false;
    for (const FString& Line : Lines)
    {
        const FString Trimmed = Line.TrimStartAndEnd();
        if (!bUnderHeading)
        {
            bUnderHeading = Trimmed == TEXT("## The writers");
            continue;
        }
        if (Trimmed.StartsWith(TEXT("## "))) { break; }
        if (!Trimmed.StartsWith(TEXT("|")))
        {
            if (bInTable) { break; }     // the table ended
            continue;
        }
        bInTable = true;
        int32 End = INDEX_NONE;
        const FString Rest = Trimmed.Mid(1);
        const FString FirstCell = Rest.FindChar(TEXT('|'), End) ? Rest.Left(End) : Rest;
        TArray<FString> Parts;            // text`key`text`key`… : the odd parts are backticked
        FirstCell.ParseIntoArray(Parts, TEXT("`"), /*InCullEmpty*/ false);
        for (int32 i = 1; i < Parts.Num(); i += 2) { InTable.Add(Parts[i]); }
    }
    if (!TestTrue(TEXT("ADR-0024 has a table under '## The writers'"), bInTable)) { return false; }
    TSet<FString> InCode;
    for (int32 w = 0; w < static_cast<int32>(ERsNameWriter::Count); ++w)
    {
        InCode.Add(FRsNameRegistry::WriterKey(static_cast<ERsNameWriter>(w)));
    }
    for (const FString& Key : InCode)
    {
        TestTrue(FString::Printf(TEXT("the table names the writer '%s'"), *Key), InTable.Contains(Key));
    }
    for (const FString& Key : InTable)
    {
        TestTrue(FString::Printf(TEXT("the table's '%s' is a writer of ERsNameWriter"), *Key), InCode.Contains(Key));
    }

    const FString SchemaPath = FPaths::Combine(PluginBaseDir(), TEXT("Schema"), TEXT("rs_api.schema.json"));
    FString SchemaText;
    if (!TestTrue(FString::Printf(TEXT("the schema was read (%s)"), *SchemaPath), FFileHelper::LoadFileToString(SchemaText, *SchemaPath))) { return false; }
    // definitions.actor_names_report.properties.unnamed.items.properties.writers.items.enum
    TSharedPtr<FJsonObject> Node = ParseJson(SchemaText);
    for (const TCHAR* Field : { TEXT("definitions"), TEXT("actor_names_report"), TEXT("properties"), TEXT("unnamed"), TEXT("items"),
                                TEXT("properties"), TEXT("writers"), TEXT("items") })
    {
        const TSharedPtr<FJsonObject>* Next = nullptr;
        if (!TestTrue(FString::Printf(TEXT("the schema has actor_names_report's unnamed[].writers (at '%s')"), Field),
                Node.IsValid() && Node->TryGetObjectField(Field, Next)))
        {
            return false;
        }
        Node = *Next;
    }
    const TArray<TSharedPtr<FJsonValue>>* Enum = nullptr;
    if (!TestTrue(TEXT("the schema's unnamed[].writers has an enum"), Node->TryGetArrayField(TEXT("enum"), Enum))) { return false; }
    TSet<FString> InSchema;
    for (const TSharedPtr<FJsonValue>& Value : *Enum) { InSchema.Add(Value->AsString()); }
    for (const FString& Key : InCode)
    {
        TestTrue(FString::Printf(TEXT("the schema's unnamed[].writers enum names the writer '%s'"), *Key), InSchema.Contains(Key));
    }
    for (const FString& Key : InSchema)
    {
        TestTrue(FString::Printf(TEXT("the schema's '%s' is a writer of ERsNameWriter"), *Key), InCode.Contains(Key));
    }
    return true;
}

// The two benchmarks below run outside the fast lane, under RSPerf. (RunTests matches its filter
// anywhere in a test's path, so a path containing "RealisticSensors" would still run there.)
// Run them with -ExecCmds="Automation RunTests RSPerf;Quit". Each keeps a small twin in the
// RealisticSensors suite for what it asserts about behaviour; the numbers are the benchmark's alone.

namespace
{
    /** RepeatWritesTakeTheFastPath at NumActors actors and Repeats repeat writes: the behaviour (one
     *  slow path per first write and none per repeat, one ledger entry per actor) holds at any size;
     *  the times are logged. */
    bool RunRepeatWritesTakeTheFastPath(FAutomationTestBase& Test, int32 NumActors, int32 Repeats)
    {
        // S13: an entry is added only when an (object, writer, name) is new, so a repeat write builds no
        // path string. Timed END TO END through NameForWriting — the tag read, the sanitize, the ledger —
        // with NameForLookup of the same actors as the baseline the write adds to. No budget: one run's
        // numbers, for the owner to judge.
        FGameLevel Lv;
        USensorWorldSubsystem* WS = Lv.World->GetSubsystem<USensorWorldSubsystem>();
        if (!WS) { Test.AddError(TEXT("USensorWorldSubsystem missing")); return false; }
        Lv.InitializeForPlay();
        Lv.BeginPlay();
        TArray<AActor*> Actors;
        Actors.Reserve(NumActors);
        for (int32 i = 0; i < NumActors; ++i)
        {
            const FString Name = FString::Printf(TEXT("PF_Actor%05d"), i);
            const FString Tag = FString::Printf(TEXT("RS_Name:Unit_%05d"), i);
            Actors.Add(SpawnActor(Lv.World, *Name, nullptr, { TEXT("RS_Track"), *Tag }));
        }
        const FRsNameWrite Write = TestWrite(ERsNameWriter::TrackedActor, ERsNameOwner::World);
        const FRsNameLedger& Ledger = WS->GetNameLedger();
        int64 Chars = 0;                     // keeps every call's result in use

        double T0 = FPlatformTime::Seconds();
        for (const AActor* A : Actors) { Chars += FRsNameRegistry::NameForWriting(A, Write).Len(); }
        const double FirstUs = (FPlatformTime::Seconds() - T0) * 1e6 / NumActors;
        Test.TestEqual(TEXT("every first write built its path once"), Ledger.GetSlowPathCount(), NumActors);

        T0 = FPlatformTime::Seconds();
        for (int32 r = 0; r < Repeats; ++r)
        {
            for (const AActor* A : Actors) { Chars += FRsNameRegistry::NameForWriting(A, Write).Len(); }
        }
        const double RepeatUs = (FPlatformTime::Seconds() - T0) * 1e6 / (static_cast<double>(NumActors) * Repeats);
        Test.TestEqual(TEXT("...and no repeat write built one"), Ledger.GetSlowPathCount(), NumActors);

        T0 = FPlatformTime::Seconds();
        for (const AActor* A : Actors) { Chars += FRsNameRegistry::NameForLookup(A).Len(); }
        const double LookupUs = (FPlatformTime::Seconds() - T0) * 1e6 / NumActors;

        int32 Entries = 0;
        for (const FRsNameLedgerObject& O : Ledger.GetObjects()) { Entries += O.Entries.Num(); }
        Test.TestEqual(TEXT("one object per actor"), Ledger.GetObjects().Num(), NumActors);
        Test.TestEqual(TEXT("...with one entry each"), Entries, NumActors);
        Test.TestEqual(TEXT("...and no name shared"), Ledger.CountSharedNames(), 0);
        Test.TestTrue(TEXT("the names were read"), Chars > 0);
        Test.AddInfo(FString::Printf(TEXT("Names: %d actors, end to end: %.3f us per first write, %.3f us per repeat write (x%d), "
            "%.3f us per NameForLookup"), NumActors, FirstUs, RepeatUs, Repeats, LookupUs));
        return true;
    }

    /** SessionStartWithManyTrackedActors at NumActors tracked actors: three sessions one after the
     *  other, each StartRecording's ms logged, the ledger's counts asserted (one object per actor, one
     *  entry per actor per session). */
    bool RunSessionStartWithTrackedActors(FAutomationTestBase& Test, int32 NumActors)
    {
        // A NEW entry pairs itself with every object the ledger holds (the clash scan in FRsNameLedger::Note),
        // and a world session's start takes in every RS_Track actor — one new entry each, under the new
        // session's key. Each StartRecording's ms and the ledger's counts, for the owner to judge (the plan's
        // revision of Step 5: index the ledger by name only if this number says so). One run, no budget.
        FGameLevel Lv;
        USensorWorldSubsystem* WS = Lv.World->GetSubsystem<USensorWorldSubsystem>();
        if (!WS) { Test.AddError(TEXT("USensorWorldSubsystem missing")); return false; }
        WS->Sinks = { FName(RS::FileSinkName) };
        for (int32 i = 0; i < NumActors; ++i)
        {
            const FString Name = FString::Printf(TEXT("PS_Actor%04d"), i);
            const FString Tag = FString::Printf(TEXT("RS_Name:Post_%04d"), i);
            SpawnActor(Lv.World, *Name, nullptr, { TEXT("RS_Track"), *Tag });
        }
        Lv.InitializeForPlay();
        Lv.BeginPlay();
        const FRsNameLedger& Ledger = WS->GetNameLedger();
        for (int32 s = 1; s <= 3; ++s)
        {
            DeleteSession(TEXT("Names_PerfStart"));
            const double T0 = FPlatformTime::Seconds();
            const bool bStarted = WS->StartRecording(ERSRecordingMode::Manual, 0.1f, TEXT("Names_PerfStart"), TEXT("RealisticSensorsTests"));
            const double Ms = (FPlatformTime::Seconds() - T0) * 1e3;
            if (!Test.TestTrue(FString::Printf(TEXT("session %d started"), s), bStarted)) { return false; }
            int32 Entries = 0;
            for (const FRsNameLedgerObject& O : Ledger.GetObjects()) { Entries += O.Entries.Num(); }
            Test.TestEqual(FString::Printf(TEXT("session %d: one object per tracked actor"), s), Ledger.GetObjects().Num(), NumActors);
            Test.TestEqual(FString::Printf(TEXT("session %d: one entry per tracked actor per session"), s), Entries, NumActors * s);
            Test.AddInfo(FString::Printf(TEXT("Names: session %d of 3 over %d tracked actors: StartRecording %.1f ms; ledger %d objects, %d entries"),
                s, NumActors, Ms, Ledger.GetObjects().Num(), Entries));
            WS->StopRecording();
        }
        DeleteSession(TEXT("Names_PerfStart"));
        return true;
    }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRsNamesPerfRepeatWritesTest,
    "RSPerf.Names.RepeatWritesTakeTheFastPath", TestFlags)

bool FRsNamesPerfRepeatWritesTest::RunTest(const FString& Parameters)
{
    return RunRepeatWritesTakeTheFastPath(*this, /*NumActors*/ 10000, /*Repeats*/ 10);
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRsNamesRepeatWritesTest,
    "RealisticSensors.Names.RepeatWritesTakeTheFastPath", TestFlags)

bool FRsNamesRepeatWritesTest::RunTest(const FString& Parameters)
{
    // The benchmark's behaviour at a fast-lane size (RSPerf.Names.RepeatWritesTakeTheFastPath).
    return RunRepeatWritesTakeTheFastPath(*this, /*NumActors*/ 100, /*Repeats*/ 2);
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRsNamesPerfSessionStartTest,
    "RSPerf.Names.SessionStartWithManyTrackedActors", TestFlags)

bool FRsNamesPerfSessionStartTest::RunTest(const FString& Parameters)
{
    return RunSessionStartWithTrackedActors(*this, /*NumActors*/ 2000);
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRsNamesSessionStartLedgerTest,
    "RealisticSensors.Names.SessionStartLedgerPerSession", TestFlags)

bool FRsNamesSessionStartLedgerTest::RunTest(const FString& Parameters)
{
    // The benchmark's behaviour at a fast-lane size (RSPerf.Names.SessionStartWithManyTrackedActors).
    return RunSessionStartWithTrackedActors(*this, /*NumActors*/ 100);
}

#endif
