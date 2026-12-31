#include "Control/ThermalWorldSubsystem.h"
#include "Control/ThermalWorldLog.h"
#include "Control/ThermalEnvRunFile.h"   // ApplyAtBeginPlay — the run file (ADR-0048 decision 8)
#include "Control/ThermalObjectComponent.h"
#include "Control/ThermalOccluderComponent.h"
#include "Control/ThermalUseComponent.h"
#include "Thermal/ThermalUseRecipes.h"
#include "Control/ThermalShadowHistory.h"
#include "Control/RsSunDriverComponent.h"   // FindSunDriver
#include "Control/WeatherEnvironmentVolume.h"
#include "Control/SensorWorldSubsystem.h"   // DispatchActorRescan — Gap D wire-up (ADR-0005)
#include "Core/SensorInterface.h"   // ISensorInterface — for ClearAllStageAuthoring's sensor sweep
#include "Core/SensorExportUtils.h"   // FSensorExportUtils::ParseRsTag — THE RS_ tag grammar
#include "Thermal/ThermalEquilibrium.h"   // THE Tier-1 equilibrium (surface-state contract §4)
#include "Thermal/ThermalWetness.h"   // a level's wet twin (RS ADR-0066)
#include "Thermal/ThermalLevelKeys.h"   // MakeActorKeyName / FindActorByKeyName — ADR-0024's
                                      // identity rule has exactly one spelling

#include "Components/PrimitiveComponent.h"
#include "Engine/TextureRenderTarget2D.h" // BakeEnvironmentField — env-field RT (ADR-0017)
#include "TextureResource.h"              // FTextureRenderTargetResource
#include "Math/Float16Color.h"            // FFloat16Color — RTF_RGBA16f texel write
#include "RenderingThread.h"              // ENQUEUE_RENDER_COMMAND / FlushRenderingCommands
#include "RHICommandList.h"               // RHIUpdateTexture2D / FUpdateTextureRegion2D
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "Engine/DirectionalLight.h"
#include "Engine/WindDirectionalSource.h"
#include "Components/WindDirectionalSourceComponent.h"
#include "EngineUtils.h"
#include "GameFramework/Actor.h"
#include "GameFramework/Pawn.h"   // APawn — the blocking-top pass skips pawns (see ComputeLandscapeSunPatternMean)
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformTime.h"   // FPlatformTime::Seconds — solve-cost accumulator
#include "ProfilingDebugging/CpuProfilerTrace.h"   // Thermal_ActorSunPatternMean
#include "Misc/ScopeExit.h"     // ON_SCOPE_EXIT — stop the stopwatch on every solve exit
#include "Materials/MaterialParameterCollection.h"
#include "Materials/MaterialParameterCollectionInstance.h"
#include "Components/SceneCaptureComponent2D.h"   // ADR-0014 sun-shadow depth capture
#include "Engine/TextureRenderTarget2D.h"
#include "Camera/CameraTypes.h"   // ECameraProjectionMode
#include "Components/StaticMeshComponent.h"      // ComputeActorSunPatternMean — the components it folds
#include "Components/InstancedStaticMeshComponent.h"  // ...and the ISM/HISM instances it folds in
#include "Components/SkinnedMeshComponent.h"     // ...and the skeletal components it skips
#include "Engine/StaticMesh.h"
#include "Thermal/MeshSunTable.h"                // ...their baked LOCAL tables (ADR-0038)
#include "Control/ThermalActorPatternMeanBudget.h" // ...under their instance budgets
#include "Hash/xxhash.h"                          // ...and the raw hash of their sampled instances
#include "Async/ParallelFor.h"                    // ...their signatures made in parallel in a batch
#include "StaticMeshResources.h"                  // FStaticMeshRenderData: the derived-data key a mesh's part keeps

DEFINE_LOG_CATEGORY(LogThermalWorld);

namespace
{
    // Tag keys recognized by tag synthesis. Either '=' or ':' separates key from
    // value — FSensorExportUtils::ParseRsTag owns that grammar for the whole plugin.
    static const TCHAR* GThermalSourceTagKey   = TEXT("RS_ThermalSource");    // fixed-temp source/sink
    static const TCHAR* GThermalDynamicTagKey  = TEXT("RS_ThermalDynamic");   // Tier-1 relaxation receiver (default)
    static const TCHAR* GThermalPhysicsTagKey  = TEXT("RS_ThermalPhysics");   // Tier-2 resistance-ODE receiver (M3.10.6b)
    static const TCHAR* GThermalSourceSunHint  = TEXT("Sun");
    static const TCHAR* GThermalOccluderTagKey = TEXT("RS_ThermalOccluder");  // Phase C
    static const TCHAR* GThermalUseTagKey      = TEXT("RS_ThermalUse");       // heat from use (RS ADR-0061)

    // Reference thickness (metres) the authored occluder `Transmissivity` is
    // calibrated to: "transmissivity is per metre." Fixed convention — a 1 m
    // wall of RS_ThermalOccluder=0.5 transmits 0.5, a 2 m wall 0.25, a 0.1 m
    // sheet ~0.93. Promote to a UPROPERTY only if a real need surfaces.
    static constexpr float GOccluderReferenceThickness_m = 1.0f;

    /** Result of parsing a thermal-object tag off an actor. */
    struct FParsedThermalTag
    {
        float Temperature_C = 20.0f;
        bool  bSkipDynamics = false;                                    // RS_ThermalSource= -> true
        bool  bDirectional  = false;                                    // ",Sun" hint or an ADirectionalLight owner
        float HeatGenerationRate_W = 0.0f;                              // RS_ThermalSource=,W  or  RS_ThermalPhysics=,W
        EThermalDynamicsMode DynamicsMode = EThermalDynamicsMode::Tier1Relaxation;
        bool  bHasInertia = false;                                      // RS_ThermalDynamic= 2nd arg was fast/medium/slow
        EThermalInertia Inertia = EThermalInertia::Medium;
        float TimeConstantOverride_s = 0.0f;                            // RS_ThermalDynamic= 2nd arg was a number of seconds
        float VolumetricHeatCapacity_J_per_m3K = 0.0f;                  // RS_ThermalPhysics= 3rd arg; 0 = component default
        // Optional `key=value` material overrides — valid on any tag form, in any order, after the
        // positional args. <0 means "not specified" (component default / current value is kept).
        float Emissivity            = -1.0f;                            // eps= / emis=
        float SolarAbsorptivity     = -1.0f;                            // alpha= / absorp=
        float SkyViewFactorOverride = -1.0f;                            // svf=
        // M3.10.8 R11 source warm-up/cool-down overrides (relevant for bSkipDynamics sources):
        float WarmupTimeConstant_s   = -1.0f;                           // warmup=  (s; <0 ⇒ unset)
        float CooldownTimeConstant_s = -1.0f;                           // cooldown=  (s; <0 ⇒ unset)
        int8  EnabledOverride        = -1;                              // enabled=  (-1 unset / 0 false / 1 true)
    };

    /**
     * Parse ONE thermal-object tag string, `TagStr`, as a tag of `Actor`:
     *   RS_ThermalSource=<C>[,<W>[,Sun]]                         -> fixed-temp source/sink
     *   RS_ThermalDynamic=<C>[,<tau_seconds | fast|medium|slow>] -> Tier-1 relaxation receiver
     *   RS_ThermalPhysics=<C>[,<W>[,<vol_capacity_J/m3K>]]       -> Tier-2 resistance-ODE receiver
     * Any of these may carry trailing `key=value` overrides, comma-separated, in any order, after
     * the positional args:
     *   - `eps=`/`emis=`     (Emissivity 0..1)             — M3.10.7
     *   - `alpha=`/`absorp=` (SolarAbsorptivity 0..1)      — M3.10.7
     *   - `svf=`             (SkyViewFactorOverride 0..1)  — M3.10.7
     *   - `warmup=`          (seconds, ≥0)                 — M3.10.8 R11 source ramp τ (rising)
     *   - `cooldown=`        (seconds, ≥0)                 — M3.10.8 R11 source ramp τ (falling)
     *   - `enabled=`         (true|false|1|0|yes|no|on|off) — M3.10.8 R11 initial `bSourceEnabled`
     * e.g. `RS_ThermalDynamic=15,3600,alpha=0.92,eps=0.93,svf=1.0` or `RS_ThermalSource=800,0,
     * warmup=30,cooldown=300,enabled=false`. Lets a tagging-from-Python stage (test scripts, the
     * #81 showcase rungs) set per-object material/dynamics props without hand-placed components.
     * On success fills `Out` and returns true; when TagStr is none of the three forms, or carries no
     * temperature (a Warning), or a temperature or heat generation that is not a finite
     * float — "inf", "nan", "1e39" (an Error) — returns false and leaves `Out` untouched. `Actor` is read for the
     * directional hint and names the tag in the Warnings; its tags are not read.
     * `bDirectional` is true when the source tag carries "Sun" OR the actor is an ADirectionalLight.
     */
    bool ParseThermalTag(const FString& TagStr, const AActor& Actor, FParsedThermalTag& Out)
    {
        const bool bIsDirectionalLight = Actor.IsA<ADirectionalLight>();
        FString Body;
        const bool bSrc  = FSensorExportUtils::ParseRsTag(TagStr, GThermalSourceTagKey, Body);
        const bool bDyn  = !bSrc && FSensorExportUtils::ParseRsTag(TagStr, GThermalDynamicTagKey, Body);
        const bool bPhys = !bSrc && !bDyn && FSensorExportUtils::ParseRsTag(TagStr, GThermalPhysicsTagKey, Body);
        if (!bSrc && !bDyn && !bPhys) { return false; }

        TArray<FString> RawParts;
        Body.ParseIntoArray(RawParts, TEXT(","), /*InCullEmpty=*/false);
        // Split into positional fields (no '=') and `key=value` overrides. The positional
        // grammar per tag form is unchanged; kwargs are handled generically below.
        TArray<FString> Parts;
        TArray<FString> Kwargs;
        for (const FString& Raw : RawParts)
        {
            const FString Trimmed = Raw.TrimStartAndEnd();
            if (Trimmed.Contains(TEXT("="))) { Kwargs.Add(Trimmed); }
            else                             { Parts.Add(Trimmed); }
        }
        if (Parts.Num() < 1 || Parts[0].IsEmpty())
        {
            UE_LOG(LogThermalWorld, Warning,
                TEXT("Tag '%s' on '%s' missing temperature value; skipping."), *TagStr, *Actor.GetName());
            return false;
        }

        // An Atof of "inf", "nan" or an overflowing "1e39" is not a temperature: refused, with nothing
        // applied (review fix, 2026-11-01). It was written straight to CurrentT_bulk_C, a non-finite
        // value the hold never sees (it is not a step).
        const float TagTemperature_C = FCString::Atof(*Parts[0]);
        const float TagHeat_W = ((bSrc || bPhys) && Parts.Num() >= 2 && !Parts[1].TrimStartAndEnd().IsEmpty())
            ? FCString::Atof(*Parts[1].TrimStartAndEnd()) : 0.0f;
        if (!FMath::IsFinite(TagTemperature_C) || !FMath::IsFinite(TagHeat_W))
        {
            UE_LOG(LogThermalWorld, Error,
                TEXT("Tag '%s' on '%s': %s '%s' is not a finite float (|value| <= 3.4028235e38); the tag is refused ")
                TEXT("and nothing is applied."),
                *TagStr, *Actor.GetName(),
                FMath::IsFinite(TagTemperature_C) ? TEXT("heat generation") : TEXT("temperature"),
                FMath::IsFinite(TagTemperature_C) ? *Parts[1].TrimStartAndEnd() : *Parts[0]);
            return false;
        }

        Out = FParsedThermalTag{};
        Out.Temperature_C = TagTemperature_C;

        if (bSrc)
        {
            // RS_ThermalSource=<C>[,<W>[,Sun]] — held at Temperature_C.
            Out.bSkipDynamics = true;
            Out.HeatGenerationRate_W = TagHeat_W;
            Out.bDirectional = bIsDirectionalLight ||
                (Parts.Num() >= 3 && Parts[2].TrimStartAndEnd().Equals(GThermalSourceSunHint, ESearchCase::IgnoreCase));
        }
        else if (bDyn)
        {
            // RS_ThermalDynamic=<C>[,<tau_s | fast|medium|slow>] -> Tier 1.
            Out.bSkipDynamics = false;
            Out.bDirectional  = bIsDirectionalLight;  // unusual on a dynamic tag, but harmless
            Out.DynamicsMode  = EThermalDynamicsMode::Tier1Relaxation;
            if (Parts.Num() >= 2 && !Parts[1].TrimStartAndEnd().IsEmpty())
            {
                const FString Arg = Parts[1].TrimStartAndEnd();
                if      (Arg.Equals(TEXT("fast"),   ESearchCase::IgnoreCase)) { Out.bHasInertia = true; Out.Inertia = EThermalInertia::Fast; }
                else if (Arg.Equals(TEXT("medium"), ESearchCase::IgnoreCase)) { Out.bHasInertia = true; Out.Inertia = EThermalInertia::Medium; }
                else if (Arg.Equals(TEXT("slow"),   ESearchCase::IgnoreCase)) { Out.bHasInertia = true; Out.Inertia = EThermalInertia::Slow; }
                else if (Arg.IsNumeric())
                {
                    const float Sec = FCString::Atof(*Arg);
                    if (Sec > 0.0f) { Out.TimeConstantOverride_s = Sec; }
                    else
                    {
                        UE_LOG(LogThermalWorld, Warning,
                            TEXT("Tag '%s' on '%s': non-positive time constant; using Medium."), *TagStr, *Actor.GetName());
                    }
                }
                else
                {
                    UE_LOG(LogThermalWorld, Warning,
                        TEXT("Tag '%s' on '%s': 2nd arg '%s' is not fast/medium/slow or a number of seconds; using Medium. ")
                        TEXT("(For a resistance-ODE object with a heat capacity, use RS_ThermalPhysics= instead.)"),
                        *TagStr, *Actor.GetName(), *Arg);
                }
            }
        }
        else  // bPhys: RS_ThermalPhysics=<C>[,<W>[,<vol_capacity>]] -> Tier 2.
        {
            Out.bSkipDynamics = false;
            Out.bDirectional  = bIsDirectionalLight;
            Out.DynamicsMode  = EThermalDynamicsMode::Tier2Physics;
            if (Parts.Num() >= 2 && !Parts[1].TrimStartAndEnd().IsEmpty())
            {
                Out.HeatGenerationRate_W = TagHeat_W;
            }
            if (Parts.Num() >= 3 && !Parts[2].TrimStartAndEnd().IsEmpty())
            {
                Out.VolumetricHeatCapacity_J_per_m3K = FMath::Max(FCString::Atof(*Parts[2].TrimStartAndEnd()), 0.0f);
            }
        }

        // Trailing `key=value` material / dynamics overrides (any tag form, any order).
        // Known keys: eps=/emis= / alpha=/absorp= / svf= (M3.10.7);
        //             warmup= / cooldown= (seconds; M3.10.8 R11) — source ramp τs;
        //             enabled= (true|false|1|0; M3.10.8 R11) — initial bSourceEnabled state.
        for (const FString& KV : Kwargs)
        {
            FString Key, Val;
            if (!KV.Split(TEXT("="), &Key, &Val)) { continue; }
            Key.TrimStartAndEndInline(); Key.ToLowerInline();
            Val.TrimStartAndEndInline();
            // `enabled=` is the only bool kwarg — handle it before the IsNumeric gate.
            if (Key == TEXT("enabled"))
            {
                const FString LowerVal = Val.ToLower();
                if (LowerVal == TEXT("true")  || LowerVal == TEXT("1") || LowerVal == TEXT("yes") || LowerVal == TEXT("on"))  { Out.EnabledOverride = 1; }
                else if (LowerVal == TEXT("false") || LowerVal == TEXT("0") || LowerVal == TEXT("no")  || LowerVal == TEXT("off")) { Out.EnabledOverride = 0; }
                else
                {
                    UE_LOG(LogThermalWorld, Warning,
                        TEXT("Tag '%s' on '%s': override 'enabled=%s' not recognised (use true|false|1|0); ignoring."),
                        *TagStr, *Actor.GetName(), *Val);
                }
                continue;
            }
            if (!Val.IsNumeric())
            {
                UE_LOG(LogThermalWorld, Warning,
                    TEXT("Tag '%s' on '%s': override '%s' has a non-numeric value; ignoring."),
                    *TagStr, *Actor.GetName(), *KV);
                continue;
            }
            const float F = FCString::Atof(*Val);
            if      (Key == TEXT("eps")    || Key == TEXT("emis"))   { Out.Emissivity            = FMath::Clamp(F, 0.0f, 1.0f); }
            else if (Key == TEXT("alpha")  || Key == TEXT("absorp")) { Out.SolarAbsorptivity     = FMath::Clamp(F, 0.0f, 1.0f); }
            else if (Key == TEXT("svf"))                             { Out.SkyViewFactorOverride = FMath::Clamp(F, 0.0f, 1.0f); }
            else if (Key == TEXT("warmup"))                          { Out.WarmupTimeConstant_s   = FMath::Max(F, 0.0f); }
            else if (Key == TEXT("cooldown"))                        { Out.CooldownTimeConstant_s = FMath::Max(F, 0.0f); }
            else
            {
                UE_LOG(LogThermalWorld, Warning,
                    TEXT("Tag '%s' on '%s': unknown override key '%s' (known: eps/emis, alpha/absorp, svf, warmup, cooldown, enabled); ignoring."),
                    *TagStr, *Actor.GetName(), *Key);
            }
        }

        return true;
    }

    /** Parse the first thermal-object tag of `Actor`'s tags that parses (ParseThermalTag): fills
     *  `Out` and returns true; false when none does, or with no actor. */
    bool ParseThermalTagsForActor(const AActor* Actor, FParsedThermalTag& Out)
    {
        if (!Actor) { return false; }
        for (const FName& Tag : Actor->Tags)
        {
            if (ParseThermalTag(Tag.ToString(), *Actor, Out)) { return true; }
        }
        return false;
    }

    /**
     * Parse `RS_ThermalOccluder=<transmissivity>[,<thickness_m>]` from the
     * actor's tags. On success fills the out-params and returns true.
     * `bOutHasExplicitThickness` is true only when the second field is present
     * (which selects OverrideMeters; absent leaves it at BoundsAuto).
     */
    bool ParseThermalOccluderTagForActor(
        const AActor* Actor,
        float& OutTransmissivity,
        float& OutThickness_m,
        bool& bOutHasExplicitThickness)
    {
        bOutHasExplicitThickness = false;
        if (!Actor) { return false; }

        for (const FName& Tag : Actor->Tags)
        {
            const FString TagStr = Tag.ToString();
            FString Body;
            if (!FSensorExportUtils::ParseRsTag(TagStr, GThermalOccluderTagKey, Body)) { continue; }

            TArray<FString> Parts;
            Body.ParseIntoArray(Parts, TEXT(","), /*InCullEmpty=*/false);

            if (Parts.Num() < 1 || Parts[0].TrimStartAndEnd().IsEmpty())
            {
                UE_LOG(LogThermalWorld, Warning,
                    TEXT("Tag '%s' on '%s' missing transmissivity value; skipping."),
                    *TagStr, *Actor->GetName());
                continue;
            }

            OutTransmissivity = FMath::Clamp(FCString::Atof(*Parts[0].TrimStartAndEnd()), 0.0f, 1.0f);
            if (Parts.Num() >= 2 && !Parts[1].TrimStartAndEnd().IsEmpty())
            {
                OutThickness_m = FMath::Max(FCString::Atof(*Parts[1].TrimStartAndEnd()), 0.0f);
                bOutHasExplicitThickness = true;
            }
            return true;
        }
        return false;
    }

    /** Locate an existing UThermalObjectComponent on the actor, if any. */
    UThermalObjectComponent* FindExistingComponent(AActor* Actor)
    {
        if (!Actor) return nullptr;
        return Actor->FindComponentByClass<UThermalObjectComponent>();
    }

    /** Human-friendly actor name for logs: the editor label in editor builds
     *  (so the logs say `Cube_Behind_SolidWall`, not `StaticMeshActor_8`),
     *  falling back to the internal object name. */
    FString ActorLogName(const AActor* Actor)
    {
        if (!Actor) { return TEXT("<no-owner>"); }
#if WITH_EDITOR
        const FString Label = Actor->GetActorLabel(/*bCreateIfNone=*/false);
        return Label.IsEmpty() ? Actor->GetName() : Label;
#else
        return Actor->GetName();
#endif
    }

    // ---- The non-finite hold (testbed 2.1i, the owner's decision 2026-11-01) ----
    // ComputeEquilibrium_C returns a non-finite balance as it is (NaN, or an infinity past the snow
    // clamp), and it is right to: it is a pure function. Stored, that value spread — a level's T_C
    // to its T_deep_C and on into every reader, `get_thermal_levels` (whose schema says number: in
    // an editor build the reply check refuses it as -32603 reply_schema, elsewhere it goes out as
    // null) — and the convergence fold lost it. So a thermal state value keeps its LAST value when a
    // step would make it non-finite, and ONE Error per episode names the bad input. A held deep seed
    // holds a released level whole when its surface reads the ground (a ground term) — a pinned or
    // fixed ground-coupled level is not held whole: it publishes its blend state and only its deep
    // step waits — and holds nothing else; a held seed keeps the cold-start sentinel and is retried. The finite
    // path does the same arithmetic in the same order as before (the hold only tests the result).
    // Tests: RealisticSensors.Thermal.NonFiniteHold.*.

    /** Log a level's hold once per episode: `bLatch` is the level's own latch
     *  (FThermalLevel::bHoldingNonFinite / bDeepHoldingNonFinite), set here and cleared by the
     *  caller when the value next steps finite. The key is printed as the seed's cap warning
     *  prints it. `Input` null reads "the step": every input was finite and the result was not. */
    void LogLevelHeldOnce(bool& bLatch, const TCHAR* Where, const FThermalLevelKey& Key,
                          const TCHAR* What, const TCHAR* Input, const FString& Kept)
    {
        if (bLatch) { return; }
        bLatch = true;
        UE_LOG(LogThermalWorld, Error,
            TEXT("%s: level (scope=%d, name=%s, class=%u) %s is not finite (bad input: %s); it keeps its ")
            TEXT("last value (%s). One Error per episode: the next is logged after it steps finite again."),
            Where, (int32)Key.Scope, *Key.Name.ToString(), Key.ClassId, What,
            Input ? Input : TEXT("the step"), *Kept);
    }

    /** Fold one convergence delta into a running max WITHOUT losing a NaN. UE 5.8's `FMath::Max(A, B)`
     *  is `(B < A) ? A : B` (GenericPlatformMath.h), so `Max(NaN-so-far, finite)` returns the finite
     *  value and a NaN delta followed by any finite one read as converged. Here a NaN, once folded in, stays (and a NaN
     *  never tests `< tolerance`). For finite deltas the result is FMath::Max's, bit for bit. */
    void FoldMaxDelta(float& Acc, float Delta)
    {
        if (FMath::IsNaN(Delta) || Delta > Acc) { Acc = Delta; }
    }

    /** Does this level's surface READ its deep temperature? Exactly when the blend gets a ground
     *  weight: the level resolver hands it `GroundConductance_W_per_m2K(GroundThermalInertia_tiu)`
     *  (ResolveLevelInputs) and ComputeEquilibrium_C adds the T_d term only for h_g > 0. A level
     *  without one solves the same whatever `T_deep_C` holds, so a held deep seed must not freeze it. */
    bool LevelReadsGround(const FMaterialThermal& Mat)
    {
        return RS::Thermal::HasGroundTerm(Mat.GroundThermalInertia_tiu);
    }

    /**
     * One step of an absorption twin (ADR-0058): the surface's own equilibrium and relaxation, evaluated for the
     * surface with AbsorptionTwinStep more absorptivity.
     * @param In              The surface's resolved inputs of this step, TSelfC its temperature BEFORE the step.
     * @param SolarPerAlphaC  Its solar rise per unit of absorptivity, °C.
     * @param Slope_C         The twin's rise per unit of absorptivity before the step, °C.
     * @param NewT_C          The surface's own temperature after the step, °C.
     * @param Dt_s            The step, s.
     * @param Tau_s           Gives the twin's time constant from its blend's tau scale and total weight.
     * @param DeepSlope_C     The same rise of its deep temperature; 0 where no ground is read.
     * @return The twin's rise after the step, °C per unit of absorptivity; 0 when it is not finite (the surface's own
     *         hold has named the bad input).
     */
    float StepAbsorptionSlope(const FThermalEqInputs& In, float SolarPerAlphaC, float Slope_C, float NewT_C, float Dt_s,
                              TFunctionRef<float(float TauScale, float WeightTotal)> Tau_s, float DeepSlope_C = 0.0f)
    {
        const FThermalEqInputs Twin = RS::Thermal::AbsorptionTwinInputs(In, SolarPerAlphaC, Slope_C, DeepSlope_C);
        float TauScale = 1.0f;
        FThermalEqDetail Detail;
        const float TEq_C = ComputeEquilibrium_C(Twin, &TauScale, &Detail);
        const float TwinT_C = StepLevel_C(Twin.TSelfC, TEq_C, Tau_s(TauScale, Detail.WeightTotalWPerM2K), 1.0f, Dt_s);
        const float Next_C = (TwinT_C - NewT_C) / RS::Thermal::AbsorptionTwinStep;
        return FMath::IsFinite(Next_C) ? Next_C : 0.0f;
    }

    /**
     * An absorption twin's settled rise at an hour, for a seed: its own fixed point T <- T_eq(T), taken as the
     * surface's seed takes its own.
     * @param In              The surface's inputs at its seeded temperature.
     * @param SolarPerAlphaC  Its solar rise per unit of absorptivity, °C.
     * @param DeepSlope_C     The rise of its deep temperature per unit of absorptivity, °C.
     * @return The rise per unit of absorptivity, °C; 0 when it is not finite.
     */
    float SettleAbsorptionSlope(const FThermalEqInputs& In, float SolarPerAlphaC, float DeepSlope_C)
    {
        // The seeds' own budget; the tolerance is on the slope, so it is AbsorptionTwinStep times finer on the twin.
        constexpr int32 MaxPasses = 8;
        constexpr float ToleranceC = 1.0e-3f;
        float Slope_C = 0.0f;
        if (SolarPerAlphaC <= 0.0f && DeepSlope_C == 0.0f) { return Slope_C; }   // no sun: the same surface
        for (int32 Pass = 0; Pass < MaxPasses; ++Pass)
        {
            const float Next_C = (ComputeEquilibrium_C(RS::Thermal::AbsorptionTwinInputs(In, SolarPerAlphaC, Slope_C,
                                      DeepSlope_C)) - In.TSelfC) / RS::Thermal::AbsorptionTwinStep;
            if (!FMath::IsFinite(Next_C)) { return 0.0f; }
            const float Residual = FMath::Abs(Next_C - Slope_C);
            Slope_C = Next_C;
            if (Residual < ToleranceC) { break; }
        }
        return Slope_C;
    }

    /** A level's wet twin before its first rain: the level itself, with no film (RS ADR-0066). */
    FThermalWetTwin DryTwinOf(const FThermalLevel& L)
    {
        FThermalWetTwin Twin;
        Twin.T_C                   = L.T_C;
        Twin.T_deep_C              = L.T_deep_C;
        Twin.AbsorptionSlope_C     = L.AbsorptionSlope_C;
        Twin.DeepAbsorptionSlope_C = L.DeepAbsorptionSlope_C;
        return Twin;
    }

    /** The weather input of a film that is not a number; nullptr when all are. The equilibrium's own are
     *  RS::Thermal::FirstNonFiniteInput's. */
    const TCHAR* FirstNonFiniteWeather(const FThermalEnvironment& Env)
    {
        if (!FMath::IsFinite(Env.Humidity_pct))           { return TEXT("Humidity_pct"); }
        if (!FMath::IsFinite(Env.PrecipitationIntensity)) { return TEXT("PrecipitationIntensity"); }
        if (!FMath::IsFinite(Env.Wetness))                { return TEXT("Wetness"); }
        return nullptr;
    }

    /**
     * Advance a level's wet twin after the level itself (RS ADR-0066): it is born with the first rain, steps with the level's own
     * inputs, and goes when it is the dry surface again. Writes L.WetTwin and nothing else of the level. A level in no rain, with
     * no twin, ends at the first test.
     * @param Key             The level's key, for the Error of a hold.
     * @param L               The level, already stepped.
     * @param Before          The level before that step (DryTwinOf): what a twin starts as.
     * @param In              The level's resolved inputs of the step.
     * @param SolarPerAlphaC  Its solar rise per unit of absorptivity, °C.
     * @param Env             The environment they were resolved from.
     * @param Dt_s            The step, s.
     * @param bSettle         No time passes, or none that counts (a cold start, a steady-state solve): in rain the surface holds all
     *                        the water it can and is in balance with it, and without rain it is dry. A solve asks this at each of
     *                        its iterations and goes on from where the last one settled; a cold start starts from the dry surface.
     * @return True when the step was not finite and the twin was held.
     */
    bool AdvanceWetTwin(const FThermalLevelKey& Key, FThermalLevel& L, const FThermalWetTwin& Before, const FThermalEqInputs& In,
                        float SolarPerAlphaC, const FThermalEnvironment& Env, double Dt_s, bool bSettle)
    {
        namespace Wet = RS::Thermal::Wet;
        const bool bByHand = Env.Wetness >= 0.0f;
        const bool bRain   = Env.PrecipitationType == EPrecipitationType::Rain && Env.PrecipitationIntensity > 0.0f;
        const bool bWetted = bByHand ? Env.Wetness > 0.0f : bRain;
        if (!bWetted && !L.WetTwin.IsSet()) { return false; }

        Wet::FSurface Surface;
        Surface.Hold_mm           = L.Mat.GetWaterHold_mm();
        Surface.SolarAbsorptivity = FMath::Clamp(L.Mat.SolarAbsorptivity, 0.0f, 1.0f);
        Surface.SolarPerAlphaC    = SolarPerAlphaC;
        Surface.GroundInertia_tiu = L.Mat.GroundThermalInertia_tiu;
        Surface.PresetTau_s       = L.Mat.GetTauSeconds();
        if (Surface.Hold_mm <= 0.0f || (bSettle && !bWetted)) { L.WetTwin.Reset(); return false; }

        Wet::FWeather Weather;
        Weather.Rain_mm_per_h = bRain ? Env.PrecipitationIntensity : 0.0f;
        Weather.Humidity_pct  = Env.Humidity_pct;
        Weather.RainC         = Wet::WetBulb_C(Env.AirTemperature_C, Env.Humidity_pct);
        Weather.HeldShare     = bByHand ? Env.Wetness : -1.0f;

        // A pinned or fixed level's twin has the level's temperature; only its film steps.
        const bool bGiven = L.bPinned || L.Mat.bFixedTemperature;
        FThermalWetTwin Twin = bSettle ? DryTwinOf(L) : L.WetTwin.Get(Before);
        // A cold start is a step of 0 s and stays with the dry surface: a seed does not depend on what was before it.
        if (bSettle && Dt_s > 0.0 && L.WetTwin.IsSet()) { Twin.T_C = L.WetTwin->T_C; }
        if (bGiven)
        {
            const double Water_mm = Twin.Water_mm;
            const float  Share    = Twin.WetShare;
            Twin = DryTwinOf(L);
            Twin.Water_mm = Water_mm;
            Twin.WetShare = Share;
        }

        const TCHAR* BadInput = FirstNonFiniteWeather(Env);
        bool bFinite = BadInput == nullptr;
        auto Take = [&Twin, &BadInput, &bFinite](const Wet::FResult& Step)
        {
            if (!FMath::IsFinite(Step.T_C) || !FMath::IsFinite(Step.Water_mm) || !FMath::IsFinite(Step.SolarDilution))
            {
                BadInput = RS::Thermal::FirstNonFiniteInput(Step.Balance.In);
                bFinite  = false;
                return;
            }
            Twin.T_C      = Step.T_C;
            Twin.Water_mm = Step.Water_mm;
            Twin.WetShare = Step.Share;
        };

        if (bFinite && bSettle)
        {
            const Wet::FResult Settled = Wet::SettleFilm(In, Surface, Weather, Twin.T_C, Twin.T_deep_C, bGiven);
            Take(Settled);
            if (bFinite && !bGiven)
            {
                Twin.AbsorptionSlope_C = SettleAbsorptionSlope(Settled.Balance.In, Settled.Balance.SolarPerAlphaC,
                                                               Twin.DeepAbsorptionSlope_C);
                Twin.Sun = Wet::SettledSunFactors(Surface, Settled, L.LastSolvedSolarDilution);
            }
        }
        else if (bFinite)
        {
            // A film takes short steps, whatever the clock's. Without one the twin takes the level's own step, so that it comes to
            // the level and not to a finer solution of the same surface. A wetness set by hand is there at once, so with a clock that
            // stands still it takes one step of 0 s.
            const bool  bFilm  = bWetted || Twin.Water_mm > 0.0;
            const int32 Steps  = FMath::Max(bFilm ? Wet::NumSteps(Dt_s) : (Dt_s > 0.0 ? 1 : 0), bByHand ? 1 : 0);
            const float Step_s = Steps > 0 ? static_cast<float>((bFilm ? FMath::Min(Dt_s, Wet::LongestSpan_s) : Dt_s) / Steps) : 0.0f;
            for (int32 i = 0; i < Steps && bFinite; ++i)
            {
                const Wet::FResult Step = Wet::StepFilm(In, Surface, Weather, Twin.Water_mm, Twin.T_C, Twin.T_deep_C, Step_s, bGiven);
                Take(Step);
                if (!bFinite || bGiven || Step_s <= 0.0f) { continue; }
                Twin.AbsorptionSlope_C = StepAbsorptionSlope(Step.Balance.In, Step.Balance.SolarPerAlphaC, Twin.AbsorptionSlope_C,
                    Twin.T_C, Step_s, [&Step](float, float TwinWeight) { return Step.Balance.Tau_s(TwinWeight); },
                    Twin.DeepAbsorptionSlope_C);
                Twin.Sun = Wet::StepSunFactors(Twin.Sun, Wet::SettledSunFactors(Surface, Step, L.LastSolvedSolarDilution), Step.Tau_s, Step_s);
                // The level's own order: the ground stands still while the surface moves, then follows it.
                Twin.T_deep_C              = RS::Thermal::StepDeep_C(Twin.T_deep_C, Twin.T_C, Step_s);
                Twin.DeepAbsorptionSlope_C = RS::Thermal::StepDeep_C(Twin.DeepAbsorptionSlope_C, Twin.AbsorptionSlope_C, Step_s);
            }
        }

        if (!bFinite)
        {
            // The level's rule: what is not finite is not taken, and one Error says why.
            if (!L.WetTwin.IsSet()) { L.WetTwin = Before; }
            LogLevelHeldOnce(L.WetTwin->bHoldingNonFinite, TEXT("AdvanceLevels"), Key, TEXT("the wet surface"), BadInput,
                FString::Printf(TEXT("%.4f C with %.4f mm of water"), L.WetTwin->T_C, L.WetTwin->Water_mm));
            return true;
        }
        Twin.bHoldingNonFinite = false;
        Twin.bWetted = bWetted;

        const bool bSame = Twin.Sun.IsDry() && FMath::Abs(Twin.T_C - L.T_C) < Wet::SameWithin_C
            && (!LevelReadsGround(L.Mat) || FMath::Abs(Twin.T_deep_C - L.T_deep_C) < Wet::SameWithin_C);
        if (!bWetted && Twin.Water_mm <= 0.0 && bSame) { L.WetTwin.Reset(); }
        else                                            { L.WetTwin = Twin; }
        return false;
    }

    /**
     * R10 (M3.10.8): forced-convection model. The effective convective coefficient combines a
     * still-air baseline with a wind-driven term:
     *
     *   h_c_effective = h_natural + M · K · |v_rel|^0.8
     *
     * where `h_natural` is the env profile's `ConvectionCoefficient_W_per_m2K`, K=5 W/(m²·K)·(m/s)^-0.8
     * (turbulent-flat-plate fit), and `v_rel = WindVelocity − Actor.GetVelocity()` in m/s
     * (omnidirectional magnitude — RS doesn't model parallel-vs-perpendicular flow). So a still
     * pole in 5 m/s wind and a drone flying through still air at 5 m/s see the same forced bump.
     * Roughly doubles a typical outdoor h_c=10 at v=5 m/s.
     *
     * `M` is the object's own shape multiplier on the forced term
     * (`UThermalObjectComponent::ForcedConvectionMultiplier`: a radiator fin gets more forced
     * convection per unit |v| than a smooth car body — Nusselt-vs-Reynolds shape dependence).
     * 1 by default, and for everything that is not a component (a level, the wet-ground target):
     * the fit as it stands. Test: RealisticSensors.Thermal.ForcedConvectionMultiplier.
     *
     * Engineering notes: Ref: ASHRAE Fundamentals (h_o = h_c + h_r); EN ISO 6946 (R_se); Jürges 1924
     * (h_c ≈ 5.7+3.8·v, the linear-in-v variant). Good through ~Mach 0.3 (~100 m/s); beyond that
     * aerodynamic recovery heating dominates (T_recovery = T_air·(1 + 0.178·M²), turbulent r≈0.89)
     * and would need a separate model — out of scope until a use case surfaces.
     *
     * TODO(feature): high-Mach aerodynamic recovery temperature (the air at the skin is much warmer
     *   than the freestream because of compression — supersonic aircraft skin heating).
     */
    // K itself now lives in Thermal/ThermalEquilibrium.cpp — the pure equilibrium applies
    // the same fit, so there is one definition of the constant and one of the |v_rel| it
    // consumes. `ComputeEquilibriumTemp_C` resolves v_rel and hands it across; every other
    // caller still wants the finished h_c_eff and uses the helper below.

    /** |v_rel| in m/s: wind minus the actor's own motion. UE world units are centimetres by
     *  default and AActor::GetVelocity() returns cm/s, while WindVelocity is m/s per its doc —
     *  convert before differencing. Omnidirectional magnitude (no parallel-vs-perpendicular flow). */
    static float ComputeRelativeAirSpeed_m_per_s(const FThermalEnvironment& Env, const AActor* Actor)
    {
        const FVector V_obj_m_per_s = Actor ? (Actor->GetVelocity() * 0.01f) : FVector::ZeroVector;
        return FVector(Env.WindVelocity - V_obj_m_per_s).Size();
    }

    /** The component's shape multiplier on the forced term, as every consumer reads it: through
     *  the one sanitiser (floored at 0 — a negative authored value is no forced term, never a
     *  negative coefficient — and 1 if not finite). */
    static float ResolveForcedConvectionMultiplier(const UThermalObjectComponent* Comp)
    {
        return Comp ? RS::Thermal::SanitizeForcedConvectionMultiplier(Comp->ForcedConvectionMultiplier) : 1.0f;
    }

    /** ForcedMultiplier: ResolveForcedConvectionMultiplier of the component the coefficient is
     *  for; 1 where there is none. */
    static float ComputeEffectiveConvectionCoeff(const FThermalEnvironment& Env, const AActor* Actor, float ForcedMultiplier)
    {
        const float h_natural = FMath::Max(Env.ConvectionCoefficient_W_per_m2K, 0.0f);
        return h_natural + GForcedConvectionK_W_per_m2K_per_m_per_s_to_0p8 * ForcedMultiplier
            * FMath::Pow(ComputeRelativeAirSpeed_m_per_s(Env, Actor), 0.8f);
    }

    // R14 slice 6 — Coverage threshold above which a condition's BulkTempClamp_C is
    // active. Below threshold, the clamp is ignored. v1 picks 0.1 ("any meaningful
    // snow → clamp"); ADR-0006 §Open questions notes this needs tuning when per-pixel
    // snow accumulation lands.
    constexpr float kClampActivationThreshold = 0.1f;

    // R14 slice 6 — resolve effective T_clamp from a TArray of FSurfaceCondition.
    // Composition rule (ADR-0006 §Composition): minimum across stacked conditions
    // where Coverage > activation threshold ("most aggressive cold-layer wins").
    // Returns TNumericLimits<float>::Max() when no condition is active (= "no clamp").
    // Lives here in the top anon namespace (with ComputeEffectiveConvectionCoeff) so
    // StepODE further down the file can see it before EvaluateSurfaceConditions is
    // defined — file ordering, not a real coupling to the convection helper.
    static float ResolveClampFromConds(const TArray<FSurfaceCondition>& Conds)
    {
        float ClampMin = TNumericLimits<float>::Max();
        for (const FSurfaceCondition& C : Conds)
        {
            if (C.Coverage > kClampActivationThreshold && C.BulkTempClamp_C < ClampMin)
            {
                ClampMin = C.BulkTempClamp_C;
            }
        }
        return ClampMin;
    }


    /** Push parsed tag values onto an existing component. Factored out so the editor-side
     *  authoring path (UThermalWorldSubsystem::ApplyThermalTagToComponent) and the runtime
     *  tag-synth path (RescanActorForThermalTags below) share one definition — no drift if
     *  the tag grammar grows. */
    static void ApplyParsedTagToComponent(const FParsedThermalTag& P, UThermalObjectComponent* Component)
    {
        if (!Component) { return; }
        Component->Temperature_C        = P.Temperature_C;
        Component->HeatGenerationRate_W = P.HeatGenerationRate_W;
        Component->bSkipDynamics        = P.bSkipDynamics;
        // M3.10.6a: tag-synthesised non-directional objects use the MeshBounds shape so their
        // surface area / heat capacity come from the actor's actual geometry, not a placeholder.
        Component->Shape                = P.bDirectional ? EThermalSourceShape::Directional
                                                         : EThermalSourceShape::MeshBounds;
        // M3.10.6b: dynamics mode + Tier-1 inertia.
        Component->DynamicsMode = P.DynamicsMode;
        if (P.bHasInertia)
        {
            Component->ThermalInertia        = P.Inertia;
            Component->ThermalTimeConstant_s = 0.0f;  // preset wins
        }
        else if (P.TimeConstantOverride_s > 0.0f)
        {
            Component->ThermalTimeConstant_s = P.TimeConstantOverride_s;
        }
        if (P.VolumetricHeatCapacity_J_per_m3K > 0.0f)
        {
            Component->HeatCapacityMode                 = EThermalHeatCapacityMode::Volumetric;
            Component->VolumetricHeatCapacity_J_per_m3K = P.VolumetricHeatCapacity_J_per_m3K;
        }
        // M3.10.7 material-override kwargs.
        if (P.Emissivity            >= 0.0f) { Component->Emissivity            = P.Emissivity; }
        if (P.SolarAbsorptivity     >= 0.0f) { Component->SolarAbsorptivity     = P.SolarAbsorptivity; }
        if (P.SkyViewFactorOverride >= 0.0f) { Component->SkyViewFactorOverride = P.SkyViewFactorOverride; }
        // M3.10.8 R11 source warm-up / cool-down + initial enabled state.
        if (P.WarmupTimeConstant_s   >= 0.0f) { Component->WarmupTimeConstant_s   = P.WarmupTimeConstant_s; }
        if (P.CooldownTimeConstant_s >= 0.0f) { Component->CooldownTimeConstant_s = P.CooldownTimeConstant_s; }
        if (P.EnabledOverride        >= 0)    { Component->bSourceEnabled        = (P.EnabledOverride != 0); }
        // Re-seed so re-tagging visibly resets to the new authored Temperature_C.
        Component->CurrentT_bulk_C = P.Temperature_C;
        Component->AbsorptionSlope_C = 0.0f;
    }
}

UThermalWorldSubsystem::UThermalWorldSubsystem()
{
}

bool UThermalWorldSubsystem::ShouldCreateSubsystem(UObject* Outer) const
{
    // Match USensorWorldSubsystem's policy: create for any UWorld instance.
    // The subsystem stays inert until a UThermalObjectComponent registers,
    // so cost in worlds without thermal content is negligible.
    return Super::ShouldCreateSubsystem(Outer);
}

void UThermalWorldSubsystem::Initialize(FSubsystemCollectionBase& Collection)
{
    Super::Initialize(Collection);

    // Hook world begin-play so we run the initial tag synthesis pass after
    // all level-placed actors have completed BeginPlay (and any
    // construction-script tag insertion has settled).
    if (UWorld* World = GetWorld())
    {
        WorldBeginPlayHandle = World->OnWorldBeginPlay.AddUObject(
            this, &UThermalWorldSubsystem::HandleWorldBeginPlay);
        // ...and what comes after that pass (ReadLateActorTags).
        ActorSpawnedHandle = World->AddOnActorSpawnedHandler(
            FOnActorSpawned::FDelegate::CreateUObject(this, &UThermalWorldSubsystem::HandleActorSpawned));
        LevelAddedHandle = FWorldDelegates::LevelAddedToWorld.AddUObject(this, &UThermalWorldSubsystem::HandleLevelAdded);
    }
}

void UThermalWorldSubsystem::Deinitialize()
{
    if (UWorld* World = GetWorld())
    {
        if (WorldBeginPlayHandle.IsValid())
        {
            World->OnWorldBeginPlay.Remove(WorldBeginPlayHandle);
            WorldBeginPlayHandle.Reset();
        }
        World->RemoveOnActorSpawnedHandler(ActorSpawnedHandle);
        ActorSpawnedHandle.Reset();
    }
    FWorldDelegates::LevelAddedToWorld.Remove(LevelAddedHandle);
    LevelAddedHandle.Reset();
    LateActors.Reset();
    LabelsToRead.Reset();
    WatchedVehicles.Reset();

    if (ShadowHistory)
    {
        ShadowHistory->Release();
        ShadowHistory = nullptr;
    }

    // Tear down the sun-shadow depth capture host (ADR-0014).
    if (SunShadowHostActor)
    {
        SunShadowHostActor->Destroy();
        SunShadowHostActor = nullptr;
        SunShadowCapture = nullptr;
    }

    RegisteredComponents.Reset();
    NonFiniteHeldComponents.Reset();
    TimeSource.Reset();   // the owner does not outlive the world it was installed on

    // The last moment a stuck cold-start scope can be reported. It should be impossible (every
    // holder is RAII and dies with its walk or init), and if it ever is not, the symptom is silent:
    // no level created after the stick would ever seed, so under a frozen clock it renders the 25 C
    // struct default. The world going away is also the ONE place the depth and the owed seed are
    // reset: a sensor shutting down resets only its own count (UThermalSensor::ShutdownMaterialMode).
    ensureMsgf(ColdStartScopeDepth == 0,
        TEXT("ThermalWorldSubsystem: deinitializing with %d cold-start scope(s) still open — a walk "
             "or an init did not release."),
        ColdStartScopeDepth);
    ColdStartScopeDepth = 0;
    bColdStartOwed      = false;
    Super::Deinitialize();
}

void UThermalWorldSubsystem::HandleWorldBeginPlay()
{
    // RS ADR-0048 decision 8: the run file, applied here because this is after every actor's BeginPlay
    // (so every volume in a loaded level has registered, AWeatherEnvironmentVolume::BeginPlay) and before
    // the world's first tick. Ref: UWorld::BeginPlay, Engine/Source/Runtime/Engine/Private/World.cpp:6174
    // (GameMode->StartPlay, which dispatches every actor's BeginPlay: AWorldSettings::NotifyBeginPlay,
    // WorldSettings.cpp:370-374) and :6181 (OnWorldBeginPlay.Broadcast, this handler), UE 5.8; UEngine::
    // LoadMap calls BeginPlay before it returns (UnrealEngine.cpp:16661), the engine loop ticks after.
    // NOTE: a world subsystem's own OnWorldBeginPlay override runs BEFORE StartPlay (World.cpp:6165-6169),
    // when no volume has registered yet: not that hook. Being after them, every actor's BeginPlay ran on
    // the AUTHORED values. That is fine for what reads the environment through this subsystem: the
    // env-field bake is keyed by a signature the overrides are part of, so the first bake after this
    // re-bakes (Thermal.EnvOverrides.OverrideRebakesField). A surface temperature something seeded during
    // BeginPlay is not re-seeded, as set_environment never re-seeds one (decision 6). Applied before the
    // rescan and before the first tick.
    RS::Thermal::EnvRunFile::ApplyAtBeginPlay(*this);
    RescanWorldForThermalTags();
    if (bEnablePhysics) { ReadAllVehicleLabels(); }   // now, not at the tick: a sequence moves its cars in the first step already
}

void UThermalWorldSubsystem::NotifyOwnerMutated(UThermalObjectComponent* Component) const
{
    // Gap D wire-up (ADR-0005): the owning actor's thermal authoring state
    // changed (component registered / unregistered / re-parsed). Tell sensors
    // to refresh their per-actor caches via M3.9's existing dispatch
    // pipeline. Uses DispatchActorRescan (the dispatch primitive), NOT
    // NotifyActorMutated — the synth phase of the latter would re-walk tags
    // and could resurrect a component we just removed on the Unregister path.
    if (!Component) { return; }
    AActor* Owner = Component->GetOwner();
    if (!Owner) { return; }
    UWorld* World = GetWorld();
    if (!World) { return; }
    if (USensorWorldSubsystem* SensorSubsys = World->GetSubsystem<USensorWorldSubsystem>())
    {
        SensorSubsys->DispatchActorRescan(Owner);
    }
}

void UThermalWorldSubsystem::RegisterThermalObject(UThermalObjectComponent* Component)
{
    if (!Component) return;

    // Avoid duplicate registration. WeakObjectPtr equality compares the
    // underlying UObject; safe across actor garbage collection.
    for (const TWeakObjectPtr<UThermalObjectComponent>& Existing : RegisteredComponents)
    {
        if (Existing.Get() == Component)
        {
            return;
        }
    }

    RegisteredComponents.Add(Component);

    // Re-arm the [NoSun] fence: a sun that registers late FIXES the scene, and if the world
    // ever loses it again that is worth saying a second time. Registration order is
    // undefined, so "no sun yet" at any single moment is not evidence of a sunless scene —
    // which is exactly why the warning fires from the resolve path, not from here.
    if (Component->IsDirectional()) { bWarnedNoDirectionalSource = false; }

    // Under an outside owner a directional source arriving is either the owner's own sun (the
    // sun RS uses changes) or a rival of it. ReviewOwnerSun says which, once.
    if (Component->IsDirectional()) { ReviewOwnerSun(Component); }

    UE_LOG(LogThermalWorld, Verbose,
        TEXT("Registered ThermalObjectComponent on '%s' (T=%.1fC, Shape=%d, Mode=%s%s, count=%d)"),
        Component->GetOwner() ? *Component->GetOwner()->GetName() : TEXT("<no-owner>"),
        Component->Temperature_C,
        static_cast<int32>(Component->Shape),
        Component->bSkipDynamics ? TEXT("fixed")
            : (Component->DynamicsMode == EThermalDynamicsMode::Tier1Relaxation ? TEXT("T1") : TEXT("T2")),
        Component->bSkipDynamics ? TEXT("") : *FString::Printf(TEXT(",tau=%.0fs"), Component->GetThermalTimeConstant_s()),
        RegisteredComponents.Num());

    // A Tier-1 (relaxation) object does READ HeatGenerationRate_W, but not as Tier 2 does: the
    // resolver hands it to the equilibrium (ResolveComponentInputs: QGenW), where it is a steady
    // rise Q / (W_env · A_surf) of the temperature the object relaxes toward
    // (ComputeEquilibrium_C) — never a flux integrated against the object's heat capacity. Said
    // at registration, because "self-heating" usually means the second.
    if (!Component->bSkipDynamics
        && Component->DynamicsMode == EThermalDynamicsMode::Tier1Relaxation
        && !FMath::IsNearlyZero(Component->HeatGenerationRate_W))
    {
        UE_LOG(LogThermalWorld, Warning,
            TEXT("'%s' is a Tier-1 (relaxation) thermal object with HeatGenerationRate_W=%.1f: Tier 1 does not integrate ")
            TEXT("it against a heat capacity — it raises the equilibrium the object relaxes toward by Q / (W_env x surface ")
            TEXT("area), a steady rise that shrinks as wind or radiative exchange grows. Use DynamicsMode=Tier2Physics ")
            TEXT("(or an RS_ThermalPhysics= tag) for self-heating dynamics with the object's own heat capacity."),
            *ActorLogName(Component->GetOwner()), Component->HeatGenerationRate_W);
    }

    // Gap D (ADR-0005): tell sensors the owning actor's thermal authoring
    // state changed. Last so the registry is fully consistent first.
    NotifyOwnerMutated(Component);
}

void UThermalWorldSubsystem::UnregisterThermalObject(UThermalObjectComponent* Component)
{
    if (!Component) return;

    const int32 RemovedCount = RegisteredComponents.RemoveAll(
        [Component](const TWeakObjectPtr<UThermalObjectComponent>& Existing)
        {
            return !Existing.IsValid() || Existing.Get() == Component;
        });
    NonFiniteHeldComponents.Remove(Component);   // a re-registration starts a new episode

    if (RemovedCount > 0)
    {
        UE_LOG(LogThermalWorld, Verbose,
            TEXT("Unregistered ThermalObjectComponent (count=%d)"),
            RegisteredComponents.Num());

        // Under an outside owner, losing the owner's sun hands the sun to a rival: say so.
        ReviewOwnerSun(nullptr);

        // Gap D (ADR-0005): only notify when we actually removed something —
        // a duplicate-unregister shouldn't fire a phantom dispatch. The owner
        // pointer is still resolvable because the component object hasn't
        // been GC'd yet (DestroyComponent → pending-kill → EndPlay → here).
        NotifyOwnerMutated(Component);
    }
}

void UThermalWorldSubsystem::RegisterThermalUse(UThermalUseComponent* Component)
{
    if (Component) { ThermalUses.AddUnique(Component); }
}

void UThermalWorldSubsystem::UnregisterThermalUse(UThermalUseComponent* Component)
{
    ThermalUses.RemoveAll([Component](const TWeakObjectPtr<UThermalUseComponent>& Use) { return !Use.IsValid() || Use.Get() == Component; });
    if (Component && !Component->bMadeForPrints) { ReadLabelLater(Component->GetOwner()); }   // nobody speaks for its actor any more: the label does
}

void UThermalWorldSubsystem::AdvanceThermalUses(const double Dt_s)
{
    for (const TWeakObjectPtr<UThermalUseComponent>& Use : ThermalUses)
    {
        if (Use.IsValid()) { Use->Advance(Dt_s); }
    }
    // A labelled car that has cooled off gives its heat line back, and is watched again (RS ADR-0064).
    for (const TWeakObjectPtr<UThermalUseComponent>& Use : ThermalUses.FilterByPredicate([](const TWeakObjectPtr<UThermalUseComponent>& U) { return U.IsValid() && U->IsColdAgain(); }))
    {
        ReadLabelLater(Use->GetOwner());
        EndUse(*Use);
    }
    DropEmptyPrintHolders();
}

TArray<FSoftObjectPath> UThermalWorldSubsystem::UseRecipePaths()
{
    TArray<FSoftObjectPath> Paths;
    const FSoftObjectPath& Own = GetDefault<UThermalWorldSubsystem>()->UseRecipes;
    if (!Own.IsNull()) { Paths.Add(Own); }
    Paths.Add(FSoftObjectPath(TEXT("/RealisticSensors/SensorPresets/Thermal/Use/DA_ThermalUseRecipes.DA_ThermalUseRecipes")));
    return Paths;
}

TArray<UThermalUseRecipes*> UThermalWorldSubsystem::LoadUseRecipes()
{
    check(IsInGameThread());
    static TSet<FSoftObjectPath> Said;   // once a path, not at every car
    TArray<UThermalUseRecipes*> Assets;
    for (const FSoftObjectPath& Path : UseRecipePaths())
    {
        if (UThermalUseRecipes* const Asset = Cast<UThermalUseRecipes>(Path.TryLoad())) { Assets.Add(Asset); continue; }
        bool bSaid = false;
        Said.Add(Path, &bSaid);
        if (!bSaid)
        {
            UE_LOG(LogThermalWorld, Error, TEXT("Heat from use: '%s' does not load as an asset of recipes (ThermalUseRecipes), so its recipes are ")
                TEXT("not known. The project's own is named by UseRecipes under [/Script/RealisticSensors.ThermalWorldSubsystem]."), *Path.ToString());
        }
    }
    return Assets;
}

const FThermalUseRecipe* UThermalWorldSubsystem::FindUseRecipe(TConstArrayView<UThermalUseRecipes*> Assets, const FName Name)
{
    for (const UThermalUseRecipes* Asset : Assets)
    {
        if (const FThermalUseRecipe* const Recipe = Asset ? Asset->Find(Name) : nullptr) { return Recipe; }
    }
    return nullptr;
}

TArray<FName> UThermalWorldSubsystem::UseRecipeNames()
{
    TArray<FName> Names;
    const TArray<UThermalUseRecipes*> Assets = LoadUseRecipes();
    for (int32 i = Assets.Num() - 1; i >= 0; --i)
    {
        for (const FThermalUseRecipe& Recipe : Assets[i]->Recipes) { if (!Recipe.Name.IsNone()) { Names.AddUnique(Recipe.Name); } }
    }
    return Names;
}

bool UThermalWorldSubsystem::HasUseTag(const AActor& Actor)
{
    FString Value;
    return Actor.Tags.ContainsByPredicate([&Value](const FName& Tag) { return FSensorExportUtils::ParseRsTag(Tag.ToString(), GThermalUseTagKey, Value); });
}

bool UThermalWorldSubsystem::ReadUseTag(AActor& Actor)
{
    using namespace RS::Thermal::Use;
    UThermalUseComponent* Component = Actor.FindComponentByClass<UThermalUseComponent>();
    bool bHasTag = false;
    for (const FName& Tag : Actor.Tags)
    {
        const FString Text = Tag.ToString();
        FString Value, Problem;
        if (!FSensorExportUtils::ParseRsTag(Text, GThermalUseTagKey, Value)) { continue; }
        bHasTag = true;
        FUseTag Parsed;
        if (!ParseTag(Value, UseRecipeNames(), Parsed, Problem))
        {
            UE_LOG(LogThermalWorld, Error, TEXT("Tag '%s' on '%s': %s; the tag is refused and nothing is applied."),
                *Text, *ActorLogName(&Actor), *Problem);
            continue;
        }
        if (Parsed.bOff)
        {
            if (Component && (Component->bMadeByTag || Component->IsByLabel())) { EndUse(*Component); }
            else if (Component && !Component->bMadeForPrints) { Component->ApplyTag(Parsed, Text); }
            return true;
        }
        if (!Component)
        {
            Component = NewObject<UThermalUseComponent>(&Actor);
            Component->bMadeByTag = true;
            Component->RegisterComponent();
            Actor.AddInstanceComponent(Component);
        }
        if (Component->bMadeForPrints || Component->IsByLabel())   // the tag's from now on
        {
            Component->bMadeForPrints = false;
            Component->bMadeByTag = true;
        }
        Component->ApplyTag(Parsed, Text);
        return true;
    }
    if (!bHasTag && Component)
    {
        if (Component->bMadeByTag) { EndUse(*Component); }
        else   // made by hand: it stays, and the same tag put back is read again
        {
            Component->AppliedTag.Reset();
            Component->NoLongerOff();
        }
    }
    return false;
}

void UThermalWorldSubsystem::EndUse(UThermalUseComponent& Component)
{
    if (Component.NumPrints() == 0)
    {
        Component.DestroyComponent();
        return;
    }
    Component.TakeUse(RS::Thermal::Use::FUseTag());   // no recipe: the prints stay
    Component.AppliedTag.Reset();
    Component.bMadeByTag = false;
    Component.bMadeForPrints = true;
}

void UThermalWorldSubsystem::RescanWorldForThermalTags()
{
    UWorld* World = GetWorld();
    if (!World) return;

    // Fresh scene config — let the occlusion diagnostics re-emit next step.
    WarnedUnmappedOccluders.Reset();

    int32 SynthesizedCount = 0;
    for (TActorIterator<AActor> It(World); It; ++It)
    {
        AActor* Actor = *It;
        if (!Actor) continue;
        if (Actor->Tags.Num() == 0) continue;

        if (RescanActorForThermalTags(Actor))
        {
            ++SynthesizedCount;
        }
    }
    // An actor whose last tag went is not walked above: the use component its tag made goes here.
    for (const TWeakObjectPtr<UThermalUseComponent>& Use : TArray<TWeakObjectPtr<UThermalUseComponent>>(ThermalUses))
    {
        AActor* const Owner = Use.IsValid() ? Use->GetOwner() : nullptr;
        if (Owner && Owner->Tags.Num() == 0) { ReadUseTag(*Owner); }
    }
    bReadAllLabels = true;

    UE_LOG(LogThermalWorld, Log,
        TEXT("RescanWorldForThermalTags: synthesized/updated %d component(s); registry=%d"),
        SynthesizedCount, RegisteredComponents.Num());
}

void UThermalWorldSubsystem::HandleActorSpawned(AActor* Actor)
{
    // Before the world plays, HandleWorldBeginPlay's pass reads everybody. Not read here: whoever spawns an actor often
    // gives it its tags just after.
    const UWorld* World = GetWorld();
    if (Actor && World && World->HasBegunPlay()) { LateActors.Add(Actor); }
}

void UThermalWorldSubsystem::HandleLevelAdded(ULevel* Level, UWorld* InWorld)
{
    // A streamed level's actors are loaded, not spawned: no spawn is broadcast for them (as for the recorder's names,
    // USensorWorldSubsystem::HandleLevelAddedForNames).
    if (!Level || InWorld != GetWorld() || !InWorld || !InWorld->HasBegunPlay()) { return; }
    for (AActor* Actor : Level->Actors)
    {
        if (!IsValid(Actor)) { continue; }
        if (Actor->Tags.Num() > 0) { LateActors.Add(Actor); }
        ReadLabelLater(Actor);   // a mesh can carry the label too
    }
}

void UThermalWorldSubsystem::ReadLateActorTags()
{
    if (LateActors.Num() == 0) { return; }
    // Taken first: a component made here is told to the sensors at once, and what they do may spawn.
    const TSet<TWeakObjectPtr<AActor>> Late = MoveTemp(LateActors);
    LateActors.Reset();
    for (const TWeakObjectPtr<AActor>& Weak : Late)
    {
        AActor* const Actor = Weak.Get();
        if (!Actor) { continue; }
        if (!Actor->HasActorBegunPlay()) { LateActors.Add(Weak); continue; }
        if (Actor->Tags.Num() > 0) { ReadThermalTags(*Actor, /*bOnlyNew=*/true); }
        ReadLabelLater(Actor);
    }
}

bool UThermalWorldSubsystem::RescanActorForThermalTags(AActor* Actor)
{
    if (!Actor) return false;
    LateActors.Remove(Actor);
    ReadLabelLater(Actor);
    return ReadThermalTags(*Actor, /*bOnlyNew=*/false);
}

bool UThermalWorldSubsystem::ReadThermalTags(AActor& ActorRef, const bool bOnlyNew)
{
    AActor* const Actor = &ActorRef;
    // What bOnlyNew leaves alone.
    const UThermalUseComponent* const Use = Actor->FindComponentByClass<UThermalUseComponent>();
    const bool bKeepUse      = bOnlyNew && Use && !Use->bMadeForPrints;
    const bool bKeepObject   = bOnlyNew && FindExistingComponent(Actor) != nullptr;
    const bool bKeepOccluder = bOnlyNew && Actor->FindComponentByClass<UThermalOccluderComponent>() != nullptr;

    // ---- Heat from use: RS_ThermalUse= (RS ADR-0061) ----
    bool bSynthesizedAnything = !bKeepUse && ReadUseTag(*Actor);

    // ---- Thermal object: RS_ThermalSource= / RS_ThermalDynamic= / RS_ThermalPhysics= ----
    if (!bKeepObject)
    {
        FParsedThermalTag P;
        if (ParseThermalTagsForActor(Actor, P))
        {
            UThermalObjectComponent* Component = FindExistingComponent(Actor);
            if (!Component)
            {
                // Synthesize, attach to root, register. RegisterComponent
                // triggers OnRegister -> RegisterThermalObject.
                Component = NewObject<UThermalObjectComponent>(Actor);
                if (Component)
                {
                    if (USceneComponent* RootComp = Actor->GetRootComponent())
                    {
                        Component->SetupAttachment(RootComp);
                    }
                    Component->RegisterComponent();
                    Actor->AddInstanceComponent(Component);
                }
                else
                {
                    UE_LOG(LogThermalWorld, Warning,
                        TEXT("Failed to NewObject<UThermalObjectComponent> for '%s'"),
                        *Actor->GetName());
                }
            }

            if (Component)
            {
                ApplyParsedTagToComponent(P, Component);
                bSynthesizedAnything = true;
            }
        }
    }

    // ---- Occluder: RS_ThermalOccluder= (Phase C) --------------------------
    if (!bKeepOccluder)
    {
        float Transmissivity = 0.0f;
        float Thickness_m = 0.0f;
        bool bHasExplicitThickness = false;

        if (ParseThermalOccluderTagForActor(Actor, Transmissivity, Thickness_m, bHasExplicitThickness))
        {
            UThermalOccluderComponent* Occ = Actor->FindComponentByClass<UThermalOccluderComponent>();
            if (!Occ)
            {
                // Pure data component — no transform, no registry. Register so
                // FindComponentByClass picks it up during occlusion traces.
                Occ = NewObject<UThermalOccluderComponent>(Actor);
                if (Occ)
                {
                    Occ->RegisterComponent();
                    Actor->AddInstanceComponent(Occ);
                }
                else
                {
                    UE_LOG(LogThermalWorld, Warning,
                        TEXT("Failed to NewObject<UThermalOccluderComponent> for '%s'"),
                        *Actor->GetName());
                }
            }

            if (Occ)
            {
                Occ->Transmissivity = Transmissivity;
                if (bHasExplicitThickness)
                {
                    Occ->ThicknessSource     = EThermalOccluderThicknessSource::OverrideMeters;
                    Occ->ThicknessOverride_m = Thickness_m;
                }
                else
                {
                    Occ->ThicknessSource = EThermalOccluderThicknessSource::BoundsAuto;
                }
                bSynthesizedAnything = true;
            }
        }
    }

    // ---- Weather coupling: RS_WeatherShelter= / RS_SurfaceCondition= (R14) ----
    //
    // These apply to actors with an existing UThermalObjectComponent (synthesised above or
    // editor-authored). Untagged actors aren't visited by the solver so shelter/condition
    // data on them is moot in v1 — revisit if a non-thermal sensor needs the same fields.
    if (!bKeepObject)
    {
        UThermalObjectComponent* Component = FindExistingComponent(Actor);
        if (Component)
        {
            bool bHadAnyWeatherTag = false;
            // Reset the authored list so re-running rescan after a tag removal converges
            // (mirrors the "re-seed" idiom in ApplyParsedTagToComponent).
            TArray<FAuthoredSurfaceCondition> NewAuthored;
            bool bShelter = false;
            bool bShelterTagSeen = false;

            for (const FName& Tag : Actor->Tags)
            {
                const FString TagStr = Tag.ToString();

                // RS_WeatherShelter=<true|false|1|0|yes|no|on|off>
                FString ShelterRaw;
                if (FSensorExportUtils::ParseRsTag(TagStr, TEXT("RS_WeatherShelter"), ShelterRaw))
                {
                    const FString Val = ShelterRaw.ToLower();
                    if      (Val == TEXT("true")  || Val == TEXT("1") || Val == TEXT("yes") || Val == TEXT("on"))  { bShelter = true;  bShelterTagSeen = true; }
                    else if (Val == TEXT("false") || Val == TEXT("0") || Val == TEXT("no")  || Val == TEXT("off")) { bShelter = false; bShelterTagSeen = true; }
                    else
                    {
                        UE_LOG(LogThermalWorld, Warning,
                            TEXT("Tag '%s' on '%s': value '%s' not recognised (true|false); ignoring."),
                            *TagStr, *Actor->GetName(), *Val);
                    }
                    continue;
                }

                // RS_SurfaceCondition=<kind>[,<coverage_or_auto>]
                FString Body;
                if (FSensorExportUtils::ParseRsTag(TagStr, TEXT("RS_SurfaceCondition"), Body))
                {
                    TArray<FString> Parts;
                    Body.ParseIntoArray(Parts, TEXT(","), /*InCullEmpty=*/false);
                    if (Parts.Num() < 1 || Parts[0].TrimStartAndEnd().IsEmpty())
                    {
                        UE_LOG(LogThermalWorld, Warning,
                            TEXT("Tag '%s' on '%s' missing <kind>; skipping."), *TagStr, *Actor->GetName());
                        continue;
                    }
                    FAuthoredSurfaceCondition Entry;
                    Entry.Kind = FName(*Parts[0].TrimStartAndEnd().ToLower());
                    if (Parts.Num() >= 2)
                    {
                        const FString CovRaw = Parts[1].TrimStartAndEnd().ToLower();
                        if (CovRaw == TEXT("auto") || CovRaw.IsEmpty())
                        {
                            Entry.Coverage = -1.0f;   // derive from world
                        }
                        else if (CovRaw.IsNumeric())
                        {
                            Entry.Coverage = FMath::Clamp(FCString::Atof(*CovRaw), 0.0f, 1.0f);
                        }
                        else
                        {
                            UE_LOG(LogThermalWorld, Warning,
                                TEXT("Tag '%s' on '%s': coverage '%s' not 'auto' or a number; using auto."),
                                *TagStr, *Actor->GetName(), *CovRaw);
                            Entry.Coverage = -1.0f;
                        }
                    }
                    else
                    {
                        Entry.Coverage = -1.0f;   // default = auto
                    }
                    NewAuthored.Add(Entry);
                    bHadAnyWeatherTag = true;
                    continue;
                }
            }

            // Only mutate on observed signal — preserves editor-authored values when no
            // tag is present (parallel to how the thermal-type parse only fires if a tag
            // matches).
            if (bShelterTagSeen)
            {
                Component->bWeatherSheltered = bShelter;
                bHadAnyWeatherTag = true;
            }
            if (bHadAnyWeatherTag)
            {
                Component->AuthoredSurfaceConditions = NewAuthored;
                bSynthesizedAnything = true;
            }
        }
    }

    return bSynthesizedAnything;
}

bool UThermalWorldSubsystem::SetTimeOfDayHours(float Hours)
{
    // The one door an outside caller has to the clock, so the one place the owner's claim
    // (ADR-0037) is enforced for them. The subsystem's own writers use the internal half.
    if (RefuseClockWriteIfOwned(TEXT("SetTimeOfDayHours"))) { return false; }
    // A NaN or infinite hour would wrap to NaN and be stored and broadcast (testbed 2.1i): refused
    // like the owner path (SnapToOwnerHour) refuses one. Test: RealisticSensors.Thermal.Hour.SetRefusesNonFinite.
    if (!FMath::IsFinite(Hours))
    {
        UE_LOG(LogThermalWorld, Warning,
            TEXT("SetTimeOfDayHours refused: the hour %f is not finite; the clock keeps %.4f h."), Hours, TimeOfDay_Hours);
        return false;
    }
    SetTimeOfDayHoursInternal(Hours);
    return true;
}

void UThermalWorldSubsystem::SetTimeOfDayHoursInternal(float Hours)
{
    TimeOfDay_Hours = WrapHours24(Hours);

    // EVERY runtime writer routes through here, which is exactly what makes this the one
    // place the fact can be recorded. A BeginPlay clock seed reads it and stands down: a
    // seed is a START hour, and once anything has chosen the hour at runtime a later-
    // arriving rig must not drag it back (see bClockWrittenAtRuntime's note).
    bClockWrittenAtRuntime = true;

    // Synchronous, in-call: a listener that re-aimed the sun on ITS next tick would
    // leave a window where a capture seeds levels at the old sun while the material
    // pattern already rides the new hour (the 2026-09-08 S07 finding, RS 4ea0d2f).
    OnTimeOfDayChanged.Broadcast(TimeOfDay_Hours);
}

void UThermalWorldSubsystem::SetTimeSource(TSharedPtr<IThermalTimeSource> Source)
{
    TimeSource = MoveTemp(Source);
    bOwnerSunReviewed = false;          // a new owner is a new statement about the sun
    bWarnedNonFiniteOwnerHour = false;
    if (!TimeSource)
    {
        UE_LOG(LogThermalWorld, Log,
            TEXT("[TimeSource] time of day is owned by RS again: TimeOfDayRate_hours_per_sec drives the clock (now %.3f h)."),
            TimeOfDay_Hours);
        return;
    }

    UE_LOG(LogThermalWorld, Log,
        TEXT("[TimeSource] time of day is owned by %s: the thermal clock follows it (owner physics clock %s), ")
        TEXT("TimeOfDayRate_hours_per_sec is ignored, and RS's own clock writers are refused (ADR-0037)."),
        *TimeSource->GetSourceName(), OwnerPhysicsClockName(OwnerPhysicsClock));

    // Put the owner's hour on RS's clock NOW, not at the first Tick: anything that reads the
    // clock before then (an RPC, a spin-up's "is this the owner's hour" test, a capture) would
    // otherwise read the hour RS last held. The contract makes this sample's ContinuousSeconds
    // 0 (it is the FIRST call), so there is no span to integrate and it is not read.
    const TSharedPtr<IThermalTimeSource> Owner = TimeSource;
    SnapToOwnerHour(Owner->Sample().TimeOfDayHours);

    ReviewOwnerSun(nullptr);
}

void UThermalWorldSubsystem::SetOwnerPhysicsClock(EThermalOwnerPhysicsClock Clock)
{
    const EThermalOwnerPhysicsClock Old = OwnerPhysicsClock;
    OwnerPhysicsClock = Clock;
    // A mid-session switch is invisible in sensor_config.json, which is written when the session
    // OPENS; only the per-frame thermal_stats carries the live value. Say so where it happens.
    const UWorld* World = GetWorld();
    const USensorWorldSubsystem* Sensors = World ? World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    if (Old != Clock && Sensors && Sensors->IsRecording())
    {
        UE_LOG(LogThermalWorld, Warning,
            TEXT("[TimeSource] owner physics clock changed %s -> %s while a recording session is active: ")
            TEXT("sensor_config.json keeps the value the session opened with; each frame's thermal_stats ")
            TEXT("owner_physics_clock carries the value it was captured under."),
            OwnerPhysicsClockName(Old), OwnerPhysicsClockName(Clock));
    }
    UE_LOG(LogThermalWorld, Log,
        TEXT("[TimeSource] owner physics clock = %s: under an outside owner thermal physics advances by %s."),
        OwnerPhysicsClockName(Clock),
        Clock == EThermalOwnerPhysicsClock::WorldSeconds
            ? TEXT("world seconds while the hour follows the owner")
            : TEXT("the owner's continuous seconds"));
}

const TCHAR* UThermalWorldSubsystem::OwnerPhysicsClockName(EThermalOwnerPhysicsClock Clock)
{
    switch (Clock)
    {
    case EThermalOwnerPhysicsClock::FollowOwner:  return TEXT("follow_owner");
    case EThermalOwnerPhysicsClock::WorldSeconds: return TEXT("world_seconds");
    default:                                      return TEXT("unknown");
    }
}

void UThermalWorldSubsystem::SnapToOwnerHour(float OwnerHours)
{
    // A NaN or infinite hour would poison TimeOfDay_Hours through the wrap and every level's
    // environment with it. Keep the last good hour and say so once per owner.
    if (!FMath::IsFinite(OwnerHours))
    {
        if (!bWarnedNonFiniteOwnerHour)
        {
            bWarnedNonFiniteOwnerHour = true;
            UE_LOG(LogThermalWorld, Error,
                TEXT("[TimeSource] %s returned a non-finite hour; the thermal clock keeps %.4f h until it returns ")
                TEXT("a finite one. (Once per owner.)"),
                TimeSource ? *TimeSource->GetSourceName() : TEXT("the time owner"), TimeOfDay_Hours);
        }
        return;
    }
    // The internal writer: the public one refuses under an owner.
    SetTimeOfDayHoursInternal(OwnerHours);
}

bool UThermalWorldSubsystem::SetTimeOfDayRate(float HoursPerSecond)
{
    if (RefuseClockWriteIfOwned(TEXT("SetTimeOfDayRate"))) { return false; }
    // NaN-safe: Max(NaN, 0) is 0, the frozen clock.
    TimeOfDayRate_hours_per_sec = FMath::Max(HoursPerSecond, 0.0f);
    return true;
}

bool UThermalWorldSubsystem::RefuseClockWriteIfOwned(const TCHAR* Writer, FString* OutMessage) const
{
    if (!TimeSource) { return false; }

    const FString Message = FString::Printf(
        TEXT("%s refused: the time of day is owned by %s (ADR-0037), so this call changed nothing ")
        TEXT("— move the owner's clock instead."),
        Writer, *TimeSource->GetSourceName());
    UE_LOG(LogThermalWorld, Error, TEXT("%s"), *Message);
    if (OutMessage) { *OutMessage = Message; }
    return true;
}

void UThermalWorldSubsystem::ReviewOwnerSun(const UThermalObjectComponent* NewlyRegistered)
{
    if (!TimeSource) { return; }
    // World teardown unregisters every component in no useful order; a "the sun changed" report
    // from it would be noise about a world that is going away.
    if (const UWorld* World = GetWorld(); World && World->bIsTearingDown) { return; }

    // The SAME question FindDirectionalSource answers, so the report cannot disagree with it.
    const UThermalObjectComponent* OwnerSun = TimeSource->GetSun();
    const UThermalObjectComponent* Effective = FindDirectionalSource();
    const bool bOwnerSunActive = OwnerSun && Effective == OwnerSun;

    const bool bChanged = !bOwnerSunReviewed
                       || ReviewedEffectiveSun.Get() != Effective
                       || bReviewedOwnerSunActive != bOwnerSunActive;
    if (bChanged)
    {
        bOwnerSunReviewed       = true;
        ReviewedEffectiveSun    = Effective;
        bReviewedOwnerSunActive = bOwnerSunActive;

        if (bOwnerSunActive)
        {
            // The owner's sun has just become the sun: every other directional source is now
            // scene content the solve ignores.
            for (const TWeakObjectPtr<UThermalObjectComponent>& Weak : RegisteredComponents)
            {
                const UThermalObjectComponent* Comp = Weak.Get();
                if (Comp && Comp != OwnerSun && Comp->IsDirectional()) { ReportRivalSun(OwnerSun, Comp); }
            }
        }
        else if (Effective)
        {
            // The owner aims no REGISTERED sun (none yet, or it was destroyed), so the solve falls
            // back to a sun the owner does not aim. A Warning, once per transition: an owner whose
            // sun registers a moment later is ordinary start-up order, not a fault.
            const FString Why = OwnerSun
                ? FString::Printf(TEXT("its sun %s.%s is not registered"),
                                  *GetNameSafe(OwnerSun->GetOwner()), *OwnerSun->GetName())
                : FString(TEXT("GetSun() is null"));
            UE_LOG(LogThermalWorld, Warning,
                TEXT("[TimeSource] %s aims no registered sun (%s); the sun RS uses is %s.%s, which %s does ")
                TEXT("not aim — the solve and the owner's sky disagree until the owner's sun registers."),
                *TimeSource->GetSourceName(), *Why,
                *GetNameSafe(Effective->GetOwner()), *Effective->GetName(), *TimeSource->GetSourceName());
        }
        return;
    }

    // Nothing changed about WHICH sun is used; a rival arriving under an active owner sun is
    // still a second sun, and is said once, as it arrives.
    if (bOwnerSunActive && NewlyRegistered && NewlyRegistered != OwnerSun && NewlyRegistered->IsDirectional())
    {
        ReportRivalSun(OwnerSun, NewlyRegistered);
    }
}

void UThermalWorldSubsystem::ReportRivalSun(const UThermalObjectComponent* OwnerSun,
                                            const UThermalObjectComponent* Rival) const
{
    const FString OwnerSunName = FString::Printf(TEXT("%s.%s"),
        *GetNameSafe(OwnerSun->GetOwner()), *OwnerSun->GetName());
    const FString RivalName = FString::Printf(TEXT("%s.%s"),
        *GetNameSafe(Rival->GetOwner()), *Rival->GetName());
    UE_LOG(LogThermalWorld, Error,
        TEXT("[TimeSource] two suns: %s aims %s; %s is also a directional source — only %s is used. ")
        TEXT("Remove the second directional thermal source (or its sun rig) from the scene."),
        *TimeSource->GetSourceName(), *OwnerSunName, *RivalName, *OwnerSunName);
}

float UThermalWorldSubsystem::WrapHours24(float Hours)
{
    float H = FMath::Fmod(Hours, 24.0f);
    if (H < 0.0f)
    {
        H += 24.0f;
        // NOTE: float32 — the largest float below 24 is 24 - 2^-19, so a remainder in [-9.54e-7, 0)
        // plus 24 rounds to 24.0, which is outside [0,24); that hour IS midnight (testbed 2.1i).
        // Test: RealisticSensors.Thermal.Hour.WrapStaysBelow24.
        if (H >= 24.0f) { H = 0.0f; }
    }
    return H;
}

EThermalClockSeedResult UThermalWorldSubsystem::TryClaimClockSeed(const UActorComponent* Seeder)
{
    // A null seeder is a CALLER bug, not a refusal: every refusal here names a real
    // component in a real report, and mapping null onto RefusedOtherSeeder would make a
    // programming error read as "another rig owns the clock" — a wrong, plausible answer.
    check(Seeder);

    // `.Get()` is the whole point of the weak pointer: a seeder that has been destroyed
    // reads null here and the claim passes to the next one, so a torn-down rig cannot
    // leave the clock permanently unseedable. That release is ALSO why the claim alone is
    // not enough — a streamed cell reload builds a new driver whose claim would be
    // granted — and why the runtime-written test below has to exist beside it.
    const UActorComponent* First = ClockSeededBy.Get();
    if (First && First != Seeder) { return EThermalClockSeedResult::RefusedOtherSeeder; }

    // The claim's OWNER is refused here too, not waved through: its own first seed set
    // this flag, so a re-BeginPlay on the same component (RemoveFromWorld/AddToWorld)
    // takes this branch rather than re-writing the clock.
    if (bClockWrittenAtRuntime) { return EThermalClockSeedResult::RefusedAlreadyWritten; }

    ClockSeededBy = Seeder;
    return EThermalClockSeedResult::Granted;
}

bool UThermalWorldSubsystem::HasThermalContentNeedingSun() const
{
    for (const TWeakObjectPtr<UThermalObjectComponent>& Weak : RegisteredComponents)
    {
        const UThermalObjectComponent* Comp = Weak.Get();
        if (Comp && !Comp->IsDirectional()) { return true; }
    }
    // Pinned levels are declared state: they hold their pin whatever the sun does, so a
    // world of nothing but pins is not being harmed by a missing directional source.
    for (const TPair<FThermalLevelKey, FThermalLevel>& Pair : Levels)
    {
        if (!Pair.Value.bPinned) { return true; }
    }
    return false;
}

void UThermalWorldSubsystem::WarnOnceIfSolarResolvedWithoutSun() const
{
    if (bWarnedNoDirectionalSource) { return; }
    if (FindDirectionalSource() != nullptr) { return; }
    if (!HasThermalContentNeedingSun()) { return; }

    bWarnedNoDirectionalSource = true;
    UE_LOG(LogThermalWorld, Warning,
        TEXT("[NoSun] no directional thermal source registered — the solar share is ZERO for every ")
        TEXT("component and level in this world, so every surface will solve to its no-sun "
             "equilibrium at every hour of the day. RS reads solar elevation from a directional ")
        TEXT("UThermalObjectComponent's transform; add one to the scene's sun rig. (Reported once ")
        TEXT("per world, re-armed if a directional source registers later.)"));
}

bool UThermalWorldSubsystem::IsClimateAuthored() const
{
    if (DefaultClimateProfile) { return true; }
    // Only an UNBOUND volume speaks for the whole world; a bounded one with a profile covers its
    // own region and leaves the rest on the default profile.
    for (const TWeakObjectPtr<AWeatherEnvironmentVolume>& WeakVolume : RegisteredEnvironmentVolumes)
    {
        const AWeatherEnvironmentVolume* Volume = WeakVolume.Get();
        if (Volume && Volume->bUnbound && Volume->ClimateProfile) { return true; }
    }
    return false;
}

void UThermalWorldSubsystem::WarnOnceIfNoClimateAuthored() const
{
    // Re-armed here rather than at registration: DefaultClimateProfile is a plain property with no
    // setter, so the resolve is the one place that sees a climate arrive, whichever way it came.
    if (IsClimateAuthored()) { bWarnedNoClimate = false; return; }
    if (bWarnedNoClimate) { return; }

    bWarnedNoClimate = true;
    // The values named are the class default object's, so the message cannot drift from them.
    const UThermalClimateProfile* Default = GetDefault<UThermalClimateProfile>();
    UE_LOG(LogThermalWorld, Warning,
        TEXT("[NoClimate] nothing in this world sets a climate: the thermal world subsystem has no ")
        TEXT("DefaultClimateProfile, and no unbound AWeatherEnvironmentVolume has a ClimateProfile. ")
        TEXT("The world runs on a default climate profile's values instead: a daily mean air ")
        TEXT("temperature of %.1f °C, a daily swing of %.1f °C, warmest at %.1f h. Outside any bounded ")
        TEXT("volume that has a profile of its own, time of day then moves only that default air cycle, ")
        TEXT("what follows the air (the humidity sky), and the sun if the scene has one. To choose a ")
        TEXT("climate, set a profile as DefaultClimateProfile on the subsystem, or as the ")
        TEXT("ClimateProfile of an unbound AWeatherEnvironmentVolume. (Reported once per world, and ")
        TEXT("again if a climate arrives and later goes.)"),
        Default->AirTemperatureMean_C, Default->AirTemperatureRange_C, Default->AirTemperaturePeakHour_h);
}

const URsSunDriverComponent* UThermalWorldSubsystem::FindSunDriver() const
{
    // The FIRST enabled driver in the world. There is at most one that matters: a second
    // seeder of the clock is already refused (`TryClaimClockSeed`), and two arcs disagreeing
    // about where the sun is at an hour is a map error, not a case to average. A DISABLED
    // driver is skipped deliberately — `bEnabled` false means it is not aiming the rig, so
    // its arc does not describe this world's sun.
    const UWorld* W = GetWorld();
    if (!W) { return nullptr; }
    for (TActorIterator<AActor> It(const_cast<UWorld*>(W)); It; ++It)
    {
        if (const URsSunDriverComponent* Driver = It->FindComponentByClass<URsSunDriverComponent>())
        {
            if (Driver->bEnabled) { return Driver; }
        }
    }
    return nullptr;
}

UThermalObjectComponent* UThermalWorldSubsystem::FindDirectionalSource() const
{
    // While an outside owner holds the clock, the sun it aims IS the sun (ADR-0037) — but only
    // once it is registered: an unregistered component is not in the solve, and answering with
    // it would hand the resolvers a sun the registry does not know. Without an owner sun this is
    // the first registered directional source, and returns on the first hit as it always did.
    const UThermalObjectComponent* OwnerSun = TimeSource ? TimeSource->GetSun() : nullptr;
    UThermalObjectComponent* FirstRegistered = nullptr;
    for (const TWeakObjectPtr<UThermalObjectComponent>& Weak : RegisteredComponents)
    {
        UThermalObjectComponent* Comp = Weak.Get();
        if (!Comp || !Comp->IsDirectional()) { continue; }
        if (!OwnerSun || Comp == OwnerSun) { return Comp; }
        if (!FirstRegistered) { FirstRegistered = Comp; }
    }
    return FirstRegistered;
}

float UThermalWorldSubsystem::GetSolarElevationFactor() const
{
    const UThermalObjectComponent* Sun = FindDirectionalSource();
    if (!Sun) { return 0.0f; }

    // GetEffectiveDirectionOrPosition() returns the unit vector TOWARD the sun;
    // in UE world space +Z is up, so its Z component IS sin(elevation). RS reads
    // this from the directional component's transform — it does not compute a solar
    // position here. What MOVES that transform is either a URsSunDriverComponent
    // (RS's own arc, re-aimed synchronously from SetTimeOfDayHours) or, on
    // a map without one, the level's sun-rig reading TimeOfDay_Hours on its own tick.
    const float SinElev = Sun->GetEffectiveDirectionOrPosition().GetSafeNormal().Z;
    if (SinElev <= 0.0f) { return 0.0f; }   // at or below the horizon — no solar load

    // The SAME floor GetSolarAtmosphericFactor applies (ADR-0027 ClampMin 1.0): the two are halves
    // of one product and a disagreement about `k` would break the flat identity m·sin^(k-1)==sin^k.
    const float K = FMath::Max(SolarElevationExponent, 1.0f);
    return FMath::Clamp(FMath::Pow(SinElev, K), 0.0f, 1.0f);
}

float UThermalWorldSubsystem::GetSolarAtmosphericFactor() const
{
    // The ATMOSPHERIC half of ADR-0027 decision 1's split. The shape half is `m`
    // (ComputeLevelSolarShapeFactor / ComputeActorSunPatternMean), and the two multiply:
    //     DeltaSolar_C = SolarBulkGain_C * alpha * SunVis * m * sin(elev)^(k-1)
    // For a face-up plane m == sin(elev) and the product collapses to the OLD sin(elev)^k
    // exactly -- which is the whole reason ThermalEquilibriumGoldenTests.cpp (all flat) is
    // unchanged and untouched. Fenced numerically by the identity case in
    // ThermalSolarShapeTests.cpp.
    //
    // Ref: ADR-0027.
    const UThermalObjectComponent* Sun = FindDirectionalSource();
    return Sun ? SolarAtmosphericFactorAt(Sun->GetEffectiveDirectionOrPosition().GetSafeNormal().Z) : 0.0f;
}

float UThermalWorldSubsystem::SolarAtmosphericFactorAt(const float SinElev) const
{
    if (SinElev <= 0.0f) { return 0.0f; }   // at or below the horizon -- no solar load

    // k >= 1 (the UPROPERTY's ClampMin, tightened from 0.1 by ADR-0027 — see the header for why a
    // k < 1 makes a sphere's solar share DIVERGE at sunrise). So the exponent is >= 0, this factor
    // is in [0, 1], and with `m <= 1` the product is bounded. Max() rather than a bare read because
    // a Blueprint or an ini can still write the property directly past its editor clamp.
    // DEBT(physics): this factor does NOT go to zero at the horizon — `sin^(k-1)` with k = 1.1 is
    // ~0.4-0.7 just above it, and EXACTLY 1 at the k = 1 clamp floor. Since ADR-0027 decision 6 a
    // material pattern's gain is this factor alone, so a sun-FACING surface now steps by several
    // °C in a single tick at sunrise, where the old `sin^k` faded it in from zero. That is not a
    // regression of the split: the LEVEL model has had exactly this discontinuity since decision
    // 1 (`m·sin^(k-1)`, and a curved body's `m` does not fall with the sun either) — the pattern
    // has simply stopped disagreeing with it. The proper version is an AIR-MASS attenuation
    // (Kasten-Young or similar) in this function, which genuinely goes to zero at the horizon and
    // would remove the step from both halves at once; the exponent is a crude stand-in for it.
    // Ref: ADR-0027 decision 6.
    const float K = FMath::Max(SolarElevationExponent, 1.0f);
    return FMath::Pow(SinElev, K - 1.0f);
}

// ============================================================================
// Phase B (M3.10.3) — resistance-network ODE step
// ============================================================================

void UThermalWorldSubsystem::Tick(float DeltaTime)
{
    Super::Tick(DeltaTime);

    // What an object in use is seen to move at is a matter of the world's clock, whatever the thermal one does.
    for (const TWeakObjectPtr<UThermalUseComponent>& Use : ThermalUses)
    {
        if (Use.IsValid()) { Use->MeasureSpeed(DeltaTime); }
    }

    if (!bEnablePhysics) { return; }
    WatchVehicles(DeltaTime);

    // A LOCAL strong reference: anything Sample() or the integration below reaches (a
    // listener, a level resolve) may clear or replace the owner, and the call in flight must
    // not lose its object.
    if (const TSharedPtr<IThermalTimeSource> Owner = TimeSource)
    {
        // An outside owner holds the clock (ADR-0037). The hour is ITS hour under either
        // OwnerPhysicsClock value — a jump snaps the hour with no march across it. What physics
        // advances by is the option:
        //   FollowOwner (default): the span the owner's clock ran continuously since the last
        //     sample (ContinuousSeconds is 0 for a jump, and every tick of a frozen owner day),
        //     so the hour and the physics stay one clock. DeltaTime is not read.
        //   WorldSeconds: this tick's DeltaTime; ContinuousSeconds is not read.
        // NOTE: TimeOfDayRate_hours_per_sec is IGNORED here under BOTH values, deliberately, and
        // so is the rate-0 freeze below: RS's rate is RS's own clock's speed, and an owner holds
        // the clock now.
        const IThermalTimeSource::FSample Sample = Owner->Sample();
        // Whichever span is read, a malformed one (NaN, Inf) must not poison the accumulator —
        // an infinite span would overflow the step count and run the clock BACKWARDS — and a
        // negative span is not "time ran".
        const double Span_s = OwnerPhysicsClock == EThermalOwnerPhysicsClock::WorldSeconds
            // NOTE: plain world seconds, NOT DeltaTime x TimeOfDayRate_hours_per_sec x 3600 —
            // chosen on purpose: SetTimeOfDayRate is REFUSED under an owner, and the thermal host
            // project's DefaultGame.ini sets TimeOfDayRate_hours_per_sec=0, so a rate-scaled WorldSeconds
            // would stay frozen with no way to unfreeze it. Owner confirmed 2026-10-01; a
            // faster-settling speed knob for this mode would be new work, not a rate-scaled span.
            ? static_cast<double>(DeltaTime)
            : Sample.ContinuousSeconds;
        if (FMath::IsFinite(Span_s) && Span_s > 0.0)
        {
            AccumulatedTime_s += static_cast<float>(Span_s);
        }
        IntegrateAccumulatedTime();
        // Every tick, stepped or not, so a jump lands on the tick it happened and the sun rig's
        // listeners hear the owner's hour.
        SnapToOwnerHour(Sample.TimeOfDayHours);
        // GetSun() can change with no registry event (the owner learns of its sun late); this
        // is a pointer compare plus a registry scan, cheap next to the ODE step above.
        ReviewOwnerSun(nullptr);
        return;
    }

    // The one thermal clock: rate (h of TOD per WORLD second — this DeltaTime, dilated, not
    // ticked while paused) × 3600 = sim-seconds per world second. Rate ≤ 0 ⇒ frozen
    // (surface-state contract §6).
    const float EffectiveMultiplier = TimeOfDayRate_hours_per_sec * 3600.0f;

    if (EffectiveMultiplier <= 0.0f)
    {
        // Frozen — clear any drift on the accumulator so unfreezing doesn't
        // suddenly burn through queued steps.
        AccumulatedTime_s = 0.0f;
        return;
    }

    // Convert world dt to simulated dt via the multiplier.
    AccumulatedTime_s += DeltaTime * EffectiveMultiplier;

    if (AccumulatedTime_s < FixedStep_s) { return; }

    const float SimSecondsThisTick = IntegrateAccumulatedTime();

    // TOD and the thermal clock are the same clock: advance by the seconds just integrated.
    // Through the setter so a bound sun rig follows the free-running clock too.
    SetTimeOfDayHoursInternal(TimeOfDay_Hours + SimSecondsThisTick / 3600.0f);
}

float UThermalWorldSubsystem::IntegrateAccumulatedTime()
{
    if (AccumulatedTime_s < FixedStep_s) { return 0.0f; }

    // Decide step count and step size:
    //   Low multiplier  (RequestedSteps <= MaxStepsPerTick):
    //     Take RequestedSteps at the canonical FixedStep_s — accurate, the
    //     real-time path. Same as the original implementation.
    //   High multiplier (RequestedSteps > MaxStepsPerTick):
    //     Scale dt UP rather than dropping simulated time. We always
    //     integrate exactly AccumulatedTime_s of simulated time, but in
    //     MaxStepsPerTick chunks. This trades ODE accuracy (each chunk is
    //     larger than FixedStep_s) for visualization throughput. At
    //     thermal scenes' typical T and C ranges, explicit Euler is stable
    //     well past the FixedStep_s assumption, so the trade is workable
    //     up to multipliers in the thousands.
    const int32 RequestedSteps = FMath::FloorToInt(AccumulatedTime_s / FixedStep_s);
    const int32 StepsThisTick  = FMath::Min(RequestedSteps, MaxStepsPerTick);

    float Step_s;
    if (StepsThisTick == RequestedSteps)
    {
        // Comfortably under the cap — use the canonical step size.
        Step_s = FixedStep_s;
    }
    else
    {
        // Over the cap — distribute AccumulatedTime_s across the allowed
        // step count, growing dt to absorb the requested simulated time.
        Step_s = AccumulatedTime_s / static_cast<float>(StepsThisTick);
    }

    {
        // Capture-cost instrumentation: the ODE step loop is the tick's thermal work.
        const double StepStart_s = FPlatformTime::Seconds();
        for (int32 i = 0; i < StepsThisTick; ++i)
        {
            StepODE(Step_s);
        }
        if (StepsThisTick > 0)
        {
            SolveWallMsAccum += (FPlatformTime::Seconds() - StepStart_s) * 1000.0;
        }
    }
    const float SimSecondsThisTick = StepsThisTick * Step_s;
    AccumulatedTime_s -= SimSecondsThisTick;
    ThermalSeconds += (double)SimSecondsThisTick;   // monotonic; the one thermal clock
    AdvanceThermalUses(SimSecondsThisTick);

    // Levels ride the SAME clock as the components (contract §6). At rate 0 Tick
    // early-returns before filling the accumulator, so the levels stay frozen — which is
    // the contract (an outside owner's clock is not frozen by RS's rate).
    if (StepsThisTick > 0)
    {
        AdvanceLevels(ThermalSeconds);
    }
    return SimSecondsThisTick;
}

TStatId UThermalWorldSubsystem::GetStatId() const
{
    RETURN_QUICK_DECLARE_CYCLE_STAT(UThermalWorldSubsystem, STATGROUP_Tickables);
}

// ============================================================================
// Environment volumes (M3.10.7) — docs/adr/0004-environment-as-volumes.md
// ============================================================================

namespace
{
    /** Lay a runtime override set (ADR-0048) on an environment: each set field replaces the value
     *  there, except the three diurnal fields (mean, range, peak hour), which only a climate
     *  profile's air sampling reads. With bAirSetsReferenceAir an air override also becomes the
     *  fixed sky's reference air, as a profile's air pin does (the world layer); without it, it sets
     *  the air only, as a volume's authored air override does. The clear-sky temperature is laid on
     *  the clear-sky DRIVER slot, `SkyTemperature_C`, as a profile's is. */
    void LayEnvOverrides(const FThermalEnvOverrides& O, bool bAirSetsReferenceAir, FThermalEnvironment& InOut)
    {
        if (O.ClearSkyModel.IsSet())                   { InOut.ClearSkyModel                   = O.ClearSkyModel.GetValue(); }
        if (O.ClearSkyTemperature_C.IsSet())           { InOut.SkyTemperature_C                = O.ClearSkyTemperature_C.GetValue(); }
        if (O.ConvectionCoefficient_W_per_m2K.IsSet()) { InOut.ConvectionCoefficient_W_per_m2K = O.ConvectionCoefficient_W_per_m2K.GetValue(); }
        if (O.SolarBulkGain_C.IsSet())                 { InOut.SolarBulkGain_C                 = O.SolarBulkGain_C.GetValue(); }
        if (O.SolarSurfaceGain_C.IsSet())              { InOut.SolarSurfaceGain_C              = O.SolarSurfaceGain_C.GetValue(); }
        if (O.AirTemperature_C.IsSet())
        {
            InOut.AirTemperature_C = O.AirTemperature_C.GetValue();
            if (bAirSetsReferenceAir) { InOut.ClearSkyReferenceAir_C = O.AirTemperature_C.GetValue(); }
        }
        if (O.Humidity_pct.IsSet())                    { InOut.Humidity_pct                    = O.Humidity_pct.GetValue(); }
        if (O.CloudCover_frac.IsSet())                 { InOut.CloudCover                      = O.CloudCover_frac.GetValue(); }
        if (O.PrecipitationRate_mm_per_h.IsSet())      { InOut.PrecipitationIntensity          = O.PrecipitationRate_mm_per_h.GetValue(); }
        if (O.Wetness_frac.IsSet())                    { InOut.Wetness                         = O.Wetness_frac.GetValue(); }
        if (O.WindVelocity_m_per_s.IsSet())            { InOut.WindVelocity                    = O.WindVelocity_m_per_s.GetValue(); }
    }

    /** A climate profile's wind, world space, m/s: its WindActor link (M3.10.8 follow-up), when set and
     *  carrying a wind component, overrides the manual WindVelocity_m_per_s. */
    FVector ResolveProfileWind(const UThermalClimateProfile& Profile)
    {
        if (const AWindDirectionalSource* WindActor = Profile.WindActor.Get())
        {
            if (const UWindDirectionalSourceComponent* Comp = WindActor->GetComponent())
            {
                const float Speed_m_per_s = Comp->Speed * FMath::Max(Profile.WindUnitScale, 0.0f);
                return WindActor->GetActorForwardVector() * Speed_m_per_s;
            }
        }
        return Profile.WindVelocity_m_per_s;
    }

    /** Overwrite the env's parameter set from a climate profile (the whole
     *  profile; per-parameter inline overrides are a planned refinement). The
     *  air temperature is evaluated at the supplied time of day; the SKY is
     *  resolved later, once the final air / humidity / cloud are in (ADR-0030
     *  decision 5) — what travels from here is the clear-sky DRIVER pair
     *  (`ClearSkyModel` + the fixed value it may use). `Overrides` (ADR-0048; null for
     *  none) take the place of the profile's fields; null gives exactly the profile. */
    void ApplyClimateProfileToEnvironment(const UThermalClimateProfile& Profile,
                                          float TimeOfDay_Hours,
                                          FThermalEnvironment& InOut,
                                          const FThermalEnvOverrides* Overrides)
    {
        // ADR-0048: a runtime mean / range / peak hour takes the profile's place in the sampling,
        // and the mean's place as the reference air below.
        const float Mean_C = (Overrides && Overrides->AirTemperatureMean_C.IsSet())
                                 ? Overrides->AirTemperatureMean_C.GetValue()
                                 : Profile.AirTemperatureMean_C;
        // Air temp: the authored pin (ADR-0018 slice 3) bypasses the diurnal model entirely; otherwise
        // sample the diurnal form at this time of day. (A runtime air override, ADR-0048, replaces
        // both below, as the pin would.)
        InOut.AirTemperature_C   = Profile.bOverride_AirTemperature
                                       ? Profile.AirTemperature_C
                                       : (Overrides
                                              ? Profile.SampleAirTemperatureWith_C(
                                                    TimeOfDay_Hours, Mean_C,
                                                    Overrides->AirTemperatureRange_C.Get(Profile.AirTemperatureRange_C),
                                                    Overrides->AirTemperaturePeakHour_h.Get(Profile.AirTemperaturePeakHour_h))
                                              : Profile.SampleAirTemperature_C(TimeOfDay_Hours));
        // The clear-sky DRIVER, not the answer: under `Fixed` this value is the clear sky, under
        // `Humidity` it is inert and the resolve at the end of GetEnvironmentAtHour computes the
        // sky from air + RH instead. Both travel so a soft volume edge can blend regions that
        // disagree about the model (LerpEnvironment). ADR-0030 decisions 3 and 5.
        InOut.ClearSkyModel      = Profile.ClearSkyModel;
        InOut.SkyTemperature_C   = Profile.ClearSkyTemperature_C;
        // ADR-0031 (amended): the air the FIXED sky was authored against, travelling as its own
        // driver beside the value it qualifies. The PIN wins where there is one — a pinned
        // profile's air IS its climate, so that is the air its authored sky describes; otherwise
        // the diurnal mean, which is the profile's own statement of "the air here". Inert under
        // `Humidity`, exactly like `ClearSkyTemperature_C` above.
        InOut.ClearSkyReferenceAir_C = Profile.bOverride_AirTemperature
                                           ? Profile.AirTemperature_C
                                           : Mean_C;
        InOut.SkyOpenness        = Profile.SkyOpenness;
        InOut.CloudCover         = Profile.CloudCover_frac;
        InOut.ConvectionCoefficient_W_per_m2K = Profile.ConvectionCoefficient_W_per_m2K;
        InOut.SolarBulkGain_C    = Profile.SolarBulkGain_C;
        InOut.SolarSurfaceGain_C = Profile.SolarSurfaceGain_C;
        InOut.WindVelocity = ResolveProfileWind(Profile);
        // Weather (R14 / M3.10.12). Bedrock values for the region; volume per-parameter overrides
        // are applied after the profile in GetEnvironmentAt (PPV-style, same as bOverride_Wind).
        // PrecipitationType is NOT copied — it is emergent, synthesised from intensity + air temp at
        // the end of GetEnvironmentAt (ADR-0018 slice 3 / Cond 9). Presence flows through here.
        InOut.PrecipitationIntensity = Profile.PrecipitationRate_mm_per_h;
        InOut.Wetness                = Profile.Wetness_frac;
        InOut.Humidity_pct           = Profile.Humidity_pct;

        // ADR-0048 "Where the overrides sit": every other override replaces the profile's value as
        // a plain copy, so laying it on after the profile is the same as reading it in its place.
        // The air override acts as the pin does (air AND reference air); a wind override replaces
        // whatever wind the profile resolved, a WindActor's included.
        if (Overrides)
        {
            LayEnvOverrides(*Overrides, /*bAirSetsReferenceAir=*/true, InOut);
        }
    }

    /** Evaluate a climate profile AS A FUNCTION OF WORLD POSITION (ADR-0018 the climate field).
     *  This is the M3.10.14 seam wrapping the position-independent ApplyClimateProfileToEnvironment:
     *   - A UBandedClimateProfile selects the first band containing WorldPos and applies that band's
     *     inner profile; if no band matches, its own base fields apply.
     *   - A plain UThermalClimateProfile (the only kind pre-M3.10.14) fails the cast and is applied
     *     uniformly — BYTE-IDENTICAL to the old behaviour (the backward-compat guarantee is
     *     structural: ApplyClimateProfileToEnvironment is never touched).
     *  `Overrides` (ADR-0048; null for none) go to the profile applied. */
    void EvaluateClimateAt(const UThermalClimateProfile& Profile,
                           const FVector& WorldPos,
                           float TimeOfDay_Hours,
                           FThermalEnvironment& InOut,
                           const FThermalEnvOverrides* Overrides)
    {
        // ADR-0048: the layer's overrides reach whichever profile applies — the selected band's, or
        // the base fields outside every band.
        if (const UBandedClimateProfile* Banded = Cast<UBandedClimateProfile>(&Profile))
        {
            if (const UThermalClimateProfile* Selected = Banded->SelectProfileAt(WorldPos))
            {
                ApplyClimateProfileToEnvironment(*Selected, TimeOfDay_Hours, InOut, Overrides);
                return;
            }
            // no band matched → fall through to the banded profile's own base fields
        }
        ApplyClimateProfileToEnvironment(Profile, TimeOfDay_Hours, InOut, Overrides);
    }
}

void UThermalWorldSubsystem::RegisterEnvironmentVolume(AWeatherEnvironmentVolume* Volume)
{
    if (Volume)
    {
        RegisteredEnvironmentVolumes.AddUnique(Volume);
    }
}

void UThermalWorldSubsystem::UnregisterEnvironmentVolume(AWeatherEnvironmentVolume* Volume)
{
    if (Volume)
    {
        RegisteredEnvironmentVolumes.Remove(Volume);
        // ADR-0048 decision 2: a volume's runtime overrides go with it. Test:
        // RealisticSensors.Thermal.EnvOverrides.UnregisterDropsOverrides.
        FThermalEnvOverrides Dropped;
        if (VolumeEnvOverrides.RemoveAndCopyValue(Volume, Dropped))
        {
            UE_LOG(LogThermalWorld, Log,
                TEXT("Weather volume '%s' unregistered: its runtime environment overrides are dropped (%s)."),
                *RS::Thermal::MakeActorKeyName(Volume).ToString(), *Dropped.Describe());
        }
    }
}

const FThermalEnvOverrides* UThermalWorldSubsystem::FindVolumeEnvOverrides(const AWeatherEnvironmentVolume* Volume) const
{
    return Volume ? VolumeEnvOverrides.Find(Volume) : nullptr;
}

bool UThermalWorldSubsystem::MergeEnvOverrides(const AWeatherEnvironmentVolume* Volume,
                                               const FThermalEnvOverrides& Overrides)
{
    if (!Volume)
    {
        WorldEnvOverrides.Merge(Overrides);
        return true;
    }
    // Only a registered volume holds overrides, so none can outlive the volume's EndPlay.
    const bool bRegistered = RegisteredEnvironmentVolumes.ContainsByPredicate(
        [Volume](const TWeakObjectPtr<AWeatherEnvironmentVolume>& W) { return W.Get() == Volume; });
    if (!bRegistered) { return false; }
    if (Overrides.IsEmpty()) { return true; }
    VolumeEnvOverrides.FindOrAdd(Volume).Merge(Overrides);
    return true;
}

bool UThermalWorldSubsystem::ClearEnvOverride(const AWeatherEnvironmentVolume* Volume, EThermalEnvOverrideField Field)
{
    if (!Volume) { return WorldEnvOverrides.Clear(Field); }
    FThermalEnvOverrides* Set = VolumeEnvOverrides.Find(Volume);
    if (!Set) { return false; }
    const bool bWasSet = Set->Clear(Field);
    if (Set->IsEmpty()) { VolumeEnvOverrides.Remove(Volume); }   // "no overrides" is "no entry"
    return bWasSet;
}

TArray<AWeatherEnvironmentVolume*> UThermalWorldSubsystem::GetRegisteredEnvironmentVolumes() const
{
    TArray<AWeatherEnvironmentVolume*> Out;
    for (const TWeakObjectPtr<AWeatherEnvironmentVolume>& WeakVol : RegisteredEnvironmentVolumes)
    {
        if (AWeatherEnvironmentVolume* Vol = WeakVol.Get()) { Out.Add(Vol); }
    }
    return Out;
}

FThermalEnvOverrides UThermalWorldSubsystem::GetAuthoredEnvLayer(const AWeatherEnvironmentVolume* Volume) const
{
    // ADR-0048 decision 7: what the layer itself sets, read off the assets as GetEnvironmentAtHour
    // applies them (ApplyClimateProfileToEnvironment, then a volume's inherit flags and authored
    // overrides). A banded profile gives its base fields: the values inside a band are read with `at`.
    FThermalEnvOverrides Out;
    auto ProfileFields = [&Out](const UThermalClimateProfile& P, bool bAir, bool bSky)
    {
        // The mean feeds both the air and the fixed sky's reference air, so only both flags take it.
        if (bAir || bSky) { Out.AirTemperatureMean_C = P.AirTemperatureMean_C; }
        if (bAir)
        {
            Out.AirTemperatureRange_C    = P.AirTemperatureRange_C;
            Out.AirTemperaturePeakHour_h = P.AirTemperaturePeakHour_h;
            if (P.bOverride_AirTemperature) { Out.AirTemperature_C = P.AirTemperature_C; }
        }
        if (bSky)
        {
            Out.ClearSkyModel         = P.ClearSkyModel;
            Out.ClearSkyTemperature_C = P.ClearSkyTemperature_C;
            Out.CloudCover_frac       = P.CloudCover_frac;
        }
        Out.ConvectionCoefficient_W_per_m2K = P.ConvectionCoefficient_W_per_m2K;
        Out.SolarBulkGain_C                 = P.SolarBulkGain_C;
        Out.SolarSurfaceGain_C              = P.SolarSurfaceGain_C;
        Out.Humidity_pct                    = P.Humidity_pct;
        Out.PrecipitationRate_mm_per_h      = P.PrecipitationRate_mm_per_h;
        Out.Wetness_frac                    = P.Wetness_frac;
        Out.WindVelocity_m_per_s            = ResolveProfileWind(P);
    };
    if (!Volume)
    {
        ProfileFields(DefaultClimateProfile ? *DefaultClimateProfile : *GetDefault<UThermalClimateProfile>(),
                      /*bAir=*/true, /*bSky=*/true);
        return Out;
    }
    if (Volume->ClimateProfile)
    {
        // An inherit flag hands the field to the layer below, so this volume does not set it.
        ProfileFields(*Volume->ClimateProfile, !Volume->bInherit_AirTemperature, !Volume->bInherit_Sky);
    }
    if (Volume->bOverride_Wind)              { Out.WindVelocity_m_per_s       = Volume->GetResolvedWindWorld_m_per_s(); }
    if (Volume->bOverride_AirTemperature)    { Out.AirTemperature_C           = Volume->AirTemperature_C; }
    if (Volume->bOverride_PrecipitationRate) { Out.PrecipitationRate_mm_per_h = Volume->PrecipitationRate_mm_per_h; }
    if (Volume->bOverride_Wetness)           { Out.Wetness_frac               = Volume->Wetness_frac; }
    if (Volume->bOverride_Humidity)          { Out.Humidity_pct               = Volume->Humidity_pct; }
    return Out;
}

void UThermalWorldSubsystem::DumpEnvironmentDiagnostics() const
{
    UE_LOG(LogThermalWorld, Log, TEXT("[DumpEnv] TimeOfDay=%.2f h | DefaultClimateProfile=%s | %d registered env volume(s):"),
        TimeOfDay_Hours,
        DefaultClimateProfile ? *DefaultClimateProfile->GetName() : TEXT("(none — default profile values)"),
        RegisteredEnvironmentVolumes.Num());
    // ADR-0048: the runtime layers beside the authored ones, so the dump shows a set_environment too.
    UE_LOG(LogThermalWorld, Log, TEXT("[DumpEnv] world runtime overrides: %s"), *WorldEnvOverrides.Describe());
    for (const TWeakObjectPtr<AWeatherEnvironmentVolume>& WeakVol : RegisteredEnvironmentVolumes)
    {
        const AWeatherEnvironmentVolume* Vol = WeakVol.Get();
        if (!Vol) { UE_LOG(LogThermalWorld, Log, TEXT("[DumpEnv]   - (stale)")); continue; }
        const FBox B = Vol->GetComponentsBoundingBox(/*bNonColliding=*/true);
        UE_LOG(LogThermalWorld, Log,
            TEXT("[DumpEnv]   - '%s' ClimateProfile=%s bUnbound=%s Priority=%.1f bounds=[(%.0f,%.0f,%.0f)..(%.0f,%.0f,%.0f)]"),
            // NOTE: the ADR-0024 name, not the label — it is what set_environment's volume names match,
            // so a name read off this dump addresses the volume in an editor AND a cooked build.
            *RS::Thermal::MakeActorKeyName(Vol).ToString(),
            Vol->ClimateProfile ? *Vol->ClimateProfile->GetName() : TEXT("(none — volume ignored!)"),
            Vol->bUnbound ? TEXT("true") : TEXT("false"), Vol->Priority,
            B.Min.X, B.Min.Y, B.Min.Z, B.Max.X, B.Max.Y, B.Max.Z);
        // R14 / M3.10.12: surface which per-parameter overrides are active on this volume + the
        // wind override (the pre-R14 instance), so the dump answers "is my humidity override on?"
        // without diffing two snapshots.
        FString Overrides;
        auto AppendFlag = [&Overrides](const TCHAR* Name, bool bOn)
        {
            if (bOn) { Overrides += FString::Printf(TEXT("%s%s"), Overrides.IsEmpty() ? TEXT("") : TEXT(","), Name); }
        };
        AppendFlag(TEXT("Wind"), Vol->bOverride_Wind);
        AppendFlag(TEXT("AirTemp"), Vol->bOverride_AirTemperature);
        AppendFlag(TEXT("PrecipIntensity"), Vol->bOverride_PrecipitationRate);
        AppendFlag(TEXT("Wetness"), Vol->bOverride_Wetness);
        AppendFlag(TEXT("Humidity"), Vol->bOverride_Humidity);
        UE_LOG(LogThermalWorld, Log, TEXT("[DumpEnv]     overrides: %s"),
            Overrides.IsEmpty() ? TEXT("(none — profile values only)") : *Overrides);
        const FThermalEnvOverrides* Runtime = FindVolumeEnvOverrides(Vol);
        UE_LOG(LogThermalWorld, Log, TEXT("[DumpEnv]     runtime overrides: %s"),
            Runtime ? *Runtime->Describe() : TEXT("(none)"));
    }
    UE_LOG(LogThermalWorld, Log, TEXT("[DumpEnv] %d registered thermal component(s):"), RegisteredComponents.Num());
    for (const TWeakObjectPtr<UThermalObjectComponent>& WeakComp : RegisteredComponents)
    {
        const UThermalObjectComponent* Comp = WeakComp.Get();
        if (!Comp) { continue; }
        const FVector Loc = Comp->GetComponentLocation();
        const FThermalEnvironment Env = GetEnvironmentAt(Loc);
        FString Encloses;
        for (const TWeakObjectPtr<AWeatherEnvironmentVolume>& WeakVol : RegisteredEnvironmentVolumes)
        {
            const AWeatherEnvironmentVolume* Vol = WeakVol.Get();
            if (!Vol) { continue; }
            if (Vol->bUnbound || Vol->ContainsPoint(Loc))
            {
                Encloses += FString::Printf(TEXT("%s%s"), Encloses.IsEmpty() ? TEXT("") : TEXT(", "), *RS::Thermal::MakeActorKeyName(Vol).ToString());
            }
        }
        // h_c_eff = the M3.10.8 forced-convection coefficient at this component's
        // owner's velocity ± env wind. Differs from h_natural when wind or motion is non-zero.
        //
        // ADR-0031, decided and NOT changed: `sky=` here stays the BROADBAND sky. Every other
        // field on this line is an energy-balance term (openness, h_natural, h_c_eff,
        // solarBulk), so the balance's sky is the one that belongs beside them — and the line
        // is kept format-stable for log scrapers (see the second line's own comment). The in-band sky reaches a reader through the frame metadata
        // (`thermal_stats.sky_inband_c`) and the RPC provenance (`sky_inband_c`), which is
        // where a RENDER question is asked.
        const float h_c_eff = ComputeEffectiveConvectionCoeff(Env, Comp->GetOwner(), ResolveForcedConvectionMultiplier(Comp));
        UE_LOG(LogThermalWorld, Log,
            TEXT("[DumpEnv]   - '%s' @ (%.0f,%.0f,%.0f): air=%.1f sky=%.1f openness=%.2f h_natural=%.1f h_c_eff=%.1f solarBulk=%.1f | volume(s) containing it: %s"),
            Comp->GetOwner() ? *RS::Thermal::MakeActorKeyName(Comp->GetOwner()).ToString() : TEXT("?"),
            Loc.X, Loc.Y, Loc.Z, Env.AirTemperature_C, Env.SkyTemperature_C, Env.SkyOpenness,
            Env.ConvectionCoefficient_W_per_m2K, h_c_eff, Env.SolarBulkGain_C,
            Encloses.IsEmpty() ? TEXT("(none — using DefaultClimateProfile)") : *Encloses);
        // R14 / M3.10.12: resolved weather state at this point. Second line keeps the existing
        // per-component log stable for any consumer scraping it, while making the new fields
        // legible in the dump.
        const TCHAR* PrecipName = TEXT("?");
        switch (Env.PrecipitationType)
        {
            case EPrecipitationType::Clear: PrecipName = TEXT("Clear"); break;
            case EPrecipitationType::Rain:  PrecipName = TEXT("Rain");  break;
            case EPrecipitationType::Snow:  PrecipName = TEXT("Snow");  break;
        }
        UE_LOG(LogThermalWorld, Log,
            TEXT("[DumpEnv]     weather: precip=%s intensity=%.2fmm/h humidity=%.0f%% wetness=%s"),
            PrecipName, Env.PrecipitationIntensity, Env.Humidity_pct,
            Env.Wetness < 0.0f ? TEXT("from the rain") : *FString::Printf(TEXT("%.2f by hand"), Env.Wetness));
    }
}

UThermalWorldSubsystem* UThermalWorldSubsystem::Get(const UObject* WorldContextObject)
{
    if (!WorldContextObject || !GEngine) { return nullptr; }
    UWorld* World = GEngine->GetWorldFromContextObject(WorldContextObject, EGetWorldErrorMode::LogAndReturnNull);
    return World ? World->GetSubsystem<UThermalWorldSubsystem>() : nullptr;
}

int32 UThermalWorldSubsystem::SetSourceEnabledByName(const FString& ActorName, bool bEnabled)
{
    // Match the owner's ADR-0024 name (RS_Name tag, else FName — RS::Thermal::MakeActorKeyName)
    // against the input, trimmed and case-insensitively; never the editor label. Toggle
    // bSourceEnabled on each held-temp source that matches. The next StepODE tick picks up the new
    // target and starts the warm-up / cool-down relaxation. (M3.10.8 R11.)
    const FString Wanted = ActorName.TrimStartAndEnd();
    int32 Hits = 0;
    for (const TWeakObjectPtr<UThermalObjectComponent>& Weak : RegisteredComponents)
    {
        UThermalObjectComponent* Comp = Weak.Get();
        if (!Comp || !Comp->bSkipDynamics) { continue; }
        const AActor* Owner = Comp->GetOwner();
        if (!Owner) { continue; }
        if (RS::Thermal::MakeActorKeyName(Owner).ToString().Equals(Wanted, ESearchCase::IgnoreCase))
        {
            Comp->bSourceEnabled = bEnabled;
            ++Hits;
        }
    }
    return Hits;
}

int32 UThermalWorldSubsystem::ClearAllStageAuthoring(bool bThermalScene, bool bSensors, bool bOccluders,
                                                      bool bAlsoStripTags, const TArray<FString>& Skip)
{
    UWorld* World = GetWorld();
    if (!World) { return 0; }

    // Case-insensitive keep-list, matched against each actor's ADR-0024 name (RS_Name tag, else
    // FName — RS::Thermal::MakeActorKeyName), never its editor label: the label does not
    // exist in a cooked build, so a label entry kept the actor in the editor and silently
    // stripped its authoring in a packaged reattach run. A TAGGED actor is kept by its RS_Name
    // only. Test: RealisticSensors.Stage.ClearAllSkipByAdr0024Name.
    //
    // Each entry's matches are COUNTED, and an entry that keeps no actor is a Warning naming it:
    // a keep-list entry that matches nothing is otherwise a silent no-op that strips the actor's
    // authoring in reattach mode only (direct mode never runs the clear).
    // Test: RealisticSensors.Stage.ClearAllWarnsUnmatchedSkip.
    // FString map keys hash and compare case-insensitively, so the lookup is case-insensitive
    // and the Warning can still name the entry as the caller spelled it.
    TMap<FString, int32> SkipMatches;   // trimmed entry -> actors it kept
    SkipMatches.Reserve(Skip.Num());
    for (const FString& S : Skip)
    {
        const FString Key = S.TrimStartAndEnd();
        if (!Key.IsEmpty()) { SkipMatches.FindOrAdd(Key); }
    }

    // NOTE: DestroyComponent only marks the object pending-kill; its FName stays reserved
    // until the next GC purge tick, and script-side GC can't help — ForceGarbageCollection()
    // merely schedules a purge for the next engine tick (UnrealEngine.cpp). A caller that
    // clears and re-adds a same-named component within one tick (setup_stage.apply(clear=True),
    // or a clear+attach_sensor RPC pair landing in one frame) would deterministically lose the
    // name to the corpse. Rename the doomed component aside first (auto-generated unique name,
    // same outer) so its original FName is free immediately. Renaming a LIVE object is safe;
    // renaming a pending-kill one fatals — which is why this must happen before the destroy.
    auto DestroyFreeingName = [](UActorComponent* Comp)
    {
        Comp->Rename(nullptr, nullptr, REN_DontCreateRedirectors | REN_DoNotDirty | REN_NonTransactional);
        Comp->DestroyComponent();
    };

    int32 Destroyed = 0;
    int32 ActorsTouched = 0;
    int32 ActorsSkipped = 0;
    int32 SunRigsSkipped = 0;
    int32 DirectionalKept = 0;
    for (TActorIterator<AActor> It(World); It; ++It)
    {
        AActor* Actor = *It;
        if (!Actor) { continue; }

        if (int32* Kept = SkipMatches.Find(RS::Thermal::MakeActorKeyName(Actor).ToString()))
        {
            ++*Kept;
            ++ActorsSkipped;
            continue;
        }

        // ---- the sun rig is SCENE STRUCTURE, not stage authoring -------------
        // A rig carrying a URsSunDriverComponent is protected on ALL THREE layers
        // (scene / sensors / occluders): no stage attaches a sun by RPC, so a stage clear has no
        // business dismantling one. (No other CLASS is exempt — an AWeatherEnvironmentVolume is
        // swept like any actor unless the keep-list names it; it normally carries none of the
        // three component kinds and no RS_Thermal* tag, so the sweep finds nothing on it.)
        //
        // NOTE (the incident this is made of, 2026-09-09): this used
        // to be guarded BY NAME. Six stage.json `skip_clear` lists named `BP_ThermalSun`,
        // the scene's rig was renamed `BP_ThermalSunNew`, and the clear silently stripped
        // its directional UThermalObjectComponent in REATTACH mode only — the driver bound,
        // logged its source, and then the world went `[NoSun]` with
        // `Land_PatternMean=0.0000 (flat sin(elev)=0.0000)`. S06 A/E, S07 G and most of S09
        // failed; direct mode passed, because direct never runs the clear. A name list
        // cannot be wrong loudly: renaming an actor is a legal, ordinary edit, and nothing
        // in the engine or the stage rechecks that six JSON files still spell it the same
        // way. The CLASS is the thing the scene actually asserts, so match on that.
        if (Actor->FindComponentByClass<URsSunDriverComponent>())
        {
            ++SunRigsSkipped;
            continue;
        }

        bool bTouched = false;

        if (bThermalScene)
        {
            // EVERY thermal object on the actor, not just the first — and never a
            // DIRECTIONAL one. The directional component IS the sun as far as RS is
            // concerned (GetSolarElevationFactor reads its transform), so destroying it
            // zeroes the solar term for every component and level in the world. Same
            // incident as the note above; this half also covers a sun rig that carries the
            // directional component WITHOUT a driver, which the class skip alone would miss.
            TArray<UThermalObjectComponent*> Objs;
            Actor->GetComponents<UThermalObjectComponent>(Objs);
            for (UThermalObjectComponent* Obj : Objs)
            {
                if (!Obj) { continue; }
                if (Obj->IsDirectional())
                {
                    ++DirectionalKept;
                    continue;
                }
                // OnUnregister self-unregisters from this subsystem's RegisteredComponents.
                DestroyFreeingName(Obj);
                ++Destroyed;
                bTouched = true;
            }
            TArray<UThermalUseComponent*> Uses;
            Actor->GetComponents<UThermalUseComponent>(Uses);
            for (UThermalUseComponent* Use : Uses)
            {
                DestroyFreeingName(Use);
                ++Destroyed;
                bTouched = true;
            }
        }
        if (bOccluders)
        {
            // EVERY occluder on the actor (testbed 2.1i): FindComponentByClass found only the first,
            // so a second one survived the clear. Snapshot first: DestroyComponent mutates the
            // components array. Test: RealisticSensors.Stage.ClearAllRemovesEveryOccluder.
            TArray<UThermalOccluderComponent*> Occs;
            Actor->GetComponents<UThermalOccluderComponent>(Occs);
            for (UThermalOccluderComponent* Occ : Occs)
            {
                if (!Occ) { continue; }
                DestroyFreeingName(Occ);
                ++Destroyed;
                bTouched = true;
            }
        }
        if (bSensors)
        {
            // Sweep every component on the actor; destroy any that implements ISensorInterface
            // (USensorBase + UCameraSensorBase + their subclasses — thermal/RGB/depth/seg/lidar/IMU/DVS).
            // Snapshot first because DestroyComponent mutates the components array.
            TArray<UActorComponent*> ToDestroy;
            for (UActorComponent* Comp : Actor->GetComponents())
            {
                if (Comp && Cast<ISensorInterface>(Comp))
                {
                    ToDestroy.Add(Comp);
                }
            }
            for (UActorComponent* Comp : ToDestroy)
            {
                DestroyFreeingName(Comp);
                ++Destroyed;
                bTouched = true;
            }
        }

        // Strip `RS_Thermal*` tags so the next rescan_world() doesn't re-synthesise from leftovers.
        //
        // NOTE: this is deliberately a FAMILY wildcard (RS_Thermal, RS_ThermalTex,
        // RS_ThermalSource, RS_ThermalDynamic, RS_ThermalPhysics, RS_ThermalOccluder),
        // not a tag read — it never splits a key from a value, so ParseRsTag's
        // "key must be followed by a separator" rule does not apply here and would
        // in fact break it. Case-insensitive to match the rest of the RS_ grammar.
        if (bAlsoStripTags)
        {
            for (int32 i = Actor->Tags.Num() - 1; i >= 0; --i)
            {
                if (Actor->Tags[i].ToString().TrimStartAndEnd().StartsWith(TEXT("RS_Thermal"), ESearchCase::IgnoreCase))
                {
                    Actor->Tags.RemoveAt(i);
                    bTouched = true;
                }
            }
        }

        if (bTouched)
        {
            ++ActorsTouched;
            ReadLabelLater(Actor);   // nobody speaks for it any more: its label does (RS ADR-0064)
        }
    }

    for (const TPair<FString, int32>& Entry : SkipMatches)
    {
        if (Entry.Value == 0)
        {
            UE_LOG(LogThermalWorld, Warning,
                TEXT("ClearAllStageAuthoring: keep-list entry '%s' matched NO actor's ADR-0024 name (RS_Name tag, else FName) — ")
                TEXT("nothing was kept for it. A stale or label-spelled skip_clear entry strips that actor's authoring in ")
                TEXT("reattach mode only; tag the actor RS_Name:<entry> or remove the entry."),
                *Entry.Key);
        }
    }

    UE_LOG(LogThermalWorld, Log,
        TEXT("ClearAllStageAuthoring(scene=%s, sensors=%s, occluders=%s, stripTags=%s): destroyed %d component(s) ")
        TEXT("across %d actor(s); skipped %d actor(s) by name, %d sun rig(s) by class; kept %d directional source(s)."),
        bThermalScene ? TEXT("Y") : TEXT("n"),
        bSensors      ? TEXT("Y") : TEXT("n"),
        bOccluders    ? TEXT("Y") : TEXT("n"),
        bAlsoStripTags ? TEXT("Y") : TEXT("n"),
        Destroyed, ActorsTouched, ActorsSkipped, SunRigsSkipped, DirectionalKept);
    return Destroyed;
}

bool UThermalWorldSubsystem::ApplyThermalTagToComponent(const FString& TagString, UThermalObjectComponent* Component) const
{
    if (!Component) { return false; }
    AActor* HostActor = Component->GetOwner();
    if (!HostActor) { return false; }

    // TagString ITSELF, through the one per-tag parser the runtime tag-synth uses too, so the
    // grammar cannot drift between the two authoring paths. It used to be appended to the owner's
    // tags and the FIRST thermal tag that parsed won, so an owner carrying its own applied that one
    // — and returned true for a TagString that did not parse (testbed 2.1i).
    // Test: RealisticSensors.Stage.ApplyThermalTagUsesTagString.
    FParsedThermalTag P;
    if (!ParseThermalTag(TagString, *HostActor, P)) { return false; }
    ApplyParsedTagToComponent(P, Component);

    // Gap D (ADR-0005): covers the idempotent-re-author case from
    // setup_stage. The component already existed (no OnRegister fired), but
    // its tag-derived properties just changed — sensors with stale per-actor
    // bindings need to refresh.
    NotifyOwnerMutated(Component);
    return true;
}

void UThermalWorldSubsystem::ApplyClimateProfile(const UThermalClimateProfile& Profile, float TimeOfDay_Hours,
                                                 FThermalEnvironment& InOut)
{
    ApplyClimateProfileToEnvironment(Profile, TimeOfDay_Hours, InOut, /*Overrides=*/nullptr);
}

FThermalEnvironment UThermalWorldSubsystem::LerpEnvironment(const FThermalEnvironment& A,
                                                            const FThermalEnvironment& B, float T)
{
    // Blend the INDEPENDENT DRIVERS (ADR-0018 Cond 1). SkyTemperature_C is, through the resolver
    // loop, still the clear-sky DRIVER (the ADR-0030 sky resolve is deferred to the end of
    // GetEnvironmentAt) — so lerping it here is lerping a driver, and the single end-of-function
    // recompute then derives the final sky from the BLENDED air, humidity and cloud cover. We must
    // NOT resolve here, or a soft edge would lerp the collapsed product (a silent signed error).
    // SolarBulkGain_C / SolarSurfaceGain_C are authored ΔT drivers in RS's env model (not a collapsed
    // I_solar/h_total product), so a linear lerp is correct; revisit only if solar becomes derived.
    const float Tc = FMath::Clamp(T, 0.0f, 1.0f);
    FThermalEnvironment R;
    R.AirTemperature_C                = FMath::Lerp(A.AirTemperature_C,                B.AirTemperature_C,                Tc);
    R.SkyOpenness                     = FMath::Lerp(A.SkyOpenness,                     B.SkyOpenness,                     Tc);
    R.CloudCover                      = FMath::Lerp(A.CloudCover,                      B.CloudCover,                      Tc);
    R.ConvectionCoefficient_W_per_m2K = FMath::Lerp(A.ConvectionCoefficient_W_per_m2K, B.ConvectionCoefficient_W_per_m2K, Tc);
    R.SolarBulkGain_C                 = FMath::Lerp(A.SolarBulkGain_C,                 B.SolarBulkGain_C,                 Tc);
    R.SolarSurfaceGain_C              = FMath::Lerp(A.SolarSurfaceGain_C,              B.SolarSurfaceGain_C,              Tc);
    R.WindVelocity                    = FMath::Lerp(A.WindVelocity,                    B.WindVelocity,                    Tc);
    R.PrecipitationIntensity          = FMath::Lerp(A.PrecipitationIntensity,          B.PrecipitationIntensity,          Tc);
    // The sky's own precipitation is an independent DRIVER (ADR-0030 decision 2b) and blends like
    // one, so a soft volume edge ramps the deck instead of stepping it.
    R.SkyPrecipitationIntensity_mm_per_h = FMath::Lerp(A.SkyPrecipitationIntensity_mm_per_h, B.SkyPrecipitationIntensity_mm_per_h, Tc);
    R.Humidity_pct                    = FMath::Lerp(A.Humidity_pct,                    B.Humidity_pct,                    Tc);
    // PrecipitationType is a non-lerpable enum: take the dominant side. (Slice 3 makes rain-vs-snow
    // phase emergent from air temp, so this discrete edge choice is superseded there.)
    R.PrecipitationType = (Tc >= 0.5f) ? B.PrecipitationType : A.PrecipitationType;
    // So does a wetness set by hand: -1 is "from the rain" and no number to blend.
    R.Wetness = (Tc >= 0.5f) ? B.Wetness : A.Wetness;

    // ---- The clear-sky driver pair (ADR-0030 decision 2) ----
    // Same model on both sides: nothing to decide — carry the model and lerp the fixed value as
    // the plain driver it is (inert under `Humidity`, where the resolve reads air + RH instead).
    //
    // DIFFERENT models — an indoor volume with a soft skirt reaching into the open, or S12's
    // fixed test sky bleeding into a humidity-driven surround — is the case that needs a rule,
    // because "the model" is not a number and a discrete winner would STEP the sky across the
    // skirt. Each side is resolved to its own CLEAR-sky temperature (n = 0, on ITS OWN air and
    // humidity), those two temperatures are lerped, and the blend reports `Fixed` at the result.
    // The single end-of-composition cloud term then acts once, on the blended air and blended
    // cloud — one resolve site, one cloud rule (decisions 2 and 5), and each endpoint reproduced
    // EXACTLY at weight 0 and 1 (at Tc=0 the blend is A's clear sky, `Fixed`, resolved against
    // A's own air and cloud, which is A's answer). It is NOT the same as resolving both sides
    // fully and lerping those: the two differ only where the sides ALSO disagree about cloud
    // cover, and that ordering would need the cloud term at two sites.
    // ADR-0031 (amended): the reference air is a DRIVER of the fixed sky and blends with it on
    // both branches below. Lerped unconditionally because the mixed-model branch collapses to
    // `Fixed` and then needs one.
    R.ClearSkyReferenceAir_C = FMath::Lerp(A.ClearSkyReferenceAir_C, B.ClearSkyReferenceAir_C, Tc);
    if (A.ClearSkyModel == B.ClearSkyModel)
    {
        R.ClearSkyModel    = A.ClearSkyModel;
        R.SkyTemperature_C = FMath::Lerp(A.SkyTemperature_C, B.SkyTemperature_C, Tc);
    }
    else
    {
        // n = 0 and no precipitation on both sides: these are CLEAR-sky endpoints, and the
        // effective cloud fraction — decision 2b's precipitation override included — is resolved
        // ONCE at the end of composition from the BLENDED precipitation, not per side here.
        const float ClearA = RS::Thermal::ClearSkyTemperature_C(
            { A.AirTemperature_C, A.Humidity_pct, 0.0f, 0.0f, A.ClearSkyModel, A.SkyTemperature_C });
        const float ClearB = RS::Thermal::ClearSkyTemperature_C(
            { B.AirTemperature_C, B.Humidity_pct, 0.0f, 0.0f, B.ClearSkyModel, B.SkyTemperature_C });
        R.ClearSkyModel    = EClearSkyModel::Fixed;
        R.SkyTemperature_C = FMath::Lerp(ClearA, ClearB, Tc);
    }
    // SkyEmissivity / VapourPressure_hPa are DERIVED and are filled by the end-of-composition
    // resolve; leaving them at 0 here is the "never resolved" reading their defaults carry.
    return R;
}

FThermalEnvironment UThermalWorldSubsystem::GetEnvironmentAt(const FVector& WorldLocation) const
{
    return GetEnvironmentAtHour(WorldLocation, TimeOfDay_Hours);
}

TArray<FThermalContributingVolume> UThermalWorldSubsystem::GetContributingVolumesAt(const FVector& WorldLocation) const
{
    // Contributing volumes: every bUnbound one, every bounded one whose brush contains the point,
    // AND every bounded one within its BlendRadius_cm soft skirt just outside the brush (ADR-0018
    // slice 2b). GetSpatialWeight returns 1 (unbound / inside), a (0,1) ramp (in the skirt), or 0
    // (outside). For all existing stages (BlendRadius_cm == 0) it is exactly 1 inside / 0 outside,
    // so the contributing set and the result are unchanged.
    TArray<FThermalContributingVolume> Contributing;
    for (const TWeakObjectPtr<AWeatherEnvironmentVolume>& WeakVolume : RegisteredEnvironmentVolumes)
    {
        const AWeatherEnvironmentVolume* Volume = WeakVolume.Get();
        if (!Volume) { continue; }
        const float Weight = Volume->GetSpatialWeight(WorldLocation);
        if (Weight > 0.0f)
        {
            Contributing.Add({ Volume, Weight });
        }
    }
    // Apply in ascending Priority — higher Priority is applied later and wins.
    Contributing.Sort([](const FThermalContributingVolume& A, const FThermalContributingVolume& B)
    {
        return A.Volume->Priority < B.Volume->Priority;
    });
    return Contributing;
}

FThermalEnvironment UThermalWorldSubsystem::GetEnvironmentAtHour(const FVector& WorldLocation,
                                                                 float Hours) const
{
    // Bedrock: the DefaultClimateProfile, with the world's runtime overrides in its place (ADR-0048
    // "Where the overrides sit", 1). The override set is null when none is set, so a world with a
    // climate profile and no override resolves exactly as before ADR-0048.
    // ADR-0048 decision 12: with no DefaultClimateProfile the bedrock is a default-constructed
    // profile — the class default object, never written — through the same path, so a world with
    // no profile and one with `NewObject<UThermalClimateProfile>()` resolve alike, and the world's
    // mean, range and peak-hour overrides have a diurnal model to feed. FThermalEnvironment's own
    // member defaults are not a climate anyone chose. Test: RealisticSensors.Thermal.Defaults.*.
    WarnOnceIfNoClimateAuthored();
    const FThermalEnvOverrides* WorldOverrides = WorldEnvOverrides.IsEmpty() ? nullptr : &WorldEnvOverrides;
    const UThermalClimateProfile& Bedrock =
        DefaultClimateProfile ? *DefaultClimateProfile : *GetDefault<UThermalClimateProfile>();
    FThermalEnvironment Env;
    EvaluateClimateAt(Bedrock, WorldLocation, Hours, Env, WorldOverrides);
    // ADR-0030 decision 2b: the SKY's precipitation starts as the bedrock's and only ever grows
    // (see the accumulate below). `ApplyClimateProfileToEnvironment` never touches this field —
    // it is a property of the composition CHAIN, not of any one profile.
    Env.SkyPrecipitationIntensity_mm_per_h = Env.PrecipitationIntensity;

    // The contributing volumes, in apply order, each with its weight here (GetContributingVolumesAt:
    // get_environment's `at` reports this same list).
    for (const FThermalContributingVolume& WV : GetContributingVolumesAt(WorldLocation))
    {
        const AWeatherEnvironmentVolume* Volume = WV.Volume;

        // Build this volume's FULL contribution (dictate + inherit + overrides) starting from the
        // outer-resolved accumulator, then blend the whole contribution in by the spatial weight.
        // Starting from Outer (Cond 3) makes a null-profile, no-override volume a no-op, and at
        // weight 1 the contribution equals what the old in-place mutation produced → byte-identical.
        const FThermalEnvironment Outer = Env;
        FThermalEnvironment Contribution = Outer;

        // ADR-0048: this volume's runtime overrides — its climate fields go to its profile, its
        // weather fields over its authored overrides below. Null when it has none.
        const FThermalEnvOverrides* VolumeOverrides = FindVolumeEnvOverrides(Volume);
        if (Volume->ClimateProfile)
        {
            if (VolumeOverrides)
            {
                const FThermalEnvOverrides Climate = VolumeOverrides->ClimateOnly();
                EvaluateClimateAt(*Volume->ClimateProfile, WorldLocation, Hours, Contribution,
                                  Climate.IsEmpty() ? nullptr : &Climate);
            }
            else
            {
                EvaluateClimateAt(*Volume->ClimateProfile, WorldLocation, Hours, Contribution, nullptr);
            }
            // Inherit-by-flag (ADR-0018 Cond 4): restore the outer value for fields this volume opts
            // to inherit — the load-bearing case is a front that dictates precip but inherits air
            // temperature so the snow-line emerges from the climate's altitude-varying temp.
            if (Volume->bInherit_AirTemperature)
            {
                Contribution.AirTemperature_C = Outer.AirTemperature_C;
            }
            if (Volume->bInherit_Sky)
            {
                // The MODEL travels with the clear-sky value it qualifies (ADR-0030): inheriting
                // the sky means inheriting how the sky is answered, or a volume would inherit
                // "8 °C" from a profile where that number is inert and take it literally.
                Contribution.ClearSkyModel    = Outer.ClearSkyModel;
                Contribution.SkyTemperature_C = Outer.SkyTemperature_C;
                // ADR-0031 (amended): the reference air belongs to the authored sky it qualifies,
                // so it is inherited wherever that value is.
                Contribution.ClearSkyReferenceAir_C = Outer.ClearSkyReferenceAir_C;
                Contribution.SkyOpenness      = Outer.SkyOpenness;
                Contribution.CloudCover       = Outer.CloudCover;
            }
        }
        // Per-parameter inline overrides (PPV-style, ADR-0004), applied to the contribution so they
        // win for that field. R14 (M3.10.12) added the weather overrides alongside Wind.
        if (Volume->bOverride_Wind)                 { Contribution.WindVelocity         = Volume->GetResolvedWindWorld_m_per_s(); }
        if (Volume->bOverride_AirTemperature)       { Contribution.AirTemperature_C     = Volume->AirTemperature_C; }
        if (Volume->bOverride_PrecipitationRate)    { Contribution.PrecipitationIntensity = Volume->PrecipitationRate_mm_per_h; }
        if (Volume->bOverride_Wetness)              { Contribution.Wetness              = Volume->Wetness_frac; }
        if (Volume->bOverride_Humidity)             { Contribution.Humidity_pct          = Volume->Humidity_pct; }
        // ADR-0048: then the volume's runtime WEATHER overrides, so a runtime value wins over an
        // authored one. The air sets the air only, as an authored air override does; the wind is
        // already a world vector. Before the sky's precipitation accumulate below, so a runtime
        // precipitation reaches the deck as an authored one does.
        if (VolumeOverrides)
        {
            LayEnvOverrides(VolumeOverrides->WeatherOnly(), /*bAirSetsReferenceAir=*/false, Contribution);
        }

        // ADR-0030 decision 2b — THE CLOUD DECK IS THE ATMOSPHERE'S, NOT THE RECEIVER'S, and
        // BOUNDEDNESS is what says which of the two a volume is speaking for.
        //
        //  - An UNBOUND volume IS the atmosphere here: it has no edges, so there is no "outside"
        //    for a deck to persist in. Its precipitation REPLACES the sky's. This is the volume a
        //    script names to set the scene's weather, so a precipitation of 0 set on it over
        //    raining bedrock has to be able to clear the sky — under a plain max it dried every
        //    surface and left `n_eff` pinned at 1 for the rest of the session, with no way to
        //    author a clear region inside raining bedrock at all.
        //  - A BOUNDED volume is a local feature under (or inside) that atmosphere, so it takes
        //    the MAX: a cell brings its own rain and its own deck; a volume that overrides
        //    precipitation to 0 is a ROOF — it stops the rain reaching its surfaces and leaves
        //    the deck overhead exactly as it was. Without that, such a volume punched a hole in
        //    the cloud and its contents looked at a clear sky 18 K colder than the scene around.
        //
        // DEBT(physics): a cloud deck has a HORIZONTAL SCALE and this model gives it none, so two
        // cases are still wrong and are stated rather than fixed. (1) A hard-edged bounded rain
        // cell steps the sky by several K across its brush — real decks are not that local, and a
        // soft `BlendRadius_cm` only ramps the step rather than removing it; the proper version
        // gives the deck its own extent, larger than the precipitation it drops. (2) A bounded DRY
        // volume outdoors — a deliberate clearing in a rainy scene — still reads the outer deck,
        // because `max` cannot tell "a roof over me" from "a hole in the cloud above me". Both
        // want a deck that is authored in its own right instead of inferred from precipitation.
        Contribution.SkyPrecipitationIntensity_mm_per_h =
            Volume->bUnbound
                ? Contribution.PrecipitationIntensity
                : FMath::Max(Outer.SkyPrecipitationIntensity_mm_per_h, Contribution.PrecipitationIntensity);

        // Weight 1 (unbound / inside brush / hard edge) ⇒ hard overwrite (byte-identical to the old
        // resolver); a soft-skirt weight in (0,1) ⇒ blend drivers + recompute derived (LerpEnvironment).
        Env = (WV.Weight >= 1.0f) ? Contribution
                                  : UThermalWorldSubsystem::LerpEnvironment(Outer, Contribution, WV.Weight);
    }

    // ---- Emergent precipitation phase (ADR-0018 slice 3, Cond 2/9/11) ----
    // Rain↔snow is NOT authored — it is derived ONCE here from the fully-composed air temperature,
    // so it automatically tracks whatever set the temp above (climate altitude band, a dictating
    // cold front, a soft-edge blend). The snow-line emerges where the composed air crosses 0 °C.
    // Falling-phase only: authored lying-snow / frost (ADR-0006 surface conditions) compose on top
    // of a Clear/Rain env downstream, so a warm clear pass here cannot erase them (Cond 11).
    //
    // NOTE: the sky below does not read this phase. It reads `SkyPrecipitationIntensity_mm_per_h`,
    // the composition chain's own value, because a roof makes the two differ (ADR-0030 decision
    // 2b). So the two steps do not depend on each other's order; the phase is derived here because
    // it is part of the returned environment.
    Env.PrecipitationType = DerivePrecipitationPhase(Env.PrecipitationIntensity, Env.AirTemperature_C);

    // ---- THE SKY (ADR-0030) ----
    // ONE resolve, HERE, at the end: on the FINAL air temperature, humidity, cloud cover and
    // precipitation, after altitude bands, volumes, inherit flags and soft-edge blends have all
    // had their say. Placing it here rather than in ApplyClimateProfileToEnvironment is what makes
    // every hour's sky its own (this function is the hour-parametric one, so ADR-0028's 24-sample
    // deep-temperature seed gets a per-hour sky for free) and what guarantees nothing downstream
    // reads a stale one.
    //
    // `Env.SkyTemperature_C` goes in as the clear-sky DRIVER and comes out as the answer; the
    // three derived reporters are filled beside it. Under the default `Humidity` model the driver
    // is ignored and the sky follows the air: it is no longer a constant the profile carries.
    {
        // The deck is read from the CHAIN MAXIMUM, not from what is falling on this point
        // (decision 2b) — a roof keeps its surfaces dry without clearing the sky above them.
        const RS::Thermal::FSkyResolveResult Sky = RS::Thermal::ResolveSky(
            { Env.AirTemperature_C, Env.Humidity_pct, Env.CloudCover,
              Env.SkyPrecipitationIntensity_mm_per_h,
              Env.ClearSkyModel, Env.SkyTemperature_C, Env.ClearSkyReferenceAir_C });
        Env.SkyTemperature_C        = Sky.SkyTemperature_C;
        Env.SkyEmissivity           = Sky.Emissivity;
        Env.VapourPressure_hPa      = Sky.VapourPressure_hPa;
        Env.CloudFractionEffective  = Sky.CloudFractionEffective;
        // ADR-0031: the SECOND sky, from the SAME resolve — same P_w, same n_eff, same site.
        // Nothing new is folded into the environment signature because nothing new goes IN:
        // air, humidity, cloud, precipitation and the model are already the hash's inputs
        // (`FoldProfileBase`), and this pair is a pure function of them.
        Env.SkyTemperatureInband_C  = Sky.SkyTemperatureInband_C;
        Env.SkyInbandEmissivity     = Sky.InbandEmissivity;
        // ADR-0032: the two inputs a tilt table is built from. Same resolve, same site — nothing
        // downstream re-resolves a sky, so these travel with the number they describe.
        Env.SkyInbandClearEmissivity    = Sky.InbandClearEmissivity;
        Env.SkyInbandTotalEmissivityLBL = Sky.InbandTotalEmissivityLBL;
    }
    return Env;
}

EPrecipitationType UThermalWorldSubsystem::DerivePrecipitationPhase(
    float PrecipitationIntensity, float AirTemperature_C)
{
    // The single source of truth for rain↔snow (ADR-0018 Cond 9). 0 °C falling-precip freeze datum
    // (Ref: ICAO/WMO; a wet-bulb refinement is deferred to v2).
    constexpr float kFreezeDatum_C = 0.0f;
    if (PrecipitationIntensity > 0.0f)
    {
        return (AirTemperature_C <= kFreezeDatum_C) ? EPrecipitationType::Snow
                                                    : EPrecipitationType::Rain;
    }
    return EPrecipitationType::Clear;
}

int32 UThermalWorldSubsystem::StepODE(float dt)
{
    // Stefan-Boltzmann constant [W m^-2 K^-4].
    constexpr float SigmaSB = 5.670374419e-8f;
    constexpr float TC2K = 273.15f;

    // First pass: snapshot current temperatures so the integration step is
    // synchronous (no order-dependence between updates within a step).
    struct FStepUpdate
    {
        UThermalObjectComponent* Comp;
        float NewT_bulk_C;
        // Set when the step is not taken (the non-finite hold): the input the Error names. A
        // non-finite NewT_bulk_C with this null is held too, as "the step".
        const TCHAR* BadInput = nullptr;
        // The absorption twin's rise after the step (UThermalObjectComponent::AbsorptionSlope_C).
        float NewAbsorptionSlope_C = 0.0f;
    };
    TArray<FStepUpdate> Updates;
    Updates.Reserve(RegisteredComponents.Num());

    const bool bLogThisStep = bLogPhysicsState && (StepCounter % 30) == 0;

    for (const TWeakObjectPtr<UThermalObjectComponent>& WeakA : RegisteredComponents)
    {
        UThermalObjectComponent* A = WeakA.Get();
        if (!A) { continue; }
        if (A->IsDirectional()) { continue; }  // directional sources contribute via the solar / per-pixel layers, never integrate or warm up

        // ---- bSkipDynamics: held-at-target with optional warm-up/cool-down relaxation (M3.10.8 R11) ----
        //   target = bSourceEnabled ? Temperature_C : Env.AirTemperature_C
        //   rising? ⇒ warmup τ.  falling? ⇒ cooldown τ.  τ = 0 ⇒ snap (legacy behaviour preserved).
        // Toggle `bSourceEnabled` at runtime to ignite / extinguish — CurrentT_bulk_C then ramps to
        // the new target on the appropriate side's τ. Asymmetric τs (warm fast, cool slow, or vice
        // versa) are the dominant feature this captures vs. a single time-constant model.
        if (A->bSkipDynamics)
        {
            const FThermalEnvironment Env = GetEnvironmentAt(A->GetComponentLocation());
            const float Target = A->bSourceEnabled ? A->Temperature_C : Env.AirTemperature_C;
            const float Tau    = (Target >= A->CurrentT_bulk_C)
                ? A->WarmupTimeConstant_s
                : A->CooldownTimeConstant_s;
            const float NewT   = (Tau > 0.0f)
                ? (Target + (A->CurrentT_bulk_C - Target) * FMath::Exp(-dt / Tau))
                : Target;
            const TCHAR* Bad = nullptr;
            if (!FMath::IsFinite(NewT))
            {
                Bad = !FMath::IsFinite(Target)
                    ? (A->bSourceEnabled ? TEXT("Temperature_C") : TEXT("the air temperature"))
                    : TEXT("the warm-up or cool-down step");
            }
            Updates.Add({ A, NewT, Bad });
            continue;
        }

        const float T_A_C = A->CurrentT_bulk_C;

        // Local environment at this component (volume stack -> DefaultClimateProfile
        // bedrock). Cheap; re-resolved per component per step since volumes are few.
        const FThermalEnvironment Env = GetEnvironmentAt(A->GetComponentLocation());

        // ---- Tier 1 (M3.10.6b): exact exponential relaxation toward T_eq ----
        if (A->DynamicsMode == EThermalDynamicsMode::Tier1Relaxation)
        {
            // τ_eff = τ_preset · (h_baseline / h_actual). The preset is a calm-air,
            // no-source-coupling calibration; wind augmentation and per-source w_i
            // shrink τ proportionally so Tier-1 relaxation rate stays consistent
            // with the physics that drives T_eq. Without the scale, Tier-1 would
            // shift T_eq under wind but ignore the augmented h_c in the rate term
            // (S04 surfaced this).
            float TauScale = 1.0f;
            float SolarPerAlphaC = 0.0f;
            FThermalEqInputs In;
            const float T_eq  = ComputeEquilibriumTemp_C(A, Env, &TauScale, &In, &SolarPerAlphaC);
            // ONE relaxation step (contract §4) — the same StepLevel_C the golden
            // test pins; exact solution of dT/dt = (T_eq - T)/tau over the step,
            // stable for ANY dt (the 0.1 s floor lives inside). The old inline
            // double-floor (preset then product) is equivalent: preset < 0.1
            // implies product < 0.1, floored identically.
            const float NewT  = StepLevel_C(T_A_C, T_eq, A->GetThermalTimeConstant_s(), TauScale, dt);
            if (FMath::IsFinite(TauScale)) { A->LastSolvedTau_s = A->GetThermalTimeConstant_s() * TauScale; }
            const TCHAR* Bad = nullptr;
            if (!FMath::IsFinite(NewT))
            {
                Bad = RS::Thermal::FirstNonFiniteInput(In);
                if (!Bad) { Bad = TEXT("the step"); }
            }
            Updates.Add({ A, NewT, Bad, StepAbsorptionSlope(In, SolarPerAlphaC, A->AbsorptionSlope_C, NewT, dt,
                [A](float TwinTauScale, float) { return A->GetThermalTimeConstant_s() * TwinTauScale; }) });
            continue;
        }

        // ---- Tier 2: resistance-network ODE (radiation + convection + heat-gen) ----
        const float T_A_K = T_A_C + TC2K;
        const float T_A_K4 = T_A_K * T_A_K * T_A_K * T_A_K;

        // Q_net accumulator [W]. Starts with the component's own heat-gen.
        float Q_net = A->HeatGenerationRate_W;

        // Pair-wise radiation: sum over all OTHER non-directional components
        // (Tier-1 receivers, Tier-2 receivers, AND bSkipDynamics actors — a
        // fire stays at its set temperature and continuously radiates).
        for (const TWeakObjectPtr<UThermalObjectComponent>& WeakB : RegisteredComponents)
        {
            UThermalObjectComponent* B = WeakB.Get();
            if (!B || B == A) { continue; }
            if (B->IsDirectional()) { continue; }

            const float T_B_C = B->CurrentT_bulk_C;
            const float T_B_K = T_B_C + TC2K;
            const float T_B_K4 = T_B_K * T_B_K * T_B_K * T_B_K;

            float Pair_d_m;
            const float Coupling = ComputeRadiativeCoupling(A, B, Pair_d_m);
            const float Vis = ComputeOcclusionFactor(A, B, /*bLog=*/bLogThisStep);
            const float Q_rad_AB = SigmaSB * Coupling * Vis * (T_B_K4 - T_A_K4);
            Q_net += Q_rad_AB;
        }

        // Convection to ambient air singleton (M3.10.6a: per-object surface area;
        // M3.10.7: h_natural and T_air come from the local environment; M3.10.8: h is
        // wind-augmented per `ComputeEffectiveConvectionCoeff` — forced + natural).
        const float A_surf_m2 = A->GetSurfaceArea_m2();
        const float h_c_eff  = ComputeEffectiveConvectionCoeff(Env, A->GetOwner(), ResolveForcedConvectionMultiplier(A));
        const float Q_conv   = h_c_eff * A_surf_m2 * (Env.AirTemperature_C - T_A_C);
        Q_net += Q_conv;

        // Longwave exchange with the sky + ground hemispheres (M3.10.7 R13a).
        //   Q_lw = ε·σ·A·[ F_sky·(T_sky⁴ − T⁴) + (1−F_sky)·(T_ground⁴ − T⁴) ],   T_ground ≡ T_air.
        // F_sky is the object's sky-view factor; T_sky is the RESOLVED effective sky
        // temperature (ADR-0030: derived from the live air and humidity, ~12-17 K below air
        // in temperate summer, ~3 K below under a solid overcast) — both from the
        // environment. This is how an object radiatively cools below air temperature
        // under a clear night sky. Ref: ISO 13790 §11.4.6; Li, Jiang & Coimbra 2017 Eq. 22c.
        {
            const float F_sky   = ComputeSkyViewFactor(A, Env);
            const float Eps_A    = FMath::Clamp(A->Emissivity, 0.0f, 1.0f);
            const float T_sky_K  = Env.SkyTemperature_C + TC2K;
            const float T_sky_K4 = T_sky_K * T_sky_K * T_sky_K * T_sky_K;
            const float T_grd_K  = Env.AirTemperature_C + TC2K;
            const float T_grd_K4 = T_grd_K * T_grd_K * T_grd_K * T_grd_K;
            const float Q_lw = Eps_A * SigmaSB * A_surf_m2 *
                (F_sky * (T_sky_K4 - T_A_K4) + (1.0f - F_sky) * (T_grd_K4 - T_A_K4));
            Q_net += Q_lw;
        }

        // Surface-condition producer (slice 3+). Hoisted here so the same TArray feeds
        // slice 5's flux integration AND slice 6's snow clamp without a second call.
        // Source bypass is free — bSkipDynamics actors short-circuited at line ~1706
        // before reaching this Q_net accumulator. PLAN.md §M3.10.12 slice 5 + 6 ALs.
        const TArray<FSurfaceCondition> SurfConds = EvaluateSurfaceConditions(A, Env, h_c_eff);

        // R14 slice 5 — surface-condition energy-balance fluxes. ADR-0006 exact W-form:
        // Q_balance += flux × A_surf × Coverage. Sign convention shared with Tier-1
        // (slice 4): negative flux = cooling.
        {
            float Q_surfcond_W = 0.0f;
            for (const FSurfaceCondition& SC : SurfConds)
            {
                Q_surfcond_W += SC.EnergyBalanceFlux_W_per_m2 * A_surf_m2 * SC.Coverage;
            }
            Q_net += Q_surfcond_W;
        }

        // dT/dt = Q_net / C, integrated explicit-Euler.
        const float C = FMath::Max(A->GetTotalHeatCapacity_J_per_K(), 1.0f);
        const float dT = (Q_net / C) * dt;

        // The non-finite hold, BEFORE the soft clamp: `FMath::Clamp(NaN, -50, 50)` is 50, so a NaN
        // Q_net used to read as a +50 K step every step, with only the stiff-dT Warning to show it.
        if (!FMath::IsFinite(dT))
        {
            // No "heat capacity" case: C is FMath::Max(capacity, 1), which reads NaN as 1, and an
            // infinite C gives dT = 0 unless Q_net is itself not finite (named above).
            const TCHAR* Bad = !FMath::IsFinite(A->HeatGenerationRate_W) ? TEXT("HeatGenerationRate_W")
                             : !FMath::IsFinite(Q_net)                  ? TEXT("Q_net")
                             : TEXT("the step");
            Updates.Add({ A, T_A_C, Bad });
            continue;
        }

        // Soft clamp on per-step delta against stiff blow-ups (sub-Kelvin in normal cases).
        const float ClampedDT = FMath::Clamp(dT, -50.0f, 50.0f);
        if (!FMath::IsNearlyEqual(ClampedDT, dT))
        {
            UE_LOG(LogThermalWorld, Warning,
                TEXT("Stiff dT clamped on '%s' (dT=%.3f -> %.3f K; Q_net=%.2f W; C=%.0f J/K)"),
                *ActorLogName(A->GetOwner()), dT, ClampedDT, Q_net, C);
        }

        // R14 slice 6 — apply cold-layer clamp post-integration. Upper bound only;
        // warming flux that would push above the clamp is absorbed by latent-heat
        // melt (v1 simplification, no melt-depth tracking). PLAN.md §M3.10.12 slice 6.
        const float NewT_raw = T_A_C + ClampedDT;
        const float T_clamp_eff = ResolveClampFromConds(SurfConds);
        const float NewT_clamped = FMath::Min(NewT_raw, T_clamp_eff);
        Updates.Add({ A, NewT_clamped,
                      FMath::IsFinite(NewT_clamped) ? nullptr : TEXT("the cold-layer (snow) clamp") });
    }

    // Second pass: apply all updates atomically — except a step that would make a temperature
    // non-finite, which is not taken: the component keeps its last value, and one Error per
    // episode names the bad input (NonFiniteHeldComponents is the latch).
    int32 Held = 0;
    for (const FStepUpdate& U : Updates)
    {
        if (!U.Comp) { continue; }
        if (!U.BadInput && FMath::IsFinite(U.NewT_bulk_C))
        {
            U.Comp->CurrentT_bulk_C = U.NewT_bulk_C;
            U.Comp->AbsorptionSlope_C = U.NewAbsorptionSlope_C;
            if (NonFiniteHeldComponents.Num() > 0) { NonFiniteHeldComponents.Remove(U.Comp); }
            continue;
        }
        ++Held;
        LogComponentHeldOnce(TEXT("StepODE"), U.Comp, U.BadInput);
    }

    // Periodic logging — once per simulated second, single-line summary so
    // it surfaces at the default Log level without spamming. Engine default
    // log filter shows Log and above; Verbose was getting filtered out.
    ++StepCounter;
    if (bLogPhysicsState && (StepCounter % 30) == 0)  // ~once per second at 30Hz
    {
        FString Summary;
        for (const TWeakObjectPtr<UThermalObjectComponent>& Weak : RegisteredComponents)
        {
            UThermalObjectComponent* Comp = Weak.Get();
            if (!Comp) { continue; }
            const TCHAR* ModeTag =
                Comp->IsDirectional() ? TEXT("[sun]") :
                Comp->bSkipDynamics   ? TEXT("[fixed]") :
                (Comp->DynamicsMode == EThermalDynamicsMode::Tier1Relaxation) ? TEXT("[T1]") : TEXT("[T2]");
            Summary += FString::Printf(TEXT(" %s=%.2fC%s"),
                *ActorLogName(Comp->GetOwner()), Comp->CurrentT_bulk_C, ModeTag);
        }
        UE_LOG(LogThermalWorld, Log, TEXT("[step %d] T_bulk:%s"), StepCounter, *Summary);

        // Phase C: list radiative pairs whose line of sight is attenuated
        // (vis < 1). vis == 0.00 means a solid actor is fully in the path —
        // a tagged RS_ThermalOccluder=0 occluder OR any untagged actor
        // (including other thermal-object meshes); the one-time
        // unmapped-blocker warnings give the per-blocker detail for the
        // untagged case. Emitted in chunks so a busy scene doesn't overrun
        // the log line.
        TArray<FString> OccPairs;
        for (const TWeakObjectPtr<UThermalObjectComponent>& WeakA : RegisteredComponents)
        {
            UThermalObjectComponent* A = WeakA.Get();
            if (!A || A->bSkipDynamics || A->IsDirectional()) { continue; }
            for (const TWeakObjectPtr<UThermalObjectComponent>& WeakB : RegisteredComponents)
            {
                UThermalObjectComponent* B = WeakB.Get();
                if (!B || B == A || B->IsDirectional()) { continue; }
                const float Vis = ComputeOcclusionFactor(A, B, /*bLog=*/false);
                if (Vis < 0.999f)
                {
                    OccPairs.Add(FString::Printf(TEXT("%s<-%s:%.2f"),
                        *ActorLogName(A->GetOwner()), *ActorLogName(B->GetOwner()), Vis));
                }
            }
        }
        if (OccPairs.Num() > 0)
        {
            constexpr int32 PairsPerLine = 8;
            for (int32 i = 0; i < OccPairs.Num(); i += PairsPerLine)
            {
                FString Chunk;
                for (int32 j = i; j < FMath::Min(i + PairsPerLine, OccPairs.Num()); ++j)
                {
                    Chunk += TEXT(" ");
                    Chunk += OccPairs[j];
                }
                UE_LOG(LogThermalWorld, Log,
                    TEXT("[step %d] occlusion (recv<-src:vis):%s"), StepCounter, *Chunk);
            }
        }
    }
    return Held;
}

void UThermalWorldSubsystem::LogComponentHeldOnce(const TCHAR* Where, UThermalObjectComponent* Comp, const TCHAR* Input)
{
    if (!Comp) { return; }
    bool bAlreadyHeld = false;
    NonFiniteHeldComponents.Add(Comp, &bAlreadyHeld);
    if (bAlreadyHeld) { return; }
    const TCHAR* ModeTag = Comp->bSkipDynamics ? TEXT("skip-dynamics")
        : (Comp->DynamicsMode == EThermalDynamicsMode::Tier1Relaxation) ? TEXT("Tier-1") : TEXT("Tier-2");
    UE_LOG(LogThermalWorld, Error,
        TEXT("%s: component on '%s' (%s): CurrentT_bulk_C is not finite (bad input: %s); it keeps its ")
        TEXT("last value, %.4f C. One Error per episode: the next is logged after it steps finite again."),
        Where, *ActorLogName(Comp->GetOwner()), ModeTag, Input ? Input : TEXT("the step"), Comp->CurrentT_bulk_C);
}

// ============================================================================
// Phase C (M3.10.4) — radiative-pair geometry & occlusion
// ============================================================================

float UThermalWorldSubsystem::ComputeRadiativeCoupling(
    const UThermalObjectComponent* A,
    const UThermalObjectComponent* B,
    float& OutDistance_m) const
{
    if (!A || !B)
    {
        OutDistance_m = MinPairDistance_m;
        return 0.0f;
    }

    // M3.10.6a: surface-to-surface distance — subtract each endpoint's
    // effective near-surface radius so a wide nearby body isn't treated as a
    // far-away point in the 1/d^2 falloff. Floored at MinPairDistance_m.
    const float d_centre_m = FVector::Dist(A->GetComponentLocation(), B->GetComponentLocation()) * 0.01f;
    const float d_surf_m   = FMath::Max(d_centre_m - A->GetEffectiveRadius_m() - B->GetEffectiveRadius_m(),
                                        MinPairDistance_m);
    OutDistance_m = d_surf_m;

    // Geometric mean of emissivities as the pair coupling factor — range
    // [0..1], never amplifies beyond either endpoint.
    const float Eps_pair = FMath::Sqrt(FMath::Max(A->Emissivity * B->Emissivity, 0.0f));

    // M3.10.6a: per-object surface areas. sqrt(A_A · A_B) keeps the effective
    // area bounded between the two; /4 ≈ the mean projected area of a convex
    // body. This whole `A_eff / d^2` factor is still a lump — the proper
    // point-to-point view factor (or an MC ray-cast estimate that also absorbs
    // occlusion) is gated behind the M3.10.6 spike (see PLAN).
    const float A_eff_m2 = 0.25f * FMath::Sqrt(FMath::Max(A->GetSurfaceArea_m2() * B->GetSurfaceArea_m2(), 0.0f));

    const float Falloff = 1.0f / (d_surf_m * d_surf_m);
    return Eps_pair * EffectiveArea_m2 * A_eff_m2 * Falloff;
}

float UThermalWorldSubsystem::ComputeOcclusionFactor(
    const UThermalObjectComponent* A,
    const UThermalObjectComponent* B,
    bool bLog)
{
    if (!A || !B) { return 1.0f; }
    return ComputeOcclusionFactor(A, B->GetComponentLocation(), B->GetOwner(), bLog);
}

float UThermalWorldSubsystem::TraceOcclusionRay(
    const FVector& StartW, const FVector& EndW,
    FCollisionQueryParams& QP, bool bLog,
    const AActor* LogOwnerA, const AActor* LogOwnerB)
{
    UWorld* World = GetWorld();
    if (!World) { return 1.0f; }

    const FVector RayVec = EndW - StartW;
    const float   RayLen = RayVec.Size();
    if (RayLen <= KINDA_SMALL_NUMBER) { return 1.0f; }  // colocated endpoints
    const FVector RayDir = RayVec / RayLen;

    float   RayFactor = 1.0f;
    bool    bBlocked  = false;
    FVector SegStart  = StartW;

    // ECC_Visibility stops at the first blocking hit, so a single multi-trace
    // would miss occluders behind the first one — re-trace, adding each
    // processed actor to the ignore list. Bounded by a safety counter (at most
    // this many occluders in one line of sight).
    for (int32 Safety = 0; Safety < 32; ++Safety)
    {
        FHitResult Hit;
        if (!World->LineTraceSingleByChannel(Hit, SegStart, EndW, ECC_Visibility, QP))
        {
            break;  // clear the rest of the way
        }

        AActor* HitActor = Hit.GetActor();
        UThermalOccluderComponent* Occ = HitActor
            ? HitActor->FindComponentByClass<UThermalOccluderComponent>()
            : nullptr;

        if (!Occ)
        {
            // Unmapped (or actor-less) blocker — fully opaque, the conservative
            // default for uncharacterised scene geometry.
            bBlocked = true;
            if (bLog && HitActor)
            {
                const FString Key = FString::Printf(TEXT("%s|%s|%s"),
                    LogOwnerA ? *LogOwnerA->GetName() : TEXT("?"),
                    LogOwnerB ? *LogOwnerB->GetName() : TEXT("?"),
                    *HitActor->GetName());
                if (!WarnedUnmappedOccluders.Contains(Key))
                {
                    WarnedUnmappedOccluders.Add(Key);
                    UE_LOG(LogThermalWorld, Warning,
                        TEXT("Thermal radiation pair '%s' <- '%s' is blocked by '%s', which has no ")
                        TEXT("UThermalOccluderComponent / RS_ThermalOccluder= tag — treating it as fully ")
                        TEXT("opaque. Tag it RS_ThermalOccluder=<0..1> if it should transmit thermal radiation."),
                        *ActorLogName(LogOwnerA), *ActorLogName(LogOwnerB), *ActorLogName(HitActor));
                }
            }
            break;
        }

        // Chord through this occluder from its bounds — the thinnest world-
        // aligned dimension (cheap, consistent with the bounding-box approx).
        // A near-flat occluder yields ~0 chord -> ComputeTransmissionFactor
        // falls back to ThicknessOverride_m.
        float Chord_m = 0.0f;
        if (const UPrimitiveComponent* HitComp = Hit.GetComponent())
        {
            const FVector Ext = HitComp->Bounds.BoxExtent;  // half-extents, world AABB
            Chord_m = 2.0f * FMath::Min3(Ext.X, Ext.Y, Ext.Z) * 0.01f;
        }
        else if (HitActor)
        {
            const FVector Ext = HitActor->GetComponentsBoundingBox(true).GetExtent();
            Chord_m = 2.0f * FMath::Min3(Ext.X, Ext.Y, Ext.Z) * 0.01f;
        }

        RayFactor *= Occ->ComputeTransmissionFactor(Chord_m, GOccluderReferenceThickness_m);
        if (RayFactor <= KINDA_SMALL_NUMBER) { bBlocked = true; break; }

        // Skip past this occluder and re-trace for the next in the path.
        QP.AddIgnoredActor(HitActor);
        SegStart = Hit.ImpactPoint + RayDir * 2.0f;  // 2 cm nudge off the surface
        if (FVector::DotProduct(EndW - SegStart, RayDir) <= 0.0f) { break; }  // reached the end
    }

    return bBlocked ? 0.0f : FMath::Clamp(RayFactor, 0.0f, 1.0f);
}

float UThermalWorldSubsystem::ComputeOcclusionFactor(
    const UThermalObjectComponent* A,
    const FVector& EndW,
    AActor* OwnerB,
    bool bLog)
{
    UWorld* World = GetWorld();
    if (!World || !A) { return 1.0f; }

    AActor* OwnerA = A->GetOwner();

    // A-side trace-origin bundle. Offsets are component-relative; default
    // pattern is a single zero offset (centre-to-centre ray).
    const TArray<FVector>& Pattern = A->OcclusionSamplePattern;
    const int32 NumRays = FMath::Max(Pattern.Num(), 1);

    float FactorSum = 0.0f;
    for (int32 RayIdx = 0; RayIdx < NumRays; ++RayIdx)
    {
        const FVector Offset = Pattern.IsValidIndex(RayIdx) ? Pattern[RayIdx] : FVector::ZeroVector;
        const FVector StartW = Offset.IsNearlyZero()
            ? A->GetComponentLocation()
            : A->GetComponentTransform().TransformPosition(Offset);

        // Fresh query params per ray: ignore A's and B's owning actors so the
        // trace never self-hits its own endpoints; TraceOcclusionRay then walks
        // the path occluder-by-occluder.
        FCollisionQueryParams QP(FName(TEXT("ThermalOcclusion")), /*bTraceComplex=*/false);
        if (OwnerA) { QP.AddIgnoredActor(OwnerA); }
        if (OwnerB) { QP.AddIgnoredActor(OwnerB); }

        FactorSum += TraceOcclusionRay(StartW, EndW, QP, bLog, OwnerA, OwnerB);
    }

    return FactorSum / static_cast<float>(NumRays);
}

float UThermalWorldSubsystem::ComputeDirectionalVisibility(
    const UThermalObjectComponent* Receiver,
    const UThermalObjectComponent* Sun)
{
    UWorld* World = GetWorld();
    if (!World || !Receiver) { return 1.0f; }
    if (!Sun || !Sun->IsDirectional()) { return 1.0f; }

    const FVector Dir = Sun->GetEffectiveDirectionOrPosition().GetSafeNormal();  // unit, TOWARD the sun
    if (Dir.IsNearlyZero()) { return 1.0f; }

    const FVector RecvLoc = Receiver->GetComponentLocation();
    const FVector StartW  = RecvLoc + Dir * 2.0f;       // 2 cm nudge off the receiver's surface
    const FVector EndW    = RecvLoc + Dir * 1.0e7f;     // ~100 km — the sun is "at infinity"

    FCollisionQueryParams QP(FName(TEXT("ThermalSunVisibility")), /*bTraceComplex=*/false);
    if (AActor* RecvOwner = Receiver->GetOwner()) { QP.AddIgnoredActor(RecvOwner); }
    if (AActor* SunOwner  = Sun->GetOwner())      { QP.AddIgnoredActor(SunOwner); }

    return TraceOcclusionRay(StartW, EndW, QP, /*bLog=*/false, /*LogOwnerA=*/nullptr, /*LogOwnerB=*/nullptr);
}

float UThermalWorldSubsystem::ComputeSkyViewFactor(const UThermalObjectComponent* A,
                                                   const FThermalEnvironment& Env) const
{
    const float EnvOpen = FMath::Clamp(Env.SkyOpenness, 0.0f, 1.0f);
    const float Override = A ? FMath::Clamp(A->SkyViewFactorOverride, 0.0f, 1.0f) : 1.0f;
    // The environment volume / climate profile sets the regional baseline; the
    // per-object override only ever clamps it down (an object under an overhang
    // in an otherwise open scene).
    // TODO(feature): also min() with a geometric upward-hemisphere occlusion trace
    // from A's location (under trees / awnings) — would make this non-const.
    return FMath::Min(EnvOpen, Override);
}

// R14 / M3.10.12 (ADR-0006). v1 intensity-saturation constants chosen for "steady rain
// reads as fully wet, sustained snowfall reads as fully covered" — see ADR-0006
// open question on coverage thresholds.
namespace
{
    constexpr float kWetIntensitySaturate_mm_per_h  = 5.0f;
    constexpr float kSnowIntensitySaturate_mm_per_h = 2.0f;

    // Constant per-kind targets in v1. ε_target_Snow / α_target_Snow per ADR-0006.
    // α_target_Wet = material.α (filled at evaluator time — rain doesn't change solar
    // absorptivity meaningfully); ε_target_Wet = 0.96 (water surface ε is high).
    constexpr float kEpsTarget_Wet   = 0.96f;
    constexpr float kEpsTarget_Snow  = 0.85f;
    constexpr float kAlphaTarget_Snow = 0.15f;

    // R14 slice 4 — Lewis-analogy evap. Module-local thermodynamic constants used by the
    // Wet kind's Q_evap producer in EvaluateSurfaceConditions. PLAN.md §M3.10.12 slice 4.
    // The values are those of a level's film (Thermal/ThermalWetness.h).
    constexpr float kRhoAir_kg_per_m3   = RS::Thermal::Wet::AirDensity_kg_per_m3;   // Sea-level standard; v1 ignores T-variation.
    constexpr float kCpAir_J_per_kgK    = RS::Thermal::Wet::AirHeat_J_per_kgK;      // Specific heat capacity of air at constant pressure.
    constexpr float kLatentVap_J_per_kg = RS::Thermal::Wet::LatentHeat_J_per_kg;    // Latent heat of vaporization of water near 25 °C.
    constexpr float kMolarMassWater_kg_per_mol = RS::Thermal::Wet::MolarMassWater_kg_per_mol;
    constexpr float kGasConstant_J_per_molK    = RS::Thermal::Wet::GasConstant_J_per_molK;

    // Magnus form saturation vapor pressure (Alduchov & Eskridge 1996,
    // "Improved Magnus Form Approximation of Saturation Vapor Pressure",
    // J. Appl. Meteorol. 35, 601–609). Validity 0–60 °C ±0.1 %. Sub-freezing
    // surfaces fall under slice 6's snow-clamp path, not the evap path —
    // we keep this single-branch for v1.
    // Ref: Alduchov & Eskridge 1996; WMO 8 Annex 4.B.
    static float FSaturatedVaporPressure_Pa(float T_C)
    {
        return 611.2f * FMath::Exp((17.62f * T_C) / (243.12f + T_C));
    }

    // Lewis-analogy evaporative flux for a fully-wetted surface (W/m², signed).
    // Negative = cooling. Caller multiplies by Coverage to get the per-condition flux.
    //   h_mass = h_c / (ρ_air · c_p_air)         [m/s]
    //   ρ_sat(T) = M_water · p_sat(T) / (R · T_K)  [kg/m³]   (ideal gas)
    //   Q_evap = −h_mass · max(ρ_sat(T_surf) − ρ_vap_air, 0) · L_v   [W/m²]
    // max(...,0) clamp: v1 never *condenses* warming — when air is more humid than the
    // wet surface can desorb (cold dewy surface), the flux is 0 rather than positive.
    // Condensation warming is a v2 question, called out in PLAN's deferred-to-v2 list.
    // Ref: Incropera, "Fundamentals of Heat and Mass Transfer" §6.7 (Chilton–Colburn /
    // Lewis analogy); ASHRAE Fundamentals Ch. 6.
    static float ComputeLewisAnalogyEvapFlux_W_per_m2(float T_surf_C, float T_air_C, float Humidity_pct, float h_c_eff)
    {
        const float p_sat_surf = FSaturatedVaporPressure_Pa(T_surf_C);
        const float p_sat_air  = FSaturatedVaporPressure_Pa(T_air_C);
        const float T_surf_K   = T_surf_C + 273.15f;
        const float T_air_K    = T_air_C  + 273.15f;
        const float Rho_sat_surf = (kMolarMassWater_kg_per_mol * p_sat_surf) / (kGasConstant_J_per_molK * FMath::Max(T_surf_K, KINDA_SMALL_NUMBER));
        const float RH           = FMath::Clamp(Humidity_pct, 0.0f, 100.0f) * 0.01f;
        const float Rho_vap_air  = RH * (kMolarMassWater_kg_per_mol * p_sat_air) / (kGasConstant_J_per_molK * FMath::Max(T_air_K, KINDA_SMALL_NUMBER));
        const float DeltaRho     = FMath::Max(Rho_sat_surf - Rho_vap_air, 0.0f);
        const float h_mass       = FMath::Max(h_c_eff, 0.0f) / (kRhoAir_kg_per_m3 * kCpAir_J_per_kgK);
        return -h_mass * DeltaRho * kLatentVap_J_per_kg;
    }
}

UThermalWorldSubsystem::FSurfaceShaderScalars UThermalWorldSubsystem::ResolveSurfaceShaderScalars(
    const TArray<FSurfaceCondition>& Conds, float MaterialEpsilon)
{
    // R14 slice 7 — see ADR-0006 §Composition. Wetness sums Wet Coverage; Eps lerps
    // through each condition target in registration order. Pure-data; no env access.
    FSurfaceShaderScalars Out;
    Out.Eps_eff = FMath::Clamp(MaterialEpsilon, 0.0f, 1.0f);
    for (const FSurfaceCondition& C : Conds)
    {
        if (C.Kind.ToString().Equals(TEXT("Wet"), ESearchCase::IgnoreCase))
        {
            Out.Wetness_eff += C.Coverage;
        }
        Out.Eps_eff = FMath::Lerp(Out.Eps_eff, C.EmissivityTarget, FMath::Clamp(C.Coverage, 0.0f, 1.0f));
    }
    Out.Wetness_eff = FMath::Clamp(Out.Wetness_eff, 0.0f, 1.0f);
    return Out;
}

// NOTE: this is a component's rule for rain, and it stays this one by decision (RS ADR-0066): wet as long as it rains, by the rate,
// with no water that stays and dries. A level has a film and a wet surface beside its dry one (AdvanceWetTwin); a wetness set by hand
// (FThermalEnvironment::Wetness) is a level's too. The tags RS_SurfaceCondition and RS_WeatherShelter act here, on components only.
TArray<FSurfaceCondition> UThermalWorldSubsystem::EvaluateSurfaceConditions(
    const UThermalObjectComponent* A,
    const FThermalEnvironment& Env,
    float h_c_eff) const
{
    TArray<FSurfaceCondition> Out;
    if (!A) { return Out; }

    const float SkyView = ComputeSkyViewFactor(A, Env);
    const float ShelterGate = A->bWeatherSheltered ? 0.0f : 1.0f;
    const float T_surf_C = A->CurrentT_bulk_C;  // last-frame bulk; matches h_r linearisation pattern (slice 4 AL §A6)

    auto EnvCoverage = [SkyView, ShelterGate](float Intensity_mm_h, float Saturate_mm_h) -> float
    {
        const float Norm = FMath::Clamp(Intensity_mm_h / FMath::Max(Saturate_mm_h, KINDA_SMALL_NUMBER), 0.0f, 1.0f);
        return Norm * SkyView * ShelterGate;
    };

    // ---- Environmentally-derived condition for the current precipitation kind ----
    FSurfaceCondition EnvCond;
    bool bHaveEnvCond = false;
    switch (Env.PrecipitationType)
    {
        case EPrecipitationType::Rain:
            EnvCond.Kind                       = TEXT("Wet");
            EnvCond.Coverage                   = EnvCoverage(Env.PrecipitationIntensity, kWetIntensitySaturate_mm_per_h);
            EnvCond.EmissivityTarget           = kEpsTarget_Wet;
            EnvCond.AbsorptivityTarget         = A->SolarAbsorptivity;  // rain doesn't change α
            EnvCond.BulkTempClamp_C            = TNumericLimits<float>::Max();
            // Lewis-analogy evap flux (W/m², signed; negative = cooling). PLAN slice 4 AL.
            // Caller multiplies by Coverage when integrating into Q_balance.
            EnvCond.EnergyBalanceFlux_W_per_m2 = ComputeLewisAnalogyEvapFlux_W_per_m2(
                T_surf_C, Env.AirTemperature_C, Env.Humidity_pct, h_c_eff);
            bHaveEnvCond = true;
            break;
        case EPrecipitationType::Snow:
            EnvCond.Kind                       = TEXT("Snow");
            EnvCond.Coverage                   = EnvCoverage(Env.PrecipitationIntensity, kSnowIntensitySaturate_mm_per_h);
            EnvCond.EmissivityTarget           = kEpsTarget_Snow;
            EnvCond.AbsorptivityTarget         = kAlphaTarget_Snow;
            // The cold-layer clamp: min-composed across active conditions (ResolveClampFromConds)
            // and applied as an upper bound by both solvers (StepODE, RS::ThermalEq's TClampC).
            EnvCond.BulkTempClamp_C            = 0.0f;
            EnvCond.EnergyBalanceFlux_W_per_m2 = 0.0f;
            bHaveEnvCond = true;
            break;
        case EPrecipitationType::Clear:
        default:
            bHaveEnvCond = false;  // clear is no condition
            break;
    }

    if (bHaveEnvCond) { Out.Add(EnvCond); }

    // ---- Authored conditions ----
    //
    // Per ADR-0006 composition: an authored entry of the same Kind as an environmental
    // entry replaces it (authoring intent wins). An authored entry with no matching
    // environmental kind adds a new condition (e.g. RS_SurfaceCondition=soot,0.8 — Soot
    // has no v1 environmental driver). Coverage<0 ("auto") = take the environmental
    // result verbatim; Coverage>=0 (literal) = override + ignore shelter.
    for (const FAuthoredSurfaceCondition& Authored : A->AuthoredSurfaceConditions)
    {
        if (Authored.Kind.IsNone()) { continue; }

        const FString KindLower = Authored.Kind.ToString().ToLower();
        FSurfaceCondition Resolved;
        Resolved.Kind = Authored.Kind;

        // Fill targets based on known kinds; unknown kinds get inert targets (Coverage
        // still propagates but the lerps no-op since targets match material defaults).
        if (KindLower == TEXT("wet"))
        {
            Resolved.EmissivityTarget           = kEpsTarget_Wet;
            Resolved.AbsorptivityTarget         = A->SolarAbsorptivity;
            Resolved.BulkTempClamp_C            = TNumericLimits<float>::Max();
            // Same Lewis-analogy flux as the env-derived Wet — authored Wet differs only
            // in coverage source (literal vs env). PLAN slice 4 AL.
            Resolved.EnergyBalanceFlux_W_per_m2 = ComputeLewisAnalogyEvapFlux_W_per_m2(
                T_surf_C, Env.AirTemperature_C, Env.Humidity_pct, h_c_eff);
        }
        else if (KindLower == TEXT("snow"))
        {
            Resolved.EmissivityTarget           = kEpsTarget_Snow;
            Resolved.AbsorptivityTarget         = kAlphaTarget_Snow;
            Resolved.BulkTempClamp_C            = 0.0f;
            Resolved.EnergyBalanceFlux_W_per_m2 = 0.0f;
        }
        else
        {
            // Forward-compat: future kinds slot in by data. v1 targets are no-op.
            Resolved.EmissivityTarget           = A->Emissivity;
            Resolved.AbsorptivityTarget         = A->SolarAbsorptivity;
            Resolved.BulkTempClamp_C            = TNumericLimits<float>::Max();
            Resolved.EnergyBalanceFlux_W_per_m2 = 0.0f;
        }

        // Find any environmentally-derived condition of the same Kind; replace it if so.
        bool bReplaced = false;
        for (FSurfaceCondition& Existing : Out)
        {
            if (Existing.Kind == Authored.Kind)
            {
                // Auto = "take env coverage", literal = "this value, ignore env+shelter".
                if (Authored.Coverage < 0.0f)
                {
                    Resolved.Coverage = Existing.Coverage;
                }
                else
                {
                    Resolved.Coverage = FMath::Clamp(Authored.Coverage, 0.0f, 1.0f);
                }
                Existing = Resolved;
                bReplaced = true;
                break;
            }
        }
        if (!bReplaced)
        {
            // No matching env condition. For "auto" with no env driver: coverage is 0
            // (e.g. RS_SurfaceCondition=wet,auto under clear sky); for a literal: use it.
            Resolved.Coverage = (Authored.Coverage < 0.0f)
                ? 0.0f
                : FMath::Clamp(Authored.Coverage, 0.0f, 1.0f);
            Out.Add(Resolved);
        }
    }

    return Out;
}

UThermalWorldSubsystem::FEnvFieldTexel
UThermalWorldSubsystem::ComputeEnvFieldTexel(const FThermalEnvironment& Env) const
{
    // ADR-0017 — per-texel env-field resolve for the landscape bake. Reuses the per-object solver's
    // Lewis-analogy evap + snow clamp, so a baked texel cannot disagree with a GetEnvironmentAt
    // point query (the single-source-of-truth invariant the divergence-guard test asserts).
    FEnvFieldTexel T;

    constexpr float kSigmaSB                   = 5.670374419e-8f;
    constexpr float kTC2K                      = 273.15f;
    constexpr float kWetIntensitySaturate_mm_h = 5.0f;   // matches EvaluateSurfaceConditions
    constexpr float kSnowIntensitySaturate_mm_h = 2.0f;  // matches EvaluateSurfaceConditions
    constexpr float kLandscapeEmissivity       = 0.95f;  // representative terrain ε for h_r

    // NOTE: there is no surface-temperature term here at all, and that is the v1 design, not an
    // omission. A wet texel relaxes toward the WET-BULB target from AIR temperature (evaporation
    // pins it there), and the snow clamp is likewise air/phase driven — so nothing in this
    // resolve reads solar. A `T_surf = air + SolarSurfaceGain·sin^k` local was carried here until
    // 2026-09-20 and was DEAD for exactly that reason (BakeMemoKey's comment had already found
    // it, which is why solar is deliberately excluded from the memo key: keying on a dead,
    // spatially-varying field would make every texel under a solar gradient unique and defeat
    // the memo — the RPC-timeout guard). Deleted with its ElevFac parameter rather than
    // left to imply a solar dependence the branch does not have.
    // DEBT(thermal): the per-region mini-solver (#76/R16) is what would give this a real
    // per-texel surface temperature; until then the wet target is the whole model.

    if (Env.PrecipitationType == EPrecipitationType::Rain && Env.PrecipitationIntensity > 0.0f)
    {
        // A wet surface evaporatively cools toward the WET-BULB temperature — a function of air
        // temp + humidity, largely INDEPENDENT of the dry surface T. We output that ABSOLUTE wet
        // target (not a delta): the material lerps each region's BaseTC toward it by Wetness, which
        // is per-region-correct (C++ has no per-region dry T — the region map lives in the material;
        // a single C++ delta applied to per-region BaseTC over-/under-cools).
        // The target is the root of T = T_air + flux(T)·Cov/W_env (relax from T_air, NOT air+solar:
        // the wet surface is evap-pinned near wet-bulb). One-shot flux(T_dry)/W_env blows up to
        // <0°C (offline model); the per-step fixed point is
        // unstable (steep dflux/dT — same reason the solver relaxes), so DAMP it. 12 damped steps
        // match a 60-step bisection (≈ wet-bulb ~20°C for air 25 / RH 60).
        // DEBT(thermal): drops the residual solar-on-wet term (a sunlit wet rock is a bit warmer
        // than a shaded one) — uniform wet-bulb target per location. The #76/R16 mini-solver and
        // the registered wet plates (exact Q_evap) carry the precise per-surface value.
        const float h_c      = ComputeEffectiveConvectionCoeff(Env, /*Actor=*/nullptr, /*ForcedMultiplier=*/1.0f);
        const float Coverage = FMath::Clamp(Env.PrecipitationIntensity / kWetIntensitySaturate_mm_h, 0.0f, 1.0f);
        float T_wet = Env.AirTemperature_C;
        for (int32 It = 0; It < 12; ++It)
        {
            const float T_m_K = 0.5f * ((T_wet + kTC2K) + (Env.AirTemperature_C + kTC2K));
            const float h_r   = 4.0f * kLandscapeEmissivity * kSigmaSB * T_m_K * T_m_K * T_m_K;
            const float W_env = FMath::Max(h_c + h_r, (float)KINDA_SMALL_NUMBER);
            const float Flux  = ComputeLewisAnalogyEvapFlux_W_per_m2(
                T_wet, Env.AirTemperature_C, Env.Humidity_pct, h_c);   // signed; negative = cooling
            const float Target = Env.AirTemperature_C + (Flux * Coverage) / W_env;
            T_wet += 0.5f * (Target - T_wet);   // damped relaxation (stable; raw fixed point diverges)
        }
        T.WetTargetC = T_wet;     // absolute wet-bulb-ish target; material lerps BaseTC→here by Wetness
        T.Wetness    = Coverage;
    }
    else if (Env.PrecipitationType == EPrecipitationType::Snow && Env.PrecipitationIntensity > 0.0f)
    {
        // Snow cold-layer clamp (ADR-0006): coverage past the threshold pins the surface to 0 °C.
        const float Coverage = FMath::Clamp(Env.PrecipitationIntensity / kSnowIntensitySaturate_mm_h, 0.0f, 1.0f);
        if (Coverage > 0.1f)   // matches the solver's clamp threshold
        {
            T.SnowClampC = 0.0f;   // kEpsTarget/clamp for snow is 0 °C
            T.bHasClamp  = true;
        }
    }
    // Clear → inert (no evap, no clamp) by construction.
    return T;
}

uint32 UThermalWorldSubsystem::BakeMemoKey(const FThermalEnvironment& E)
{
    // ADR-0018 slice 4, Cond 5 — see the header doc. FNV-1a over the fields ComputeEnvFieldTexel
    // ACTUALLY consumes, phase EXACT, continuous drivers coarse-bucketed (bounds the cache →
    // the RPC-timeout guard). NOTE (branch > doc): the ADR/DEBT note claimed the old key "ignores
    // solar that ComputeEnvFieldTexel reads", but the executing branch shows `T_surf_C` (the ONLY
    // SolarSurfaceGain consumer) is DEAD — the wet-target relaxes from air temp (evap-pinned to wet-bulb),
    // not the solar-warmed surface (a documented v1 approximation, DEBT at ComputeEnvFieldTexel). So
    // solar does NOT affect the texel and is deliberately EXCLUDED: keying on a dead, spatially-varying
    // field would make every texel under a solar gradient a unique key → defeat the memo → reopen the
    // timeout. The genuine omission was CONVECTION (h_c feeds the wet-bulb W_env + the Lewis flux) and
    // WIND (forced convection) — those are included.
    auto Q = [](float V, float Step) -> int32 { return FMath::RoundToInt(V / Step); };
    uint32 K = 2166136261u;
    auto Fold = [&K](int32 V)
    {
        const uint32 B = static_cast<uint32>(V);
        K = (K ^ (B & 0xFFu)) * 16777619u;         K = (K ^ ((B >> 8)  & 0xFFu)) * 16777619u;
        K = (K ^ ((B >> 16) & 0xFFu)) * 16777619u; K = (K ^ ((B >> 24) & 0xFFu)) * 16777619u;
    };
    Fold(static_cast<int32>(E.PrecipitationType));              // EXACT — resolved emergent phase
    Fold(Q(E.PrecipitationIntensity,                  0.1f));   // mm/h
    Fold(Q(E.AirTemperature_C,                        0.25f));  // °C (relaxation smooth in air temp)
    Fold(Q(E.Humidity_pct,                            1.0f));   // %
    Fold(Q(E.ConvectionCoefficient_W_per_m2K,         0.5f));   // W/m²K — the real omission (feeds W_env)
    Fold(Q(static_cast<float>(E.WindVelocity.Size()), 0.25f));  // m/s — forced convection, also omitted
    return K;
}

uint32 UThermalWorldSubsystem::EnvFieldBakeSignature(const UTextureRenderTarget2D* RT, const FVector2D& MinXY,
                                                     const FVector2D& SizeXY, float SampleZ,
                                                     float TraceZTop, float TraceZBottom) const
{
    auto FoldF = [](uint32& Hsh, float V)
    {
        uint32 Bits; FMemory::Memcpy(&Bits, &V, sizeof(Bits));
        Hsh = (Hsh ^ Bits) * 16777619u;
    };
    auto FoldU = [](uint32& Hsh, uint32 B) { Hsh = (Hsh ^ B) * 16777619u; };
    // ADR-0018 Cond 6 (REBUILT). Fold a climate profile's bake-relevant BASE fields by VALUE —
    // an edit can change them in place (no runtime write does: ADR-0048), and two
    // profiles with identical values bake identically, so value-folding is both sufficient and
    // correct (no pointer identity needed). Diurnal-curve assets are folded by pointer (a swap
    // invalidates; an in-place curve-point edit does not — a rare, documented residual; TOD + the
    // ElevFac fold below cover the sun side).
    auto FoldProfileBase = [&FoldF, &FoldU](uint32& Hsh, const UThermalClimateProfile* P)
    {
        if (!P) { FoldF(Hsh, -9.0f); return; }
        FoldF(Hsh, P->AirTemperatureMean_C); FoldF(Hsh, P->AirTemperatureRange_C); FoldF(Hsh, P->AirTemperaturePeakHour_h);
        FoldF(Hsh, P->bOverride_AirTemperature ? P->AirTemperature_C : -123.0f);
        // ADR-0030: the MODEL is half of what determines the sky, so it folds beside the value
        // it qualifies. Two profiles with the same 8 °C and different models are different
        // skies; without this a live model flip would keep a stale bake.
        FoldU(Hsh, (uint32)P->ClearSkyModel);
        FoldF(Hsh, P->ClearSkyTemperature_C); FoldF(Hsh, P->SkyOpenness); FoldF(Hsh, P->CloudCover_frac);
        FoldF(Hsh, P->ConvectionCoefficient_W_per_m2K); FoldF(Hsh, P->SolarBulkGain_C); FoldF(Hsh, P->SolarSurfaceGain_C);
        FoldF(Hsh, P->PrecipitationRate_mm_per_h); FoldF(Hsh, P->Humidity_pct);
        FoldF(Hsh, (float)P->WindVelocity_m_per_s.X); FoldF(Hsh, (float)P->WindVelocity_m_per_s.Y); FoldF(Hsh, (float)P->WindVelocity_m_per_s.Z);
        FoldU(Hsh, (uint32)(UPTRINT)P->AirTemperatureCurve.Get()); FoldU(Hsh, (uint32)(UPTRINT)P->DiurnalShapeCurve.Get());
    };
    // Fold a profile fully: its base, plus — if banded (the ADR-0018 climate field) — every band's
    // world-space region + the band's inner profile base, so a climate-field edit invalidates the bake.
    auto FoldProfile = [&FoldF, &FoldProfileBase](uint32& Hsh, const UThermalClimateProfile* P)
    {
        FoldProfileBase(Hsh, P);
        if (const UBandedClimateProfile* B = Cast<UBandedClimateProfile>(P))
        {
            for (const FClimateBand& Band : B->Bands)
            {
                FoldF(Hsh, (float)Band.Region.Min.X); FoldF(Hsh, (float)Band.Region.Min.Y); FoldF(Hsh, (float)Band.Region.Min.Z);
                FoldF(Hsh, (float)Band.Region.Max.X); FoldF(Hsh, (float)Band.Region.Max.Y); FoldF(Hsh, (float)Band.Region.Max.Z);
                FoldProfileBase(Hsh, Band.Profile);   // band inner profiles are plain (one level)
            }
        }
    };
    // ADR-0048: a layer's runtime overrides: for each field an is-set bit, then its value when set.
    // They are inputs to GetEnvironmentAt beside the profiles and the authored overrides, and this
    // signature hashes inputs, not the resolved environment, so without them a set_environment after a
    // bake left the bake stale. The bit, not a sentinel value, says "unset": an override equal to a
    // sentinel would hash as no override and skip the rebake. Test:
    // RealisticSensors.Thermal.EnvOverrides.OverrideRebakesField (its sentinel-value case).
    auto FoldOverrides = [&FoldF, &FoldU](uint32& Hsh, const FThermalEnvOverrides* O)
    {
        if (!O) { FoldU(Hsh, 0xE0u); return; }
        FoldU(Hsh, 0xE1u);
        auto FoldOpt = [&FoldF, &FoldU, &Hsh](const TOptional<float>& V)
        {
            FoldU(Hsh, V.IsSet() ? 1u : 0u);
            if (V.IsSet()) { FoldF(Hsh, V.GetValue()); }
        };
        FoldOpt(O->AirTemperatureMean_C); FoldOpt(O->AirTemperatureRange_C); FoldOpt(O->AirTemperaturePeakHour_h);
        FoldU(Hsh, O->ClearSkyModel.IsSet() ? 1u + (uint32)O->ClearSkyModel.GetValue() : 0u);
        FoldOpt(O->ClearSkyTemperature_C); FoldOpt(O->ConvectionCoefficient_W_per_m2K);
        FoldOpt(O->SolarBulkGain_C); FoldOpt(O->SolarSurfaceGain_C);
        FoldOpt(O->AirTemperature_C); FoldOpt(O->Humidity_pct); FoldOpt(O->CloudCover_frac);
        FoldOpt(O->PrecipitationRate_mm_per_h);
        // Not the wetness set by hand: it wets levels, and nothing of this field reads it (RS ADR-0066).
        FoldU(Hsh, O->WindVelocity_m_per_s.IsSet() ? 1u : 0u);
        if (O->WindVelocity_m_per_s.IsSet())
        {
            const FVector& W = O->WindVelocity_m_per_s.GetValue();
            FoldF(Hsh, (float)W.X); FoldF(Hsh, (float)W.Y); FoldF(Hsh, (float)W.Z);
        }
    };
    uint32 Sig = 2166136261u;
    FoldF(Sig, TimeOfDay_Hours);
    // NOTE: no solar fold. It was here for `T_surf` inside ComputeEnvFieldTexel, which was
    // dead and is gone (2026-09-20) — this field is wet-target / snow-clamp only, and those
    // are air/phase driven. TimeOfDay_Hours above still moves with the clock.
    FoldF(Sig, (float)MinXY.X); FoldF(Sig, (float)MinXY.Y);
    FoldF(Sig, (float)SizeXY.X); FoldF(Sig, (float)SizeXY.Y); FoldF(Sig, SampleZ);
    // The target's size and the trace span (testbed 2.1i): the same target resized, or a new span,
    // over unchanged inputs was skipped. The target itself is not folded: each target keeps its own
    // signature (EnvFieldBakeSigs, keyed by a weak pointer). Test:
    // RealisticSensors.Thermal.EnvField.ChangedTargetRebakes.
    FoldU(Sig, RT ? static_cast<uint32>(RT->SizeX) : 0u); FoldU(Sig, RT ? static_cast<uint32>(RT->SizeY) : 0u);
    FoldF(Sig, TraceZTop); FoldF(Sig, TraceZBottom);
    FoldProfile(Sig, DefaultClimateProfile);   // the BEDROCK — was not folded AT ALL (a weather write on the bedrock didn't invalidate)
    FoldOverrides(Sig, &WorldEnvOverrides);
    for (const TWeakObjectPtr<AWeatherEnvironmentVolume>& WV : RegisteredEnvironmentVolumes)
    {
        const AWeatherEnvironmentVolume* V = WV.Get();
        if (!V) { FoldF(Sig, -1.0f); continue; }
        const FVector L = V->GetActorLocation();
        const FRotator R = V->GetActorRotation();
        FoldF(Sig, (float)L.X); FoldF(Sig, (float)L.Y); FoldF(Sig, (float)L.Z);
        FoldF(Sig, R.Yaw); FoldF(Sig, R.Pitch); FoldF(Sig, R.Roll);
        FoldF(Sig, V->bUnbound ? 1.0f : 0.0f); FoldF(Sig, V->Priority); FoldF(Sig, V->BlendRadius_cm);
        FoldProfile(Sig, V->ClimateProfile);   // Cond 6: the volume's profile (incl. banded) — the named omission
        FoldF(Sig, V->bInherit_AirTemperature ? 1.0f : 0.0f); FoldF(Sig, V->bInherit_Sky ? 1.0f : 0.0f);
        FoldF(Sig, V->bOverride_AirTemperature ? V->AirTemperature_C : -7.0f);
        FoldF(Sig, V->bOverride_PrecipitationRate ? V->PrecipitationRate_mm_per_h : -7.0f);
        FoldF(Sig, V->bOverride_Humidity ? V->Humidity_pct : -7.0f);
        FoldOverrides(Sig, FindVolumeEnvOverrides(V));
    }
    return Sig;
}

void UThermalWorldSubsystem::BakeEnvironmentField(UTextureRenderTarget2D* RT, const FVector2D& MinXY,
                                                  const FVector2D& SizeXY, float SampleZ,
                                                  float TraceZTop, float TraceZBottom) const
{
    // ADR-0017 — bake GetEnvironmentAt + ComputeEnvFieldTexel onto a RTF_RGBA16f render target the
    // landscape material samples by world XY. ONE resolver; no weather on the MPC; per-texel
    // overlap/priority resolved exactly as for actors. Cost: ~35 ms @128² when it runs (measured
    // 2026-11-06; the NOTE at UThermalSensor's call says when that is), not the ~1.4 ms of condition 2.
    if (!RT) { return; }
    const int32 W = RT->SizeX;
    const int32 H = RT->SizeY;
    if (W <= 0 || H <= 0) { return; }

    // --- Skip-if-unchanged: the recording captures continuously, but the field only changes on
    //     TOD / weather / volume-move. Hash those (+ the region, the target and the trace span) and
    //     bail when identical to the last bake → the W·H resolve runs once per CHANGE, not per
    //     capture (a per-capture bake overran the solve's RPC timeout). FNV-1a over the raw float
    //     bits. ---
    // PER TARGET (testbed 2.1i review): each target keeps the signature of its own last bake, so two
    // thermal sensors with their own EnvFieldRT skip alternately as one does alone; with one stored
    // signature they re-baked each other's field on every capture. The key is a weak pointer, so a new
    // target made at a freed one's address (or object index) is a new key, not a skip.
    // The signature is stored only once the upload has landed (below): a call that found no
    // render-target resource uploaded nothing, and storing its signature made every later identical
    // call skip (testbed 2.1i). Tests: RealisticSensors.Thermal.EnvField.NoResourceDoesNotSkip,
    // .AlternatingTargetsSkip.
    const TWeakObjectPtr<const UTextureRenderTarget2D> Target(RT);
    const uint32 Sig = EnvFieldBakeSignature(RT, MinXY, SizeXY, SampleZ, TraceZTop, TraceZBottom);
    if (const uint32* Stored = EnvFieldBakeSigs.Find(Target); Stored && *Stored == Sig)
    {
        return;   // nothing relevant changed → keep this target's prior contents
    }

    // --- Per-texel ground Z (ADR-0017 Z-correctness): trace each texel's actual terrain height so a
    //     peak whose ground is ABOVE a bounded volume queries the env at its TRUE height (ContainsPoint
    //     fails → bakes dry), instead of one representative SampleZ for the whole field (which wrongly
    //     wetted peaks). The terrain is static, so trace ONCE and cache — rebuild only when the field's
    //     region/dims change, NOT per weather change. (Trace storm is one-time, off the per-capture path.)
    {
        auto FoldGZ = [](uint32& Hsh, float V){ uint32 B; FMemory::Memcpy(&B, &V, sizeof(B)); Hsh = (Hsh ^ B) * 16777619u; };
        uint32 GZSig = 2166136261u;
        FoldGZ(GZSig, (float)MinXY.X);  FoldGZ(GZSig, (float)MinXY.Y);
        FoldGZ(GZSig, (float)SizeXY.X); FoldGZ(GZSig, (float)SizeXY.Y);
        FoldGZ(GZSig, (float)W);        FoldGZ(GZSig, (float)H);
        FoldGZ(GZSig, TraceZTop);       FoldGZ(GZSig, TraceZBottom);
        if (GZSig != EnvFieldGroundZCacheSig || EnvFieldGroundZCache.Num() != W * H)
        {
            EnvFieldGroundZCache.SetNumUninitialized(W * H);
            const UWorld* World = GetWorld();
            // bTraceComplex=true: hit the actual terrain surface (heightmap collision is per-triangle).
            FCollisionQueryParams GZQP(FName(TEXT("EnvFieldGroundZ")), /*bTraceComplex=*/true);
            // Ignore the weather volumes themselves — an AVolume can block the trace; we want the ground.
            for (const TWeakObjectPtr<AWeatherEnvironmentVolume>& WV : RegisteredEnvironmentVolumes)
                if (const AWeatherEnvironmentVolume* V = WV.Get()) { GZQP.AddIgnoredActor(V); }
            const float StepXg = SizeXY.X / static_cast<float>(W);
            const float StepYg = SizeXY.Y / static_cast<float>(H);
            int32 Hits = 0;
            float GZLo =  TNumericLimits<float>::Max();
            float GZHi = -TNumericLimits<float>::Max();
            for (int32 j = 0; j < H; ++j)
            {
                const float Yg = MinXY.Y + (static_cast<float>(j) + 0.5f) * StepYg;
                for (int32 i = 0; i < W; ++i)
                {
                    const float Xg = MinXY.X + (static_cast<float>(i) + 0.5f) * StepXg;
                    float GZ = SampleZ;   // fallback when the trace finds no ground under this texel
                    if (World)
                    {
                        FHitResult Hit;
                        if (World->LineTraceSingleByChannel(Hit, FVector(Xg, Yg, TraceZTop),
                                                            FVector(Xg, Yg, TraceZBottom), ECC_Visibility, GZQP))
                        {
                            GZ = static_cast<float>(Hit.ImpactPoint.Z);
                            ++Hits;
                        }
                    }
                    GZLo = FMath::Min(GZLo, GZ);
                    GZHi = FMath::Max(GZHi, GZ);
                    EnvFieldGroundZCache[j * W + i] = GZ;
                }
            }
            EnvFieldGroundZCacheSig = GZSig;
            // Mechanism check: hits ≈ W·H and a WIDE Z range ⇒ the per-texel trace resolved real terrain
            // relief (so peaks above the volume bake dry). Near-zero hits ⇒ no terrain collision → fell
            // back to SampleZ → Z-correctness inert (the failure mode to catch).
            UE_LOG(LogThermalWorld, Log, TEXT("[EnvField] ground-Z cache: %d/%d texels hit terrain; "
                   "Z range [%.0f, %.0f] cm (span %.0f); trace span [%.0f, %.0f]"),
                   Hits, W * H, GZLo, GZHi, GZHi - GZLo, TraceZBottom, TraceZTop);
        }
    }

    // --- CPU bake into a half-float RGBA buffer (the resolver is CPU-side) ---
    TArray<FFloat16Color> Pixels;
    Pixels.SetNumUninitialized(W * H);
    // Texel centres span [MinXY, MinXY+SizeXY]; texel i maps to Min + (i+0.5)/N · Size so the
    // material's UV = (worldXY - MinXY) / SizeXY samples the matching texel (half-texel centred).
    const float StepX = SizeXY.X / static_cast<float>(W);
    const float StepY = SizeXY.Y / static_cast<float>(H);
    // ComputeEnvFieldTexel's 12-iter relaxation is the bake's only heavy per-texel work, BUT its
    // result depends ONLY on the env scalars (precip / intensity / air / RH), not texel position —
    // so across the field there are just a few distinct envs (bedrock + each volume's profile).
    // Memoize by a quantized env key → the relaxation runs ~once per distinct env, not W·H times.
    // (Without this the per-capture bake overran the solve's RPC timeout.)
    TMap<uint32, FEnvFieldTexel> EnvCache;
    EnvCache.Reserve(8);
    // Memo key: the static UThermalWorldSubsystem::BakeMemoKey (ADR-0018 slice 4, Cond 5 — REBUILT).
    // Hashes EVERY field ComputeEnvFieldTexel consumes, coarse-bucketed via FNV-1a. Phase is keyed
    // EXACTLY (the resolved emergent enum, slice 3 — so the snow-line is full-precision regardless of
    // the air-temp bucket); the continuous drivers stay coarse ON PURPOSE so the distinct-key count is
    // BOUNDED and the 12-iter relaxation runs ~once per bucket (the RPC-timeout guard — full
    // precision under a gradient climate would make every texel unique → cache never hits → timeout).
    // Now keys on solar / convection / wind, which the old 4-field bit-pack wrongly ignored.
    for (int32 j = 0; j < H; ++j)
    {
        const float Y = MinXY.Y + (static_cast<float>(j) + 0.5f) * StepY;
        for (int32 i = 0; i < W; ++i)
        {
            const float X = MinXY.X + (static_cast<float>(i) + 0.5f) * StepX;
            // Query at the texel's TRUE ground height (cached trace) so peaks above a bounded volume
            // resolve as outside it → dry (ADR-0017 Z-correctness), not at one representative SampleZ.
            const FThermalEnvironment Env = GetEnvironmentAt(FVector(X, Y, EnvFieldGroundZCache[j * W + i]));
            const uint32 K = BakeMemoKey(Env);
            FEnvFieldTexel T;
            if (const FEnvFieldTexel* Hit = EnvCache.Find(K)) { T = *Hit; }
            else { T = ComputeEnvFieldTexel(Env); EnvCache.Add(K, T); }
            FFloat16Color& Px = Pixels[j * W + i];
            Px.R = T.WetTargetC;                  // absolute wet-target °C (material lerps BaseTC→R by B)
            Px.G = T.SnowClampC;                  // snow clamp T (valid only when A>0.5)
            Px.B = T.Wetness;                     // 0..1 wet coverage (lerp weight)
            Px.A = T.bHasClamp ? 1.0f : 0.0f;     // snow-clamp validity flag
        }
    }

    // --- Upload to the RT on the render thread (RHICmdList.UpdateTexture2D), then flush so the
    //     new contents are live before the thermal capture samples them this same frame. ---
    FTextureRenderTargetResource* Resource = RT->GameThread_GetRenderTargetResource();
    if (!Resource) { return; }   // nothing uploaded: the signature is not stored
    const uint32 SrcPitch = static_cast<uint32>(W) * sizeof(FFloat16Color);
    // Heap copy owned by the render command (freed inside it) — Pixels is a stack local.
    FFloat16Color* Src = new FFloat16Color[W * H];
    FMemory::Memcpy(Src, Pixels.GetData(), static_cast<SIZE_T>(W) * H * sizeof(FFloat16Color));
    // Whether the render command found a texture to update; read after the flush below.
    const TSharedRef<bool, ESPMode::ThreadSafe> bUploaded = MakeShared<bool, ESPMode::ThreadSafe>(false);
    ENQUEUE_RENDER_COMMAND(BakeEnvFieldUpload)(
        [Resource, Src, W, H, SrcPitch, bUploaded](FRHICommandListImmediate& RHICmdList)
        {
            FRHITexture* Tex = Resource->GetRenderTargetTexture();
            if (Tex)
            {
                *bUploaded = true;
                const FUpdateTextureRegion2D Region(0, 0, 0, 0, W, H);
                // Use the command list this render command was HANDED rather than the
                // free function, which fishes the immediate list out of the executor.
                // Deprecated in 5.8 for exactly that reason, and it is the same defect
                // class as the readback assert: reaching for the immediate command list
                // instead of using the one in scope. FRHITexture2D is itself deprecated,
                // so the texture goes in directly - no GetTexture2D().
                RHICmdList.UpdateTexture2D(Tex, 0, Region, SrcPitch,
                                           reinterpret_cast<const uint8*>(Src));
            }
            delete[] Src;
        });
    // Flush so the new RT contents are live before the capture samples them. The skip-if-unchanged
    // guard above means this bakes+flushes only on a TOD/weather/volume CHANGE, per target — but the
    // time of day changes on every step while the clock runs, and then it is every capture (~35 ms,
    // the NOTE at UThermalSensor::ComputeLandscapePassValues). NOTE: two more exceptions, both
    // left as they are. A target with NO render-target resource
    // stores nothing, so it redoes the bake's work (the W·H resolve, without upload or flush) on
    // every call — under -nullrhi, every call. And a target whose resource is re-created at the same
    // size (UpdateResource) keeps its signature, so its fresh, empty texture is skipped until an
    // input changes.
    FlushRenderingCommands();
    if (*bUploaded)
    {
        for (auto It = EnvFieldBakeSigs.CreateIterator(); It; ++It)
        {
            if (!It.Key().IsValid()) { It.RemoveCurrent(); }   // a target that is gone
        }
        EnvFieldBakeSigs.Add(Target, Sig);
    }
}

FVector UThermalWorldSubsystem::ProbeEnvironmentGrid(int32 N, float ExtentCm) const
{
    // ADR-0017 condition-2 probe — measure the per-texel env-field bake cost. Centre the grid on
    // the average of registered volume locations (worst case: the grid overlaps the volumes so
    // ContainsPoint / CalcBounds do real work each texel), else origin.
    FVector Center = FVector::ZeroVector;
    int32 nVol = 0;
    for (const TWeakObjectPtr<AWeatherEnvironmentVolume>& W : RegisteredEnvironmentVolumes)
    {
        if (const AWeatherEnvironmentVolume* V = W.Get()) { Center += V->GetActorLocation(); ++nVol; }
    }
    if (nVol > 0) { Center /= static_cast<float>(nVol); }

    const float Half = 0.5f * ExtentCm;
    const float Step = (N > 1) ? (ExtentCm / static_cast<float>(N - 1)) : 0.0f;
    double Acc = 0.0;   // anti dead-code-elimination
    for (int32 iy = 0; iy < N; ++iy)
    {
        const float Y = Center.Y - Half + Step * iy;
        for (int32 ix = 0; ix < N; ++ix)
        {
            const float X = Center.X - Half + Step * ix;
            const FThermalEnvironment Env = GetEnvironmentAt(FVector(X, Y, Center.Z));
            Acc += Env.AirTemperature_C;
        }
    }
    UE_LOG(LogThermalWorld, Verbose, TEXT("ProbeEnvironmentGrid: %d volume(s), acc=%.1f"), nVol, Acc);
    return Center;
}

void UThermalWorldSubsystem::DumpSurfaceConditionsDiagnostics() const
{
    UE_LOG(LogThermalWorld, Log, TEXT("[DumpSC] TimeOfDay=%.2f h | %d registered component(s):"),
        TimeOfDay_Hours, RegisteredComponents.Num());
    for (const TWeakObjectPtr<UThermalObjectComponent>& WeakComp : RegisteredComponents)
    {
        const UThermalObjectComponent* Comp = WeakComp.Get();
        if (!Comp) { continue; }
        const FVector Loc = Comp->GetComponentLocation();
        const FThermalEnvironment Env = GetEnvironmentAt(Loc);
        // Recompute h_c_eff for the producer (matches solver's value — slice 4 AL §A7).
        const float h_c_eff = ComputeEffectiveConvectionCoeff(Env, Comp->GetOwner(), ResolveForcedConvectionMultiplier(Comp));
        const TArray<FSurfaceCondition> Conds = EvaluateSurfaceConditions(Comp, Env, h_c_eff);
        const FSurfaceShaderScalars Shader = ResolveSurfaceShaderScalars(Conds, Comp->Emissivity);

        FString CondStr;
        for (const FSurfaceCondition& C : Conds)
        {
            const FString T_clamp_Str = (C.BulkTempClamp_C >= TNumericLimits<float>::Max() - 1.0f)
                ? FString(TEXT("MAX")) : FString::Printf(TEXT("%.1f"), C.BulkTempClamp_C);
            CondStr += FString::Printf(TEXT("%s%s[cov=%.2f eps=%.2f alpha=%.2f T_clamp=%s Q=%.2f]"),
                CondStr.IsEmpty() ? TEXT("") : TEXT(", "),
                *C.Kind.ToString(), C.Coverage, C.EmissivityTarget, C.AbsorptivityTarget,
                *T_clamp_Str, C.EnergyBalanceFlux_W_per_m2);
        }
        if (CondStr.IsEmpty()) { CondStr = TEXT("(none)"); }

        UE_LOG(LogThermalWorld, Log,
            TEXT("[DumpSC]   - '%s' @ (%.0f,%.0f,%.0f) T_bulk=%.2fC Wetness=%.3f Eps_eff=%.3f sheltered=%s authored=%d | %s"),
            Comp->GetOwner() ? *RS::Thermal::MakeActorKeyName(Comp->GetOwner()).ToString() : TEXT("?"),
            Loc.X, Loc.Y, Loc.Z,
            Comp->CurrentT_bulk_C,
            Shader.Wetness_eff,
            Shader.Eps_eff,
            Comp->bWeatherSheltered ? TEXT("true") : TEXT("false"),
            Comp->AuthoredSurfaceConditions.Num(),
            *CondStr);
    }
}

float UThermalWorldSubsystem::ComputeEquilibriumTemp_C(const UThermalObjectComponent* A,
                                                       const FThermalEnvironment& Env,
                                                       float* OutTauScale /*=nullptr*/,
                                                       FThermalEqInputs* OutInputs /*=nullptr*/,
                                                       float* OutSolarPerAlphaC /*=nullptr*/)
{
    if (!A)
    {
        if (OutTauScale) { *OutTauScale = 1.0f; }
        return Env.AirTemperature_C;
    }

    // Resolve, then evaluate — the two halves of contract §4, and the ONLY caller
    // shape either half has. `get_thermal_inputs` reads the same resolver, so the RPC
    // cannot report a resolution the solve did not make.
    const FThermalEqInputs In = ResolveComponentInputs(A, Env, nullptr, OutSolarPerAlphaC);
    if (OutInputs) { *OutInputs = In; }
    return ComputeEquilibrium_C(In, OutTauScale);
}

FThermalEqInputs UThermalWorldSubsystem::ResolveComponentInputs(
    const UThermalObjectComponent* A,
    const FThermalEnvironment& Env,
    FThermalInputsProvenance* OutProvenance /*=nullptr*/,
    float* OutSolarPerAlphaC /*=nullptr*/)
{
    if (OutSolarPerAlphaC) { *OutSolarPerAlphaC = 0.0f; }   // no sun: nothing to take up

    // Something thermal is asking for the sun RIGHT NOW — the only moment at which a
    // missing directional source is knowably wrong (at world start it is just early).
    WarnOnceIfSolarResolvedWithoutSun();

    // RESOLVER ONLY (surface-state contract §4): gather the inputs this component and
    // environment imply, for the single pure equilibrium in
    // Thermal/ThermalEquilibrium.h. No physics below — anything that looks like an
    // equation here is a term being *resolved* (folded to its scalar), not evaluated.
    // A term this key cannot have is set to its neutral value EXPLICITLY, here.
    FThermalEqInputs In;
    if (!A) { return In; }   // callers guard; defensive floor only
    In.TSelfC            = A->CurrentT_bulk_C;
    In.AirC              = Env.AirTemperature_C;
    In.SkyC              = Env.SkyTemperature_C;
    In.FSky              = ComputeSkyViewFactor(A, Env);
    In.Eps               = A->Emissivity;                 // the pure fn clamps
    In.HcNaturalWPerM2K  = FMath::Max(Env.ConvectionCoefficient_W_per_m2K, 0.0f);
    In.VRelMps           = ComputeRelativeAirSpeed_m_per_s(Env, A->GetOwner());
    In.ForcedConvectionMultiplier = ResolveForcedConvectionMultiplier(A);   // the component's shape, on the forced term
    In.QGenW             = A->HeatGenerationRate_W;
    In.ASurfM2           = A->GetSurfaceArea_m2();        // the pure fn floors it
    // ADR-0029 decision 1, and its stated limit: a COMPONENT has no `FMaterialThermal` to
    // read this from. Its bulk properties are scattered UPROPERTYs (`Emissivity`,
    // `SolarAbsorptivity`, `ThermalInertia`, `SkyViewFactorOverride`) and the one
    // `FMaterialThermal` it carries — `FThermalSlotOverride::InlineThermal` — is a per-SLOT
    // bundle that mints an INLINE LEVEL, not this component's own balance. So the scale is
    // LEVEL-ONLY: explicitly 1 here, the flat-slab law, which is what a component has always
    // had. NOTE: a `UThermalBodyComponent`-shaped refactor that gives the component its own
    // material bundle is where this stops being a neutral and starts being a read — it is
    // one line then, exactly as the level's is. Nothing staged needs it: foliage is
    // instanced geometry and resolves to a TYPE key, never a component.
    In.AirCouplingScale  = 1.0f;                          // explicit neutral (no material source)
    // The authored bias is a LEVEL's (`FMaterialThermal::BulkTempOffset_C`); a component has no
    // material bundle to carry one, so it resolves to 0 — explicitly, per contract §4.
    In.BulkTempOffsetC   = 0.0f;                          // explicit neutral (no material source)

    // Solar bulk-load: how much warmer than the environment the directional sun
    // makes this object. The sun's ~5500 °C "temperature" isn't used as a T_src
    // (it would dominate everything); SolarBulkGain_C · α_solar · sun_visibility ·
    // m · sin(elev)^(k-1) folds insolation × exposed-fraction × 1/h_total × the
    // body's own mean incidence × the sun-height curve into the load (SolarBulkGain_C
    // from the environment / climate profile; both sun factors are 0 at night).
    // Additive on the environment side.
    //
    // Until ADR-0027 the two right-hand factors were one, `sin(elev)^k` — the mean
    // incidence of a face-up SHEET, handed to every shape alike, so a ball and a sheet
    // of the same material in the same sun read the same level. They are now split into
    // the geometric `m` and the atmospheric-path remainder; on a face-up plane the
    // product is bit-identical to what it was.
    In.DeltaSolarC = 0.0f;   // explicit neutral (no directional sun registered)
    // Held OUTSIDE the branch so the provenance can report the factors: with no sun they
    // all stay 0, and gain·α·vis·m·atm still reproduces DeltaSolarC exactly.
    float SunVis      = 0.0f;
    float ElevFac     = 0.0f;
    float ShapeM      = 0.0f;
    bool  bShapeMeas  = false;
    if (const UThermalObjectComponent* Sun = FindDirectionalSource())
    {
        ElevFac  = GetSolarElevationFactor();
        // BELOW THE HORIZON: no trace. The whole solar term is multiplied by the atmospheric
        // factor, which is 0 here, so the trace could only ever produce 0 * something — and it
        // is not free: one ray per component per solve (the positional-pair form fires up to
        // 32), which the night half of a diurnal sweep was paying for nothing. SunVis stays at
        // its 0 initialiser, which is also the honest report: a source under the horizon is not
        // visible. The identity `DeltaSolar = gain*alpha*vis*m*atm` still holds — both sides 0.
        if (ElevFac > 0.0f)
        {
            SunVis = ComputeDirectionalVisibility(A, Sun);
        }
        // ONE SOURCE for the occlusion (ADR-0027 decision 6b). The RENDER half needs the same
        // SunVis this solve is about to fold into DeltaSolar_C, so it is published on the
        // component rather than re-traced by the sensor at capture time. `A` is const here
        // because resolving is a read of the world; this one field is the solve's own output
        // about this component, which is why it is mutable-by-const-ref rather than a signature
        // change through every caller.
        const_cast<UThermalObjectComponent*>(A)->LastSolvedSunVisibility = SunVis;
        // ADR-0027 decision 2, component: `m` is THIS actor's own measured mean incidence —
        // the very number its per-actor MID pushes as `PatternMean`, so the
        // pattern is zero-mean about the level this resolve produces. A sphere reads 0.25 and
        // a face-up plane sin(elev), which is why the S09 boulder's noon solar share falls by
        // ~22 °C while the pond's does not move at all.
        //
        // An UNMEASURABLE mesh (skeletal, or no baked sun table — ADR-0038) takes the same
        // isotropic 0.25 the PATTERN takes, and says so through bShapeMeasured — S09's cars are
        // SkeletalMeshActors and land here, so their −22 °C is a fallback, not a measurement.
        // Ref: ADR-0027.
        const FVector SunDirToward = Sun->GetEffectiveDirectionOrPosition().GetSafeNormal();
        ShapeM = ComputeActorSunPatternMean(A->GetOwner(), SunDirToward, &bShapeMeas);
        In.DeltaSolarC = Env.SolarBulkGain_C * FMath::Clamp(A->SolarAbsorptivity, 0.0f, 1.0f)
                       * SunVis * ShapeM * GetSolarAtmosphericFactor();
        if (OutSolarPerAlphaC)
        {
            *OutSolarPerAlphaC = Env.SolarBulkGain_C * SunVis * ShapeM * GetSolarAtmosphericFactor();
        }
    }

    // Surface conditions producer (slice 3+ output). One producer call feeds both
    // slice 4's evap flux AND slice 6's snow clamp. Source bypass: bSkipDynamics
    // actors ignore weather effects in v1 (PLAN.md §M3.10.12 documented limit) — for
    // these we skip both the flux integration and the clamp, leaving the neutral 0 /
    // no-clamp defaults in place.
    // h_c_eff is what EvaluateSurfaceConditions wants (evaporation is driven by the
    // wind-augmented coefficient, not the still-air baseline). Computed unconditionally
    // — pure arithmetic — so the provenance reports it even for a skip-dynamics key.
    const float h_c_eff = In.HcNaturalWPerM2K
        + GForcedConvectionK_W_per_m2K_per_m_per_s_to_0p8 * In.ForcedConvectionMultiplier * FMath::Pow(In.VRelMps, 0.8f);
    TArray<FSurfaceCondition> SurfConds;
    if (!A->bSkipDynamics)
    {
        SurfConds = EvaluateSurfaceConditions(A, Env, h_c_eff);
    }
    for (const FSurfaceCondition& C : SurfConds)
    {
        In.SurfFluxWPerM2 += C.EnergyBalanceFlux_W_per_m2 * C.Coverage;
    }
    In.TClampC = ResolveClampFromConds(SurfConds);

    // Per-source radiative coupling, folded to two scalars. Each source's per-area
    // weight is w_i_pa = (h_r · Coupling_i · Vis_i) / A_surf_self; h_r and 1/A_surf are
    // common to every term, so Σ(Coupling·Vis) and Σ(Coupling·Vis·T_i) carry all the
    // per-source information the blend needs — the pure fn re-applies h_r/A. The skip
    // condition is the same one: w_i = h_r·Coupling·Vis with h_r > 0, so w_i <= 0 iff
    // Coupling·Vis <= 0.
    for (const TWeakObjectPtr<UThermalObjectComponent>& Weak : RegisteredComponents)
    {
        const UThermalObjectComponent* B = Weak.Get();
        if (!B || B == A) { continue; }
        if (B->IsDirectional()) { continue; }  // the sun is handled via DeltaSolarC above

        float Pair_d_m;
        const float Coupling = ComputeRadiativeCoupling(A, B, Pair_d_m);
        const float Vis      = ComputeOcclusionFactor(A, B, /*bLog=*/false);
        const float CV       = Coupling * Vis;
        if (CV <= 0.0f) { continue; }

        In.SourceCouplingSumM2   += CV;
        In.SourceCouplingTSumM2C += CV * B->CurrentT_bulk_C;
    }

    if (OutProvenance)
    {
        // Report-only, and every field is a value the block above actually consumed —
        // never a re-derivation (that is the whole point of one resolver).
        FThermalInputsProvenance& P = *OutProvenance;
        P.AirC                   = Env.AirTemperature_C;
        P.SkyC                   = Env.SkyTemperature_C;
        P.SkyModel               = Env.ClearSkyModel;          // ADR-0030 — how SkyC was arrived at
        P.SkyEmissivity          = Env.SkyEmissivity;
        P.VapourPressure_hPa     = Env.VapourPressure_hPa;
        P.SkyInbandC             = Env.SkyTemperatureInband_C; // ADR-0031 — the RENDER's sky
        P.SkyInbandEmissivity    = Env.SkyInbandEmissivity;
        P.CloudFractionEffective = Env.CloudFractionEffective; // decision 2b — precip implies overcast
        P.SkyPrecipitationIntensity_mm_per_h = Env.SkyPrecipitationIntensity_mm_per_h;
        P.Humidity_pct           = Env.Humidity_pct;
        P.PrecipitationType      = Env.PrecipitationType;
        P.PrecipitationIntensity = Env.PrecipitationIntensity;
        P.Wind_mps               = Env.WindVelocity.Size();
        P.Hc_W_per_m2K           = h_c_eff;
        P.SolarBulkGain_C        = Env.SolarBulkGain_C;
        P.SolarSurfaceGain_C     = Env.SolarSurfaceGain_C;
        P.SkyOpenness            = Env.SkyOpenness;
        P.CloudCover             = Env.CloudCover;
        P.SolarAbsorptivity      = FMath::Clamp(A->SolarAbsorptivity, 0.0f, 1.0f);  // as consumed
        P.Emissivity             = A->Emissivity;
        P.SkyViewFactor          = In.FSky;
        P.Inertia                = A->ThermalInertia;
        P.Tau_s                  = A->GetThermalTimeConstant_s();
        P.SunVisibility          = SunVis;
        P.ElevationFactor        = ElevFac;
        P.SolarShapeFactor       = ShapeM;         // ADR-0027 — as consumed
        P.AtmosphericFactor      = GetSolarAtmosphericFactor();
        P.bShapeMeasured         = bShapeMeas;
        P.bSkipDynamics          = A->bSkipDynamics;
        P.SurfaceConditions.Reserve(SurfConds.Num());
        for (const FSurfaceCondition& C : SurfConds)
        {
            // Authored-ness is the tag list, not the condition — EvaluateSurfaceConditions
            // REPLACES an environmental entry of the same Kind with the authored one, so a
            // kind present in AuthoredSurfaceConditions is the authored resolution.
            bool bAuthored = false;
            for (const FAuthoredSurfaceCondition& Auth : A->AuthoredSurfaceConditions)
            {
                if (Auth.Kind == C.Kind) { bAuthored = true; break; }
            }
            P.SurfaceConditions.Add(FThermalResolvedCondition{ C, bAuthored });
        }
    }

    return In;
}

int32 UThermalWorldSubsystem::CollectTopHeatSources(
    AActor* ReceiverActor,
    const FVector& ReceiverLocation,
    int32 MaxSlots,
    TArray<FLinearColor>& OutPosTempK,
    TArray<FLinearColor>& OutVisRows)
{
    OutPosTempK.Reset();
    OutVisRows.Reset();
    if (MaxSlots <= 0) { return 0; }

    // Candidate positional heat sources: every registered component that isn't
    // directional (the sun goes via MPC, not the slot array) and isn't the
    // receiver's own component (an object doesn't shine onto itself).
    struct FCandidate
    {
        FVector Loc;
        float   T_K;
        float   Vis;
        float   Score;
    };
    TArray<FCandidate> Cands;
    Cands.Reserve(RegisteredComponents.Num());

    for (const TWeakObjectPtr<UThermalObjectComponent>& Weak : RegisteredComponents)
    {
        UThermalObjectComponent* Src = Weak.Get();
        if (!Src || Src->IsDirectional()) { continue; }
        if (Src->GetOwner() == ReceiverActor) { continue; }

        const FVector Loc  = Src->GetComponentLocation();
        const float   T_K  = FMath::Max(Src->CurrentT_bulk_C + 273.15f, 0.0f);
        const float   d_cm = FVector::Dist(Loc, ReceiverLocation);
        const float   d_m  = FMath::Max(d_cm * 0.01f, MinPairDistance_m);
        const float   Vis  = ComputeOcclusionFactor(Src, ReceiverLocation, ReceiverActor, /*bLog=*/false);

        // Rank by a radiated-flux proxy T^4 · visibility / d^2 — hot, near,
        // unoccluded sources win the limited slot budget. (A cold sink ranks
        // low because its absolute T^4 is small; its negative *contribution*
        // is applied per-pixel in the shader as (T_src^4 - T_pixel^4).)
        const float T_K2  = T_K * T_K;
        const float Score = (T_K2 * T_K2) * Vis / (d_m * d_m);
        Cands.Add({ Loc, T_K, Vis, Score });
    }

    Cands.Sort([](const FCandidate& X, const FCandidate& Y) { return X.Score > Y.Score; });

    const int32 N = FMath::Min(MaxSlots, Cands.Num());

    OutPosTempK.Reserve(MaxSlots);
    for (int32 i = 0; i < MaxSlots; ++i)
    {
        if (i < N)
        {
            const FCandidate& C = Cands[i];
            // xyz = world position in cm (matches the material's WorldPosition
            // node), w = source temperature in Kelvin. w == 0 marks an empty
            // slot the shader's accumulator loop skips.
            OutPosTempK.Add(FLinearColor(
                static_cast<float>(C.Loc.X),
                static_cast<float>(C.Loc.Y),
                static_cast<float>(C.Loc.Z),
                C.T_K));
        }
        else
        {
            OutPosTempK.Add(FLinearColor(0.f, 0.f, 0.f, 0.f));
        }
    }

    // Row 1: one full texel per source — visibility in .x, rgb reserved for
    // future per-source attributes (area, emissivity-override, MC sample hint).
    OutVisRows.Reserve(MaxSlots);
    for (int32 i = 0; i < MaxSlots; ++i)
    {
        OutVisRows.Add(i < N ? FLinearColor(Cands[i].Vis, 0.f, 0.f, 0.f)
                             : FLinearColor(0.f, 0.f, 0.f, 0.f));
    }

    return N;
}

// ============================================================================
// Thermal LEVEL registry (surface-state contract §§2/5/6)
// ============================================================================

FThermalLevel& UThermalWorldSubsystem::GetOrCreateLevel(const FThermalLevelKey& Key)
{
    return Levels.FindOrAdd(Key);
}

const FThermalLevel* UThermalWorldSubsystem::GetLevel(const FThermalLevelKey& Key) const
{
    return Levels.Find(Key);
}

// NOTE: a key created BY a pin carries a default FMaterialThermal and no env probe
// (world-origin env). That is safe because every key creator (UThermalSensor's MID
// pools) overwrites Mat / EnvProbeLocation / bHasProbe UNCONDITIONALLY on the level it
// finds — a pin-created key keeps its pin and gains its material the moment the sensor
// registers the same key (contract section 5).
bool UThermalWorldSubsystem::PinLevel(const FThermalLevelKey& Key, float T_C)
{
    // A pin is declared state, stored as given and read by every reader: a non-finite one would be a
    // NaN on the wire and in the render. Refused, with nothing created or changed (review fix,
    // 2026-11-01). The pin_thermal_level RPC never gets here with one: its params check refuses it.
    if (!FMath::IsFinite(T_C))
    {
        UE_LOG(LogThermalWorld, Error,
            TEXT("PinLevel: refused a non-finite pin (%g C) for level (scope=%d, name=%s, class=%u); ")
            TEXT("nothing was pinned or changed."),
            T_C, (int32)Key.Scope, *Key.Name.ToString(), Key.ClassId);
        return false;
    }
    FThermalLevel& Level = GetOrCreateLevel(Key);
    Level.bPinned   = true;
    Level.PinnedT_C = T_C;
    // A pinned level READS its pin — don't make the caller wait for an advance.
    Level.T_C       = T_C;
    Level.AbsorptionSlope_C = 0.0f;   // held whatever it absorbs: the twin is held at the same value
    if (Level.WetTwin.IsSet())        // and so is the wet surface; its film stays
    {
        Level.WetTwin->T_C = T_C;
        Level.WetTwin->AbsorptionSlope_C = 0.0f;
        Level.WetTwin->Sun = RS::Thermal::Wet::FSunFactors();   // it keeps the level's own pattern
    }
    // Stamp the clock: a pin is a real, dated state. Without this, pinning and then
    // RELEASING before the first advance leaves LastThermalSeconds < 0, and the next
    // advance takes the cold-start branch — teleporting the level to T_eq instead of
    // relaxing from the pinned value (contract §5's mid-capture transient).
    Level.LastThermalSeconds = ThermalSeconds;
    return true;
}

bool UThermalWorldSubsystem::ReleaseLevel(const FThermalLevelKey& Key)
{
    FThermalLevel* Level = Levels.Find(Key);
    if (!Level) { return false; }
    Level->bPinned = false;
    // LastThermalSeconds is deliberately NOT reset: the level relaxes from its
    // pinned value toward T_eq over the elapsed dt (contract §5's mid-capture
    // transient), rather than teleporting to equilibrium on the next advance.
    return true;
}

void UThermalWorldSubsystem::RegisterLevel(const FThermalLevelKey& Key,
                                           const FMaterialThermal& Mat,
                                           const FVector& ProbeLocation)
{
    const bool bExisted = (Levels.Find(Key) != nullptr);
    FThermalLevel& Level = GetOrCreateLevel(Key);

    // ADR-0028: the DEEP temperature is a function of the level-consumed material (α, ε,
    // F_sky, and P itself), so a material change invalidates it exactly as it invalidates
    // the surface — and unlike the surface, it is cleared even for a PINNED level. A pin is
    // declared state about `T_C`; it says nothing about the ground beneath it, and a level
    // CREATED by a pin carries a default `FMaterialThermal` whose 24-hour mean is not this
    // material's. Report-only while the pin holds; load-bearing the moment it is released.
    if (bExisted && !Level.Mat.LevelEquals(Mat))
    {
        Level.bDeepSeeded = false;         // re-seeded on the next advance, before any read
        // A new material is a new episode of the non-finite hold: a latch left by the old material, or
        // by an old episode under a pin, would otherwise make a reader take the cold start this
        // material is owed for a hold (UThermalSensor::EnsureMemberMID's move branch skipped it, and
        // at rate 0 nothing else seeds) and would swallow the new episode's Error (review fix, 2026-11-01).
        Level.bHoldingNonFinite     = false;
        Level.bDeepHoldingNonFinite = false;
        Level.WetTwin.Reset();             // a film on the old material (RS ADR-0066)
    }

    // A level whose PHYSICS changed cannot keep a temperature computed under the old
    // physics. Released only: a pin is declared state and outranks the edit.
    if (bExisted && !Level.bPinned && !Level.Mat.LevelEquals(Mat))
    {
        Level.LastThermalSeconds = -1.0;   // the cold-start sentinel AdvanceLevels reads
        UE_LOG(LogThermalWorld, Verbose,
            TEXT("RegisterLevel: level (scope=%d, name=%s, class=%u) re-seeds — its ")
            TEXT("level-consumed material changed"),
            (int32)Key.Scope, *Key.Name.ToString(), Key.ClassId);
    }

    // UNCONDITIONAL: a level a pin created carries a default FMaterialThermal and no
    // probe, and would otherwise simulate plausible-but-wrong physics the moment it is
    // released. T_C / bPinned / PinnedT_C belong to the world and are never touched.
    Level.Mat              = Mat;
    Level.EnvProbeLocation = ProbeLocation;
    Level.bHasProbe        = true;

    // ADR-0027: drop any cached shape for a key that was RE-registered. Ordinary invalidation only
    // clears `bValid` and deliberately keeps `ResolvedActor` (it is an O(actors) lookup), but a
    // re-registration can mean the key now names a DIFFERENT actor — an `RS_Name:` tag moved
    // between two live actors keeps the same key while the actor behind it changes, and a kept
    // pointer would answer for the old one. Removing the whole entry is the only invalidation that
    // covers the resolved actor too.
    //
    // KEPT for a member whose actor could not be measured and still carries the key's name: its share is the
    // isotropic 0.25 in every pose, and a moving member is registered again every metre or so. Dropped, each move
    // cost a walk over every actor of the world: 7.2 ms a capture for 100 moving bodies among 1,800 actors
    // (measured 2026-12-24). One that BECOMES measurable clears its entry through NoteActorMeasurability.
    if (bExisted)
    {
        const FLevelShapeCache* Kept = Key.Actor.IsNone() ? nullptr : LevelShapeCache.Find(Key);
        const AActor* KeptActor = Kept && !Kept->bMeasured ? Kept->ResolvedActor.Get() : nullptr;
        if (!KeptActor || RS::Thermal::MakeActorKeyNameSilent(KeptActor) != Key.Actor)
        {
            LevelShapeCache.Remove(Key);
        }
    }
}

bool UThermalWorldSubsystem::RemoveLevel(const FThermalLevelKey& Key)
{
    // The shape entry goes with the level. Without this the cache grows by one entry per removed
    // ActorOverride key for the world's lifetime — small, but unbounded in a world that spawns and
    // destroys tagged actors, and the entry would also answer for a key that no longer exists if
    // one were ever re-registered under the same name.
    LevelShapeCache.Remove(Key);
    return Levels.Remove(Key) > 0;
}

// THE seed. Both seed sites reach the equilibrium through here: `AdvanceLevels`'
// cold-start branch calls it directly, and `ColdStartLevels` reaches it by arming that branch.
// See the header for the contraction argument and the incident.
int32 UThermalWorldSubsystem::SeedLevelAtEquilibrium(const FThermalLevelKey& Key, FThermalLevel& L,
                                                     const TFunction<float(float)>& SunElevationDegAtHour,
                                                     bool* bOutSurfaceHeld /*=nullptr*/,
                                                     bool* bOutGroundHeld /*=nullptr*/)
{
    if (bOutSurfaceHeld) { *bOutSurfaceHeld = false; }
    // 1e-3 °C is a decade under the tightest band any stage asserts, and two decades under the
    // path spread this replaced. 8 passes is ~4x the budget a 3%-per-pass contraction needs to
    // cross a 25 °C seed error — a cap, not a target.
    constexpr float SeedToleranceC = 1.0e-3f;
    constexpr int32 MaxSeedPasses  = 8;

    // ADR-0028 decision 4: the GROUND is seeded first, path-free, and the surface fixed
    // point below is then the fixed point WITH the ground term at that deep temperature.
    // Order matters and is not arbitrary — seeding the surface first and the ground after
    // would give a surface that was solved against a deep temperature nothing holds.
    // Unconditional (not `if (!bDeepSeeded)`): a cold start is a re-seed, and a T_d carried
    // over from an earlier hour is exactly the path dependence this whole helper removes.
    const bool bGroundSeeded = SeedDeepTemperature(Key, L, SunElevationDegAtHour);
    if (bOutGroundHeld) { *bOutGroundHeld = !bGroundSeeded; }

    // A held ground re-seed holds the SURFACE seed too when the surface reads its ground: the fixed
    // point would be taken against a T_d that is not today's seed (the one kept from before, or the
    // 0 °C default). Nothing is written; the deep seed's own Error names the input, and the caller
    // keeps the cold-start sentinel, so both are retried. A level with no ground term seeds as it
    // would have: its blend never reads T_d.
    if (!bGroundSeeded && LevelReadsGround(L.Mat))
    {
        if (bOutSurfaceHeld) { *bOutSurfaceHeld = true; }
        return 0;
    }

    int32 Passes   = 0;
    float Residual = TNumericLimits<float>::Max();

    // The non-finite hold: a pass whose answer is not finite ends the seed, and the level keeps
    // what it held BEFORE the seed — not a half-iterated value — with one Error naming the input.
    const float PreSeedT_C        = L.T_C;
    const float PreSeedDilution   = L.LastSolvedSolarDilution;
    const float PreSeedTau_s      = L.LastSolvedTau_s;
    bool bHeld = false;

    while (Passes < MaxSeedPasses)
    {
        // The SAME resolver and the SAME pure equilibrium an ordinary advance uses — a seed
        // that computed its own inputs would be a second physics (contract §4).
        const FThermalEqInputs In = ResolveLevelInputs(Key, L);
        float TauScale = 1.0f;
        FThermalEqDetail Detail;
        // The authored bias is IN `In` (ADR-0033 offset fix) — never added here again.
        const float TEq_C = ComputeEquilibrium_C(In, &TauScale, &Detail);
        const float Tau_s = FMath::Max(
            RS::Thermal::LevelTau_s(L.Mat.GroundThermalInertia_tiu, L.Mat.GetTauSeconds(),
                                    TauScale, Detail.WeightTotalWPerM2K), 0.1f);
        ++Passes;

        if (!FMath::IsFinite(TEq_C) || !FMath::IsFinite(Detail.SolarDilution) || !FMath::IsFinite(Tau_s))
        {
            L.T_C                     = PreSeedT_C;
            L.LastSolvedSolarDilution = PreSeedDilution;
            L.LastSolvedTau_s         = PreSeedTau_s;
            LogLevelHeldOnce(L.bHoldingNonFinite, TEXT("SeedLevelAtEquilibrium"), Key, TEXT("T_C"),
                RS::Thermal::FirstNonFiniteInput(In),
                FString::Printf(TEXT("T_C %.4f C, the value before the seed"), PreSeedT_C));
            bHeld = true;
            break;
        }

        // ADR-0028 decisions 2/6 — the seed PUBLISHES the same two numbers an advance does.
        // Not optional bookkeeping: every stage freezes the clock and captures straight off a
        // cold start, so the seed branch is the ONLY writer these ever have there. Left to
        // the advance, the landscape's pattern would render against the 1.0 initialiser and
        // the dilution would be a field nothing ever set.
        L.LastSolvedSolarDilution = Detail.SolarDilution;
        L.LastSolvedTau_s = Tau_s;

        Residual = FMath::Abs(TEq_C - L.T_C);
        L.T_C    = TEq_C;                       // feeds the NEXT pass's linearisation point

        if (Residual < SeedToleranceC) { break; }
    }
    if (!bHeld)
    {
        L.bHoldingNonFinite = false;
        float SolarPerAlphaC = 0.0f;
        const FThermalEqInputs In = ResolveLevelInputs(Key, L, nullptr, &SolarPerAlphaC);
        L.AbsorptionSlope_C = SettleAbsorptionSlope(In, SolarPerAlphaC, L.DeepAbsorptionSlope_C);
    }
    if (bOutSurfaceHeld) { *bOutSurfaceHeld = bHeld; }

    LastSeedMaxPasses = FMath::Max(LastSeedMaxPasses, Passes);

    if (!bHeld && Residual >= SeedToleranceC && !bWarnedSeedFixedPointCap)
    {
        bWarnedSeedFixedPointCap = true;
        UE_LOG(LogThermalWorld, Warning,
            TEXT("SeedLevelAtEquilibrium: level (scope=%d, name=%s, class=%u) spent all %d passes ")
            TEXT("with |dT| still %.4f C (> %.4f) — the equilibrium map is not contracting the way ")
            TEXT("the seed assumes. Its T_C is the last iterate, not a fixed point."),
            (int32)Key.Scope, *Key.Name.ToString(), Key.ClassId,
            MaxSeedPasses, Residual, SeedToleranceC);
    }

    return Passes;
}

int32 UThermalWorldSubsystem::ColdStartLevels()
{
    int32 ColdStarted = 0;
    for (TPair<FThermalLevelKey, FThermalLevel>& Pair : Levels)
    {
        if (Pair.Value.bPinned) { continue; }   // declared state keeps holding its pin
        Pair.Value.LastThermalSeconds = -1.0;   // the cold-start sentinel AdvanceLevels reads
        ++ColdStarted;
    }
    LastSeedMaxPasses = 0;   // this call's own high-water mark, reported below
    // dt is 0 on a cold start, so this re-seeds each released level at its current T_eq
    // without integrating anything, and leaves pinned levels alone. That branch runs
    // SeedLevelAtEquilibrium, so the seed is the path-free fixed point and calling this
    // twice in a row moves nothing — it is the ONE seed, reached by arming the
    // sentinel rather than by a second walk over Levels.
    AdvanceLevels(ThermalSeconds);
    UE_LOG(LogThermalWorld, Log,
        TEXT("ColdStartLevels: re-seeded %d released level(s) at T_eq (%d level(s) total; ")
        TEXT("worst seed took %d of 8 fixed-point passes to 1e-3 C)"),
        ColdStarted, Levels.Num(), LastSeedMaxPasses);
    return ColdStarted;
}

void UThermalWorldSubsystem::RequestColdStart()
{
    // A seed is ONCE PER KEY and world-wide, so a key minted MID-WALK would drag every other
    // un-seeded key in the registry into a seed taken at that moment. While a scope is open in this
    // world the seed is owed, not taken; FThermalColdStartScope performs it on the outermost close,
    // after the walk has finished minting. See the header for why this machinery survived ADR-0027 2b.
    if (ColdStartScopeDepth > 0) { bColdStartOwed = true; return; }

    // WHY here and not "the world Tick will get to it": AdvanceLevels runs from Tick
    // only while the clock is RUNNING (StepsThisTick > 0). Every stage test pins the
    // hour at rate 0, so a key created under a frozen clock would never cold-start and
    // would render the 25 C struct default forever. One advance at the current thermal
    // second seeds the new keys at T_eq (dt 0 on the cold-start branch). For every key that
    // already advanced it is a dt-0 step, which leaves T unchanged in practice (the NOTE at
    // StepLevel_C, ThermalEquilibrium.cpp).
    AdvanceLevels(GetThermalSeconds());
}

void UThermalWorldSubsystem::ReleaseColdStartScope()
{
    if (--ColdStartScopeDepth > 0) { return; }   // nested: the OUTERMOST close owns the seed
    // A scope that outlived Deinitialize (which zeroes the depth) closes on 0 and finds nothing owed.
    ColdStartScopeDepth = FMath::Max(ColdStartScopeDepth, 0);
    if (bColdStartOwed)
    {
        bColdStartOwed = false;
        RequestColdStart();
    }
}

UThermalWorldSubsystem::FThermalColdStartScope::FThermalColdStartScope(UThermalWorldSubsystem* InSubsys)
    : Subsys(InSubsys)
{
    if (UThermalWorldSubsystem* S = Subsys.Get()) { S->BeginColdStartScope(); }
}

UThermalWorldSubsystem::FThermalColdStartScope::~FThermalColdStartScope()
{
    if (UThermalWorldSubsystem* S = Subsys.Get()) { S->ReleaseColdStartScope(); }
}

void UThermalWorldSubsystem::GetAllLevels(TArray<TPair<FThermalLevelKey, FThermalLevel>>& Out) const
{
    Out.Reset();
    Out.Reserve(Levels.Num());
    for (const TPair<FThermalLevelKey, FThermalLevel>& Pair : Levels)
    {
        Out.Emplace(Pair.Key, Pair.Value);
    }
}

namespace
{
    /**
     * The non-solar, non-ground half of a LEVEL's inputs, from one resolved environment.
     * Factored out because ADR-0028's `T_d` seed has to build the SAME inputs at 23 hours
     * the world is not at: two spellings of "what a level's balance is" is exactly the
     * second physics contract §4 exists to forbid. `ResolveLevelInputs` is the only other
     * caller, and it adds the terms that need the world (`m`, the sun, the ground state).
     */
    FThermalEqInputs MakeLevelInputsFromEnv(const FMaterialThermal& Mat,
                                            const FThermalEnvironment& Env,
                                            float TSelfC)
    {
        FThermalEqInputs In;
        In.TSelfC            = TSelfC;
        In.AirC              = Env.AirTemperature_C;
        In.SkyC              = Env.SkyTemperature_C;
        // The key's own authored sky-radiation form factor (ISO 13790 section 11.4.6):
        // 0.5 for a free-standing isotropic object, 1.0 for open flat ground
        // (contract section 4). There is no longer a second, hard-coded copy anywhere.
        In.FSky              = FMath::Clamp(Mat.SkyViewFactor, 0.0f, 1.0f);
        In.Eps               = Mat.Emissivity;               // the pure fn clamps
        In.HcNaturalWPerM2K  = FMath::Max(Env.ConvectionCoefficient_W_per_m2K, 0.0f);
        In.VRelMps           = Env.WindVelocity.Size();      // no object velocity for a key
        In.ForcedConvectionMultiplier = 1.0f;                // explicit neutral: a key has no shape multiplier
        In.DeltaSolarC       = 0.0f;                         // the caller's, below
        In.QGenW             = 0.0f;                         // explicit neutral
        In.ASurfM2           = 1.0f;                         // explicit neutral
        In.SurfFluxWPerM2    = 0.0f;                         // explicit neutral
        In.SourceCouplingSumM2   = 0.0f;                     // explicit neutral
        In.SourceCouplingTSumM2C = 0.0f;                     // explicit neutral
        In.TClampC           = TNumericLimits<float>::Max(); // explicit neutral (no clamp)
        In.GroundHWPerM2K    = 0.0f;                         // ADR-0028: the caller's, below
        In.TDeepC            = 0.0f;
        // ADR-0029 decision 1: the material's own air coupling, and it belongs HERE rather
        // than with the caller's terms — it needs nothing from the world, so the `T_d` seed's
        // 24 hourly samples carry it too. A foliage level's daily mean has to be the mean of
        // ITS balance; seeded at the slab's, a canopy that gains a ground term later would
        // relax toward a deep temperature computed for a different material.
        In.AirCouplingScale  = Mat.AirCouplingScale;         // the pure fn clamps
        // ADR-0033 "The offset double-count": the authored bias is an INPUT to the blend now,
        // not something each caller adds to its answer. It belongs HERE for the same reason
        // the air coupling does — it needs nothing from the world — and being here is what
        // puts it in every one of the `T_d` seed's 24 hourly samples exactly ONCE, through
        // the same blend the level solves with.
        In.BulkTempOffsetC   = Mat.BulkTempOffset_C;
        In.EvapHWPerM2K      = 0.0f;                         // RS ADR-0066: a level is the dry surface;
        In.RainHWPerM2K      = 0.0f;                         // its wet twin adds these to a copy
        return In;
    }
}

TFunction<float(float)> UThermalWorldSubsystem::ResolveSunElevationDegAtHour() const
{
    // The outside owner first (ADR-0037): while it holds the clock it is the one that knows where
    // its sun is at an hour, and a URsSunDriverComponent in the same world is inert. Captured by
    // SHARED pointer, so the function stays callable even if the owner is cleared mid-pass.
    if (TimeSource)
    {
        return [Source = TimeSource](float Hour) { return Source->SunElevationDegAtHour(Hour); };
    }
    if (const URsSunDriverComponent* Driver = FindSunDriver())
    {
        // Raw capture: resolved per seeding pass and dropped with it (see the header).
        return [Driver](float Hour) { return Driver->ElevationDegAtHour(Hour); };
    }
    return TFunction<float(float)>();
}

bool UThermalWorldSubsystem::SeedDeepTemperature(const FThermalLevelKey& Key,
                                                 FThermalLevel& L,
                                                 const TFunction<float(float)>& SunElevationDegAtHour) const
{
    // 24 hourly samples of the NO-GROUND equilibrium, meaned. See the header for why the
    // mean IS the steady `T_d` and why no spin-up runs here. Ref: research note §7.5.
    constexpr int32 HoursPerDay = 24;
    // The same budget and tolerance the surface seed uses — one discipline, and a sample
    // that is not itself a fixed point would put T_self (and so the whole seed) back on the
    // path it came from.
    constexpr float SampleToleranceC = 1.0e-3f;
    constexpr int32 MaxSamplePasses  = 8;

    const FVector Probe = L.bHasProbe ? L.EnvProbeLocation : FVector::ZeroVector;

    // NOTE (stated, not fixed — ADR-0028 decision 4): `GetEnvironmentAtHour` varies the HOUR and
    // nothing else, so all 24 samples see TODAY'S weather — the current cloud cover, wind, and
    // whatever precipitation or surface condition is active at the probe right now. Park a snow
    // cell over the landscape and the next cold start seeds `T_d` at the mean of a whole SNOW
    // DAY, as though it had been snowing for 24 hours. That is the right answer for a scene that
    // has been under that weather, and wrong for one where the cell arrived a minute ago; the
    // model has no weather history to tell them apart. A proper version would carry a 24-hour
    // weather trace, which is a bigger thing than this ADR.

    // The sun arc is resolved ONCE PER SEEDING PASS by the caller (ResolveSunElevationDegAtHour)
    // and handed down, never looked up here: `FindSunDriver` is a full actor iteration, and this
    // runs per level (M1 has 194). An empty arc — no outside owner and no driver — is a
    // legitimate world (indoor, rig-less) and is said once, below. An owner always supplies one.
    if (!SunElevationDegAtHour && !bWarnedDeepSeedWithoutSunDriver)
    {
        bWarnedDeepSeedWithoutSunDriver = true;
        // TWO DIFFERENT SITUATIONS, and only one of them is a defect — the same split
        // URsSunDriverComponent::BindToThermalClock makes for the same reason.
        //
        // The seed reads the DRIVER's arc; the live solar term reads the directional SOURCE's
        // transform. So a map that HAS a sun but drives it from a Blueprint rig seeds every
        // T_d as if the sun never rose, while its levels solve at full sun — the ground then
        // sits below the surface's daily mean by roughly the day's mean solar rise, which is
        // the whole term this ADR exists to add, silently inverted in size. That is a WARNING.
        // A world with no sun at all (indoor, rig-less) is legitimate and stays at Log.
        if (FindDirectionalSource() != nullptr)
        {
            UE_LOG(LogThermalWorld, Warning,
                TEXT("[Ground] SeedDeepTemperature: this world HAS a directional thermal source ")
                TEXT("but NO URsSunDriverComponent. The T_deep_C seed can only sample the sun's ")
                TEXT("arc through the driver's pure ElevationDegAtHour, so it is sampling a day ")
                TEXT("with NO SOLAR GAIN while every level solves at full sun — each ground-")
                TEXT("coupled level is seeded too COLD by that day's mean solar rise (order 8-10 ")
                TEXT("C on a clear summer scene), and its surface reads colder with it. Attach a ")
                TEXT("URsSunDriverComponent to the sun rig (rs.Thermal.SunDriver.Attach) so the ")
                TEXT("seed and the solve read ONE sun. (Once per world — ADR-0028 decision 4.)"));
        }
        else
        {
            UE_LOG(LogThermalWorld, Log,
                TEXT("[Ground] SeedDeepTemperature: no URsSunDriverComponent in this world, so the ")
                TEXT("24-hour seed for T_deep_C samples a day with NO SOLAR GAIN and every ground-")
                TEXT("coupled level starts at its mean no-sun equilibrium. This world has no ")
                TEXT("directional thermal source either, so that is CONSISTENT with how its levels ")
                TEXT("solve — correct for an indoor or rig-less map. (Once per world.)"));
        }
    }

    double Sum = 0.0;
    // The absorption twin's own daily mean, over the same 24 samples; only a level that reads its ground needs it.
    double SlopeSum = 0.0;
    const bool bSeedTwin = LevelReadsGround(L.Mat);
    // The non-finite hold: the first sample that is not finite ends the seed, and `T_deep_C` and
    // `bDeepSeeded` stay as they were. A level never seeded therefore stays UNSEEDED — a NaN is not
    // a seed — and AdvanceLevels retries the seed on its next advance (one Error for the episode,
    // through the latch, however many retries).
    const TCHAR* BadInput = nullptr;
    bool bNonFinite = false;
    for (int32 Hour = 0; Hour < HoursPerDay && !bNonFinite; ++Hour)
    {
        const float H = (float)Hour;
        const FThermalEnvironment Env = GetEnvironmentAtHour(Probe, H);

        float SinElevH = 0.0f;
        if (SunElevationDegAtHour)
        {
            SinElevH = FMath::Max(
                0.0f, FMath::Sin(FMath::DegreesToRadians(SunElevationDegAtHour(H))));
        }
        // THE SHAPE FACTOR IS THE FLAT SHEET'S, `sin(elev_h)` — this seed is HOUR-FREE, and
        // that is the whole point of it (ADR-0028 decision 4, corrected 2026-09-20 in review).
        // The first cut used the key's CURRENT measured `m` scaled by `sin(elev_h)/sin(elev_now)`,
        // which divides by the sun's elevation AT THE MOMENT OF THE COLD START: a cold start at
        // 06:02 (sin = 0.011) against a relief mean of ~0.035 multiplies all 24 samples by 3, and
        // a sphere (m = 0.25) by 24. `T_d` is a DAILY-MEAN history; a daily mean that depends on
        // the hour you asked for it is not one, and every hour-stepping stage would have carried
        // a different ground.
        //
        // DEBT(physics): the flat sheet is not the measured terrain. S09's landscape reads
        // m = 0.876 against sin(elev) = 0.940 at noon, so its daily-mean solar share is a few
        // per cent high here, and a mesh key with a ground term would be wrong by its own shape
        // ratio. The proper version is the key's MEASURED `m` at each SAMPLED hour — 24 pattern-
        // mean traces per seed, or one cached daily table per key rebuilt when the terrain or the
        // sun arc changes. Not built: it is 24 landscape traces against a term that moves T_d by
        // a few per cent of the solar mean, and the seed has to stay cheap enough to run on every
        // cold start.
        // Through the SHARED builder, not a second spelling of the same product: the α clamp,
        // the `k >= 1` floor and the below-the-horizon rule are the level resolver's and must
        // stay the level resolver's (ADR-0028 review — this was a re-typed copy).
        // `SunVis` is 1: a LEVEL resolves no occlusion (contract §3), seed included.
        const float DeltaSolarH = RS::Thermal::SolarDeltaT_C(
            Env.SolarBulkGain_C, L.Mat.SolarAbsorptivity, /*m*/ SinElevH, SinElevH,
            SolarElevationExponent);

        // Start each sample at that hour's AIR temperature — a path-free start, so the
        // fixed point below is reached from the same place every time.
        float TSample = Env.AirTemperature_C;
        for (int32 Pass = 0; Pass < MaxSamplePasses; ++Pass)
        {
            FThermalEqInputs In = MakeLevelInputsFromEnv(L.Mat, Env, TSample);
            In.DeltaSolarC = DeltaSolarH;
            // NO GROUND: this is the counterfactual whose 24-h mean the ground relaxes to.
            // Feeding h_g back in here would define T_d in terms of itself.
            //
            // NOTE (ADR-0033 "The offset double-count", fixed 2026-09-24): the authored
            // `BulkTempOffset_C` IS in this sample — it rides in `In` from
            // `MakeLevelInputsFromEnv` — and must be in it EXACTLY ONCE. With no ground the
            // sample is the level's own balance, offset included, so the seed is that level's
            // true daily mean: the ground under a permanently warm body is warm, which is what
            // force-restore's `T_d` is (ADR-0028 decision 3). The defect was that the offset
            // was ALSO added outside the blend here and at every solve: the seed carried it,
            // the ground weight returned `h_g/H` of it, and the offset was added again on top —
            // `N·(1 + h_g/H)` at the seed (S07's rocks: +20.69 °C for an authored 15) and
            // `N·H/W_env` once T_d had caught up (24.2). Choice (a) of the two fixes: the offset
            // is a source inside the blend (`W_env·N`), diluted by every weight outside `W_env`
            // like the solar rise (ADR-0029 decision 1's rule), and the ground returns the rest,
            // so a ground-coupled level sits at balance + N exactly — at the seed and at the
            // multi-day fixed point. Choice (b), seeding and advancing T_d on `T − N`, gives the
            // same surface but a T_d that is NOT the surface's daily mean, which breaks the one
            // invariant force-restore rests on. Fenced by Ground.OffsetCountedOnce.
            const float Next = ComputeEquilibrium_C(In);
            if (!FMath::IsFinite(Next))
            {
                BadInput   = RS::Thermal::FirstNonFiniteInput(In);
                // Each sample STARTS T_self at the air temperature, so a bad air reads as TSelfC first:
                // name the air, which is the input that is bad.
                if (BadInput && FCString::Strcmp(BadInput, TEXT("TSelfC")) == 0 && !FMath::IsFinite(In.AirC))
                {
                    BadInput = TEXT("AirC");
                }
                bNonFinite = true;
                break;
            }
            const float Residual = FMath::Abs(Next - TSample);
            TSample = Next;
            if (Residual < SampleToleranceC) { break; }
        }
        if (!bNonFinite) { Sum += (double)TSample; }
        if (!bNonFinite && bSeedTwin && SinElevH > 0.0f)
        {
            FThermalEqInputs In = MakeLevelInputsFromEnv(L.Mat, Env, TSample);
            In.DeltaSolarC = DeltaSolarH;
            SlopeSum += (double)SettleAbsorptionSlope(In, RS::Thermal::SolarDeltaT_C(
                Env.SolarBulkGain_C, /*SolarAbsorptivity*/ 1.0f, SinElevH, SinElevH, SolarElevationExponent), 0.0f);
        }
    }

    const float Seed = (float)(Sum / (double)HoursPerDay);
    if (bNonFinite || !FMath::IsFinite(Seed))
    {
        LogLevelHeldOnce(L.bDeepHoldingNonFinite, TEXT("SeedDeepTemperature"), Key, TEXT("T_deep_C"), BadInput,
            FString::Printf(TEXT("T_deep_C %.4f C%s"), L.T_deep_C,
                            L.bDeepSeeded ? TEXT("") : TEXT(", never seeded: the level stays unseeded")));
        return false;
    }
    L.T_deep_C    = Seed;
    L.DeepAbsorptionSlope_C = (float)(SlopeSum / (double)HoursPerDay);
    L.bDeepSeeded = true;
    L.bDeepHoldingNonFinite = false;

    // The seed, once per level per seeding pass, so a reviewer can read SEED vs POST-SOLVE
    // off one log instead of inferring it. Verbose: it is per level, and M1 has ~194.
    UE_LOG(LogThermalWorld, Verbose,
        TEXT("[Ground] seed T_deep_C=%.4f C (scope=%d name=%s class=%u actor=%s, P=%.0f tiu, "
             "h_g=%.4f W/m2K, sun arc %s)"),
        L.T_deep_C, (int32)Key.Scope, *Key.Name.ToString(), Key.ClassId, *Key.Actor.ToString(),
        L.Mat.GroundThermalInertia_tiu,
        RS::Thermal::GroundConductance_W_per_m2K(L.Mat.GroundThermalInertia_tiu),
        SunElevationDegAtHour ? (TimeSource ? TEXT("from the time owner") : TEXT("from the sun driver"))
                              : TEXT("ABSENT (no solar in the seed)"));
    return true;
}

FThermalEqInputs UThermalWorldSubsystem::ResolveLevelInputs(
    const FThermalLevelKey& Key,
    const FThermalLevel& L,
    FThermalInputsProvenance* OutProvenance /*=nullptr*/,
    float* OutSolarPerAlphaC /*=nullptr*/,
    FThermalEnvironment* OutEnv /*=nullptr*/) const
{
    // The level twin of the same fence — see ResolveComponentInputs. A scene of levels
    // only (no registered components) still has to be told its solar share is zero.
    WarnOnceIfSolarResolvedWithoutSun();

    const FThermalEnvironment Env =
        GetEnvironmentAt(L.bHasProbe ? L.EnvProbeLocation : FVector::ZeroVector);
    if (OutEnv) { *OutEnv = Env; }

    // RESOLVER ONLY (surface-state contract §4). Every term a KEY cannot have resolves
    // to its neutral value EXPLICITLY here, never implicitly inside the pure fn.
    FThermalEqInputs In = MakeLevelInputsFromEnv(L.Mat, Env, L.T_C);
    // Sun visibility is 1 for a key — per-pixel sun-shade stays in the material
    // (contract §3).
    const float ElevFac  = GetSolarElevationFactor();
    const float Alpha    = FMath::Clamp(L.Mat.SolarAbsorptivity, 0.0f, 1.0f);
    // ADR-0027 decision 1/2/2b: the level's solar share is the mean incidence of the surface
    // THIS KEY owns, not a face-up sheet's. `m` is the landscape's measured terrain mean, ONE
    // actor's own mean, measured or a ball's 0.25 (an ActorOverride key, or a class/type MEMBER key
    // naming that actor), or the flat sin(elev) fallback — and the flat case reproduces the old `sin(elev)^k`
    // exactly, so a genuinely flat key does not move.
    bool  bShapeMeas   = false;
    const float ShapeM = ComputeLevelSolarShapeFactor(Key, &bShapeMeas);
    // Through the SHARED builder — the same one ADR-0028's T_d seed calls at each sampled
    // hour, so the two cannot drift on the α clamp, the `k >= 1` floor or the horizon rule.
    // `GetSolarAtmosphericFactor` is sin(elev)^(k-1) about the CURRENT sun, which is exactly
    // what the helper forms from `SinElevNow`; reading the sine here keeps ONE expression.
    float SinElevNow = 0.0f;
    if (const UThermalObjectComponent* SunSrc = FindDirectionalSource())
    {
        SinElevNow = (float)SunSrc->GetEffectiveDirectionOrPosition().GetSafeNormal().Z;
    }
    In.DeltaSolarC       = RS::Thermal::SolarDeltaT_C(
        Env.SolarBulkGain_C, L.Mat.SolarAbsorptivity, ShapeM, SinElevNow,
        SolarElevationExponent);
    if (OutSolarPerAlphaC)
    {
        *OutSolarPerAlphaC = RS::Thermal::SolarDeltaT_C(
            Env.SolarBulkGain_C, /*SolarAbsorptivity*/ 1.0f, ShapeM, SinElevNow, SolarElevationExponent);
    }

    // ADR-0028 decision 1, ADR-0029 decision 4: the ground beneath this key, if the key HAS
    // ground. P is an authored per-material property read here for ANY scope — nothing about
    // this line is landscape-only, which is what ADR-0029 decision 4 checked rather than
    // assumed (M1's dirt `Road` is a TYPE key with P = 1000). A material that authors no P
    // resolves `h_g` to 0 and its blend is bit-identical to the pre-ADR-0028 one.
    // `T_d` is the level's own state — read, never resolved: it is integrated by
    // AdvanceLevels and seeded path-free by SeedDeepTemperature.
    In.GroundHWPerM2K    = RS::Thermal::GroundConductance_W_per_m2K(L.Mat.GroundThermalInertia_tiu);
    In.TDeepC            = L.T_deep_C;

    if (OutProvenance)
    {
        FThermalInputsProvenance& P = *OutProvenance;
        P.AirC                   = Env.AirTemperature_C;
        P.SkyC                   = Env.SkyTemperature_C;
        P.SkyModel               = Env.ClearSkyModel;          // ADR-0030 — how SkyC was arrived at
        P.SkyEmissivity          = Env.SkyEmissivity;
        P.VapourPressure_hPa     = Env.VapourPressure_hPa;
        P.SkyInbandC             = Env.SkyTemperatureInband_C; // ADR-0031 — the RENDER's sky
        P.SkyInbandEmissivity    = Env.SkyInbandEmissivity;
        P.CloudFractionEffective = Env.CloudFractionEffective; // decision 2b — precip implies overcast
        P.SkyPrecipitationIntensity_mm_per_h = Env.SkyPrecipitationIntensity_mm_per_h;
        P.Humidity_pct           = Env.Humidity_pct;
        P.PrecipitationType      = Env.PrecipitationType;
        P.PrecipitationIntensity = Env.PrecipitationIntensity;
        P.Wind_mps               = In.VRelMps;
        // A key evaluates no surface conditions, so nothing consumed the augmented
        // coefficient — reported for comparability with a component at the same probe.
        P.Hc_W_per_m2K           = In.HcNaturalWPerM2K
            + GForcedConvectionK_W_per_m2K_per_m_per_s_to_0p8 * In.ForcedConvectionMultiplier * FMath::Pow(In.VRelMps, 0.8f);
        P.SolarBulkGain_C        = Env.SolarBulkGain_C;
        P.SolarSurfaceGain_C     = Env.SolarSurfaceGain_C;
        P.SkyOpenness            = Env.SkyOpenness;
        P.CloudCover             = Env.CloudCover;
        P.SolarAbsorptivity      = Alpha;                  // as consumed
        P.Emissivity             = L.Mat.Emissivity;
        P.SkyViewFactor          = In.FSky;
        P.Inertia                = L.Mat.ThermalInertia;
        // ADR-0028 decision 2/7: `tau_s` is ALWAYS the τ the level actually steps with — the
        // derived `C_g/H` for a ground-coupled level, and `preset × TauScale` otherwise
        // (`Inertia` above still reports the authored preset, so a reader can see which it
        // is and that a ground-coupled level does not use it). Every writer publishes it
        // (AdvanceLevels' three branches and the seed), so a registered level that has been
        // advanced once has it — unless every advance so far HELD the level (a non-finite input:
        // the hold publishes nothing, and a held seed keeps the cold-start sentinel); the bare
        // preset stands in then, and before the very first advance, where no H exists yet. It is never the bare preset AFTER a solve — the
        // earlier wording left that ambiguous and the schema said something else again.
        P.Tau_s                  = (L.LastSolvedTau_s > 0.0f) ? L.LastSolvedTau_s
                                                              : L.Mat.GetTauSeconds();
        P.SunVisibility          = 1.0f;                   // contract §3 — no per-key trace
        P.ElevationFactor        = ElevFac;
        P.SolarShapeFactor       = ShapeM;                 // ADR-0027 — as consumed
        P.AtmosphericFactor      = GetSolarAtmosphericFactor();
        P.bShapeMeasured         = bShapeMeas;
        P.bSkipDynamics          = false;
    }

    return In;
}

int32 UThermalWorldSubsystem::AdvanceLevels(double ThermalSecondsNow, float* OutMaxDeltaC /*=nullptr*/,
                                            EThermalDeepAdvance DeepMode /*=Advance*/,
                                            int32* OutHeldCount /*=nullptr*/,
                                            TSet<FThermalLevelKey>* OutHeldKeys /*=nullptr*/)
{
    int32 Advanced = 0;
    int32 Held     = 0;   // levels with a value held at its last finite value (the non-finite hold)
    float MaxDelta = 0.0f;

    // LAZILY, and once per pass. `FindSunDriver` walks every actor in the world, and this
    // function runs on every tick substep, every solve iteration (S06 allows 10 000) and every
    // spin-up step — while the seed it feeds fires only when some level is actually unseeded,
    // which is a cold start and nothing else. An earlier version resolved it eagerly at the top
    // "because one iteration is cheaper than the branch", which was simply wrong: the branch is
    // free and the iteration is O(actors) on a scene with thousands of them.
    TFunction<float(float)> SunArc;
    bool bSunArcResolved = false;
    auto GetSunArcOnce = [this, &SunArc, &bSunArcResolved]() -> const TFunction<float(float)>&
    {
        if (!bSunArcResolved) { SunArc = ResolveSunElevationDegAtHour(); bSunArcResolved = true; }
        return SunArc;
    };

    NumWetLevels = 0;
    bWettingLevels = false;
    for (TPair<FThermalLevelKey, FThermalLevel>& Pair : Levels)
    {
        FThermalLevel& L = Pair.Value;
        ON_SCOPE_EXIT   // whichever way the level leaves this pass
        {
            if (L.WetTwin.IsSet())
            {
                ++NumWetLevels;
                bWettingLevels |= L.WetTwin->bWetted;
            }
        };

        // SEED BEFORE ANY READ. `ResolveLevelInputs` reads `T_deep_C` (it is an equilibrium
        // input), so a level that reaches the released branch unseeded would blend toward the
        // 0 °C default for one step — reachable by pin → release with no advance between,
        // because a pin CREATES a level and `RegisterLevel` re-arms the cold start on a
        // material change without touching the deep state. Hoisted out of the step lambda,
        // which used to seed AFTER that read (review, 2026-09-20).
        if (!L.bDeepSeeded) { SeedDeepTemperature(Pair.Key, L, GetSunArcOnce()); }

        // THE NON-FINITE HOLD, counted by what THIS call held — never by a latch left from an earlier
        // call: under EThermalDeepAdvance::Hold nothing steps the ground, so a deep latch set by an
        // earlier advance would stay set through a whole solve that no longer holds anything.
        //
        // A deep temperature that is STILL unseeded here is held: the seed above met a non-finite
        // input (this call's hold; it is retried on the next advance). The SURFACE waits for it only
        // where the surface reads it — a level with a ground term (LevelReadsGround), whose blend
        // would take the 0 °C default as T_d. Such a level is held whole: no surface step or seed,
        // and the deep latch stays set. A level with no ground term steps exactly as it would have:
        // its blend never reads T_d. Pinned and fixed levels publish their blend state either way
        // (the dilution and tau do not read T_d with no ground, and with one the declared T_C is
        // what renders); only their deep step waits (AdvanceDeep skips an unseeded ground).
        bool bHeldNow = !L.bDeepSeeded;
        const bool bHoldSurfaceForGround = bHeldNow && LevelReadsGround(L.Mat);

        // ADR-0028 decision 3. `T_d` is a state of the LEVEL, not of the released branch:
        // a pinned or fixed-temperature level's ground keeps relaxing toward the value it
        // is being HELD at, so releasing a pin after an hour hands back a ground that has
        // been listening. Frozen clock ⇒ dt 0 ⇒ this moves nothing, like everything else
        // (contract §6).
        //
        // `DeepMode` is what separates ELAPSED TIME from a FICTITIOUS-TIME iteration. See
        // the header and ADR-0028 decision 3: a steady-state solve is "the equilibrium at
        // this frozen hour", and `T_d` is a DAILY-MEAN history, so the solve holds it at its
        // seed and only the surface converges. A parameter rather than a member flag: the
        // caller's intent is per call, and a flag would be a mode the next caller inherits.
        //
        // A deep temperature that was never seeded (its seed was held: a non-finite input) is not
        // stepped either — there is no value to relax yet. Every other level is seeded above, so
        // this never fires on finite input.
        // Returns true when it HELD the deep temperature (this call's hold).
        auto AdvanceDeep = [&L, &Pair, DeepMode](float TSurface_C, double Dt) -> bool
        {
            if (DeepMode == EThermalDeepAdvance::Hold || !L.bDeepSeeded) { return false; }
            const float Next = RS::Thermal::StepDeep_C(L.T_deep_C, TSurface_C, (float)Dt);
            if (!FMath::IsFinite(Next))
            {
                LogLevelHeldOnce(L.bDeepHoldingNonFinite, TEXT("AdvanceLevels"), Pair.Key, TEXT("T_deep_C"),
                    FMath::IsFinite(TSurface_C) ? nullptr : TEXT("the surface temperature it relaxes toward"),
                    FString::Printf(TEXT("T_deep_C %.4f C"), L.T_deep_C));
                return true;
            }
            L.T_deep_C = Next;
            // The restore step is linear, so the twin's rise above the level steps by the same rule.
            L.DeepAbsorptionSlope_C = RS::Thermal::StepDeep_C(L.DeepAbsorptionSlope_C, L.AbsorptionSlope_C, (float)Dt);
            L.bDeepHoldingNonFinite = false;
            if (L.WetTwin.IsSet() && (L.bPinned || L.Mat.bFixedTemperature))
            {
                L.WetTwin->T_deep_C              = L.T_deep_C;   // one given temperature above, one ground below
                L.WetTwin->DeepAbsorptionSlope_C = L.DeepAbsorptionSlope_C;
            }
            return false;
        };

        const bool bColdStart = (L.LastThermalSeconds < 0.0);
        const double Dt = bColdStart
            ? 0.0
            : FMath::Max(0.0, ThermalSecondsNow - L.LastThermalSeconds);

        // RS ADR-0066: what the wet twin starts as if it rains in this step, and whether the step is one of no time that counts.
        const FThermalWetTwin Before = DryTwinOf(L);
        const bool bSettleWet = bColdStart || DeepMode == EThermalDeepAdvance::Hold;

        // A HELD level (pinned / fixed-temperature) still has to publish the dilution and the
        // τ a pattern about it needs: the sensor scales `Land_SolarGain_C` by
        // `LastSolvedSolarDilution` whatever branch the level took, and a held landscape that
        // never refreshed it would render its pattern about a ratio from whenever it was last
        // released — or about the 1.0 initialiser if it was pinned from birth (review,
        // 2026-09-20). One equilibrium per held level per advance, report-only: nothing here
        // touches `T_C`.
        // NOTE(perf): this resolves the key's SOLAR SHAPE FACTOR for every held level, which the
        // held branches used to skip entirely — for the landscape that is a cached terrain trace,
        // for a member key a cached per-actor normal table, both keyed on the sun and so rebuilt
        // once per sun move rather than per advance. The cost is one equilibrium plus one cache
        // hit per held level per advance; it buys the dilution and τ a pattern about a held level
        // needs. Revisit if a scene ever pins hundreds of levels (nothing does today).
        //
        // The non-finite hold applies to what this publishes: a blend whose answer is not finite
        // publishes nothing — the dilution and the tau keep their last values — and one Error per
        // episode names the bad input. Its dilution may well be finite (a NaN source leaves the
        // weights alone); a ratio read off a blend that failed is still not one to render by.
        //
        // The wet twin after it (RS ADR-0066): a held level is wetted and dries too, at the temperature it is held at.
        auto PublishBlendState = [this, &Pair, &L, &Before, Dt, bSettleWet](float TSelfC) -> bool   // true: held
        {
            FThermalLevel Probe = L;
            Probe.T_C = TSelfC;
            float SolarPerAlphaC = 0.0f;
            FThermalEnvironment Env;
            const FThermalEqInputs In = ResolveLevelInputs(Pair.Key, Probe, nullptr, &SolarPerAlphaC, &Env);
            float TauScale = 1.0f;
            FThermalEqDetail Detail;
            const float TEq_C = ComputeEquilibrium_C(In, &TauScale, &Detail);
            const float Tau_s = FMath::Max(
                RS::Thermal::LevelTau_s(L.Mat.GroundThermalInertia_tiu, L.Mat.GetTauSeconds(),
                                        TauScale, Detail.WeightTotalWPerM2K), 0.1f);
            if (!FMath::IsFinite(TEq_C) || !FMath::IsFinite(Detail.SolarDilution) || !FMath::IsFinite(Tau_s))
            {
                LogLevelHeldOnce(L.bHoldingNonFinite, TEXT("AdvanceLevels"), Pair.Key, TEXT("the blend state"),
                    RS::Thermal::FirstNonFiniteInput(In),
                    FString::Printf(TEXT("dilution %.4f, tau %.1f s"), L.LastSolvedSolarDilution, L.LastSolvedTau_s));
                return true;
            }
            L.LastSolvedSolarDilution = Detail.SolarDilution;
            L.LastSolvedTau_s = Tau_s;
            L.bHoldingNonFinite = false;
            return AdvanceWetTwin(Pair.Key, L, Before, In, SolarPerAlphaC, Env, Dt, bSettleWet);
        };

        // A DECLARED temperature (a pin, a fixed material) that is not finite is not taken either:
        // T_C keeps its last value, nothing is published or stepped from it, one Error names it.
        // PinLevel refuses a non-finite pin; this is the state written past it (a Blueprint, code).
        auto HoldDeclared = [&L, &Pair](float Declared_C, const TCHAR* Field) -> bool   // true: held
        {
            if (FMath::IsFinite(Declared_C)) { return false; }
            LogLevelHeldOnce(L.bHoldingNonFinite, TEXT("AdvanceLevels"), Pair.Key, TEXT("T_C"), Field,
                FString::Printf(TEXT("T_C %.4f C"), L.T_C));
            return true;
        };

        if (L.bPinned)
        {
            // A pin CONSUMES time but does not integrate. It is declared state, not a
            // transient, so it contributes NO convergence delta.
            L.LastThermalSeconds = ThermalSecondsNow;
            if (HoldDeclared(L.PinnedT_C, TEXT("PinnedT_C"))) { bHeldNow = true; }
            else
            {
                L.T_C = L.PinnedT_C;
                L.AbsorptionSlope_C = 0.0f;
                bHeldNow |= PublishBlendState(L.PinnedT_C);
                bHeldNow |= AdvanceDeep(L.PinnedT_C, Dt);
            }
            if (bHeldNow) { ++Held; if (OutHeldKeys) { OutHeldKeys->Add(Pair.Key); } }
            ++Advanced;
            continue;
        }

        if (L.Mat.bFixedTemperature)
        {
            // Fixed-temperature material → hold the authored value, no dynamics
            // (skin in stencil mode, the sky LWIR background). Declared state ⇒ no
            // convergence delta.
            L.LastThermalSeconds = ThermalSecondsNow;
            if (HoldDeclared(L.Mat.FixedTemperature_C, TEXT("FixedTemperature_C"))) { bHeldNow = true; }
            else
            {
                L.T_C = L.Mat.FixedTemperature_C;
                L.AbsorptionSlope_C = 0.0f;
                bHeldNow |= PublishBlendState(L.Mat.FixedTemperature_C);
                bHeldNow |= AdvanceDeep(L.Mat.FixedTemperature_C, Dt);
            }
            if (bHeldNow) { ++Held; if (OutHeldKeys) { OutHeldKeys->Add(Pair.Key); } }
            ++Advanced;
            continue;
        }

        L.LastThermalSeconds = ThermalSecondsNow;

        const float TPrev_C = L.T_C;
        if (bHoldSurfaceForGround)
        {
            // The deep seed is held (above) and this surface reads it: the whole level waits. A cold
            // start keeps its sentinel, so the seed it owes is still owed.
            if (bColdStart) { L.LastThermalSeconds = -1.0; }
        }
        else if (bColdStart)
        {
            // Never advanced: seed at the PATH-FREE fixed point of T <- T_eq(T), ignoring
            // both the 25 °C default and whatever hour the level last held. One
            // evaluation here left the seed dependent on where it was asked from. Since
            // ADR-0028 that fixed point INCLUDES the ground term, at the deep temperature
            // the same call seeds — the surface and its ground start mutually consistent.
            bool bSurfaceSeedHeld = false, bGroundSeedHeld = false;
            SeedLevelAtEquilibrium(Pair.Key, L, GetSunArcOnce(), &bSurfaceSeedHeld, &bGroundSeedHeld);
            // A held seed keeps the cold-start sentinel: the seed is retried at the next advance, cold
            // start or solve, instead of the level leaving its cold start at the pre-seed value.
            if (bSurfaceSeedHeld) { L.LastThermalSeconds = -1.0; }
            else
            {
                float SolarPerAlphaC = 0.0f;
                FThermalEnvironment Env;
                const FThermalEqInputs In = ResolveLevelInputs(Pair.Key, L, nullptr, &SolarPerAlphaC, &Env);
                bHeldNow |= AdvanceWetTwin(Pair.Key, L, DryTwinOf(L), In, SolarPerAlphaC, Env, Dt, bSettleWet);
            }
            bHeldNow |= bSurfaceSeedHeld || bGroundSeedHeld;
        }
        else
        {
            // The ONE equilibrium (contract §4), through the ONE level resolver — which
            // `get_thermal_inputs` also calls, so the RPC cannot report a resolution this
            // advance did not make.
            float SolarPerAlphaC = 0.0f;
            FThermalEnvironment Env;
            const FThermalEqInputs In = ResolveLevelInputs(Pair.Key, L, nullptr, &SolarPerAlphaC, &Env);

            float TauScale = 1.0f;
            FThermalEqDetail Detail;
            // The material's authored bias (`BulkTempOffset_C`) is INSIDE `In` since the
            // ADR-0033 offset fix and enters the blend as a source `W_env·N`, exactly as the
            // solar rise does — it is NOT added to the answer here any more. Added here, a
            // ground-coupled level counted it twice (see the NOTE in SeedDeepTemperature).
            //
            // NOTE(ADR-0029): "inside" also means DILUTED, and for foliage that is the point.
            // The `Vegetation` preset authors −2 °C as a crude latent-cooling (transpiration)
            // proxy, and ships `AirCouplingScale` 4; a ×4 leaf now keeps `−2·W_env/H` of it —
            // about a third — because the proxy is a flux and a tightly-coupled leaf sheds any
            // flux to the air. Before the fix it kept the whole −2 K however small its physical
            // deficit got, which M1 MEASURED as the proxy carrying 2.0 of the canopy's 2.5 K
            // (`score_out_r5.txt` / `score_out_r6.txt`, CLASS TABLE day rows) — the wrong way
            // round once the coupling is real. M1's library retired its proxy on that reading
            // (owner's call, 2026-09-21: −2 → 0 on `DA_MedCoasts_ThermalLibrary`'s
            // `Vegetation`); the PRESET keeps −2, and it now reaches a ×4 leaf diluted.
            const float TEq_C = ComputeEquilibrium_C(In, &TauScale, &Detail);

            // ADR-0028 decision 2 — τ is DERIVED for a ground-coupled level (`C_g/H`) and the
            // inertia preset does not apply to it; `TauScale` does not either, because H is
            // already in the formula. `StepLevel_C` takes the pair, so a derived τ passes a
            // scale of exactly 1 rather than double-counting the wind.
            const float Tau_s = RS::Thermal::LevelTau_s(
                L.Mat.GroundThermalInertia_tiu, L.Mat.GetTauSeconds(), TauScale,
                Detail.WeightTotalWPerM2K);
            const float StepTau_s = FMath::Max(Tau_s, 0.1f);
            const float NewT_C = StepLevel_C(L.T_C, TEq_C, StepTau_s, /*TauScale*/ 1.0f, (float)Dt);

            if (!FMath::IsFinite(NewT_C) || !FMath::IsFinite(TEq_C)
                || !FMath::IsFinite(Detail.SolarDilution) || !FMath::IsFinite(StepTau_s))
            {
                // The non-finite hold: T_C, the dilution and the tau keep their last values, and
                // the ground is not stepped toward a surface that did not move.
                LogLevelHeldOnce(L.bHoldingNonFinite, TEXT("AdvanceLevels"), Pair.Key, TEXT("T_C"),
                    RS::Thermal::FirstNonFiniteInput(In),
                    FString::Printf(TEXT("T_C %.4f C; its dilution and tau keep theirs too"), L.T_C));
                bHeldNow = true;
            }
            else
            {
                // ADR-0028 decision 6 — ONE source for the pattern's dilution. Published here,
                // by the solve that used it; the sensor reads it and never re-derives it (the
                // idiom `UThermalObjectComponent::LastSolvedSunVisibility` set).
                L.LastSolvedSolarDilution = Detail.SolarDilution;
                L.LastSolvedTau_s = StepTau_s;
                L.AbsorptionSlope_C = StepAbsorptionSlope(In, SolarPerAlphaC, L.AbsorptionSlope_C, NewT_C, (float)Dt,
                    [&L](float TwinTauScale, float TwinWeight)
                    {
                        return RS::Thermal::LevelTau_s(L.Mat.GroundThermalInertia_tiu, L.Mat.GetTauSeconds(),
                                                       TwinTauScale, TwinWeight);
                    }, L.DeepAbsorptionSlope_C);
                L.T_C = NewT_C;
                L.bHoldingNonFinite = false;

                // The pair is stepped in the note's §7.4 order: `T_d` is frozen while `T` moves,
                // then restored toward the NEW `T`. Each half is a contraction for any dt > 0, so
                // the split is unconditionally stable — there is no step-size rule to honour at a
                // clock-rate jump, and the splitting error is O(dt/tau_d) (0.35 % at 300 s).
                bHeldNow |= AdvanceDeep(L.T_C, Dt);
                bHeldNow |= AdvanceWetTwin(Pair.Key, L, Before, In, SolarPerAlphaC, Env, Dt, bSettleWet);
            }
        }
        FoldMaxDelta(MaxDelta, FMath::Abs(L.T_C - TPrev_C));
        if (bHeldNow) { ++Held; if (OutHeldKeys) { OutHeldKeys->Add(Pair.Key); } }
        ++Advanced;
    }

    if (OutMaxDeltaC) { *OutMaxDeltaC = MaxDelta; }
    if (OutHeldCount) { *OutHeldCount = Held; }
    return Advanced;
}

FThermalSolveReport UThermalWorldSubsystem::SolveSteadyState(int32 MaxIterations,
                                                             float ToleranceC,
                                                             float InternalStep_s)
{
    // NOTE (shared by SolveSteadyState / DiurnalSpinup / AdvanceSeconds): none of the
    // three one-shot solves consult bEnablePhysics. That flag gates the per-frame
    // simulation in Tick; these are explicit caller requests ("solve now", "advance
    // this span"), and honouring them while the ambient sim is switched off is what
    // lets a stage author a deterministic state without the world running. Stated
    // rather than fixed — changing it would break every stage that freezes the clock.
    if (MaxIterations < 1)        { MaxIterations = 1; }
    if (ToleranceC < 1e-5f)       { ToleranceC = 1e-5f; }
    if (InternalStep_s < 0.001f)  { InternalStep_s = 0.001f; }

    // Snapshot dynamic components (those that participate in the ODE) so
    // we can measure delta-per-iteration. bSkipDynamics components don't
    // contribute to convergence.
    TArray<UThermalObjectComponent*> Dynamic;
    Dynamic.Reserve(RegisteredComponents.Num());
    for (const TWeakObjectPtr<UThermalObjectComponent>& Weak : RegisteredComponents)
    {
        UThermalObjectComponent* C = Weak.Get();
        if (!C) { continue; }
        if (C->bSkipDynamics || C->IsDirectional()) { continue; }
        Dynamic.Add(C);
    }

    // A solve with 0 components but >0 LEVELS must still run (contract §6) — the
    // level registry is thermal state in its own right.
    if (Dynamic.Num() == 0 && Levels.Num() == 0)
    {
        UE_LOG(LogThermalWorld, Log,
            TEXT("SolveSteadyState: no dynamic components and no levels in registry; nothing to solve"));
        return FThermalSolveReport{ /*bConverged*/ false, /*Iterations*/ 0, /*Components*/ 0, /*FinalMaxDelta_C*/ 0.0f };
    }

    // Capture-cost instrumentation: everything past the empty-registry return is
    // integration work. ON_SCOPE_EXIT covers both exits below.
    const double SolveStart_s = FPlatformTime::Seconds();
    ON_SCOPE_EXIT
    {
        SolveWallMsAccum += (FPlatformTime::Seconds() - SolveStart_s) * 1000.0;
    };

    // Each held LEVEL counts once (a set of keys): its ground re-seed below and the loop's own seed or step
    // can both be held, and a level is one held value however many of its parts were.
    TSet<FThermalLevelKey> ReseedHeldKeys;
    // ---- ADR-0028 decision 3: the ground is RE-SEEDED, then HELD, for this whole solve ----
    // A steady-state solve is a FICTITIOUS-TIME iteration toward "the equilibrium at this
    // frozen hour"; its `InternalStep_s` is a numerical device, not elapsed time. `T_d` is a
    // DAILY-MEAN history and has no meaning under such steps: left advancing it relaxes
    // toward the frozen hour's surface, whose own fixed point is `T_d == T` — exactly where
    // the ground conductance contributes NOTHING and the model cancels itself — so the answer
    // came out depending on how many iterations the tolerance happened to take. Measured on
    // S14 before this fix (185 iterations × 600 s = 1.28 simulated days): `t_deep` 38.63 °C
    // against a 24-hour-mean seed of ~28, and the landscape level wrong by ~2 °C with it.
    //
    // Re-seeded rather than merely held, because the seed is HOUR-FREE (decision 4) while the
    // stored `T_d` may have been carried across an hour change: `set_time_of_day` re-aims the
    // sun and re-seeds nothing, so a stage that steps 06:00 → 08:00 → 12:00 would otherwise
    // solve each hour against the previous hour's ground.
    {
        const TFunction<float(float)> SolveSunArc = ResolveSunElevationDegAtHour();   // once per solve
        for (TPair<FThermalLevelKey, FThermalLevel>& Pair : Levels)
        {
            // NOT a pinned level (the session's decision in the 2026-09-20 review; ADR-0028 dec. 3). A pin's `T_d` is its own
            // history UNDER THE PIN — it has been relaxing toward the declared value, which is
            // what decision 3 promises and what makes releasing a pinned 90 °C engine hand back
            // a ground that remembers it. Re-seeding would replace that with the UNPINNED no-ground
            // daily mean, which is not what this level has been doing. `DiurnalSpinup` skips
            // pinned levels for the same reason; the two now agree.
            if (Pair.Value.bPinned) { continue; }
            // A held re-seed is a held value of THIS solve, whether or not the loop also holds the level
            // (it does not when an earlier seed is kept: it steps against it).
            if (!SeedDeepTemperature(Pair.Key, Pair.Value, SolveSunArc)) { ReseedHeldKeys.Add(Pair.Key); }
        }
    }

    int32 IterationsRun = 0;
    float LastMaxDelta = 0.0f;
    int32 LevelsAdvanced = 0;
    int32 LastHeldLevels = 0, LastHeldComponents = 0;

    for (int32 Iter = 0; Iter < MaxIterations; ++Iter)
    {
        // Snapshot temperatures BEFORE the step so we can measure change.
        TArray<float> Before;
        Before.Reserve(Dynamic.Num());
        for (UThermalObjectComponent* C : Dynamic)
        {
            Before.Add(C->CurrentT_bulk_C);
        }

        LastHeldComponents = StepODE(InternalStep_s);
        ++IterationsRun;

        // Levels converge alongside the components. ThermalSeconds is only bumped
        // after the loop, so pass the running clock the iteration has reached.
        float LevelMaxDelta = 0.0f;
        // `Hold`: the surface converges against the SEEDED ground, which is what makes this
        // solve's answer independent of `ToleranceC` and `InternalStep_s` (ADR-0028 dec. 3).
        TSet<FThermalLevelKey> HeldKeys = ReseedHeldKeys;
        LevelsAdvanced = AdvanceLevels(ThermalSeconds + (double)IterationsRun * (double)InternalStep_s,
                                       &LevelMaxDelta, EThermalDeepAdvance::Hold, nullptr, &HeldKeys);
        LastHeldLevels = HeldKeys.Num();

        // Largest single-component change this iteration.
        float MaxDelta = 0.0f;
        for (int32 i = 0; i < Dynamic.Num(); ++i)
        {
            UThermalObjectComponent* C = Dynamic[i];
            if (!C) { continue; }
            const float Delta = FMath::Abs(C->CurrentT_bulk_C - Before[i]);
            FoldMaxDelta(MaxDelta, Delta);
        }
        // Levels gate convergence exactly like components (contract §§5/6). Folded
        // in BEFORE the tolerance test — otherwise a solve over 0 components and N
        // warm levels tests a max over the EMPTY set and reports converged after one
        // iteration, with the levels still mid-transient.
        FoldMaxDelta(MaxDelta, LevelMaxDelta);
        LastMaxDelta = MaxDelta;

        if (MaxDelta < ToleranceC)
        {
            // A HELD value (the non-finite hold) moves by 0 because its step was not taken, not
            // because it settled: it has not converged, and nothing more iterating can change
            // that while its input stays bad. Stop here, everything else converged, and say why.
            const int32 HeldNow = LastHeldLevels + LastHeldComponents;
            if (HeldNow > 0)
            {
                UE_LOG(LogThermalWorld, Warning,
                    TEXT("SolveSteadyState did NOT converge: %d level(s) and %d component(s) held at their last finite ")
                    TEXT("value after %d iteration(s); everything else is under tol %.4fC. A held value is not a ")
                    TEXT("converged one: the Error above names its bad input."),
                    LastHeldLevels, LastHeldComponents, IterationsRun, ToleranceC);
                ThermalSeconds += (double)IterationsRun * (double)InternalStep_s;   // solves advance the one clock (contract §6)
                FThermalSolveReport Held{ /*bConverged*/ false, IterationsRun, Dynamic.Num() + LevelsAdvanced, MaxDelta };
                Held.Held = HeldNow;
                return Held;
            }
            UE_LOG(LogThermalWorld, Log,
                TEXT("SolveSteadyState converged in %d iterations (max delta = %.4fC < tol %.4fC)"),
                IterationsRun, MaxDelta, ToleranceC);
            ThermalSeconds += (double)IterationsRun * (double)InternalStep_s;   // solves advance the one clock (contract §6)
            return FThermalSolveReport{ /*bConverged*/ true, IterationsRun, Dynamic.Num() + LevelsAdvanced, MaxDelta };
        }
    }

    UE_LOG(LogThermalWorld, Warning,
        TEXT("SolveSteadyState did NOT converge in %d iterations (final max delta = %.4fC, tol %.4fC). ")
        TEXT("Try increasing MaxIterations or InternalStep_s, or check for runaway radiation pairs.%s"),
        IterationsRun, LastMaxDelta, ToleranceC,
        (LastHeldLevels + LastHeldComponents > 0)
            ? *FString::Printf(TEXT(" %d level(s) and %d component(s) were also held at their last finite value ")
                               TEXT("(the Error above names the bad input)."), LastHeldLevels, LastHeldComponents)
            : TEXT(""));
    ThermalSeconds += (double)IterationsRun * (double)InternalStep_s;   // solves advance the one clock (contract §6)
    FThermalSolveReport Capped{ /*bConverged*/ false, IterationsRun, Dynamic.Num() + LevelsAdvanced, LastMaxDelta };
    Capped.Held = LastHeldLevels + LastHeldComponents;
    return Capped;
}

FThermalAdvanceReport UThermalWorldSubsystem::AdvanceSeconds(double Seconds, float InternalStep_s)
{
    // NOTE: like SolveSteadyState / DiurnalSpinup, this does NOT consult
    // bEnablePhysics — see the shared note on SolveSteadyState above. A one-shot
    // solve is an explicit request, not the per-frame simulation Tick gates.

    // An outside owner holds the clock (ADR-0037): marching thermal time here would move
    // ThermalSeconds and the hour away from the owner's clock. First, before anything is read.
    {
        FThermalAdvanceReport Refused;
        if (RefuseClockWriteIfOwned(TEXT("AdvanceSeconds"), &Refused.Refusal)) { return Refused; }
    }

    // NaN-safe: `!(x > 0)` rejects NaN, `x <= 0` would let it through.
    if (!(Seconds > 0.0) || !FMath::IsFinite(Seconds))
    {
        return FThermalAdvanceReport{};
    }
    // One home for the step default (the FixedStep_s UPROPERTY): <= 0 means "the
    // engine's own canonical thermal step". Callers that do not care about dt —
    // which is most of them — pass nothing and get the value the tick path uses.
    if (InternalStep_s <= 0.0f)  { InternalStep_s = FixedStep_s; }
    if (InternalStep_s < 0.001f) { InternalStep_s = 0.001f; }

    // Over-cap spans are REFUSED, never truncated: the step count is known before
    // any integration, so a request this call cannot honour leaves the world
    // untouched (DiurnalSpinup's empty-registry rule, applied to the other way a
    // caller can ask for the impossible). The RPC layer pre-validates against the
    // same cap and answers -32602; this is the guard for direct C++ callers.
    const double RawSteps = FMath::FloorToDouble(Seconds / (double)InternalStep_s);
    if (RawSteps > (double)MaxAdvanceSteps)
    {
        UE_LOG(LogThermalWorld, Warning,
            TEXT("AdvanceSeconds: %.3f s at a %.4f s step needs %.0f steps, over the %d-step cap; ")
            TEXT("refused (nothing advanced). Use a coarser InternalStep_s."),
            Seconds, InternalStep_s, RawSteps, MaxAdvanceSteps);
        return FThermalAdvanceReport{};
    }

    int32 DynamicCount = 0;
    for (const TWeakObjectPtr<UThermalObjectComponent>& Weak : RegisteredComponents)
    {
        UThermalObjectComponent* C = Weak.Get();
        if (!C || C->bSkipDynamics || C->IsDirectional()) { continue; }
        ++DynamicCount;
    }
    DynamicCount += ThermalUses.Num();   // an object in use follows the clock too (RS ADR-0061)
    // An advance over 0 components but >0 LEVELS is a real advance (contract §6).
    if (DynamicCount == 0 && Levels.Num() == 0)
    {
        UE_LOG(LogThermalWorld, Log,
            TEXT("AdvanceSeconds: no dynamic components and no levels in registry; nothing to advance"));
        return FThermalAdvanceReport{};
    }

    // Capture-cost instrumentation: this is integration work, same as a solve.
    const double AdvanceStart_s = FPlatformTime::Seconds();
    ON_SCOPE_EXIT
    {
        SolveWallMsAccum += (FPlatformTime::Seconds() - AdvanceStart_s) * 1000.0;
    };

    // Step schedule decided up front: whole steps plus one short step for the
    // remainder. Deciding it here (rather than accumulating toward a target) is what
    // makes the advanced span exactly the requested one.
    const int32  FullSteps     = (int32)RawSteps;
    const double Remainder     = Seconds - (double)FullSteps * (double)InternalStep_s;
    const bool   bHasRemainder = (Remainder > 1e-9);

    // Levels but no components and a sub-nanosecond span ⇒ zero steps, so AdvanceLevels
    // never runs and never reports. Seed the count so Components still says what the
    // registry holds — 0 there means "empty registry" to the RPC layer, which would be
    // a lie about a world that has levels.
    int32 LevelsAdvanced = GetLevelCount();
    int32 StepsRun = 0;
    double Elapsed = 0.0;

    // Time-of-day is the same clock as ThermalSeconds, and GetEnvironmentAt resolves
    // the climate profile at the LIVE hour — so it has to move WITH the integration,
    // not after it, or every step of a long span reads the start hour's air/sky/solar.
    // Computed from the origin each step rather than accumulated: a float32
    // TimeOfDay_Hours += tiny drifts badly over thousands of steps.
    const double TOD0_Hours = (double)TimeOfDay_Hours;
    auto Wrap24 = [](double H) { H = FMath::Fmod(H, 24.0); return (H < 0.0) ? H + 24.0 : H; };
    auto SetTOD = [&](double ElapsedNow)
    {
        // Wrap in DOUBLE (the drift argument above), then hand the already-wrapped
        // value to the setter — whose own wrap is a no-op on it — so the sun rig
        // moves with the march instead of holding the start hour's direction.
        SetTimeOfDayHoursInternal((float)Wrap24(TOD0_Hours + ElapsedNow / 3600.0));
    };

    for (int32 i = 0; i < FullSteps; ++i)
    {
        Elapsed += (double)InternalStep_s;
        SetTOD(Elapsed);
        StepODE(InternalStep_s);
        ++StepsRun;
        // Levels ride the same clock; ThermalSeconds is only bumped after the
        // loop, so pass the running total this step has reached (contract §6).
        LevelsAdvanced = AdvanceLevels(ThermalSeconds + Elapsed);
    }
    if (bHasRemainder)
    {
        Elapsed += Remainder;
        SetTOD(Elapsed);
        StepODE((float)Remainder);
        ++StepsRun;
        LevelsAdvanced = AdvanceLevels(ThermalSeconds + Elapsed);
    }

    // The schedule was built to sum to Seconds; the accumulation above is that sum
    // to within ~1e-12. Snap so "advanced exactly what you asked for" is literal
    // rather than nearly-true, and so the clock cannot drift across many calls.
    Elapsed = Seconds;
    ThermalSeconds += Elapsed;
    SetTOD(Elapsed);
    AdvanceThermalUses(Elapsed);   // one exact step: nothing it depends on changed on the way

    UE_LOG(LogThermalWorld, Log,
        TEXT("AdvanceSeconds: advanced %.3f s of thermal time in %d step(s) of %.4f s ")
        TEXT("over %d component(s)+level(s); now ThermalSeconds=%.3f TimeOfDay_Hours=%.4f"),
        Elapsed, StepsRun, InternalStep_s, DynamicCount + LevelsAdvanced,
        ThermalSeconds, TimeOfDay_Hours);

    return FThermalAdvanceReport{ Elapsed, StepsRun, DynamicCount + LevelsAdvanced, InternalStep_s };
}

FThermalSolveReport UThermalWorldSubsystem::DiurnalSpinup(float TargetHour, float FromHour,
                                                          float InternalStep_s, int32 MaxSteps)
{
    // NOTE: does NOT consult bEnablePhysics — see the shared note on SolveSteadyState.
    if (InternalStep_s < 0.001f) { InternalStep_s = 0.001f; }
    if (MaxSteps < 1)            { MaxSteps = 1; }

    // A NaN or infinite hour is refused before anything changes (testbed 2.1i): the wrap made it a
    // NaN hour, stored and broadcast (and, with no owner, a NaN target marched nothing and snapped
    // the clock to NaN). Test: RealisticSensors.Thermal.Hour.SpinupRefusesNonFinite.
    if (!FMath::IsFinite(TargetHour) || !FMath::IsFinite(FromHour))
    {
        FThermalSolveReport Refused;
        Refused.Refusal = FString::Printf(
            TEXT("DiurnalSpinup refused: TargetHour %f and FromHour %f must both be finite. Nothing was changed."),
            TargetHour, FromHour);
        UE_LOG(LogThermalWorld, Error, TEXT("%s"), *Refused.Refusal);
        return Refused;
    }

    // An outside owner holds the clock (ADR-0037). A spin-up may still PREPARE the thermal state
    // for the hour the owner is at — that changes no clock the owner can see — but one that ends
    // anywhere else would leave the solve a day-phase away from the owner's sun. "The owner's
    // hour" is the hour its last Sample() put on the clock: sampling again here would consume
    // continuous seconds the next Tick owes to physics.
    const bool  bOwnedClock = TimeSource.IsValid();
    const float OwnerHour   = TimeOfDay_Hours;
    if (bOwnedClock)
    {
        constexpr float ToleranceHours = 1.0f / 60.0f;   // one minute
        const float Gap = FMath::Abs(WrapHours24(TargetHour) - OwnerHour);
        const float WrapGap = FMath::Min(Gap, 24.0f - Gap);   // 23:59.4 and 00:00.3 are 0.9 min apart
        if (!(WrapGap <= ToleranceHours))   // NaN-safe
        {
            FThermalSolveReport Refused;
            Refused.Refusal = FString::Printf(
                TEXT("DiurnalSpinup refused: the time of day is owned by %s (ADR-0037), and a spin-up must end at ")
                TEXT("the owner's hour (%.4f h, within 1 min); this one would end at %.4f h. Nothing was changed."),
                *TimeSource->GetSourceName(), OwnerHour, WrapHours24(TargetHour));
            UE_LOG(LogThermalWorld, Error, TEXT("%s"), *Refused.Refusal);
            return Refused;
        }
    }

    // Empty registry: return BEFORE touching anything. An error that means
    // "nothing was solved" must leave nothing changed — no TOD snap, no march,
    // no thermal-clock advance (the RPC layer turns Components==0 into
    // RsErr_ThermalRegistryEmpty).
    int32 DynamicCount = 0;
    for (const TWeakObjectPtr<UThermalObjectComponent>& Weak : RegisteredComponents)
    {
        UThermalObjectComponent* C = Weak.Get();
        if (!C || C->bSkipDynamics || C->IsDirectional()) { continue; }
        ++DynamicCount;
    }
    // A spin-up with 0 components but >0 LEVELS must still run (contract §6).
    if (DynamicCount == 0 && Levels.Num() == 0)
    {
        UE_LOG(LogThermalWorld, Log,
            TEXT("DiurnalSpinup: no dynamic components and no levels in registry; nothing to solve"));
        return FThermalSolveReport{};
    }

    // Capture-cost instrumentation: everything past the empty-registry return is
    // integration work (cold-start sweep + the march).
    const double SolveStart_s = FPlatformTime::Seconds();
    ON_SCOPE_EXIT
    {
        SolveWallMsAccum += (FPlatformTime::Seconds() - SolveStart_s) * 1000.0;
    };

    FromHour   = WrapHours24(FromHour);   // THE hour normalisation (its own copy here returned 24.0
    TargetHour = WrapHours24(TargetHour); // for a tiny negative hour; testbed 2.1i)

    // Forward span on the wrapped clock (FromHour == TargetHour ⇒ a full day).
    float SpanHours = TargetHour - FromHour;
    if (SpanHours <= 0.0f) { SpanHours += 24.0f; }
    const double TotalSimSeconds = (double)SpanHours * 3600.0;
    const double DtHoursPerStep  = (double)InternalStep_s / 3600.0;

    // Cold-start: every dynamic component begins at the FromHour air temperature
    // at its location. (bSkipDynamics sources / directional sources are left alone.)
    // Through the setter: the cold start must read the FromHour SUN, not the sun the
    // rig happened to be left at (already wrapped, so the setter's wrap is a no-op).
    SetTimeOfDayHoursInternal(FromHour);
    int32 ColdStarted = 0;
    // The non-finite hold (review fix, 2026-11-01): a cold start to an air temperature that is not
    // finite is not taken — the value keeps its last one, with one Error — and the spin-up then
    // reports converged = false (below) instead of marching a NaN for a day.
    int32 ColdHeld = 0;
    for (const TWeakObjectPtr<UThermalObjectComponent>& Weak : RegisteredComponents)
    {
        UThermalObjectComponent* C = Weak.Get();
        if (!C || C->bSkipDynamics || C->IsDirectional()) { continue; }
        const float Air_C = GetEnvironmentAt(C->GetComponentLocation()).AirTemperature_C;
        if (FMath::IsFinite(Air_C)) { C->CurrentT_bulk_C = Air_C; C->AbsorptionSlope_C = 0.0f; }
        else { ++ColdHeld; LogComponentHeldOnce(TEXT("DiurnalSpinup"), C, TEXT("the air temperature")); }
        ++ColdStarted;
    }

    // Levels get the SAME cold-start semantics as the components: a RELEASED level
    // carrying stale T from an earlier advance would otherwise march a whole diurnal
    // span from the wrong start. PINNED levels are declared state — they keep holding
    // their pin across the march, exactly as bSkipDynamics sources do.
    const TFunction<float(float)> SpinupSunArc = ResolveSunElevationDegAtHour();   // once, not per level
    TSet<FThermalLevelKey> SpinupReseedHeldKeys;   // each held level counts once (see SolveSteadyState)
    for (TPair<FThermalLevelKey, FThermalLevel>& Pair : Levels)
    {
        FThermalLevel& L = Pair.Value;
        if (L.bPinned) { continue; }
        const float Air_C = GetEnvironmentAt(L.bHasProbe ? L.EnvProbeLocation : FVector::ZeroVector).AirTemperature_C;
        if (FMath::IsFinite(Air_C)) { L.T_C = Air_C; L.AbsorptionSlope_C = 0.0f; }
        else
        {
            ++ColdHeld;
            LogLevelHeldOnce(L.bHoldingNonFinite, TEXT("DiurnalSpinup"), Pair.Key, TEXT("T_C"), TEXT("the air temperature"),
                FString::Printf(TEXT("T_C %.4f C"), L.T_C));
        }
        L.LastThermalSeconds = ThermalSeconds;   // the pre-march clock
        L.WetTwin.Reset();   // the march starts dry; its own rain wets it (RS ADR-0066)
        bool bReseedHeld = false;
        // ADR-0028 decision 4: the GROUND is re-seeded here too, at its hour-free 24-hour
        // mean — NOT cold-started at air like the surface. The two are different claims: a
        // surface genuinely starts the march knowing nothing (that is what the march is
        // for), while the deep temperature's own equation relaxes on a 24 h constant, so
        // starting it at air would take the march a WEEK to undo and every spin-up under a
        // day would report a ground still climbing out of its initial condition.
        // A held re-seed is a held value of the spin-up, as of the solve (review fix, 2026-11-01).
        bReseedHeld = !SeedDeepTemperature(Pair.Key, L, SpinupSunArc);
        if (bReseedHeld) { SpinupReseedHeldKeys.Add(Pair.Key); }
    }

    // March forward, advancing the clock as we integrate so the diurnal forcing
    // (air-temperature curve + solar-elevation factor) tracks each step.
    int32 StepsRun = 0;
    int32 LevelsAdvanced = 0;
    int32 LastHeldComponents = 0, LastHeldLevels = 0;
    TSet<FThermalLevelKey> LastHeldKeys;
    double ElapsedSimSeconds = 0.0;
    while (ElapsedSimSeconds < TotalSimSeconds && StepsRun < MaxSteps)
    {
        const double StepSeconds = FMath::Min((double)InternalStep_s, TotalSimSeconds - ElapsedSimSeconds);
        SetTimeOfDayHoursInternal(TimeOfDay_Hours + (float)(StepSeconds / 3600.0));
        LastHeldComponents = StepODE((float)StepSeconds);
        ElapsedSimSeconds += StepSeconds;
        ++StepsRun;
        // Levels march on the same clock; ThermalSeconds is only bumped after the
        // loop, so pass the running total this iteration has reached (contract §6).
        LastHeldKeys = SpinupReseedHeldKeys;
        LevelsAdvanced = AdvanceLevels(ThermalSeconds + ElapsedSimSeconds, nullptr, EThermalDeepAdvance::Advance,
                                       nullptr, &LastHeldKeys);
        LastHeldLevels = LastHeldKeys.Num();
    }
    // Snap exactly onto the target hour regardless of step accumulation — under an outside
    // owner onto the OWNER's hour, which the target is within a minute of: the clock is the
    // owner's, and a spin-up does not get to leave it a few seconds off.
    SetTimeOfDayHoursInternal(bOwnedClock ? OwnerHour : TargetHour);
    ThermalSeconds += ElapsedSimSeconds;   // solves advance the one clock (contract §6)

    const bool bHitCap = (StepsRun >= MaxSteps && ElapsedSimSeconds < TotalSimSeconds);
    // What is held at the END of the march (its last step's holds; the cold start's when no step ran).
    const int32 HeldLevelsAtEnd     = (StepsRun > 0) ? LastHeldLevels : SpinupReseedHeldKeys.Num();
    const int32 HeldComponentsAtEnd = (StepsRun > 0) ? LastHeldComponents : ColdHeld;
    const int32 HeldAtEnd           = HeldLevelsAtEnd + HeldComponentsAtEnd;
    if (HeldAtEnd > 0)
    {
        UE_LOG(LogThermalWorld, Warning,
            TEXT("DiurnalSpinup: %d level(s) and %d component(s) were held at their last finite value at the end of ")
            TEXT("the march; converged is false. The Error above names the bad input."),
            HeldLevelsAtEnd, HeldComponentsAtEnd);
    }
    UE_LOG(LogThermalWorld, Log,
        TEXT("DiurnalSpinup: %.2f h -> %.2f h (%.2f sim-hours) cold-started %d component(s) + %d level(s), ran %d step(s) of %.0fs%s; ")
        TEXT("now TimeOfDay_Hours=%.2f"),
        FromHour, TargetHour, SpanHours, ColdStarted, LevelsAdvanced, StepsRun, InternalStep_s,
        bHitCap ? TEXT(" (HIT MaxSteps cap before reaching target — increase MaxSteps or InternalStep_s)") : TEXT(""),
        TimeOfDay_Hours);
    FThermalSolveReport Report{ /*bConverged*/ !bHitCap && HeldAtEnd == 0, StepsRun, ColdStarted + LevelsAdvanced, /*FinalMaxDelta_C*/ 0.0f };
    Report.Held = HeldAtEnd;
    return Report;
}

// ============================================================================
// Phase A (M3.10.2) — scene-scalar push to MPC_ThermalScene
// ============================================================================

void UThermalWorldSubsystem::PushSceneThermalScalars(UMaterialParameterCollection* MPC) const
{
    if (!MPC) return;

    UWorld* World = GetWorld();
    if (!World) return;

    UMaterialParameterCollectionInstance* MPCInst = World->GetParameterCollectionInstance(MPC);
    if (!MPCInst) return;

    // Default: no sun. Sun_Direction_Toward.w == 0 signals "no directional
    // source registered" to the material; the material falls back to the
    // legacy SunExposureFactor scalar.
    FLinearColor SunDirToward(0.0f, 0.0f, 0.0f, 0.0f);
    float SunTempK   = 0.0f;
    float SunVisibility = 0.0f;

    if (UThermalObjectComponent* Sun = FindDirectionalSource())
    {
        const FVector Dir = Sun->GetEffectiveDirectionOrPosition();  // unit toward source
        SunDirToward     = FLinearColor(Dir.X, Dir.Y, Dir.Z, 1.0f);  // w=1 marks valid
        // Convert °C to Kelvin; clamp at absolute zero for safety.
        SunTempK         = FMath::Max(Sun->Temperature_C + 273.15f, 0.0f);
        SunVisibility    = FMath::Clamp(Sun->SourceVisibility, 0.0f, 1.0f);
    }

    // Silent on missing params (matches existing PushSceneScalarsToMPC pattern
    // in ThermalSensor.cpp). If the MPC doesn't yet have these parameter
    // names, the calls no-op — backward-compatible with pre-Phase-A material
    // assets that haven't been updated yet.
    MPCInst->SetVectorParameterValue(TEXT("Sun_Direction_Toward"), SunDirToward);
    MPCInst->SetScalarParameterValue(TEXT("Sun_Temperature_K"),    SunTempK);
    MPCInst->SetScalarParameterValue(TEXT("Sun_Visibility"),       SunVisibility);
}

// ============================================================================
// Land_PatternMean over RELIEF (surface-state contract section 12 item 1)
// ============================================================================

// The PROBE toggle, not a production setting: 0 forces the unshadowed mean E[saturate(N.Sun)]
// even when the sensor renders the sun depth map, so S14's shadow referee can state the defect
// in RED (terrain Land_SolarGain_C * shadowed_fraction * mean_lit below its level) and then in
// GREEN with the default 1. Nothing in a real capture should ever set this to 0.
static TAutoConsoleVariable<int32> CVarLandscapePatternMeanOcclusion(
    TEXT("rs.Thermal.LandscapePatternMeanOcclusion"),
    1,
    TEXT("1 (default): when the sensor renders the sun-POV depth map, Land_PatternMean is the ")
    TEXT("measured mean of saturate(N.Sun)*ShadowVis over the terrain. ")
    TEXT("0: force the unshadowed mean regardless of the sensor's flag. ")
    TEXT("0 exists for S14's shadow referee (the RED half); it is not a production setting."),
    ECVF_Default);

float UThermalWorldSubsystem::ComputeLandscapeSunPatternMean(const FBox& LandscapeBounds,
                                                             const FVector& SunDirToward,
                                                             bool bWithSunOcclusion,
                                                             int32 N) const
{
    // NOTE: the material's ShadowVis is the sun-POV depth map sampled with 3x3 PCF, so its shadow
    // EDGES are a penumbra ramp; the trace below is binary. The two means therefore differ by the
    // ramp's half-width along the shadow boundary — at 128 texels over a landscape that is a
    // sub-texel band, accepted.
    // NOTE (was the opposite until ADR-0027): the shadowed fraction now DOES reach the landscape's
    // own LEVEL. `ComputeLevelSolarShapeFactor` calls this same function for the Landscape key, so
    // the level is the area mean and a texel in shadow contributes no sun to it. Level and pattern
    // read the same cached number — with ONE gap, stated because it is real: the level always asks
    // for occlusion (the world cvar decides), while a SENSOR asks for it only when it renders the
    // sun-POV depth map. A sensor without the map (S07) therefore pushes the unshadowed mean and
    // its terrain pixels sit `Land_SolarGain_C · (E[sat] − E[sat·vis])` above the level. Both means
    // are printed in ThermalSensor's `Land_PatternMean=` push line so the gap is readable.
    // NOTE: the depth map's footprint is a fixed 210 m ortho centred on the SENSOR's focus point
    // (RenderSunShadowDepthForView), while this trace covers the whole landscape bounds: on a
    // landscape wider than that footprint the two disagree outside it. Every current stage's
    // terrain fits inside 210 m.
    bLastPatternMeanUsedOcclusion   = false;
    LastPatternMeanShadowedFraction = 0.0f;

    // The FLAT form: mean of saturate(N.Sun) over a plane whose normal is +Z is sin(elevation),
    // which for a unit vector toward the sun is simply its Z. Used as the fallback everywhere the
    // measurement cannot be made, so a world without terrain behaves exactly as it did before.
    const FVector SunDir  = SunDirToward.GetSafeNormal();
    const float   FlatMean = FMath::Max(0.0f, static_cast<float>(SunDir.Z));

    const UWorld* World = GetWorld();
    if (!World || !LandscapeBounds.IsValid || N <= 0) { return FlatMean; }

    const FVector BMin = LandscapeBounds.Min;
    const FVector BSize = LandscapeBounds.GetSize();
    if (BSize.X <= 0.0 || BSize.Y <= 0.0) { return FlatMean; }

    // Trace span: a margin above the tallest BLOCKING geometry in the world, down to below the
    // lowest terrain — so every column's true surface lies inside the ray AND every occluder over
    // it is entered from OUTSIDE. `LandscapeBounds.Max.Z + 10 m` (the env-field ground-Z trace's
    // headroom) was not enough, and the way it failed is worth the lines: S14's 24 m wall stands
    // 14 m ABOVE that ceiling, so the ray STARTS INSIDE the wall, leaves through a back face
    // without ever reporting a hit, lands on the plane, and the texel under the wall is kept as
    // clean terrain. The sun-ward pass below then starts inside the same hull, hits it, and calls
    // that texel SHADOWED. The pushed mean therefore carried the wall's whole FOOTPRINT as
    // shadow, leaving Land_PatternMean G*sin(elev)*f_footprint too low — i.e. the terrain the
    // camera CAN see renders hot by it. MEASURED on S14 at N=128, 2026-09-01: the occlusion pass
    // reported 884 shadowed of 16 380 hit texels before this fix and 800 of 16 296 after, so the
    // 84 texels between them ARE the wall's footprint; the cache now drops 88 (those 84 plus the
    // sphere's 4). S14's shadow referee moved +0.144 C -> -0.012 C on that alone.
    // The defect scaled with occluder HEIGHT (S07's sub-10 m rocks were hit first and correctly
    // dropped, all 1064 of them), which is exactly what a measurement must not do, and M1's
    // buildings and trees on flat ground are the case it breaks on.
    // NOTE: this is the tallest thing that CLAIMS blocking collision, not the tallest thing that
    // can actually stop a ray — S14 and S09 both report a blocking top of 1 000 000 cm off a sky
    // sphere. The Z is MEASURED; the cause is INFERRED and was not checked on the asset: either
    // the component has collision enabled with no collision geometry, or it is an inward-facing
    // trimesh that a single-sided trace passes straight through. Both give the same observable —
    // a 1e6 cm blocking bound that never actually ends a ray — so nothing below depends on which
    // it is; if that ever matters, open the sky-sphere asset rather than re-reasoning. Harmless: a longer
    // ray is still ONE trace, and a start above everything is the point. What would NOT be
    // harmless is a genuine blocking dome over the terrain, which drops every texel; the hit
    // count in the log line below is where that shows, and the zero-hit fallback warns.
    // COST: one pass over the world's actors per CALL, not per rebuild — this Z is part of the
    // cache signature, so it has to be known BEFORE the signature can be tested. A few hundred
    // component-bounds reads against 16 384 line traces; the cache-build log line carries the
    // exact numbers this pass reached — the actors it considered, the blocking primitives it
    // measured and the milliseconds it spent — so the "few hundred, negligible" claim is a
    // reading per run rather than an assertion here.
    const float kZMargin  = 1000.0f;
    const double BlockPassStart = FPlatformTime::Seconds();
    int32 BlockActorsConsidered = 0;
    int32 BlockPrimsMeasured    = 0;
    double BlockingTopZ = LandscapeBounds.Max.Z;
    for (TActorIterator<AActor> It(World); It; ++It)
    {
        const AActor* A = *It;
        if (!A || A->IsA<AWeatherEnvironmentVolume>()) { continue; }   // region markers, not geometry
        // The landscape is what this trace is looking FOR; its own ceiling is the bounds already.
        if (A->GetClass()->GetName().Contains(TEXT("Landscape"))) { continue; }
        // NOTE: a PAWN cannot raise the ceiling, and neither can a body simulating physics
        // (below). Not because they never block a ray — they do — but because this Z enters the
        // CACHE SIGNATURE, and a signature that tracks something which moves every frame rebuilds
        // the 16 384-ray normal cache on every capture. A sensor host pawn flown to altitude, or a
        // knocked-over prop settling, is exactly that. What is given up is small and bounded: an
        // occluder that is itself a pawn or a physics body no longer lifts the trace top, so a
        // texel underneath it is counted as clean terrain rather than dropped — the pre-50c91f1
        // behaviour, for movers only. Every evidence log to date shows ONE rebuild per world, and
        // only because a 1 000 000 cm sky sphere owns the max on S07/S09/S14 (see the NOTE above),
        // which is stable by accident, not by design; these two skips are what makes it stable by
        // design. UNRUN: no stage today exercises either skip (the sky sphere owns the max on
        // S07/S09/S14) — they stand on build and review only (2026-09-01).
        // NOT `Mobility == EComponentMobility::Static`, which would have been the tidier test. The
        // commit that introduced these skips (0644af5) claimed S14's wall is rs_client-spawned and
        // Movable; that was wrong — the wall is a Static `StaticMeshActor` authored into the umap
        // by `author_stage_s14.py`, and rs_client has no spawn API. The real reason to reject the
        // Mobility test: rs_client's `set_actor_transform` can move ANY prop at runtime, and a
        // later stage may author a Movable occluder; movable-but-not-moving must still lift the top.
        if (A->IsA<APawn>()) { continue; }
        ++BlockActorsConsidered;
        for (const UActorComponent* Comp : A->GetComponents())
        {
            const UPrimitiveComponent* Prim = Cast<UPrimitiveComponent>(Comp);
            if (!Prim || !Prim->IsRegistered() || !Prim->IsCollisionEnabled()) { continue; }
            // Only what BLOCKS ECC_Visibility can end the down-trace, which is the only reason
            // this loop exists — an overlap-only volume never starts the ray inside anything.
            if (Prim->GetCollisionResponseToChannel(ECC_Visibility) != ECR_Block) { continue; }
            if (Prim->IsSimulatingPhysics()) { continue; }   // moves under the signature; see above
            ++BlockPrimsMeasured;
            BlockingTopZ = FMath::Max(BlockingTopZ, Prim->Bounds.GetBox().Max.Z);
        }
    }
    // BAND to 10 m before the signature sees it: what the trace needs is "above everything", not
    // a Z to the centimetre, and the raw max is a float that drifts in the last bits whenever an
    // occluder is nudged, re-registered or re-streamed — each such drift a fresh signature and a
    // fresh 16 384-ray rebuild. Ceil, never round: the banded value must never fall BELOW the raw
    // top, and kZMargin of headroom is added on top of it regardless.
    BlockingTopZ = FMath::CeilToDouble(BlockingTopZ / static_cast<double>(kZMargin))
                 * static_cast<double>(kZMargin);
    const double BlockPassMs = (FPlatformTime::Seconds() - BlockPassStart) * 1000.0;
    const float TraceZTop = static_cast<float>(BlockingTopZ) + kZMargin;
    const float TraceZBot = static_cast<float>(LandscapeBounds.Min.Z) - kZMargin;

    // Cache signature over (Bounds, N, TraceZTop): the terrain is STATIC, so the trace storm runs
    // once — but the trace's TOP is not, since it tracks the tallest blocking geometry, so an
    // occluder that appears or grows PAST ITS 10 m BAND invalidates the cache (that is why
    // TraceZTop is folded in below, and why it is computed before the signature is tested). The sun is NOT in the
    // signature — deliberately: the mean below is recomputed on every call, and the sun-ward
    // occlusion pass carries its own direction key.
    auto FoldF = [](uint32& Hsh, float V){ uint32 B; FMemory::Memcpy(&B, &V, sizeof(B)); Hsh = (Hsh ^ B) * 16777619u; };
    uint32 Sig = 2166136261u;
    FoldF(Sig, static_cast<float>(BMin.X));  FoldF(Sig, static_cast<float>(BMin.Y));
    FoldF(Sig, static_cast<float>(BSize.X)); FoldF(Sig, static_cast<float>(BSize.Y));
    FoldF(Sig, TraceZTop);                   FoldF(Sig, TraceZBot);
    FoldF(Sig, static_cast<float>(N));

    bool bRebuiltNormals = false;
    if (Sig != LandscapeNormalCacheSig || LandscapeNormalCache.Num() != N * N)
    {
        LandscapeNormalCache.Init(FVector3f::ZeroVector, N * N);
        LandscapeHitPointCache.Init(FVector::ZeroVector, N * N);
        LandscapeNormalCacheHits = 0;
        bRebuiltNormals = true;
        // A new signature is a NEW statement about a NEW terrain: reopen the fallback warning.
        bWarnedLandscapePatternMeanFallback = false;

        // bTraceComplex=true: landscape collision is a per-triangle heightfield, so only a complex
        // trace returns the SURFACE normal (a simple trace would give the collision-hull normal).
        FCollisionQueryParams QP(FName(TEXT("LandscapeSunPatternMean")), /*bTraceComplex=*/true);
        const float StepX = static_cast<float>(BSize.X) / static_cast<float>(N);
        const float StepY = static_cast<float>(BSize.Y) / static_cast<float>(N);
        float ZLo =  TNumericLimits<float>::Max();
        float ZHi = -TNumericLimits<float>::Max();
        // Texels that found geometry but no landscape under it: the occluder footprints. Logged
        // every run, because that count IS the footprint term — silence here is what let a
        // 84-texel wall footprint ride in the mean unnoticed through two commits.
        int32 DroppedUnderOccluder = 0;

        for (int32 j = 0; j < N; ++j)
        {
            const float Y = static_cast<float>(BMin.Y) + (static_cast<float>(j) + 0.5f) * StepY;
            for (int32 i = 0; i < N; ++i)
            {
                const float X = static_cast<float>(BMin.X) + (static_cast<float>(i) + 0.5f) * StepX;
                TArray<FHitResult> Hits;
                World->LineTraceMultiByChannel(Hits, FVector(X, Y, TraceZTop), FVector(X, Y, TraceZBot),
                                               ECC_Visibility, QP);
                bool bHitLandscape = false;
                for (const FHitResult& Hit : Hits)
                {
                    // The FIRST landscape hit along the ray (hits come back sorted along it),
                    // matched by CLASS NAME — the same idiom FindLandscapeBounds uses, so this
                    // module still needs no Landscape-module dependency and both agree on what
                    // "the landscape" is.
                    //
                    // WHAT ACTUALLY HAPPENS TO A NON-LANDSCAPE HIT, because `continue` reads like
                    // "skip past it and keep going down" and that is only half true: a multi-trace
                    // returns every TOUCHING hit but STOPS at the first BLOCKING one. So a rock,
                    // building or road that BLOCKS ECC_Visibility ends the ray above the terrain,
                    // the loop runs out of hits, and the texel is DROPPED from the mean entirely
                    // (its normal stays zero). Measured on S07: 1064 of 16384 texels, the ones
                    // under the rocks. Dropping them is the intended behaviour — the mean is
                    // subtracted from a pattern that only the landscape material draws — but the
                    // dropped set is "terrain the camera cannot see anyway", not "nothing".
                    //
                    // A spline ROAD whose mesh components are owned by a `Landscape*` actor passes
                    // this class-name test and IS counted, normals and all: it is landscape-owned
                    // geometry that does not render the landscape material. No current stage has
                    // one; M1 must check before trusting the number over a road network.
                    const AActor* HitActor = Hit.GetActor();
                    if (!HitActor || !HitActor->GetClass()->GetName().Contains(TEXT("Landscape"))) { continue; }
                    // NOTE: the material normalises VertexNormalWS; this is the face normal of the
                    // heightfield triangle. The two differ by the vertex-normal smoothing across a
                    // quad, and that difference is NOT known to be negligible: S07 keeps a +0.42 C
                    // residual against its landscape level under this measurement (visible-terrain
                    // pattern mean ~= 0.731 under both the old and the new push), real and
                    // repeatable, and it is UNSEPARATED between three candidates — the camera's
                    // sub-region weighting versus this grid's uniform area weighting, render
                    // (vertex, smoothed) normals versus these collision face normals, and the
                    // collision heightfield's mip (`CollisionMipLevel` > 0 would have this trace
                    // measure a SMOOTHER surface than the material renders; assumed 0, unverified).
                    LandscapeNormalCache[j * N + i]   = static_cast<FVector3f>(Hit.ImpactNormal);
                    LandscapeHitPointCache[j * N + i] = Hit.ImpactPoint;
                    ++LandscapeNormalCacheHits;
                    ZLo = FMath::Min(ZLo, static_cast<float>(Hit.ImpactPoint.Z));
                    ZHi = FMath::Max(ZHi, static_cast<float>(Hit.ImpactPoint.Z));
                    bHitLandscape = true;
                    break;
                }
                if (!bHitLandscape && Hits.Num() > 0) { ++DroppedUnderOccluder; }
            }
        }
        LandscapeNormalCacheSig = Sig;
        // The terrain moved under the visibility cache: force its re-trace.
        LandscapeSunVisCache.Reset();
        LandscapeSunVisDir = FVector::ZeroVector;
        LandscapeSunVisShadowed = 0;

        // Mechanism check: hits ~ N^2 and a Z span matching the terrain's relief means the grid
        // resolved real surface. Near-zero hits means no landscape collision under the bounds — the
        // measurement is inert and the flat form is what actually gets pushed.
        UE_LOG(LogThermalWorld, Log, TEXT("[PatternMean] landscape normal cache: %d/%d texels hit "
               "landscape; dropped_under_occluder=%d; hit Z range [%.0f, %.0f] cm (span %.0f); "
               "trace span [%.0f, %.0f] (blocking top %.0f, 10 m band, from %d actors / %d "
               "blocking prims in %.2f ms)"),
               LandscapeNormalCacheHits, N * N, DroppedUnderOccluder,
               LandscapeNormalCacheHits > 0 ? ZLo : 0.0f, LandscapeNormalCacheHits > 0 ? ZHi : 0.0f,
               LandscapeNormalCacheHits > 0 ? (ZHi - ZLo) : 0.0f, TraceZBot, TraceZTop,
               static_cast<float>(BlockingTopZ), BlockActorsConsidered, BlockPrimsMeasured,
               BlockPassMs);
    }

    if (LandscapeNormalCacheHits <= 0)
    {
        if (!bWarnedLandscapePatternMeanFallback)
        {
            bWarnedLandscapePatternMeanFallback = true;
            UE_LOG(LogThermalWorld, Warning, TEXT("[PatternMean] no texel of the %dx%d grid over "
                   "[%.0f, %.0f]..[%.0f, %.0f] hit a Landscape actor (no landscape collision under the "
                   "bounds?) — FALLING BACK to the flat form sin(elevation)=%.4f. The landscape pattern "
                   "is then only zero-mean over flat ground."),
                   N, N, BMin.X, BMin.Y, LandscapeBounds.Max.X, LandscapeBounds.Max.Y, FlatMean);
        }
        return FlatMean;
    }

    // --- The ShadowVis term -------------------------------------------------------------------
    // The material's pattern is saturate(N.Sun)*ShadowVis - Land_PatternMean, and ShadowVis is 1
    // unless the SENSOR renders the sun-POV depth map. When it does, the mean has to carry the
    // same factor or the terrain sits Land_SolarGain_C * (shadowed fraction) * (mean lit value)
    // below its level everywhere. With the sun at or below the horizon every saturate(N.Sun) is
    // ~0 anyway, so the traces are skipped rather than spent.
    const bool bSunUp = SunDir.Z > 0.02;
    const bool bUseOcclusion = bWithSunOcclusion && bSunUp
                            && (CVarLandscapePatternMeanOcclusion.GetValueOnGameThread() != 0);

    if (bUseOcclusion)
    {
        // Cached on the sun DIRECTION, keyed by ANGLE rather than by a component epsilon: a stage
        // moves the sun a handful of times per run, and 128^2 short traces is a few ms — a storm
        // only if it ran per capture. A zero cached direction (never traced / invalidated) gives
        // dot 0 and recomputes, which is what it must do.
        // NOTE: 0.1 deg of sun movement changes saturate(N.Sun) by at most sin(0.1 deg) = 0.0017,
        // so the Land_PatternMean this pass feeds moves by at most 0.0017 * 24 C of solar gain =
        // 0.04 C — a quarter of the referee's LEVEL_TOL_C 0.15, i.e. under what it can resolve.
        // The old 1.e-4 component epsilon was ~0.006 deg, 16x tighter than the measurement needs.
        // DEBT(thermal): this bounds the ERROR, not the COST, once the thermal clock RUNS. The sun
        // sweeps 360 deg / 24 h = 0.25 deg per minute of SIM time, so 0.1 deg is 24 sim-seconds —
        // at clock rate 100x, a full 16 384-trace pass every ~0.24 s of wall time. Every stage
        // today steps the sun discretely at rate 0, so the pass fires a handful of times per run
        // and this is affordable. The proper version is an incremental pass (re-trace only texels
        // near the moving shadow boundary) or a GPU readback of the sun-POV depth map the sensor
        // already renders, with a coarser grid while the clock runs; not done here.
        const double SunVisCosTol = FMath::Cos(FMath::DegreesToRadians(0.1));
        if (bRebuiltNormals || LandscapeSunVisCache.Num() != N * N
            || FVector::DotProduct(LandscapeSunVisDir, SunDir) < SunVisCosTol)
        {
            LandscapeSunVisCache.Init(1.0f, N * N);
            LandscapeSunVisShadowed = 0;

            // bTraceComplex=false here: this asks only "is anything between this point and the
            // sun", which is what the depth map answers too — no surface normal is needed, and the
            // simple hull is both cheaper and closer to what a depth rasterisation sees.
            FCollisionQueryParams OQP(FName(TEXT("LandscapeSunPatternMeanOcclusion")), /*bTraceComplex=*/false);
            // Weather volumes are region markers, not geometry — they never occlude the sun.
            for (TActorIterator<AWeatherEnvironmentVolume> It(World); It; ++It)
            {
                OQP.AddIgnoredActor(*It);
            }
            // REACH: the same NOMINAL distance the depth map sees up-sun, not one centimetre
            // less. Nominal, not exact: the two are equal at the FOCUS POINT, and the capture's
            // near plane varies by +/- 0.5*OrthoW*cos(elev) across the footprint, so a caster
            // that far outside the focus point can be seen by one and not the other.
            // RenderSunShadowDepthForView puts its capture origin SunShadowReach behind the
            // focus point along the sun, so everything within that distance casts into the RT.
            // The trace used to stop at the terrain's CEILING instead (bounds.Max.Z + 10 m),
            // which on flat ground is ~6 m of horizontal reach at a 60 deg sun — a 24 m wall's
            // 13.5 m shadow was in the rendered pixels and absent from this mean (S14 measured
            // 2.83% against a geometric 5.06%). No Z cap: a ray that leaves the terrain's
            // ceiling can still meet a wall, and the map would see that wall.
            // Ref: SunShadowReach in ThermalWorldSubsystem.h; RenderSunShadowDepthForView.
            const double Len = static_cast<double>(SunShadowReach);
            const double TStart = FPlatformTime::Seconds();
            int32 NumTraces = 0;
            int32 Penetrating = 0;

            for (int32 k = 0; k < N * N; ++k)
            {
                if (LandscapeNormalCache[k].IsNearlyZero()) { continue; }
                // Lift off the surface twice: along the texel's own normal so the heightfield
                // triangle it sits on cannot self-hit, and along the sun so a neighbouring
                // triangle sharing the edge cannot either.
                const FVector P = LandscapeHitPointCache[k]
                                + FVector(LandscapeNormalCache[k]) * 5.0
                                + SunDir * 5.0;
                FHitResult OHit;
                ++NumTraces;
                // Terrain occluding LOWER terrain counts: the depth map sees exactly that too.
                if (World->LineTraceSingleByChannel(OHit, P, P + SunDir * Len, ECC_Visibility, OQP))
                {
                    // BELT AND BRACES for the footprint defect TraceZTop above fixes at source:
                    // `bStartPenetrating` says this texel's origin is INSIDE a collision hull, so
                    // it is not visible terrain at ANY sun angle, and calling it "shadowed" is
                    // precisely what put a wall's footprint into the mean. DROP it instead — zero
                    // its normal (the mean loop already skips those) and take it out of the
                    // divisor. The removal is permanent FOR THIS CACHE SIGNATURE — correct for a
                    // static hull, since a point inside one does not become terrain when the sun
                    // moves; for a MOVABLE hull that later leaves, the texel stays dropped until
                    // the signature changes. Bounded at 1/N^2 of the mean per stuck texel, and
                    // measured 0 on every stage so far.
                    // One more texel class lands here, by design: a texel within ~5*cos(elev) cm
                    // of the shadow-SIDE face of a wall starts inside the hull after the two 5 cm
                    // lifts above and is DROPPED rather than counted shadowed. Before this guard
                    // it was counted shadowed, which was the footprint defect in miniature. The
                    // bound is ~1 texel per wall edge — under the 84-texel footprint the guard
                    // exists to keep out, and it errs toward not measuring rather than toward
                    // measuring wrong.
                    if (OHit.bStartPenetrating)
                    {
                        LandscapeNormalCache[k] = FVector3f::ZeroVector;
                        --LandscapeNormalCacheHits;
                        ++Penetrating;
                        continue;
                    }
                    LandscapeSunVisCache[k] = 0.0f;
                    ++LandscapeSunVisShadowed;
                }
            }
            LandscapeSunVisDir = SunDir;

            // The cost check the longer reach has to survive: this pass runs once per SUN
            // POSITION, so it is the rate, not the total, that would make the reach unaffordable.
            const double Elapsed = FMath::Max(FPlatformTime::Seconds() - TStart, 1.e-9);
            UE_LOG(LogThermalWorld, Log, TEXT("[PatternMean] sun-ward occlusion pass: %d/%d hit "
                   "texels shadowed (%.3f) at sunDir=(%.3f, %.3f, %.3f); %d traces of %.0f cm in "
                   "%.1f ms (%.0f traces/s); dropped_start_penetrating=%d"),
                   LandscapeSunVisShadowed, LandscapeNormalCacheHits,
                   LandscapeNormalCacheHits > 0
                       ? static_cast<float>(LandscapeSunVisShadowed) / static_cast<float>(LandscapeNormalCacheHits)
                       : 0.0f,
                   SunDir.X, SunDir.Y, SunDir.Z,
                   NumTraces, static_cast<float>(Len), Elapsed * 1000.0, NumTraces / Elapsed,
                   Penetrating);
        }

        // Every texel turned out to sit inside a hull: there is no visible terrain left to
        // average, so the flat form is the honest answer rather than a divide by zero.
        if (LandscapeNormalCacheHits <= 0) { return FlatMean; }

        bLastPatternMeanUsedOcclusion   = true;
        LastPatternMeanShadowedFraction =
            static_cast<float>(LandscapeSunVisShadowed) / static_cast<float>(LandscapeNormalCacheHits);
    }

    // Recomputed EVERY call: the sun moves, the terrain does not.
    const FVector3f SunF = static_cast<FVector3f>(SunDir);
    double Acc = 0.0;
    for (int32 k = 0; k < LandscapeNormalCache.Num(); ++k)
    {
        const FVector3f& Nrm = LandscapeNormalCache[k];
        if (Nrm.IsNearlyZero()) { continue; }   // texel with no landscape under it
        float C = FMath::Max(0.0f, FVector3f::DotProduct(Nrm, SunF));
        if (bUseOcclusion) { C *= LandscapeSunVisCache[k]; }
        Acc += static_cast<double>(C);
    }
    return static_cast<float>(Acc / static_cast<double>(LandscapeNormalCacheHits));
}

// ============================================================================
// PatternMean per MESH — the per-actor twin of the landscape mean above
// (surface-state contract §3 item 2)
// ============================================================================

namespace
{
    // The ISM/HISM instance budgets and the signature hash live in ThermalActorPatternMeanBudget.h, which
    // the console probe that measures them (rs.Thermal.ProbePatternMeanCost) includes too.
    using RsThermalPatternMean::ActorNormalMaxBinFolds;
    using RsThermalPatternMean::RsInstanceStride;
    using RsThermalPatternMean::RsSignatureStride;
    using RsThermalPatternMean::RsHashQuantised;

    /** How often ComputeActorSunPatternMean sweeps its weak-keyed caches for destroyed actors:
     *  every N calls, i.e. every N per-actor pushes. Fixed cadence rather than on-insert, so a
     *  world that stops spawning still gets its corpses collected. */
    constexpr int32 ActorNormalSweepCadence = 256;

    /** The path determinants of a mesh: its name and class, then each outer's. GetPathName is made of these alone, and
     *  so is MeshSun::IsGeneratedSubObjectMesh's answer, so two equal chains give the same path hash and the same
     *  generated test.
     *  @param Mesh  The mesh.
     *  @param Out   Set to the chain, the mesh first. */
    void RsMeshPathChain(const UStaticMesh& Mesh, TArray<TPair<FName, const UClass*>, TInlineAllocator<4>>& Out)
    {
        Out.Reset();
        for (const UObject* O = &Mesh; O; O = O->GetOuter())
        {
            Out.Emplace(O->GetFName(), O->GetClass());
        }
    }

    /** Whether the mesh's chain is still the one kept, compared in place (no copy).
     *  @param Mesh  The mesh.
     *  @param Kept  The chain kept with its signature part.
     *  @return True when every name and class is as kept and the chain has the same length. */
    bool RsMeshPathChainIs(const UStaticMesh& Mesh, const TArray<TPair<FName, const UClass*>, TInlineAllocator<4>>& Kept)
    {
        int32 i = 0;
        for (const UObject* O = &Mesh; O; O = O->GetOuter(), ++i)
        {
            if (i >= Kept.Num() || Kept[i].Key != O->GetFName() || Kept[i].Value != O->GetClass()) { return false; }
        }
        return i == Kept.Num();
    }

    /** A 64-bit hash of the raw bytes of an instanced component's instances at 0, Stride, 2*Stride, ...: the same
     *  instances the signature's quantised walk reads, in the same order.
     *  @param ISMC    The component.
     *  @param Stride  The walk's stride (>= 1).
     *  @return The hash. */
    uint64 RsSampledInstanceRawHash(const UInstancedStaticMeshComponent& ISMC, int32 Stride)
    {
        static_assert(sizeof(FInstancedStaticMeshInstanceData) == sizeof(FMatrix),
                      "an instance's bytes are its transform alone; the raw hash would read padding otherwise");
        const TArray<FInstancedStaticMeshInstanceData>& Data = ISMC.PerInstanceSMData;
        if (Stride <= 1)
        {
            return FXxHash64::HashBuffer(Data.GetData(), (uint64)Data.Num() * sizeof(FInstancedStaticMeshInstanceData)).Hash;
        }
        FXxHash64Builder B;
        for (int32 i = 0; i < Data.Num(); i += Stride)
        {
            B.Update(&Data[i], sizeof(FInstancedStaticMeshInstanceData));
        }
        return B.Finalize().Hash;
    }
}

// The signature half of ComputeActorSunPatternMean: the component set and each component's world ROTATION and SCALE.
// bReadOnly: changes nothing (no part made or marked, no log, no cost counted), so that it can run for many actors at
// once (PrepareActorSignatures), and gives up (false) where a part would have to be made.
bool UThermalWorldSubsystem::MakeActorSignature(const AActor* Actor, bool bReadOnly, FActorSignature& Out) const
{
    namespace MeshSun = RS::Thermal::MeshSun;
    // ---- Cache signature: the component set + each component's world ROTATION and SCALE --------
    // Translation is absent on purpose (see FActorNormalTable): a mesh that drives across the map
    // has the same normal distribution the whole way, and keying on position would rebuild every
    // capture for exactly the actors that move.
    uint32 Sig = 0u;
    bool bAnyStaticMesh = false;
    bool bAnySkeletal   = false;
    ON_SCOPE_EXIT { Out.Sig = Sig; Out.bAnyStaticMesh = bAnyStaticMesh; Out.bAnySkeletal = bAnySkeletal; };
    for (const UActorComponent* AC : Actor->GetComponents())
    {
        if (const USkinnedMeshComponent* Skinned = Cast<USkinnedMeshComponent>(AC))
        {
            // A HIDDEN skeletal component renders nothing, exactly like the hidden static
            // ones skipped below, so it is not part of the surface this mean is over: it
            // must neither trip the "skeletal part not measured" log (there is no dropped
            // part to warn about) nor make an actor read as skeletal-only and fall back to
            // the isotropic 0.25 when its visible geometry is all static.
            if (Skinned->IsVisible()) { bAnySkeletal = true; }
            continue;
        }
        const UStaticMeshComponent* SMC = Cast<UStaticMeshComponent>(AC);
        if (!SMC || !SMC->GetStaticMesh()) { continue; }
        // A HIDDEN component renders nothing, so it is not part of the surface whose mean this is
        // — mirroring the `!Mesh->IsVisible()` skip of the thermal sensor's resolve walk. The signature pass and the build pass
        // below must apply the SAME test, or a hidden component moves Sig without contributing
        // geometry and the table rebuilds every capture for nothing.
        if (!SMC->IsVisible()) { continue; }

        // An ISM/HISM with NO instances is the same case: it renders nothing at its component
        // transform and the build pass folds nothing for it (no instance transform to fold), so
        // it must not move Sig either. MEASURED on M1 (2026-09-26): Landscape_2
        // carries ~74 GrassInstancedStaticMeshComponents that ALL read GetInstanceCount() == 0 here
        // (where the rendered grass instances are held instead was not traced) and whose SET
        // changes as the camera moves, so the table — 2.87M SplineMeshComponent triangles
        // that never changed — was rebuilt on every capture: ~130 ms of a ~300 ms thermal capture.
        // The table built either way is the same one; only the rebuild is skipped.
        // Test: RealisticSensors.Thermal.MeshPatternMean (empty-ISM block).
        //
        // FIXME: this is also why Landscape_2's GRASS member keys take their PatternMean from the
        // landscape's SplineMeshComponents: the grass folds 0 instances CPU-side, so the actor's table
        // is the splines alone — and those are measured UNDEFORMED (the static mesh's LOD0, not the
        // spline-bent shape). The proper version measures the RENDERED grass instances: landscape
        // grass lives in the landscape proxy's grass components, filled on the render side, which this
        // CPU walk cannot see. Not fixed here — physics is frozen.
        if (const UInstancedStaticMeshComponent* EmptyIsm = Cast<UInstancedStaticMeshComponent>(SMC);
            EmptyIsm && EmptyIsm->GetInstanceCount() == 0)
        {
            continue;
        }

        // The mesh's baked LOCAL table (ADR-0038) — resolved (and cached process-wide) here too,
        // because its bin count sets the ISM stride and its identity belongs in the key: an editor
        // rebake of an edited mesh carries a new GeometryKey, so the actor rebuilds with it.
        //
        // The path hash and the resolve's answer are kept per mesh (FMeshSigPart) and asked again only when
        // something they depend on moved: the mesh's outer chain (a renamed or moved mesh), its render data's
        // derived-data key (an editor rebake: the resolver's geometry key is a hash of it) or the resolver's
        // generation (a reset of its cache). The same numbers enter the signature either way, so the table
        // is rebuilt exactly when it was; what an unchanged actor no longer pays is a path string and a resolve per
        // component per call, which were most of the cost of this call in a large world. The check itself is made
        // once per mesh per call, or per batch (FPatternMeanBatch): a mesh is shared by many components.
        const UStaticMesh* Mesh = SMC->GetStaticMesh();
        const uint32 ResolveGeneration = MeshSun::GetResolveGeneration();
        FMeshSigPart* Part = MeshSigParts.Find(Mesh);
        bool bPartHolds = Part && Part->ResolveGeneration == ResolveGeneration;
        if (bPartHolds && Part->CheckedEpoch != PatternMeanEpoch)
        {
#if WITH_EDITOR
            const FStaticMeshRenderData* RenderData = Mesh->GetRenderData();
            const FString& LiveDdcKey = RenderData ? RenderData->DerivedDataKey : FString();   // ComputeGeometryKey's input
#endif
            bPartHolds = Part->Mesh.Get() == Mesh && RsMeshPathChainIs(*Mesh, Part->Chain)
#if WITH_EDITOR
                && Part->DerivedDataKey.Equals(LiveDdcKey, ESearchCase::CaseSensitive)
#endif
                ;
            if (bPartHolds && !bReadOnly) { Part->CheckedEpoch = PatternMeanEpoch; }
        }
        if (!bPartHolds)
        {
            if (bReadOnly) { return false; }   // a part to make: the serial call makes it
            const MeshSun::FResolved Resolved = MeshSun::Resolve(Mesh);
            if (Resolved.Source == MeshSun::ESource::ExcludedByDesign)
            {
                // ADR-0038 (review A5): a GENERATED sub-object mesh (a landscape's Nanite mesh, an HLOD
                // instancing mesh) is not part of the measured surface in ANY build — skipped here AND in
                // the build pass, exactly like a hidden component. Said once per mesh per world, at Log:
                // it is by design, so it is neither an Error nor counted as unmeasured. Said when the part
                // is made, which is the first time the mesh is met.
                const FName MeshKey(*Mesh->GetPathName());
                if (!LoggedGeneratedMeshes.Contains(MeshKey))
                {
                    LoggedGeneratedMeshes.Add(MeshKey);
                    UE_LOG(LogThermalWorld, Log, TEXT("[ActorPatternMean] %s: %s — its surface is not in %s's mean."),
                           *Mesh->GetPathName(), *Resolved.Detail, *Actor->GetName());
                }
            }
            ++PatternMeanCost.SigPartsMade;
            Part = &MeshSigParts.FindOrAdd(Mesh);
            Part->Mesh = Mesh;
            Part->CheckedEpoch = PatternMeanEpoch;
            RsMeshPathChain(*Mesh, Part->Chain);
#if WITH_EDITOR
            const FStaticMeshRenderData* RenderData = Mesh->GetRenderData();
            Part->DerivedDataKey = RenderData ? RenderData->DerivedDataKey : FString();
#endif
            Part->ResolveGeneration = ResolveGeneration;
            // Mesh identity by PATH, not the short FName: two different assets both called `Cube`
            // hash identically as FNames, and two actors carrying them would share one cached table.
            Part->PathHash  = GetTypeHash(Mesh->GetPathName());
            Part->bHasTable = Resolved.Table.IsValid();
            Part->TableKey  = Part->bHasTable ? Resolved.Table->GeometryKey : 0u;
            Part->TableBins = Part->bHasTable ? Resolved.Table->BinNormals.Num() : 0;
            Part->Source    = (uint8)Resolved.Source;
        }
        if (Part->Source == (uint8)MeshSun::ESource::ExcludedByDesign) { continue; }

        const FTransform Xf = SMC->GetComponentTransform();
        const FQuat   Q = Xf.GetRotation();
        const FVector S = Xf.GetScale3D();
        Sig = HashCombine(Sig, Part->PathHash);
        Sig = HashCombine(Sig, GetTypeHash(Part->TableKey));
        Sig = HashCombine(Sig, (uint32)Part->Source);
        Sig = RsHashQuantised(Sig, Q.X); Sig = RsHashQuantised(Sig, Q.Y);
        Sig = RsHashQuantised(Sig, Q.Z); Sig = RsHashQuantised(Sig, Q.W);
        Sig = RsHashQuantised(Sig, S.X); Sig = RsHashQuantised(Sig, S.Y);
        Sig = RsHashQuantised(Sig, S.Z);

        if (const UInstancedStaticMeshComponent* ISMC = Cast<UInstancedStaticMeshComponent>(SMC))
        {
            // An ISM/HISM renders at its INSTANCE transforms, not at the component transform, so
            // the instance count and every instance pose belong in the key: adding, removing or
            // rotating one instance changes the mean. Quantised the same way as the component's
            // pose above, and translation-free for the same reason.
            const int32 NumInst = ISMC->GetInstanceCount();
            // The COUNT is hashed UNSTRIDED: adding or removing an instance must rebuild
            // the table no matter how the transforms below are sampled.
            Sig = HashCombine(Sig, (uint32)NumInst);
            // No table -> the build folds nothing for this component, so its poses cannot move
            // the table: skip the walk rather than hash 50k poses of an unmeasured field.
            if (Part->bHasTable)
            {
                // The TRANSFORMS are hashed at the SAME stride the build folds them at
                // (RsInstanceStride) — hashing all 50k poses of a field the build measures
                // every 30th instance of would put the walk this budget exists to bound back on
                // every capture. See RsInstanceStride for what that does not detect.
                int64 SigTotalFolds = 0;
                const int32 SigStride = RsSignatureStride(NumInst, RsInstanceStride(
                    NumInst, Part->TableBins, SigTotalFolds));
                // The sampled poses fold into a part of their own (from seed 0), kept per component with a hash of
                // the raw bytes of those same instances (FInstanceSigPart): bytes as they were, poses as they were,
                // and the quantised walk below, the cost of this call in a world of instanced meshes, is not
                // repeated. The part enters the signature where the walk's values did; the table is rebuilt when
                // a quantised pose moves, as before.
                const uint64 RawHash = RsSampledInstanceRawHash(*ISMC, SigStride);
                const FInstanceSigPart* Kept = InstanceSigParts.Find(ISMC);
                const bool bInstHolds = Kept && Kept->NumInst == NumInst && Kept->Stride == SigStride && Kept->RawHash == RawHash;
                if (!bInstHolds && bReadOnly) { return false; }   // a part to make: the serial call makes it
                const FInstanceSigPart* InstUsed = Kept;
                if (!bInstHolds)
                {
                    FInstanceSigPart& Inst = InstanceSigParts.FindOrAdd(ISMC);
                    ++PatternMeanCost.SigPartsMade;
                    uint32 InstSig = 0u;
                    for (int32 i = 0; i < NumInst; i += SigStride)
                    {
                        FTransform IT;
                        // LOCAL space is enough for the signature: the component's own rotation/scale is
                        // hashed separately above, and world space would cost an FTransform multiply per
                        // instance per capture for no extra change signal.
                        if (!ISMC->GetInstanceTransform(i, IT, /*bWorldSpace*/ false)) { continue; }
                        const FQuat   IQ = IT.GetRotation();
                        const FVector IS = IT.GetScale3D();
                        InstSig = RsHashQuantised(InstSig, IQ.X); InstSig = RsHashQuantised(InstSig, IQ.Y);
                        InstSig = RsHashQuantised(InstSig, IQ.Z); InstSig = RsHashQuantised(InstSig, IQ.W);
                        InstSig = RsHashQuantised(InstSig, IS.X); InstSig = RsHashQuantised(InstSig, IS.Y);
                        InstSig = RsHashQuantised(InstSig, IS.Z);
                    }
                    Inst.Component = ISMC;
                    Inst.NumInst = NumInst;
                    Inst.Stride  = SigStride;
                    Inst.RawHash = RawHash;
                    Inst.InstSig = InstSig;
                    InstUsed = &Inst;
                }
                Sig = HashCombine(Sig, InstUsed->InstSig);
            }
            // Zero instances render nothing at all — not a measurable surface.
            bAnyStaticMesh |= (NumInst > 0);
        }
        else
        {
            bAnyStaticMesh = true;
        }
    }
    return true;
}

void UThermalWorldSubsystem::PrepareActorSignatures(TConstArrayView<const AActor*> Actors) const
{
    if (PatternMeanBatchDepth == 0) { return; }   // the results live for a batch only
    TRACE_CPUPROFILER_EVENT_SCOPE(Thermal_PrepareActorSignatures);
    const double Start = FPlatformTime::Seconds();
    TArray<FActorSignature> Made;
    Made.SetNum(Actors.Num());
    TArray<uint8> bMade;
    bMade.SetNumZeroed(Actors.Num());
    // NOTE: read-only on every thread: nothing in a batch changes a component, an instance or a mesh, the game
    // thread waits here, and MakeActorSignature(bReadOnly) writes nothing but its own result.
    ParallelFor(Actors.Num(), [this, Actors, &Made, &bMade](int32 i)
    {
        if (Actors[i]) { bMade[i] = MakeActorSignature(Actors[i], /*bReadOnly*/ true, Made[i]) ? 1 : 0; }
    });
    for (int32 i = 0; i < Actors.Num(); ++i)
    {
        if (bMade[i]) { BatchActorSignatures.Add(Actors[i], Made[i]); }
    }
    // Counted with the calls it serves: pm_ms is what the sun share costs, wherever it is spent.
    PatternMeanCost.WallMs += (FPlatformTime::Seconds() - Start) * 1000.0;
}

float UThermalWorldSubsystem::ComputeActorSunPatternMean(const AActor* Actor,
                                                         const FVector& SunDirToward,
                                                         bool* bOutMeasured,
                                                         float* OutTotalArea_cm2) const
{
    namespace MeshSun = RS::Thermal::MeshSun;

    // NOTE: cost accounting (ConsumePatternMeanCost) — wall time of every call, however it returns.
    TRACE_CPUPROFILER_EVENT_SCOPE(Thermal_ActorSunPatternMean);
    struct FCostScope
    {
        FPatternMeanCost& Cost; const double Start = FPlatformTime::Seconds();
        explicit FCostScope(FPatternMeanCost& In) : Cost(In) { ++Cost.Calls; }
        ~FCostScope() { Cost.WallMs += (FPlatformTime::Seconds() - Start) * 1000.0; }
    } CostScope(PatternMeanCost);

    // The area is 0 on EVERY fallback, so a caller that weights by it (the shared-key mean,
    // ADR-0027) drops an unmeasurable member out of the average rather than averaging the
    // isotropic 0.25 in at some arbitrary weight.
    if (OutTotalArea_cm2) { *OutTotalArea_cm2 = 0.0f; }
    auto Fallback = [bOutMeasured]() -> float
    {
        if (bOutMeasured) { *bOutMeasured = false; }
        return RS::Thermal::IsotropicPatternMean;
    };

    // Sweep both weak-keyed caches on a FIXED CADENCE — every ActorNormalSweepCadence calls, i.e.
    // roughly every 256 per-actor pushes, ~8 captures of a 32-binding sensor. Cadence rather than
    // "when a new actor is added": a level that spawns its actors once and then destroys them
    // never inserts again, so an add-triggered sweep would hold every corpse's table AND its
    // skeletal log latch for the world's lifetime. Both maps key on the same weak pointer, so one
    // pass prunes both.
    if ((++ActorNormalSweepCounter % static_cast<uint32>(ActorNormalSweepCadence)) == 0u)
    {
        for (auto It = ActorNormalTables.CreateIterator(); It; ++It)
        {
            if (!It.Key().IsValid()) { It.RemoveCurrent(); }
        }
        for (auto It = LoggedSkeletalActors.CreateIterator(); It; ++It)
        {
            if (!It->IsValid()) { It.RemoveCurrent(); }
        }
        for (auto It = MeshSigParts.CreateIterator(); It; ++It)
        {
            if (!It.Value().Mesh.IsValid()) { It.RemoveCurrent(); }
        }
        for (auto It = InstanceSigParts.CreateIterator(); It; ++It)
        {
            if (!It.Value().Component.IsValid()) { It.RemoveCurrent(); }
        }
    }

    if (!Actor) { return Fallback(); }
    if (PatternMeanBatchDepth == 0) { ++PatternMeanEpoch; }   // outside a batch every call checks every mesh part

    // The signature: made here, or taken from the batch's parallel pass (PrepareActorSignatures), which made it
    // from the same inputs by the same code.
    FActorSignature Signature;
    if (const FActorSignature* Prepared = (PatternMeanBatchDepth > 0) ? BatchActorSignatures.Find(Actor) : nullptr)
    {
        Signature = *Prepared;
    }
    else
    {
        MakeActorSignature(Actor, /*bReadOnly*/ false, Signature);
    }
    const uint32 Sig = Signature.Sig;
    const bool bAnyStaticMesh = Signature.bAnyStaticMesh;
    const bool bAnySkeletal   = Signature.bAnySkeletal;

    // A skeletal component is never measured. Say so ONCE per actor, at Log — in BOTH shapes,
    // because the mixed case (static geometry present, skeletal geometry dropped) returns
    // bMeasured=TRUE and would otherwise hide the dropped part behind a real measurement.
    if (bAnySkeletal && !LoggedSkeletalActors.Contains(Actor))
    {
        LoggedSkeletalActors.Add(Actor);
        if (bAnyStaticMesh)
        {
            UE_LOG(LogThermalWorld, Log,
                TEXT("[ActorPatternMean] skeletal part of %s not measured — the mean below is over "
                     "its static-mesh geometry ONLY (a body is near-isotropic; reference-pose "
                     "measurement is a later refinement)."), *Actor->GetName());
        }
        else
        {
            UE_LOG(LogThermalWorld, Log,
                TEXT("[ActorPatternMean] %s: isotropic 0.25 kept — skeletal (no static-mesh "
                     "geometry to measure)."), *Actor->GetName());
        }
    }

    if (!bAnyStaticMesh)
    {
        // Skeletal-only actors (S09/S10 bodies): kept isotropic, already said above. A body is
        // near-isotropic, so 0.25 is a defensible number rather than an accident — but it is a
        // FALLBACK, and the log is what makes it distinguishable from a measurement.
        return Fallback();
    }

    FActorNormalTable* Table = ActorNormalTables.Find(Actor);
    if (!Table || Table->Sig != Sig)
    {
        if (!Table)
        {
            Table = &ActorNormalTables.Add(Actor);
        }

        *Table = FActorNormalTable();
        Table->Sig = Sig;
        ++PatternMeanCost.Rebuilds;

        // Fold every rendered transform's copy of its mesh's baked LOCAL bins into the fixed
        // 1024-bin world grid (ADR-0038 decision 2), then compact to the occupied bins.
        MeshSun::FBinAccumulator Acc;
        int32 NumFolds = 0;
        for (const UActorComponent* AC : Actor->GetComponents())
        {
            const UStaticMeshComponent* SMC = Cast<UStaticMeshComponent>(AC);
            if (!SMC) { continue; }
            const UStaticMesh* Mesh = SMC->GetStaticMesh();
            if (!Mesh) { continue; }
            if (!SMC->IsVisible()) { continue; }   // same test as the signature pass above
            const UInstancedStaticMeshComponent* ISMC = Cast<UInstancedStaticMeshComponent>(SMC);
            if (ISMC && ISMC->GetInstanceCount() == 0) { continue; }   // ...and this one

            const MeshSun::FResolved Resolved = MeshSun::Resolve(Mesh);
            if (Resolved.Source == MeshSun::ESource::ExcludedByDesign) { continue; }   // as in the signature pass
            if (!Resolved.Table.IsValid())
            {
                // ADR-0038 decision 3: never silent. THIS mesh drops out of the surface; the rest of
                // the actor is still measured. Once per mesh per world, and counted into every
                // thermal frame's metadata (`pattern_mean_unmeasured_meshes`).
                const FName MeshKey(*Mesh->GetPathName());
                if (!UnmeasuredPatternMeanMeshes.Contains(MeshKey))
                {
                    UnmeasuredPatternMeanMeshes.Add(MeshKey);
                    if (Resolved.Source == MeshSun::ESource::BuildFailed)
                    {
                        UE_LOG(LogThermalWorld, Warning,
                            TEXT("[ActorPatternMean] %s: %s — its surface is NOT in the measured mean "
                                 "(isotropic 0.25 if nothing else is)."),
                            *Mesh->GetPathName(), *Resolved.Detail);
                    }
                    else
                    {
                        UE_LOG(LogThermalWorld, Error,
                            TEXT("[ActorPatternMean] %s: %s in %s — its surface is NOT in the measured "
                                 "mean (isotropic 0.25 if nothing else is). Bake it before cooking: "
                                 "rs.Thermal.BakeMeshSunTables <maps> or -run=RsBakeMeshSunTables "
                                 "-Maps=... (tools/package/package.sh does). A mesh no map places — one "
                                 "only a SPAWNED actor uses — is named with -Assets=<mesh|Blueprint|folder/> "
                                 "(ADR-0038)."),
                            *Mesh->GetPathName(), *Resolved.Detail,
                            *MeshSun::GetConfiguredLibraryPath().ToString());
                    }
                }
                continue;
            }
            const FRsMeshSunTable& Local = *Resolved.Table;

            // The transforms this component actually RENDERS at. A plain UStaticMeshComponent has
            // exactly one — its own. An ISM/HISM has ONE PER INSTANCE and renders nothing at the
            // component transform, so folding only that would measure a pose no instance is in and
            // hand it to all of them. M1's Mediterranean scene is instanced foliage nearly
            // throughout (every tree and rock), which is why this is not a corner case.
            if (ISMC)
            {
                const int32 NumInst = ISMC->GetInstanceCount();
                // COST BOUND: at most ActorNormalMaxBinFolds (4,000,000) bin folds per component.
                // Past that the instances are strided UNIFORMLY and the result is an APPROXIMATION
                // over the sampled subset, not the exact area mean. Logged once per component so a
                // stage log carries the approximation rather than hiding it.
                int64 TotalFolds = 0;
                const int32 Stride = RsInstanceStride(NumInst, Local.BinNormals.Num(), TotalFolds);
                if (Stride > 1)
                {
                    const FName StrideKey(*ISMC->GetPathName());
                    if (!LoggedInstanceStrideComponents.Contains(StrideKey))
                    {
                        LoggedInstanceStrideComponents.Add(StrideKey);
                        UE_LOG(LogThermalWorld, Log,
                            TEXT("[ActorPatternMean] %s: %d instances x %d baked bins = %lld > %d — "
                                 "measuring every %d-th instance. The mean is an approximation over "
                                 "that subset."),
                            *ISMC->GetPathName(), NumInst, Local.BinNormals.Num(), TotalFolds,
                            ActorNormalMaxBinFolds, Stride);
                    }
                }
                for (int32 Inst = 0; Inst < NumInst; Inst += Stride)
                {
                    FTransform IT;
                    if (ISMC->GetInstanceTransform(Inst, IT, /*bWorldSpace*/ true))
                    {
                        MeshSun::FoldTransformed(Local, IT, Acc);
                        ++NumFolds;
                    }
                }
            }
            else
            {
                MeshSun::FoldTransformed(Local, SMC->GetComponentTransform(), Acc);
                ++NumFolds;
            }
        }

        // Compact to the occupied bins — each the AREA-WEIGHTED MEAN direction of what landed in
        // it, renormalised, not the cell centre (see FActorNormalTable, and the Jensen-bias note on
        // MeshSun::FBinAccumulator::Compact).
        Acc.Compact(Table->BinNormals, Table->BinAreas, Table->TotalArea);
        Table->bMeasured = (Table->TotalArea > 0.0f) && (Table->BinNormals.Num() > 0);

        UE_LOG(LogThermalWorld, Verbose,
            TEXT("[ActorPatternMean] %s: built table — %d transform folds, %d bins, total area %.1f cm^2."),
            *Actor->GetName(), NumFolds, Table->BinNormals.Num(), Table->TotalArea);
    }

    if (!Table->bMeasured) { return Fallback(); }

    // Per capture: <= 1024 dots. ShadowVis is 1 here — see the header's point 1.
    const double Mean = MeshSun::MeanOver(Table->BinNormals, Table->BinAreas, Table->TotalArea, SunDirToward);

    if (bOutMeasured) { *bOutMeasured = true; }
    if (OutTotalArea_cm2) { *OutTotalArea_cm2 = Table->TotalArea; }
    return (float)Mean;
}

// ============================================================================
// LEVEL SHAPE: `m` per key, and the membership the shared keys are a mean OVER
// (ADR-0027)
// ============================================================================

bool UThermalWorldSubsystem::FindLandscapeBounds(FBox& OutBounds) const
{
    // MOVED here from ThermalSensor.cpp's anonymous namespace (ADR-0027): the landscape LEVEL's
    // shape factor is WORLD state, so the scan that defines "where the landscape is" must be
    // reachable with no sensor in the world. UThermalSensor now calls this one, so the level's
    // trace and the sensor's env-field rectangle still come from a single definition and cannot
    // describe different terrain.
    //
    // Found by CLASS NAME so this module keeps no Landscape-module dependency — the same idiom
    // ComputeLandscapeSunPatternMean's occluder pass uses.
    const UWorld* World = GetWorld();
    if (!World) { return false; }
    OutBounds.Init();
    bool bFound = false;
    for (TActorIterator<AActor> It(const_cast<UWorld*>(World)); It; ++It)
    {
        const AActor* A = *It;
        if (!A || !A->GetClass()->GetName().Contains(TEXT("Landscape"))) { continue; }
        const FBox B = A->GetComponentsBoundingBox(/*bNonColliding=*/true);
        if (B.IsValid)
        {
            OutBounds += B;
            bFound = true;
        }
    }
    return bFound;
}

float UThermalWorldSubsystem::ComputeLevelSolarShapeFactor(const FThermalLevelKey& Key,
                                                           bool* bOutMeasured) const
{
    auto Report = [bOutMeasured](float M, bool bMeasured) -> float
    {
        if (bOutMeasured) { *bOutMeasured = bMeasured; }
        return M;
    };

    // The FLAT form, and the fallback for every key with no body to ask: the mean incidence
    // of a face-up plane is the sun direction's Z. Paired with GetSolarAtmosphericFactor this
    // reproduces the pre-ADR-0027 `sin(elev)^k` EXACTLY, so a key that falls back here does not
    // move at all — which is what makes the fallback safe to take (and why it must still be
    // REPORTED: a flat number that happens to be right is indistinguishable from a measurement).
    const UThermalObjectComponent* Sun = FindDirectionalSource();
    if (!Sun) { return Report(0.0f, false); }   // night / no source: the whole term is 0 anyway
    const FVector SunDirToward = Sun->GetEffectiveDirectionOrPosition().GetSafeNormal();
    const float   FlatM        = FMath::Max(0.0f, (float)SunDirToward.Z);

    // ---- The AMBIENT key: flat BY DESIGN, not by accident (ADR-0027 decision 2) --------------
    // MakeAmbientKey() is the Class scope at ClassId 0, the stencil-0 "unlabeled" slot (whose level, in
    // StencilClass mode with a ClassID-0 palette entry, carries that entry's material — the NOTE in
    // UThermalSensor::BuildAmbientFallbackMID). Tested FIRST, before the cache, because
    // it is a constant-time answer that must never depend on anything else.
    //
    // DEBT(perf): the ambient key COULD mint member levels like any other class key, and does not.
    // Its members are every untagged mesh in the world, because ResolveMIDForMesh falls through to
    // the ambient MID for all of them — on M1's Mediterranean scene that is instanced foliage
    // nearly throughout, and each member would cost a per-actor normal table folded over up to
    // ActorNormalMaxBinFolds (4,000,000) baked bins per component, plus a level and a MID EACH
    // since 2b. The proper version is a member CAP: mint member keys for the N largest-area
    // members and say so in the provenance. Pay it when a checklist item needs the ambient key's
    // absolute; nothing does today (S07's check B asserts the rocks are NOT on the ambient path).
    if (Key.Scope == EThermalLevelScope::Class && Key.ClassId == 0)
    {
        return Report(FlatM, false);
    }

    // ---- Cache signature: the SUN. That is the whole of it since ADR-0027 2b ------------------
    // EVERY kind is cached, not just the per-actor ones. AdvanceLevels resolves every key every
    // tick, and the landscape's answer costs a full actor walk (FindLandscapeBounds) plus a
    // 16 384-texel terrain mean, while an ActorOverride's or a MEMBER's costs another full actor
    // walk per key. Cached, those become a signature compare — which is what the call site always
    // claimed and, before the cache existed, was not.
    //
    // The membership half of the signature went with decision 2b: a member owns its own key now, so
    // no key's `m` is a reduction over a set that can change under it. An actor that becomes
    // measurable, or stops being so, clears its entry through NoteActorMeasurability.
    uint32 Sig = 0u;
    Sig = RsHashQuantised(Sig, SunDirToward.X);
    Sig = RsHashQuantised(Sig, SunDirToward.Y);
    Sig = RsHashQuantised(Sig, SunDirToward.Z);

    if (const FLevelShapeCache* Cached = LevelShapeCache.Find(Key))
    {
        if (Cached->bValid && Cached->Sig == Sig)
        {
            return Report(Cached->Mean, Cached->bMeasured);
        }
    }

    FLevelShapeCache& Entry = LevelShapeCache.FindOrAdd(Key);
    Entry.Sig    = Sig;
    Entry.bValid = true;

    switch (Key.Scope)
    {
    case EThermalLevelScope::Landscape:
    {
        // The measured terrain mean, INCLUDING the shadowed fraction when the world's occlusion
        // trace is on. Occlusion is asked for unconditionally here and the WORLD cvar
        // `rs.Thermal.LandscapePatternMeanOcclusion` (default on) decides, deliberately NOT a
        // sensor's `bThermalUsesSunShadowDepthMap`: the level is world state and may not depend on
        // which sensor happens to be rendering, or on whether any is.
        //
        // CONSEQUENCE, stated rather than hidden (ADR-0027 decision 2, landscape): a sensor that
        // renders WITHOUT the sun depth map pushes the UNSHADOWED pattern mean, so its terrain
        // pixels sit above this level by `Land_SolarGain_C · (E[sat] − E[sat·vis])`. S07 is that
        // sensor today, and the gap is MEASURED at +0.0184 in `m` at 14:00 — both means are printed
        // in ThermalSensor's `Land_PatternMean=` push line so a log carries it.
        //
        // The bounds come from this subsystem's own scan, so the level does not depend on a sensor
        // having pushed first. BOUNDS ARE ONLY RE-SCANNED ON A CACHE MISS — the signature is the
        // sun, so a landscape that moves or resizes without the sun moving is not noticed until
        // something invalidates the cache. That is the deliberate trade: a per-tick actor walk to
        // catch a terrain edit nothing else supports.
        FBox Bounds(ForceInit);
        if (!FindLandscapeBounds(Bounds) || !Bounds.IsValid)
        {
            Entry.Mean = FlatM; Entry.bMeasured = false;
            return Report(Entry.Mean, Entry.bMeasured);   // no terrain: the flat sheet, and say so
        }
        const float M = ComputeLandscapeSunPatternMean(Bounds, SunDirToward,
                                                       /*bWithSunOcclusion=*/true);
        // Measured iff a texel of the grid actually hit terrain. NOT "M differs from flat": a
        // genuinely FLAT landscape measures back to sin(elev) exactly (S14's plane invariant), and
        // that is a measurement, while the zero-hit fallback returns the same number and is not.
        Entry.Mean = M; Entry.bMeasured = (LandscapeNormalCacheHits > 0);
        return Report(Entry.Mean, Entry.bMeasured);
    }

    case EThermalLevelScope::ActorOverride:
    case EThermalLevelScope::Class:
    case EThermalLevelScope::Type:
        break;   // the per-actor kinds and the pooled shared keys — handled below

    default:
        Entry.Mean = FlatM; Entry.bMeasured = false;
        return Report(Entry.Mean, Entry.bMeasured);
    }

    // ---- The ONE actor this key names, if it names one (ADR-0027 decision 2 / 2b) -------------
    // Two kinds arrive here and they resolve identically, which is the point of 2b:
    //   * ActorOverride — the actor is `Key.Name` (RS_Name: else the cook-stable FName, ADR-0024).
    //   * Class / Type with a non-None `Key.Actor` — a MEMBER key, whose actor is `Key.Actor`,
    //     named by the SAME rule. The pooled Class/Type key (Actor == NAME_None) names no actor
    //     and falls flat below: it is the level of what draws through the pooled MID, which has no
    //     actor (a world packed by FastGeo), is a terrain, or is a bound actor's typed slot.
    // The lookup is O(actors), so the resolved actor is kept ON the cache entry: without that,
    // every such key walked the whole world every tick.
    const FName ActorKeyName = (Key.Scope == EThermalLevelScope::ActorOverride) ? Key.Name : Key.Actor;
    if (ActorKeyName.IsNone())
    {
        Entry.Mean = FlatM; Entry.bMeasured = false;
        return Report(Entry.Mean, Entry.bMeasured);
    }

    AActor* Owner = Entry.ResolvedActor.Get();
    if (!Owner)
    {
        Owner = RS::Thermal::FindActorByKeyName(GetWorld(), ActorKeyName);
        Entry.ResolvedActor = Owner;
    }
    if (!Owner)
    {
        // Ordinary lifecycle: the actor was destroyed or streamed out and the sweep has not run
        // yet (or the key is pinned and deliberately outlives its actor). Flat, and said so.
        Entry.Mean = FlatM; Entry.bMeasured = false;
        return Report(Entry.Mean, Entry.bMeasured);
    }

    bool bMeas = false;
    Entry.Mean      = ComputeActorSunPatternMean(Owner, SunDirToward, &bMeas);
    Entry.bMeasured = bMeas;

    // An actor that cannot be measured (skeletal, no baked sun table) keeps the isotropic 0.25 that
    // ComputeActorSunPatternMean gave, reported unmeasured, on a member key as on an ActorOverride one
    // (ADR-0027 2b, amended 2026-12-24): its pattern subtracts the same number, so level and pattern
    // stay one pair whichever way the actor took its values.
    return Report(Entry.Mean, Entry.bMeasured);
}

void UThermalWorldSubsystem::NoteActorMeasurability(const FThermalLevelKey& Key, const AActor& Actor,
                                                    bool bMeasured) const
{
    FLevelShapeCache* Entry = LevelShapeCache.Find(Key);
    // Only the entry of THIS actor: two actors that carry one RS_Name share one key, and the one the key did not
    // resolve to must not clear it at every capture. A changed MEAN is no reason (a body turning in place): the
    // sun-only signature's stated lag, see FLevelShapeCache.
    if (Entry && Entry->bValid && Entry->bMeasured != bMeasured && Entry->ResolvedActor.Get() == &Actor)
    {
        Entry->bValid = false;
    }
}

// ============================================================================
// Sun-POV depth shadow-map for cast shadows (ADR-0014, S09 slice-2)
// ============================================================================

bool UThermalWorldSubsystem::EnsureSunShadowCapture()
{
    if (SunShadowCapture) { return true; }

    UWorld* World = GetWorld();
    if (!World) { return false; }

    // Shared RT asset: the capture writes it, the thermal material samples it.
    // Created by ue_build_material.py at SunShadowRTPath.
    UTextureRenderTarget2D* RT = LoadObject<UTextureRenderTarget2D>(nullptr, SunShadowRTPath);
    if (!RT)
    {
        UE_LOG(LogThermalWorld, Warning,
            TEXT("SunShadow: RT asset '%s' not found — run ue_build_material.py to create it. "
                 "Cast shadows disabled this run."), SunShadowRTPath);
        return false;
    }

    // Hidden host actor + capture component, owned for the world's lifetime.
    FActorSpawnParameters Params;
    Params.ObjectFlags |= RF_Transient;
    SunShadowHostActor = World->SpawnActor<AActor>(AActor::StaticClass(), Params);
    if (!SunShadowHostActor) { return false; }
    SunShadowHostActor->SetActorHiddenInGame(true);

    SunShadowCapture = NewObject<USceneCaptureComponent2D>(
        SunShadowHostActor, TEXT("RS_SunShadowDepthCapture"));
    SunShadowHostActor->SetRootComponent(SunShadowCapture);
    SunShadowCapture->RegisterComponent();

    // Depth-only, orthographic, render on demand (we call CaptureScene() ourselves
    // right before the thermal capture). SCS_SceneDepth → linear distance (UU) from
    // the capture along view. Captures all opaque+masked geometry by default
    // (empty ShowOnly == everything); translucent self-excludes (no depth write).
    SunShadowCapture->ProjectionType     = ECameraProjectionMode::Orthographic;
    SunShadowCapture->CaptureSource      = ESceneCaptureSource::SCS_SceneDepth;
    SunShadowCapture->bCaptureEveryFrame = false;
    SunShadowCapture->bCaptureOnMovement = false;
    SunShadowCapture->TextureTarget      = RT;
    return true;
}

FVector UThermalWorldSubsystem::FindSunShadowFocus(const USceneCaptureComponent2D* SensorView) const
{
    // --- Footprint fit -------------------------------------------------------
    // Focus the shadow ortho on the ground point the sensor is looking at.
    // DEBT(feature): slice-2 ships a pragmatic fit — fixed square extent centered
    // on that focus point. Precise frustum-corner-to-ground fit (tighter texels for
    // a narrow-FOV sensor) is the documented refinement (ADR-0014 "fit-to-frustum");
    // validate the basic version in-editor against the read-back gate first.
    const FVector SensorLoc = SensorView ? SensorView->GetComponentLocation() : FVector::ZeroVector;
    const FVector SensorFwd = SensorView ? SensorView->GetForwardVector()     : FVector(0, 0, -1);

    FVector FocusPoint = SensorLoc + SensorFwd * 5000.0f;
    if (const UWorld* const World = GetWorld())
    {
        FHitResult Hit;
        FCollisionQueryParams QP(TEXT("SunShadowFocus"), /*bTraceComplex=*/true);
        if (World->LineTraceSingleByChannel(Hit, SensorLoc, SensorLoc + SensorFwd * 1.0e6f,
                                            ECC_Visibility, QP))
        {
            FocusPoint = Hit.ImpactPoint;
        }
    }
    return FocusPoint;
}

bool UThermalWorldSubsystem::RenderSunDepth(const FVector& SunToward, const FVector& Focus, UTextureRenderTarget2D* Into,
    const TArray<TWeakObjectPtr<UPrimitiveComponent>>& Hidden, const TFunction<void(FEngineShowFlags&)>& AdjustShowFlags,
    FVector& OutRight, FVector& OutUp, FVector& OutForward)
{
    if (!EnsureSunShadowCapture()) { return false; }

    // --- Aim the capture: look from the sun toward the scene ------------------
    // NOTE: straight down (the rain cover) has no azimuth; FVector::Rotation then answers yaw 0, so the picture's right is world Y and
    // its up world X. Read back below like any other, they agree with the render. Test: RealisticSensors.Thermal.RainCover.Axes.
    const FVector Forward = -SunToward;                    // view dir == light travel dir
    SunShadowCapture->SetWorldLocationAndRotation(Focus - Forward * SunShadowReach, Forward.Rotation());
    SunShadowCapture->OrthoWidth = SunShadowOrthoWidth;

    // Read the capture's ACTUAL axes back (so the material basis matches the
    // rendered image exactly — don't recompute right/up by hand).
    OutRight   = SunShadowCapture->GetRightVector();
    OutUp      = SunShadowCapture->GetUpVector();
    OutForward = SunShadowCapture->GetForwardVector();

    // --- Render the depth RT (synchronous; ordered before the thermal capture) -
    UTextureRenderTarget2D* const Own = SunShadowCapture->TextureTarget;
    const FEngineShowFlags OwnFlags = SunShadowCapture->ShowFlags;
    if (Into) { SunShadowCapture->TextureTarget = Into; }
    SunShadowCapture->HiddenComponents = Hidden;
    if (AdjustShowFlags) { AdjustShowFlags(SunShadowCapture->ShowFlags); }
    SunShadowCapture->CaptureScene();
    SunShadowCapture->ShowFlags = OwnFlags;
    SunShadowCapture->HiddenComponents.Reset();
    SunShadowCapture->TextureTarget = Own;
    return true;
}

namespace
{
    /** Take a sensor off a list of those that share the maps, and with it any that is gone. */
    void RemoveUser(TArray<TWeakObjectPtr<const USceneCaptureComponent2D>>& Users, const USceneCaptureComponent2D& Sensor)
    {
        Users.RemoveAll([&Sensor](const TWeakObjectPtr<const USceneCaptureComponent2D>& U)
        {
            return !U.IsValid() || U.Get() == &Sensor;
        });
    }
}

URsThermalShadowHistory* UThermalWorldSubsystem::JoinShadowHistory(const USceneCaptureComponent2D& Sensor)
{
    if (!ShadowHistory) { ShadowHistory = NewObject<URsThermalShadowHistory>(this); }
    ShadowHistory->Users.AddUnique(&Sensor);
    return ShadowHistory;
}

void UThermalWorldSubsystem::LeaveShadowHistory(const USceneCaptureComponent2D& Sensor)
{
    if (!ShadowHistory) { return; }
    RemoveUser(ShadowHistory->Users, Sensor);
    if (ShadowHistory->Users.Num() == 0) { ShadowHistory->ForgetSuns(); }
    ReleaseShadowHistoryIfUnused();
}

URsThermalShadowHistory* UThermalWorldSubsystem::JoinRainCover(const USceneCaptureComponent2D& Sensor)
{
    if (!ShadowHistory) { ShadowHistory = NewObject<URsThermalShadowHistory>(this); }
    ShadowHistory->RainUsers.AddUnique(&Sensor);
    return ShadowHistory;
}

void UThermalWorldSubsystem::LeaveRainCover(const USceneCaptureComponent2D& Sensor)
{
    if (!ShadowHistory) { return; }
    RemoveUser(ShadowHistory->RainUsers, Sensor);
    if (ShadowHistory->RainUsers.Num() == 0) { ShadowHistory->ForgetCover(); }
    ReleaseShadowHistoryIfUnused();
}

void UThermalWorldSubsystem::ReleaseShadowHistoryIfUnused()
{
    if (ShadowHistory->Users.Num() > 0 || ShadowHistory->RainUsers.Num() > 0) { return; }
    ShadowHistory->Release();
    ShadowHistory = nullptr;
}

void UThermalWorldSubsystem::RenderSunShadowDepthForView(const USceneCaptureComponent2D* SensorView,
                                                         UMaterialParameterCollection* MPC,
                                                         const TFunction<void(FEngineShowFlags&)>& AdjustShowFlags)
{
    if (!MPC) { return; }
    UWorld* World = GetWorld();
    if (!World) { return; }
    UMaterialParameterCollectionInstance* MPCInst = World->GetParameterCollectionInstance(MPC);
    if (!MPCInst) { return; }

    // Default OFF → the thermal material reads Vis = 1 (fully lit). Flipped to 1
    // only after a successful render below.
    auto Disable = [&]() { MPCInst->SetScalarParameterValue(TEXT("SunShadow_Enabled"), 0.0f); };

    UThermalObjectComponent* Sun = FindDirectionalSource();
    if (!Sun) { UE_LOG(LogThermalWorld, Warning, TEXT("SunShadow: no directional sun → disabled")); Disable(); return; }
    const FVector SunDir = Sun->GetEffectiveDirectionOrPosition().GetSafeNormal();  // unit TOWARD sun
    if (SunDir.Z <= 0.01f)
    {
        UE_LOG(LogThermalWorld, Verbose, TEXT("SunShadow: sun below horizon (Z=%.3f) → disabled"), SunDir.Z);
        Disable(); return;
    }

    const FVector FocusPoint = FindSunShadowFocus(SensorView);
    FVector Right, Up, Fwd;
    if (!RenderSunDepth(SunDir, FocusPoint, nullptr, {}, AdjustShowFlags, Right, Up, Fwd)) { Disable(); return; }

    // Footprint and reach live on the class (SunShadowOrthoWidth / SunShadowReach) because
    // ComputeLandscapeSunPatternMean's sun-ward occlusion trace must reach exactly as far as
    // this capture sees, or the CPU mean and the rendered shadow disagree by construction.
    // Ref: ComputeLandscapeSunPatternMean's occlusion pass; ThermalWorldSubsystem.h.
    const float OrthoW = SunShadowOrthoWidth;
    const float BackDist = SunShadowReach;                 // half-footprint + height margin
    const int32 RTRes  = (SunShadowCapture->TextureTarget) ? SunShadowCapture->TextureTarget->SizeX : 2048;
    const float TexelWorld = OrthoW / static_cast<float>(FMath::Max(RTRes, 1));

    // --- Push world→shadow basis to the MPC (capture-relative for LWC) -------
    // Material recovers, per ground pixel:
    //   rel    = worldPos - Center
    //   u      = dot(rel, Right) / OrthoW + 0.5
    //   v      = dot(rel, Up)    / OrthoW + 0.5     (DEBT: in-material Y-flip to match RT)
    //   myDist = dot(rel, Fwd)   + BackDist          (distance from capture origin along sun)
    //   lit    = myDist <= sampledSceneDepth + depthBias
    const FVector C = FocusPoint;   // the LWC origin subtracted in-material
    MPCInst->SetVectorParameterValue(TEXT("SunShadow_Center"),  FLinearColor(C.X, C.Y, C.Z, 1.0f));
    MPCInst->SetVectorParameterValue(TEXT("SunShadow_Right"),   FLinearColor(Right.X, Right.Y, Right.Z, 0.0f));
    MPCInst->SetVectorParameterValue(TEXT("SunShadow_Up"),      FLinearColor(Up.X, Up.Y, Up.Z, 0.0f));
    MPCInst->SetVectorParameterValue(TEXT("SunShadow_Forward"), FLinearColor(Fwd.X, Fwd.Y, Fwd.Z, 0.0f));
    // x=orthoWidth, y=orthoHeight, z=BackDist (depth offset), w=texel world size
    MPCInst->SetVectorParameterValue(TEXT("SunShadow_Params"),
        FLinearColor(OrthoW, OrthoW, BackDist, TexelWorld));
    // Texel-relative bias (ADR-0014: acne ↔ peter-panning dial).
    // DEBT(test): tune these two against the read-back gate in-editor.
    MPCInst->SetVectorParameterValue(TEXT("SunShadow_Bias"),
        FLinearColor(/*depthBiasUU=*/2.0f * TexelWorld, /*normalBiasUU=*/1.5f * TexelWorld, 0.0f, 0.0f));

    MPCInst->SetScalarParameterValue(TEXT("SunShadow_Enabled"), 1.0f);

    UE_LOG(LogThermalWorld, Log,
        TEXT("SunShadow: rendered depth RT (sunDir Z=%.2f, orthoW=%.0f, focus=%s, texel=%.1fcm) → MPC pushed, Enabled=1"),
        SunDir.Z, OrthoW, *FocusPoint.ToString(), TexelWorld);
}
