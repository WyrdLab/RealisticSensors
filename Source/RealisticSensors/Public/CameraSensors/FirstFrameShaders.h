// The engine's shaders are complete before a recording's first frame, for the sensors that cut the camera on every
// render (segmentation, thermal): RS ADR-0053. Editor builds only.

#pragma once

#include "CoreMinimal.h"

#if WITH_EDITOR

class FMaterialResource;
class UMaterialInterface;
class UWorld;

namespace RS::FirstFrameShaders
{
    /** The shader manager's work as one read sees it (FShaderCompilingManager::GetNumRemainingJobs, HasShaderJobs). */
    struct FShaderWork
    {
        /** Compile jobs not finished yet. */
        int32 RemainingJobs = 0;
        /** Shader maps whose jobs are queued, compiling, or finished and not yet applied to the game thread. */
        bool bHasJobs = false;

        /** @return Whether the manager holds any work at all: jobs remaining, or shader maps not yet applied. */
        bool Any() const { return RemainingJobs > 0 || bHasJobs; }
    };

    /** At most this many materials are named in a line (the rest are counted). */
    constexpr int32 MaxNamed = 8;

    /** What one ask found in its own walk of the world's materials (EngineCallsFor, at the definition): each
     *  incomplete material shader map (each material resource once), asked to build, then sorted by whether a build of
     *  it is in progress after that request (FMaterial::IsCompilationFinished false) or not. */
    struct FAskResult
    {
        /** Incomplete maps with a build in progress after the request: work the rounds wait for. */
        int32 MapsBuilding = 0;
        /** The materials that own the first MaxNamed of those maps (an instance's is its parent's), by path. */
        TArray<FString> NamedBuilding;
        /** Incomplete maps that NOTHING is building after the request (a material that failed to translate, or whose
         *  shader job failed): not work, as no wait completes them; reported apart. */
        int32 MapsNotBuilding = 0;
        /** The materials that own the first MaxNamed of those maps, by path. */
        TArray<FString> NamedNotBuilding;
    };

    /** The three engine calls the step makes, as callables: the engine's (EngineCallsFor) in a sensor, fakes in the
     *  tests, which need no GPU. */
    struct FEngineCalls
    {
        /** "The ask": submit every missing shader of every material used by the world's primitives, and of every
         *  loaded UI and post-process material and decal component in the process, compiled in the background: the
         *  engine's UMaterialInterface::SubmitRemainingJobsForWorld, and the plugin's own walk of the world's
         *  primitives, which also reaches a material instance's parent (why: at EngineCallsFor). Returns what the
         *  walk found. */
        TFunction<FAskResult()> Ask;
        /** "Ask for one material": the shader map a draw of the material takes (an instance's is its parent's), its
         *  compile jobs submitted when it is incomplete, without waiting. For a material a sensor will draw that is on
         *  no mesh yet (material-mode thermal's pass material, at the sensor's start). */
        TFunction<void(UMaterialInterface*)> AskFor;
        /** "The wait": block the game thread until that work is compiled and applied
         *  (GShaderCompilingManager->FinishAllCompilation, which in an editor build also finishes every texture still
         *  being built). */
        TFunction<void()> Wait;
        /** The manager's work now. */
        TFunction<FShaderWork()> Read;
    };

    /** At most this many rounds of "ask, wait" before a recording's first frame (RS ADR-0053, decision 2). */
    constexpr int32 MaxRounds = 4;

    /** What the step did, for the tests and the caller's account. */
    struct FOutcome
    {
        /** Asks made. */
        int32 Asks = 0;
        /** Waits made. */
        int32 Waits = 0;
        /** The maps being built that the first ask's walk found (the "after" Log line gives it). */
        int32 FirstAskMapsBuilding = 0;
        /** The wait was on and the last round's ask still found work: the Warning was logged. */
        bool bRanOut = false;
        /** The wait was off and the one ask found a map being built, or jobs remained to be built after it: the
         *  Warning was logged. */
        bool bWarnedWaitOff = false;
        /** The last ask found maps nothing is building: their Warning was logged (once). */
        bool bWarnedNotBuilding = false;
    };

    /** The engine's calls for World: the ask over World and the ask for one material (nothing, and nothing found,
     *  when World is null), the shader manager's wait and its counts (nothing, and no work, when there is no manager).
     *  @param World  The world whose materials the ask walks.
     *  @return The calls, holding World weakly. */
    REALISTICSENSORS_API FEngineCalls EngineCallsFor(UWorld* World);

    /** The materials the ask's own walk looks at in World, each once, in the order met: those used by every primitive
     *  component of World that is registered and renders (UPrimitiveComponent::ShouldRender). A primitive of another
     *  world, one not registered and one that does not render are left out. Game thread only.
     *  Test: RealisticSensors.CameraSensor.FirstFrameShaders.WalkTakesWhatTheWorldDraws.
     *  @param World  The world to walk.
     *  @return The materials, as the primitives hold them (an instance stays an instance). */
    REALISTICSENSORS_API TArray<UMaterialInterface*> MaterialsTheWalkTakes(UWorld& World);

    /** The shader map a draw of Material takes in World: its material resource on World's shader platform at the
     *  active quality (UMaterialInterface::GetMaterialResource), which for an instance without a map of its own (every
     *  dynamic instance, a constant one without static parameters) is its parent's.
     *  @param Material  The material.
     *  @param World     The world whose feature level gives the shader platform.
     *  @return The resource, or null where there is none (under -nullrhi, every material). */
    REALISTICSENSORS_API FMaterialResource* MapADrawTakes(UMaterialInterface& Material, const UWorld& World);

    /**
     * The step at a recording's first frame (RS ADR-0053, decision 2), for a sensor that cuts the camera on every
     * render. With the wait on: "ask, wait" until an ask finds nothing, at most MaxRounds rounds, with a Log line
     * before the first wait, a Log line after the rounds, and a Warning when the last round's ask still found work;
     * no Log line when the first ask finds nothing ("finds work": the ask's walk found a map being built,
     * FAskResult::MapsBuilding, or the manager holds any work after it, FShaderWork::Any). With the wait off: a Log
     * line that says the wait is switched off, one ask, no wait, and a Warning when the walk found a map being built
     * or jobs remain to be built after it. Both Warnings name up to MaxNamed of the materials being built. Either
     * way, maps the last ask found that nothing is building (FAskResult::MapsNotBuilding) are no work: one Warning
     * names them. Why the conditions differ is at the definition.
     * @param SensorName  The sensor the log lines name.
     * @param FrameNumber The recording's first frame (the wait-off Warning names it).
     * @param bWait       USensorWorldSubsystem::bWaitForShadersAtRecordingStart.
     * @param bInRecording Whether a running recording holds the sensor; false for a capture outside any (a sensor
     *                    driven directly), which the lines then name as such.
     * @param Engine      The calls to make.
     * @return What was done.
     */
    REALISTICSENSORS_API FOutcome RunAtRecordingStart(const FString& SensorName, int64 FrameNumber, bool bWait,
        bool bInRecording, const FEngineCalls& Engine);
}

#endif // WITH_EDITOR
