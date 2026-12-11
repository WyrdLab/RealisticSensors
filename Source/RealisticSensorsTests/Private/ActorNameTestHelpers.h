// Helpers the actor-name test files share: a transient game level, a transient editor level and their
// actors, a Manual recording session and its TrackedActors frame 0, a thermal rig, a segmentation
// sensor, a sink that keeps the records it is given, the name-addressed test sinks, and the log captures with
// the texts they quote.
#pragma once

#include "CoreMinimal.h"
#include "CameraSensors/Segmentation/SemanticSegmentationSensor.h"
#include "CameraSensors/Segmentation/ThermalSensor.h"
#include "Components/SceneComponent.h"
#include "Control/SensorWorldSubsystem.h"
#include "Core/RsNameLedger.h"
#include "Core/LogCategories.h"
#include "Core/SensorCoreTypes.h"
#include "Core/SensorInterfaceUtils.h"
#include "Core/SensorSink.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "GameFramework/Actor.h"
#include "GameFramework/WorldSettings.h"
#include "HAL/FileManager.h"
#include "Misc/FileHelper.h"
#include "Misc/OutputDeviceRedirector.h"
#include "Misc/Paths.h"
#include "Misc/ScopeLock.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "UObject/Package.h"
#include "TestWorldHelpers.h"

namespace RsNameTestHelpers
{
    /** The text of the session-start Warning about a marked level, and of no other line. */
    inline constexpr const TCHAR* MarkedLevelText = TEXT("this level is marked");
    /** The text of the Warning for a mark that is not the one mark. */
    inline constexpr const TCHAR* NotAuditedText = TEXT("actor names are NOT audited");
    /** The text of the Warning for ONE unnamed actor created at runtime that a session of a marked
     *  level takes in (USensorWorldSubsystem::NoteUnnamedArrival), and of no other line. */
    inline constexpr const TCHAR* LateUnnamedText = TEXT("was created at runtime and is exported under");
    /** The text of the one line after those Warnings reached their cap. */
    inline constexpr const TCHAR* LateCapText = TEXT("Further ones are NOT logged one by one in this session");

    /** Every log line that contains one of the needles while in scope, whatever its verbosity. */
    struct FLineCapture : public FOutputDevice
    {
        explicit FLineCapture(std::initializer_list<const TCHAR*> InNeedles) : Needles(InNeedles) { GLog->AddOutputDevice(this); }
        virtual ~FLineCapture() override { GLog->RemoveOutputDevice(this); }
        virtual bool CanBeUsedOnMultipleThreads() const override { return true; }
        virtual void Serialize(const TCHAR* V, ELogVerbosity::Type Verbosity, const FName& Category) override
        {
            for (const TCHAR* Needle : Needles)
            {
                if (FCString::Strstr(V, Needle))
                {
                    FScopeLock Guard(&Lock);
                    Lines.Add(V);
                    return;
                }
            }
        }
        TArray<const TCHAR*> Needles;
        FCriticalSection Lock;
        TArray<FString> Lines;
    };

    /** Every Warning and Error the plugin logs (LogRealisticSensors) while in scope: what a run
     *  that fails on a Warning would fail on. */
    struct FLoudCapture : public FOutputDevice
    {
        FLoudCapture() { GLog->AddOutputDevice(this); }
        virtual ~FLoudCapture() override { GLog->RemoveOutputDevice(this); }
        virtual bool CanBeUsedOnMultipleThreads() const override { return true; }
        virtual void Serialize(const TCHAR* V, ELogVerbosity::Type Verbosity, const FName& Category) override
        {
            if ((Verbosity & ELogVerbosity::VerbosityMask) <= ELogVerbosity::Warning && Category == LogRealisticSensors.GetCategoryName())
            {
                FScopeLock Guard(&Lock);
                Lines.Add(V);
            }
        }
        FCriticalSection Lock;
        TArray<FString> Lines;
    };

    /** A transient GAME level. An actor spawned BEFORE InitializeForPlay is one the level holds
     *  when it is initialized for play — a PLACED actor, as one loaded from a map is; an actor
     *  spawned after it is spawned at runtime. After BeginPlay every actor has begun play and a
     *  later spawn begins play before SpawnActor returns, as in a running game. */
    struct FGameLevel
    {
        UWorld* World = nullptr;

        FGameLevel()
        {
            FWorldContext& Context = GEngine->CreateNewWorldContext(EWorldType::Game);
            World = UWorld::CreateWorld(EWorldType::Game, /*bInformEngineOfWorld*/ false);
            Context.SetCurrentWorld(World);
        }

        void InitializeForPlay() { World->InitializeActorsForPlay(FURL(), /*bResetTime*/ true); }

        /** The actors begin play (their components first), and the world has begun play. Not
         *  UWorld::BeginPlay: that also starts the world subsystems' own play (servers, auto-start). */
        void BeginPlay() { World->GetWorldSettings()->NotifyBeginPlay(); }

        /** The world ends as the engine ends one: tearing down FIRST, then every actor's EndPlay. A
         *  subsystem that spawns on an actor's EndPlay then refuses by its own bIsTearingDown check (Mass's
         *  SpawnVisualizer does; SpawnActor refuses too) instead of handing the actor loop a new actor each turn — Mass's
         *  representation subsystem respawns its visualizer on EndPlay, so in a Tempo project the old
         *  order (EndPlay, then tearing down) never left the loop.
         *  Ref: UWorld::EndPlay, Engine/Source/Runtime/Engine/Private/World.cpp:6189-6213 (UE 5.8.3) —
         *  BeginTearingDown, then RouteEndPlay over FActorIterator, then SetBegunPlay(false); it is what
         *  UEditorEngine::TeardownPlaySession (PlayLevel.cpp:725, 897) and UEngine::LoadMap
         *  (UnrealEngine.cpp:16259) end a world with, before CleanupWorld.
         *  NOTE: not UWorld::EndPlay itself — it also runs the world subsystems' OnWorldEndPlay, and
         *  BeginPlay above never started their play. This ends what BeginPlay began (NotifyBeginPlay:
         *  the actors' play and the world's begun-play flag), in UWorld::EndPlay's order. */
        ~FGameLevel()
        {
            if (!World->bIsTearingDown) { World->BeginTearingDown(); }
            if (World->HasBegunPlay())
            {
                for (FActorIterator It(World); It; ++It) { It->RouteEndPlay(EEndPlayReason::EndPlayInEditor); }
                World->SetBegunPlay(false);
            }
            World->DestroyWorld(false);
            GEngine->DestroyWorldContext(World);
            RealisticSensorsTests::FreeDestroyedTestWorlds();
        }
    };

    /** A transient level as the EDITOR holds one — not a game world, so it is what a Tag is run
     *  on: actors have labels, Modify() dirties the package, nothing is initialized for play. */
    struct FEditorLevel
    {
        UWorld* World = nullptr;

        FEditorLevel()
        {
            FWorldContext& Context = GEngine->CreateNewWorldContext(EWorldType::EditorPreview);
            World = UWorld::CreateWorld(EWorldType::EditorPreview, /*bInformEngineOfWorld*/ false);
            Context.SetCurrentWorld(World);
        }

        ~FEditorLevel()
        {
            // The package of a test level is not something to save.
            World->GetPackage()->SetDirtyFlag(false);
            World->DestroyWorld(false);
            GEngine->DestroyWorldContext(World);
            RealisticSensorsTests::FreeDestroyedTestWorlds();
        }
    };

    /** An actor with a movable root. Label: its Outliner label, or null for the engine's default.
     *  Tags: whole tags, in order. */
    template <typename ActorType = AActor>
    ActorType* SpawnActor(UWorld* World, const TCHAR* Name, const TCHAR* Label, std::initializer_list<const TCHAR*> Tags = {})
    {
        FActorSpawnParameters P;
        P.Name = FName(Name);
        ActorType* A = World->SpawnActor<ActorType>(ActorType::StaticClass(), FTransform::Identity, P);
        if (!A->GetRootComponent())
        {
            USceneComponent* Root = NewObject<USceneComponent>(A, TEXT("Root"));
            Root->SetMobility(EComponentMobility::Movable);
            A->SetRootComponent(Root);
            A->AddInstanceComponent(Root);
            Root->RegisterComponent();
        }
        if (Label) { A->SetActorLabel(Label, /*bMarkDirty*/ false); }
        for (const TCHAR* Tag : Tags) { A->Tags.Add(FName(Tag)); }
        return A;
    }

    /** Is A held — written by a RUNNING session (the world's name ledger, S9) — under a name other than
     *  Name, compared with case? What the rename lock refuses by, asked of a test's actor. */
    inline bool HeldUnderAnother(const USensorWorldSubsystem* WS, const AActor* A, const FString& Name)
    {
        FString Held;
        return WS->GetNameLedger().IsHeldByRunningSession(A, &Held) && !Held.Equals(Name, ESearchCase::CaseSensitive);
    }

    /** The world's actor-name report as the recording replies carry it (`actor_names`): since the
     *  current session's begin, or the last one's with none running. */
    inline TSharedRef<FJsonObject> SessionReportOf(const USensorWorldSubsystem* WS)
    {
        return FRsNameReport::Build(WS->GetNameLedger(), WS->GetWorld(),
            WS->GetNameLedger().GetSessionBeganSeq(WS->GetCaptureDriver().GetLastSessionKey()));
    }

    /** The text of the name ledger's clash Error (FRsNameLedger::Note), and of no other line. */
    inline constexpr const TCHAR* ClashText = TEXT("are both written under the name");

    inline TSharedPtr<FJsonObject> ParseJson(const FString& Json)
    {
        TSharedPtr<FJsonObject> Root;
        FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Json), Root);
        return Root;
    }

    inline FString SessionDir(const TCHAR* Session)
    {
        return FPaths::Combine(FSensorInterfaceUtils::ResolveOutputPath(TEXT("RealisticSensorsTests")), Session);
    }

    inline void DeleteSession(const TCHAR* Session)
    {
        IFileManager::Get().DeleteDirectory(*SessionDir(Session), /*RequireExists*/ false, /*Tree*/ true);
    }

    inline bool StartManual(USensorWorldSubsystem* WS, const TCHAR* Session)
    {
        DeleteSession(Session);
        return WS->StartRecording(ERSRecordingMode::Manual, 0.1f, Session, TEXT("RealisticSensorsTests"));
    }

    /** The `name` of every record in a session's TrackedActors frame 0, sorted. */
    inline TArray<FString> TrackedNamesOfFrame0(const TCHAR* Session)
    {
        TArray<FString> Names;
        FString Json;
        const TArray<TSharedPtr<FJsonValue>>* Actors = nullptr;
        if (FFileHelper::LoadFileToString(Json, *(SessionDir(Session) / TEXT("TrackedActors") / TEXT("000000.json"))))
        {
            const TSharedPtr<FJsonObject> Root = ParseJson(Json);
            if (Root.IsValid() && Root->TryGetArrayField(TEXT("actors"), Actors))
            {
                for (const TSharedPtr<FJsonValue>& V : *Actors) { Names.Add(V->AsObject()->GetStringField(TEXT("name"))); }
            }
        }
        Names.Sort();
        return Names;
    }

    /** A thermal sensor on a rig of its own, not registered with any owner. */
    inline UThermalSensor* MakeThermalRig(UWorld* World, const TCHAR* RigName, ESensorControlMode Mode, EThermalSourceMode Source)
    {
        AActor* Rig = SpawnActor(World, RigName, RigName, { *FString::Printf(TEXT("RS_Name:%s"), RigName) });
        UThermalSensor* Thermal = NewObject<UThermalSensor>(Rig, TEXT("Thermal"));
        Thermal->GetCommonSettings().ControlMode = Mode;
        Thermal->Config.SourceMode = Source;
        Rig->AddInstanceComponent(Thermal);
        Thermal->RegisterComponent();
        return Thermal;
    }

    /** The label tag prefix an editor level's audit reads (the recorder's class default: a world has one prefix,
     *  RS ADR-0051), set for the scope and put back at its end. */
    struct FScopedWorldLabelPrefix
    {
        FString Saved;
        explicit FScopedWorldLabelPrefix(const TCHAR* Prefix)
        {
            USensorWorldSubsystem* Default = GetMutableDefault<USensorWorldSubsystem>();
            Saved = Default->LabelTagPrefix;
            Default->LabelTagPrefix = Prefix;
        }
        ~FScopedWorldLabelPrefix() { GetMutableDefault<USensorWorldSubsystem>()->LabelTagPrefix = Saved; }
    };

    /** A segmentation sensor on Host, instance output on, auto-tracking off (registration alone
     *  takes a labelled actor in), 64x64. Not registered with any owner. */
    inline USemanticSegmentationSensor* MakeSegSensor(AActor* Host, ESensorControlMode Mode, const TCHAR* Name = TEXT("Seg"))
    {
        USemanticSegmentationSensor* Seg = NewObject<USemanticSegmentationSensor>(Host, FName(Name));
        Seg->GetCommonSettings().ControlMode = Mode;
        Seg->Config.bEnableInstanceOutput = true;
        Seg->Config.bAutoTrackInstances = false;
        Seg->ImageWidth = 64;
        Seg->ImageHeight = 64;
        Host->AddInstanceComponent(Seg);
        Seg->RegisterComponent();
        return Seg;
    }

    /** Keeps every record it is given. Addresses records by path, as the file sink does (no export-name
     *  address): the claims judge a sensor's folder only. */
    class FRecordKeepingSink : public ISensorSink
    {
    public:
        explicit FRecordKeepingSink(FName InName) : Name(InName) {}
        virtual FName GetSinkName() const override { return Name; }
        virtual FString GetExportNameAddress(const FString& HostName, const FString& SensorName) const override { return FString(); }
        virtual bool Consume(const FSensorOutputRecord& Record) override { Records.Add(Record); return true; }
        FName Name;
        TArray<FSensorOutputRecord> Records;
    };

    /** An FRecordKeepingSink registered under Name while in scope. */
    struct FScopedRecordKeepingSink
    {
        TSharedRef<FRecordKeepingSink, ESPMode::ThreadSafe> Sink;
        FName Name;
        explicit FScopedRecordKeepingSink(const TCHAR* InName)
            : Sink(MakeShared<FRecordKeepingSink, ESPMode::ThreadSafe>(FName(InName))), Name(InName)
        {
            TSharedRef<FRecordKeepingSink, ESPMode::ThreadSafe> Shared = Sink;
            FSensorSinkRegistry::Get().Register(Name, [Shared]() -> FSensorSinkRef { return Shared; });
        }
        ~FScopedRecordKeepingSink() { FSensorSinkRegistry::Get().Unregister(Name); }
        FRecordKeepingSink* operator->() const { return &Sink.Get(); }
    };

    /** A sink that accepts everything and writes nothing. It does not say how it addresses
     *  records, so it is name-addressed (ISensorSink's default) — unless bSpellsLikeATopic, when it
     *  spells every character outside [A-Za-z0-9_] as '_', as a topic token is spelled. */
    class FNameAddressedSink : public ISensorSink
    {
    public:
        FNameAddressedSink(FName InName, bool bInSpellsLikeATopic) : Name(InName), bSpellsLikeATopic(bInSpellsLikeATopic) {}

        virtual FName GetSinkName() const override { return Name; }
        virtual bool Consume(const FSensorOutputRecord& Record) override { return true; }
        virtual FString GetExportNameAddress(const FString& HostName, const FString& SensorName) const override
        {
            if (!bSpellsLikeATopic)
            {
                return ISensorSink::GetExportNameAddress(HostName, SensorName);
            }
            auto Token = [](const FString& In)
            {
                FString Out = In;
                for (TCHAR& C : Out) { if (!FChar::IsAlnum(C)) { C = TEXT('_'); } }
                return Out;
            };
            return TEXT("/topic/") + Token(HostName) + TEXT("/") + Token(SensorName);
        }

        FName Name;
        bool bSpellsLikeATopic;
    };

    struct FScopedNameAddressedSink
    {
        FName Name;
        explicit FScopedNameAddressedSink(const TCHAR* InName, bool bSpellsLikeATopic = false) : Name(InName)
        {
            TSharedRef<FNameAddressedSink, ESPMode::ThreadSafe> Shared =
                MakeShared<FNameAddressedSink, ESPMode::ThreadSafe>(Name, bSpellsLikeATopic);
            FSensorSinkRegistry::Get().Register(Name, [Shared]() -> FSensorSinkRef { return Shared; });
        }
        ~FScopedNameAddressedSink() { FSensorSinkRegistry::Get().Unregister(Name); }
    };

    /** A log line quoted inside a test message. NOTE: a failed assertion's message is itself a
     *  logged Error, and the framework matches it against the messages the test declared as
     *  EXPECTED — quoting the Warning verbatim would count the failure as one more expected
     *  Warning and report only a wrong count, not which assertion failed. */
    inline FString Quoted(const FString& Line)
    {
        return Line.Replace(MarkedLevelText, TEXT("<the level-mark line>")).Replace(NotAuditedText, TEXT("<the not-audited line>"))
            .Replace(LateUnnamedText, TEXT("<the late-arrival line>")).Replace(LateCapText, TEXT("<the late-arrival cap line>"));
    }
}
