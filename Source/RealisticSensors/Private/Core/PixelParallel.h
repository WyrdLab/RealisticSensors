// RS::ForEachPixelParallel — a per-pixel loop run in parallel ranges, for loops whose every output pixel is
// a pure function of its own input pixel. Shared by the camera sensors (thermal's export loops, segmentation's
// class / colour / instance images, the readback queue's half-to-float widen, the DVS's own loops).
//
// WHERE A LOOP RUNS (testbed perf 4 step 1; RS ADR-0049 decision 5, amended 2026-11-15):
//   Inside a frame's compute on the frame worker pool (SensorFrameWorker.cpp opens the scope around a job's Run on
//   a pool thread) the loop's ranges run on RS's loop pool, RsPixelLoopPool, with the calling thread taking part:
//   never on the engine's task workers, which the render thread also needs. Anywhere else (the game thread:
//   thermal's export loops, the CPU event generator, the DVS diagnostic log; a compute run inline because there is
//   no frame worker pool; any other thread) it is the engine's ParallelFor in chunks of EnginePixelsPerChunk, as
//   before this step.
//   The loop pool is created and destroyed with the frame worker pool (FSensorFrameWorker), sized by
//   AutomaticThreadCounts or rs.PixelLoop.Threads.
#pragma once

#include "CoreMinimal.h"

class FQueuedThreadPool;

namespace RS
{
    namespace PixelLoop
    {
        /** The engine path's chunk: ParallelFor over chunks of this many pixels, as before this step. */
        constexpr int32 EnginePixelsPerChunk = 16384;

        /** The loop pool path's range: each range is this many contiguous pixels (the last one fewer).
         *  NOTE: fixed, never a function of the machine or its load. Which thread runs a range, and how the
         *  ranges are split, cannot change an output byte: a loop given to ForEachPixelParallel writes each
         *  output pixel from its own input pixel only (its contract), so every split gives the serial loop's
         *  bytes, and no golden can move with this constant. 16384 is the engine path's chunk: 64 ranges at
         *  1024x1024, 19 at 640x480. Kept from that path, not tuned: the runs of RS ADR-0049's 2026-11-15
         *  amendment all used it, and none compared another size. */
        constexpr int32 PixelsPerRange = 16384;

        /** Which path a loop took (the tests' seam: GetLastPathOnThisThread). */
        enum class EPath : uint8
        {
            /** No loop has run on this thread. */
            None,
            /** The engine's ParallelFor (outside a frame's compute). */
            Engine,
            /** The loop pool and the calling thread (inside a frame's compute). */
            PluginThreads,
        };

        /**
         * Run Range over [0, Num) in contiguous ranges: on the loop pool and the calling thread inside a frame's
         * compute, through the engine's ParallelFor anywhere else. Returns when every range has run.
         * @param Num    The number of pixels; 0 or less runs nothing.
         * @param Range  Called once per range with [Begin, End), from the calling thread and pool threads.
         */
        REALISTICSENSORS_API void RunRanges(int32 Num, TFunctionRef<void(int32 Begin, int32 End)> Range);

        /** @return The path the last RunRanges on THIS thread took; None before the first. */
        REALISTICSENSORS_API EPath GetLastPathOnThisThread();

        /** @return Threads in the loop pool; 0 while there is none (no frame worker pool, or its creation failed). */
        REALISTICSENSORS_API int32 GetLoopPoolThreadCount();

        /**
         * "Inside a frame's compute" for this thread while it lives: a loop started here runs its ranges on
         * LoopPool and this thread. Opened by the frame worker around a job's Run on a frame worker pool thread,
         * never around an inline compute. A null LoopPool (its creation failed) runs every range on this thread.
         * Not reentrant across pools: the previous state is put back at the scope's end.
         */
        class FFrameComputeScope
        {
        public:
            /** @param LoopPool  The loop pool that pairs with the frame worker pool running this compute, or null. */
            explicit FFrameComputeScope(FQueuedThreadPool* LoopPool);
            ~FFrameComputeScope();

            FFrameComputeScope(const FFrameComputeScope&) = delete;
            FFrameComputeScope& operator=(const FFrameComputeScope&) = delete;

        private:
            bool bWasInCompute;
            FQueuedThreadPool* PreviousLoopPool;
        };

        /** The two pools' sizes. */
        struct FThreadCounts
        {
            /** Frames computed at once (RsFrameWorkerPool). */
            int32 FrameThreads = 1;

            /** Loop-pool threads beside each computing frame's own (RsPixelLoopPool). */
            int32 LoopThreads = 1;
        };

        /**
         * The automatic sizes (rs.FrameWorker.Threads 0, rs.PixelLoop.Threads 0), from the logical core count only,
         * in three tiers: below 16 logical cores 1 frame thread and 2 loop threads; 16 to 127, 2 and 4; 128 and
         * more, 4 and 8.
         * NOTE: each tier rests on measured rows, of ONE machine with 128 logical cores, on the issue rig at
         * 1024x1024 (both render switches on, and defaults). 128 was run for real: with both switches on, seven
         * of (4, 8)'s eight runs were above both runs of (4, 16), and six of the eight waited on a frame worker
         * fewer than 50 times, where every run with fewer than four frame threads waited 345 times or more; with
         * defaults no setting up to 8 loop threads differed by more than 1.5%. 8, 16, 32 and 64 were run by
         * PROXY, the engine's -corelimit=N, which makes the engine and RS see N cores while the machine keeps its
         * 128: thread COUNTS of a smaller machine, never its contention, and no real smaller machine was run.
         * There, at 16 and 32 cores the earlier one-frame-thread rule was slower than the build before it on
         * both rigs, and (2, 4) was faster than that build; at 8 cores no setting differed from it. Every count
         * between those rows is its tier's, NOT measured.
         * Ref: RS ADR-0049, the amendment of 2026-11-15 (decision 5), which lists every run.
         * @param LogicalCores  Logical cores (hyperthreads included); 0 or less is in the first tier.
         * @return The frame worker and loop pool thread counts.
         */
        inline FThreadCounts AutomaticThreadCounts(int32 LogicalCores)
        {
            FThreadCounts Counts;
            if (LogicalCores >= 128)
            {
                Counts.FrameThreads = 4;
                Counts.LoopThreads = 8;
            }
            else if (LogicalCores >= 16)
            {
                Counts.FrameThreads = 2;
                Counts.LoopThreads = 4;
            }
            else
            {
                Counts.FrameThreads = 1;
                Counts.LoopThreads = 2;
            }
            return Counts;
        }
    }

    /** Run `Fn(i)` for every pixel index in [0, Num), in parallel ranges of a fixed size (RS::PixelLoop::RunRanges:
     *  on RS's loop pool inside a frame's compute, on the engine's task workers anywhere else).
     *
     *  NOTE: the result is BYTE-IDENTICAL to the serial loop's only for loops of one shape: each output
     *  pixel is a pure function of its own input pixel, nothing else is written, no shared accumulator, no
     *  RNG, no ordered side effect. ParallelFor's batching depends on the worker count, and which pool thread
     *  takes which range depends on timing, so a float reduction combined per batch would not be reproducible;
     *  independent writes are. The chunk and range sizes are fixed, so the split does not depend on the machine
     *  either. (First measured on thermal: the per-pixel export loops were ~75 ms of an M1 capture on the game
     *  thread; the thermal golden pins every PNG/EXR byte.)
     *  @param Num  The number of pixels.
     *  @param Fn   Called once per pixel index, from any pool or worker thread and the caller's. */
    template <typename FnType>
    void ForEachPixelParallel(int32 Num, FnType&& Fn)
    {
        PixelLoop::RunRanges(Num, [&Fn](int32 Begin, int32 End)
        {
            for (int32 i = Begin; i < End; ++i) { Fn(i); }
        });
    }
}
