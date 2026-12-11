// TrackedActorsRemovedTests.cpp — every TrackedActors frame says who left (`removed`; the table and the rules at
// USensorWorldSubsystem::ExportActorMetadata).
//
// PURPOSE
// A TrackedActors frame lists only the records that changed, and a reader replays the frames, carrying each record
// forward. `removed` is what stops it carrying forward an actor or a part (a tracked component) that left: every frame
// has it, after `actors` and before `properties`, with two lists always there: `actors` (name, reason) and `components`
// (actor, instance_id, reason). A reader reads a frame's removals first, then its records.
//
//   TrackedActors.Removed.EveryFrameCarriesBothLists
//       every frame of a recording in which nobody leaves has the key, both lists empty, between `actors` and
//       `properties`.
//   TrackedActors.Removed.DestroyedActorIsListedOnce
//       an actor destroyed inside a recording is listed once, in the first frame after, "destroyed"; not again.
//   TrackedActors.Removed.DestroyedActorWithPartsListsOnlyTheActor
//       an actor destroyed with numbered parts: only the actor is listed.
//   TrackedActors.Removed.UntaggedActorListsItsPartsNotItself
//       an actor whose label tag is removed ("untagged"), or retagged to no class ("unlabeled"): its written parts are
//       listed, the actor is not (it is still tracked), and its later records carry no `components`.
//   TrackedActors.Removed.RenumberedPartIsListedAndWrittenAgain
//       a world rescan renumbers: each written part whose number changed is listed under the old number and written
//       under the new one in the same frame, though it did not move; a part whose number did not change is neither.
//   TrackedActors.Removed.HostTakingItsRegistrationBackIsListed
//       UnregisterTrackedComponents: the part is listed, "unregistered".
//   TrackedActors.Removed.NeverWrittenLeavesNoEntry
//       a part, or an actor, that leaves before any frame wrote it is not listed.
//   TrackedActors.Removed.PartBackIsWrittenInFull
//       a part that left and came back, unmoved, is written in its first frame back, as at its first appearance.
//   TrackedActors.Removed.SecondRecordingStartsClean
//       what left after a recording's last frame is listed nowhere, and the next recording remembers nothing of the
//       last: its parts are written in full in its first frame.
//   TrackedActors.Removed.ReplayEndsAtTheTrackedSet
//       one recording in which an actor is destroyed, a label removed, the world renumbered by a rescan, a number given
//       back to a host's id, a host registration taken back, the last instance reader leaving and a new one numbering
//       again, and an actor renamed; after every frame, a replay of the frames so far ("removals first, then records,
//       carry the rest forward") holds exactly the actor names and (actor, instance_id) parts the world recorder tracks,
//       and so does a replay keyed on the instance id alone, which never finds an id written while another part holds it.
//   TrackedActors.Removed.NumberingStoppedInsideARecordingIsListed
//       the last instance reader leaves inside a recording: the next frame lists the written numbered parts
//       ("unnumbered") and writes a host's part again under its id; an actor is untagged, a new reader numbers again and
//       the untagged one is retagged: no frame lists a number another part holds, and no id has two holders.
//   TrackedActors.Removed.RenamedActorLeavesUnderItsOldName
//       an actor's RS_Name edited: its old name is listed ("renamed") and it is written in full under the new one, its
//       part too; a later destroy lists the new name.
//   TrackedActors.Removed.DestroyedComponentIsListed
//       a part's component destroyed, its actor alive: the part is listed ("destroyed"), the actor is not.
//   TrackedActors.Removed.RemovalsAreSorted
//       two parts of one actor come out in instance_id order; actors by name ignoring case first, then with case.
//   TrackedActors.Removed.PartThatLosesItsOwnLabelIsListed
//       an actor labelled by component tags only: one part's tag removed ("untagged"), or set to class 0 ("unlabeled"),
//       while a sibling keeps its label: that part is listed, the sibling is not and keeps its number.
//   TrackedActors.Removed.RelabelReasonsAreReclassifiedOrUnnumbered
//       a retag to another class gives the part another number: "reclassified"; the same past the world's number
//       limit (reached by setting the next number): "unnumbered".
//   TrackedActors.Removed.ExportOffKeepsNothing
//       with TrackedActors off, parts leave in every way and no note of why is kept; no TrackedActors file is written.
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi -NoTextureStreaming \
//     -ExecCmds="Automation RunTests RealisticSensors.TrackedActors.Removed;Quit"

#include "Misc/AutomationTest.h"
#include "../TestWorldHelpers.h"
#include "CameraSensors/Segmentation/SemanticSegmentationSensor.h"
#include "Components/StaticMeshComponent.h"
#include "Control/SensorWorldSubsystem.h"
#include "Core/SensorExportUtils.h"
#include "Dom/JsonObject.h"
#include "Engine/StaticMeshActor.h"
#include "HAL/FileManager.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"

#if WITH_DEV_AUTOMATION_TESTS

/** What the world recorder tracks now: the actors by the name the test gave them (their RS_Name= tag, else the object
 *  name; the test's own knowledge, not the writer's) and their parts as "actor#instance_id", one string per part; how
 *  many notes of why a part left it keeps; and the numbered parts whose written id is not the number their mesh wears.
 *  It reads, except SetNextInstanceNumber, which one test uses to reach the world's number limit. */
struct FRsTrackedActorsTestAccess
{
    static FString TestNameOf(const AActor& Actor)
    {
        for (const FName& Tag : Actor.Tags)
        {
            const FString Text = Tag.ToString();
            if (Text.StartsWith(TEXT("RS_Name="), ESearchCase::CaseSensitive)) { return Text.RightChop(8); }
        }
        return Actor.GetName();
    }

    static void TrackedSet(const USensorWorldSubsystem& WS, TSet<FString>& OutActors, TArray<FString>& OutParts)
    {
        for (const FTrackedActor& Tracked : WS.TrackedActors)
        {
            const AActor* Actor = Tracked.Actor.Get();
            if (!Actor)
            {
                continue;
            }
            const FString Name = TestNameOf(*Actor);
            OutActors.Add(Name);
            if (const FTrackedComponentSet* Set = WS.TrackedComponents.Find(Actor))
            {
                for (const FTrackedComponent& Part : Set->Components)
                {
                    if (Part.Component.IsValid())
                    {
                        OutParts.Add(FString::Printf(TEXT("%s#%u"), *Name, Part.InstanceID));
                    }
                }
            }
        }
    }

    static int32 NotesKept(const USensorWorldSubsystem& WS)
    {
        return WS.PartLeaveReasons.Num();
    }

    /** Every tracked part of a tracked actor that the numbering registered and whose written id is not the number its
     *  mesh wears now, or whose mesh wears none ("actor#written:now"); empty when the invariant holds. */
    static TArray<FString> NumberedPartsOffTheirNumber(const USensorWorldSubsystem& WS)
    {
        TArray<FString> Out;
        for (const FTrackedActor& Tracked : WS.TrackedActors)
        {
            const AActor* Actor = Tracked.Actor.Get();
            const FTrackedComponentSet* Set = Actor ? WS.TrackedComponents.Find(Actor) : nullptr;
            if (!Set)
            {
                continue;
            }
            for (const FTrackedComponent& Part : Set->Components)
            {
                const UMeshComponent* Mesh = Cast<UMeshComponent>(Part.Component.Get());
                if (!Part.bForNumber || !Mesh)
                {
                    continue;
                }
                const FTrackedPartWritten* Written = Tracked.WrittenParts.Find(FObjectKey(Mesh));
                const uint32 Now = WS.InstanceIDOfMesh(Mesh);
                if (!Written || Written->InstanceID != Now || Now == 0)
                {
                    Out.Add(FString::Printf(TEXT("%s#%lld:%u"), *TestNameOf(*Actor),
                        Written ? static_cast<int64>(Written->InstanceID) : -1LL, Now));
                }
            }
        }
        return Out;
    }

    static void SetNextInstanceNumber(USensorWorldSubsystem& WS, uint32 Next)
    {
        WS.NextInstanceID = Next;
    }
};

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    /** One test's world recordings under Saved/RealisticSensorsTests/TrackedRemoved/<Name>, deleted before and after. */
    struct FRemovedRig
    {
        RealisticSensorsTests::FControllerFixture& Fx;
        USensorWorldSubsystem* WS = nullptr;
        FString Root;
        FString Session;
        TArray<USemanticSegmentationSensor*> Readers;

        FRemovedRig(RealisticSensorsTests::FControllerFixture& InFx, const TCHAR* Name) : Fx(InFx)
        {
            WS = Fx.World ? Fx.World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
            Root = FPaths::Combine(FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir()),
                TEXT("RealisticSensorsTests"), TEXT("TrackedRemoved"), Name);
            IFileManager::Get().DeleteDirectory(*Root, /*RequireExists*/ false, /*Tree*/ true);
            Fx.Controller->bAutoStart = false;
        }

        ~FRemovedRig()
        {
            for (USemanticSegmentationSensor* S : Readers)
            {
                if (S->IsInitialized()) { static_cast<ISensorInterface*>(S)->ShutdownSensor(); }
            }
            if (WS && WS->IsRecording()) { WS->StopRecording(); }
            IFileManager::Get().DeleteDirectory(*Root, /*RequireExists*/ false, /*Tree*/ true);
        }

        /** A movable static mesh actor named Name and written as Name (RS_Name), tracked (RS_Track), labelled with
         *  Label ("RS_Seg=7"; none when empty); its object named ObjectName when one is given. */
        AStaticMeshActor* Spawn(const FString& Name, const TCHAR* Label = TEXT(""), const TCHAR* ObjectName = nullptr)
        {
            FActorSpawnParameters Params;
            Params.Name = FName(ObjectName ? ObjectName : *Name);
            AStaticMeshActor* A = Fx.World->SpawnActor<AStaticMeshActor>(AStaticMeshActor::StaticClass(), FTransform::Identity, Params);
            if (!A) { return nullptr; }
            A->GetStaticMeshComponent()->SetMobility(EComponentMobility::Movable);
            if (*Label) { A->Tags.Add(FName(Label)); }
            A->Tags.Add(FName(*FString::Printf(TEXT("RS_Name=%s"), *Name)));
            A->Tags.Add(FName(TEXT("RS_Track")));
            return A;
        }

        /** A Manual segmentation sensor with instances, started now: the world numbers its labelled meshes. Not a
         *  session sensor, so the world recorder's captures draw nothing for it. */
        USemanticSegmentationSensor* StartReader(const TCHAR* Name)
        {
            USemanticSegmentationSensor* S = NewObject<USemanticSegmentationSensor>(Fx.HostActor, FName(Name));
            S->GetCommonSettings().ControlMode = ESensorControlMode::Manual;
            S->GetCommonSettings().OutputPath = Root / Name;
            S->Config.bEnableInstanceOutput = true;
            S->ImageWidth = 32;
            S->ImageHeight = 32;
            Fx.HostActor->AddInstanceComponent(S);
            S->RegisterComponent();
            Readers.Add(S);
            static_cast<ISensorInterface*>(S)->InitializeSensor();
            return S;
        }

        bool Start(const FString& InSession)
        {
            Session = InSession;
            return WS->StartRecording(ERSRecordingMode::Manual, 0.033f, Session, Root);
        }

        /** One Manual capture of the world recorder's session: its frame number, -1 when it failed. */
        int64 Capture()
        {
            TArray<FSensorCaptureReport> Report;
            bool bFlushed = false;
            double FlushMs = 0.0;
            FString Error;
            int64 Frame = -1;
            return WS->CaptureManual(Frame, Report, bFlushed, FlushMs, Error) ? Frame : -1;
        }

        FString FramePath(int64 Frame) const
        {
            return Root / Session / TEXT("TrackedActors") / FString::Printf(TEXT("%06lld.json"), Frame);
        }

        /** The frame's text, its exports flushed first; empty when there is none. */
        FString FrameText(int64 Frame) const
        {
            FSensorExportUtils::FlushPendingExports(5.0f);
            FString Text;
            FFileHelper::LoadFileToString(Text, *FramePath(Frame));
            return Text;
        }

        TSharedPtr<FJsonObject> ReadFrame(int64 Frame) const
        {
            TSharedPtr<FJsonObject> Json;
            const FString Text = FrameText(Frame);
            if (Text.IsEmpty() || !FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Text), Json)) { return nullptr; }
            return Json;
        }

        /** The frame numbers of the session's TrackedActors files, in order. */
        TArray<int64> Frames() const
        {
            FSensorExportUtils::FlushPendingExports(5.0f);
            TArray<FString> Files;
            IFileManager::Get().FindFiles(Files, *(Root / Session / TEXT("TrackedActors") / TEXT("*.json")), true, false);
            TArray<int64> Out;
            for (const FString& File : Files) { Out.Add(FCString::Atoi64(*FPaths::GetBaseFilename(File))); }
            Out.Sort();
            return Out;
        }
    };

    /** A frame's `removed` as "name:reason" for actors and "actor#id:reason" for components, in file order; false when
     *  the key or either list is missing. */
    bool ReadRemoved(const TSharedPtr<FJsonObject>& Frame, TArray<FString>& OutActors, TArray<FString>& OutParts)
    {
        const TSharedPtr<FJsonObject>* Removed = nullptr;
        const TArray<TSharedPtr<FJsonValue>>* Actors = nullptr;
        const TArray<TSharedPtr<FJsonValue>>* Parts = nullptr;
        if (!Frame.IsValid() || !Frame->TryGetObjectField(TEXT("removed"), Removed) || !Removed
            || !(*Removed)->TryGetArrayField(TEXT("actors"), Actors) || !(*Removed)->TryGetArrayField(TEXT("components"), Parts))
        {
            return false;
        }
        for (const TSharedPtr<FJsonValue>& V : *Actors)
        {
            const TSharedPtr<FJsonObject> E = V->AsObject();
            OutActors.Add(FString::Printf(TEXT("%s:%s"), *E->GetStringField(TEXT("name")), *E->GetStringField(TEXT("reason"))));
        }
        for (const TSharedPtr<FJsonValue>& V : *Parts)
        {
            const TSharedPtr<FJsonObject> E = V->AsObject();
            OutParts.Add(FString::Printf(TEXT("%s#%lld:%s"), *E->GetStringField(TEXT("actor")),
                static_cast<int64>(E->GetNumberField(TEXT("instance_id"))), *E->GetStringField(TEXT("reason"))));
        }
        return true;
    }

    /** The frame's record of the actor Name; null when the frame does not write it. */
    TSharedPtr<FJsonObject> RecordOf(const TSharedPtr<FJsonObject>& Frame, const FString& Name)
    {
        const TArray<TSharedPtr<FJsonValue>>* Actors = nullptr;
        if (!Frame.IsValid() || !Frame->TryGetArrayField(TEXT("actors"), Actors)) { return nullptr; }
        for (const TSharedPtr<FJsonValue>& V : *Actors)
        {
            const TSharedPtr<FJsonObject> A = V->AsObject();
            if (A.IsValid() && A->GetStringField(TEXT("name")) == Name) { return A; }
        }
        return nullptr;
    }

    /** The instance ids of the parts the frame writes for the actor Name, in file order ("1, 2"); empty when it writes
     *  none. */
    FString PartIdsOf(const TSharedPtr<FJsonObject>& Frame, const FString& Name)
    {
        TArray<FString> Ids;
        const TSharedPtr<FJsonObject> Record = RecordOf(Frame, Name);
        const TArray<TSharedPtr<FJsonValue>>* Parts = nullptr;
        if (Record.IsValid() && Record->TryGetArrayField(TEXT("components"), Parts))
        {
            for (const TSharedPtr<FJsonValue>& P : *Parts)
            {
                Ids.Add(FString::Printf(TEXT("%lld"), static_cast<int64>(P->AsObject()->GetNumberField(TEXT("instance_id")))));
            }
        }
        return FString::Join(Ids, TEXT(", "));
    }

    /** A replay of TrackedActors frames: removals first, then records; everything else carried forward. */
    struct FReplay
    {
        TSet<FString> Actors;
        TSet<FString> Parts;   // "actor#instance_id"

        void Apply(const TSharedPtr<FJsonObject>& Frame)
        {
            const TSharedPtr<FJsonObject>* Removed = nullptr;
            if (Frame.IsValid() && Frame->TryGetObjectField(TEXT("removed"), Removed) && Removed)
            {
                const TArray<TSharedPtr<FJsonValue>>* List = nullptr;
                if ((*Removed)->TryGetArrayField(TEXT("actors"), List))
                {
                    for (const TSharedPtr<FJsonValue>& V : *List)
                    {
                        const FString Name = V->AsObject()->GetStringField(TEXT("name"));
                        Actors.Remove(Name);
                        const FString Prefix = Name + TEXT("#");
                        for (auto It = Parts.CreateIterator(); It; ++It)
                        {
                            if (It->StartsWith(Prefix, ESearchCase::CaseSensitive)) { It.RemoveCurrent(); }
                        }
                    }
                }
                if ((*Removed)->TryGetArrayField(TEXT("components"), List))
                {
                    for (const TSharedPtr<FJsonValue>& V : *List)
                    {
                        const TSharedPtr<FJsonObject> E = V->AsObject();
                        Parts.Remove(FString::Printf(TEXT("%s#%lld"), *E->GetStringField(TEXT("actor")),
                            static_cast<int64>(E->GetNumberField(TEXT("instance_id")))));
                    }
                }
            }
            const TArray<TSharedPtr<FJsonValue>>* Records = nullptr;
            if (Frame.IsValid() && Frame->TryGetArrayField(TEXT("actors"), Records))
            {
                for (const TSharedPtr<FJsonValue>& V : *Records)
                {
                    const TSharedPtr<FJsonObject> A = V->AsObject();
                    const FString Name = A->GetStringField(TEXT("name"));
                    Actors.Add(Name);
                    const TArray<TSharedPtr<FJsonValue>>* Components = nullptr;
                    if (A->TryGetArrayField(TEXT("components"), Components))
                    {
                        for (const TSharedPtr<FJsonValue>& C : *Components)
                        {
                            Parts.Add(FString::Printf(TEXT("%s#%lld"), *Name,
                                static_cast<int64>(C->AsObject()->GetNumberField(TEXT("instance_id")))));
                        }
                    }
                }
            }
        }
    };

    /** The replay a reader keyed on the instance id ALONE makes (as rsforge's reader does): a removal entry frees its
     *  id whatever actor it names; an actor's removal frees the ids it holds; a record takes the id for its actor.
     *  TwoHolders collects every record that found its id held by another actor, and every record that writes one id
     *  for two of its parts. */
    struct FIdReplay
    {
        TMap<int64, FString> Holder;
        TArray<FString> TwoHolders;

        void Apply(const TSharedPtr<FJsonObject>& Frame, int64 FrameNumber)
        {
            const TSharedPtr<FJsonObject>* Removed = nullptr;
            if (Frame.IsValid() && Frame->TryGetObjectField(TEXT("removed"), Removed) && Removed)
            {
                const TArray<TSharedPtr<FJsonValue>>* List = nullptr;
                if ((*Removed)->TryGetArrayField(TEXT("actors"), List))
                {
                    for (const TSharedPtr<FJsonValue>& V : *List)
                    {
                        const FString Name = V->AsObject()->GetStringField(TEXT("name"));
                        for (auto It = Holder.CreateIterator(); It; ++It)
                        {
                            if (It.Value().Equals(Name, ESearchCase::CaseSensitive)) { It.RemoveCurrent(); }
                        }
                    }
                }
                if ((*Removed)->TryGetArrayField(TEXT("components"), List))
                {
                    for (const TSharedPtr<FJsonValue>& V : *List)
                    {
                        Holder.Remove(static_cast<int64>(V->AsObject()->GetNumberField(TEXT("instance_id"))));
                    }
                }
            }
            const TArray<TSharedPtr<FJsonValue>>* Records = nullptr;
            if (Frame.IsValid() && Frame->TryGetArrayField(TEXT("actors"), Records))
            {
                for (const TSharedPtr<FJsonValue>& V : *Records)
                {
                    const TSharedPtr<FJsonObject> A = V->AsObject();
                    const FString Name = A->GetStringField(TEXT("name"));
                    const TArray<TSharedPtr<FJsonValue>>* Components = nullptr;
                    if (A->TryGetArrayField(TEXT("components"), Components))
                    {
                        TSet<int64> InRecord;
                        for (const TSharedPtr<FJsonValue>& C : *Components)
                        {
                            const int64 Id = static_cast<int64>(C->AsObject()->GetNumberField(TEXT("instance_id")));
                            bool bAgain = false;
                            InRecord.Add(Id, &bAgain);
                            if (bAgain)
                            {
                                TwoHolders.Add(FString::Printf(TEXT("frame %lld: %lld written for two parts of %s"), FrameNumber, Id, *Name));
                            }
                            if (const FString* Held = Holder.Find(Id); Held && !Held->Equals(Name, ESearchCase::CaseSensitive))
                            {
                                TwoHolders.Add(FString::Printf(TEXT("frame %lld: %lld held by %s, written for %s"), FrameNumber, Id, **Held, *Name));
                            }
                            Holder.Add(Id, Name);
                        }
                    }
                }
            }
        }

        TSet<FString> Parts() const
        {
            TSet<FString> Out;
            for (const TPair<int64, FString>& Pair : Holder) { Out.Add(FString::Printf(TEXT("%s#%lld"), *Pair.Value, Pair.Key)); }
            return Out;
        }
    };

    /** The instance ids held by more than one of the parts ("actor#id", one string per part). */
    TArray<FString> IdsWithTwoHolders(const TArray<FString>& Parts)
    {
        TMap<FString, int32> Count;
        for (const FString& Part : Parts)
        {
            FString Actor, Id;
            Part.Split(TEXT("#"), &Actor, &Id, ESearchCase::CaseSensitive, ESearchDir::FromEnd);
            ++Count.FindOrAdd(Id);
        }
        TArray<FString> Out;
        for (const TPair<FString, int32>& Pair : Count) { if (Pair.Value > 1) { Out.Add(Pair.Key); } }
        return Out;
    }

    FString Joined(const TSet<FString>& Set)
    {
        TArray<FString> Sorted = Set.Array();
        Sorted.Sort();
        return FString::Join(Sorted, TEXT(", "));
    }

    FString Joined(const TArray<FString>& List)
    {
        return FString::Join(List, TEXT(", "));
    }

    /** A list joined in sorted order, its repeats kept: compared with a set's Joined, a part counted twice shows. */
    FString SortedJoined(TArray<FString> List)
    {
        List.Sort();
        return FString::Join(List, TEXT(", "));
    }

    /** One component record as the writer wrote it, re-serialized: two equal texts are the same record. */
    FString PartText(const TSharedPtr<FJsonObject>& Frame, const FString& Name, int32 Index)
    {
        const TSharedPtr<FJsonObject> Record = RecordOf(Frame, Name);
        const TArray<TSharedPtr<FJsonValue>>* Parts = nullptr;
        if (!Record.IsValid() || !Record->TryGetArrayField(TEXT("components"), Parts) || !Parts->IsValidIndex(Index)) { return FString(); }
        FString Out;
        FJsonSerializer::Serialize((*Parts)[Index]->AsObject().ToSharedRef(), TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&Out));
        return Out;
    }
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSTrackedRemovedEveryFrameTest,
    "RealisticSensors.TrackedActors.Removed.EveryFrameCarriesBothLists", TestFlags)

bool FRSTrackedRemovedEveryFrameTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    FRemovedRig Rig(Fx, TEXT("EveryFrame"));
    AStaticMeshActor* A = Rig.Spawn(TEXT("EveryA"));
    if (!Rig.WS || !A) { AddError(TEXT("rig setup failed")); return false; }
    Rig.WS->RegisterTrackedComponent(A, A->GetStaticMeshComponent(), 900);

    if (!TestTrue(TEXT("precondition: recording started"), Rig.Start(TEXT("Every")))) { return false; }
    for (int32 i = 0; i < 3; ++i)
    {
        A->SetActorLocation(FVector(10.0 * i, 0.0, 0.0));
        TestTrue(TEXT("precondition: captured"), Rig.Capture() >= 0);
    }
    Rig.WS->StopRecording();

    const TArray<int64> Frames = Rig.Frames();
    TestEqual(TEXT("three frames"), Frames.Num(), 3);
    for (const int64 Frame : Frames)
    {
        TArray<FString> Actors, Parts;
        TestTrue(FString::Printf(TEXT("frame %lld has `removed` with `actors` and `components`"), Frame),
            ReadRemoved(Rig.ReadFrame(Frame), Actors, Parts));
        TestTrue(FString::Printf(TEXT("...both empty (%s | %s)"), *Joined(Actors), *Joined(Parts)), Actors.IsEmpty() && Parts.IsEmpty());
        const FString Text = Rig.FrameText(Frame);
        const int32 AtActors = Text.Find(TEXT("\"actors\""), ESearchCase::CaseSensitive);
        const int32 AtRemoved = Text.Find(TEXT("\"removed\""), ESearchCase::CaseSensitive);
        const int32 AtComponents = Text.Find(TEXT("\"components\""), ESearchCase::CaseSensitive, ESearchDir::FromStart, AtRemoved);
        const int32 AtProperties = Text.Find(TEXT("\"properties\""), ESearchCase::CaseSensitive);
        TestTrue(FString::Printf(TEXT("...after `actors`, before `properties`, its `actors` before its `components` (%d < %d < %d < %d)"),
                AtActors, AtRemoved, AtComponents, AtProperties),
            AtActors >= 0 && AtActors < AtRemoved && AtRemoved < AtComponents && AtComponents < AtProperties
                && Text.Find(TEXT("\"actors\""), ESearchCase::CaseSensitive, ESearchDir::FromStart, AtRemoved) < AtComponents);
    }
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSTrackedRemovedDestroyedTest,
    "RealisticSensors.TrackedActors.Removed.DestroyedActorIsListedOnce", TestFlags)

bool FRSTrackedRemovedDestroyedTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    FRemovedRig Rig(Fx, TEXT("Destroyed"));
    AStaticMeshActor* A = Rig.Spawn(TEXT("DestroyedA"));
    AStaticMeshActor* B = Rig.Spawn(TEXT("DestroyedB"));
    if (!Rig.WS || !A || !B) { AddError(TEXT("rig setup failed")); return false; }

    if (!TestTrue(TEXT("precondition: recording started"), Rig.Start(TEXT("Destroyed")))) { return false; }
    const int64 F0 = Rig.Capture();
    TestTrue(TEXT("precondition: frame 0 writes DestroyedA"), RecordOf(Rig.ReadFrame(F0), TEXT("DestroyedA")).IsValid());
    A->Destroy();
    const int64 F1 = Rig.Capture();
    B->SetActorLocation(FVector(50.0, 0.0, 0.0));
    const int64 F2 = Rig.Capture();
    Rig.WS->StopRecording();

    TArray<FString> Actors1, Parts1, Actors2, Parts2;
    TestTrue(TEXT("precondition: frames read"), ReadRemoved(Rig.ReadFrame(F1), Actors1, Parts1) && ReadRemoved(Rig.ReadFrame(F2), Actors2, Parts2));
    TestEqual(FString::Printf(TEXT("frame %lld lists the destroyed actor"), F1), Joined(Actors1), FString(TEXT("DestroyedA:destroyed")));
    TestTrue(TEXT("...and no part"), Parts1.IsEmpty());
    TestFalse(TEXT("...and writes no record of it"), RecordOf(Rig.ReadFrame(F1), TEXT("DestroyedA")).IsValid());
    TestTrue(FString::Printf(TEXT("frame %lld lists nobody: not again (%s)"), F2, *Joined(Actors2)), Actors2.IsEmpty() && Parts2.IsEmpty());
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSTrackedRemovedDestroyedWithPartsTest,
    "RealisticSensors.TrackedActors.Removed.DestroyedActorWithPartsListsOnlyTheActor", TestFlags)

bool FRSTrackedRemovedDestroyedWithPartsTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    FRemovedRig Rig(Fx, TEXT("DestroyedParts"));
    AStaticMeshActor* A = Rig.Spawn(TEXT("WithPartsA"), TEXT("RS_Seg=7"));
    AStaticMeshActor* B = Rig.Spawn(TEXT("WithPartsB"), TEXT("RS_Seg=8"));
    if (!Rig.WS || !A || !B) { AddError(TEXT("rig setup failed")); return false; }

    if (!TestTrue(TEXT("precondition: recording started"), Rig.Start(TEXT("DestroyedParts")))) { return false; }
    Rig.StartReader(TEXT("WithPartsSeg"));
    const int64 F0 = Rig.Capture();
    if (!TestEqual(TEXT("precondition: frame 0 writes WithPartsA's numbered part, 1"), PartIdsOf(Rig.ReadFrame(F0), TEXT("WithPartsA")),
        FString(TEXT("1")))) { return false; }
    A->Destroy();
    const int64 F1 = Rig.Capture();
    Rig.WS->StopRecording();

    TArray<FString> Actors, Parts;
    TestTrue(TEXT("precondition: frame read"), ReadRemoved(Rig.ReadFrame(F1), Actors, Parts));
    TestEqual(FString::Printf(TEXT("frame %lld lists the actor"), F1), Joined(Actors), FString(TEXT("WithPartsA:destroyed")));
    TestTrue(FString::Printf(TEXT("...and none of its parts (%s)"), *Joined(Parts)), Parts.IsEmpty());
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSTrackedRemovedUntaggedTest,
    "RealisticSensors.TrackedActors.Removed.UntaggedActorListsItsPartsNotItself", TestFlags)

bool FRSTrackedRemovedUntaggedTest::RunTest(const FString& Parameters)
{
    AddExpectedMessagePlain(TEXT("is not a valid integer or class name"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 0);
    RealisticSensorsTests::FControllerFixture Fx;
    FRemovedRig Rig(Fx, TEXT("Untagged"));
    AStaticMeshActor* A = Rig.Spawn(TEXT("UntagA"), TEXT("RS_Seg=7"));
    AStaticMeshActor* B = Rig.Spawn(TEXT("UntagB"), TEXT("RS_Seg=8"));
    if (!Rig.WS || !A || !B) { AddError(TEXT("rig setup failed")); return false; }

    if (!TestTrue(TEXT("precondition: recording started"), Rig.Start(TEXT("Untagged")))) { return false; }
    Rig.StartReader(TEXT("UntagSeg"));
    const int64 F0 = Rig.Capture();
    if (!TestTrue(TEXT("precondition: frame 0 writes UntagA's part 1 and UntagB's 2"),
        PartIdsOf(Rig.ReadFrame(F0), TEXT("UntagA")) == FString(TEXT("1")) && PartIdsOf(Rig.ReadFrame(F0), TEXT("UntagB")) == FString(TEXT("2"))))
    {
        return false;
    }

    // UntagA: the tag removed. UntagB: retagged to a value that resolves to no class (the key stays).
    A->Tags.Remove(FName(TEXT("RS_Seg=7")));
    B->Tags.Remove(FName(TEXT("RS_Seg=8")));
    B->Tags.Add(FName(TEXT("RS_Seg=NoSuchClassName")));
    Rig.WS->NotifyActorMutated(A);   // what set_actor_tags does
    Rig.WS->NotifyActorMutated(B);
    Rig.WS->DispatchPendingRescans();
    const int64 F1 = Rig.Capture();
    A->SetActorLocation(FVector(20.0, 0.0, 0.0));
    B->SetActorLocation(FVector(30.0, 0.0, 0.0));
    const int64 F2 = Rig.Capture();
    Rig.WS->StopRecording();

    TArray<FString> Actors1, Parts1, Actors2, Parts2;
    TestTrue(TEXT("precondition: frames read"), ReadRemoved(Rig.ReadFrame(F1), Actors1, Parts1) && ReadRemoved(Rig.ReadFrame(F2), Actors2, Parts2));
    TestEqual(FString::Printf(TEXT("frame %lld lists both written parts, each with its reason"), F1), Joined(Parts1),
        FString(TEXT("UntagA#1:untagged, UntagB#2:unlabeled")));
    TestTrue(FString::Printf(TEXT("...and neither actor: both are still tracked (%s)"), *Joined(Actors1)), Actors1.IsEmpty());
    const TSharedPtr<FJsonObject> Frame2 = Rig.ReadFrame(F2);
    TestTrue(FString::Printf(TEXT("frame %lld writes both moved actors"), F2), RecordOf(Frame2, TEXT("UntagA")).IsValid() && RecordOf(Frame2, TEXT("UntagB")).IsValid());
    TestFalse(TEXT("...UntagA's record carries no `components`"), RecordOf(Frame2, TEXT("UntagA")).IsValid() && RecordOf(Frame2, TEXT("UntagA"))->HasField(TEXT("components")));
    TestFalse(TEXT("...nor UntagB's"), RecordOf(Frame2, TEXT("UntagB")).IsValid() && RecordOf(Frame2, TEXT("UntagB"))->HasField(TEXT("components")));
    TestTrue(FString::Printf(TEXT("...and lists nobody (%s | %s)"), *Joined(Actors2), *Joined(Parts2)), Actors2.IsEmpty() && Parts2.IsEmpty());
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSTrackedRemovedRenumberedTest,
    "RealisticSensors.TrackedActors.Removed.RenumberedPartIsListedAndWrittenAgain", TestFlags)

bool FRSTrackedRemovedRenumberedTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    FRemovedRig Rig(Fx, TEXT("Renumbered"));
    AStaticMeshActor* A = Rig.Spawn(TEXT("RenA"), TEXT("RS_Seg=7"));
    AStaticMeshActor* C = Rig.Spawn(TEXT("RenC"), TEXT("RS_Seg=8"));
    if (!Rig.WS || !A || !C) { AddError(TEXT("rig setup failed")); return false; }

    if (!TestTrue(TEXT("precondition: recording started"), Rig.Start(TEXT("Renumbered")))) { return false; }
    Rig.StartReader(TEXT("RenSeg"));
    const int64 F0 = Rig.Capture();
    TestTrue(TEXT("precondition: frame 0 writes RenA 1 and RenC 2"),
        PartIdsOf(Rig.ReadFrame(F0), TEXT("RenA")) == FString(TEXT("1")) && PartIdsOf(Rig.ReadFrame(F0), TEXT("RenC")) == FString(TEXT("2")));
    // A spawn between them in name order takes the next number (3), until a rescan numbers the world again in name
    // order: RenA 1, RenB 2, RenC 3.
    Rig.Spawn(TEXT("RenB"), TEXT("RS_Seg=9"));
    const int64 F1 = Rig.Capture();
    if (!TestEqual(TEXT("precondition: frame 1 writes the spawn under 3"), PartIdsOf(Rig.ReadFrame(F1), TEXT("RenB")), FString(TEXT("3")))) { return false; }
    Rig.WS->RescanAllSensors();
    const int64 F2 = Rig.Capture();
    Rig.WS->StopRecording();

    const TSharedPtr<FJsonObject> Frame2 = Rig.ReadFrame(F2);
    TArray<FString> Actors, Parts;
    TestTrue(TEXT("precondition: frame read"), ReadRemoved(Frame2, Actors, Parts));
    TestEqual(FString::Printf(TEXT("frame %lld lists the two parts whose number changed, under the old numbers"), F2), Joined(Parts),
        FString(TEXT("RenB#3:renumbered, RenC#2:renumbered")));
    TestTrue(TEXT("...and no actor"), Actors.IsEmpty());
    TestEqual(TEXT("...and writes RenB's part again under its new number, though it did not move"), PartIdsOf(Frame2, TEXT("RenB")), FString(TEXT("2")));
    TestEqual(TEXT("...and RenC's"), PartIdsOf(Frame2, TEXT("RenC")), FString(TEXT("3")));
    TestTrue(TEXT("...and not RenA's, whose number (1) did not change"), PartIdsOf(Frame2, TEXT("RenA")).IsEmpty());
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSTrackedRemovedHostTakesBackTest,
    "RealisticSensors.TrackedActors.Removed.HostTakingItsRegistrationBackIsListed", TestFlags)

bool FRSTrackedRemovedHostTakesBackTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    FRemovedRig Rig(Fx, TEXT("HostBack"));
    AStaticMeshActor* A = Rig.Spawn(TEXT("HostA"));
    if (!Rig.WS || !A) { AddError(TEXT("rig setup failed")); return false; }
    Rig.WS->RegisterTrackedComponent(A, A->GetStaticMeshComponent(), 900);

    if (!TestTrue(TEXT("precondition: recording started"), Rig.Start(TEXT("HostBack")))) { return false; }
    const int64 F0 = Rig.Capture();
    TestEqual(TEXT("precondition: frame 0 writes the host's part, 900"), PartIdsOf(Rig.ReadFrame(F0), TEXT("HostA")), FString(TEXT("900")));
    Rig.WS->UnregisterTrackedComponents(A);
    const int64 F1 = Rig.Capture();
    const int64 F2 = Rig.Capture();
    Rig.WS->StopRecording();

    TArray<FString> Actors1, Parts1, Actors2, Parts2;
    TestTrue(TEXT("precondition: frames read"), ReadRemoved(Rig.ReadFrame(F1), Actors1, Parts1) && ReadRemoved(Rig.ReadFrame(F2), Actors2, Parts2));
    TestEqual(FString::Printf(TEXT("frame %lld lists the part"), F1), Joined(Parts1), FString(TEXT("HostA#900:unregistered")));
    TestTrue(TEXT("...and not the actor"), Actors1.IsEmpty());
    TestTrue(FString::Printf(TEXT("frame %lld lists nobody"), F2), Actors2.IsEmpty() && Parts2.IsEmpty());
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSTrackedRemovedNeverWrittenTest,
    "RealisticSensors.TrackedActors.Removed.NeverWrittenLeavesNoEntry", TestFlags)

bool FRSTrackedRemovedNeverWrittenTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    FRemovedRig Rig(Fx, TEXT("NeverWritten"));
    AStaticMeshActor* A = Rig.Spawn(TEXT("NeverA"));
    if (!Rig.WS || !A) { AddError(TEXT("rig setup failed")); return false; }

    if (!TestTrue(TEXT("precondition: recording started"), Rig.Start(TEXT("NeverWritten")))) { return false; }
    Rig.Capture();
    // A part registered and taken back between two frames; an actor tracked and destroyed between them.
    Rig.WS->RegisterTrackedComponent(A, A->GetStaticMeshComponent(), 901);
    Rig.WS->UnregisterTrackedComponents(A);
    AStaticMeshActor* Late = Rig.Spawn(TEXT("NeverLate"));
    Rig.WS->RegisterTrackedActor(Late);
    Late->Destroy();
    const int64 F1 = Rig.Capture();
    Rig.WS->StopRecording();

    TArray<FString> Actors, Parts;
    TestTrue(TEXT("precondition: frame read"), ReadRemoved(Rig.ReadFrame(F1), Actors, Parts));
    TestTrue(FString::Printf(TEXT("frame %lld lists nobody (%s | %s)"), F1, *Joined(Actors), *Joined(Parts)), Actors.IsEmpty() && Parts.IsEmpty());
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSTrackedRemovedPartBackTest,
    "RealisticSensors.TrackedActors.Removed.PartBackIsWrittenInFull", TestFlags)

bool FRSTrackedRemovedPartBackTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    FRemovedRig Rig(Fx, TEXT("PartBack"));
    AStaticMeshActor* A = Rig.Spawn(TEXT("BackA"));
    if (!Rig.WS || !A) { AddError(TEXT("rig setup failed")); return false; }
    Rig.WS->RegisterTrackedComponent(A, A->GetStaticMeshComponent(), 900);

    if (!TestTrue(TEXT("precondition: recording started"), Rig.Start(TEXT("PartBack")))) { return false; }
    const int64 F0 = Rig.Capture();
    Rig.WS->UnregisterTrackedComponents(A);
    const int64 F1 = Rig.Capture();
    Rig.WS->RegisterTrackedComponent(A, A->GetStaticMeshComponent(), 900);   // back, unmoved
    const int64 F2 = Rig.Capture();
    Rig.WS->StopRecording();

    const FString First = PartText(Rig.ReadFrame(F0), TEXT("BackA"), 0);
    TestTrue(TEXT("precondition: frame 0 writes the part with its pose"), First.Contains(TEXT("relative_transform")));
    TArray<FString> Actors, Parts;
    TestTrue(TEXT("precondition: frame read"), ReadRemoved(Rig.ReadFrame(F1), Actors, Parts));
    TestEqual(FString::Printf(TEXT("frame %lld lists it"), F1), Joined(Parts), FString(TEXT("BackA#900:unregistered")));
    TestEqual(FString::Printf(TEXT("frame %lld, its first frame back, writes it in full, as at its first appearance"), F2),
        PartText(Rig.ReadFrame(F2), TEXT("BackA"), 0), First);
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSTrackedRemovedSecondRecordingTest,
    "RealisticSensors.TrackedActors.Removed.SecondRecordingStartsClean", TestFlags)

bool FRSTrackedRemovedSecondRecordingTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    FRemovedRig Rig(Fx, TEXT("Second"));
    AStaticMeshActor* A = Rig.Spawn(TEXT("SecondA"));
    AStaticMeshActor* B = Rig.Spawn(TEXT("SecondB"));
    if (!Rig.WS || !A || !B) { AddError(TEXT("rig setup failed")); return false; }
    Rig.WS->RegisterTrackedComponent(A, A->GetStaticMeshComponent(), 900);

    if (!TestTrue(TEXT("precondition: recording 1 started"), Rig.Start(TEXT("Second1")))) { return false; }
    Rig.Capture();
    // Both leave after recording 1's last frame: written nowhere.
    B->Destroy();
    Rig.WS->UnregisterTrackedComponents(A);
    Rig.WS->StopRecording();
    Rig.WS->RegisterTrackedComponent(A, A->GetStaticMeshComponent(), 900);

    if (!TestTrue(TEXT("precondition: recording 2 started"), Rig.Start(TEXT("Second2")))) { return false; }
    const int64 F0 = Rig.Capture();
    const int64 F1 = Rig.Capture();
    Rig.WS->StopRecording();

    TArray<FString> Actors0, Parts0, Actors1, Parts1;
    TestTrue(TEXT("precondition: frames read"), ReadRemoved(Rig.ReadFrame(F0), Actors0, Parts0) && ReadRemoved(Rig.ReadFrame(F1), Actors1, Parts1));
    TestTrue(FString::Printf(TEXT("recording 2's frame %lld lists nobody: nothing pending (%s | %s)"), F0, *Joined(Actors0), *Joined(Parts0)),
        Actors0.IsEmpty() && Parts0.IsEmpty());
    TestTrue(FString::Printf(TEXT("...nor its frame %lld"), F1), Actors1.IsEmpty() && Parts1.IsEmpty());
    TestEqual(TEXT("...and its first frame writes SecondA's part in full, unmoved since recording 1: nothing remembered"),
        PartIdsOf(Rig.ReadFrame(F0), TEXT("SecondA")), FString(TEXT("900")));
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSTrackedRemovedReplayTest,
    "RealisticSensors.TrackedActors.Removed.ReplayEndsAtTheTrackedSet", TestFlags)

bool FRSTrackedRemovedReplayTest::RunTest(const FString& Parameters)
{
    // Every way the world recorder stops tracking an actor or a part, in one recording. After every capture, the replay
    // of the frames written so far must hold exactly what the recorder tracks: a path that forgets to say who left
    // leaves an extra name or part in the replay.
    RealisticSensorsTests::FControllerFixture Fx;
    FRemovedRig Rig(Fx, TEXT("Replay"));
    AStaticMeshActor* A = Rig.Spawn(TEXT("RpA"), TEXT("RS_Seg=7"));
    AStaticMeshActor* C = Rig.Spawn(TEXT("RpC"), TEXT("RS_Seg=8"));
    AStaticMeshActor* D = Rig.Spawn(TEXT("RpD"), TEXT("RS_Seg=9"));
    AStaticMeshActor* E = Rig.Spawn(TEXT("RpE"), TEXT("RS_Seg=10"));
    AStaticMeshActor* H = Rig.Spawn(TEXT("RpH"));
    AStaticMeshActor* K = Rig.Spawn(TEXT("RpK"));
    if (!Rig.WS || !A || !C || !D || !E || !H || !K) { AddError(TEXT("rig setup failed")); return false; }
    // Host registrations: RpH's (taken back later), RpK's (kept), and one on RpE's labelled mesh (its number shows while
    // the mesh carries one, the host's id after).
    Rig.WS->RegisterTrackedComponent(H, H->GetStaticMeshComponent(), 900);
    Rig.WS->RegisterTrackedComponent(K, K->GetStaticMeshComponent(), 901);
    Rig.WS->RegisterTrackedComponent(E, E->GetStaticMeshComponent(), 960);

    if (!TestTrue(TEXT("precondition: recording started"), Rig.Start(TEXT("Replay")))) { return false; }
    USemanticSegmentationSensor* First = Rig.StartReader(TEXT("RpFirst"));

    FReplay Replay;
    FIdReplay IdReplay;
    int32 Step = 0;
    const auto CaptureAndCompare = [this, &Rig, &Replay, &IdReplay, &Step](const TCHAR* What)
    {
        const int64 Frame = Rig.Capture();
        ++Step;
        if (!TestTrue(FString::Printf(TEXT("step %d (%s): captured"), Step, What), Frame >= 0)) { return; }
        const TSharedPtr<FJsonObject> Json = Rig.ReadFrame(Frame);
        Replay.Apply(Json);
        IdReplay.Apply(Json, Frame);
        TSet<FString> Actors;
        TArray<FString> Parts;
        FRsTrackedActorsTestAccess::TrackedSet(*Rig.WS, Actors, Parts);
        TestEqual(FString::Printf(TEXT("step %d (%s), frame %lld: the replay's actors are the tracked ones"), Step, What, Frame),
            Joined(Replay.Actors), Joined(Actors));
        TestEqual(FString::Printf(TEXT("step %d (%s), frame %lld: the replay's parts are the tracked ones"), Step, What, Frame),
            Joined(Replay.Parts), SortedJoined(Parts));
        TestEqual(FString::Printf(TEXT("step %d (%s), frame %lld: the replay keyed on the id alone ends at the tracked parts too"),
                Step, What, Frame),
            Joined(IdReplay.Parts()), SortedJoined(Parts));
        const TArray<FString> OffNumber = FRsTrackedActorsTestAccess::NumberedPartsOffTheirNumber(*Rig.WS);
        TestTrue(FString::Printf(TEXT("step %d (%s), frame %lld: every numbered part is written under the number its mesh wears (%s)"),
                Step, What, Frame, *Joined(OffNumber)),
            OffNumber.IsEmpty());
        TestTrue(FString::Printf(TEXT("step %d (%s), frame %lld: no id written for a part while another holds it (%s)"),
                Step, What, Frame, *Joined(IdReplay.TwoHolders)),
            IdReplay.TwoHolders.IsEmpty());
        TestTrue(FString::Printf(TEXT("step %d (%s), frame %lld: no id held by two tracked parts (%s)"), Step, What, Frame,
                *Joined(IdsWithTwoHolders(Parts))),
            IdsWithTwoHolders(Parts).IsEmpty());
    };

    CaptureAndCompare(TEXT("the first frame"));
    D->Destroy();
    CaptureAndCompare(TEXT("an actor with a numbered part destroyed"));
    E->Tags.Remove(FName(TEXT("RS_Seg=10")));
    Rig.WS->NotifyActorMutated(E);
    Rig.WS->DispatchPendingRescans();
    CaptureAndCompare(TEXT("a label removed: RpE's number goes back to the host's id"));
    Rig.Spawn(TEXT("RpB"), TEXT("RS_Seg=11"));
    CaptureAndCompare(TEXT("a spawn numbered after the others"));
    Rig.WS->RescanAllSensors();
    CaptureAndCompare(TEXT("a rescan renumbers in name order"));
    Rig.WS->UnregisterTrackedComponents(H);
    A->SetActorLocation(FVector(40.0, 0.0, 0.0));
    CaptureAndCompare(TEXT("a host takes its registration back"));
    // The last reader leaves: the numbering's registrations go at once.
    static_cast<ISensorInterface*>(First)->ShutdownSensor();
    CaptureAndCompare(TEXT("the last instance reader left"));
    // An actor spawns while nothing numbers, and a new reader numbers again in name order.
    Rig.Spawn(TEXT("RpAA"), TEXT("RS_Seg=12"));
    Rig.WS->DispatchPendingRescans();
    USemanticSegmentationSensor* Second = Rig.StartReader(TEXT("RpSecond"));
    CaptureAndCompare(TEXT("a numbering begins again"));
    // RpK renamed (its RS_Name tag edited, as a host would).
    K->Tags.Remove(FName(TEXT("RS_Name=RpK")));
    K->Tags.Add(FName(TEXT("RS_Name=RpKRenamed")));
    Rig.WS->NotifyActorMutated(K);
    CaptureAndCompare(TEXT("an actor renamed"));
    // The reader leaves and a new one numbers again with no frame between (a spawn while nothing numbers moves RpB and
    // RpC): the leave's notes and the new numbering's meet in one frame.
    static_cast<ISensorInterface*>(Second)->ShutdownSensor();
    Rig.Spawn(TEXT("RpAB"), TEXT("RS_Seg=13"));
    Rig.WS->DispatchPendingRescans();
    Rig.StartReader(TEXT("RpThird"));
    CaptureAndCompare(TEXT("a reader leaves and another numbers again before the frame"));
    CaptureAndCompare(TEXT("a frame where nobody leaves"));
    Rig.WS->StopRecording();

    // The numbers this recording should have seen (the guard that the steps did what they say).
    TArray<FString> Actors, Parts;
    TestTrue(TEXT("precondition: frame 1 read"), ReadRemoved(Rig.ReadFrame(1), Actors, Parts));
    TestEqual(TEXT("frame 1 lists RpD"), Joined(Actors), FString(TEXT("RpD:destroyed")));
    Actors.Reset();
    Parts.Reset();
    TestTrue(TEXT("precondition: frame 2 read"), ReadRemoved(Rig.ReadFrame(2), Actors, Parts));
    TestEqual(TEXT("frame 2 lists RpE's number, its label gone"), Joined(Parts), FString(TEXT("RpE#4:untagged")));
    TestEqual(TEXT("...and writes it again under the host's id"), PartIdsOf(Rig.ReadFrame(2), TEXT("RpE")), FString(TEXT("960")));
    Actors.Reset();
    Parts.Reset();
    TestTrue(TEXT("precondition: frame 6 read"), ReadRemoved(Rig.ReadFrame(6), Actors, Parts));
    TestEqual(TEXT("frame 6 lists every numbered part, the numbering stopped"), Joined(Parts),
        FString(TEXT("RpA#1:unnumbered, RpB#2:unnumbered, RpC#3:unnumbered")));
    Actors.Reset();
    Parts.Reset();
    TestTrue(TEXT("precondition: frame 7 read"), ReadRemoved(Rig.ReadFrame(7), Actors, Parts));
    TestTrue(FString::Printf(TEXT("frame 7, the numbering begun again, lists nobody: every numbered part is written anew (%s | %s)"),
            *Joined(Actors), *Joined(Parts)),
        Actors.IsEmpty() && Parts.IsEmpty());
    TestEqual(TEXT("...RpA under 1, RpAA 2, RpB 3, RpC 4"),
        FString::Printf(TEXT("%s|%s|%s|%s"), *PartIdsOf(Rig.ReadFrame(7), TEXT("RpA")), *PartIdsOf(Rig.ReadFrame(7), TEXT("RpAA")),
            *PartIdsOf(Rig.ReadFrame(7), TEXT("RpB")), *PartIdsOf(Rig.ReadFrame(7), TEXT("RpC"))),
        FString(TEXT("1|2|3|4")));
    Actors.Reset();
    Parts.Reset();
    TestTrue(TEXT("precondition: frame 8 read"), ReadRemoved(Rig.ReadFrame(8), Actors, Parts));
    TestEqual(TEXT("frame 8 lists RpK's old name"), Joined(Actors), FString(TEXT("RpK:renamed")));
    TestEqual(TEXT("...and writes it under its new name with its part"), PartIdsOf(Rig.ReadFrame(8), TEXT("RpKRenamed")), FString(TEXT("901")));
    Actors.Reset();
    Parts.Reset();
    TestTrue(TEXT("precondition: frame 9 read"), ReadRemoved(Rig.ReadFrame(9), Actors, Parts));
    TestEqual(TEXT("frame 9, a leave and a new numbering in one frame, lists only the parts whose number changed"), Joined(Parts),
        FString(TEXT("RpB#3:renumbered, RpC#4:renumbered")));
    TestEqual(TEXT("...written under their new numbers, RpAB's new part beside them"),
        FString::Printf(TEXT("%s|%s|%s"), *PartIdsOf(Rig.ReadFrame(9), TEXT("RpAB")), *PartIdsOf(Rig.ReadFrame(9), TEXT("RpB")),
            *PartIdsOf(Rig.ReadFrame(9), TEXT("RpC"))),
        FString(TEXT("3|4|5")));
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSTrackedRemovedNumberingStopsTest,
    "RealisticSensors.TrackedActors.Removed.NumberingStoppedInsideARecordingIsListed", TestFlags)

bool FRSTrackedRemovedNumberingStopsTest::RunTest(const FString& Parameters)
{
    // The last instance reader leaves inside a recording, an actor is untagged while nothing numbers, a new reader
    // numbers again (the other actor takes the untagged one's number), and the untagged one is retagged.
    RealisticSensorsTests::FControllerFixture Fx;
    FRemovedRig Rig(Fx, TEXT("NumberingStops"));
    AStaticMeshActor* A = Rig.Spawn(TEXT("StopA"), TEXT("RS_Seg=7"));
    AStaticMeshActor* B = Rig.Spawn(TEXT("StopB"), TEXT("RS_Seg=8"));
    if (!Rig.WS || !A || !B) { AddError(TEXT("rig setup failed")); return false; }
    Rig.WS->RegisterTrackedComponent(B, B->GetStaticMeshComponent(), 950);   // StopB's mesh is a host's part too

    if (!TestTrue(TEXT("precondition: recording started"), Rig.Start(TEXT("NumberingStops")))) { return false; }
    USemanticSegmentationSensor* First = Rig.StartReader(TEXT("StopFirst"));
    FIdReplay IdReplay;
    TArray<int64> Frames;
    const auto Capture = [this, &Rig, &IdReplay, &Frames]()
    {
        const int64 Frame = Rig.Capture();
        Frames.Add(Frame);
        IdReplay.Apply(Rig.ReadFrame(Frame), Frame);
        TSet<FString> Actors;
        TArray<FString> Parts;
        FRsTrackedActorsTestAccess::TrackedSet(*Rig.WS, Actors, Parts);
        TestEqual(FString::Printf(TEXT("frame %lld: the replay keyed on the id alone holds the tracked parts"), Frame),
            Joined(IdReplay.Parts()), SortedJoined(Parts));
        const TArray<FString> OffNumber = FRsTrackedActorsTestAccess::NumberedPartsOffTheirNumber(*Rig.WS);
        TestTrue(FString::Printf(TEXT("frame %lld: every numbered part is written under the number its mesh wears (%s)"), Frame,
                *Joined(OffNumber)),
            OffNumber.IsEmpty());
        TestTrue(FString::Printf(TEXT("frame %lld: no id held by two tracked parts (%s)"), Frame, *Joined(IdsWithTwoHolders(Parts))),
            IdsWithTwoHolders(Parts).IsEmpty());
        return Frame;
    };

    const int64 F0 = Capture();
    TestEqual(TEXT("precondition: frame 0 writes StopA under 1"), PartIdsOf(Rig.ReadFrame(F0), TEXT("StopA")), FString(TEXT("1")));
    TestEqual(TEXT("precondition: ...and StopB's host part under its number, 2"), PartIdsOf(Rig.ReadFrame(F0), TEXT("StopB")), FString(TEXT("2")));

    static_cast<ISensorInterface*>(First)->ShutdownSensor();   // the last reader leaves: the numbering stops
    const int64 F1 = Capture();
    TArray<FString> Actors1, Parts1;
    TestTrue(TEXT("precondition: frame read"), ReadRemoved(Rig.ReadFrame(F1), Actors1, Parts1));
    TestEqual(FString::Printf(TEXT("frame %lld lists both numbers, the numbering stopped"), F1), Joined(Parts1),
        FString(TEXT("StopA#1:unnumbered, StopB#2:unnumbered")));
    TestTrue(TEXT("...and no actor"), Actors1.IsEmpty());
    TestEqual(TEXT("...and writes StopB's host part again under the host's id"), PartIdsOf(Rig.ReadFrame(F1), TEXT("StopB")), FString(TEXT("950")));

    A->Tags.Remove(FName(TEXT("RS_Seg=7")));
    Rig.WS->NotifyActorMutated(A);   // nothing numbers: the edit is only seen by the next numbering
    Rig.StartReader(TEXT("StopSecond"));
    const int64 F2 = Capture();
    TArray<FString> Actors2, Parts2;
    TestTrue(TEXT("precondition: frame read"), ReadRemoved(Rig.ReadFrame(F2), Actors2, Parts2));
    TestEqual(FString::Printf(TEXT("frame %lld: StopB's host id gave way to its new number, 1"), F2), Joined(Parts2),
        FString(TEXT("StopB#950:renumbered")));
    TestEqual(TEXT("...written under 1"), PartIdsOf(Rig.ReadFrame(F2), TEXT("StopB")), FString(TEXT("1")));

    A->Tags.Add(FName(TEXT("RS_Seg=7")));
    Rig.WS->NotifyActorMutated(A);
    Rig.WS->DispatchPendingRescans();
    const int64 F3 = Capture();
    TArray<FString> Actors3, Parts3;
    TestTrue(TEXT("precondition: frame read"), ReadRemoved(Rig.ReadFrame(F3), Actors3, Parts3));
    TestTrue(FString::Printf(TEXT("frame %lld, StopA retagged, lists nothing: no number another part holds (%s)"), F3, *Joined(Parts3)),
        Parts3.IsEmpty() && Actors3.IsEmpty());
    TestEqual(TEXT("...and writes StopA under its next number, 2"), PartIdsOf(Rig.ReadFrame(F3), TEXT("StopA")), FString(TEXT("2")));
    Capture();
    Rig.WS->StopRecording();
    TestTrue(FString::Printf(TEXT("no id was written while another part held it (%s)"), *Joined(IdReplay.TwoHolders)),
        IdReplay.TwoHolders.IsEmpty());
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSTrackedRemovedRenamedTest,
    "RealisticSensors.TrackedActors.Removed.RenamedActorLeavesUnderItsOldName", TestFlags)

bool FRSTrackedRemovedRenamedTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    FRemovedRig Rig(Fx, TEXT("Renamed"));
    AStaticMeshActor* A = Rig.Spawn(TEXT("RenameOld"));
    if (!Rig.WS || !A) { AddError(TEXT("rig setup failed")); return false; }
    Rig.WS->RegisterTrackedComponent(A, A->GetStaticMeshComponent(), 900);

    if (!TestTrue(TEXT("precondition: recording started"), Rig.Start(TEXT("Renamed")))) { return false; }
    const int64 F0 = Rig.Capture();
    const FString FirstPart = PartText(Rig.ReadFrame(F0), TEXT("RenameOld"), 0);
    TestTrue(TEXT("precondition: frame 0 writes RenameOld with its part"), FirstPart.Contains(TEXT("relative_transform")));
    A->Tags.Remove(FName(TEXT("RS_Name=RenameOld")));
    A->Tags.Add(FName(TEXT("RS_Name=RenameNew")));
    Rig.WS->NotifyActorMutated(A);
    const int64 F1 = Rig.Capture();
    A->Destroy();
    const int64 F2 = Rig.Capture();
    Rig.WS->StopRecording();

    TArray<FString> Actors1, Parts1, Actors2, Parts2;
    TestTrue(TEXT("precondition: frames read"), ReadRemoved(Rig.ReadFrame(F1), Actors1, Parts1) && ReadRemoved(Rig.ReadFrame(F2), Actors2, Parts2));
    TestEqual(FString::Printf(TEXT("frame %lld lists the old name"), F1), Joined(Actors1), FString(TEXT("RenameOld:renamed")));
    TestTrue(TEXT("...and no part: they go with it"), Parts1.IsEmpty());
    TestTrue(TEXT("...and writes the actor under its new name"), RecordOf(Rig.ReadFrame(F1), TEXT("RenameNew")).IsValid());
    TestEqual(TEXT("...its part in full, as at its first appearance"), PartText(Rig.ReadFrame(F1), TEXT("RenameNew"), 0), FirstPart);
    TestEqual(FString::Printf(TEXT("frame %lld lists the destroyed actor under its new name"), F2), Joined(Actors2),
        FString(TEXT("RenameNew:destroyed")));
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSTrackedRemovedComponentDestroyedTest,
    "RealisticSensors.TrackedActors.Removed.DestroyedComponentIsListed", TestFlags)

bool FRSTrackedRemovedComponentDestroyedTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    FRemovedRig Rig(Fx, TEXT("ComponentDestroyed"));
    AStaticMeshActor* A = Rig.Spawn(TEXT("CompA"));
    if (!Rig.WS || !A) { AddError(TEXT("rig setup failed")); return false; }
    UStaticMeshComponent* Extra = NewObject<UStaticMeshComponent>(A, TEXT("CompExtra"));
    Extra->SetupAttachment(A->GetRootComponent());
    A->AddInstanceComponent(Extra);
    Extra->RegisterComponent();
    Rig.WS->RegisterTrackedComponent(A, A->GetStaticMeshComponent(), 904);
    Rig.WS->RegisterTrackedComponent(A, Extra, 905);

    if (!TestTrue(TEXT("precondition: recording started"), Rig.Start(TEXT("ComponentDestroyed")))) { return false; }
    const int64 F0 = Rig.Capture();
    TestTrue(TEXT("precondition: frame 0 writes both parts"), PartIdsOf(Rig.ReadFrame(F0), TEXT("CompA")).Contains(TEXT("905")));
    Extra->DestroyComponent();
    const int64 F1 = Rig.Capture();
    Rig.WS->StopRecording();

    TArray<FString> Actors, Parts;
    TestTrue(TEXT("precondition: frame read"), ReadRemoved(Rig.ReadFrame(F1), Actors, Parts));
    TestEqual(FString::Printf(TEXT("frame %lld lists the destroyed component's part"), F1), Joined(Parts), FString(TEXT("CompA#905:destroyed")));
    TestTrue(TEXT("...and not its actor, which is alive"), Actors.IsEmpty());
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSTrackedRemovedSortedTest,
    "RealisticSensors.TrackedActors.Removed.RemovalsAreSorted", TestFlags)

bool FRSTrackedRemovedSortedTest::RunTest(const FString& Parameters)
{
    // Two actors whose names differ only in case are one name to every folder and to the name ledger, which says so
    // once (an Error, by design); TrackedActors writes each as it is spelled, and the order must not depend on which
    // was found first.
    AddExpectedMessagePlain(TEXT("are both written under the name"), ELogVerbosity::Error, EAutomationExpectedMessageFlags::Contains, 1);
    RealisticSensorsTests::FControllerFixture Fx;
    FRemovedRig Rig(Fx, TEXT("Sorted"));
    AStaticMeshActor* P = Rig.Spawn(TEXT("SortParts"));
    // Names whose order differs ignoring case and with it ("alpha" < "Beta" ignoring case; "B" < "a" with case), and
    // two that differ only in case.
    AStaticMeshActor* Beta = Rig.Spawn(TEXT("Beta"));
    AStaticMeshActor* Alpha = Rig.Spawn(TEXT("alpha"));
    AStaticMeshActor* Lower = Rig.Spawn(TEXT("casex"), TEXT(""), TEXT("SortCaseLower"));
    AStaticMeshActor* Upper = Rig.Spawn(TEXT("CaseX"), TEXT(""), TEXT("SortCaseUpper"));
    if (!Rig.WS || !P || !Beta || !Alpha || !Lower || !Upper) { AddError(TEXT("rig setup failed")); return false; }
    UStaticMeshComponent* Extra = NewObject<UStaticMeshComponent>(P, TEXT("SortExtra"));
    Extra->SetupAttachment(P->GetRootComponent());
    P->AddInstanceComponent(Extra);
    Extra->RegisterComponent();
    Rig.WS->RegisterTrackedComponent(P, P->GetStaticMeshComponent(), 902);   // the higher id registered first
    Rig.WS->RegisterTrackedComponent(P, Extra, 901);

    if (!TestTrue(TEXT("precondition: recording started"), Rig.Start(TEXT("Sorted")))) { return false; }
    Rig.Capture();
    Rig.WS->UnregisterTrackedComponents(P);
    Lower->Destroy();
    Beta->Destroy();
    Upper->Destroy();
    Alpha->Destroy();
    const int64 F1 = Rig.Capture();
    Rig.WS->StopRecording();

    TArray<FString> Actors, Parts;
    TestTrue(TEXT("precondition: frame read"), ReadRemoved(Rig.ReadFrame(F1), Actors, Parts));
    TestEqual(TEXT("two parts of one actor in instance_id order"), Joined(Parts),
        FString(TEXT("SortParts#901:unregistered, SortParts#902:unregistered")));
    TestEqual(TEXT("actors by name ignoring case, then with case"), Joined(Actors),
        FString(TEXT("alpha:destroyed, Beta:destroyed, CaseX:destroyed, casex:destroyed")));
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSTrackedRemovedExportOffTest,
    "RealisticSensors.TrackedActors.Removed.ExportOffKeepsNothing", TestFlags)

bool FRSTrackedRemovedExportOffTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    FRemovedRig Rig(Fx, TEXT("ExportOff"));
    AStaticMeshActor* A = Rig.Spawn(TEXT("OffA"), TEXT("RS_Seg=7"));
    AStaticMeshActor* B = Rig.Spawn(TEXT("OffB"), TEXT("RS_Seg=8"));
    AStaticMeshActor* H = Rig.Spawn(TEXT("OffH"));
    if (!Rig.WS || !A || !B || !H) { AddError(TEXT("rig setup failed")); return false; }
    Rig.WS->RegisterTrackedComponent(H, H->GetStaticMeshComponent(), 900);
    USensorWorldSubsystem* WS = Rig.WS;
    WS->bExportActorMetadata = false;
    ON_SCOPE_EXIT { WS->bExportActorMetadata = true; };

    if (!TestTrue(TEXT("precondition: recording started"), Rig.Start(TEXT("ExportOff")))) { return false; }
    USemanticSegmentationSensor* Reader = Rig.StartReader(TEXT("OffSeg"));
    Rig.Capture();
    const auto NoNotes = [this, WS](const TCHAR* After)
    {
        TestEqual(FString::Printf(TEXT("after %s: no note of why a part left is kept"), After),
            FRsTrackedActorsTestAccess::NotesKept(*WS), 0);
    };
    A->Tags.Remove(FName(TEXT("RS_Seg=7")));
    WS->NotifyActorMutated(A);
    WS->DispatchPendingRescans();
    NoNotes(TEXT("an untag"));
    WS->RescanAllSensors();
    NoNotes(TEXT("a rescan"));
    WS->UnregisterTrackedComponents(H);
    NoNotes(TEXT("a host's take-back"));
    static_cast<ISensorInterface*>(Reader)->ShutdownSensor();
    NoNotes(TEXT("the numbering's stop"));
    Rig.Capture();
    NoNotes(TEXT("a capture"));
    WS->StopRecording();
    TestFalse(TEXT("no TrackedActors folder is written"),
        IFileManager::Get().DirectoryExists(*(Rig.Root / TEXT("ExportOff") / TEXT("TrackedActors"))));
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSTrackedRemovedOwnLabelTest,
    "RealisticSensors.TrackedActors.Removed.PartThatLosesItsOwnLabelIsListed", TestFlags)

bool FRSTrackedRemovedOwnLabelTest::RunTest(const FString& Parameters)
{
    // Two actors labelled by component tags only, two meshes each. One mesh of each loses its own label while its
    // sibling keeps one: OwnA's tag removed, OwnB's set to class 0.
    RealisticSensorsTests::FControllerFixture Fx;
    FRemovedRig Rig(Fx, TEXT("OwnLabel"));
    AStaticMeshActor* A = Rig.Spawn(TEXT("OwnA"));
    AStaticMeshActor* B = Rig.Spawn(TEXT("OwnB"));
    if (!Rig.WS || !A || !B) { AddError(TEXT("rig setup failed")); return false; }
    const auto AddPart = [](AStaticMeshActor* Owner, const TCHAR* Name, const TCHAR* Tag)
    {
        UStaticMeshComponent* Part = NewObject<UStaticMeshComponent>(Owner, Name);
        Part->SetupAttachment(Owner->GetRootComponent());
        Part->SetMobility(EComponentMobility::Movable);
        Part->ComponentTags.Add(FName(Tag));
        Owner->AddInstanceComponent(Part);
        Part->RegisterComponent();
        return Part;
    };
    A->GetStaticMeshComponent()->ComponentTags.Add(FName(TEXT("RS_Seg=7")));
    B->GetStaticMeshComponent()->ComponentTags.Add(FName(TEXT("RS_Seg=7")));
    UStaticMeshComponent* LoseA = AddPart(A, TEXT("OwnLoseA"), TEXT("RS_Seg=8"));
    UStaticMeshComponent* LoseB = AddPart(B, TEXT("OwnLoseB"), TEXT("RS_Seg=8"));

    if (!TestTrue(TEXT("precondition: recording started"), Rig.Start(TEXT("OwnLabel")))) { return false; }
    Rig.StartReader(TEXT("OwnSeg"));
    const uint32 KeepA = Rig.WS->InstanceIDOfMesh(A->GetStaticMeshComponent());
    const uint32 KeepB = Rig.WS->InstanceIDOfMesh(B->GetStaticMeshComponent());
    const uint32 LostA = Rig.WS->InstanceIDOfMesh(LoseA);
    const uint32 LostB = Rig.WS->InstanceIDOfMesh(LoseB);
    if (!TestTrue(TEXT("precondition: all four meshes numbered"), KeepA && KeepB && LostA && LostB)) { return false; }
    const int64 F0 = Rig.Capture();
    TestTrue(FString::Printf(TEXT("precondition: frame 0 writes both of OwnA's parts (%s)"), *PartIdsOf(Rig.ReadFrame(F0), TEXT("OwnA"))),
        PartIdsOf(Rig.ReadFrame(F0), TEXT("OwnA")).Contains(TEXT(",")));

    LoseA->ComponentTags.Remove(FName(TEXT("RS_Seg=8")));
    LoseB->ComponentTags.Remove(FName(TEXT("RS_Seg=8")));
    LoseB->ComponentTags.Add(FName(TEXT("RS_Seg=0")));
    Rig.WS->NotifyActorMutated(A);
    Rig.WS->NotifyActorMutated(B);
    Rig.WS->DispatchPendingRescans();
    const int64 F1 = Rig.Capture();
    const TArray<FString> OffNumber = FRsTrackedActorsTestAccess::NumberedPartsOffTheirNumber(*Rig.WS);
    Rig.WS->StopRecording();

    TArray<FString> Actors, Parts;
    TestTrue(TEXT("precondition: frame read"), ReadRemoved(Rig.ReadFrame(F1), Actors, Parts));
    TestEqual(FString::Printf(TEXT("frame %lld lists each part that lost its own label, and no sibling"), F1), Joined(Parts),
        FString::Printf(TEXT("OwnA#%u:untagged, OwnB#%u:unlabeled"), LostA, LostB));
    TestTrue(TEXT("...and no actor"), Actors.IsEmpty());
    TestTrue(TEXT("...the siblings keep their numbers"),
        Rig.WS->InstanceIDOfMesh(A->GetStaticMeshComponent()) == KeepA && Rig.WS->InstanceIDOfMesh(B->GetStaticMeshComponent()) == KeepB);
    TestTrue(TEXT("...and are not written again"),
        PartIdsOf(Rig.ReadFrame(F1), TEXT("OwnA")).IsEmpty() && PartIdsOf(Rig.ReadFrame(F1), TEXT("OwnB")).IsEmpty());
    TestTrue(FString::Printf(TEXT("every numbered part is written under the number its mesh wears (%s)"), *Joined(OffNumber)),
        OffNumber.IsEmpty());
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSTrackedRemovedRelabelReasonsTest,
    "RealisticSensors.TrackedActors.Removed.RelabelReasonsAreReclassifiedOrUnnumbered", TestFlags)

bool FRSTrackedRemovedRelabelReasonsTest::RunTest(const FString& Parameters)
{
    // The world's number limit is 65,279 meshes: the test moves the next number to it instead (its one write).
    AddExpectedMessagePlain(TEXT("have no instance number"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 0);
    RealisticSensorsTests::FControllerFixture Fx;
    FRemovedRig Rig(Fx, TEXT("RelabelReasons"));
    AStaticMeshActor* A = Rig.Spawn(TEXT("ClassA"), TEXT("RS_Seg=7"));
    AStaticMeshActor* B = Rig.Spawn(TEXT("ClassB"), TEXT("RS_Seg=7"));
    if (!Rig.WS || !A || !B) { AddError(TEXT("rig setup failed")); return false; }

    if (!TestTrue(TEXT("precondition: recording started"), Rig.Start(TEXT("RelabelReasons")))) { return false; }
    Rig.StartReader(TEXT("ClassSeg"));
    const uint32 IdA = Rig.WS->InstanceIDOfMesh(A->GetStaticMeshComponent());
    const uint32 IdB = Rig.WS->InstanceIDOfMesh(B->GetStaticMeshComponent());
    Rig.Capture();
    A->Tags.Remove(FName(TEXT("RS_Seg=7")));
    A->Tags.Add(FName(TEXT("RS_Seg=8")));   // another class: another key, another number
    Rig.WS->NotifyActorMutated(A);
    Rig.WS->DispatchPendingRescans();
    const uint32 NewA = Rig.WS->InstanceIDOfMesh(A->GetStaticMeshComponent());
    const int64 F1 = Rig.Capture();
    FRsTrackedActorsTestAccess::SetNextInstanceNumber(*Rig.WS, RS::Labels::MaxInstanceNumber + 1);
    B->Tags.Remove(FName(TEXT("RS_Seg=7")));
    B->Tags.Add(FName(TEXT("RS_Seg=8")));   // another class, and no number left for its key
    Rig.WS->NotifyActorMutated(B);
    Rig.WS->DispatchPendingRescans();
    const int64 F2 = Rig.Capture();
    Rig.WS->StopRecording();

    TArray<FString> Actors1, Parts1, Actors2, Parts2;
    TestTrue(TEXT("precondition: frames read"), ReadRemoved(Rig.ReadFrame(F1), Actors1, Parts1) && ReadRemoved(Rig.ReadFrame(F2), Actors2, Parts2));
    TestTrue(FString::Printf(TEXT("precondition: ClassA retagged takes another number (%u -> %u)"), IdA, NewA), NewA != 0 && NewA != IdA);
    TestEqual(FString::Printf(TEXT("frame %lld: a relabel gave the part another number"), F1), Joined(Parts1),
        FString::Printf(TEXT("ClassA#%u:reclassified"), IdA));
    TestEqual(TEXT("...written under it"), PartIdsOf(Rig.ReadFrame(F1), TEXT("ClassA")), FString::Printf(TEXT("%u"), NewA));
    TestEqual(TEXT("precondition: ClassB past the limit has no number"), static_cast<int64>(Rig.WS->InstanceIDOfMesh(B->GetStaticMeshComponent())), 0LL);
    TestEqual(FString::Printf(TEXT("frame %lld: past the limit the part has no number"), F2), Joined(Parts2),
        FString::Printf(TEXT("ClassB#%u:unnumbered"), IdB));
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
