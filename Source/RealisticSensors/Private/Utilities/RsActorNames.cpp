// RsActorNames.cpp — the actor-name audit, the RS_Name stamp and the level mark (RS ADR-0024: the
// per-level utility), and their console commands: `rs.ActorNames.Check` in every build,
// `rs.ActorNames.Preview` / `.Tag` / `.Unmark` in editor builds. The label half is WITH_EDITOR:
// a label does not exist outside an editor build. The command line that runs the same rules on a
// level as it is on disk is RsActorNamesCommandlet.cpp.
#include "Utilities/RsActorNames.h"
#include "Core/RsJson.h"   // RS::Json::Serialize — every RS JSON writer goes through it
#include "ActorEditorUtils.h"
#include "Core/LogCategories.h"
#include "Core/RsNameLedger.h"
#include "Core/RsNameRegistry.h"
#include "Core/SensorExportUtils.h"
#include "Control/SensorWorldSubsystem.h"
#include "Control/ThermalWorldSubsystem.h"
#include "Thermal/ThermalLevelKeys.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Engine/Engine.h"
#include "Engine/Level.h"
#include "Engine/LevelStreaming.h"
#include "Engine/MapBuildDataRegistry.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "GameFramework/Actor.h"
#include "GameFramework/WorldSettings.h"
#include "HAL/IConsoleManager.h"
#include "LevelInstance/LevelInstanceSubsystem.h"
#include "Templates/Function.h"
#include "UObject/Package.h"
#if WITH_EDITOR
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "UObject/UObjectHash.h"
#include "WorldPartition/WorldPartition.h"
#include "WorldPartition/WorldPartitionActorDescInstance.h"
#include "WorldPartition/WorldPartitionHelpers.h"
#endif

#define LOCTEXT_NAMESPACE "RsActorNames"

const TCHAR* const FRsActorNames::LevelMarkKey = TEXT("RS_ActorNames");

namespace
{
    const TCHAR* const RsNameKey = TEXT("RS_Name");

    /** Does the tag carry the RS_Name key — well-formed, empty or malformed? What a stamp removes. */
    bool IsRsNameTag(const FName& Tag)
    {
        const FString S = Tag.ToString();
        return FSensorExportUtils::IsRsTagKey(S, RsNameKey) || FSensorExportUtils::IsMalformedRsTag(S, RsNameKey);
    }

    /** Is `RS_Name:<Value>`, spelled exactly so, the ONE tag of the key the actor carries? */
    bool CarriesExactlyThisName(const AActor* Actor, const FString& Value)
    {
        const FString Wanted = FString::Printf(TEXT("RS_Name:%s"), *Value);
        int32 Carried = 0;
        bool bExact = false;
        for (const FName& Tag : Actor->Tags)
        {
            if (IsRsNameTag(Tag))
            {
                ++Carried;
                bExact = Tag.ToString().Equals(Wanted, ESearchCase::CaseSensitive);
            }
        }
        return Carried == 1 && bExact;
    }

    /**
     * FRsNameRegistry::NameForLookup's value, from a read of the tags instead of the
     * resolver. NOTE: the resolver (GetRsActorName) logs an Error or a Warning once per actor for
     * a refused name and remembers that it did; an audit must do neither, so it decides from
     * ReadRsNameTags — the read the resolver itself decides by — and applies the same two lines.
     * Test: RealisticSensors.ActorNames.ExportNameIsTheExportRule.
     */
    FString ExportNameOf(const AActor* Actor, const FRsNameTags& Read)
    {
        return FSensorExportUtils::SanitizePathName(
            Read.Status == ERsNameTagStatus::Valid ? Read.Name : Actor->GetName());
    }

    /**
     * Is Candidate `Base_<N>` — Base, an underscore, and a decimal number from 2 with no leading
     * zero? Base is compared WITHOUT case, as names are. The form SetRsName's Make Unique gives.
     * Test: RealisticSensors.ActorNames.SetRsName.MakeUniqueKeepsItsNumber.
     */
    bool IsNumberedFormOf(const FString& Candidate, const FString& Base)
    {
        if (Candidate.Len() < Base.Len() + 2 || !Candidate.StartsWith(Base, ESearchCase::IgnoreCase)
            || Candidate[Base.Len()] != TEXT('_'))
        {
            return false;
        }
        const FString Digits = Candidate.RightChop(Base.Len() + 1);
        // No leading zero (`_02` is not a number this function gives), and not `_1` or `_0`.
        if (Digits[0] < TEXT('1') || Digits[0] > TEXT('9') || Digits == TEXT("1"))
        {
            return false;
        }
        for (const TCHAR C : Digits)
        {
            if (C < TEXT('0') || C > TEXT('9'))
            {
                return false;
            }
        }
        return true;
    }

    /** The problems an actor's own tags decide, from the FULL read of them (ERsNameTagRead::AllTags).
     *  Tests: RealisticSensors.ActorNames.FlagsAloneAndTogether. */
    void ReadTagProblems(const FRsNameTags& Read, bool& bOutUntagged, bool& bOutRefused, bool& bOutMulti)
    {
        bOutUntagged = Read.Status == ERsNameTagStatus::None;
        bOutRefused = Read.Status == ERsNameTagStatus::Unsafe || Read.Status == ERsNameTagStatus::Malformed;
        bOutMulti = Read.TagCount > 1;
    }

    /** THE stamp, unchecked: every tag that carries the RS_Name key goes — well-formed, empty or
     *  malformed, either separator — and `RS_Name:<Value>` is added. Rebuild, never append: a tag
     *  left beside the new one would still be read first (the first non-empty value decides). An
     *  actor whose tags already say exactly that is left untouched and nothing is dirtied.
     *  Returns whether the tags changed.
     *  Tests: RealisticSensors.ActorNames.StampRebuilds, .SetRsName.StampsAndRebuilds. */
    bool StampRsNameUnchecked(AActor* Actor, const FString& Value)
    {
        if (CarriesExactlyThisName(Actor, Value))
        {
            return false;
        }
#if WITH_EDITOR
        // Modify() BEFORE the write, or the tag is memory-only and the next save drops it. Not in
        // a game world: nothing there is saved.
        const UWorld* World = Actor->GetWorld();
        if (!World || !World->IsGameWorld())
        {
            Actor->Modify();
        }
#endif
        Actor->Tags.RemoveAll([](const FName& Tag) { return IsRsNameTag(Tag); });
        Actor->Tags.Add(FName(*FString::Printf(TEXT("RS_Name:%s"), *Value)));
        return true;
    }

    bool IsMarkTag(const FName& Tag)
    {
        const FString S = Tag.ToString();
        return FSensorExportUtils::IsRsTagKey(S, FRsActorNames::LevelMarkKey) || FSensorExportUtils::IsMalformedRsTag(S, FRsActorNames::LevelMarkKey);
    }

#if WITH_EDITOR
    /** The mark as it is written: the one spelling. */
    FString MarkTagText()
    {
        return FString::Printf(TEXT("%s=exported"), FRsActorNames::LevelMarkKey);
    }

    /** Does the WorldSettings carry exactly ONE tag of the mark's key, spelled exactly as written? */
    bool CarriesExactlyTheMark(const AWorldSettings* Settings)
    {
        const FString Wanted = MarkTagText();
        int32 Carried = 0;
        bool bExact = false;
        for (const FName& Tag : Settings->Tags)
        {
            if (IsMarkTag(Tag))
            {
                ++Carried;
                bExact = Tag.ToString().Equals(Wanted, ESearchCase::CaseSensitive);
            }
        }
        return Carried == 1 && bExact;
    }

    /** Write the level mark: ONE tag, `RS_ActorNames=exported`, on the persistent level's
     *  WorldSettings. Rebuild, never append. The caller has checked it is not there already.
     *  Returns the package it dirtied.
     *  Test: RealisticSensors.ActorNames.LevelMark. */
    UPackage* WriteLevelMark(AWorldSettings* Settings)
    {
        Settings->Modify();
        Settings->Tags.RemoveAll([](const FName& Tag) { return IsMarkTag(Tag); });
        Settings->Tags.Add(FName(*MarkTagText()));
        return Settings->GetPackage();
    }

    /** Why a level that lists a sublevel whose file is missing is not tagged or unmarked. */
    FString DroppedSublevelsRefusal(const TArray<FString>& Dropped)
    {
        return FString::Printf(
            TEXT("The level lists %d streaming sublevel(s) whose map file was not on disk when the level was opened "
                 "(%s): the editor dropped them from the level, and a save now would write the level without them. "
                 "Restore the file and open the level again — or, if the sublevel is meant to be gone, save the "
                 "level and open it again — then run it again."), Dropped.Num(), *FString::Join(Dropped, TEXT(", ")));
    }

    /** For each touched package that is a MAP whose level keeps its built data in a package of
     *  its own: that package. The editor's map save writes it with the map, changed or not, so
     *  whoever saves a touched map has to expect that file to change too.
     *  Ref: SaveWorld / InternalGetMapDataPackages (UnrealEd, FileHelpers.cpp:856-875, 1260-1269).
     *  Test: RealisticSensors.ActorNames.TagNamesTheBuiltDataPackage. */
    void FindBuiltDataOfMaps(const TArray<FString>& TouchedPackages, TArray<FRsActorNameBuiltData>& Out)
    {
        for (const FString& Name : TouchedPackages)
        {
            UPackage* Package = FindPackage(nullptr, *Name);
            const UWorld* MapWorld = Package ? UWorld::FindWorldInPackage(Package) : nullptr;
            const ULevel* Level = MapWorld ? MapWorld->PersistentLevel.Get() : nullptr;
            const UPackage* BuiltData = (Level && Level->MapBuildData) ? Level->MapBuildData->GetOutermost() : nullptr;
            if (BuiltData && BuiltData != Package)
            {
                Out.Add({ Name, BuiltData->GetName() });
            }
        }
    }

    /** ONE undo step around a Tag or an Unmark. Modify() outside a transaction only dirties: the
     *  change could be saved and not undone. Through UEngine's virtuals: the editor engine opens
     *  a real transaction, any other engine opens none.
     *  Test: RealisticSensors.ActorNames.TagIsOneUndo. */
    struct FScopedActorNameTransaction
    {
        explicit FScopedActorNameTransaction(const FText& Description)
        {
            // NOTE: Begin may open NOTHING — the editor cannot transact while it loads a package or
            // routes a PostLoad (UEditorEngine::CanTransact), and then answers INDEX_NONE — while
            // End closes whatever transaction is open whenever a buffer exists. So only what THIS
            // call began is ended: a Tag run during a load inside someone else's transaction
            // would otherwise close theirs.
            Index = GEngine ? GEngine->BeginTransaction(TEXT("RsActorNames"), Description, nullptr) : INDEX_NONE;
        }
        ~FScopedActorNameTransaction()
        {
            if (GEngine && Index != INDEX_NONE)
            {
                GEngine->EndTransaction();
            }
        }
        int32 Index = INDEX_NONE;
    };
#endif // WITH_EDITOR

    /** The key name of a thermal level Actor has that a rename to NewName would leave behind;
     *  false when it has none. Thermal levels are keyed by the actor's addressable name
     *  (RS::Thermal::MakeActorKeyName), and a level does not follow a rename: the thermal
     *  sensor's rescan registers a NEW level under the new key, cold-started
     *  (ApplyMaterialModeBindingToActor: RegisterLevelKey + RequestColdStart), and nothing
     *  removes the one under the old key — its temperature history and a pin stay there,
     *  addressed by a name no actor has.
     *  Test: RealisticSensors.ActorNames.SetRsName.ThermalLevelDoesNotFollowARename. */
    bool FindThermalLevelUnderAnotherKey(const AActor* Actor, const FString& NewName, FString& OutKeyName)
    {
        const UWorld* World = Actor->GetWorld();
        const UThermalWorldSubsystem* Thermal = World ? World->GetSubsystem<UThermalWorldSubsystem>() : nullptr;
        if (!Thermal)
        {
            return false;
        }
        const FName OldKey = RS::Thermal::MakeActorKeyName(Actor);
        // Keys are FNames, which compare without case: a change of case is the same key.
        if (OldKey == FName(*NewName, FNAME_Find))
        {
            return false;
        }
        TArray<TPair<FThermalLevelKey, FThermalLevel>> Levels;
        Thermal->GetAllLevels(Levels);
        for (const TPair<FThermalLevelKey, FThermalLevel>& Level : Levels)
        {
            // Its own override level, or its member level of a class / type (ADR-0027 2b).
            if ((Level.Key.Scope == EThermalLevelScope::ActorOverride && Level.Key.Name == OldKey) || Level.Key.Actor == OldKey)
            {
                OutKeyName = OldKey.ToString();
                return true;
            }
        }
        return false;
    }

    void AddProblems(const FRsActorNameRow& Row, TArray<FString>& Out)
    {
        if (Row.bUntagged) { Out.Add(TEXT("untagged")); }
        if (Row.bRefused)  { Out.Add(TEXT("refused")); }
        if (Row.bMulti)    { Out.Add(TEXT("multi")); }
        if (Row.bShared)   { Out.Add(TEXT("shared")); }
        if (Row.bStale)    { Out.Add(TEXT("stale")); }
    }

    const TCHAR* PlanText(ERsActorNamePlan Plan)
    {
        switch (Plan)
        {
        case ERsActorNamePlan::Stamp:   return TEXT("stamp");
        case ERsActorNamePlan::Blocked: return TEXT("blocked");
        default:                        return TEXT("none");
        }
    }

    const TCHAR* ScopeSourceText(ERsActorNameScopeSource Source)
    {
        switch (Source)
        {
        case ERsActorNameScopeSource::Argument:  return TEXT("argument");
        case ERsActorNameScopeSource::LevelMark: return TEXT("level_mark");
        default:                                 return TEXT("default");
        }
    }

    /** What the audit says of the sensors it cannot see (S6): its JSON's `judged_at_end`, and a
     *  console line. */
    const TCHAR* const JudgedAtEndText = TEXT("sensors that exist only during play are judged at the end of the render");

    TArray<TSharedPtr<FJsonValue>> ToJsonStrings(const TArray<FString>& Strings)
    {
        TArray<TSharedPtr<FJsonValue>> Out;
        Out.Reserve(Strings.Num());
        for (const FString& S : Strings) { Out.Add(MakeShared<FJsonValueString>(S)); }
        return Out;
    }

    /** The field list is the header's (Utilities/RsActorNames.h): change the two together.
     *  Test: RealisticSensors.ActorNames.Json. */
    TSharedRef<FJsonObject> AuditToJsonObject(const FRsActorNameAudit& Audit)
    {
        TSharedRef<FJsonObject> Root = MakeShared<FJsonObject>();
        Root->SetStringField(TEXT("verdict"), Audit.GetVerdict());
        Root->SetStringField(TEXT("error"), Audit.Error);
        // A refused audit audited no scope: it echoes what was asked, it does not claim one.
        Root->SetStringField(TEXT("scope"), Audit.Error.IsEmpty() ? Audit.Scope.ToString() : Audit.AskedScope);
        Root->SetStringField(TEXT("scope_source"), ScopeSourceText(Audit.ScopeSource));
        Root->SetStringField(TEXT("level_mark"), Audit.LevelMark);
        Root->SetBoolField(TEXT("restamp"), Audit.bRestamp);
        Root->SetBoolField(TEXT("stale_allowed"), Audit.bAllowStale);
        Root->SetBoolField(TEXT("labels"), Audit.bLabels);
        Root->SetBoolField(TEXT("planned"), Audit.bPlanned);
        Root->SetBoolField(TEXT("game_world"), Audit.bGameWorld);
        Root->SetNumberField(TEXT("actors_in_world"), Audit.ActorsInWorld);
        Root->SetNumberField(TEXT("actors_spawned"), Audit.ActorsSpawned);
        Root->SetNumberField(TEXT("actors_in_scope"), Audit.Rows.Num());
        Root->SetNumberField(TEXT("not_loaded"), Audit.NumNotLoaded());
        Root->SetNumberField(TEXT("not_loaded_sublevels"), Audit.NotLoadedSublevels);
        Root->SetNumberField(TEXT("not_loaded_actors"), Audit.NotLoadedActors);
        Root->SetArrayField(TEXT("dropped_sublevels"), ToJsonStrings(Audit.DroppedSublevels));
        TArray<TSharedPtr<FJsonValue>> LevelValues;
        for (const FRsActorNameLevel& Level : Audit.Levels)
        {
            TSharedRef<FJsonObject> L = MakeShared<FJsonObject>();
            L->SetStringField(TEXT("package"), Level.Package);
            L->SetStringField(TEXT("file"), Level.File);
            L->SetStringField(TEXT("built_data"), Level.BuiltData);
            LevelValues.Add(MakeShared<FJsonValueObject>(L));
        }
        Root->SetArrayField(TEXT("levels"), LevelValues);
        // The audit sees the level, not what play adds (S6). Test: RealisticSensors.Names.Audit.SaysPlayTimeSensorsAreJudgedAtTheEnd.
        Root->SetStringField(TEXT("judged_at_end"), JudgedAtEndText);

        TSharedRef<FJsonObject> Counts = MakeShared<FJsonObject>();
        Counts->SetNumberField(TEXT("untagged"), Audit.NumUntagged);
        Counts->SetNumberField(TEXT("refused"), Audit.NumRefused);
        Counts->SetNumberField(TEXT("multi"), Audit.NumMulti);
        Counts->SetNumberField(TEXT("shared"), Audit.NumShared);
        Counts->SetNumberField(TEXT("unnameable"), Audit.NumUnnameable);
        Counts->SetNumberField(TEXT("stale"), Audit.NumStale);
        Counts->SetNumberField(TEXT("play_world_only"), Audit.NumPlayWorldOnly);
        Counts->SetNumberField(TEXT("shared_with_unexported"), Audit.NumSharedWithUnexported);
        Root->SetObjectField(TEXT("counts"), Counts);

        TSharedRef<FJsonObject> Plans = MakeShared<FJsonObject>();
        Plans->SetNumberField(TEXT("stamp"), Audit.NumStamp);
        Plans->SetNumberField(TEXT("blocked"), Audit.NumBlocked);
        Plans->SetNumberField(TEXT("none"), Audit.Rows.Num() - Audit.NumStamp - Audit.NumBlocked);
        Root->SetObjectField(TEXT("plan_counts"), Plans);

        TArray<TSharedPtr<FJsonValue>> Rows;
        Rows.Reserve(Audit.Rows.Num());
        for (const FRsActorNameRow& Row : Audit.Rows)
        {
            TSharedRef<FJsonObject> R = MakeShared<FJsonObject>();
            R->SetStringField(TEXT("path"), Row.Path);
            R->SetStringField(TEXT("name"), Row.Name);
            R->SetStringField(TEXT("class"), Row.ClassName);
            R->SetStringField(TEXT("export_name"), Row.ExportName);
            R->SetArrayField(TEXT("rs_names"), ToJsonStrings(Row.RsNames));
            R->SetBoolField(TEXT("spawned"), Row.bSpawned);
            if (Audit.bLabels)
            {
                R->SetStringField(TEXT("label"), Row.Label);
                R->SetStringField(TEXT("wanted"), Row.Wanted);
            }
            TArray<FString> Problems;
            AddProblems(Row, Problems);
            R->SetArrayField(TEXT("problems"), ToJsonStrings(Problems));
            R->SetBoolField(TEXT("unnameable"), Row.bUnnameable);
            R->SetStringField(TEXT("unnameable_reason"), Row.UnnameableReason);
            R->SetBoolField(TEXT("play_world_only"), Row.IsPlayWorldOnly());
            R->SetBoolField(TEXT("play_time_only_route"), Row.bPlayTimeOnlyRoute);
            R->SetBoolField(TEXT("shared_with_unexported"), Row.bSharedWithUnexported);
            R->SetArrayField(TEXT("shared_with"), ToJsonStrings(Row.SharedWith));
            R->SetNumberField(TEXT("shared_with_count"), Row.SharedWithCount);
            R->SetStringField(TEXT("plan"), PlanText(Row.Plan));
            R->SetStringField(TEXT("stamp_value"), Row.StampValue);
            R->SetStringField(TEXT("blocked_reason"), Row.BlockedReason);
            Rows.Add(MakeShared<FJsonValueObject>(R));
        }
        Root->SetArrayField(TEXT("rows"), Rows);
        return Root;
    }

    /** [ { "map", "package" } ]: the field list is the header's. */
    TArray<TSharedPtr<FJsonValue>> BuiltDataToJson(const TArray<FRsActorNameBuiltData>& BuiltData)
    {
        TArray<TSharedPtr<FJsonValue>> Out;
        for (const FRsActorNameBuiltData& Entry : BuiltData)
        {
            TSharedRef<FJsonObject> B = MakeShared<FJsonObject>();
            B->SetStringField(TEXT("map"), Entry.Map);
            B->SetStringField(TEXT("package"), Entry.Package);
            Out.Add(MakeShared<FJsonValueObject>(B));
        }
        return Out;
    }

    FString JsonToString(const TSharedRef<FJsonObject>& Root)
    {
        return RS::Json::Serialize(Root, RS::Json::EStyle::Condensed);
    }
}

// ============================================================================
// Scope
// ============================================================================

FString FRsActorNameScope::ToString() const
{
    switch (Kind)
    {
    case ERsActorNameScopeKind::All:       return TEXT("all");
    case ERsActorNameScopeKind::Selection: return TEXT("selection");
    case ERsActorNameScopeKind::Class:     return FString::Printf(TEXT("class:%s"), *ClassName);
    default:                               return TEXT("exported");
    }
}

bool FRsActorNameScope::Parse(const FString& Text, FRsActorNameScope& OutScope)
{
    const FString Trimmed = Text.TrimStartAndEnd();
    FRsActorNameScope Scope;
    if (Trimmed.Equals(TEXT("exported"), ESearchCase::IgnoreCase))
    {
        Scope.Kind = ERsActorNameScopeKind::Exported;
    }
    else if (Trimmed.Equals(TEXT("all"), ESearchCase::IgnoreCase))
    {
        Scope.Kind = ERsActorNameScopeKind::All;
    }
    else if (Trimmed.Equals(TEXT("selection"), ESearchCase::IgnoreCase))
    {
        Scope.Kind = ERsActorNameScopeKind::Selection;
    }
    else if (Trimmed.StartsWith(TEXT("class:"), ESearchCase::IgnoreCase))
    {
        Scope.Kind = ERsActorNameScopeKind::Class;
        Scope.ClassName = Trimmed.Mid(6).TrimStartAndEnd();
        if (Scope.ClassName.IsEmpty())
        {
            return false;
        }
    }
    else
    {
        // Refused, never guessed: a typo'd scope that fell back to "exported" would audit — or
        // stamp — another set of actors than the one asked for.
        // Test: RealisticSensors.ActorNames.Scopes.
        return false;
    }
    OutScope = MoveTemp(Scope);
    return true;
}

// ============================================================================
// The result
// ============================================================================

bool FRsActorNameRow::HasProblem(bool bAllowStale) const
{
    // `unnameable` is not here: an actor no saved tag can name is a problem only through one of
    // these (a child actor validly named by its class defaults is clean) — and not through the
    // first three alone: then it is named in the play world or not at all (IsPlayWorldOnly).
    // Nor a row only a play-time sensor writes (bPlayTimeOnlyRoute): the end of the render judges it.
    // Tests: RealisticSensors.ActorNames.Unnameable, .PlayWorldOnly.*, RealisticSensors.Names.Audit.PlayTimeOnlyRouteIsListedNotAProblem.
    if (IsPlayWorldOnly() || bPlayTimeOnlyRoute)
    {
        return false;
    }
    return bUntagged || bRefused || bMulti || bShared || (bStale && !bAllowStale);
}



bool FRsActorNameAudit::IsClean() const
{
    if (!Error.IsEmpty())
    {
        return false;
    }
    // Part of the level is not in memory: its names were not compared, so "clean" would be a
    // claim about actors nobody read.
    // Test: RealisticSensors.ActorNames.NotLoadedIsNeverClean.
    if (NumNotLoaded() > 0)
    {
        return false;
    }
    for (const FRsActorNameRow& Row : Rows)
    {
        if (Row.HasProblem(bAllowStale))
        {
            return false;
        }
    }
    return true;
}

const TCHAR* FRsActorNameAudit::GetVerdict() const
{
    if (!Error.IsEmpty())
    {
        return TEXT("refused");
    }
    for (const FRsActorNameRow& Row : Rows)
    {
        if (Row.HasProblem(bAllowStale))
        {
            return TEXT("problems");
        }
    }
    return NumNotLoaded() > 0 ? TEXT("incomplete") : TEXT("clean");
}

FString FRsActorNameAudit::ToJson() const
{
    return JsonToString(AuditToJsonObject(*this));
}

TSharedRef<FJsonObject> FRsActorNameAudit::ToJsonObject() const
{
    return AuditToJsonObject(*this);
}

FString FRsActorNameTagResult::ToJson() const
{
    const TSharedRef<FJsonObject> Root = AuditToJsonObject(Audit);
    Root->SetStringField(TEXT("refused"), Refusal);
    Root->SetNumberField(TEXT("tagged"), NumTagged);
    Root->SetBoolField(TEXT("mark_written"), bMarkWritten);
    Root->SetArrayField(TEXT("packages_touched"), ToJsonStrings(PackagesTouched));
    Root->SetArrayField(TEXT("built_data"), BuiltDataToJson(BuiltData));
    return JsonToString(Root);
}

FString FRsActorNameUnmarkResult::ToJson() const
{
    // Test: RealisticSensors.ActorNames.Unmark.
    const TSharedRef<FJsonObject> Root = MakeShared<FJsonObject>();
    Root->SetStringField(TEXT("refused"), Refusal);
    Root->SetBoolField(TEXT("removed"), bRemoved);
    Root->SetArrayField(TEXT("packages_touched"), ToJsonStrings(PackagesTouched));
    Root->SetArrayField(TEXT("built_data"), BuiltDataToJson(BuiltData));
    return JsonToString(Root);
}

// ============================================================================
// The rules
// ============================================================================

void FRsActorNames::CollectWorldActors(const UWorld* World, TArray<AActor*>& OutActors)
{
    if (!World)
    {
        return;
    }
    if (World->IsGameWorld())
    {
        for (TActorIterator<AActor> It(World); It; ++It)
        {
            OutActors.Add(*It);
        }
        return;
    }

    // An EDITOR world: the actor iterator walks UWorld::GetLevels, and a sublevel hidden in the
    // Levels panel is not in that list (UWorld::RemoveFromWorld takes it out) though it stays
    // loaded as its streaming level's ULevelStreaming::GetLoadedLevel — and is saved, and holds
    // names. So: the persistent level, the world's levels, and every streaming level's loaded
    // level, visible or not.
    // NOTE: an UNLOADED sublevel and the unloaded actors of a partitioned level are not here —
    // nothing of them is in memory. They are counted (CountNotLoaded), the verdict then is not
    // "clean" and a Tag is refused; the whole level, as it is on disk, is the command line's to
    // CHECK (`-run=RsActorNames`, Utilities/RsActorNamesCommandlet.h).
    // DEBT: no automation test covers the hidden-sublevel half — it needs a sublevel saved to
    // disk, which a transient fixture does not have. The proper version is a test over a saved
    // persistent map with a streaming sublevel hidden in the Levels panel.
    TArray<const ULevel*> Levels;
    if (World->PersistentLevel)
    {
        Levels.Add(World->PersistentLevel);
    }
    for (const ULevel* Level : World->GetLevels())
    {
        if (Level) { Levels.AddUnique(Level); }
    }
    for (const ULevelStreaming* Streaming : World->GetStreamingLevels())
    {
        if (Streaming && Streaming->GetLoadedLevel()) { Levels.AddUnique(Streaming->GetLoadedLevel()); }
    }
    for (const ULevel* Level : Levels)
    {
        for (AActor* Actor : Level->Actors)
        {
            if (IsValid(Actor)) { OutActors.Add(Actor); }
        }
    }
}

#if WITH_EDITOR
namespace
{
    /** The dropped sublevels of each world, as found when the world was initialized. */
    TMap<TWeakObjectPtr<const UWorld>, TArray<FString>>& DroppedWhenInitialized()
    {
        static TMap<TWeakObjectPtr<const UWorld>, TArray<FString>> Map;
        return Map;
    }

    /** The streaming objects outered to World that are in no list of it and whose map file is
     *  not on disk: what UWorld::RepairStreamingLevels leaves behind. */
    void ScanDroppedSublevelObjects(const UWorld* World, TArray<FString>& OutPackages)
    {
        const TArray<ULevelStreaming*>& Listed = World->GetStreamingLevels();
        ForEachObjectWithOuter(World, [&Listed, &OutPackages](UObject* Object)
        {
            const ULevelStreaming* Streaming = Cast<ULevelStreaming>(Object);
            if (IsValid(Streaming) && !Listed.Contains(Streaming) && !Streaming->GetWorldAssetPackageName().IsEmpty()
                && !Streaming->IsValidStreamingLevel())
            {
                OutPackages.AddUnique(Streaming->GetWorldAssetPackageName());
            }
        }, EGetObjectsFlags::None);
    }

    /** The worlds of World's loaded streaming sublevels: each is a UWorld of its own that is
     *  never initialized, with its own list of streaming levels. */
    void CollectSublevelWorlds(const UWorld* World, TArray<const UWorld*>& OutWorlds)
    {
        for (const ULevelStreaming* Streaming : World->GetStreamingLevels())
        {
            const ULevel* Level = Streaming ? Streaming->GetLoadedLevel() : nullptr;
            const UWorld* Owner = Level ? Level->GetTypedOuter<UWorld>() : nullptr;
            if (Owner && Owner != World)
            {
                OutWorlds.AddUnique(Owner);
            }
        }
    }

    /** Scan Scanned and remember what is found for Owner, the editor world it is part of. */
    void RememberDroppedSublevels(const UWorld* Owner, const UWorld* Scanned)
    {
        TArray<FString> Found;
        ScanDroppedSublevelObjects(Scanned, Found);
        if (Found.Num() > 0)
        {
            TArray<FString>& Remembered = DroppedWhenInitialized().FindOrAdd(Owner);
            for (FString& Package : Found)
            {
                Remembered.AddUnique(MoveTemp(Package));
            }
        }
    }

    FDelegateHandle GWorldInitializedHandle;
    FDelegateHandle GLevelAddedHandle;
}
#endif

void FRsActorNames::StartupEditorHooks()
{
#if WITH_EDITOR
    GWorldInitializedHandle = FWorldDelegates::OnPostWorldInitialization.AddLambda(
        [](UWorld* World, const UWorld::InitializationValues)
        {
            FRsActorNames::NoteDroppedSublevels(World);
        });
    // A streaming sublevel is a world of its own that is never initialized, so the hook above
    // never sees it: it is looked at as its level joins the editor world.
    GLevelAddedHandle = FWorldDelegates::LevelAddedToWorld.AddLambda(
        [](ULevel* Level, UWorld* World)
        {
            const UWorld* Owner = Level ? Level->GetTypedOuter<UWorld>() : nullptr;
            if (World && !World->IsGameWorld() && Owner && Owner != World)
            {
                RememberDroppedSublevels(World, Owner);
            }
        });
#endif
}

void FRsActorNames::ShutdownEditorHooks()
{
#if WITH_EDITOR
    FWorldDelegates::OnPostWorldInitialization.Remove(GWorldInitializedHandle);
    GWorldInitializedHandle.Reset();
    FWorldDelegates::LevelAddedToWorld.Remove(GLevelAddedHandle);
    GLevelAddedHandle.Reset();
    DroppedWhenInitialized().Empty();
#endif
}

void FRsActorNames::NoteDroppedSublevels(const UWorld* World)
{
#if WITH_EDITOR
    if (!World || World->IsGameWorld())
    {
        return;
    }
    // NOTE: looked for NOW, as the world is initialized, and remembered. The dropped streaming
    // object is referenced by nothing, so the garbage collection that ends the editor's map load
    // takes it: an editor session that looked later would find no trace, and a save would write
    // the level without the sublevel, silently.
    // Test: RealisticSensors.ActorNames.NotLoadedIsNeverClean.
    TMap<TWeakObjectPtr<const UWorld>, TArray<FString>>& Remembered = DroppedWhenInitialized();
    for (auto It = Remembered.CreateIterator(); It; ++It)
    {
        if (!It.Key().IsValid())
        {
            It.RemoveCurrent();
        }
    }
    RememberDroppedSublevels(World, World);
    TArray<const UWorld*> SublevelWorlds;
    CollectSublevelWorlds(World, SublevelWorlds);
    for (const UWorld* SublevelWorld : SublevelWorlds)
    {
        RememberDroppedSublevels(World, SublevelWorld);
    }
#endif
}

void FRsActorNames::FindDroppedSublevels(const UWorld* World, TArray<FString>& OutPackages)
{
#if WITH_EDITOR
    if (!World || World->IsGameWorld())
    {
        return;
    }
    // A streaming sublevel whose map file is not on disk is REMOVED from the world's list when
    // the world loads; the editor says so once, in a notification that fades. The streaming
    // object itself stays in memory, outered to the world, until a garbage collection: a world
    // loaded and never initialized (the command line's) still has it, and an editor world is
    // looked at as it is initialized (NoteDroppedSublevels). Saving the level in that state
    // saves it without the sublevel.
    // Ref: UWorld::PostLoad -> RepairStreamingLevels (Engine, World.cpp:1724, 2177-2190);
    // the object is created outered to the world (UnrealEd, EditorLevelUtils.cpp:463).
    // Test: RealisticSensors.ActorNames.NotLoadedIsNeverClean.
    ScanDroppedSublevelObjects(World, OutPackages);
    // A sublevel's OWN dropped sublevel: its world is never initialized, so — as in a world the
    // command line loaded — the dropped object can still be there to find.
    // DEBT: no automation test covers this half: a transient fixture has no streaming level with
    // a loaded level of another world. The proper version is a test over a saved persistent map
    // whose sublevel lists a sublevel with a missing file.
    TArray<const UWorld*> SublevelWorlds;
    CollectSublevelWorlds(World, SublevelWorlds);
    for (const UWorld* SublevelWorld : SublevelWorlds)
    {
        ScanDroppedSublevelObjects(SublevelWorld, OutPackages);
    }
    if (const TArray<FString>* Remembered = DroppedWhenInitialized().Find(World))
    {
        for (const FString& Package : *Remembered)
        {
            // Forgotten only when the world LISTS the sublevel again. NOT when its file is back
            // on disk: a file restored by a sync does not put the entry back into the open
            // world, and a save would still write the level without it.
            // Test: RealisticSensors.ActorNames.NotLoadedIsNeverClean.
            const bool bListedAgain = World->GetStreamingLevels().ContainsByPredicate([&Package](const ULevelStreaming* Streaming)
            {
                return Streaming && Streaming->GetWorldAssetPackageName().Equals(Package, ESearchCase::IgnoreCase);
            });
            if (!bListedAgain)
            {
                OutPackages.AddUnique(Package);
            }
        }
    }
    OutPackages.Sort();
#endif
}

void FRsActorNames::CountNotLoaded(const UWorld* World, int32& OutSublevels, int32& OutActors)
{
    OutSublevels = 0;
    OutActors = 0;
#if WITH_EDITOR
    // An editor session only. A game world streams by design: what it has not loaded now is not
    // something a session can load to look at (USensorWorldSubsystem::AuditMarkedLevelActorNames).
    if (!World || World->IsGameWorld())
    {
        return;
    }
    // Test: RealisticSensors.ActorNames.NotLoadedIsNeverClean (the sublevel half).
    for (const ULevelStreaming* Streaming : World->GetStreamingLevels())
    {
        if (Streaming && !Streaming->GetLoadedLevel())
        {
            ++OutSublevels;
        }
    }
    // A partitioned level: the editor loads the actors of the regions the user loaded, and its
    // World Partition holds one descriptor per actor FILE on disk, loaded or not. Counted: a
    // descriptor that is not loaded and that the editor WOULD load for a user who loads
    // everything — an actor outside the loaded regions, or in a data layer that is not loaded
    // in the editor.
    // NOT counted: a descriptor that is not "editor relevant" — a built HLOD actor is runtime
    // only, and the editor loads one only to draw the region it stands for, so on a level with
    // built HLODs a count of every unloaded descriptor would never reach zero.
    // Ref: FWorldPartitionActorDesc::IsEditorRelevant (Engine, WorldPartitionActorDesc.cpp:1056-1061),
    // AWorldPartitionHLOD::IsRuntimeOnly (HLODActor.h:194).
    // DEBT: no automation test covers this half — a descriptor exists only for an actor file on
    // disk, which a transient fixture does not have. The proper version is a test over a saved
    // partitioned fixture with built HLODs and a region that is not loaded. Proven by hand on a
    // level made from the engine's Open World template (64 landscape tiles, 64 built HLOD
    // actors): with its regions not loaded the count was 64, the tiles.
    // NOTE: the HLOD exclusion itself was never SEEN to change a count. In every editor session
    // run on that level the 64 HLOD actors were in memory, with the regions loaded and without;
    // a session that holds one unloaded was not produced. The exclusion rests on the two engine
    // lines above.
    UWorldPartition* Partition = World->GetWorldPartition();
    if (Partition && Partition->IsInitialized())
    {
        FWorldPartitionHelpers::ForEachActorDescInstance(Partition, AActor::StaticClass(),
            [&OutActors](const FWorldPartitionActorDescInstance* Instance)
            {
                if (Instance && Instance->IsEditorRelevant() && !Instance->IsLoaded())
                {
                    ++OutActors;
                }
                return true;
            });
    }
#endif
}

bool FRsActorNames::ReadLevelMark(const UWorld* World, FString& OutValue)
{
    const AWorldSettings* Settings = World ? World->GetWorldSettings(/*bCheckStreamingPersistent*/ false, /*bChecked*/ false) : nullptr;
    if (!Settings)
    {
        return false;
    }
    // The first tag of the key decides, value unjudged: a mark this build cannot read is the
    // caller's to report (AuditWorld). Test: RealisticSensors.ActorNames.LevelMark.
    for (const FName& Tag : Settings->Tags)
    {
        FString Value;
        if (FSensorExportUtils::ParseRsTag(Tag, FRsActorNames::LevelMarkKey, Value))
        {
            OutValue = MoveTemp(Value);
            return true;
        }
    }
    return false;
}

bool FRsActorNames::ReadsBackAsWritten(const FString& Name)
{
    return Name.Equals(Name.TrimStartAndEnd(), ESearchCase::CaseSensitive);
}

namespace
{
    /** Which actors of the world an audit is about. Scope Exported is what a writer MIGHT write
     *  (FRsNameRegistry::MightAnyWrite, owner's decision 2026-10-19, Q-B): the actor-alone default
     *  routes and the audited level's sensors by their own settings. */
    bool IsInScope(const AActor* Actor, const FRsActorNameScope& Scope, TFunctionRef<bool()> MightAnyWrite)
    {
        // Test: RealisticSensors.ActorNames.Scopes.
        switch (Scope.Kind)
        {
        case ERsActorNameScopeKind::All:
#if WITH_EDITOR
            // What the Outliner lists: not the WorldSettings, the builder brush, the landscape
            // gizmo — actors nobody named and nobody sees. The Outliner's own rule, clause by
            // clause, but for its "the actor's level is visible": a hidden sublevel's actors are
            // saved and hold names (CollectWorldActors).
            // NOTE: AActor::IsListedInSceneOutliner alone is not that rule — the flag is true on
            // the WorldSettings and on the builder brush; the Outliner leaves those out by class.
            // Ref: FActorEditorUtils::IsActorDisplayable (Engine, ActorEditorUtils.cpp).
            return Actor->IsEditable() && Actor->IsListedInSceneOutliner() && !Actor->IsTemplate()
                && !FActorEditorUtils::IsABuilderBrush(Actor) && !Actor->IsA<AWorldSettings>();
#else
            return false;
#endif
        case ERsActorNameScopeKind::Selection:
            return Actor->IsSelected();
        case ERsActorNameScopeKind::Class:
            return Actor->GetClass()->GetName().Equals(Scope.ClassName, ESearchCase::CaseSensitive);
        default:
            return MightAnyWrite();
        }
    }
}

bool FRsActorNames::FindUnnameableReason(const AActor* Actor, FString& OutReason)
{
    // Tests: RealisticSensors.ActorNames.Unnameable — the child-actor branch and the transient
    // branch; RealisticSensors.Names.Report.ChildOfPlacedParentIsUnnamedWithItsReason (the report's placed entry).
    // DEBT: the level-instance and editor-preview branches have no test: each needs a saved level
    // asset or an editor viewport the automation fixtures do not have. The proper version is a
    // test over a saved level that holds a level instance, and one over a preview actor of an
    // open viewport.
    if (!Actor)
    {
        return false;
    }
    if (Actor->IsChildActor())
    {
        // WHERE and WHEN a name reaches the child. ESTABLISHED, for a level duplicated for
        // play-in-editor (what a Movie Render Queue render plays): the child's component spawns it
        // RF_TextExportTransient | RF_DuplicateTransient (ChildActorComponent.cpp:826), so the
        // duplicate made for play leaves it out, and the play world's component creates a child of
        // its own from the template as it registers (:109, from ChildActorTemplate :822-825); and a
        // PLACED parent's Construction Script does not run again there (World.cpp:5987,
        // bWasDuplicatedForPIE). So a tag set on the child in the editor world — by hand or by that
        // script — is not in the play world.
        // NOT established: a packaged (cooked) build. OBSERVED, in a saved level (a consuming
        // project read its saved .umap files, 2026-10-14; not read from the engine source): the
        // child actor is in the file, the parent's own RS_Name tag is in it, and the tag the placed
        // parent's Construction Script gave the child is NOT. No packaged build was run; the text
        // claims nothing about one. (An uncooked game world loaded from disk, `-game`, runs Construction Scripts
        // again, World.cpp:5987 and :3872 for a level added later; a parent created at runtime
        // runs its Construction Script in the play world. The advice does not lean on either.)
        // A consuming project followed the first advice, "name it with Set RS Name", into a placed
        // parent's Construction Script: the editor world's audit said clean, and the play world
        // exported the child under its internal name. The next advice, "its parent's BeginPlay
        // reaches the child", dropped WHEN: Set RS Name refuses an actor the plugin already holds.
        // The one after, "unless a recording is already running", was still incomplete: names are
        // held with no session running too — a segmentation sensor of any owner holds the actors it
        // registers, as the recorder then held them — and Set RS Name has other
        // refusals (a sensor of the actor with its folder assigned, a thermal level under its name:
        // FRsActorNames::SetRsName). Hence the text: where a tag does NOT reach; then Set RS Name in
        // the play world BEFORE the plugin takes the child in — the parent's BeginPlay usually
        // does, but not once the plugin holds its name, and Set RS Name says why when it refuses;
        // or a SAVED name, in one of two places: a tag in the parent Blueprint's Child Actor
        // Template, or a name in the child class's defaults.
        // NOTE: the template's tag reaches the child: every child is spawned from its component's
        // ChildActorTemplate (`Params.Template = ChildActorTemplate`, ChildActorComponent.cpp
        // :822-825), in the editor world and the play world; a placed parent's component takes its
        // archetype's — the Blueprint's — template (:196, :239, :260, :284), and the template is
        // duplicated for PIE (:122-124); the property is VisibleDefaultsOnly + ShowInnerProperties
        // (ChildActorComponent.h:131-133), edited in the parent Blueprint. The spawn half is RUN:
        // RealisticSensors.ActorNames.ChildActorTemplateTagNamesTheChild; the Blueprint's archetype
        // path is read from the source, not run. (All binary 5.8.3.)
        // NOTE: each saved form names many actors alike: the template's tag is every child of that
        // parent class (so it suits a parent placed once), a name in the child CLASS's defaults is
        // every actor of that class that carries no tag of its own.
        // NOTE: ONE parenthesis — the session-start Warning prints a reason inside brackets of its
        // own, render_api inside parentheses of its own.
        // NOTE: the words before it say WHY a hand-set tag does not last: the child is created
        // again from its template whenever the parent's Construction Script runs (on editor load and
        // on edit) and in the play-in-editor duplicate, and its own properties, Tags included, are
        // carried across that only under ExperimentalAllowPerInstanceChildActorProperties
        // (ChildActorComponent.cpp:386-388, off by default). A tag the parent's Construction Script
        // sets is set again at each run — and is not in the saved level (the observation above).
        // Ref (UE 5.8): ChildActorComponent.cpp:826, :109, :822-825, :386-388; World.cpp:5987, :3872.
        // Read from the engine source; the play-in-editor effect was observed by a consuming
        // project in real Movie Render Queue renders (2026-10-13), the saved level by the same
        // project in its .umap files (2026-10-14).
        // Test: RealisticSensors.ActorNames.Unnameable (the order of the advice, one parenthesis).
        OutReason = TEXT("a child actor: its parent's component creates it again from its template whenever the "
                         "parent's Construction Script runs and when the level is duplicated for play-in-editor, so a tag "
                         "set on it by hand does not last (in a level duplicated for play-in-editor - what a Movie Render Queue render plays - "
                         "the child is created again from its template and a placed parent's Construction Script does "
                         "not run again, so a tag set on it in the editor world, by hand or by that script, is not in "
                         "the play world; name it in the play world with Set RS Name before the plugin takes it in: its "
                         "parent's BeginPlay usually does, but not once the plugin holds its name, which a recording "
                         "that writes it or a segmentation sensor that registered it does, and Set RS Name says why "
                         "when it refuses; or give it a saved name, which passes the check before a render too: a tag in "
                         "its parent Blueprint's Child Actor Template, one name per parent class, which suits a parent "
                         "placed once, or a name in the child class's defaults, one name per child class)");
        return true;
    }

    // NOTE: only a level instance LOADED as its own streaming level is seen (and, in the
    // editor, one the engine has flagged on the actor). Not established here: whether a World
    // Partition level that embeds its level instances' actors into its own runtime cells
    // still answers GetOwningLevelInstance for them; where it does not, such an actor reads
    // as the host level's own.
    bool bInLevelInstance = false;
#if WITH_EDITOR
    bInLevelInstance = Actor->IsInLevelInstance();
#endif
    if (!bInLevelInstance)
    {
        const UWorld* World = Actor->GetWorld();
        const ULevelInstanceSubsystem* LevelInstances = World ? World->GetSubsystem<ULevelInstanceSubsystem>() : nullptr;
        bInLevelInstance = LevelInstances && LevelInstances->GetOwningLevelInstance(Actor->GetLevel()) != nullptr;
    }
    if (bInLevelInstance)
    {
        OutReason = TEXT("it belongs to a level instance: its tags are saved in the instance's own level and "
                         "are the same in every placement of it (name it there, or with Set RS Name)");
        return true;
    }

    const ULevel* Level = Actor->GetLevel();
    if (Actor->HasAnyFlags(RF_Transient) || (Level && Level->HasAnyFlags(RF_Transient))
        || Actor->GetPackage() == GetTransientPackage())
    {
        OutReason = TEXT("transient: it is not saved with any level (name it with Set RS Name)");
        return true;
    }
#if WITH_EDITORONLY_DATA
    if (Actor->bIsEditorPreviewActor)
    {
        OutReason = TEXT("an editor preview actor: it is not saved with any level");
        return true;
    }
#endif
    return false;
}

bool FRsActorNames::IsSpawnedAtRuntime(const AActor* Actor)
{
    // PLACED or SPAWNED, in a game world (a game, PIE, a packaged build): the engine's own mark,
    // AActor::IsNetStartupActor — set on every actor a level holds when it is initialized for
    // play, never on one spawned afterwards.
    // NOTE: three cases it gets wrong.
    //  (a) a placed actor with bNetLoadOnClient off never gets the mark: it reads as spawned.
    //      The consequence, on a MARKED level: such an actor, when it is exported and untagged
    //      (or refused, or multi), is listed as `created at runtime` in the session-start
    //      Warning and told to use Set RS Name, never the Tag — though a level saved it and
    //      rs.ActorNames.Tag in the editor (where nothing reads as spawned) does stamp it;
    //  (b) an actor spawned BEFORE its level's network init reads as placed. The engine's own
    //      such actors are TRANSIENT (the Chaos debug-draw actor, class Actor, spawned as the
    //      world initializes), and no actor a level saved is: so a transient actor is taken
    //      as spawned. One that is not transient still reads as placed — the child actor of a
    //      PLACED parent is one: its component creates it as the level's components register
    //      (UChildActorComponent::OnRegister, inside UWorld::InitializeActorsForPlay's
    //      UpdateWorldComponents, before InitializeNetworkActors), and it is transient only if
    //      its component or parent is. The audit lists it as placed, with the child-actor
    //      reason. Read from the engine source, and run by a consuming project on a marked level
    //      (2026-10-13): the child reads as placed and is in the session-start Warning under "no
    //      saved tag can name". So the name report lists one written unnamed as PLACED
    //      (`unnamed[].spawned` false, with its reason), not as created at runtime;
    //  (c) the actors of a level loaded at runtime with LoadLevelInstance read as placed.
    // Ref (UE 5.8): AActor::IsNetStartupActor (Actor.cpp:739-743); ULevel::InitializeNetworkActors
    // (Level.cpp:3663-3715), which sets the mark. Its two callers: UWorld::InitializeActorsForPlay
    // (World.cpp:5946) for the levels a world starts with — UpdateWorldComponents at :5988, THEN
    // InitializeNetworkActors at :6016, the order note (b) rests on — and UWorld::AddToWorld
    // (World.cpp:3666; the call at :3922) for a level added later.
    // Tests: RealisticSensors.ActorNames.SpawnedRowsAreListedNotPlanned, .JudgeActorIsTheAuditsRule.
    if (!Actor)
    {
        return false;
    }
    const UWorld* World = Actor->GetWorld();
    return World && World->IsGameWorld() && (!Actor->IsNetStartupActor() || Actor->HasAnyFlags(RF_Transient));
}

FString FRsActorNames::TagProblemsText(bool bUntagged, bool bRefused, bool bMulti)
{
    TArray<FString> Problems;
    if (bUntagged) { Problems.Add(TEXT("untagged")); }
    if (bRefused)  { Problems.Add(TEXT("refused")); }
    if (bMulti)    { Problems.Add(TEXT("multi")); }
    return FString::Join(Problems, TEXT(", "));
}

FString FRsActorNameStanding::ProblemsText() const
{
    return FRsActorNames::TagProblemsText(bUntagged, bRefused, bMulti);
}

FRsActorNameStanding FRsActorNames::JudgeActor(const AActor* Actor)
{
    FRsActorNameStanding Out;
    if (!IsValid(Actor))
    {
        return Out;
    }
    // Each line is the one Audit builds a row from: the same read, the same functions. NOT the
    // audit's scope (FRsNameRegistry::MightAnyWrite, a walk of the components and of the world's sensors): the
    // ledger asks this of an actor an output is writing (FRsNameLedger::Note), which IS exported.
    const FRsNameTags Read = FSensorExportUtils::ReadRsNameTags(Actor, ERsNameTagRead::AllTags);
    Out.ExportName = ExportNameOf(Actor, Read);
    Out.bSpawned = IsSpawnedAtRuntime(Actor);
    ReadTagProblems(Read, Out.bUntagged, Out.bRefused, Out.bMulti);
    return Out;
}

FString FRsActorNames::GetRsName(const AActor* Actor, bool& bOutHasRsName)
{
    bOutHasRsName = false;
    if (!IsValid(Actor))
    {
        return FString();
    }
    // The export rule from the silent read (ExportNameOf): asking for a name must not spend the
    // resolver's once-per-actor Error on a refused tag.
    const FRsNameTags Read = FSensorExportUtils::ReadRsNameTags(Actor, ERsNameTagRead::Decision);
    bOutHasRsName = Read.Status == ERsNameTagStatus::Valid;
    return ExportNameOf(Actor, Read);
}

FString FRsActorNames::DescribeHeldRename(const AActor* Actor, const FRsNameLedgerEntry& Held)
{
    // The advice is WHERE such an actor can be named before the plugin reads it, and that
    // differs by what made it. A construction script, or the gap between a deferred spawn and
    // FinishSpawning, reaches an actor created at runtime; it does NOT reach the child actor of
    // a PLACED parent in the play world (the parent's Construction Script does not run again in
    // a level duplicated for play-in-editor: FindUnnameableReason); a placed actor is named by a
    // saved tag — unless no saved tag can name it, and then its own reason says where.
    // Test: RealisticSensors.ActorNames.SetRsName.HeldRefusalSaysWhereToName.
    const AActor* Parent = Actor->GetParentActor();
    FString UnnameableReason;
    const FString Where =
        IsSpawnedAtRuntime(Actor)
            ? FString(TEXT("Name an actor created at runtime before the plugin reads it: in its construction script, or "
                           "between a deferred spawn and FinishSpawning"))
        : (Actor->IsChildActor() && !IsSpawnedAtRuntime(Parent))
            ? FString(TEXT("Name the child actor of a placed parent in the play world before the plugin takes it in: its "
                           "parent's BeginPlay usually does, but not once the plugin holds its name, as it does now - a "
                           "recording that writes it, or a segmentation sensor that registered it - or give it a saved "
                           "name: a tag in its parent Blueprint's Child Actor Template (one name per parent class) or a "
                           "name in the child class's defaults (one name per child class)"))
        : FindUnnameableReason(Actor, UnnameableReason)
            ? FString::Printf(TEXT("No tag saved in THIS level can name this placed actor (%s). With Set RS Name, "
                                   "name it before the plugin takes it in"), *UnnameableReason)
            : FString(TEXT("Name a placed actor with a saved tag: rs.ActorNames.Tag in the editor, then save the level"));
    return FString::Printf(TEXT("the plugin already writes actor '%s''s records under '%s' (%s, by %s; a "
        "running session holds the name until it stops). %s"),
        *Actor->GetName(), *Held.Name, FRsNameRegistry::WriterKey(Held.Writer), *Held.By, *Where);
}

FRsActorNameAudit FRsActorNames::Audit(const TArray<AActor*>& WorldActors, const FRsActorNameScope& Scope,
    bool bRestamp, bool bAllowStale)
{
    FRsActorNameAudit Out;
    Out.Scope = Scope;
    Out.bRestamp = bRestamp;
    Out.bAllowStale = bAllowStale;
#if WITH_EDITOR
    Out.bLabels = true;
#endif

    /** One actor of the world: what it is exported as now, and what a stamp would make it. */
    struct FEntry
    {
        AActor* Actor = nullptr;
        FRsNameTags Read;
        FString Current;
        FString Wanted;
        int32 Row = INDEX_NONE;
        bool bSpawned = false;
        bool bCandidate = false;
        bool bBlocked = false;
    };
    TArray<FEntry> Entries;
    Entries.Reserve(WorldActors.Num());
    // NOTE: FString keys compare WITHOUT case (TMap's default for FString) — the rule here, as
    // for the world's shared-name report: "Truck" and "truck" are one folder.
    TMap<FString, TArray<int32>> ByName;
    bool bClassSeen = false;
    // The sensors of this world whose outputs name actors — every segmentation sensor and every
    // thermal sensor — as the writers' predictions read them: the `exported` scope (what a writer
    // MIGHT write) and the per-name count of a shared name (what one WILL write, and where; owner's
    // decision 2026-10-19, Q-B, Q-C). Gathered over EVERY actor before any row is judged: a row's
    // scope needs the whole world's prefixes. NOTE: in a game world too (a session-start audit, a
    // packaged Check): there they see the sensors play time added.
    const FRsWorldSensors WorldSensors = FRsWorldSensors::Gather(WorldActors);
    for (AActor* Actor : WorldActors)
    {
        if (!IsValid(Actor))
        {
            continue;
        }
        const int32 Index = Entries.AddDefaulted();
        FEntry& Entry = Entries[Index];
        Entry.Actor = Actor;
        Entry.Read = FSensorExportUtils::ReadRsNameTags(Actor, ERsNameTagRead::AllTags);
        Entry.Current = ExportNameOf(Actor, Entry.Read);
        ByName.FindOrAdd(Entry.Current).Add(Index);

        const UWorld* World = Actor->GetWorld();
        Out.bGameWorld |= World && World->IsGameWorld();
        // PLACED or SPAWNED: the one rule (IsSpawnedAtRuntime), which JudgeActor asks too.
        Entry.bSpawned = IsSpawnedAtRuntime(Actor);
        Out.ActorsSpawned += Entry.bSpawned ? 1 : 0;
        bClassSeen |= Scope.Kind == ERsActorNameScopeKind::Class && Actor->GetClass()->GetName().Equals(Scope.ClassName, ESearchCase::CaseSensitive);
    }
    Out.ActorsInWorld = Entries.Num();

    // What the writers of the level WILL write of an actor, and where (FRsNameRegistry::PredictNamespaces
    // per writer — non-empty exactly when that writer WILL write it): filled once per actor, for every
    // row and for an actor under a row's name or spelling (IsSharedUnder) — a component walk and the
    // sensors' tag tests.
    struct FWill
    {
        bool bKnown = false;
        /** (writer, where): one per namespace each writer's write lands in. */
        TArray<TPair<ERsNameWriter, FRsPredictedNamespace>> Writes;
        bool bInASink = false;
    };
    TArray<FWill> Wills;
    Wills.SetNum(Entries.Num());
    auto WillOf = [&Wills, &Entries, &WorldSensors](int32 Index) -> const FWill&
    {
        FWill& Will = Wills[Index];
        if (!Will.bKnown)
        {
            Will.bKnown = true;
            TArray<FRsPredictedNamespace> Namespaces;
            for (int32 W = 0; W < static_cast<int32>(ERsNameWriter::Count); ++W)
            {
                const ERsNameWriter Writer = static_cast<ERsNameWriter>(W);
                FRsNameRegistry::PredictNamespaces(Writer, Entries[Index].Actor, WorldSensors, Namespaces);
                for (FRsPredictedNamespace& Where : Namespaces)
                {
                    Will.bInASink |= !Where.SpelledHost.IsEmpty();
                    Will.Writes.Emplace(Writer, MoveTemp(Where));
                }
            }
        }
        return Will;
    };
    // `shared` (owner's decisions 2026-10-19): the row's actor is WILL-written (Q-B), and in one of
    // the namespaces its writes land in (Q-C, both judges) another actor under its name is written by
    // a writer that clashes with it (FRsNameLedger::WritersClash: trackers with trackers, all else
    // with all else, Q-A) — the end of the render's rule for what the level holds.
    auto IsSharedUnder = [&WillOf](int32 Index, const TArray<int32>& UnderName)
    {
        const FWill& Mine = WillOf(Index);
        for (const TPair<ERsNameWriter, FRsPredictedNamespace>& Write : Mine.Writes)
        {
            for (const int32 Other : UnderName)
            {
                if (Other == Index)
                {
                    continue;
                }
                for (const TPair<ERsNameWriter, FRsPredictedNamespace>& Theirs : WillOf(Other).Writes)
                {
                    if (Theirs.Value.Namespace == Write.Value.Namespace && FRsNameLedger::WritersClash(Write.Key, Theirs.Key))
                    {
                        return true;
                    }
                }
            }
        }
        return false;
    };
    // ...and, in a name-addressed sink's namespace, two hosts the sink SPELLS alike are one name to it
    // ("Drone-1", "Drone_1" as one topic token): the ledger's rule (FRsNameLedger::EntriesClash,
    // spellings compared with case), so the two judges agree for what the level holds. The actors of
    // ANOTHER name whose write in one of Index's sink namespaces is spelled as Index's; the index of
    // every sink write is built once, at the first row that has one.
    TArray<TTuple<FString, FString, ERsNameWriter, int32>> SinkWrites;   // namespace, spelling, writer, entry
    bool bSinkWritesBuilt = false;
    auto SpelledAlike = [&WillOf, &Entries, &SinkWrites, &bSinkWritesBuilt](int32 Index, TArray<int32>& OutOthers)
    {
        const FWill& Mine = WillOf(Index);
        if (!Mine.bInASink)
        {
            return;
        }
        if (!bSinkWritesBuilt)
        {
            bSinkWritesBuilt = true;
            for (int32 Each = 0; Each < Entries.Num(); ++Each)
            {
                for (const TPair<ERsNameWriter, FRsPredictedNamespace>& Write : WillOf(Each).Writes)
                {
                    if (!Write.Value.SpelledHost.IsEmpty())
                    {
                        SinkWrites.Emplace(Write.Value.Namespace, Write.Value.SpelledHost, Write.Key, Each);
                    }
                }
            }
        }
        for (const TPair<ERsNameWriter, FRsPredictedNamespace>& Write : Mine.Writes)
        {
            if (Write.Value.SpelledHost.IsEmpty())
            {
                continue;
            }
            for (const TTuple<FString, FString, ERsNameWriter, int32>& Theirs : SinkWrites)
            {
                const int32 Other = Theirs.Get<3>();
                if (Other != Index && !Entries[Other].Current.Equals(Entries[Index].Current, ESearchCase::IgnoreCase)
                    && Theirs.Get<0>() == Write.Value.Namespace
                    && Theirs.Get<1>().Equals(Write.Value.SpelledHost, ESearchCase::CaseSensitive)
                    && FRsNameLedger::WritersClash(Write.Key, Theirs.Get<2>()))
                {
                    OutOthers.AddUnique(Other);
                }
            }
        }
    };

    // A class no actor of the world has is REFUSED, not an empty clean result: a typo'd class
    // name would otherwise read as "nothing to do". Test: RealisticSensors.ActorNames.Scopes.
    if (Scope.Kind == ERsActorNameScopeKind::Class && !bClassSeen)
    {
        Out.Error = FString::Printf(
            TEXT("no actor of class '%s' in this world (the class's own name, exactly and with its case: a Blueprint "
                 "class is 'BP_Thing_C')"), *Scope.ClassName);
        return Out;
    }

    // The plan is computed only where it can be APPLIED: an editor build, and not a game world
    // (a Tag is refused there). A session-start audit and a packaged Check plan nothing.
    // Test: RealisticSensors.ActorNames.SpawnedRowsAreListedNotPlanned.
#if WITH_EDITOR
    Out.bPlanned = !Out.bGameWorld;
#endif

    for (int32 Index = 0; Index < Entries.Num(); ++Index)
    {
        FEntry& Entry = Entries[Index];
        const AActor* Actor = Entry.Actor;
        // Asked once per actor: the scope `exported`, the spawned filter and the row's
        // play_time_only_route all read it.
        bool bMightKnown = false;
        bool bMightWrite = false;
        auto MightWrite = [&bMightKnown, &bMightWrite, Actor, &WorldSensors]()
        {
            if (!bMightKnown)
            {
                bMightKnown = true;
                bMightWrite = FRsNameRegistry::MightAnyWrite(Actor, WorldSensors);
            }
            return bMightWrite;
        };
        if (!IsInScope(Actor, Scope, MightWrite))
        {
            continue;
        }
        // NOTE: a spawned actor IS a row of an audit that is asked for: its problems are real (an
        // untagged spawned sensor host exports under an FName whose number depends on spawn
        // order), and in a packaged build nothing else says so. But only one a writer might write
        // (the exported scope's test), whatever the scope: the game mode, the player controller
        // and the HUD are spawned, untagged and listed by the Outliner, and `all` could never be
        // clean in a game.
        // Test: RealisticSensors.ActorNames.SpawnedRowsAreListedNotPlanned.
        if (Entry.bSpawned && !MightWrite())
        {
            continue;
        }

        FRsActorNameRow Row;
        Row.Actor = Entry.Actor;
        Row.Path = Actor->GetPathName();
        Row.Name = Actor->GetName();
        Row.ClassName = Actor->GetClass()->GetName();
        Row.ExportName = Entry.Current;
        Row.RsNames = Entry.Read.Values;
        Row.bSpawned = Entry.bSpawned;

        // Tests: RealisticSensors.ActorNames.FlagsAloneAndTogether.
        ReadTagProblems(Entry.Read, Row.bUntagged, Row.bRefused, Row.bMulti);
        // A writer might write it and none of the level will: a sensor that exists only at play
        // writes it, and the end of the render judges that, not this audit (Q-B).
        // Tests: RealisticSensors.Names.Audit.PlayTimeOnlyRouteIsListedNotAProblem, .Predict.AuditScopeIsMightWrite.
        // (WillAnyWrite: a namespace predicted for some writer — the same test, from the cached prediction.)
        Row.bPlayTimeOnlyRoute = MightWrite() && WillOf(Index).Writes.IsEmpty();

        // A shared name is looked for across the WORLD, not the scope: an out-of-scope actor under
        // the same name, one spawned at runtime and a property tracker named like an actor all
        // share it. NOTE: EVERY actor is compared with every actor. An RS_Name is a level-wide
        // ADDRESS as well as an export name: the by-name lookups (find_sensor host_name,
        // find_actors rs_name, spawnable wiring, a thermal level's key) are class-blind and cannot
        // tell a tracker from the actor it is named like. What collides in an OUTPUT is narrower,
        // and the ledger judges that (FRsNameLedger::WritersClash: trackers among trackers).
        // Tests: RealisticSensors.ActorNames.SpawnedRowsAreListedNotPlanned, .TrackerAndActorUnderOneName.
        const TArray<int32>& UnderName = ByName.FindChecked(Entry.Current);
        for (const int32 Other : UnderName)
        {
            if (Other == Index)
            {
                continue;
            }
            ++Row.SharedWithCount;
            if (Row.SharedWith.Num() < MaxSharedWithListed)
            {
                Row.SharedWith.Add(Entries[Other].Actor->GetPathName());
            }
        }
        // ...and judged by what the writers of the level WILL write (owner's decisions 2026-10-19):
        // `shared`, a problem, when this actor is written and another under the name is written in
        // one of the same namespaces by a writer that clashes with it (IsSharedUnder: Q-A, Q-B, Q-C);
        // otherwise `shared_with_unexported` — a sharer only a play-time route reaches, one no writer
        // writes (a name-only marker; an actor whose name only keys a thermal level: S8, a key is no
        // write), one written only in ANOTHER namespace, or a property tracker beside an actor: the
        // records of one namespace carry the name once, so the data is correct, and only a by-name
        // lookup is ambiguous, which the recorder says as a Warning (its not-held sharer). In every
        // scope. Asked only of a name two or more actors carry, once per actor under it.
        // Tests: RealisticSensors.ActorNames.SharedWithUnexported.IsNotAProblem, .FlagsAloneAndTogether,
        // .SharedWithUnexported.WorldRoutesCountAsExported, .SharedWithUnexported.PerNameRuleInEveryScope,
        // .TrackerAndActorUnderOneName, RealisticSensors.Names.Audit.GroupCopiesUnderOwnRootsAreNotShared.
        // A host another name-addressed sink spells alike is listed beside the name's sharers, and is
        // `shared` (Test: RealisticSensors.Names.Audit.SinkSpellingIsOneName).
        TArray<int32> Alike;
        SpelledAlike(Index, Alike);
        for (const int32 Other : Alike)
        {
            ++Row.SharedWithCount;
            if (Row.SharedWith.Num() < MaxSharedWithListed)
            {
                Row.SharedWith.Add(Entries[Other].Actor->GetPathName());
            }
        }
        if (Row.SharedWithCount > 0)
        {
            Row.bShared = Alike.Num() > 0 || IsSharedUnder(Index, UnderName);
            Row.bSharedWithUnexported = !Row.bShared;
        }

        // A spawned actor is not a level's: "no SAVED tag names it" says nothing about it.
        if (!Row.bSpawned)
        {
            Row.bUnnameable = FindUnnameableReason(Actor, Row.UnnameableReason);
        }

#if WITH_EDITOR
        if (!Row.bSpawned)
        {
            // The ONE place the label is read: to say what a stamp would write, and whether the
            // name an actor carries is still that. NOTE: GetActorLabel fills in the default label
            // of an actor that has none yet (the one the Outliner shows), as every engine reader
            // of it does; that is editor-only data and dirties nothing.
            // Test: RealisticSensors.ActorNames.WantedIsTheSanitizedLabel.
            Row.Label = Actor->GetActorLabel();
            Row.Wanted = FSensorExportUtils::SanitizePathName(Row.Label);
            // Case-sensitively: "truck" for a label "Truck" is stale, though the two are one name
            // to every comparison of names. Not judged on an unnameable row: its label is not a
            // name the level can give it. Test: RealisticSensors.ActorNames.Unnameable.
            Row.bStale = Entry.Read.Status == ERsNameTagStatus::Valid && !Row.bUnnameable
                && !Entry.Read.Name.Equals(Row.Wanted, ESearchCase::CaseSensitive);

            Entry.Wanted = Row.Wanted;
            // Without bRestamp only an actor that was never named is touched.
            // Test: RealisticSensors.ActorNames.Restamp.
            Entry.bCandidate = Out.bPlanned && !Row.bUnnameable
                && (Row.bUntagged || (bRestamp && (Row.bStale || Row.bMulti || Row.bRefused)));
        }
#endif
        // Named in the play world or not at all (owner's decisions 2026-10-14): a CHILD actor — of
        // the unnameable kinds the only one a play world names (a level instance's actor has a
        // level of its own to be named in; a transient or editor-preview actor never plays) — whose
        // only problems are its own tags', audited BEFORE play (in a game world the play world is
        // the one audited, and its unnamed child is its problem). A name shared only with actors
        // nothing writes beside it (bSharedWithUnexported) is not a problem, and does not keep it out.
        // Tests: RealisticSensors.ActorNames.PlayWorldOnly.KindIsNotAProblem, .PlayWorldOnly.GroupOrManualSensorDoesNotKeepItAProblem,
        // .PlayWorldOnly.NotInAGameWorld, .Unnameable (a transient actor is not),
        // .SharedWithUnexported.DoesNotKeepAChildFromTheEnd.
        if (Row.bUnnameable && Actor->IsChildActor() && !Out.bGameWorld && !Row.bShared && !Row.bStale
            && (Row.bUntagged || Row.bRefused || Row.bMulti))
        {
            // Every output is judged at the end of the render (owner, 2026-10-15 (b); S6): nothing to defer by.
            Row.bPlayWorldOnly = true;
        }
        Entry.Row = Out.Rows.Add(MoveTemp(Row));
    }

    // BLOCKED, first: a value the tag reader would not hand back as written. One actor would be
    // written under one name and read under another.
    // Test: RealisticSensors.ActorNames.BlockedNeverStamped.
    for (FEntry& Entry : Entries)
    {
        if (!Out.bPlanned)
        {
            break;   // nothing is a candidate
        }
        if (Entry.bCandidate && !ReadsBackAsWritten(Entry.Wanted))
        {
            Entry.bBlocked = true;
            Out.Rows[Entry.Row].BlockedReason = FString::Printf(
                TEXT("'%s' begins or ends with whitespace the tag reader trims: it would be read back as '%s'. "
                     "Change the label"), *Entry.Wanted, *Entry.Wanted.TrimStartAndEnd());
        }
    }

    // BLOCKED, then: after every stamp landed, would the value name two actors of the world? Each
    // actor then holds its stamp value if it is a candidate still standing, else the name it has
    // now. A blocked candidate goes back to the name it has now — which may be the value another
    // candidate wants — so this runs until nothing changes (the blocked set only grows).
    // Test: RealisticSensors.ActorNames.BlockedNeverStamped.
    struct FHolders
    {
        int32 Count = 0;
        int32 First = INDEX_NONE;
        int32 Second = INDEX_NONE;
    };
    // NOTE: only where a plan is made. A game-world audit (a session start, a packaged Check)
    // has no candidate, and builds none of the maps below.
    bool bChanged = Out.bPlanned;
    while (bChanged)
    {
        bChanged = false;
        TMap<FString, FHolders> After;   // keys without case
        for (int32 Index = 0; Index < Entries.Num(); ++Index)
        {
            const FEntry& Entry = Entries[Index];
            FHolders& Holders = After.FindOrAdd((Entry.bCandidate && !Entry.bBlocked) ? Entry.Wanted : Entry.Current);
            if (Holders.Count == 0)      { Holders.First = Index; }
            else if (Holders.Count == 1) { Holders.Second = Index; }
            ++Holders.Count;
        }
        TArray<int32> NewlyBlocked;
        for (int32 Index = 0; Index < Entries.Num(); ++Index)
        {
            const FEntry& Entry = Entries[Index];
            if (!Entry.bCandidate || Entry.bBlocked)
            {
                continue;
            }
            const FHolders& Holders = After.FindChecked(Entry.Wanted);
            if (Holders.Count < 2)
            {
                continue;
            }
            // The actor that ALREADY is the one exported under the value keeps it: its stamp
            // changes no name (it makes the tags say what the name already is), and blocking it
            // would leave it multi-tagged or refused because a newcomer wants its name. The
            // others that want the value are blocked — against it.
            // Test: RealisticSensors.ActorNames.TheActorThatHasTheNameKeepsIt.
            if (Entry.Current.Equals(Entry.Wanted, ESearchCase::IgnoreCase) && ByName.FindChecked(Entry.Current).Num() == 1)
            {
                continue;
            }
            const FEntry& Other = Entries[Holders.First == Index ? Holders.Second : Holders.First];
            const TCHAR* How = (Other.bCandidate && !Other.bBlocked) ? TEXT("which would be stamped with it too")
                : Other.Read.Status == ERsNameTagStatus::Valid       ? TEXT("which carries it as its RS_Name")
                                                                     : TEXT("which is exported under it by its internal name");
            Out.Rows[Entry.Row].BlockedReason = FString::Printf(
                TEXT("'%s' would then name %d actors: also '%s', %s"),
                *Entry.Wanted, Holders.Count, *Other.Actor->GetPathName(), How);
            NewlyBlocked.Add(Index);
        }
        // All of one pass are judged against one picture, then blocked together: two candidates
        // that want one value block each other, whichever comes first.
        for (const int32 Index : NewlyBlocked)
        {
            Entries[Index].bBlocked = true;
            bChanged = true;
        }
    }

    for (const FEntry& Entry : Entries)
    {
        if (Entry.Row == INDEX_NONE)
        {
            continue;
        }
        FRsActorNameRow& Row = Out.Rows[Entry.Row];
        if (Entry.bCandidate)
        {
            Row.Plan = Entry.bBlocked ? ERsActorNamePlan::Blocked : ERsActorNamePlan::Stamp;
            if (Row.Plan == ERsActorNamePlan::Stamp)
            {
                Row.StampValue = Entry.Wanted;
            }
        }
        Out.NumUntagged += Row.bUntagged ? 1 : 0;
        Out.NumRefused += Row.bRefused ? 1 : 0;
        Out.NumMulti += Row.bMulti ? 1 : 0;
        Out.NumShared += Row.bShared ? 1 : 0;
        Out.NumStale += Row.bStale ? 1 : 0;
        Out.NumUnnameable += Row.bUnnameable ? 1 : 0;
        Out.NumPlayWorldOnly += Row.IsPlayWorldOnly() ? 1 : 0;
        Out.NumSharedWithUnexported += Row.bSharedWithUnexported ? 1 : 0;
        Out.NumStamp += Row.Plan == ERsActorNamePlan::Stamp ? 1 : 0;
        Out.NumBlocked += Row.Plan == ERsActorNamePlan::Blocked ? 1 : 0;
    }
    return Out;
}

FRsActorNameAudit FRsActorNames::AuditActors(const UWorld* World, const TArray<AActor*>& Actors,
    const FString& ScopeArg, bool bRestamp, bool bAllowStale)
{
    FRsActorNameAudit Refused;
    Refused.bRestamp = bRestamp;
    Refused.bAllowStale = bAllowStale;
    Refused.AskedScope = ScopeArg.TrimStartAndEnd();
#if WITH_EDITOR
    Refused.bLabels = true;
#endif
    if (!World)
    {
        Refused.Error = TEXT("no world to audit");
        return Refused;
    }
    Refused.bGameWorld = World->IsGameWorld();
    const bool bMarked = ReadLevelMark(World, Refused.LevelMark);

    // The scope: the argument, else what the level declared, else "exported" — and the result
    // says which. Test: RealisticSensors.ActorNames.ScopeSource.
    FRsActorNameScope Scope;
    ERsActorNameScopeSource Source = ERsActorNameScopeSource::Default;
    const FString& Arg = Refused.AskedScope;
    if (!Arg.IsEmpty())
    {
        Source = ERsActorNameScopeSource::Argument;
        if (!FRsActorNameScope::Parse(Arg, Scope))
        {
            Refused.ScopeSource = Source;
            Refused.Error = FString::Printf(
                TEXT("unknown scope '%s': a scope is exported | all | selection | class:<ClassName>"), *Arg);
            return Refused;
        }
    }
    else if (bMarked)
    {
        Source = ERsActorNameScopeSource::LevelMark;
        // The mark has ONE value, "exported". Anything else is a mark this build cannot read —
        // said, not guessed: it is not taken as some other scope and not taken as no mark.
        // Test: RealisticSensors.ActorNames.LevelMark.
        const bool bParsed = FRsActorNameScope::Parse(Refused.LevelMark, Scope);
        if (!bParsed || Scope.Kind != ERsActorNameScopeKind::Exported)
        {
            Refused.ScopeSource = Source;
            Refused.Error = FString::Printf(
                TEXT("the level's mark '%s=%s' is not the one mark this build knows ('%s=exported'), and it is not "
                     "guessed: pass a scope; in the editor rs.ActorNames.Unmark removes it and rs.ActorNames.Tag "
                     "writes the right one"),
                LevelMarkKey, *Refused.LevelMark, LevelMarkKey);
            return Refused;
        }
    }
#if !WITH_EDITOR
    if (Scope.Kind == ERsActorNameScopeKind::Selection || Scope.Kind == ERsActorNameScopeKind::All)
    {
        Refused.ScopeSource = Source;
        Refused.Error = FString::Printf(
            TEXT("scope '%s' needs the editor: outside it nothing is selected and nothing says which actors the "
                 "Outliner lists. Use exported or class:<ClassName>"), *Scope.ToString());
        return Refused;
    }
#endif

    FRsActorNameAudit Out = Audit(Actors, Scope, bRestamp, bAllowStale);
    Out.AskedScope = Refused.AskedScope;
    Out.ScopeSource = Source;
    Out.LevelMark = Refused.LevelMark;
    Out.bGameWorld = Refused.bGameWorld;
    return Out;
}

FRsActorNameAudit FRsActorNames::AuditWorld(const UWorld* World, const FString& ScopeArg, bool bRestamp, bool bAllowStale)
{
    TArray<AActor*> Actors;
    CollectWorldActors(World, Actors);
    FRsActorNameAudit Out = AuditActors(World, Actors, ScopeArg, bRestamp, bAllowStale);
    // Said on a refused audit too: it is a fact about the session, not about the scope.
    CountNotLoaded(World, Out.NotLoadedSublevels, Out.NotLoadedActors);
    FindDroppedSublevels(World, Out.DroppedSublevels);
    CollectSavedLevels(World, Out.Levels);
    return Out;
}

void FRsActorNames::CollectSavedLevels(const UWorld* World, TArray<FRsActorNameLevel>& OutLevels)
{
#if WITH_EDITOR
    if (!World || World->IsGameWorld())
    {
        return;
    }
    // The maps whose FILES hold the actors an editor audit compared: the persistent level and
    // every loaded streaming sublevel, hidden ones included (CollectWorldActors takes their
    // actors too, and a stamp in one dirties its map).
    // NOT a level that belongs to a level instance: it is loaded under an instanced package name
    // that has no file, its actors are never stamped (they are `unnameable` here), and nothing
    // of it is saved by a tag.
    // DEBT: the level-instance exclusion has no automation test — a level instance needs a saved
    // level asset. Proven on a saved level holding one; the proper version is a test over such a
    // fixture.
    // Test: RealisticSensors.ActorNames.Json (the persistent level).
    TArray<const ULevel*> Levels;
    if (World->PersistentLevel)
    {
        Levels.Add(World->PersistentLevel);
    }
    for (const ULevel* Level : World->GetLevels())
    {
        if (Level) { Levels.AddUnique(Level); }
    }
    for (const ULevelStreaming* Streaming : World->GetStreamingLevels())
    {
        if (Streaming && Streaming->GetLoadedLevel()) { Levels.AddUnique(Streaming->GetLoadedLevel()); }
    }
    const ULevelInstanceSubsystem* LevelInstances = World->GetSubsystem<ULevelInstanceSubsystem>();
    for (const ULevel* Level : Levels)
    {
        if (LevelInstances && LevelInstances->GetOwningLevelInstance(Level) != nullptr)
        {
            continue;
        }
        FRsActorNameLevel Entry;
        Entry.Package = Level->GetPackage()->GetName();
        FString File;
        if (FPackageName::DoesPackageExist(Entry.Package, &File))
        {
            Entry.File = FPaths::ConvertRelativePathToFull(File);
        }
        // Said here too, before any tag: where this map's built data lives, when that is a
        // package of its own (FindBuiltDataOfMaps says it again for the maps a tag touched).
        if (Level->MapBuildData && Level->MapBuildData->GetOutermost() != Level->GetPackage())
        {
            Entry.BuiltData = Level->MapBuildData->GetOutermost()->GetName();
        }
        if (!OutLevels.ContainsByPredicate([&Entry](const FRsActorNameLevel& Other) { return Other.Package == Entry.Package; }))
        {
            OutLevels.Add(MoveTemp(Entry));
        }
    }
#endif
}

FRsActorNameTagResult FRsActorNames::TagWorld(UWorld* World, const FString& ScopeArg, bool bRestamp)
{
    // The ONE apply: the console command, the Blueprint / Python function and the editor Python
    // script (Content/Python/tag_actor_names.py) all end here, on the actors an editor world has
    // loaded.
    FRsActorNameTagResult Out;
    Out.Audit = AuditWorld(World, ScopeArg, bRestamp);
#if WITH_EDITOR
    // A PIE world is a COPY of the level: a tag written there is gone when play stops, and the
    // level on disk still exports under FNames.
    // Test: RealisticSensors.ActorNames.TagRefusedInAGameWorld.
    if (World && World->IsGameWorld())
    {
        Out.Refusal = TEXT("this is a game world (PIE or a game): its actors' tags are not saved. Stop play and "
                           "run it on the level in the editor");
        return Out;
    }
    if (!Out.Audit.Error.IsEmpty())
    {
        Out.Refusal = Out.Audit.Error;
        return Out;
    }
    // A stamp value is proved unique against the actors in memory. With part of the level not
    // loaded the proof is about another, smaller level: REFUSED, not applied to what happens to
    // be loaded.
    // Test: RealisticSensors.ActorNames.NotLoadedIsNeverClean.
    if (Out.Audit.NotLoadedSublevels + Out.Audit.NotLoadedActors > 0)
    {
        Out.Refusal = FString::Printf(
            TEXT("%d streaming sublevel(s) and %d actor(s) of this level are on disk and not loaded in this "
                 "editor session (actors outside the loaded regions, and actors of data layers that are not "
                 "loaded in the editor), and a name cannot be compared against an actor that is not loaded. Load "
                 "all of the level and run it again; the plugin's Content/Python/tag_actor_names.py asks the "
                 "editor to load every actor first, and stops if some still are not. "),
            Out.Audit.NotLoadedSublevels, Out.Audit.NotLoadedActors);
    }
    if (Out.Audit.DroppedSublevels.Num() > 0)
    {
        // Not "load it": there is nothing to load. And a tag is followed by a save, which
        // would write the level without the sublevel.
        Out.Refusal += DroppedSublevelsRefusal(Out.Audit.DroppedSublevels);
    }
    if (!Out.Refusal.IsEmpty())
    {
        Out.Refusal.TrimEndInline();
        return Out;
    }

    // The mark declares ONE thing — "every EXPORTED actor of this level carries its label" — so
    // only a Tag of that scope writes it. Any other scope (a selection, a class, all) leaves the
    // level's mark exactly as it is: it neither claims more than was done nor rewrites a mark to
    // a scope a later session would audit instead. A level that carries exactly the mark already
    // is left untouched (nothing dirtied).
    // Test: RealisticSensors.ActorNames.LevelMark.
    AWorldSettings* Settings = World->GetWorldSettings(/*bCheckStreamingPersistent*/ false, /*bChecked*/ false);
    const bool bWriteMark = Settings && Out.Audit.Scope.Kind == ERsActorNameScopeKind::Exported
        && !CarriesExactlyTheMark(Settings);

    // ONE transaction around the stamps and the mark — and none when there is nothing to do, so
    // a Tag that changes nothing leaves no empty step in the undo history.
    TOptional<FScopedActorNameTransaction> Transaction;
    if (Out.Audit.NumStamp > 0 || bWriteMark)
    {
        Transaction.Emplace(LOCTEXT("TagActorNames", "Tag Actor Names (RS_Name)"));
    }

    // The UNCHECKED stamp: the plan already proved every value unique once all of them have
    // landed. The checked one (SetRsName) judges each against the world as it stands and would
    // refuse the first half of a swap.
    // Test: RealisticSensors.ActorNames.Restamp.
    for (const FRsActorNameRow& Row : Out.Audit.Rows)
    {
        AActor* Actor = Row.Actor.Get();
        if (Row.Plan != ERsActorNamePlan::Stamp || !Actor)
        {
            continue;
        }
        if (!StampRsNameUnchecked(Actor, Row.StampValue))
        {
            continue;
        }
        ++Out.NumTagged;
        // The actor's OWN package: an actor stored in its own file dirties that file, not the level's.
        Out.PackagesTouched.AddUnique(Actor->GetPackage()->GetName());
    }

    if (bWriteMark)
    {
        Out.bMarkWritten = true;
        Out.PackagesTouched.AddUnique(WriteLevelMark(Settings)->GetName());
    }
    FindBuiltDataOfMaps(Out.PackagesTouched, Out.BuiltData);
#else
    Out.Refusal = TEXT("this is not an editor build: an actor has no label here, so there is nothing to stamp. "
                       "Run rs.ActorNames.Tag in the editor and save the level");
#endif
    return Out;
}

FRsActorNameUnmarkResult FRsActorNames::UnmarkWorld(UWorld* World)
{
    FRsActorNameUnmarkResult Out;
#if WITH_EDITOR
    if (!World)
    {
        Out.Refusal = TEXT("no world");
        return Out;
    }
    if (World->IsGameWorld())
    {
        Out.Refusal = TEXT("this is a game world (PIE or a game): its WorldSettings is not saved. Stop play and "
                           "run it on the level in the editor");
        return Out;
    }
    // An unmark is followed by a save of the map, like a tag: on a level that lists a sublevel
    // whose file is missing, that save would write the level without the sublevel.
    // Test: RealisticSensors.ActorNames.Unmark.
    TArray<FString> Dropped;
    FindDroppedSublevels(World, Dropped);
    if (Dropped.Num() > 0)
    {
        Out.Refusal = DroppedSublevelsRefusal(Dropped);
        return Out;
    }
    AWorldSettings* Settings = World->GetWorldSettings(/*bCheckStreamingPersistent*/ false, /*bChecked*/ false);
    if (!Settings || !Settings->Tags.ContainsByPredicate([](const FName& Tag) { return IsMarkTag(Tag); }))
    {
        return Out;   // no mark: nothing to remove, nothing dirtied
    }
    // Every tag of the key, a mark this build cannot read included: that is what Unmark is for.
    // Test: RealisticSensors.ActorNames.Unmark.
    const FScopedActorNameTransaction Transaction(LOCTEXT("UnmarkActorNames", "Remove Actor Name Mark (RS_ActorNames)"));
    Settings->Modify();
    Settings->Tags.RemoveAll([](const FName& Tag) { return IsMarkTag(Tag); });
    Out.bRemoved = true;
    Out.PackagesTouched.Add(Settings->GetPackage()->GetName());
    FindBuiltDataOfMaps(Out.PackagesTouched, Out.BuiltData);
#else
    Out.Refusal = TEXT("this is not an editor build: a level's mark is changed in the editor and saved with the level");
#endif
    return Out;
}

bool FRsActorNames::SetRsName(AActor* Actor, const FString& Name, bool bMakeUnique, FString& OutAssignedName, FString& OutError)
{
    OutAssignedName.Reset();
    OutError.Reset();
    // REFUSED, never adjusted: a name written in another form than the one asked for is one actor
    // with two names (the plugin's rule for every RS_Name writer). The one adjustment there is —
    // the number bMakeUnique adds — is asked for by the caller and handed back to it.
    // Test: RealisticSensors.ActorNames.SetRsName.Refusals.
    auto Refuse = [&OutError](FString Why)
    {
        OutError = MoveTemp(Why);
        UE_LOG(LogRealisticSensors, Error, TEXT("SetRsName: REFUSED - %s. The actor's tags are unchanged"), *OutError);
        return false;
    };

    // 1. An actor of a level, and a name that can be one.
    if (!IsValid(Actor))
    {
        return Refuse(TEXT("no actor"));
    }
    if (Actor->IsTemplate())
    {
        // A class default object or an archetype: a tag there is every instance's default, not
        // one actor's name.
        return Refuse(FString::Printf(
            TEXT("'%s' is a class default object or an archetype, not an actor of a level: a name set there would be "
                 "every instance's"), *Actor->GetPathName()));
    }
    if (Name.IsEmpty() || !FSensorExportUtils::IsSafePathName(Name))
    {
        return Refuse(FString::Printf(
            TEXT("'%s' is not a safe folder name for actor '%s' (it would export as '%s'): no spaces, "
                 "/ \\ : * ? \" < > |, control characters, trailing dots or Windows device names "
                 "(CON, PRN, AUX, NUL, COM1-9, LPT1-9), and not empty"),
            *Name, *Actor->GetName(), *FSensorExportUtils::SanitizePathName(Name)));
    }
    if (!ReadsBackAsWritten(Name))
    {
        return Refuse(FString::Printf(
            TEXT("'%s' begins or ends with whitespace the tag reader trims: actor '%s' would be written under "
                 "that name and read back as '%s'"),
            *Name, *Actor->GetName(), *Name.TrimStartAndEnd()));
    }

    // NOTE: "the tags already say exactly this" is decided LAST (4): an actor that carries
    // `RS_Name:Unit` beside a copy that carries it too would otherwise be told "true" while one
    // that carries `RS_Name=Unit` is told "taken" — the answer must not depend on the separator.
    // Test: RealisticSensors.ActorNames.SetRsName.TakenNameIsRefusedInEitherSpelling.

    // 2. Unique: no other actor of the world is exported under it — ANY actor, a property tracker
    // included (a name is a level-wide address). Wider than the audit's `shared`, which since
    // 2026-10-19 is a name two actors are written under in ONE namespace by writers that clash: a
    // stamp must not create even the ambiguous lookup the audit's `shared_with_unexported` warns of.
    // Test: RealisticSensors.ActorNames.TrackerAndActorUnderOneName.
    // The name to assign: Name, or — bMakeUnique, Name taken — a numbered one. Every step below
    // judges THIS name.
    FString Assigned = Name;
    const AActor* HolderOfName = nullptr;
    UWorld* World = Actor->GetWorld();
    if (World)
    {
        // NOTE: a walk of the world's actors per call. A name is level-wide, and nothing keeps an
        // index of every actor's export name (the world recorder holds only the exported ones).
        // Without bMakeUnique it ends at the first actor that has the name; with it every name
        // is collected, because a number is free only against all of them.
        // NOTE: the map's FString keys compare WITHOUT case (TMap's default for FString), the rule
        // for names; the first holder of a name is the one a refusal names.
        TArray<AActor*> WorldActors;
        CollectWorldActors(World, WorldActors);
        TMap<FString, const AActor*> HeldBy;
        if (bMakeUnique)
        {
            HeldBy.Reserve(WorldActors.Num());
        }
        for (const AActor* Other : WorldActors)
        {
            // The actor itself never counts as a holder of a name.
            if (Other == Actor)
            {
                continue;
            }
            const FString OtherName = ExportNameOf(Other, FSensorExportUtils::ReadRsNameTags(Other, ERsNameTagRead::Decision));
            if (bMakeUnique)
            {
                if (!HeldBy.Contains(OtherName))
                {
                    HeldBy.Add(OtherName, Other);
                }
            }
            else if (OtherName.Equals(Name, ESearchCase::IgnoreCase))
            {
                return Refuse(FString::Printf(
                    TEXT("'%s' is already the name actor '%s' is exported under ('%s'; names compare without case), "
                         "so actor '%s' cannot take it"),
                    *Name, *Other->GetPathName(), *OtherName, *Actor->GetName()));
            }
        }
        if (const AActor* const* Holder = HeldBy.Find(Name))
        {
            // MAKE UNIQUE, and the name is another actor's.
            HolderOfName = *Holder;

            // An actor that already carries a numbered form of Name nobody shares KEEPS it: the
            // number it was given does not move when a lower one frees up. Without this a second
            // call after the holder of `Unit_2` was destroyed would hand `Unit_2` to the actor
            // that was given `Unit_3` — a rename of an actor whose records are being written,
            // which step 3 refuses: the same call, a different answer.
            // Only from a usable RS_Name tag: an untagged actor whose INTERNAL name happens to
            // read `Name_3` was never given that name. And only here, where Name is taken: an
            // actor named `Drone_3` that asks for a FREE `Drone` gets `Drone`.
            // Test: RealisticSensors.ActorNames.SetRsName.MakeUniqueKeepsItsNumber.
            const FRsNameTags Own = FSensorExportUtils::ReadRsNameTags(Actor, ERsNameTagRead::Decision);
            if (Own.Status == ERsNameTagStatus::Valid && IsNumberedFormOf(Own.Name, Name) && !HeldBy.Contains(Own.Name))
            {
                Assigned = Own.Name;
            }
            else
            {
                // The first of Name_2, Name_3, ... no other actor is exported under. No `_1`: the
                // holder of the bare name is the first. It ends: each number that is passed over
                // is another actor's name, and the world has a finite number of actors.
                // NOTE: the number follows the ORDER of the calls, so it is repeatable only as
                // far as the caller's creation order is (the header says so to the caller).
                // Test: RealisticSensors.ActorNames.SetRsName.MakeUnique.
                for (int32 Number = 2; ; ++Number)
                {
                    const FString Candidate = FString::Printf(TEXT("%s_%d"), *Name, Number);
                    // Judged as a name asked for outright (1). NOTE: no safe Name has an unsafe
                    // numbered form by today's rules (FSensorExportUtils::SanitizePathName), so no
                    // test reaches this refusal: it is here so that a rule added there is not
                    // bypassed by a name this function composed itself.
                    if (!FSensorExportUtils::IsSafePathName(Candidate) || !ReadsBackAsWritten(Candidate))
                    {
                        return Refuse(FString::Printf(
                            TEXT("'%s' is already the name actor '%s' is exported under (names compare without case), "
                                 "and the next name in line, '%s', is not a name that can be given (not a safe folder "
                                 "name, or the tag reader would not read it back as written), so actor '%s' gets none"),
                            *Name, *HolderOfName->GetPathName(), *Candidate, *Actor->GetName()));
                    }
                    if (!HeldBy.Contains(Candidate))
                    {
                        Assigned = Candidate;
                        break;
                    }
                }
            }
        }
    }

    // 3. Has the plugin already written this actor under the name it has? In EVERY game world,
    // whether or not the actor has begun play: the recorder, a segmentation sensor and the thermal
    // binding read actors that have not begun play yet — a session a placed recorder starts in
    // its own BeginPlay discovers the actors whose turn has not come, and an actor whose deferred
    // spawn is held while a session starts (or the world is rescanned) is read then.
    // NOTE: a deferred spawn held across a TICK is not read by that tick at the engine's default:
    // UWorld::OnActorSpawned waits for FinishSpawning (`s.DelayOnActorSpawnedUntilFinishedSpawning`,
    // true since UE 5.6). With that variable off it is, and the test covers both.
    // Not when the name to assign IS the name written, exactly: that is a respelling of the tag
    // (`RS_Name=Rover` to `RS_Name:Rover`), not a rename — the HELD name for (i), the actor's export
    // name for (ii).
    // Tests: RealisticSensors.ActorNames.SetRsName.ReadByTheSessionBeforeItBeganPlay,
    // .SensorHostBetweenSessionsAndRespelled.
    const FString CurrentName = ExportNameOf(Actor, FSensorExportUtils::ReadRsNameTags(Actor, ERsNameTagRead::Decision));
    const bool bRename = !CurrentName.Equals(Assigned, ESearchCase::CaseSensitive);
    USensorWorldSubsystem* Recorder = World ? World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    const bool bBegunPlay = Actor->HasActorBegunPlay() || Actor->IsActorBeginningPlay();
    if (World && World->IsGameWorld())
    {
        // (i) A running World or Controller session has written the actor under another name (S9 of the
        // name registry: a name is locked while a session holds it, by every route that changes RS_Name).
        // A Manual sensor's host is not locked. Compared EXACTLY: a change of case is a change in the files.
        // Compared with the HELD name, not the tags' — ONE rule with set_actor_tags: after a direct tag edit
        // away from the held name, the edited name is refused and the held name is given back.
        // Tests: RealisticSensors.Names.Lock.SetRsNameRefusedWhileHeld, .ManualHostIsNotLocked.
        const FRsNameLedger* Ledger = FRsNameRegistry::LedgerOf(World);
        const FRsNameLedgerEntry* Held = Ledger ? Ledger->FindHeldEntry(Actor) : nullptr;
        if (Held && !Held->Name.Equals(Assigned, ESearchCase::CaseSensitive))
        {
            return Refuse(DescribeHeldRename(Actor, *Held));
        }
    }
    if (World && World->IsGameWorld() && bRename)
    {
        // (ii) A thermal level is keyed by the name, and does not follow a rename.
        FString ThermalKey;
        if (FindThermalLevelUnderAnotherKey(Actor, Assigned, ThermalKey))
        {
            return Refuse(FString::Printf(
                TEXT("actor '%s' already has a thermal level under the key '%s', and a level does not follow a "
                     "rename: a new one would start cold under '%s' and the old one stay registered. Name the actor "
                     "before a thermal sensor reads it"),
                *Actor->GetName(), *ThermalKey, *Assigned));
        }
    }

    // 4. Already exactly that: nothing to change, nothing dirtied (and nothing said: a second
    // call that finds the numbered name the first one gave is this).
    OutAssignedName = Assigned;
    if (CarriesExactlyThisName(Actor, Assigned))
    {
        return true;
    }

    StampRsNameUnchecked(Actor, Assigned);

    // A numbered name was GIVEN — the actor's name changed to it: say which name was asked, who
    // has it, and what was given. The caller asked for one name and its actor is exported under
    // another. (Not when the tag of an actor that already had that name was only respelled.)
    // Test: RealisticSensors.ActorNames.SetRsName.MakeUnique.
    if (HolderOfName && bRename && !Assigned.Equals(Name, ESearchCase::CaseSensitive))
    {
        UE_LOG(LogRealisticSensors, Log,
            TEXT("SetRsName: '%s' was asked for actor '%s' and is the name actor '%s' is exported under; Make Unique "
                 "gave '%s' (the number follows the order of the calls)"),
            *Name, *Actor->GetName(), *HolderOfName->GetPathName(), *Assigned);
    }

    // The tags of a live actor changed: the recorder and the sensors reconcile, exactly as after
    // the `set_actor_tags` RPC. Only once the actor has begun play (or is beginning it): before
    // that its own sensors and thermal components have not registered, and the plugin reads its
    // tags when they do.
    // Test: RealisticSensors.ActorNames.SetRsName.SetAfterSpawnIsTheSessionsName.
    if (World && World->IsGameWorld() && bBegunPlay && Recorder)
    {
        Recorder->NotifyActorMutated(Actor);
    }
    return true;
}

// ============================================================================
// Console
// ============================================================================

void FRsActorNames::PrintAudit(const FRsActorNameAudit& Audit, FOutputDevice& Ar, int32 MaxRows)
{
    // Test: RealisticSensors.ActorNames.ConsoleCommands.
    if (!Audit.Error.IsEmpty())
    {
        Ar.Logf(ELogVerbosity::Error, TEXT("[ActorNames] refused: %s"), *Audit.Error);
        return;
    }

    int32 SpawnedRows = 0;
    for (const FRsActorNameRow& Row : Audit.Rows) { SpawnedRows += Row.bSpawned ? 1 : 0; }
    FString Spawned;
    if (SpawnedRows > 0)
    {
        Spawned = FString::Printf(TEXT(" (%d of them spawned at runtime)"), SpawnedRows);
    }
    Ar.Logf(ELogVerbosity::Display,
        TEXT("[ActorNames] scope %s (%s): %d of %d actors in scope%s. untagged %d, refused %d, multi %d, "
             "shared %d (and %d sharing it with no clash), stale %d%s; %d that no saved tag can name. "
             "Plan%s: stamp %d, blocked %d"),
        *Audit.Scope.ToString(),
        Audit.ScopeSource == ERsActorNameScopeSource::Argument    ? TEXT("the argument")
        : Audit.ScopeSource == ERsActorNameScopeSource::LevelMark ? TEXT("the level's mark")
                                                                  : TEXT("the default"),
        Audit.Rows.Num(), Audit.ActorsInWorld, *Spawned,
        Audit.NumUntagged, Audit.NumRefused, Audit.NumMulti, Audit.NumShared, Audit.NumSharedWithUnexported, Audit.NumStale,
        Audit.bLabels ? TEXT("") : TEXT(" (not judged: no label outside an editor build)"),
        Audit.NumUnnameable,
        !Audit.bPlanned ? TEXT(" (none: a plan is made in the editor, on a level that is not playing)")
            : Audit.bRestamp ? TEXT(" (restamp)") : TEXT(""),
        Audit.NumStamp, Audit.NumBlocked);
    // Test: RealisticSensors.Names.Audit.SaysPlayTimeSensorsAreJudgedAtTheEnd.
    Ar.Logf(ELogVerbosity::Display, TEXT("[ActorNames] %s"), JudgedAtEndText);
    // The kind that is not the level's problem (IsPlayWorldOnly): its own line, so a verdict of
    // "clean" beside listed untagged rows reads as what it is.
    // Test: RealisticSensors.ActorNames.PlayWorldOnly.KindIsNotAProblem.
    if (Audit.NumPlayWorldOnly > 0)
    {
        Ar.Logf(ELogVerbosity::Display,
            TEXT("[ActorNames] %d actor(s) that no saved tag can name are named in the play world or not at all; a "
                 "recording judges them (every write of a World or Controller session or a Manual sensor goes into the "
                 "world's ledger of names, the end-of-render report lists one written unnamed, and render_api's "
                 "`refuse` fails a render at its end on it), not this check: they do not make the verdict problems"),
            Audit.NumPlayWorldOnly);
    }
    // A name shared with no clash (bSharedWithUnexported): not a problem, and said as a Warning, in
    // the recorder's words for the same pair (its not-held sharer).
    // Test: RealisticSensors.ActorNames.SharedWithUnexported.IsNotAProblem.
    if (Audit.NumSharedWithUnexported > 0)
    {
        Ar.Logf(ELogVerbosity::Warning,
            TEXT("[ActorNames] %d actor(s) share their name with no clash: no two actors under each such name are "
                 "written in ONE namespace by writers that clash (a sharer only another namespace or only a play-time "
                 "route reaches, an actor beside a tracker, or a thermal-level key is not a clash), so the records of a "
                 "namespace carry it once and the data is correct; but a by-name lookup (find_sensor host_name, "
                 "find_actors rs_name) cannot tell them apart. Not a problem: they do not make the verdict problems. "
                 "Give each its own RS_Name"),
            Audit.NumSharedWithUnexported);
    }

    // Test: RealisticSensors.ActorNames.NotLoadedIsNeverClean.
    // Only for what is NOT LOADED: a dropped sublevel has its own line below, and a level whose
    // only trouble is that one is not told "0 sublevels and 0 actors are not loaded".
    bool bSayNotLoaded = Audit.NotLoadedSublevels + Audit.NotLoadedActors > 0;
    if (bSayNotLoaded)
    {
        Ar.Logf(ELogVerbosity::Warning,
            TEXT("[ActorNames] NOT LOADED: %d streaming sublevel(s) and %d actor(s) of this level are on disk and not "
                 "loaded in this editor session (actors outside the loaded regions, and actors of data layers that "
                 "are not loaded in the editor). Their names are not compared, so this is not the whole level and it "
                 "cannot be called clean. The complete check loads all of it: UnrealEditor-Cmd.exe <project> "
                 "-run=RsActorNames -Map=<the level's package name> -Mode=check"),
            Audit.NotLoadedSublevels, Audit.NotLoadedActors);
    }
    if (Audit.DroppedSublevels.Num() > 0)
    {
        Ar.Logf(ELogVerbosity::Warning,
            TEXT("[ActorNames] MISSING: the level lists %d streaming sublevel(s) whose map file was not on disk when the "
                 "level was opened (%s). The editor dropped them from the level: their actors are not here, and "
                 "saving the level now would write it without them"),
            Audit.DroppedSublevels.Num(), *FString::Join(Audit.DroppedSublevels, TEXT(", ")));
    }

    int32 Printed = 0;
    int32 Listable = 0;
    for (const FRsActorNameRow& Row : Audit.Rows)
    {
        // `stale` is listed even where the caller allowed it: allowed is not absent. A row named in
        // the play world or not at all is listed too, one only a play-time route reaches that carries
        // a naming problem, and one that shares its name with no clash: each is a kind of its own,
        // not nothing.
        const bool bPlayTimeNaming = Row.bPlayTimeOnlyRoute && (Row.bUntagged || Row.bRefused || Row.bMulti || Row.bStale);
        if (!Row.HasProblem(/*bAllowStale*/ false) && !Row.IsPlayWorldOnly() && !bPlayTimeNaming
            && !Row.bSharedWithUnexported && Row.Plan == ERsActorNamePlan::None)
        {
            continue;
        }
        ++Listable;
        if (Printed >= MaxRows)
        {
            continue;
        }
        ++Printed;

        TArray<FString> Problems;
        AddProblems(Row, Problems);
        FString Line = FString::Printf(TEXT("'%s' exported as '%s'"), *Row.Path, *Row.ExportName);
        if (Row.bSpawned)
        {
            Line += TEXT(", spawned at runtime");
        }
        else if (Audit.bLabels)
        {
            Line += FString::Printf(TEXT(", label '%s'"), *Row.Label);
        }
        if (Problems.Num() > 0)
        {
            Line += FString::Printf(TEXT(": %s"), *FString::Join(Problems, TEXT(", ")));
        }
        if (Row.bShared || Row.bSharedWithUnexported)
        {
            Line += FString::Printf(TEXT(" (with '%s'"), *Row.SharedWith[0]);
            if (Row.SharedWithCount > 1)
            {
                Line += FString::Printf(TEXT(" and %d more"), Row.SharedWithCount - 1);
            }
            Line += TEXT(")");
        }
        if (Row.bSharedWithUnexported)
        {
            Line += TEXT(" - shares its name, and no two under it are written in one namespace by writers that clash: "
                         "a by-name lookup is ambiguous, not a problem");
        }
        if (Row.bUnnameable)
        {
            Line += FString::Printf(TEXT(" [no saved tag names it: %s]"), *Row.UnnameableReason);
        }
        // ONE suffix: a row both named in the play world or not at all and reached only by a play-time
        // route says the first — it is the remedy's kind (only the play world can name it, whoever
        // writes it), and both are judged at the end.
        if (Row.IsPlayWorldOnly())
        {
            Line += TEXT(" - named in the play world or not at all; a recording judges it, not this check");
        }
        else if (Row.bPlayTimeOnlyRoute)
        {
            Line += TEXT(" - play-time route only: judged at the end");
        }
        if (Row.Plan == ERsActorNamePlan::Stamp)
        {
            Line += FString::Printf(TEXT(" -> stamp RS_Name:%s"), *Row.StampValue);
        }
        else if (Row.Plan == ERsActorNamePlan::Blocked)
        {
            Line += FString::Printf(TEXT(" -> BLOCKED: %s"), *Row.BlockedReason);
        }
        Ar.Logf(ELogVerbosity::Display, TEXT("[ActorNames]   %s"), *Line);
    }
    if (Listable > Printed)
    {
        Ar.Logf(ELogVerbosity::Display, TEXT("[ActorNames]   %d more"), Listable - Printed);
    }
}

namespace
{
    /** `[scope] [restamp] [allowstale]`, in any order: a word that is not a flag this command
     *  takes is the scope, and there is one scope. */
    bool ParseConsoleArgs(const TArray<FString>& Args, bool bTakesRestamp, bool bTakesAllowStale,
                          FString& OutScope, bool& bOutRestamp, bool& bOutAllowStale, FString& OutError)
    {
        OutScope.Reset();
        bOutRestamp = false;
        bOutAllowStale = false;
        for (const FString& Arg : Args)
        {
            if (bTakesRestamp && Arg.Equals(TEXT("restamp"), ESearchCase::IgnoreCase))
            {
                bOutRestamp = true;
            }
            else if (bTakesAllowStale && Arg.Equals(TEXT("allowstale"), ESearchCase::IgnoreCase))
            {
                bOutAllowStale = true;
            }
            else if (OutScope.IsEmpty())
            {
                OutScope = Arg;
            }
            else
            {
                OutError = FString::Printf(TEXT("'%s' and '%s': one scope, please"), *OutScope, *Arg);
                return false;
            }
        }
        return true;
    }

    // `rs.ActorNames.Check [scope] [allowstale]` — every build. The scope: the argument, else the
    // level's mark, else exported. The LAST line is the verdict, whatever happened — a refused
    // audit and an argument list that does not parse included.
    // Test (all four commands): RealisticSensors.ActorNames.ConsoleCommands.
    static FAutoConsoleCommandWithWorldArgsAndOutputDevice CCmdActorNamesCheck(
        TEXT("rs.ActorNames.Check"),
        TEXT("RS ADR-0024: list the actors of this world that are not named by an RS_Name tag matching their label "
             "(untagged, refused, multi, shared, stale) and end with one line: clean, problems, incomplete or refused. "
             "Listed and NOT a problem: a child actor named in the play world or not at all, an actor only a sensor "
             "that exists during play writes, and a name shared with no clash - no two actors under it written in ONE "
             "namespace by writers that clash (a by-name lookup is ambiguous; the data is correct). "
             "Changes nothing. Args: [scope] [allowstale]. scope = exported (actors a writer might write: a "
             "sensor host, an RS_Track actor, a property tracker, an actor a segmentation sensor labels - RS_Seg= or "
             "the prefix of a segmentation sensor of this world - and a mesh actor with a thermal tag - RS_Thermal= "
             "or the prefix of a Stencil-mode thermal sensor of this world) | "
             "all (the actors the Outliner lists; editor) | selection (editor) | class:<ClassName>; none = exported, "
             "as the level's mark (RS_ActorNames=exported on its WorldSettings) or by default. allowstale: a name "
             "that differs from the label is not a problem. In a game world actors spawned at runtime are listed "
             "too. Outside an editor build there is no label: stale is not judged. It sees what this session has "
             "LOADED: in the editor, a sublevel or a partitioned level's actors that are not loaded are counted and "
             "the verdict is then not clean. The whole level on disk: -run=RsActorNames -Map=<map> -Mode=check."),
        FConsoleCommandWithWorldArgsAndOutputDeviceDelegate::CreateLambda(
            [](const TArray<FString>& Args, UWorld* World, FOutputDevice& Ar)
            {
                FString Scope, ParseError;
                bool bRestamp = false, bAllowStale = false;
                if (!ParseConsoleArgs(Args, /*bTakesRestamp*/ false, /*bTakesAllowStale*/ true, Scope, bRestamp, bAllowStale, ParseError))
                {
                    Ar.Logf(ELogVerbosity::Error, TEXT("[ActorNames] %s"), *ParseError);
                    Ar.Logf(ELogVerbosity::Warning, TEXT("[ActorNames] refused"));
                    return;
                }
                const FRsActorNameAudit Audit = FRsActorNames::AuditWorld(World, Scope, /*bRestamp*/ false, bAllowStale);
                FRsActorNames::PrintAudit(Audit, Ar);
                Ar.Logf(Audit.IsClean() ? ELogVerbosity::Display : ELogVerbosity::Warning, TEXT("[ActorNames] %s"), Audit.GetVerdict());
            }));

#if WITH_EDITOR
    // `rs.ActorNames.Preview [scope] [restamp]` — what a Tag would do; changes nothing.
    static FAutoConsoleCommandWithWorldArgsAndOutputDevice CCmdActorNamesPreview(
        TEXT("rs.ActorNames.Preview"),
        TEXT("RS ADR-0024: what rs.ActorNames.Tag would do in this world, changing nothing: each actor it would "
             "stamp with RS_Name:<its label, path-sanitized>, and each it would not (blocked: the value would name "
             "two actors; no saved tag can name it: a child actor, a level instance's actor). Args: [scope] "
             "[restamp]. scope as rs.ActorNames.Check. restamp: also rewrite a name that is stale, refused or "
             "carried by more than one tag; without it only untagged actors are stamped. Editor builds only; in a "
             "game world (PIE) it plans nothing."),
        FConsoleCommandWithWorldArgsAndOutputDeviceDelegate::CreateLambda(
            [](const TArray<FString>& Args, UWorld* World, FOutputDevice& Ar)
            {
                FString Scope, ParseError;
                bool bRestamp = false, bAllowStale = false;
                if (!ParseConsoleArgs(Args, /*bTakesRestamp*/ true, /*bTakesAllowStale*/ false, Scope, bRestamp, bAllowStale, ParseError))
                {
                    Ar.Logf(ELogVerbosity::Error, TEXT("[ActorNames] %s"), *ParseError);
                    return;
                }
                FRsActorNames::PrintAudit(FRsActorNames::AuditWorld(World, Scope, bRestamp), Ar);
            }));

    // `rs.ActorNames.Tag [scope] [restamp]` — apply the plan; scope exported also marks the level.
    static FAutoConsoleCommandWithWorldArgsAndOutputDevice CCmdActorNamesTag(
        TEXT("rs.ActorNames.Tag"),
        TEXT("RS ADR-0024: stamp RS_Name:<label, path-sanitized> on the actors of this world that rs.ActorNames.Preview "
             "lists as stamp. With scope exported (the default) it also marks the level (RS_ActorNames=exported on "
             "its WorldSettings) so every recording session checks it; any other scope leaves the mark as it is. "
             "Args: [scope] [restamp], as rs.ActorNames.Preview. One undo step. It does NOT save: save the level "
             "and its actor files to keep the tags. Refused in a game world (PIE), and when part of the level is "
             "not loaded or a sublevel's map file is missing (load all of the level first; the plugin's "
             "Content/Python/tag_actor_names.py loads, tags and saves). Editor builds only."),
        FConsoleCommandWithWorldArgsAndOutputDeviceDelegate::CreateLambda(
            [](const TArray<FString>& Args, UWorld* World, FOutputDevice& Ar)
            {
                FString Scope, ParseError;
                bool bRestamp = false, bAllowStale = false;
                if (!ParseConsoleArgs(Args, /*bTakesRestamp*/ true, /*bTakesAllowStale*/ false, Scope, bRestamp, bAllowStale, ParseError))
                {
                    Ar.Logf(ELogVerbosity::Error, TEXT("[ActorNames] %s"), *ParseError);
                    return;
                }
                const FRsActorNameTagResult Result = FRsActorNames::TagWorld(World, Scope, bRestamp);
                if (!Result.Refusal.IsEmpty())
                {
                    Ar.Logf(ELogVerbosity::Error, TEXT("[ActorNames] refused: %s"), *Result.Refusal);
                    return;
                }
                // What was planned, as it stood before the stamps: the rows it stamped, and the
                // ones it left (blocked, or no saved tag can name them).
                FRsActorNames::PrintAudit(Result.Audit, Ar);
                const TCHAR* Mark = Result.bMarkWritten ? TEXT("; the level is now marked RS_ActorNames=exported")
                    : Result.Audit.Scope.Kind == ERsActorNameScopeKind::Exported ? TEXT("; the level carried its mark already")
                                                                                 : TEXT("; the level's mark is as it was (only scope exported writes it)");
                if (Result.PackagesTouched.Num() == 0)
                {
                    Ar.Logf(ELogVerbosity::Display, TEXT("[ActorNames] %d actor(s) tagged%s. Nothing changed: nothing to save"),
                        Result.NumTagged, Mark);
                    return;
                }
                Ar.Logf(ELogVerbosity::Display,
                    TEXT("[ActorNames] %d actor(s) tagged%s. NOT SAVED: save the level and its actor files to keep "
                         "this (%d package(s): %s)"),
                    Result.NumTagged, Mark, Result.PackagesTouched.Num(), *FString::Join(Result.PackagesTouched, TEXT(", ")));
            }));

    // `rs.ActorNames.Unmark` — take the level's mark away: the level no longer declares its naming.
    static FAutoConsoleCommandWithWorldArgsAndOutputDevice CCmdActorNamesUnmark(
        TEXT("rs.ActorNames.Unmark"),
        TEXT("RS ADR-0024: remove the level's mark (the RS_ActorNames tag on its WorldSettings, whatever its value), "
             "so recording sessions no longer check the level's actor names. No actor's tags change. One undo step. "
             "It does NOT save: save the level to keep it. Refused in a game world (PIE). Editor builds only."),
        FConsoleCommandWithWorldArgsAndOutputDeviceDelegate::CreateLambda(
            [](const TArray<FString>& Args, UWorld* World, FOutputDevice& Ar)
            {
                const FRsActorNameUnmarkResult Result = FRsActorNames::UnmarkWorld(World);
                if (!Result.Refusal.IsEmpty())
                {
                    Ar.Logf(ELogVerbosity::Error, TEXT("[ActorNames] refused: %s"), *Result.Refusal);
                }
                else if (!Result.bRemoved)
                {
                    Ar.Logf(ELogVerbosity::Display, TEXT("[ActorNames] the level carries no mark: nothing changed"));
                }
                else
                {
                    Ar.Logf(ELogVerbosity::Display,
                        TEXT("[ActorNames] the level's mark is removed. NOT SAVED: save the level to keep this (%s)"),
                        *FString::Join(Result.PackagesTouched, TEXT(", ")));
                }
            }));
#endif // WITH_EDITOR
}

#undef LOCTEXT_NAMESPACE
