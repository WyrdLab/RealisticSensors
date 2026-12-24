// ThermalStageTiming.h — where one thermal PerformCapture spends its time.
//
// FrameCosts records one number per sensor per tick (`cost_ms`, the game-thread span of
// PerformCapture). That number cannot say WHICH part of a thermal capture costs: the value pushes,
// the scene check, the passes, the decode, the exports. These stages can.
//
// NOTE: the clock is always running. Its cost is FPlatformTime reads: two per stage scope (~50 per
// capture) and two per ComputeActorSunPatternMean call, about 0.01 ms at ~20 ns a read. That
// per-read figure is an ESTIMATE, not measured here. The stages of a frame's computing (RunsOnFrameWorker) are
// measured on the frame worker by the computing itself, travel with its result, and are booked at the frame's delivery:
// they are the cost of the frames DELIVERED in the reported capture, and are never claimed from its game-thread
// total. A capture that WAITS for the worker (every synchronous one, and one that finds it full) has that wait in its
// total, claimed by no stage: it shows in `other`. The clock is only REPORTED when `rs.Thermal.StageTiming` is
// non-zero, as one `ThermalStageTiming:` log line per PerformCapture (parse it; FrameCosts stays byte-for-byte what the
// golden pins). Every stage is also a TRACE_CPUPROFILER_EVENT_SCOPE named `Thermal_<Stage>`, so `-trace=cpu` / `Trace.File` shows the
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
        ShadowDepth,    // RenderSunShadowDepthForView (game thread)
        CaptureThermal, // CaptureScene for the thermal pass (game thread)
        IdPass,         // the id pass's table write + CaptureScene + enqueue
        Enqueue,        // the thermal pass's readback enqueue
        GpuPre,         // mode 2: drain of render work queued before the shadow pass — other sensors' captures and
                        //   this capture's own MPC / MID parameter pushes
        GpuShadow,      // mode 2: render thread + GPU of the shadow-depth pass
        GpuThermal,     // mode 2: render thread + GPU of the thermal pass
        GpuId,          // mode 2: render thread + GPU of the id pass
        ReadbackFlush,  // Manual mode: the base's synchronous drain of every readback queue
        Poll,           // the raw readback polls of a gathered frame's passes
        Decode,         // worker: the passes widened and decoded, or the stencils looked up
        TempField,      // worker: the radiance balance, the detector stack, the heating rate
        Range,          // worker: the clean picture's lowest and highest temperature, and its count of background pixels
        OutRaw,         // worker: the raw EXR outputs' pixels (the encode itself is on the export pool)
        OutPng,         // worker: the image outputs' pixels, with the display window's sort under AGC
        Metadata,       // the frame metadata, at delivery
        Visualization,  // worker: the live view's pixels
        BranchScene,    // material mode: the per-capture check that the world is as the rows were resolved (labels,
                        //   landscape grass, every component with its mesh and materials)
        BranchRows,     // material mode: when stale, the resolve walk; the world's rows
        BranchTable,    // material mode: the table read from the pass instances and queued
        Num
    };

    /** The stage's name in the `ThermalStageTiming:` log line.
     *  @param Stage  The stage; must be a real stage, not Num (the table is not bounds-checked).
     *  @return The snake_case name, e.g. "push_env" for PushEnv. */
    inline const TCHAR* StageName(EStage Stage)
    {
        static const TCHAR* const Names[] = {
            TEXT("prepare"), TEXT("push_scalars"), TEXT("push_env"), TEXT("push_heat"),
            TEXT("shadow_depth"), TEXT("capture_thermal"), TEXT("id_pass"), TEXT("enqueue"),
            TEXT("gpu_pre"), TEXT("gpu_shadow"), TEXT("gpu_thermal"), TEXT("gpu_id"),
            TEXT("readback_flush"), TEXT("poll"), TEXT("decode"), TEXT("temp_field"), TEXT("range"),
            TEXT("out_raw"), TEXT("out_png"), TEXT("metadata"), TEXT("visualization"),
            TEXT("scene_check"), TEXT("resolve_rows"), TEXT("write_table"),
        };
        static_assert(UE_ARRAY_COUNT(Names) == static_cast<int32>(EStage::Num), "one name per stage");
        return Names[static_cast<int32>(Stage)];
    }

    /** Whether a stage is part of a frame's computing (RS::Thermal::ComputeFrame), which runs on the frame worker and
     *  measures it there.
     *  @param Stage  The stage.
     *  @return true for decode, temp_field, range, out_raw, out_png and visualization. */
    inline bool RunsOnFrameWorker(EStage Stage)
    {
        return Stage == EStage::Decode || Stage == EStage::TempField || Stage == EStage::Range
            || Stage == EStage::OutRaw || Stage == EStage::OutPng || Stage == EStage::Visualization;
    }

    /** One PerformCapture's stage times (ms) and counts. Reset per capture. */
    struct FStageClock
    {
        double Ms[static_cast<int32>(EStage::Num)] = {};
        int32  ExportedFrames = 0;   // frames delivered during this capture (0 while the queue fills; 2 in catch-up)
        // A SUBSET of push_env + resolve_rows, not a stage of its own: UThermalWorldSubsystem::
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
