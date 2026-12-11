#include "CameraSensors/FirstFrameShaders.h"

#if WITH_EDITOR

#include "Components/PrimitiveComponent.h"
#include "Core/LogCategories.h"
#include "Engine/World.h"
#include "HAL/PlatformTime.h"
#include "MaterialShared.h"
#include "Materials/MaterialInterface.h"
#include "RHIGlobals.h"
#include "ShaderCompiler.h"
#include "UObject/UObjectIterator.h"
#include "UObject/WeakObjectPtrTemplates.h"

namespace RS::FirstFrameShaders
{
    TArray<UMaterialInterface*> MaterialsTheWalkTakes(UWorld& World)
    {
        check(IsInGameThread());
        TArray<UMaterialInterface*> Out;
        TSet<const UMaterialInterface*> Seen;
        TArray<UMaterialInterface*> Used;
        for (TObjectIterator<UPrimitiveComponent> It(RF_ClassDefaultObject | RF_ArchetypeObject,
                 /*bIncludeDerivedClasses*/ true, EInternalObjectFlags::Garbage); It; ++It)
        {
            UPrimitiveComponent* Primitive = *It;
            // ShouldRender is the engine's own condition for a component to have render state; IsRegistered, that it is
            // in the scene at all. Not IsRenderStateCreated, nor the engine's table of a component's materials, which is
            // filled only when its render proxy is made (the NOTE at EngineCallsFor's Wait).
            if (Primitive->GetWorld() != &World || !Primitive->IsRegistered() || !Primitive->ShouldRender())
            {
                continue;
            }
            Used.Reset();
            Primitive->GetUsedMaterials(Used);
            for (UMaterialInterface* Material : Used)
            {
                bool bSeen = false;
                if (Material)
                {
                    Seen.Add(Material, &bSeen);
                }
                if (Material && !bSeen)
                {
                    Out.Add(Material);
                }
            }
        }
        return Out;
    }

    FMaterialResource* MapADrawTakes(UMaterialInterface& Material, const UWorld& World)
    {
        // An instance without a shader map of its own (every dynamic instance; a constant one without static
        // parameters) answers with its parent's resource: the map its draw takes. Under -nullrhi no material has a
        // resource.
        return Material.GetMaterialResource(GetFeatureLevelShaderPlatform(World.GetFeatureLevel()));
    }

    namespace
    {
        /** Ask for Map when it is incomplete and not asked for by this ask yet (SeenMaps), and sort it into Result. */
        void AskForMap(FMaterialResource* Map, const UMaterialInterface& Material, TSet<const FMaterialResource*>& SeenMaps,
            FAskResult& Result)
        {
            if (!Map || Map->IsGameThreadShaderMapComplete())
            {
                return;
            }
            bool bSeen = false;
            SeenMaps.Add(Map, &bSeen);
            if (bSeen)
            {
                return;   // one map, several materials (the instances of one parent): asked and counted once
            }
            // Ref: the engine's own "more direct request" for a material's missing shaders, in
            // UMaterialInterface::EnsureIsComplete (UE 5.8 MaterialInterface.cpp:2605-2615), without its blocking
            // FinishCompilation: the ask stays a background request, and the rounds' wait finishes it. The priority is
            // the one the engine's own ask submits an incomplete map with, through FMaterial::CacheShaders (UE 5.8
            // MaterialShared.cpp:3259). The engine submits a map's jobs once per priority
            // (FMaterial::SubmitCompileJobs_GameThread, MaterialShared.cpp:4482), so a second ask adds nothing.
            Map->SubmitCompileJobs_GameThread(EShaderCompileJobPriority::High);
            // NOTE: the request does NOTHING for a map with no build in progress (SubmitCompileJobs_GameThread acts only
            // while the map has a compiling id, MaterialShared.cpp:4486): a material that failed to translate keeps no
            // map (:3224), and a failed shader job releases the compiling id (ShaderCompiler.cpp:2279-2283,
            // :2318-2322). No wait completes such a map, so it is not work for the rounds: sorted apart by the engine's
            // read of whether a build is in progress, FMaterial::IsCompilationFinished (MaterialShared.cpp:876: false
            // while its cache request is pending or the manager holds its compiling id, true otherwise; it does not
            // block, as it finishes the cache request only once that is ready). Read, not run: no test makes a material
            // that fails to compile.
            const UMaterialInterface* Owner = Map->GetMaterialInterface();
            const FString Name = (Owner ? Owner : &Material)->GetPathName();
            if (!Map->IsCompilationFinished())
            {
                if (Result.NamedBuilding.Num() < MaxNamed)
                {
                    Result.NamedBuilding.Add(Name);
                }
                ++Result.MapsBuilding;
            }
            else
            {
                if (Result.NamedNotBuilding.Num() < MaxNamed)
                {
                    Result.NamedNotBuilding.Add(Name);
                }
                ++Result.MapsNotBuilding;
            }
        }

        /** The plugin's own walk (the ask's second half; why, at EngineCallsFor): every material the walk takes
         *  (MaterialsTheWalkTakes), resolved to the map its draw takes (MapADrawTakes), and each incomplete map asked
         *  for once (AskForMap).
         *  @return The incomplete maps found, sorted by whether a build of them is in progress. */
        FAskResult SubmitIncompleteMapsOfWorld(UWorld& World)
        {
            FAskResult Result;
            TSet<const FMaterialResource*> SeenMaps;
            for (UMaterialInterface* Material : MaterialsTheWalkTakes(World))
            {
                AskForMap(MapADrawTakes(*Material, World), *Material, SeenMaps, Result);
            }
            return Result;
        }

        /** " (materials: a, b, ... and N more)" for a line, or "" when Named is empty. */
        FString NamesFor(const TArray<FString>& Named, int32 Count)
        {
            if (Named.IsEmpty())
            {
                return FString();
            }
            const int32 More = Count - Named.Num();
            return FString::Printf(TEXT(" (materials: %s%s)"), *FString::Join(Named, TEXT(", ")),
                More > 0 ? *FString::Printf(TEXT(" and %d more"), More) : TEXT(""));
        }

        /** The one Warning for maps the ask found that nothing is building (AskForMap's NOTE), if it found any.
         *  @return Whether it was logged. */
        bool WarnNotBuilding(const FString& SensorName, const TCHAR* Where, const FAskResult& Ask)
        {
            if (Ask.MapsNotBuilding <= 0)
            {
                return false;
            }
            UE_LOG(LogRealisticSensors, Warning,
                TEXT("'%s': %d material shader map(s) have missing shaders and nothing is building them%s: a material "
                     "that does not compile never gets them, so its pixels at %s and after are drawn with the engine's "
                     "default material. Not waited for (RS ADR-0053)"),
                *SensorName, Ask.MapsNotBuilding, *NamesFor(Ask.NamedNotBuilding, Ask.MapsNotBuilding), Where);
            return true;
        }
    }

    FEngineCalls EngineCallsFor(UWorld* World)
    {
        // Ref: the engine's Movie Render Queue asks the same before every frame it renders, under the comment "This way
        // we will never render with the default material." (UE 5.8 MoviePipelineRendering.cpp:647, in
        // UMoviePipeline::FlushAsyncEngineSystems, :630-653). It waits through FAssetCompilingManager, every kind of
        // asset still compiling; RS waits through the shader manager, whose FinishAllCompilation in an editor build
        // first finishes every texture still being built (UE 5.8 ShaderCompiler.cpp:2833-2835). So a wait also waits
        // for textures still being built, not for meshes or other assets (RS ADR-0053).
        // NOTE: the ask is wider than the world: SubmitRemainingJobsForWorld takes the materials used by the world's
        // primitives, and also every loaded UI and post-process material and every decal component in the PROCESS
        // (UE 5.8 MaterialInterface.cpp:931-959).
        // NOTE: the engine's ask alone MISSES every material instance without a shader map of its own (every dynamic
        // instance, and a constant one without static parameters) whose parent has missing shaders: it skips a
        // material whose IsComplete() is true, and UMaterialInstance::IsComplete() checks only the instance's own
        // static-permutation map (UE 5.8 MaterialInstance.cpp:3015); the engine says so in
        // UMaterialInterface::EnsureIsComplete ("IsComplete isn't checking for readiness of the parent",
        // MaterialInterface.cpp:2591-2598). Found 2026-11-24 when thermal's own shader step was to be replaced by these
        // rounds: the pass draws only dynamic instances of its material, and that material's map was still incomplete
        // after the rounds (red: the claim RealisticSensors.Thermal.FirstFrameShaders.PassMaterialCompleteAfterFirstCapture
        // now makes, then made by a test of thermal's old step); the rendered
        // tests ...FirstFrameShaders.DynamicInstancePlateShowsTheLabelBehindIt and ...ConstantInstancePlate... were
        // red, 0 of 16 pixels, with the engine's ask alone. So the ask also walks the world's primitives itself and
        // asks for each used material's RESOLVED map (SubmitIncompleteMapsOfWorld), the parent's for such an instance.
        // The engine's call stays for what the walk does not take: UI, post-process and decal materials.
        TWeakObjectPtr<UWorld> WeakWorld(World);
        FEngineCalls Calls;
        Calls.Ask = [WeakWorld]() -> FAskResult
        {
            check(IsInGameThread());
            UWorld* W = WeakWorld.Get();
            if (!W)
            {
                return FAskResult();
            }
            UMaterialInterface::SubmitRemainingJobsForWorld(W);
            return SubmitIncompleteMapsOfWorld(*W);
        };
        Calls.AskFor = [WeakWorld](UMaterialInterface* Material)
        {
            check(IsInGameThread());
            UWorld* W = WeakWorld.Get();
            if (W && Material)
            {
                TSet<const FMaterialResource*> SeenMaps;
                FAskResult Ignored;   // the rounds read the map again at the first capture
                AskForMap(MapADrawTakes(*Material, *W), *Material, SeenMaps, Ignored);
            }
        };
        Calls.Wait = []()
        {
            if (GShaderCompilingManager)
            {
                GShaderCompilingManager->FinishAllCompilation();
            }
            // NOTE: no end-of-frame update of the world after the wait any more. Piece 1 sent one
            // (UWorld::SendAllEndOfFrameUpdates), because with the engine's ask alone the rendered test
            // RealisticSensors.CameraSensor.FirstFrameShaders.CutOutPlateShowsTheLabelBehindIt was red without it (0 of
            // 16 pixels, 2026-11-24: one round, then an ask that found nothing). The reading, from the UE 5.8 source (not
            // traced): in an editor the engine's ask reads a component's materials from a table
            // (FObjectCacheContext::GetUsedMaterials, ObjectCacheContext.cpp:904-910, with Editor.ObjectReverseLookupMode
            // at its default 1, :42) that is emptied when the component's render state is recreated
            // (ActorComponent.cpp:2260, ObjectCacheContext.cpp:1609-1615) and filled when its render proxy is made
            // (PrimitiveSceneProxy.cpp:562, ObjectCacheContext.cpp:1601-1607). A material set on a component, or
            // updated by the first ask, is invisible to the ENGINE's ask until an end-of-frame update makes the proxy.
            // The plugin's walk calls GetUsedMaterials on the component itself and does not depend on that table. Run
            // without the update on 2026-11-24, a real GPU, a fresh process each: ...CutOutPlateShowsTheLabelBehindIt,
            // ...DynamicInstancePlateShowsTheLabelBehindIt and ...ConstantInstancePlateShowsTheLabelBehindIt green, 16 of
            // 16 pixels, each in ONE round of ask and wait (RS ADR-0053, decision 9). A scene capture sends the world's
            // end-of-frame updates itself before it draws (UE 5.8 SceneCaptureComponent.cpp:832).
            // NOTE: still uncovered: a compile set off when a proxy is made AFTER the rounds (that end-of-frame update
            // at the capture: a usage flag the engine adds to a material at that point, say) is not waited for.
        };
        Calls.Read = []()
        {
            FShaderWork Work;
            if (GShaderCompilingManager)
            {
                Work.RemainingJobs = GShaderCompilingManager->GetNumRemainingJobs();
                Work.bHasJobs = GShaderCompilingManager->HasShaderJobs();
            }
            return Work;
        };
        return Calls;
    }

    FOutcome RunAtRecordingStart(const FString& SensorName, int64 FrameNumber, bool bWait, bool bInRecording,
        const FEngineCalls& Engine)
    {
        // What the lines call the frame: a capture outside any recording (a sensor driven directly) makes the rounds
        // once after the sensor's start, and is no recording's first frame.
        const TCHAR* const Where = bInRecording ? TEXT("this recording's first frame")
                                                : TEXT("this sensor's first capture outside a recording");
        FOutcome Outcome;
        if (!bWait)
        {
            // The switch's non-default state, said at each recording start (the owner: the log states the switch).
            UE_LOG(LogRealisticSensors, Log,
                TEXT("'%s': the wait for shaders before %s is switched off (bWaitForShadersAtRecordingStart=False under "
                     "[/Script/RealisticSensors.SensorWorldSubsystem]): one ask, no wait (RS ADR-0053)"),
                *SensorName, Where);
            // NOTE: the Warning's condition is the ask's walk finding a shader map being built (it is, by definition,
            // still to be built when the frame is drawn: nothing waits for it) OR jobs STILL TO BUILD after
            // the ask (remaining > 0), whatever the state before it. The second catches work still to build at the
            // first frame from an earlier ask (the early ask's above all), which the walk does not see: the rendered
            // test (RealisticSensors.CameraSensor.FirstFrameShaders.WaitOffWarnsAndTheFirstFrameIsNotData) drew frame
            // 0 wrong while the remaining jobs FELL across the ask (262 to 248, 79 to 48; 2026-11-24, before the ask
            // had its own walk), because the early ask's work was still compiling and that ask added none the counts
            // could show. What it can MISS: work already built and waiting to be applied (HasShaderJobs() true, 0
            // remaining) counts as nothing. Not warned of on purpose: on a large outdoor scene that state stood at
            // frame 0 of recordings whose frame 0 was right, in 4 of 4 launches, and still after 10 s of idle (the
            // testbed's probe records, 2026-11-24), so a Warning on it would fire on every wait-off recording there.
            // What it can report WRONGLY: the ask takes every material of the world's primitives and every loaded UI,
            // post-process and decal material, so work for a mesh this sensor does not see, or for a pass it does not
            // draw, warns while frame 0 is right.
            // A map nothing is building is not "still being built": it has its own Warning (WarnNotBuilding).
            const FAskResult Ask = Engine.Ask();
            ++Outcome.Asks;
            Outcome.FirstAskMapsBuilding = Ask.MapsBuilding;
            if (Ask.MapsBuilding > 0 || Engine.Read().RemainingJobs > 0)
            {
                Outcome.bWarnedWaitOff = true;
                UE_LOG(LogRealisticSensors, Warning,
                    TEXT("'%s': shaders were still being built when %s (frame %lld) was captured, with the wait "
                         "switched off (USensorWorldSubsystem::bWaitForShadersAtRecordingStart): frame %lld and the "
                         "frames after it may be drawn with the engine's default material until the build ends; the "
                         "ask found %d material shader map(s) being built%s (RS ADR-0053)"),
                    *SensorName, Where, FrameNumber, FrameNumber, Ask.MapsBuilding,
                    *NamesFor(Ask.NamedBuilding, Ask.MapsBuilding));
            }
            Outcome.bWarnedNotBuilding = WarnNotBuilding(SensorName, Where, Ask);
            return Outcome;
        }

        // NOTE: with the wait on, "the ask found work" is the ask's walk finding a shader map being built, or ANY work
        // the manager holds after the ask (FShaderWork::Any), not the change across it: work an earlier ask submitted
        // and not yet applied must be waited for as well, or frame 0 is drawn before it lands. A map NOTHING is
        // building is not work (no wait completes it: AskForMap's NOTE); it is named in one Warning after the rounds. That can cost one more
        // round than needed (work outstanding that this frame does not draw), never a frame drawn early. A wait leaves
        // the manager empty, so from the second round on the manager's reading is about that round's ask alone.
        // NOTE: one round is not always enough. A material made at run time was still drawn with the default
        // material after one "ask, wait" and right after two (the testbed's probe records, 2026-11-24; the rendered
        // test RealisticSensors.CameraSensor.FirstFrameShaders.CutOutPlateShowsTheLabelBehindIt): the shaders one
        // ask submits, once applied, can show the next ask more that is missing. Hence the rounds, bounded. (With the
        // ask's own walk the same test took one round, 2026-11-24; the bound stays, as a scene can still need more.)
        const double Start = FPlatformTime::Seconds();
        bool bFoundWork = false;
        FAskResult LastAsk;
        for (int32 Round = 1; Round <= MaxRounds; ++Round)
        {
            LastAsk = Engine.Ask();
            ++Outcome.Asks;
            if (Round == 1)
            {
                Outcome.FirstAskMapsBuilding = LastAsk.MapsBuilding;
            }
            bFoundWork = LastAsk.MapsBuilding > 0 || Engine.Read().Any();
            if (!bFoundWork)
            {
                break;
            }
            if (Outcome.Waits == 0)
            {
                // Before the wait, not after: a wait that never ends leaves this as the log's last line.
                // NOTE: the engine's only bound on the wait is its hung-shader-map check: an Error after
                // r.ShaderCompiler.ShadermapCompilationTimeout (two hours by default), which stops the process only
                // with r.ShaderCompiler.CrashOnHungShaderMaps (on by default on a build machine alone). Read for
                // thermal's earlier shader step, and again in the UE 5.8 source on 2026-11-24 for this wait:
                // FShaderMapCompileResults::CheckIfHung, called from BlockOnAllShaderMapCompletion, which
                // FinishAllCompilation calls (ShaderCompiler.cpp:352, :2014, :2057, :2689).
                UE_LOG(LogRealisticSensors, Log,
                    TEXT("'%s': the game thread now waits for the engine to build shaders before %s (RS ADR-0053); "
                         "the sensor sets no time limit: if the wait stalls, this is the log's last line"),
                    *SensorName, Where);
            }
            Engine.Wait();
            ++Outcome.Waits;
        }
        if (Outcome.Waits > 0)
        {
            UE_LOG(LogRealisticSensors, Log,
                TEXT("'%s': shaders built before %s: %d round(s) of ask and wait, %d material shader map(s) being "
                     "built found by the first ask, %.1f ms (RS ADR-0053)"),
                *SensorName, Where, Outcome.Waits, Outcome.FirstAskMapsBuilding,
                (FPlatformTime::Seconds() - Start) * 1000.0);
        }
        if (bFoundWork)
        {
            // The last round's ask still found work (it was waited for, but what it applied may show more missing).
            Outcome.bRanOut = true;
            UE_LOG(LogRealisticSensors, Warning,
                TEXT("'%s': the engine still found shaders to build after %d rounds before %s: it and the frames "
                     "after it may be drawn with the engine's default material; the last ask found %d material shader "
                     "map(s) being built%s (RS ADR-0053)"),
                *SensorName, MaxRounds, Where, LastAsk.MapsBuilding,
                *NamesFor(LastAsk.NamedBuilding, LastAsk.MapsBuilding));
        }
        // The last ask's view: a map that failed in an earlier round's build is found there as nothing building it.
        Outcome.bWarnedNotBuilding = WarnNotBuilding(SensorName, Where, LastAsk);
        return Outcome;
    }
}

#endif // WITH_EDITOR
