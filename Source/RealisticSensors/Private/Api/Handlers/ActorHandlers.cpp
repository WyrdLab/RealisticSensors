// ActorHandlers.cpp
//
// The actor methods: find_actors, set_actor_tags, set_actor_transform, set_actor_target and
// get_movement_state. RsApiHandlers::RegisterAll (Api/SensorApiHandlers.cpp) registers them.

#include "Api/Handlers/RsApiHandlers.h"

#include "Api/SensorApiReasons.h"   // RsReason — every error.data.reason this file sends

#include "Thermal/ThermalLevelKeys.h"   // MakeActorKeyName / FindActorByKeyName — ADR-0024's one spelling
#include "Control/RSControllableActor.h"   // set_actor_target / get_movement_state dispatch
#include "Control/SensorWorldSubsystem.h"
#include "Utilities/RsActorNames.h"   // set_actor_tags: the silent read and the held-rename text
#include "Core/RsNameLedger.h"   // the rename lock (FRsNameLedger::FindHeldEntry)
#include "Core/SensorExportUtils.h"   // FSensorExportUtils::ParseRsTag — THE RS_ tag grammar
#include "Engine/World.h"
#include "EngineDefines.h"   // UE_LARGE_WORLD_MAX
#include "EngineUtils.h"
#include "GameFramework/Actor.h"

namespace RsApiHandlers
{
namespace
{
    // ---- shared filter struct used by find_actor and list_actors ----
    //
    // All filters AND-combine. Any unset filter is a pass-through. The
    // bHas* flags distinguish "filter not supplied" from "filter is empty
    // string" (latter would match nothing useful).
    struct FActorFilters
    {
        FString Name;             bool bHasName = false;
        FString NamePattern;      bool bHasNamePattern = false;
        FString ClassContains;    bool bHasClassContains = false;
        FString Tag;              bool bHasTag = false;
        FString RsName;           bool bHasRsName = false;
        FString Label;            bool bHasLabel = false;
        FString LabelContains;    bool bHasLabelContains = false;

        bool AnySupplied() const
        {
            return bHasName || bHasNamePattern || bHasClassContains || bHasTag
                || bHasRsName || bHasLabel || bHasLabelContains;
        }

        /** Parse the filters. False (OutError set) when a supplied filter cannot be honoured
         *  in this build — every user of FActorFilters refuses it the same way. */
        static bool FromParams(const TSharedPtr<FJsonObject>& Params, FActorFilters& F, FString& OutError)
        {
            F = FActorFilters();
            F.bHasName          = Params->TryGetStringField(TEXT("name"),                 F.Name);
            F.bHasNamePattern   = Params->TryGetStringField(TEXT("name_pattern"),         F.NamePattern);
            F.bHasClassContains = Params->TryGetStringField(TEXT("class_name_contains"),  F.ClassContains);
            F.bHasTag           = Params->TryGetStringField(TEXT("tag"),                  F.Tag);
            F.bHasRsName        = Params->TryGetStringField(TEXT("rs_name"),              F.RsName);
            F.bHasLabel         = Params->TryGetStringField(TEXT("label"),                F.Label);
            F.bHasLabelContains = Params->TryGetStringField(TEXT("label_contains"),       F.LabelContains);
#if !WITH_EDITOR
            // A cooked build has no actor labels. Matching GetName() in their place (the old
            // fallback) answered a label query with a different identity, silently; refuse
            // instead and point at the cook-stable name (ADR-0024).
            if (F.bHasLabel || F.bHasLabelContains)
            {
                OutError = TEXT("'label' / 'label_contains' match the editor-only actor label, which a non-editor build does not have — address the actor by 'rs_name' (its RS_Name tag, ADR-0024) or 'name' / 'name_pattern'");
                return false;
            }
#endif
            return true;
        }

        bool Matches(const AActor& Actor) const
        {
            if (bHasName && Actor.GetName() != Name) { return false; }
            if (bHasNamePattern && !Actor.GetName().MatchesWildcard(NamePattern, ESearchCase::IgnoreCase)) { return false; }
            if (bHasClassContains &&
                !Actor.GetClass()->GetName().Contains(ClassContains, ESearchCase::IgnoreCase))
            {
                return false;
            }
            if (bHasTag)
            {
                // Case-INsensitive tag match. UE FName equality is already
                // case-insensitive by default; the older T.ToString() == Tag
                // path was case-sensitive (a bug). Comparing via FName(*Tag)
                // restores case-insensitive semantics.
                const FName TagName(*Tag);
                bool bTagFound = false;
                for (const FName& T : Actor.Tags) { if (T == TagName) { bTagFound = true; break; } }
                if (!bTagFound) { return false; }
            }
            if (bHasRsName)
            {
                // Identity, not string equality: `tag` above is an exact FName compare
                // against a whole tag, which forces the caller to spell the separator and
                // so cannot see a `RS_Name=X` written with the other one. This filter asks
                // the actor for its RS_Name through the shared rule (ADR-0024) and compares
                // the VALUE, trimmed and case-insensitively.
                FString ActorRsName;
                if (!FSensorExportUtils::GetRsActorName(&Actor, ActorRsName)) { return false; }
                if (!ActorRsName.Equals(RsName.TrimStartAndEnd(), ESearchCase::IgnoreCase)) { return false; }
            }
#if WITH_EDITOR
            // Editor-only: the actor label is editor metadata and is not cooked. A non-editor
            // build refuses these two filters in FromParams (ADR-0024), so this branch never
            // has to guess at a substitute.
            if (bHasLabel || bHasLabelContains)
            {
                const FString ActorLabel = Actor.GetActorLabel();
                if (bHasLabel && ActorLabel != Label) { return false; }
                if (bHasLabelContains && !ActorLabel.Contains(LabelContains, ESearchCase::IgnoreCase)) { return false; }
            }
#endif
            return true;
        }
    };

    /** Fill ActorInfo JSON from an AActor. Common shape used by find_actor + list_actors.
     *  Includes the world transform (location cm + rotation pitch/yaw/roll deg) so callers can
     *  READ a placed actor's pose — e.g. drive a camera to editor-placed TargetPoint markers,
     *  the read-side complement to set_actor_transform. */
    TSharedPtr<FJsonObject> MakeActorInfo(const AActor& Actor)
    {
        TSharedPtr<FJsonObject> Info = MakeShared<FJsonObject>();
        Info->SetStringField(TEXT("actor_id"), Actor.GetName());
        Info->SetStringField(TEXT("name"), Actor.GetName());
        // The ADR-0024 name, spelled by the one C++ rule so a client never re-derives it from
        // `tags` (an unsafe RS_Name value is refused as identity there — a second spelling
        // would have to know that). What find_sensor's host_name, set_environment's and
        // get_environment's volume names and the rs.Stage.ClearAll keep-list match against.
        Info->SetStringField(TEXT("addressable_name"), RS::Thermal::MakeActorKeyName(&Actor).ToString());
        Info->SetStringField(TEXT("class_name"), Actor.GetClass()->GetName());

        // The actor's tags, verbatim and in order. A caller that is about to mutate
        // tags needs to know what it is replacing — set_actor_tags' "set" mode strips
        // by KEY, so a caller cannot reconstruct the prior list from its own input.
        TArray<TSharedPtr<FJsonValue>> TagArr;
        TagArr.Reserve(Actor.Tags.Num());
        for (const FName& T : Actor.Tags) { TagArr.Add(MakeShared<FJsonValueString>(T.ToString())); }
        Info->SetArrayField(TEXT("tags"), TagArr);
#if WITH_EDITOR
        Info->SetStringField(TEXT("label"), Actor.GetActorLabel());
#endif
        const FVector  Loc = Actor.GetActorLocation();
        const FRotator Rot = Actor.GetActorRotation();
        TArray<TSharedPtr<FJsonValue>> LocArr;
        LocArr.Add(MakeShared<FJsonValueNumber>(Loc.X));
        LocArr.Add(MakeShared<FJsonValueNumber>(Loc.Y));
        LocArr.Add(MakeShared<FJsonValueNumber>(Loc.Z));
        Info->SetArrayField(TEXT("location"), LocArr);
        TArray<TSharedPtr<FJsonValue>> RotArr;   // pitch, yaw, roll
        RotArr.Add(MakeShared<FJsonValueNumber>(Rot.Pitch));
        RotArr.Add(MakeShared<FJsonValueNumber>(Rot.Yaw));
        RotArr.Add(MakeShared<FJsonValueNumber>(Rot.Roll));
        Info->SetArrayField(TEXT("rotation_pyr"), RotArr);
        return Info;
    }

    // ---- set_actor_target / get_movement_state ----
    //
    // Forward a commanded target pose to an actor that implements IRSControllableActor
    // (Control/RSControllableActor.h). RS dispatches; the actor owns the motion.
    // An actor that does not implement the interface is REFUSED with
    // RsErr_ActorNotControllable: the params were well formed, the actor cannot take a target —
    // set_actor_transform (teleport) is the floor for those.

    /** A required number field that must survive the cast to the float SetTarget takes: a JSON NUMBER
     *  (FJsonValueString::TryGetNumber would parse "5"; a bool reads as 1), finite as a float (1e39
     *  overflows), and > 0 (bStrictlyPositive) or >= 0 after the cast (1e-50 is 0 as a float). */
    bool TryReadFloatParam(const TSharedPtr<FJsonObject>& Obj, const FString& Key, bool bStrictlyPositive, float& Out)
    {
        const TSharedPtr<FJsonValue> V = Obj->TryGetField(Key);
        if (!V.IsValid() || V->Type != EJson::Number) { return false; }
        if (!ToFiniteFloat(V->AsNumber(), Out)) { return false; }
        return bStrictlyPositive ? Out > 0.0f : Out >= 0.0f;
    }

    /** The actor named by params.actor_id, as a controllable one; nullptr with OutError set. */
    IRSControllableActor* ResolveControllable(USensorApiSubsystem* Sub, const TSharedPtr<FJsonObject>& Params,
                                              AActor*& OutActor, FRsRpcError& OutError)
    {
        UWorld* World = WorldOf(Sub);
        if (!World) { OutError = Fail(RsErr_InternalError, TEXT("No world"), RsReason::NoWorld); return nullptr; }
        const FString ActorId = Params->GetStringField(TEXT("actor_id"));   // required by both callers' params schemas
        OutActor = FindActorByName(World, ActorId);
        if (!OutActor)
        {
            OutError = Fail(RsErr_ActorNotFound, FString::Printf(TEXT("Actor not found: %s"), *ActorId), RsReason::ActorNotFound, TEXT("actor_id"));
            return nullptr;
        }
        IRSControllableActor* Controllable = Cast<IRSControllableActor>(OutActor);
        if (!Controllable)
        {
            OutError = Fail(RsErr_ActorNotControllable, FString::Printf(
                TEXT("Actor %s (class %s) does not implement IRSControllableActor, so it cannot take a target; "
                     "set_actor_transform teleports any actor"), *ActorId, *OutActor->GetClass()->GetName()), RsReason::ActorNotControllable, TEXT("actor_id"));
            return nullptr;
        }
        return Controllable;
    }
}

    // ---- find_actors ----
    //
    // Single source of truth for actor querying. The Python client provides
    // both rs.find_actor(...) (first match, raises -32001 locally on empty)
    // and rs.find_actors(...) (returns list); both wrap this one RPC.
    USensorApiSubsystem::FRpcHandler MakeFindActors(USensorApiSubsystem* Sub)
    {
        return [Sub](const TSharedPtr<FJsonObject>& Params)
            -> FRsRpcReply
        {
            UWorld* World = WorldOf(Sub);
            if (!World) { return Fail(RsErr_InternalError, TEXT("No world"), RsReason::NoWorld); }

            FActorFilters Filters;
            FString FilterError;
            if (!FActorFilters::FromParams(Params, Filters, FilterError))
            {
                return Fail(RsErr_InvalidParams, TEXT("find_actors: ") + FilterError, RsReason::ParamInvalid);
            }

            TArray<TSharedPtr<FJsonValue>> Actors;
            for (TActorIterator<AActor> It(World); It; ++It)
            {
                if (Filters.Matches(**It))
                {
                    Actors.Add(MakeShared<FJsonValueObject>(MakeActorInfo(**It)));
                }
            }

            TSharedPtr<FJsonObject> Result = MakeShared<FJsonObject>();
            Result->SetArrayField(TEXT("actors"), Actors);
            return Result;
        };
    }

    // ---- set_actor_tags ----
    //
    // Mutates AActor::Tags on the named actor. Used to add RS_Thermal=,
    // RS_Seg=, or arbitrary tags from Python before calling attach_sensor —
    // the thermal/segmentation sensors scan tags via the M3.9 lifecycle and
    // reconcile per-actor state synchronously after this call returns.
    //
    // modes (case-insensitive):
    //   "set"     (default) — for each input tag, strip every existing tag sharing
    //                         its KEY (everything before the first '=' or ':' — the
    //                         whole tag when it carries neither), then add the input
    //                         tag. Keys match case-insensitively and ACROSS separators
    //                         (FSensorExportUtils::GetRsTagKey + IsRsTagKey), so
    //                         `RS_Thermal=50` over `RS_Thermal=45` leaves only
    //                         `RS_Thermal=50` and `RS_Name=Y` REPLACES an existing
    //                         `RS_Name:X` rather than leaving the actor carrying both.
    //                         An input of the BARE key (`["RS_Name"]`) has key
    //                         "RS_Name" and so strips the keyed tags too — that is how
    //                         you clear a key without knowing its current value.
    //                         Unrelated tags (RS_Seg=, host tags) are left alone.
    //                         NOTE: RS_Name is no longer immune here. The reattach
    //                         sweep is still safe, but only because it never sends an
    //                         RS_Name input — not because the mode protects it.
    //   "merge"             — AddUnique: add each tag if not already present
    //                         (exact-string match). Power-user opt-in for
    //                         genuinely additive workflows.
    //   "replace"           — overwrite Actor->Tags with exactly the inputs.
    //                         Nuclear option; wipes unrelated tags.
    //   "remove"            — remove each named tag if present.
    //
    // REFUSED (-32602, the tags as they were), in any mode: a change of the actor's export name
    // (its RS_Name, else its internal name) while a running World or Controller session has written
    // it — the name is locked until that session stops (S9 of the name registry; the same rule and
    // sentence as Set RS Name, FRsActorNames::DescribeHeldRename). A Manual sensor's host is not
    // locked. Respelling the tag of the held name is not a change.
    USensorApiSubsystem::FRpcHandler MakeSetActorTags(USensorApiSubsystem* Sub)
    {
        return [Sub](const TSharedPtr<FJsonObject>& Params)
            -> FRsRpcReply
        {
            UWorld* World = WorldOf(Sub);
            if (!World) { return Fail(RsErr_InternalError, TEXT("No world"), RsReason::NoWorld); }

            // actor_id and tags (an array of strings) are required by the params schema.
            const FString ActorId = Params->GetStringField(TEXT("actor_id"));
            const TArray<TSharedPtr<FJsonValue>>* TagsArr = nullptr;
            Params->TryGetArrayField(TEXT("tags"), TagsArr);

            // One of the schema's enum (any case): the params check refused any other mode before this
            // ran — an unknown one used to run as "set" (testbed 2.1d B2). Absent = "set", the default.
            FString Mode = TEXT("set");
            Params->TryGetStringField(TEXT("mode"), Mode);

            AActor* Actor = FindActorByName(World, ActorId);
            if (!Actor)
            {
                return Fail(RsErr_ActorNotFound,
                    FString::Printf(TEXT("Actor not found: %s"), *ActorId), RsReason::ActorNotFound, TEXT("actor_id"));
            }

            TArray<FName> Inputs;
            Inputs.Reserve(TagsArr->Num());
            for (const TSharedPtr<FJsonValue>& V : *TagsArr)
            {
                const FString S = V->AsString();
                if (!S.IsEmpty()) { Inputs.Add(FName(*S)); }
            }

            // An RS_Name value names the actor's folder and is used raw for selection and the
            // thermal level key: one that is not a safe folder name is refused here, before
            // anything changes, rather than written and then refused at every read
            // (FSensorExportUtils::GetRsActorName). Removing
            // one is always allowed. Test: RealisticSensors.Export.UnsafeRsNameRefused.
            if (!Mode.Equals(TEXT("remove"), ESearchCase::IgnoreCase))
            {
                for (const FName& T : Inputs)
                {
                    FString Value;
                    if (FSensorExportUtils::ParseRsTag(T, TEXT("RS_Name"), Value) && !Value.IsEmpty()
                        && !FSensorExportUtils::IsSafePathName(Value))
                    {
                        const FString Why = FString::Printf(
                            TEXT("RS_Name '%s' is not a safe folder name (it would export as '%s'): no spaces, "
                                 "path separators, : * ? \" < > |, control characters, trailing dots, or Windows "
                                 "device names (CON, PRN, AUX, NUL, COM1-9, LPT1-9); nothing was changed on %s"),
                            *Value, *FSensorExportUtils::SanitizePathName(Value), *Actor->GetName());
                        UE_LOG(LogRsApiHandlers, Error, TEXT("set_actor_tags: %s"), *Why);
                        return Fail(RsErr_InvalidParams, Why, RsReason::ParamInvalid, TEXT("tags"));
                    }
                }
            }

            // The tags as they were: a rename the lock refuses (below) puts them back.
            const TArray<FName> OldTags = Actor->Tags;

            if (Mode.Equals(TEXT("replace"), ESearchCase::IgnoreCase))
            {
                Actor->Tags = Inputs;
            }
            else if (Mode.Equals(TEXT("remove"), ESearchCase::IgnoreCase))
            {
                for (const FName& T : Inputs) { Actor->Tags.Remove(T); }
            }
            else if (Mode.Equals(TEXT("merge"), ESearchCase::IgnoreCase))
            {
                for (const FName& T : Inputs) { Actor->Tags.AddUnique(T); }
            }
            else // "set" — prefix-replace
            {
                // Build the set of input prefixes once.
                TArray<FString> InputKeys;
                InputKeys.Reserve(Inputs.Num());
                for (const FName& T : Inputs)
                {
                    const FString K = FSensorExportUtils::GetRsTagKey(T.ToString());
                    if (!K.IsEmpty()) { InputKeys.AddUnique(K); }
                }

                // Strip any existing tag whose key matches an input's — either
                // separator, key case-insensitive (the shared grammar), plus the
                // bare separator-less tag ("RS_Track") which is its own key.
                Actor->Tags.RemoveAll([&](const FName& Existing)
                {
                    const FString E = Existing.ToString().TrimStartAndEnd();
                    for (const FString& K : InputKeys)
                    {
                        if (FSensorExportUtils::IsRsTagKey(E, K) ||
                            E.Equals(K, ESearchCase::IgnoreCase))
                        {
                            return true;
                        }
                    }
                    return false;
                });

                // Then append the new tags. (No AddUnique needed — we just
                // wiped any conflicts; multiple inputs with the same key
                // would coexist, but that's a caller bug.)
                for (const FName& T : Inputs) { Actor->Tags.Add(T); }
            }

            // A name a RUNNING World or Controller session has written is locked (S9 of the name
            // registry), by this route as by Set RS Name: ONE rule, ONE sentence
            // (FRsActorNames::DescribeHeldRename). Judged on the tags as this call left them, in any
            // mode — removing RS_Name changes the name too — and compared with the HELD name, case
            // and all, read SILENTLY (a refusal must not spend the actor's bad-tag Error). Refused
            // before the plugin is told of an edit, with the tags put back.
            // NOTE: compared with the HELD name, not with the name before this call: a call that
            // leaves RS_Name alone on an actor whose tag was already edited directly away from the
            // held name is refused too, and the reply says which name is held — restoring it is allowed.
            // Test: RealisticSensors.Names.Lock.SetActorTagsRefusedWhileHeld.
            const FRsNameLedger* Ledger = FRsNameRegistry::LedgerOf(World);
            if (const FRsNameLedgerEntry* Held = Ledger ? Ledger->FindHeldEntry(Actor) : nullptr)
            {
                bool bHasRsName = false;
                if (!FRsActorNames::GetRsName(Actor, bHasRsName).Equals(Held->Name, ESearchCase::CaseSensitive))
                {
                    Actor->Tags = OldTags;
                    return Fail(RsErr_InvalidParams, FRsActorNames::DescribeHeldRename(Actor, *Held), RsReason::NameLocked, TEXT("tags"));
                }
            }

            TArray<TSharedPtr<FJsonValue>> FinalTags;
            FinalTags.Reserve(Actor->Tags.Num());
            for (const FName& T : Actor->Tags)
            {
                FinalTags.Add(MakeShared<FJsonValueString>(T.ToString()));
            }

            // Lifecycle dispatch: notify the world subsystem so subscribed
            // sensors can reconcile their per-actor state. Synchronous —
            // by the time set_actor_tags returns, sensor state is up to date.
            if (USensorWorldSubsystem* WS = World->GetSubsystem<USensorWorldSubsystem>())
            {
                WS->NotifyActorMutated(Actor);
            }

            TSharedPtr<FJsonObject> Result = MakeShared<FJsonObject>();
            Result->SetStringField(TEXT("actor_id"), Actor->GetName());
            Result->SetArrayField(TEXT("tags"), FinalTags);
            Result->SetStringField(TEXT("mode"), Mode.ToLower());
            return Result;
        };
    }

    // ---- set_actor_transform ----
    //
    // Teleport a named actor to a new world location and/or rotation. General
    // (not sensor-scoped): the immediate use is S09 slice-4's Cam_Mobile —
    // the S09_Observation sensor actor relocated step-and-shoot through a
    // waypoint list — but the same primitive unlocks moving sources/occluders
    // and the eventual drone-survey path.
    //
    // params:
    //   actor_id      (required) — AActor::GetName(), as everywhere else in this API.
    //   location      (optional [x,y,z], cm)        — omitted ⇒ keep current.
    //   rotation_pyr  (optional [pitch,yaw,roll] deg) — omitted ⇒ keep current.
    // At least one of location / rotation_pyr must be present.
    //
    // Uses ETeleportType::TeleportPhysics so a physics-enabled actor snaps
    // cleanly (no swept collision, no inherited velocity) — the step-and-shoot
    // sampling model wants an instantaneous pose, not a swept move.
    //
    // NOTE: a transform change is NOT a tag mutation, so this does not call
    // NotifyActorMutated. Relocating a thermal SOURCE actor (a future moving
    // truck/person) whose solver state caches world position may need a
    // follow-up rescan — add that opt-in when moving-sources land;
    // slice-4 moves only the camera, which reads its pose live at capture.
    USensorApiSubsystem::FRpcHandler MakeSetActorTransform(USensorApiSubsystem* Sub)
    {
        return [Sub](const TSharedPtr<FJsonObject>& Params)
            -> FRsRpcReply
        {
            UWorld* World = WorldOf(Sub);
            if (!World) { return Fail(RsErr_InternalError, TEXT("No world"), RsReason::NoWorld); }

            const FString ActorId = Params->GetStringField(TEXT("actor_id"));   // required by the params schema
            const bool bHasLoc = Params->HasField(TEXT("location"));
            const bool bHasRot = Params->HasField(TEXT("rotation_pyr"));
            if (!bHasLoc && !bHasRot)
            {
                return Fail(RsErr_InvalidParams,
                    TEXT("provide at least one of location / rotation_pyr"), RsReason::ParamMissing);
            }

            AActor* Actor = FindActorByName(World, ActorId);
            if (!Actor)
            {
                return Fail(RsErr_ActorNotFound,
                    FString::Printf(TEXT("Actor not found: %s"), *ActorId), RsReason::ActorNotFound, TEXT("actor_id"));
            }

            // Partial update: missing fields fall back to the current pose.
            const FVector  NewLoc = ReadVec3(Params, TEXT("location"), Actor->GetActorLocation());
            const FRotator NewRot = ReadRotPyrDeg(Params, TEXT("rotation_pyr"), Actor->GetActorRotation());

            const bool bMoved = Actor->SetActorLocationAndRotation(
                NewLoc, NewRot, /*bSweep=*/false, /*OutHit=*/nullptr,
                ETeleportType::TeleportPhysics);

            const FVector  ActualLoc = Actor->GetActorLocation();
            const FRotator ActualRot = Actor->GetActorRotation();

            TSharedPtr<FJsonObject> Result = MakeShared<FJsonObject>();
            Result->SetStringField(TEXT("actor_id"), Actor->GetName());
            Result->SetBoolField(TEXT("moved"), bMoved);
            {
                TArray<TSharedPtr<FJsonValue>> LocArr;
                LocArr.Add(MakeShared<FJsonValueNumber>(ActualLoc.X));
                LocArr.Add(MakeShared<FJsonValueNumber>(ActualLoc.Y));
                LocArr.Add(MakeShared<FJsonValueNumber>(ActualLoc.Z));
                Result->SetArrayField(TEXT("location"), LocArr);

                TArray<TSharedPtr<FJsonValue>> RotArr; // pitch, yaw, roll
                RotArr.Add(MakeShared<FJsonValueNumber>(ActualRot.Pitch));
                RotArr.Add(MakeShared<FJsonValueNumber>(ActualRot.Yaw));
                RotArr.Add(MakeShared<FJsonValueNumber>(ActualRot.Roll));
                Result->SetArrayField(TEXT("rotation_pyr"), RotArr);
            }
            return Result;
        };
    }

    // params: actor_id, location [x,y,z] cm (required), rotation_pyr [p,y,r] deg (optional — omitted
    // keeps the actor's current rotation), speed cm/s (> 0), tolerance cm (>= 0).
    USensorApiSubsystem::FRpcHandler MakeSetActorTarget(USensorApiSubsystem* Sub)
    {
        return [Sub](const TSharedPtr<FJsonObject>& Params)
            -> FRsRpcReply
        {
            // location is required, and it and rotation_pyr are three finite numbers when present: the
            // params schema says so and the check refused anything else before this ran. The schema has
            // no bound on a component, so the large-world bound is judged here.
            const FVector Loc = ReadVec3(Params, TEXT("location"), FVector::ZeroVector);
            if (Loc.GetAbsMax() > UE_LARGE_WORLD_MAX)
            {
                return Fail(RsErr_InvalidParams, FString::Printf(
                    TEXT("location outside the large-world bounds (|component| <= %g cm)"), UE_LARGE_WORLD_MAX), RsReason::ParamInvalid, TEXT("location"));
            }
            float Speed = 0.0f, Tolerance = 0.0f;
            // NOTE: not a duplicate of the schema's exclusiveMinimum 0 (which the params check applies
            // first): that judges the double, and SetTarget takes a float — 1e-50 is > 0 as a double and
            // 0 as a float, 1e39 overflows. TryReadFloatParam judges the value after the cast.
            if (!TryReadFloatParam(Params, TEXT("speed"), /*bStrictlyPositive*/ true, Speed))
            {
                return Fail(RsErr_InvalidParams, TEXT("speed required: a JSON number, cm/s, finite and > 0 as a float"), RsReason::ParamInvalid, TEXT("speed"));
            }
            if (!TryReadFloatParam(Params, TEXT("tolerance"), /*bStrictlyPositive*/ false, Tolerance))
            {
                return Fail(RsErr_InvalidParams, TEXT("tolerance required: a JSON number, cm, finite and >= 0 as a float"), RsReason::ParamInvalid, TEXT("tolerance"));
            }

            AActor* Actor = nullptr;
            FRsRpcError Error;
            IRSControllableActor* Controllable = ResolveControllable(Sub, Params, Actor, Error);
            if (!Controllable) { return Error; }

            const FRotator Rot = ReadRotPyrDeg(Params, TEXT("rotation_pyr"), Actor->GetActorRotation());
            const FTransform Pose(Rot, Loc);
            const int64 Seq = Controllable->SetTarget(Pose, Speed, Tolerance);
            if (Seq <= 0)
            {
                return Fail(RsErr_InternalError, FString::Printf(
                    TEXT("Actor %s refused the target (SetTarget returned %lld)"), *Actor->GetName(), Seq), RsReason::TargetRefused, TEXT("actor_id"));
            }

            TSharedPtr<FJsonObject> Result = MakeShared<FJsonObject>();
            Result->SetStringField(TEXT("actor_id"), Actor->GetName());
            Result->SetNumberField(TEXT("target_seq"), static_cast<double>(Seq));
            return Result;
        };
    }

    USensorApiSubsystem::FRpcHandler MakeGetMovementState(USensorApiSubsystem* Sub)
    {
        return [Sub](const TSharedPtr<FJsonObject>& Params)
            -> FRsRpcReply
        {
            AActor* Actor = nullptr;
            FRsRpcError Error;
            IRSControllableActor* Controllable = ResolveControllable(Sub, Params, Actor, Error);
            if (!Controllable) { return Error; }

            const FRSMovementState S = Controllable->GetMovementState();
            TSharedPtr<FJsonObject> Result = MakeShared<FJsonObject>();
            Result->SetStringField(TEXT("actor_id"), Actor->GetName());
            Result->SetBoolField(TEXT("has_target"), S.bHasTarget);
            Result->SetBoolField(TEXT("reached"), S.bReached);
            Result->SetNumberField(TEXT("target_seq"), static_cast<double>(S.TargetSeq));
            const FVector CurLoc = S.Current.GetLocation();
            const FRotator CurRot = S.Current.Rotator();
            Result->SetArrayField(TEXT("location"), Json3(CurLoc.X, CurLoc.Y, CurLoc.Z));
            Result->SetArrayField(TEXT("rotation_pyr"), Json3(CurRot.Pitch, CurRot.Yaw, CurRot.Roll));
            Result->SetArrayField(TEXT("velocity"), Json3(S.VelocityCmPerSec.X, S.VelocityCmPerSec.Y, S.VelocityCmPerSec.Z));
            if (S.bHasTarget)
            {
                const FVector TgtLoc = S.Target.GetLocation();
                const FRotator TgtRot = S.Target.Rotator();
                Result->SetArrayField(TEXT("target_location"), Json3(TgtLoc.X, TgtLoc.Y, TgtLoc.Z));
                Result->SetArrayField(TEXT("target_rotation_pyr"), Json3(TgtRot.Pitch, TgtRot.Yaw, TgtRot.Roll));
            }
            return Result;
        };
    }
}
