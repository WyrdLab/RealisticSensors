// Two capture drivers never send two sensors' output to one destination (FSensorExportClaims,
// FSensorCaptureDriver::AssignSensorExportPath).
//
// PURPOSE
// A sensor's output is addressed by its host actor's export name (the RS_Name tag, else the
// actor's FName) and the sensor's name: the folder under the session root, and — for a sink that
// addresses records by export name, as the ros sink does — the sink's address (its topic prefix).
// Inside one driver's session a taken folder is refused (RealisticSensors.Export.
// FolderCollisionRefused, RealisticSensors.Controller.FolderCollisionRefused). These tests are the
// rule ACROSS drivers: two spawned actors of one Blueprint carry the same class-default RS_Name,
// each with its own USensorController — its own driver and session — and neither driver sees the
// other. What is claimed is what collides: the resolved folder, always; the name only through a
// sink that addresses by it (ISensorSink::GetExportNameAddress).
//
//   Controller.ExportName.OwnRootsFilesOnlyAllRecord   copies of one Blueprint, one RS_Name, each
//                                                    controller its own output root, files only:
//                                                    every copy records (N clean trees)
//   Controller.ExportName.NameAddressedSinkRefusesSecond  the same with a name-addressed sink in
//                                                    the lists: the second is refused — not
//                                                    initialized, not captured, the refusal record
//                                                    and `refused` RPC field of a taken folder — with
//                                                    ONE Error naming both actors, both owners, the
//                                                    address, the fix and when the fix takes effect
//   Controller.ExportName.SameRootRefusedByFolder    files only, ONE output root: the second is
//                                                    refused for the folder
//   Controller.ExportName.SinkSpellingCollision      two names a sink spells alike ('-' and '_' in a
//                                                    token) are one address in that sink: refused
//                                                    with it listed, both record without it
//   Controller.ExportName.SinkSpellingCollisionInsideOneSession  the same INSIDE one session: two
//                                                    sensors of one controller, two folders, one
//                                                    address — the second is refused whole
//   Controller.ExportName.SinkNameCaseIsOneSink      a sink named in two lists in two cases is one
//                                                    sink (an FName): its addresses collide
//   Controller.ExportName.RefusedSensorHoldsNothing  a sensor refused part of the way through its
//                                                    claims (folder free, an address held; one
//                                                    address free, the next held) holds NOTHING
//                                                    afterwards: what it had taken is free
//   Controller.ExportName.OneHostForRecordsAndClaims the host a sensor's records name and the host it
//                                                    is claimed under come from one function
//   Controller.ExportName.DifferentNamesBothRecord   different RS_Name values: both record, no Error
//   Controller.ExportName.FirstSessionEndFreesName   the first session ending frees what it held
//                                                    (and the first is then the one refused); a
//                                                    sensor that leaves its running session frees
//                                                    its own
//   Controller.ExportName.WorldRecorderAndController the world recorder's session and a controller's:
//                                                    whichever claims second is refused
//   Controller.ExportName.HolderDestroyedFreesName   a holder whose actor is destroyed while its
//                                                    session runs holds nothing
//   Controller.ExportName.DriverDestroyedReleasesClaims  a driver destroyed with its session running
//                                                    (no EndSession) gives its claims back
//   Controller.ExportName.MidSessionAttachRefused    a sensor registering with a RUNNING session is
//                                                    judged the same way; it joins once the name is
//                                                    free and it registers again
//   Controller.ExportName.PausedHolderStillHolds     a Paused session is a running one
//   Controller.ExportName.WorldAndGroupSensorsOnOneHostBothRecord  a World sensor and a Group sensor
//                                                    with different names on one host both record
//   Controller.ExportName.NoWorldSubsystemNoClaims   sensors outside any world, and in a world that
//                                                    is not a game world: no driver sees another's
//
// Beside them, the ledger of names written (FRsNameLedger) on the same rigs:
//   Names.Ledger.AControllerSessionIsRecorded        a controller session's host write is ONE entry,
//                                                    with the session's key and namespace, which its
//                                                    records (under that name) do not write again;
//                                                    held while the session runs
//   Names.Ledger.DestroyedDriverEndsItsSession       a driver destroyed with its session running ends
//                                                    that session in the ledger: its host is not held
//   Names.Ledger.OwnRootsAreSeparateNamespaces       copies of one Blueprint, each its own root: not
//                                                    shared; the three tracked by the world session too:
//                                                    shared in the world session's root
//   Names.Ledger.SequentialSessionsShareANamespace   one name, one root, sessions one after the other:
//                                                    shared; two roots: not; two names a listed sink
//                                                    spells alike: shared in its namespace; one
//                                                    it spells apart: not
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi \
//     -ExecCmds="Automation RunTests RealisticSensors.Controller.ExportName; Quit"

#include "Misc/AutomationTest.h"
#include "../ActorNameTestHelpers.h"   // StartManual, DeleteSession
#include "../TestWorldHelpers.h"
#include "Api/SensorApiSubsystem.h"
#include "Control/SensorCaptureDriver.h"
#include "Control/SensorWorldSubsystem.h"
#include "Core/SensorFileSink.h"
#include "Core/RsNameLedger.h"
#include "Core/RsNameRegistry.h"
#include "Core/SensorExportUtils.h"
#include "Core/SensorInterfaceUtils.h"
#include "Core/SensorOutput.h"
#include "Core/SensorSink.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    // The name-addressed test sinks (ActorNameTestHelpers.h): shared with the audit's tests.
    using RsNameTestHelpers::FNameAddressedSink;
    using RsNameTestHelpers::FScopedNameAddressedSink;

    const FName FilesSink(RS::FileSinkName);

    /** One spawned "drone": an actor with its own controller and one Group sensor named Cam. */
    struct FRig
    {
        AActor* Actor = nullptr;
        USensorController* Controller = nullptr;
        UTestSensor* Sensor = nullptr;
    };

    AActor* SpawnHost(UWorld* World, const TCHAR* ActorName, const TCHAR* RsName)
    {
        FActorSpawnParameters P;
        P.Name = FName(ActorName);
        AActor* Actor = World->SpawnActor<AActor>(AActor::StaticClass(), FTransform::Identity, P);
        Actor->Tags.Add(FName(*FString::Printf(TEXT("RS_Name=%s"), RsName)));
        return Actor;
    }

    UTestSensor* AddSensor(AActor* Host, const TCHAR* Name, ESensorControlMode Mode)
    {
        UTestSensor* Sensor = NewObject<UTestSensor>(Host, FName(Name));
        Sensor->GetCommonSettings().ControlMode = Mode;
        Sensor->GetCommonSettings().bExportConfigMetadata = false;
        Host->AddInstanceComponent(Sensor);
        Sensor->RegisterComponent();
        return Sensor;
    }

    /** OutputLeaf: the controller's output root under RealisticSensorsTests/ExportName. Nothing is
     *  written (the test sensor exports no config and no frames). */
    FRig MakeRig(UWorld* World, const TCHAR* ActorName, const TCHAR* RsName, const TCHAR* OutputLeaf,
        const TArray<FName>& Sinks, bool bRegisterSensor = true)
    {
        FRig Rig;
        Rig.Actor = SpawnHost(World, ActorName, RsName);

        Rig.Controller = NewObject<USensorController>(Rig.Actor);
        Rig.Controller->OutputPath = FString(TEXT("RealisticSensorsTests/ExportName")) / OutputLeaf;
        Rig.Controller->Sinks = Sinks;
        Rig.Actor->AddInstanceComponent(Rig.Controller);
        Rig.Controller->RegisterComponent();

        Rig.Sensor = AddSensor(Rig.Actor, TEXT("Cam"), ESensorControlMode::Group);
        if (bRegisterSensor)
        {
            Rig.Controller->RegisterSensor(TScriptInterface<ISensorInterface>(Rig.Sensor));
        }
        return Rig;
    }

    /** Every refusal line ("REFUSED for this session") logged while in scope, whatever its
     *  verbosity. NOTE: by TEXT, not by verbosity: the automation framework hands a message the
     *  test declared as expected on to the log demoted to Verbose (FAutomationTestMessageFilter),
     *  so a capture that keeps Error lines keeps none of the expected ones.
     *  CanBeUsedOnMultipleThreads: GLog serializes to such a device inside the logging call
     *  (FOutputDeviceRedirector keeps the others for its primary thread). */
    struct FRefusalCapture : public FOutputDevice
    {
        FRefusalCapture() { GLog->AddOutputDevice(this); }
        virtual ~FRefusalCapture() override { GLog->RemoveOutputDevice(this); }
        virtual bool CanBeUsedOnMultipleThreads() const override { return true; }
        virtual void Serialize(const TCHAR* V, ELogVerbosity::Type Verbosity, const FName& Category) override
        {
            if (FCString::Strstr(V, TEXT("REFUSED for this session")))
            {
                FScopeLock Guard(&Lock);
                Lines.Add(V);
            }
        }
        FCriticalSection Lock;
        TArray<FString> Lines;
    };

    /** A driver's owner that drives every sensor: for a driver held outside any controller. */
    struct FPlainDriverOwner : ISensorCaptureDriverOwner
    {
        FString Name = TEXT("ExportNameTestOwner");
        virtual bool DrivesSensor(ISensorInterface& Sensor) const override { return true; }
        virtual FString GetCaptureDriverLogName() const override { return Name; }
        virtual const TCHAR* GetCapturePoint() const override { return TEXT("test"); }
        virtual ERsNameOwner GetNameOwner() const override { return ERsNameOwner::Controller; }
    };

    FString TestRoot(const TCHAR* Leaf)
    {
        return FSensorInterfaceUtils::ResolveOutputPath(FString(TEXT("RealisticSensorsTests/ExportName")) / Leaf);
    }
}

// ----------------------------------------------------------------------------
// Copies of one Blueprint, each its own output root, files only: all record
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSExportNameOwnRootsFilesOnlyTest,
    "RealisticSensors.Controller.ExportName.OwnRootsFilesOnlyAllRecord", TestFlags)

bool FRSExportNameOwnRootsFilesOnlyTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = Fx.World ? Fx.World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }

    // Three spawned copies: the same class-default RS_Name, each controller writing files to its
    // OWN root. Three clean trees on disk; nothing collides, so nothing is refused.
    const FRig Rigs[] = {
        MakeRig(Fx.World, TEXT("Drone_C_0"), TEXT("Drone"), TEXT("Root0"), { FilesSink }),
        MakeRig(Fx.World, TEXT("Drone_C_1"), TEXT("Drone"), TEXT("Root1"), { FilesSink }),
        MakeRig(Fx.World, TEXT("Drone_C_2"), TEXT("Drone"), TEXT("Root2"), { FilesSink }),
    };
    FRefusalCapture Refusals;   // an unexpected Error fails the test by itself
    for (const FRig& Rig : Rigs) { Rig.Controller->StartCapturing(); }
    for (const FRig& Rig : Rigs) { Rig.Controller->CaptureNow(); }

    for (const FRig& Rig : Rigs)
    {
        TestTrue(FString::Printf(TEXT("%s is not refused"), *Rig.Actor->GetName()), Rig.Controller->FindFolderRefusal(Rig.Sensor) == nullptr);
        TestEqual(FString::Printf(TEXT("%s captured"), *Rig.Actor->GetName()), Rig.Sensor->CaptureCount, 1);
        TestTrue(FString::Printf(TEXT("%s writes under its own root (%s)"), *Rig.Actor->GetName(), *Rig.Sensor->GetExportBasePath()),
            Rig.Sensor->GetExportBasePath().EndsWith(TEXT("Drone/Cam")));
    }
    TestEqual(FString::Printf(TEXT("nothing is refused (got: %s)"), *FString::Join(Refusals.Lines, TEXT(" | "))), Refusals.Lines.Num(), 0);
    TestEqual(TEXT("three folders held, and no name: the file sink addresses by path"), WS->GetExportClaims()->Num(), 3);

    for (const FRig& Rig : Rigs) { Rig.Controller->StopCapturing(); }
    TestEqual(TEXT("nothing held once the sessions ended"), WS->GetExportClaims()->Num(), 0);
    return true;
}

// ----------------------------------------------------------------------------
// The ledger of names written, on the same rigs
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSNamesLedgerControllerSessionTest,
    "RealisticSensors.Names.Ledger.AControllerSessionIsRecorded", TestFlags)

bool FRSNamesLedgerControllerSessionTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = Fx.World ? Fx.World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    // A sink that keeps the records (addressed by path, so the host write is still ONE entry).
    RsNameTestHelpers::FScopedRecordKeepingSink Kept(TEXT("names_ledger_controller"));
    const FRig Rig = MakeRig(Fx.World, TEXT("Solo_C_0"), TEXT("Solo"), TEXT("RootSolo"), { FilesSink, Kept.Name });
    // Its records name the host as well (FSensorOutput's FillSensorIdentity): one capture that writes a
    // record, which carries the name the join recorded and records nothing of its own.
    Rig.Sensor->bExportMetadataOnCapture = true;
    Rig.Controller->StartCapturing();
    Rig.Controller->CaptureNow();

    const FSensorCaptureDriver& Driver = Rig.Controller->GetCaptureDriver();
    const FString Path = Rig.Actor->GetPathName();
    const FRsNameLedgerObject* Host = WS->GetNameLedger().GetObjects().FindByPredicate(
        [&Path](const FRsNameLedgerObject& O) { return O.Path == Path; });
    if (TestTrue(TEXT("the host has ONE entry: the join write and every record's write are one write"), Host && Host->Entries.Num() == 1))
    {
        const FRsNameLedgerEntry& E = Host->Entries[0];
        TestEqualSensitive(TEXT("...sensor_host/controller:Solo"),
            FString::Printf(TEXT("%s/%s:%s"), FRsNameRegistry::WriterKey(E.Writer), FRsNameRegistry::OwnerKey(E.Owner), *E.Name),
            FString(TEXT("sensor_host/controller:Solo")));
        TestTrue(TEXT("...with the controller session's key"), E.SessionKey != 0 && E.SessionKey == Driver.GetSessionKey());
        TestEqualSensitive(TEXT("...in its root's namespace"), E.Namespace, Driver.GetNameNamespace());
        // A sensor a session holds carries the host name the session admitted it under (S13): its
        // records read the driver's cache and record nothing; the join wrote the name once.
        const int32 FrameIndex = Kept->Records.FindLastByPredicate([](const FSensorOutputRecord& R) { return R.HasFrame(); });
        TestEqualSensitive(TEXT("precondition: the capture's frame record reached the sink, under the host's name"),
            FrameIndex != INDEX_NONE ? Kept->Records[FrameIndex].HostName : FString(), FString(TEXT("Solo")));
        TestTrue(TEXT("...and the record recorded nothing: the join write is the only one"), E.LastSeq == E.FirstSeq);
    }
    TestTrue(TEXT("held while the session runs"), WS->GetNameLedger().IsHeldByRunningSession(Rig.Actor));
    Rig.Controller->StopCapturing();
    TestFalse(TEXT("not held once it stopped"), WS->GetNameLedger().IsHeldByRunningSession(Rig.Actor));
    IFileManager::Get().DeleteDirectory(*TestRoot(TEXT("RootSolo")), /*RequireExists*/ false, /*Tree*/ true);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSNamesLedgerDriverDestroyedTest,
    "RealisticSensors.Names.Ledger.DestroyedDriverEndsItsSession", TestFlags)

bool FRSNamesLedgerDriverDestroyedTest::RunTest(const FString& Parameters)
{
    // As Controller.ExportName.DriverDestroyedReleasesClaims: an owner destroyed with its session
    // running and no EndPlay never calls EndSession; its driver's destructor ends the session in the
    // ledger (through the weak pointer it took at BeginSession), or the host stays held for the rest
    // of the world.
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = Fx.World ? Fx.World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }

    struct FLedgerDriverOwner : FPlainDriverOwner
    {
        TSharedPtr<FRsNameLedger, ESPMode::ThreadSafe> Ledger;
        virtual TSharedPtr<FRsNameLedger, ESPMode::ThreadSafe> FindNameLedger() override { return Ledger; }
    };
    AActor* Host = SpawnHost(Fx.World, TEXT("Lone_C_0"), TEXT("Lone"));
    UTestSensor* Orphan = AddSensor(Host, TEXT("Cam"), ESensorControlMode::Manual);

    FLedgerDriverOwner Owner;
    Owner.Ledger = WS->GetNameLedgerShared();
    TUniquePtr<FSensorCaptureDriver> Driver = MakeUnique<FSensorCaptureDriver>();
    Driver->AddSensor(Owner, TScriptInterface<ISensorInterface>(Orphan));
    Driver->BeginSession(Owner, TestRoot(TEXT("Lone")), FString(), 0.0, {}, nullptr);
    if (!TestTrue(TEXT("precondition: the session took the sensor in"), Driver->HoldsInRunningSession(Orphan)))
    {
        return false;
    }
    TestTrue(TEXT("its host is held while the session runs"), WS->GetNameLedger().IsHeldByRunningSession(Host));

    Driver.Reset();   // no EndSession
    TestTrue(TEXT("the sensor outlived its driver"), IsValid(Orphan));
    TestFalse(TEXT("the destroyed driver's session holds nothing"), WS->GetNameLedger().IsHeldByRunningSession(Host));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSNamesLedgerOwnRootsTest,
    "RealisticSensors.Names.Ledger.OwnRootsAreSeparateNamespaces", TestFlags)

bool FRSNamesLedgerOwnRootsTest::RunTest(const FString& Parameters)
{
    // The rigs of Controller.ExportName.OwnRootsFilesOnlyAllRecord: one name, three roots — three
    // namespaces (owner's decision 2026-10-19, Q-C), so not shared. Tracked by the world session
    // too, the three are written under that name in ONE root: shared there.
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = Fx.World ? Fx.World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    const FRig Rigs[] = {
        MakeRig(Fx.World, TEXT("Drone_C_0"), TEXT("Drone"), TEXT("Root0"), { FilesSink }),
        MakeRig(Fx.World, TEXT("Drone_C_1"), TEXT("Drone"), TEXT("Root1"), { FilesSink }),
        MakeRig(Fx.World, TEXT("Drone_C_2"), TEXT("Drone"), TEXT("Root2"), { FilesSink }),
    };
    for (const FRig& Rig : Rigs) { Rig.Controller->StartCapturing(); }
    TestEqual(TEXT("three hosts under one name, each in its own root: not shared"), WS->GetNameLedger().CountSharedNames(), 0);

    for (const FRig& Rig : Rigs) { Rig.Actor->Tags.Add(FName(TEXT("RS_Track"))); }
    WS->Sinks = { FilesSink };
    // The ledger's clash Error, once for the name, when the second of the three is taken in.
    AddExpectedErrorPlain(TEXT("are both written under the name"), EAutomationExpectedErrorFlags::Contains, 1);
    if (TestTrue(TEXT("the world session started"), RsNameTestHelpers::StartManual(WS, TEXT("Names_OwnRoots"))))
    {
        int64 Frame = 0; TArray<FSensorCaptureReport> Report; bool bFlushed = false; double FlushMs = 0.0; FString Error;
        TestTrue(TEXT("a capture ran"), WS->CaptureManual(Frame, Report, bFlushed, FlushMs, Error));
        TestEqual(TEXT("...tracked by the world session too: one name in its root, shared"), WS->GetNameLedger().CountSharedNames(), 1);
        WS->StopRecording();
    }
    for (const FRig& Rig : Rigs) { Rig.Controller->StopCapturing(); }
    RsNameTestHelpers::DeleteSession(TEXT("Names_OwnRoots"));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSNamesLedgerSequentialSessionsTest,
    "RealisticSensors.Names.Ledger.SequentialSessionsShareANamespace", TestFlags)

bool FRSNamesLedgerSequentialSessionsTest::RunTest(const FString& Parameters)
{
    // Two live objects written under one name in one namespace clash however far apart their
    // sessions ran (owner's decision 2026-10-19, Q-E): the first session's end frees the export
    // claims, not the name in the render's data.
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = Fx.World ? Fx.World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    FScopedNameAddressedSink Topics(TEXT("rs_test_topic_tokens"), /*bSpellsLikeATopic*/ true);
    FRefusalCapture Refusals;
    auto OneAfterTheOther = [this](const FRig& First, const FRig& Second)
    {
        First.Controller->StartCapturing();
        First.Controller->CaptureNow();
        First.Controller->StopCapturing();
        Second.Controller->StartCapturing();
        TestTrue(FString::Printf(TEXT("%s is admitted: the first session's end freed the claims"), *Second.Actor->GetName()),
            Second.Controller->FindFolderRefusal(Second.Sensor) == nullptr && Second.Sensor->IsInitialized());
    };

    // ONE live Error per name: Seq, and the two names the sink spells alike (keyed by the second's
    // name, Drone_1).
    AddExpectedErrorPlain(TEXT("are both written under the name"), EAutomationExpectedErrorFlags::Contains, 2);
    const FRig SeqA = MakeRig(Fx.World, TEXT("Seq_C_0"), TEXT("Seq"), TEXT("SeqRoot"), { FilesSink });
    const FRig SeqB = MakeRig(Fx.World, TEXT("Seq_C_1"), TEXT("Seq"), TEXT("SeqRoot"), { FilesSink });
    OneAfterTheOther(SeqA, SeqB);
    TestEqual(TEXT("one name, one root, one session after the other: shared"), WS->GetNameLedger().CountSharedNames(), 1);

    const FRig FarA = MakeRig(Fx.World, TEXT("Far_C_0"), TEXT("Far"), TEXT("FarA"), { FilesSink });
    const FRig FarB = MakeRig(Fx.World, TEXT("Far_C_1"), TEXT("Far"), TEXT("FarB"), { FilesSink });
    OneAfterTheOther(FarA, FarB);
    TestEqual(TEXT("one name, two roots: nothing more is shared"), WS->GetNameLedger().CountSharedNames(), 1);

    // "Drone-1" and "Drone_1": two names, two roots, and one topic token in a sink both list.
    const FRig SpellA = MakeRig(Fx.World, TEXT("Spell_C_0"), TEXT("Drone-1"), TEXT("SpellA"), { FilesSink, Topics.Name });
    const FRig SpellB = MakeRig(Fx.World, TEXT("Spell_C_1"), TEXT("Drone_1"), TEXT("SpellB"), { FilesSink, Topics.Name });
    OneAfterTheOther(SpellA, SpellB);
    TestEqual(TEXT("two names the sink spells alike: shared in its namespace"), WS->GetNameLedger().CountSharedNames(), 2);

    // "Drone-2": the same sink, a spelling of its own.
    const FRig SpellApart = MakeRig(Fx.World, TEXT("Spell_C_2"), TEXT("Drone-2"), TEXT("SpellC"), { FilesSink, Topics.Name });
    SpellApart.Controller->StartCapturing();
    TestEqual(TEXT("a name the sink spells apart adds nothing"), WS->GetNameLedger().CountSharedNames(), 2);

    // The count keys a spelled clash by its spelling, so it would read 2 as well if the spelling
    // ignored the host: read each host's spelling in the sink's namespace. (The probe sensor name is
    // the driver's own; the spelling is checked up to it.)
    const FString SinkNamespace = TEXT("sink|") + Topics.Name.ToString().ToLower();
    auto SpellingOf = [WS, &SinkNamespace](const AActor* Host)
    {
        const FString Path = Host->GetPathName();
        const FRsNameLedgerObject* O = WS->GetNameLedger().GetObjects().FindByPredicate(
            [&Path](const FRsNameLedgerObject& Each) { return Each.Path == Path; });
        const FRsNameLedgerEntry* E = O ? O->Entries.FindByPredicate(
            [&SinkNamespace](const FRsNameLedgerEntry& Each) { return Each.Namespace == SinkNamespace; }) : nullptr;
        return E ? E->SpelledName : FString(TEXT("<none>"));
    };
    const FString Spelled0 = SpellingOf(SpellA.Actor);
    const FString Spelled1 = SpellingOf(SpellB.Actor);
    const FString Spelled2 = SpellingOf(SpellApart.Actor);
    TestTrue(FString::Printf(TEXT("Drone-1 and Drone_1 are spelled alike, as the sink spells them (%s, %s)"), *Spelled0, *Spelled1),
        Spelled0.Equals(Spelled1, ESearchCase::CaseSensitive) && Spelled0.StartsWith(TEXT("/topic/Drone_1/"), ESearchCase::CaseSensitive));
    TestTrue(FString::Printf(TEXT("Drone-2 is spelled apart (%s)"), *Spelled2),
        !Spelled2.Equals(Spelled0, ESearchCase::CaseSensitive) && Spelled2.StartsWith(TEXT("/topic/Drone_2/"), ESearchCase::CaseSensitive));

    TestEqual(FString::Printf(TEXT("nothing is refused (got: %s)"), *FString::Join(Refusals.Lines, TEXT(" | "))), Refusals.Lines.Num(), 0);
    for (const FRig* Rig : { &SeqB, &FarB, &SpellB, &SpellApart }) { Rig->Controller->StopCapturing(); }
    return true;
}

// ----------------------------------------------------------------------------
// The same with a name-addressed sink in the lists: the second is refused
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSExportNameAddressedSinkTest,
    "RealisticSensors.Controller.ExportName.NameAddressedSinkRefusesSecond", TestFlags)

bool FRSExportNameAddressedSinkTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    USensorApiSubsystem* Api = Fx.World ? Fx.World->GetSubsystem<USensorApiSubsystem>() : nullptr;
    if (!Api) { AddError(TEXT("USensorApiSubsystem missing")); return false; }
    FScopedNameAddressedSink Topics(TEXT("rs_test_topics"));

    // Different output roots on purpose: no folder is shared, so only the sink's address collides.
    const FRig First = MakeRig(Fx.World, TEXT("Drone_C_0"), TEXT("Drone"), TEXT("RootA"), { FilesSink, Topics.Name });
    const FRig Second = MakeRig(Fx.World, TEXT("Drone_C_1"), TEXT("Drone"), TEXT("RootB"), { FilesSink, Topics.Name });

    AddExpectedErrorPlain(TEXT("REFUSED for this session"), EAutomationExpectedErrorFlags::Contains, 1);
    // The controller whose only sensor is refused says, at its session start, that the session holds none
    // (USensorController::StartCapturing; RealisticSensors.Controller.Driver.StartLineCountsHeldSensors).
    AddExpectedMessagePlain(TEXT("the session holds NO sensor"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    FRefusalCapture Errors;
    First.Controller->StartCapturing();
    Second.Controller->StartCapturing();

    TestTrue(TEXT("the first claimant is recorded"), First.Controller->FindFolderRefusal(First.Sensor) == nullptr);
    const FSensorFolderRefusal* Refusal = Second.Controller->FindFolderRefusal(Second.Sensor);
    if (TestNotNull(TEXT("the second controller's sensor is refused"), Refusal))
    {
        TestTrue(TEXT("...and the refusal names the holder"), Refusal->TakenBy.Get() == First.Sensor);
        TestTrue(FString::Printf(TEXT("...and the folder it would have written (%s)"), *Refusal->Folder),
            Refusal->Folder.EndsWith(TEXT("RootB/Drone/Cam")));
    }
    TestTrue(TEXT("the holder is initialized"), First.Sensor->IsInitialized());
    TestFalse(TEXT("the refused sensor is not"), Second.Sensor->IsInitialized());

    First.Controller->CaptureNow();
    Second.Controller->CaptureNow();
    TestEqual(TEXT("the holder captured"), First.Sensor->CaptureCount, 1);
    TestEqual(TEXT("the refused sensor did not"), Second.Sensor->CaptureCount, 0);

    // ONE Error: both actors, both owners, the address and its sink, the fix, and when it takes effect.
    if (TestEqual(TEXT("one refusal line"), Errors.Lines.Num(), 1))
    {
        const FString& E = Errors.Lines[0];
        for (const TCHAR* Needle : { TEXT("Drone_C_0"), TEXT("Drone_C_1"),
                                     TEXT("SensorController on Drone_C_0"), TEXT("SensorController on Drone_C_1"),
                                     TEXT("'Drone/Cam'"), TEXT("the sink 'rs_test_topics'"),
                                     TEXT("give each actor its own RS_Name"),
                                     TEXT("a tag changed now does nothing for the running session"),
                                     TEXT("start a new one, or unregister and register this sensor") })
        {
            TestTrue(FString::Printf(TEXT("the Error says \"%s\" (it says: %s)"), Needle, *E), E.Contains(Needle));
        }
    }

    // The same RPC visibility as a taken folder: list_sensors' `refused`.
    auto RefusedField = [Api](const AActor* Host) -> TSharedPtr<FJsonObject>
    {
        TSharedPtr<FJsonObject> P = MakeShared<FJsonObject>();
        P->SetStringField(TEXT("actor_id"), Host->GetName());
        int32 Code = 0;
        FString Msg;
        const TSharedPtr<FJsonObject> R = Api->InvokeMethod(TEXT("list_sensors"), P, Code, Msg);
        const TArray<TSharedPtr<FJsonValue>>* Sensors = nullptr;
        if (!R.IsValid() || !R->TryGetArrayField(TEXT("sensors"), Sensors) || Sensors->Num() != 1) { return nullptr; }
        const TSharedPtr<FJsonObject>* Obj = nullptr;
        return (*Sensors)[0]->AsObject()->TryGetObjectField(TEXT("refused"), Obj) ? *Obj : nullptr;
    };
    const TSharedPtr<FJsonObject> Wire = RefusedField(Second.Actor);
    if (TestTrue(TEXT("list_sensors reports the second sensor refused"), Wire.IsValid()))
    {
        TestEqual(TEXT("...sensor_id"), Wire->GetStringField(TEXT("sensor_id")), FString(TEXT("Drone_C_1::Cam")));
        TestEqual(TEXT("...taken_by"), Wire->GetStringField(TEXT("taken_by")), FString(TEXT("Drone_C_0::Cam")));
    }
    TestFalse(TEXT("list_sensors reports the first sensor not refused"), RefusedField(First.Actor).IsValid());

    // The fix, and when it takes effect: the tag alone does nothing for the running session...
    Second.Actor->Tags.Reset();
    Second.Actor->Tags.Add(FName(TEXT("RS_Name=Drone_1")));
    Second.Controller->CaptureNow();
    TestEqual(TEXT("a tag changed under the running session changes nothing"), Second.Sensor->CaptureCount, 0);
    // ...the owner's next session reads it.
    Second.Controller->StopCapturing();
    Second.Controller->StartCapturing();
    Second.Controller->CaptureNow();
    TestTrue(TEXT("with its own RS_Name the second records in its next session"),
        Second.Controller->FindFolderRefusal(Second.Sensor) == nullptr && Second.Sensor->CaptureCount == 1);

    Second.Controller->StopCapturing();
    First.Controller->StopCapturing();
    return true;
}

// ----------------------------------------------------------------------------
// Files only, ONE output root: refused for the folder
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSExportNameSameRootTest,
    "RealisticSensors.Controller.ExportName.SameRootRefusedByFolder", TestFlags)

bool FRSExportNameSameRootTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    const FRig First = MakeRig(Fx.World, TEXT("Drone_C_0"), TEXT("Drone"), TEXT("Shared"), { FilesSink });
    const FRig Second = MakeRig(Fx.World, TEXT("Drone_C_1"), TEXT("Drone"), TEXT("Shared"), { FilesSink });

    AddExpectedErrorPlain(TEXT("REFUSED for this session"), EAutomationExpectedErrorFlags::Contains, 1);
    AddExpectedMessagePlain(TEXT("the session holds NO sensor"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    FRefusalCapture Errors;
    First.Controller->StartCapturing();
    Second.Controller->StartCapturing();
    First.Controller->CaptureNow();
    Second.Controller->CaptureNow();

    const FSensorFolderRefusal* Refusal = Second.Controller->FindFolderRefusal(Second.Sensor);
    TestTrue(TEXT("the second is refused, by the first"), Refusal && Refusal->TakenBy.Get() == First.Sensor);
    TestTrue(TEXT("the first records"), First.Controller->FindFolderRefusal(First.Sensor) == nullptr && First.Sensor->CaptureCount == 1);
    TestEqual(TEXT("the refused sensor captured nothing"), Second.Sensor->CaptureCount, 0);
    if (TestEqual(TEXT("one refusal line"), Errors.Lines.Num(), 1))
    {
        const FString& E = Errors.Lines[0];
        for (const TCHAR* Needle : { TEXT("its folder "), TEXT("Shared/Drone/Cam"), TEXT("Drone_C_0"), TEXT("Drone_C_1"),
                                     TEXT("or each owner its own output root") })
        {
            TestTrue(FString::Printf(TEXT("the Error says \"%s\" (it says: %s)"), Needle, *E), E.Contains(Needle));
        }
    }
    Second.Controller->StopCapturing();
    First.Controller->StopCapturing();
    return true;
}

// ----------------------------------------------------------------------------
// Two names a sink spells alike are one address in that sink
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSExportNameSinkSpellingTest,
    "RealisticSensors.Controller.ExportName.SinkSpellingCollision", TestFlags)

bool FRSExportNameSinkSpellingTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    FScopedNameAddressedSink Topics(TEXT("rs_test_topic_tokens"), /*bSpellsLikeATopic*/ true);

    // "Drone-1" and "Drone_1" are two folders, and one topic token.
    {
        const FRig First = MakeRig(Fx.World, TEXT("DroneA"), TEXT("Drone-1"), TEXT("Shared"), { FilesSink });
        const FRig Second = MakeRig(Fx.World, TEXT("DroneB"), TEXT("Drone_1"), TEXT("Shared"), { FilesSink });
        FRefusalCapture Refusals;
        First.Controller->StartCapturing();
        Second.Controller->StartCapturing();
        TestTrue(TEXT("files only: two folders, both record"), First.Controller->FindFolderRefusal(First.Sensor) == nullptr
            && Second.Controller->FindFolderRefusal(Second.Sensor) == nullptr && Second.Sensor->IsInitialized());
        TestEqual(TEXT("files only: nothing is refused"), Refusals.Lines.Num(), 0);
        First.Controller->StopCapturing();
        Second.Controller->StopCapturing();
    }
    {
        const FRig First = MakeRig(Fx.World, TEXT("DroneC"), TEXT("Drone-1"), TEXT("Shared"), { FilesSink, Topics.Name });
        const FRig Second = MakeRig(Fx.World, TEXT("DroneD"), TEXT("Drone_1"), TEXT("Shared"), { FilesSink, Topics.Name });
        AddExpectedErrorPlain(TEXT("REFUSED for this session"), EAutomationExpectedErrorFlags::Contains, 1);
        // Q-E (owner, 2026-10-19): DroneC writes "Drone-1" in the root DroneA wrote it in above, and
        // DroneA still lives — a clash of the render's data, though their sessions ran one after the
        // other: ONE Error. The claims are unchanged.
        AddExpectedErrorPlain(TEXT("are both written under the name"), EAutomationExpectedErrorFlags::Contains, 1);
        AddExpectedMessagePlain(TEXT("the session holds NO sensor"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
        FRefusalCapture Errors;
        First.Controller->StartCapturing();
        Second.Controller->StartCapturing();
        const FSensorFolderRefusal* Refusal = Second.Controller->FindFolderRefusal(Second.Sensor);
        TestTrue(TEXT("with the sink listed: the name it spells like the holder's is refused"),
            Refusal && Refusal->TakenBy.Get() == First.Sensor);
        TestTrue(TEXT("...and the Error gives the address in the sink's spelling"),
            Errors.Lines.Num() == 1 && Errors.Lines[0].Contains(TEXT("'/topic/Drone_1/Cam'")));
        First.Controller->StopCapturing();
        Second.Controller->StopCapturing();
    }
    return true;
}

// ----------------------------------------------------------------------------
// ...and INSIDE one session
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSExportNameSinkSpellingOneSessionTest,
    "RealisticSensors.Controller.ExportName.SinkSpellingCollisionInsideOneSession", TestFlags)

bool FRSExportNameSinkSpellingOneSessionTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    FScopedNameAddressedSink Topics(TEXT("rs_test_topic_tokens"), /*bSpellsLikeATopic*/ true);

    // ONE controller, one host, two sensors: "Cam-1" and "Cam_1" are two folders and — in a sink
    // that spells them alike — one address. The session's own folder check sees no collision.
    auto MakeHost = [&](const TCHAR* ActorName, const TArray<FName>& Sinks, UTestSensor*& OutDash, UTestSensor*& OutUnderscore)
    {
        FRig Rig = MakeRig(Fx.World, ActorName, ActorName, TEXT("OneSession"), Sinks, /*bRegisterSensor*/ false);
        OutDash = AddSensor(Rig.Actor, TEXT("Cam-1"), ESensorControlMode::Group);
        OutUnderscore = AddSensor(Rig.Actor, TEXT("Cam_1"), ESensorControlMode::Group);
        Rig.Controller->RegisterSensor(TScriptInterface<ISensorInterface>(OutDash));
        Rig.Controller->RegisterSensor(TScriptInterface<ISensorInterface>(OutUnderscore));
        return Rig;
    };
    {
        UTestSensor* Dash = nullptr;
        UTestSensor* Underscore = nullptr;
        const FRig Rig = MakeHost(TEXT("FilesOnlyHost"), { FilesSink }, Dash, Underscore);
        FRefusalCapture Refusals;
        Rig.Controller->StartCapturing();
        Rig.Controller->CaptureNow();
        TestTrue(TEXT("precondition: the two sensors have two folders"), Dash->GetExportBasePath() != Underscore->GetExportBasePath());
        TestTrue(TEXT("files only: both record"), Dash->CaptureCount == 1 && Underscore->CaptureCount == 1 && Refusals.Lines.Num() == 0);
        Rig.Controller->StopCapturing();
    }
    {
        UTestSensor* Dash = nullptr;
        UTestSensor* Underscore = nullptr;
        const FRig Rig = MakeHost(TEXT("TopicsHost"), { FilesSink, Topics.Name }, Dash, Underscore);
        AddExpectedErrorPlain(TEXT("REFUSED for this session"), EAutomationExpectedErrorFlags::Contains, 1);
        FRefusalCapture Errors;
        Rig.Controller->StartCapturing();
        Rig.Controller->CaptureNow();
        const FSensorFolderRefusal* Refusal = Rig.Controller->FindFolderRefusal(Underscore);
        TestTrue(TEXT("with the sink listed: the second sensor of the SAME session is refused, by the first"),
            Refusal && Refusal->TakenBy.Get() == Dash && Rig.Controller->FindFolderRefusal(Dash) == nullptr);
        TestTrue(TEXT("...whole: it captures nothing, its files included"), Dash->CaptureCount == 1 && Underscore->CaptureCount == 0
            && !Underscore->IsInitialized());
        TestTrue(TEXT("...with one Error giving the address"), Errors.Lines.Num() == 1 && Errors.Lines[0].Contains(TEXT("'/topic/TopicsHost/Cam_1'")));
        Rig.Controller->StopCapturing();
    }
    return true;
}

// ----------------------------------------------------------------------------
// A sink's name is an FName: one sink in any case
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSExportNameSinkNameCaseTest,
    "RealisticSensors.Controller.ExportName.SinkNameCaseIsOneSink", TestFlags)

bool FRSExportNameSinkNameCaseTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    FScopedNameAddressedSink Topics(TEXT("rs_test_topics"));
    // Built from text, so the two keep the spelling their list gave them.
    const FName Lower(TEXT("rs_test_topics"));
    const FName Upper(TEXT("RS_TEST_TOPICS"));
    if (!TestTrue(TEXT("precondition: the two spellings are one FName, and one registered sink"),
            Lower == Upper && FSensorSinkRegistry::Get().Find(Upper).IsValid()))
    {
        return false;
    }
    TestEqual(TEXT("the key folds the sink's name"), FSensorExportClaims::AddressKey(Upper, TEXT("Drone/Cam")),
        FSensorExportClaims::AddressKey(Lower, TEXT("Drone/Cam")));
    TestFalse(TEXT("...and keeps the address's case"), FSensorExportClaims::AddressKey(Lower, TEXT("Drone/Cam"))
        .Equals(FSensorExportClaims::AddressKey(Lower, TEXT("drone/cam")), ESearchCase::CaseSensitive));

    const FRig First = MakeRig(Fx.World, TEXT("Drone_C_0"), TEXT("Drone"), TEXT("RootA"), { FilesSink, Lower });
    const FRig Second = MakeRig(Fx.World, TEXT("Drone_C_1"), TEXT("Drone"), TEXT("RootB"), { FilesSink, Upper });
    AddExpectedErrorPlain(TEXT("REFUSED for this session"), EAutomationExpectedErrorFlags::Contains, 1);
    AddExpectedMessagePlain(TEXT("the session holds NO sensor"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    First.Controller->StartCapturing();
    Second.Controller->StartCapturing();
    const FSensorFolderRefusal* Refusal = Second.Controller->FindFolderRefusal(Second.Sensor);
    TestTrue(TEXT("'rs_test_topics' in one list and 'RS_TEST_TOPICS' in the other: one sink, one address — refused"),
        Refusal && Refusal->TakenBy.Get() == First.Sensor);
    Second.Controller->StopCapturing();
    First.Controller->StopCapturing();
    return true;
}

// ----------------------------------------------------------------------------
// A sensor refused part of the way through its claims holds nothing
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSExportNameRefusedHoldsNothingTest,
    "RealisticSensors.Controller.ExportName.RefusedSensorHoldsNothing", TestFlags)

bool FRSExportNameRefusedHoldsNothingTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = Fx.World ? Fx.World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    const TSharedRef<FSensorExportClaims, ESPMode::ThreadSafe> Claims = WS->GetExportClaims();
    FScopedNameAddressedSink SinkA(TEXT("rs_test_topics_a"));
    FScopedNameAddressedSink SinkB(TEXT("rs_test_topics_b"));
    // One refusal per case below.
    AddExpectedErrorPlain(TEXT("REFUSED for this session"), EAutomationExpectedErrorFlags::Contains, 3);
    AddExpectedMessagePlain(TEXT("the session holds NO sensor"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 3);

    auto Keys = [&](const UObject* Sensor) { return FString::Join(Claims->GetKeysHeldBy(Sensor), TEXT(" , ")); };

    // (1) Its folder is FREE and taken first; the address is held. The folder must go back.
    {
        const FRig Holder = MakeRig(Fx.World, TEXT("Case1_Holder"), TEXT("One"), TEXT("Case1_RootA"), { FilesSink, SinkA.Name });
        const FRig Refused = MakeRig(Fx.World, TEXT("Case1_Refused"), TEXT("One"), TEXT("Case1_RootB"), { FilesSink, SinkA.Name });
        Holder.Controller->StartCapturing();
        Refused.Controller->StartCapturing();
        TestTrue(TEXT("[1] refused"), Refused.Controller->FindFolderRefusal(Refused.Sensor) != nullptr);
        TestEqual(FString::Printf(TEXT("[1] the refused sensor holds nothing (holds: %s)"), *Keys(Refused.Sensor)),
            Claims->GetKeysHeldBy(Refused.Sensor).Num(), 0);
        const TArray<FString> Held = Claims->GetKeysHeldBy(Holder.Sensor);
        TestTrue(FString::Printf(TEXT("[1] the holder holds exactly its folder and its address (holds: %s)"), *Keys(Holder.Sensor)),
            Held.Num() == 2 && Held.Contains(FSensorExportClaims::FolderKey(Holder.Sensor->GetExportBasePath()))
            && Held.Contains(FSensorExportClaims::AddressKey(SinkA.Name, TEXT("One/Cam"))));
        TestEqual(TEXT("[1] and that is all the world holds"), Claims->Num(), 2);

        // The folder it had taken is free: a files-only copy under the same root and name records.
        const FRig Next = MakeRig(Fx.World, TEXT("Case1_Next"), TEXT("One"), TEXT("Case1_RootB"), { FilesSink });
        Next.Controller->StartCapturing();
        TestTrue(TEXT("[1] the folder the refused sensor had claimed is free"), Next.Controller->FindFolderRefusal(Next.Sensor) == nullptr);
        Next.Controller->StopCapturing();
        Refused.Controller->StopCapturing();
        Holder.Controller->StopCapturing();
        TestEqual(TEXT("[1] nothing left"), Claims->Num(), 0);
    }

    // (2) Folder free, the FIRST sink's address free, the second's held: both must go back.
    {
        const FRig Holder = MakeRig(Fx.World, TEXT("Case2_Holder"), TEXT("Two"), TEXT("Case2_RootA"), { FilesSink, SinkB.Name });
        const FRig Refused = MakeRig(Fx.World, TEXT("Case2_Refused"), TEXT("Two"), TEXT("Case2_RootB"), { FilesSink, SinkA.Name, SinkB.Name });
        Holder.Controller->StartCapturing();
        Refused.Controller->StartCapturing();
        TestTrue(TEXT("[2] refused"), Refused.Controller->FindFolderRefusal(Refused.Sensor) != nullptr);
        TestEqual(FString::Printf(TEXT("[2] the refused sensor holds nothing (holds: %s)"), *Keys(Refused.Sensor)),
            Claims->GetKeysHeldBy(Refused.Sensor).Num(), 0);
        TestEqual(TEXT("[2] the world holds the holder's two claims only"), Claims->Num(), 2);

        // Its folder AND its address in the first sink are free.
        const FRig Next = MakeRig(Fx.World, TEXT("Case2_Next"), TEXT("Two"), TEXT("Case2_RootB"), { FilesSink, SinkA.Name });
        Next.Controller->StartCapturing();
        TestTrue(TEXT("[2] the folder and the first sink's address it had claimed are free"),
            Next.Controller->FindFolderRefusal(Next.Sensor) == nullptr && Claims->GetKeysHeldBy(Next.Sensor).Num() == 2);
        Next.Controller->StopCapturing();
        Refused.Controller->StopCapturing();
        Holder.Controller->StopCapturing();
    }

    // (3) The reverse: the FOLDER is held, the address free. Nothing is claimed past the refusal.
    {
        const FRig Holder = MakeRig(Fx.World, TEXT("Case3_Holder"), TEXT("Three"), TEXT("Case3_Shared"), { FilesSink });
        const FRig Refused = MakeRig(Fx.World, TEXT("Case3_Refused"), TEXT("Three"), TEXT("Case3_Shared"), { FilesSink, SinkA.Name });
        Holder.Controller->StartCapturing();
        Refused.Controller->StartCapturing();
        TestTrue(TEXT("[3] refused"), Refused.Controller->FindFolderRefusal(Refused.Sensor) != nullptr);
        TestEqual(FString::Printf(TEXT("[3] the refused sensor holds nothing (holds: %s)"), *Keys(Refused.Sensor)),
            Claims->GetKeysHeldBy(Refused.Sensor).Num(), 0);
        TestEqual(TEXT("[3] the world holds the holder's folder only"), Claims->Num(), 1);

        // The address it never reached is free for a copy under another root.
        const FRig Next = MakeRig(Fx.World, TEXT("Case3_Next"), TEXT("Three"), TEXT("Case3_Other"), { FilesSink, SinkA.Name });
        Next.Controller->StartCapturing();
        TestTrue(TEXT("[3] the address is free"), Next.Controller->FindFolderRefusal(Next.Sensor) == nullptr);
        Next.Controller->StopCapturing();
        Refused.Controller->StopCapturing();
        Holder.Controller->StopCapturing();
    }
    TestEqual(TEXT("nothing is held at the end"), Claims->Num(), 0);
    return true;
}

// ----------------------------------------------------------------------------
// One function for the host a sensor's records name and the host it is claimed under
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSExportNameOneHostTest,
    "RealisticSensors.Controller.ExportName.OneHostForRecordsAndClaims", TestFlags)

bool FRSExportNameOneHostTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = Fx.World ? Fx.World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    FScopedNameAddressedSink Topics(TEXT("rs_test_topics"));

    // The host is the owner of the sensor as an ACTOR component: a component that is not a scene
    // component has one too (looked for through USceneComponent it had none, and was claimed as
    // "Unknown/<name>" while its records named its actor).
    AActor* Host = SpawnHost(Fx.World, TEXT("Drone_C_0"), TEXT("Drone"));
    UActorComponent* NotAScene = NewObject<USensorController>(Host, FName(TEXT("PlainComponent")));   // UActorComponent itself is abstract
    TestTrue(TEXT("precondition: an actor component that is not a scene component"), !NotAScene->IsA<USceneComponent>());
    TestTrue(TEXT("its host is its owning actor"), FSensorInterfaceUtils::GetSensorHostActor(NotAScene) == Host);
    TestTrue(TEXT("a scene component's too"), FSensorInterfaceUtils::GetSensorHostActor(NewObject<USceneComponent>(Host)) == Host);
    TestNull(TEXT("an object that is not a component has none"), FSensorInterfaceUtils::GetSensorHostActor(Host));
    TestNull(TEXT("nor has null"), FSensorInterfaceUtils::GetSensorHostActor(nullptr));

    // On a real sensor: the record's HostName, the folder and the claimed address are that host's.
    const FRig Rig = MakeRig(Fx.World, TEXT("Drone_C_1"), TEXT("Twin"), TEXT("OneHost"), { FilesSink, Topics.Name });
    Rig.Controller->StartCapturing();
    const FString HostName = FRsNameRegistry::NameForLookup(FSensorInterfaceUtils::GetSensorHostActor(Rig.Sensor));
    const FSensorOutputRecord Record = FSensorOutput::MakeSidecarRecord(*Rig.Sensor, TEXT("probe"), TEXT("txt"),
        FSensorPayload::MakeText(FString(TEXT("x"))));
    TestEqual(TEXT("the record names the host"), Record.HostName, HostName);
    TestEqual(TEXT("...which is the actor's RS_Name"), HostName, FString(TEXT("Twin")));
    TestTrue(TEXT("the folder sits under the host"), Rig.Sensor->GetExportBasePath().EndsWith(HostName / Record.SensorName));
    TestTrue(FString::Printf(TEXT("the claimed address is the record's (holds: %s)"),
            *FString::Join(WS->GetExportClaims()->GetKeysHeldBy(Rig.Sensor), TEXT(" , "))),
        WS->GetExportClaims()->GetKeysHeldBy(Rig.Sensor).Contains(FSensorExportClaims::AddressKey(Topics.Name, Record.HostName / Record.SensorName)));
    Rig.Controller->StopCapturing();
    return true;
}

// ----------------------------------------------------------------------------
// Different names: both record
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSExportNameDifferentNamesTest,
    "RealisticSensors.Controller.ExportName.DifferentNamesBothRecord", TestFlags)

bool FRSExportNameDifferentNamesTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    FScopedNameAddressedSink Topics(TEXT("rs_test_topics"));
    // Each actor its own RS_Name — the fix the Error asks for — under ONE output root.
    const FRig First = MakeRig(Fx.World, TEXT("Drone_C_0"), TEXT("Drone_0"), TEXT("Shared"), { FilesSink, Topics.Name });
    const FRig Second = MakeRig(Fx.World, TEXT("Drone_C_1"), TEXT("Drone_1"), TEXT("Shared"), { FilesSink, Topics.Name });

    FRefusalCapture Refusals;   // an unexpected Error fails the test by itself
    First.Controller->StartCapturing();
    Second.Controller->StartCapturing();
    First.Controller->CaptureNow();
    Second.Controller->CaptureNow();

    TestTrue(TEXT("neither is refused"), First.Controller->FindFolderRefusal(First.Sensor) == nullptr
        && Second.Controller->FindFolderRefusal(Second.Sensor) == nullptr);
    TestEqual(TEXT("the first captured"), First.Sensor->CaptureCount, 1);
    TestEqual(TEXT("the second captured"), Second.Sensor->CaptureCount, 1);
    TestEqual(FString::Printf(TEXT("nothing is refused (got: %s)"), *FString::Join(Refusals.Lines, TEXT(" | "))), Refusals.Lines.Num(), 0);

    USensorWorldSubsystem* WS = Fx.World->GetSubsystem<USensorWorldSubsystem>();
    if (TestNotNull(TEXT("the world subsystem holds the claims"), WS))
    {
        TestEqual(TEXT("each holds its folder and its address in the sink"), WS->GetExportClaims()->Num(), 4);
        First.Controller->StopCapturing();
        Second.Controller->StopCapturing();
        TestEqual(TEXT("none held once both ended"), WS->GetExportClaims()->Num(), 0);
    }
    return true;
}

// ----------------------------------------------------------------------------
// The first session ending frees the name
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSExportNameFreedAtSessionEndTest,
    "RealisticSensors.Controller.ExportName.FirstSessionEndFreesName", TestFlags)

bool FRSExportNameFreedAtSessionEndTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    FScopedNameAddressedSink Topics(TEXT("rs_test_topics"));
    const FRig First = MakeRig(Fx.World, TEXT("Drone_C_0"), TEXT("Drone"), TEXT("RootA"), { FilesSink, Topics.Name });
    const FRig Second = MakeRig(Fx.World, TEXT("Drone_C_1"), TEXT("Drone"), TEXT("RootB"), { FilesSink, Topics.Name });

    // Exactly one refusal in this test: the first controller's, when it comes back below.
    AddExpectedErrorPlain(TEXT("REFUSED for this session"), EAutomationExpectedErrorFlags::Contains, 1);
    AddExpectedMessagePlain(TEXT("the session holds NO sensor"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    // Q-E (owner, 2026-10-19): two live hosts written under one name in one namespace — here the
    // name-addressed sink's world-wide one — are a clash of the render's data, though their sessions
    // ran one after the other: ONE Error. The claims below are unchanged.
    AddExpectedErrorPlain(TEXT("are both written under the name"), EAutomationExpectedErrorFlags::Contains, 1);

    First.Controller->StartCapturing();
    First.Controller->CaptureNow();
    First.Controller->StopCapturing();

    // The name is free: the second takes it and records.
    Second.Controller->StartCapturing();
    Second.Controller->CaptureNow();
    TestTrue(TEXT("after the first session ended the second is not refused"),
        Second.Controller->FindFolderRefusal(Second.Sensor) == nullptr);
    TestEqual(TEXT("...and captures"), Second.Sensor->CaptureCount, 1);

    // ...and now the second holds it: the first, starting again, is the one refused.
    First.Controller->StartCapturing();
    First.Controller->CaptureNow();
    const FSensorFolderRefusal* Refusal = First.Controller->FindFolderRefusal(First.Sensor);
    TestTrue(TEXT("the first is refused while the second's session holds the name"),
        Refusal && Refusal->TakenBy.Get() == Second.Sensor);
    TestEqual(TEXT("...and captured nothing more"), First.Sensor->CaptureCount, 1);
    First.Controller->StopCapturing();

    // A sensor that LEAVES its running session frees what it held, as it frees its folder.
    Second.Controller->UnregisterSensor(TScriptInterface<ISensorInterface>(Second.Sensor));
    First.Controller->StartCapturing();
    First.Controller->CaptureNow();
    TestTrue(TEXT("after the holder left its session the first is not refused"),
        First.Controller->FindFolderRefusal(First.Sensor) == nullptr);
    TestEqual(TEXT("...and captures"), First.Sensor->CaptureCount, 2);

    First.Controller->StopCapturing();
    Second.Controller->StopCapturing();
    return true;
}

// ----------------------------------------------------------------------------
// The world recorder and a controller
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSExportNameWorldAndControllerTest,
    "RealisticSensors.Controller.ExportName.WorldRecorderAndController", TestFlags)

bool FRSExportNameWorldAndControllerTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = Fx.World ? Fx.World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    FScopedNameAddressedSink Topics(TEXT("rs_test_topics"));
    WS->Sinks = { FilesSink, Topics.Name };

    // One actor recorded by the world recorder, its twin by its own controller.
    AActor* WorldHost = SpawnHost(Fx.World, TEXT("Drone_C_0"), TEXT("Drone"));
    UTestSensor* WorldSensor = AddSensor(WorldHost, TEXT("Cam"), ESensorControlMode::World);
    WS->RegisterSensor(TScriptInterface<ISensorInterface>(WorldSensor));
    const FRig Rig = MakeRig(Fx.World, TEXT("Drone_C_1"), TEXT("Drone"), TEXT("RootB"), { FilesSink, Topics.Name });

    // Two refusals: the controller's while the world session runs, then the world's while the
    // controller's does.
    AddExpectedErrorPlain(TEXT("REFUSED for this session"), EAutomationExpectedErrorFlags::Contains, 2);
    AddExpectedMessagePlain(TEXT("the session holds NO sensor"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    // ...and the first world session says the name once: the controller's host is a live actor
    // nothing writes, under the name of the host it does (2026-10-14; RealisticSensors.ActorNames.
    // SharedNotHeld.*). The second does not say its own refused host beside the controller's running
    // session: the refusal's Error says that collision (USensorWorldSubsystem::IsHostOfARefusedSensor).
    AddExpectedMessagePlain(TEXT("shares ONE name with"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    // Q-E: the controller's later session writes its host under the name in the sink's world-wide
    // namespace (WS->Sinks holds it too), beside the world host written by the first: ONE Error.
    AddExpectedErrorPlain(TEXT("are both written under the name"), EAutomationExpectedErrorFlags::Contains, 1);

    if (!TestTrue(TEXT("the world session started"),
            WS->StartRecording(ERSRecordingMode::Manual, 0.033f, TEXT("ExportNameWorld"), TEXT("RealisticSensorsTests"))))
    {
        return false;
    }
    Rig.Controller->StartCapturing();
    const FSensorFolderRefusal* Refusal = Rig.Controller->FindFolderRefusal(Rig.Sensor);
    TestTrue(TEXT("the controller's sensor is refused while the world session holds the name"),
        Refusal && Refusal->TakenBy.Get() == WorldSensor);
    TestTrue(TEXT("the world's sensor is recorded"), WS->FindSessionFolderRefusal(WorldSensor) == nullptr
        && WorldSensor->IsInitialized());
    TestFalse(TEXT("the controller's is not initialized"), Rig.Sensor->IsInitialized());
    Rig.Controller->StopCapturing();
    WS->StopRecording();

    // The other order: the controller's session first, then the world recorder's.
    Rig.Controller->StartCapturing();
    TestTrue(TEXT("with the world session ended the controller's sensor is recorded"),
        Rig.Controller->FindFolderRefusal(Rig.Sensor) == nullptr && Rig.Sensor->IsInitialized());
    if (TestTrue(TEXT("the second world session started"),
            WS->StartRecording(ERSRecordingMode::Manual, 0.033f, TEXT("ExportNameWorld2"), TEXT("RealisticSensorsTests"))))
    {
        const FSensorFolderRefusal* WorldRefusal = WS->FindSessionFolderRefusal(WorldSensor);
        TestTrue(TEXT("the world's sensor is refused while the controller's session holds the name"),
            WorldRefusal && WorldRefusal->TakenBy.Get() == Rig.Sensor);
        WS->StopRecording();
    }
    Rig.Controller->StopCapturing();
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSExportNameStoppedControllerRefusalTest,
    "RealisticSensors.Controller.ExportName.StoppedControllerRefusalIsNotTrusted", TestFlags)

bool FRSExportNameStoppedControllerRefusalTest::RunTest(const FString& Parameters)
{
    // A STOPPED controller keeps its refusals until its next session. They say nothing of a world
    // session that starts later: its host, not held, is said as sharing the world host's name.
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = Fx.World ? Fx.World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    FScopedNameAddressedSink Topics(TEXT("rs_test_topics"));
    WS->Sinks = { FilesSink, Topics.Name };
    AActor* WorldHost = SpawnHost(Fx.World, TEXT("Drone_C_0"), TEXT("Drone"));
    UTestSensor* WorldSensor = AddSensor(WorldHost, TEXT("Cam"), ESensorControlMode::World);
    WS->RegisterSensor(TScriptInterface<ISensorInterface>(WorldSensor));
    const FRig Rig = MakeRig(Fx.World, TEXT("Drone_C_1"), TEXT("Drone"), TEXT("RootStopped"), { FilesSink, Topics.Name });

    AddExpectedErrorPlain(TEXT("REFUSED for this session"), EAutomationExpectedErrorFlags::Contains, 1);
    AddExpectedMessagePlain(TEXT("the session holds NO sensor"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    // Said at each world start: the first before the controller ran, the second after it STOPPED.
    AddExpectedMessagePlain(RealisticSensorsTests::NotHeldNameText(), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 2);
    RealisticSensorsTests::FTextCapture NotHeld(RealisticSensorsTests::NotHeldNameText());
    TestTrue(TEXT("world session 1 started"), WS->StartRecording(ERSRecordingMode::Manual, 0.033f, TEXT("ExportNameStopped1"), TEXT("RealisticSensorsTests")));
    Rig.Controller->StartCapturing();
    TestTrue(TEXT("the controller's sensor is refused while the world session holds the name"), Rig.Controller->FindFolderRefusal(Rig.Sensor) != nullptr);
    Rig.Controller->StopCapturing();
    WS->StopRecording();
    if (!TestTrue(TEXT("precondition: the stopped controller still keeps its refusal"), Rig.Controller->FindFolderRefusal(Rig.Sensor) != nullptr))
    {
        return false;
    }
    TestTrue(TEXT("world session 2 started"), WS->StartRecording(ERSRecordingMode::Manual, 0.033f, TEXT("ExportNameStopped2"), TEXT("RealisticSensorsTests")));
    TestEqual(TEXT("the second start says the name: the stopped controller's refusal is not trusted"), NotHeld.Num(), 2);
    WS->StopRecording();
    return true;
}

// ----------------------------------------------------------------------------
// A holder destroyed while its session runs holds nothing
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSExportNameHolderDestroyedTest,
    "RealisticSensors.Controller.ExportName.HolderDestroyedFreesName", TestFlags)

bool FRSExportNameHolderDestroyedTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = Fx.World ? Fx.World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    FScopedNameAddressedSink Topics(TEXT("rs_test_topics"));
    const FRig First = MakeRig(Fx.World, TEXT("Drone_C_0"), TEXT("Drone"), TEXT("Shared"), { FilesSink, Topics.Name });
    const FRig Second = MakeRig(Fx.World, TEXT("Drone_C_1"), TEXT("Drone"), TEXT("Shared"), { FilesSink, Topics.Name });

    First.Controller->StartCapturing();
    TestEqual(TEXT("the first holds its folder and its address"), WS->GetExportClaims()->Num(), 2);

    // The whole actor goes — its controller and its sensor with it — with the session running.
    First.Actor->Destroy();
    TestEqual(TEXT("a destroyed holder holds nothing"), WS->GetExportClaims()->Num(), 0);

    FRefusalCapture Refusals;
    Second.Controller->StartCapturing();
    Second.Controller->CaptureNow();
    TestTrue(TEXT("the twin, under the same root and name, records"),
        Second.Controller->FindFolderRefusal(Second.Sensor) == nullptr && Second.Sensor->CaptureCount == 1);
    TestEqual(TEXT("...and nothing is refused"), Refusals.Lines.Num(), 0);
    Second.Controller->StopCapturing();
    return true;
}

// ----------------------------------------------------------------------------
// A driver destroyed with its session running gives its claims back
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSExportNameDriverDestroyedTest,
    "RealisticSensors.Controller.ExportName.DriverDestroyedReleasesClaims", TestFlags)

bool FRSExportNameDriverDestroyedTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = Fx.World ? Fx.World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    FScopedNameAddressedSink Topics(TEXT("rs_test_topics"));

    // An owner that dies with its session running and no EndPlay never calls EndSession. Its
    // sensor OUTLIVES it here (it sits on another actor), so nothing but the driver's own
    // destructor can give the claims back.
    AActor* Host = SpawnHost(Fx.World, TEXT("Drone_C_0"), TEXT("Drone"));
    UTestSensor* Orphan = AddSensor(Host, TEXT("Cam"), ESensorControlMode::Manual);
    Orphan->GetCommonSettings().Sinks = { FilesSink, Topics.Name };   // a Manual sensor's own list

    FPlainDriverOwner Owner;
    TUniquePtr<FSensorCaptureDriver> Driver = MakeUnique<FSensorCaptureDriver>();
    Driver->AddSensor(Owner, TScriptInterface<ISensorInterface>(Orphan));
    Driver->BeginSession(Owner, TestRoot(TEXT("Shared")), FString(), 0.0, {}, nullptr);
    TestTrue(TEXT("the session took the sensor in"), Driver->HoldsInRunningSession(Orphan));
    TestEqual(TEXT("...and holds its folder and its address"), WS->GetExportClaims()->Num(), 2);

    // The twin is refused while that session runs...
    const FRig Twin = MakeRig(Fx.World, TEXT("Drone_C_1"), TEXT("Drone"), TEXT("Shared"), { FilesSink, Topics.Name });
    // Q-E (owner, 2026-10-19): the orphan's host was written by the destroyed driver's session under
    // root Shared and the sink, and still lives; the twin's later session writes the name there too:
    // ONE Error. The claims are unchanged.
    AddExpectedErrorPlain(TEXT("are both written under the name"), EAutomationExpectedErrorFlags::Contains, 1);
    AddExpectedErrorPlain(TEXT("REFUSED for this session"), EAutomationExpectedErrorFlags::Contains, 1);
    AddExpectedMessagePlain(TEXT("the session holds NO sensor"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    Twin.Controller->StartCapturing();
    TestTrue(TEXT("the twin is refused while the driver's session runs"), Twin.Controller->FindFolderRefusal(Twin.Sensor) != nullptr);
    Twin.Controller->StopCapturing();

    // ...and the driver goes away WITHOUT EndSession.
    Driver.Reset();
    TestTrue(TEXT("the sensor outlived its driver"), IsValid(Orphan));
    TestEqual(TEXT("the destroyed driver holds nothing"), WS->GetExportClaims()->Num(), 0);

    Twin.Controller->StartCapturing();
    Twin.Controller->CaptureNow();
    TestTrue(TEXT("the twin records once the driver is gone"),
        Twin.Controller->FindFolderRefusal(Twin.Sensor) == nullptr && Twin.Sensor->CaptureCount == 1);
    Twin.Controller->StopCapturing();
    return true;
}

// ----------------------------------------------------------------------------
// A sensor registering with a RUNNING session is judged the same way
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSExportNameMidSessionAttachTest,
    "RealisticSensors.Controller.ExportName.MidSessionAttachRefused", TestFlags)

bool FRSExportNameMidSessionAttachTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    FScopedNameAddressedSink Topics(TEXT("rs_test_topics"));
    const FRig First = MakeRig(Fx.World, TEXT("Drone_C_0"), TEXT("Drone"), TEXT("RootA"), { FilesSink, Topics.Name });
    // The second controller starts EMPTY; its sensor registers once both sessions run.
    const FRig Second = MakeRig(Fx.World, TEXT("Drone_C_1"), TEXT("Drone"), TEXT("RootB"), { FilesSink, Topics.Name },
        /*bRegisterSensor*/ false);

    AddExpectedErrorPlain(TEXT("REFUSED for this session"), EAutomationExpectedErrorFlags::Contains, 1);
    // Q-E (owner, 2026-10-19): two live hosts written under one name in one namespace — here the
    // name-addressed sink's world-wide one — are a clash of the render's data, though their sessions
    // ran one after the other: ONE Error. The claims below are unchanged.
    AddExpectedErrorPlain(TEXT("are both written under the name"), EAutomationExpectedErrorFlags::Contains, 1);
    First.Controller->StartCapturing();
    Second.Controller->StartCapturing();

    Second.Controller->RegisterSensor(TScriptInterface<ISensorInterface>(Second.Sensor));
    const FSensorFolderRefusal* Refusal = Second.Controller->FindFolderRefusal(Second.Sensor);
    TestTrue(TEXT("a sensor attached mid-session onto a held name is refused, by the holder"),
        Refusal && Refusal->TakenBy.Get() == First.Sensor);
    TestFalse(TEXT("...and not initialized"), Second.Sensor->IsInitialized());
    Second.Controller->CaptureNow();
    TestEqual(TEXT("...nor captured"), Second.Sensor->CaptureCount, 0);

    // Once the name is free, registering again joins the session that is still running.
    First.Controller->StopCapturing();
    Second.Controller->CaptureNow();
    TestEqual(TEXT("the running session does not look again by itself"), Second.Sensor->CaptureCount, 0);
    Second.Controller->UnregisterSensor(TScriptInterface<ISensorInterface>(Second.Sensor));
    Second.Controller->RegisterSensor(TScriptInterface<ISensorInterface>(Second.Sensor));
    Second.Controller->CaptureNow();
    TestTrue(TEXT("unregistered and registered again, it joins and records"),
        Second.Controller->FindFolderRefusal(Second.Sensor) == nullptr && Second.Sensor->CaptureCount == 1);
    Second.Controller->StopCapturing();
    return true;
}

// ----------------------------------------------------------------------------
// A Paused session is a running one
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSExportNamePausedHolderTest,
    "RealisticSensors.Controller.ExportName.PausedHolderStillHolds", TestFlags)

bool FRSExportNamePausedHolderTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    FScopedNameAddressedSink Topics(TEXT("rs_test_topics"));
    const FRig First = MakeRig(Fx.World, TEXT("Drone_C_0"), TEXT("Drone"), TEXT("RootA"), { FilesSink, Topics.Name });
    const FRig Second = MakeRig(Fx.World, TEXT("Drone_C_1"), TEXT("Drone"), TEXT("RootB"), { FilesSink, Topics.Name });

    AddExpectedErrorPlain(TEXT("REFUSED for this session"), EAutomationExpectedErrorFlags::Contains, 1);
    AddExpectedMessagePlain(TEXT("the session holds NO sensor"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    // Q-E (owner, 2026-10-19): two live hosts written under one name in one namespace — here the
    // name-addressed sink's world-wide one — are a clash of the render's data, though their sessions
    // ran one after the other: ONE Error. The claims below are unchanged.
    AddExpectedErrorPlain(TEXT("are both written under the name"), EAutomationExpectedErrorFlags::Contains, 1);
    First.Controller->StartCapturing();
    First.Controller->PauseCapturing();
    TestTrue(TEXT("precondition: the first is Paused"), First.Controller->IsPaused());

    Second.Controller->StartCapturing();
    TestTrue(TEXT("a Paused holder still holds: the second is refused"), Second.Controller->FindFolderRefusal(Second.Sensor) != nullptr);
    Second.Controller->StopCapturing();

    // Its session continues with what it held.
    First.Controller->StartCapturing();   // resumes
    First.Controller->CaptureNow();
    TestEqual(TEXT("the resumed holder captures"), First.Sensor->CaptureCount, 1);
    First.Controller->StopCapturing();

    Second.Controller->StartCapturing();
    TestTrue(TEXT("stopped, it holds nothing: the second records"), Second.Controller->FindFolderRefusal(Second.Sensor) == nullptr);
    Second.Controller->StopCapturing();
    return true;
}

// ----------------------------------------------------------------------------
// A World sensor and a Group sensor with different names on ONE host both record
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSExportNameOneHostTwoOwnersTest,
    "RealisticSensors.Controller.ExportName.WorldAndGroupSensorsOnOneHostBothRecord", TestFlags)

bool FRSExportNameOneHostTwoOwnersTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = Fx.World ? Fx.World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    if (!WS) { AddError(TEXT("USensorWorldSubsystem missing")); return false; }
    FScopedNameAddressedSink Topics(TEXT("rs_test_topics"));
    WS->Sinks = { FilesSink, Topics.Name };

    // One host, two owners: its Group sensor is its controller's, its World sensor the recorder's.
    const FRig Rig = MakeRig(Fx.World, TEXT("Drone_C_0"), TEXT("Drone"), TEXT("RootA"), { FilesSink, Topics.Name });
    UTestSensor* WorldSensor = AddSensor(Rig.Actor, TEXT("WorldCam"), ESensorControlMode::World);
    WS->RegisterSensor(TScriptInterface<ISensorInterface>(WorldSensor));

    FRefusalCapture Refusals;   // an unexpected Error fails the test by itself
    Rig.Controller->StartCapturing();
    if (!TestTrue(TEXT("the world session started"),
            WS->StartRecording(ERSRecordingMode::Manual, 0.033f, TEXT("ExportNameOneHost"), TEXT("RealisticSensorsTests"))))
    {
        return false;
    }
    Rig.Controller->CaptureNow();
    TestTrue(TEXT("the Group sensor records in its controller's session"),
        Rig.Controller->FindFolderRefusal(Rig.Sensor) == nullptr && Rig.Sensor->CaptureCount == 1);
    TestTrue(TEXT("the World sensor records in the world session"),
        WS->FindSessionFolderRefusal(WorldSensor) == nullptr && WorldSensor->IsInitialized());
    TestEqual(FString::Printf(TEXT("nothing is refused (got: %s)"), *FString::Join(Refusals.Lines, TEXT(" | "))), Refusals.Lines.Num(), 0);

    WS->StopRecording();
    Rig.Controller->StopCapturing();
    return true;
}

// ----------------------------------------------------------------------------
// No world subsystem: no driver sees another's destinations
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSExportNameNoSubsystemTest,
    "RealisticSensors.Controller.ExportName.NoWorldSubsystemNoClaims", TestFlags)

bool FRSExportNameNoSubsystemTest::RunTest(const FString& Parameters)
{
    FScopedNameAddressedSink Topics(TEXT("rs_test_topics"));
    FPlainDriverOwner OwnerA, OwnerB;
    OwnerA.Name = TEXT("OwnerA");
    OwnerB.Name = TEXT("OwnerB");
    const FString Root = TestRoot(TEXT("NoSubsystem"));
    FRefusalCapture Refusals;   // an unexpected Error fails the test by itself

    // The claims live in a world's USensorWorldSubsystem. Where a sensor reaches none, each driver
    // judges its own session only — two drivers on one folder and one address both record.
    auto BothRecord = [&](const TCHAR* Label, UTestSensor* A, UTestSensor* B)
    {
        for (UTestSensor* S : { A, B })
        {
            S->GetCommonSettings().ControlMode = ESensorControlMode::Manual;
            S->GetCommonSettings().bExportConfigMetadata = false;
            S->GetCommonSettings().Sinks = { Topics.Name };
        }
        FSensorCaptureDriver DriverA, DriverB;
        DriverA.AddSensor(OwnerA, TScriptInterface<ISensorInterface>(A));
        DriverB.AddSensor(OwnerB, TScriptInterface<ISensorInterface>(B));
        DriverA.BeginSession(OwnerA, Root, FString(), 0.0, {}, nullptr);
        DriverB.BeginSession(OwnerB, Root, FString(), 0.0, {}, nullptr);
        TestEqual(FString::Printf(TEXT("[%s] precondition: both would write one folder"), Label),
            A->GetExportBasePath(), B->GetExportBasePath());
        TestTrue(FString::Printf(TEXT("[%s] both sessions took their sensor in"), Label),
            DriverA.HoldsInRunningSession(A) && DriverB.HoldsInRunningSession(B)
            && DriverA.FindFolderRefusal(A) == nullptr && DriverB.FindFolderRefusal(B) == nullptr);
        DriverA.EndSession(OwnerA, {}, nullptr);
        DriverB.EndSession(OwnerB, {}, nullptr);
        A->ShutdownSensor();
        B->ShutdownSensor();
    };

    // (i) Sensors outside any world (no owning actor either).
    {
        UObject* OuterA = NewObject<USceneComponent>(GetTransientPackage());
        UObject* OuterB = NewObject<USceneComponent>(GetTransientPackage());
        UTestSensor* A = NewObject<UTestSensor>(OuterA, FName(TEXT("Cam")));
        UTestSensor* B = NewObject<UTestSensor>(OuterB, FName(TEXT("Cam")));
        TestTrue(TEXT("precondition: the sensors are in no world"), A->GetWorld() == nullptr && B->GetWorld() == nullptr);
        BothRecord(TEXT("no world"), A, B);
    }

    // (ii) A world that is not a game world has no USensorWorldSubsystem.
    UWorld* PreviewWorld = UWorld::CreateWorld(EWorldType::EditorPreview, /*bInformEngineOfWorld*/ false);
    if (TestNotNull(TEXT("precondition: an editor-preview world"), PreviewWorld)
        && TestNull(TEXT("precondition: it has no sensor world subsystem"), PreviewWorld->GetSubsystem<USensorWorldSubsystem>()))
    {
        AActor* HostA = SpawnHost(PreviewWorld, TEXT("Drone_C_0"), TEXT("Drone"));
        AActor* HostB = SpawnHost(PreviewWorld, TEXT("Drone_C_1"), TEXT("Drone"));
        UTestSensor* A = NewObject<UTestSensor>(HostA, FName(TEXT("Cam")));
        UTestSensor* B = NewObject<UTestSensor>(HostB, FName(TEXT("Cam")));
        TestTrue(TEXT("precondition: the sensors are in the preview world"), A->GetWorld() == PreviewWorld && B->GetWorld() == PreviewWorld);
        BothRecord(TEXT("not a game world"), A, B);
    }
    if (PreviewWorld)
    {
        PreviewWorld->DestroyWorld(false);
        RealisticSensorsTests::FreeDestroyedTestWorlds();
    }
    TestEqual(FString::Printf(TEXT("nothing is refused (got: %s)"), *FString::Join(Refusals.Lines, TEXT(" | "))), Refusals.Lines.Num(), 0);
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
