// ThermalStageTiming.h — where one thermal PerformCapture spends its time.
//
// FrameCosts records one number per sensor per tick (`cost_ms`, the game-thread span of
// PerformCapture). That number cannot say WHICH part of a thermal capture costs: the per-capture
// material swap, the passes, the decode, the exports. These stages can.
//
// NOTE: the clock is always running. Its cost is FPlatformTime reads: two per stage scope (~50 per
// capture), two per ComputeActorSunPatternMean call (~180 on M1) and two per swapped-IN material slot
// (the swap_set split; M1's 2,320 SetMaterial calls are swap-in + restore, only swap-in is timed, so
// ~2,320 reads): ~2,550 reads per M1 capture, about 0.05 ms at
// ~20 ns a read. That per-read figure is an ESTIMATE, not measured here. It is
// only REPORTED when `rs.Thermal.StageTiming` is non-zero, as one `ThermalStageTiming:` log line per
// PerformCapture (parse it; FrameCosts stays byte-for-byte what the golden pins). Every stage is also
// a TRACE_CPUPROFILER_EVENT_SCOPE named `Thermal_<Stage>`, so `-trace=cpu` / `Trace.File` shows the
// same breakdown in Unreal Insights.
//
// `rs.Thermal.StageTiming 2` additionally DRAINS the render thread and the GPU after each render pass
// (shadow depth, thermal, id) and books the wait to Gpu<Pass> — the render-thread + GPU cost of that
// pass, which the game-thread stages cannot see. It serialises CPU and GPU, so a mode-2 run's
// game-thread numbers and its FrameCosts are NOT representative; use it for the Gpu* stages only.
#pragma once

#include "CoreMinimal.h"
#include "HAL/PlatformTime.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"

namespace RS::Thermal
{
    enum class EStage : uint8
    {
        Prepare,        // PrepareCapture: this frame's environment snapshot
        PushScalars,    // PushSceneScalarsToMPC
        PushEnv,        // PushPerActorEnvironmentToMIDs
        PushHeat,       // PushPerActorHeatSourcesToMIDs
        SwapWalk,       // the swap walk MINUS its SetMaterial calls: actor iteration, per-slot MID resolve, member mint
        SwapSet,        // SetMaterial(MID) on the way in
        SweepFold,      // SweepMemberMIDs + FoldRenderSetAfterWalk + the deferred cold start's release
        ShadowDepth,    // RenderSunShadowDepthForView (game thread). NOTE: the FIRST CaptureScene after the swap, so it
                        //   also carries the swap's render-state recreation (SendAllEndOfFrameUpdates, ~13 ms on M1);
                        //   mode 2 moves that into gpu_swap
        CaptureThermal, // CaptureScene for the thermal pass (game thread; carries the recreation when there is no shadow pass)
        IdPass,         // bEmitMaterialId on/off over every MID pool + CaptureScene + enqueue
        SwapRestore,    // SetMaterial back to the originals
        Enqueue,        // the thermal pass's readback enqueue
        GpuPre,         // mode 2: drain of render work queued before the shadow pass — other sensors' captures and
                        //   this capture's own MPC / MID parameter pushes; NOT the swap's render-state rebuild (gpu_swap)
        GpuSwap,        // mode 2: SendAllEndOfFrameUpdates after the swap-in + drain — the render-state recreation the swap causes
        GpuShadow,      // mode 2: render thread + GPU of the shadow-depth pass
        GpuThermal,     // mode 2: render thread + GPU of the thermal pass
        GpuId,          // mode 2: render thread + GPU of the id pass
        GpuRestore,     // mode 2: SendAllEndOfFrameUpdates after the swap-out + drain (otherwise paid at the frame's end, outside cost_ms)
        ReadbackFlush,  // Manual mode: the base's synchronous drain of every readback queue
        Poll,           // readback poll + copy-out of an exported frame's passes
        Decode,         // DecodeMaterialPassPixels / DecodeIdPassPixels / stencil LUT
        TempField,      // ComputeTemperatureField
        Range,          // DetectTemperatureRange
        OutRaw,         // raw EXR channel exports (pixel build + emit; the encode itself is on the pool)
        OutPng,         // PNG channel exports (colorize + emit)
        Metadata,       // ExportFrameMetadata
        Visualization,  // GenerateVisualizationPixels + upload
        TrueDepth,      // the distance picture rendered before the swap, with the scene's own materials, and the world's
                        //   end-of-frame updates sent before the hold reads the meshes (ADR-0055)
        TrueDepthHold,  // the moving meshes held still for the distance picture and given their own value back, alone
                        //   (ADR-0055)
        BranchScene,    // branch mode: the per-capture check that the world is as the rows were resolved (labels,
                        //   landscape grass, every component with its mesh and materials)
        BranchRows,     // branch mode: when stale, the resolve walk; the world's rows
        BranchTable,    // branch mode: the table read from the pass instances and queued
        Num
    };

    /** The stage's name in the `ThermalStageTiming:` log line.
     *  @param Stage  The stage; must be a real stage, not Num (the table is not bounds-checked).
     *  @return The snake_case name, e.g. "swap_walk" for SwapWalk. */
    inline const TCHAR* StageName(EStage Stage)
    {
        static const TCHAR* const Names[] = {
            TEXT("prepare"), TEXT("push_scalars"), TEXT("push_env"), TEXT("push_heat"),
            TEXT("swap_walk"), TEXT("swap_set"), TEXT("sweep_fold"), TEXT("shadow_depth"),
            TEXT("capture_thermal"), TEXT("id_pass"), TEXT("swap_restore"), TEXT("enqueue"),
            TEXT("gpu_pre"), TEXT("gpu_swap"), TEXT("gpu_shadow"), TEXT("gpu_thermal"), TEXT("gpu_id"), TEXT("gpu_restore"),
            TEXT("readback_flush"), TEXT("poll"), TEXT("decode"), TEXT("temp_field"), TEXT("range"),
            TEXT("out_raw"), TEXT("out_png"), TEXT("metadata"), TEXT("visualization"), TEXT("true_depth"),
            TEXT("true_depth_hold"), TEXT("branch_scene"), TEXT("branch_rows"), TEXT("branch_table"),
        };
        static_assert(UE_ARRAY_COUNT(Names) == static_cast<int32>(EStage::Num), "one name per stage");
        return Names[static_cast<int32>(Stage)];
    }

    /** One PerformCapture's stage times (ms) and the swap walk's counts. Reset per capture. */
    struct FStageClock
    {
        double Ms[static_cast<int32>(EStage::Num)] = {};
        int32  WalkedMeshes   = 0;   // visible mesh components the walk looked at
        int32  SwappedMeshes  = 0;   // components that took a thermal MID (restored after)
        int32  SetMaterials   = 0;   // SetMaterial calls, in + out
        int32  ExportedFrames = 0;   // frames exported during this capture (0 while the queue fills; 2 in catch-up)
        // A SUBSET of push_env + swap_walk, not a stage of its own: UThermalWorldSubsystem::
        // ComputeActorSunPatternMean's wall time, calls and table rebuilds during this capture.
        double PatternMeanMs       = 0.0;
        int32  PatternMeanCalls    = 0;
        int32  PatternMeanRebuilds = 0;

        /** Zero every stage time and count. */
        void Reset() { *this = FStageClock(); }
        /** Book time to one stage.
         *  @param Stage         The stage; must be a real stage, not Num (not bounds-checked).
         *  @param Milliseconds  The time to add to that stage's total, ms. */
        void Add(EStage Stage, double Milliseconds) { Ms[static_cast<int32>(Stage)] += Milliseconds; }
        /** One stage's booked time.
         *  @param Stage  The stage; must be a real stage, not Num (not bounds-checked).
         *  @return The time booked to it since the last Reset, ms. */
        double Get(EStage Stage) const { return Ms[static_cast<int32>(Stage)]; }
    };

    /** Books its scope's wall time to one stage. */
    struct FScopedStage
    {
        FScopedStage(FStageClock& InClock, EStage InStage)
            : Clock(InClock), Stage(InStage), Start(FPlatformTime::Seconds()) {}
        ~FScopedStage() { Clock.Add(Stage, (FPlatformTime::Seconds() - Start) * 1000.0); }
        FStageClock& Clock;
        EStage Stage;
        double Start;
    };
}

/** Time the rest of the enclosing scope as `Stage` into `Clock`, and name it for Unreal Insights. */
#define RS_THERMAL_STAGE_SCOPE(Clock, Stage) \
    TRACE_CPUPROFILER_EVENT_SCOPE(Thermal_##Stage); \
    RS::Thermal::FScopedStage UE_JOIN(RsThermalStage_, __LINE__)((Clock), RS::Thermal::EStage::Stage)
