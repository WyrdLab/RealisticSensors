// RS::RecycledArrays — a small, bounded, thread-safe store of whole-picture TArrays that a frame is done with, handed
// out again to the next frame that needs an array of the same element type and the same element count.
//
// WHY (testbed perf 4 step 2, second batch):
//   A camera frame allocates several multi-megabyte arrays (a landed readback picture, the images that become its
//   payloads, a compute's temporaries), writes each once and frees it. Writing into newly allocated memory is what
//   costs, not the copy: the next frame writes into memory this process has already touched instead.
//   NOTE: measured, the issue rig (1024x1024: colour camera, DVS, two segmentation sensors), both render switches
//   on, RS 46aadbe7, one traced run each: a scratch probe that reused only the DVS generator's 4 MB readback array
//   through a free list took the render thread's DVSReadbackLockCopy (one 4 MB memcpy into the array) from a median
//   5.94 ms to 0.27 ms per call (107 and 116 calls; the testbed's perf 4 step 2 probe, never committed). So the cost
//   is the fresh memory, and reuse removes it. What would make this wrong:
//     - a taker that does not write every element of what it takes: a kept array holds the last frame's bytes,
//       where a new one held whatever fresh pages hold (zeros, in practice). Every taker here writes all of it, and
//       rs.Debug.PoisonRecycledArrays (below) is the instrument that shows one that does not;
//     - an allocator that already keeps such blocks warm: then this only costs memory and a lock. The editor's
//       allocator (mimalloc 2.1.2, WindowsPlatformMemory.cpp) gives a block above MI_MEDIUM_OBJ_SIZE_MAX (128 KiB,
//       mimalloc/2.1.2/include/mimalloc/types.h:183) pages of its own; that it hands back cold pages for them is
//       the probe's reading, not a measurement of the allocator.
//
// RULES:
//   - Take<T>(Num) gives exactly Num elements, contents UNINITIALIZED (a kept array: the bytes of its last user).
//     Its taker writes every element before anything reads one.
//   - Give(MoveTemp(Array)) keeps it for a later Take of that type and count, or frees it. It never changes what
//     anyone reads: over a bound it frees, as the array's owner would have. The recycler changes speed, never
//     behaviour.
//   - A give that would pass MaxIdleBytes first frees idle arrays of OTHER (type, count) keys, the key taken least
//     recently first, until it fits: a later session at another resolution in the same process is not blocked by
//     the sizes of the one before (with no eviction it found the bound full of them, freed all its own gives and
//     reused nothing). A give that would not fit even with every other key emptied is freed, nothing evicted.
//   - Emptied at a game world's end too (EmptyIdle, from USensorWorldSubsystem::Deinitialize): an editor that ran a
//     play session does not hold the session's idle arrays until it exits.
//   - Never take or give inside a per-pixel loop body: take before the loop, give after it.
//   - Any thread (the game thread, frame worker and loop threads, export threads, the render thread): one lock,
//     about 20 to 40 calls a frame.
//   - Emptied at module shutdown (FRealisticSensorsModule::ShutdownModule, beside the frame worker pool's); a Give
//     after that frees, a Take allocates. Startup re-arms it.
//   - The store lives in RecycledArrays.cpp behind exported functions: a static in a header is one copy per DLL on
//     Windows, and the tests are another DLL. Take<T> and TakeInto are inline wrappers over them.
//
// Tests: RealisticSensors.Core.RecycledArrays.* (the recycler, and its owners' gives: .Owners.*); output under a
// poisoned recycler equals output with an empty one: the sensors' *.UnderPoisonedRecycler tests.
#pragma once

#include "CoreMinimal.h"

namespace RS
{
    namespace RecycledArrays
    {
        /**
         * The smallest array kept: 256 KiB (its elements' bytes). NOTE: every whole picture at 256x256 or more in
         * FColor is at least this, and at 640x480 every whole-picture array a camera frame makes (the smallest, a
         * segmentation stencil array, is 300 KiB); event lists, text and rows are mostly below it, and mimalloc
         * keeps blocks of 128 KiB or less in pages it shares, which stay in use (types.h:183). Fixed, no console
         * variable: it changes speed and memory, never output.
         */
        constexpr int64 MinKeptBytes = 256 * 1024;

        /**
         * At most this many idle arrays of one (type, count). NOTE: the issue rig's busiest key is FColor at
         * 1024x1024 (4 MiB): the colour camera's LDR copy, the DVS's tonemap and visualization, and two or three
         * images per segmentation sensor (two sensors), 7 to 9 a frame. 16 is about two frames of it.
         */
        constexpr int32 MaxIdlePerCount = 16;

        /**
         * At most this many idle bytes across every type and count (allocated sizes). NOTE: the issue rig's
         * whole-picture arrays, per frame at 1024x1024 (1 MiB pixels): uint8 landed pictures 4 MiB (colour, RGBA8)
         * + 16 MiB (DVS source RGB, RGBA32f) + 2 x 8 MiB (segmentation class passes, RGBA16f) = 36 MiB; uint32 4 MiB
         * (the DVS generator's readback); float 4 MiB (the auto-exposure's logs); FColor 7 to 9 x 4 MiB = 28 to
         * 36 MiB. 72 to 80 MiB a frame (a second instance draw, in a world that draws twice, adds 2 x (8 + 1) MiB). An array is given back when
         * its frame's last reader lets it go (the file sink's write, a few frames after its capture) and taken by a
         * later frame, so the idle set is about a frame or two of them: 256 MiB is three frames of the rig, room for
         * a backlog delivered at once, and the most an idle process holds after a session.
         */
        constexpr int64 MaxIdleBytes = 256ll * 1024 * 1024;

        /** The byte rs.Debug.PoisonRecycledArrays fills a kept array with (non-zero; 0xA5A5A5A5 as a float is a
         *  small negative number, never 0, NaN or an FColor a test palette uses). */
        constexpr uint8 PoisonByte = 0xA5;

        /** What the recycler did since its last Startup (tests; a later diagnostic). */
        struct FStats
        {
            /** Takes of an array of MinKeptBytes or more (smaller takes are not counted). */
            int64 Takes = 0;
            /** Of those, the ones served by a kept array. */
            int64 TakesReused = 0;
            /** Gives of an array of MinKeptBytes or more (smaller gives are freed and not counted). */
            int64 Gives = 0;
            /** Of those, the ones kept. */
            int64 GivesKept = 0;
            /** Of those, the ones freed: closed (after Shutdown), a (type, count) no Take has asked for, or over a
             *  bound (MaxIdlePerCount, or MaxIdleBytes even with every other key's idle arrays evicted). */
            int64 GivesFreed = 0;
            /** Idle arrays freed to make room under MaxIdleBytes for a give of another (type, count). */
            int64 IdleEvicted = 0;
            /** Arrays idle now. */
            int32 IdleArrays = 0;
            /** Their allocated bytes. */
            int64 IdleBytes = 0;
        };

        /** What the recycler did for one (type, count) since it was registered (its first Take of MinKeptBytes or
         *  more after a Startup or an EmptyIdle). A test about one key reads this, not FStats: the store is
         *  process-wide, and another thread's arrays of other sizes move the totals. */
        struct FKeyStats
        {
            /** Whether a Take has registered the key (else every other field is 0: its gives are freed uncounted
             *  here, counted in FStats only). */
            bool bRegistered = false;
            /** Takes of the key. */
            int64 Takes = 0;
            /** Of those, the ones served by a kept array. */
            int64 TakesReused = 0;
            /** Gives of the key. */
            int64 Gives = 0;
            /** Of those, the ones kept. */
            int64 GivesKept = 0;
            /** Of those, the ones freed (over a bound, or the recycler closed). */
            int64 GivesFreed = 0;
            /** Its idle arrays freed to make room for a give of another key. */
            int64 IdleEvicted = 0;
            /** Its arrays idle now. */
            int32 IdleArrays = 0;
            /** Their allocated bytes. */
            int64 IdleBytes = 0;
        };

        /** @return The counters since the last Startup, and the idle set now (one consistent snapshot). */
        REALISTICSENSORS_API FStats GetStats();

        /** @param Num  Element count.
         *  @return One uint8 key's counters and idle set (one consistent snapshot). */
        REALISTICSENSORS_API FKeyStats GetKeyStatsUint8(int32 Num);
        /** As GetKeyStatsUint8. @param Num  Element count. @return The key's state. */
        REALISTICSENSORS_API FKeyStats GetKeyStatsUint32(int32 Num);
        /** As GetKeyStatsUint8. @param Num  Element count. @return The key's state. */
        REALISTICSENSORS_API FKeyStats GetKeyStatsFloat(int32 Num);
        /** As GetKeyStatsUint8. @param Num  Element count. @return The key's state. */
        REALISTICSENSORS_API FKeyStats GetKeyStatsColor(int32 Num);
        /** As GetKeyStatsUint8. @param Num  Element count. @return The key's state. */
        REALISTICSENSORS_API FKeyStats GetKeyStatsLinearColor(int32 Num);

        /** Open the recycler (module startup; a test's reset after Shutdown): counters zeroed, Gives kept again. */
        REALISTICSENSORS_API void Startup();

        /** Close it (module shutdown; a test's reset): every idle array freed; until the next Startup a Give frees and
         *  a Take allocates. Safe to call twice, and from any thread. */
        REALISTICSENSORS_API void Shutdown();

        /** Free every idle array and forget every registered (type, count); the recycler stays open and its counters
         *  run on (a game world's end: USensorWorldSubsystem::Deinitialize). An array given after it, of a size the
         *  ended world used, is freed until a Take asks for that size again. Safe from any thread. */
        REALISTICSENSORS_API void EmptyIdle();

        /** An array of exactly Num elements, contents uninitialized: an idle one of this type and count when there
         *  is one, else a new one. A Take of MinKeptBytes or more registers its (type, count): only a registered one
         *  is kept by Give (so arrays of a size nobody takes, a variable-size file's bytes, are freed at once).
         *  @param Num  Element count; 0 or less gives an empty array.
         *  @return The array. */
        REALISTICSENSORS_API TArray<uint8> TakeUint8(int32 Num);
        /** As TakeUint8. @param Num  Element count. @return The array. */
        REALISTICSENSORS_API TArray<uint32> TakeUint32(int32 Num);
        /** As TakeUint8. @param Num  Element count. @return The array. */
        REALISTICSENSORS_API TArray<float> TakeFloat(int32 Num);
        /** As TakeUint8. @param Num  Element count. @return The array. */
        REALISTICSENSORS_API TArray<FColor> TakeColor(int32 Num);
        /** As TakeUint8. @param Num  Element count. @return The array. */
        REALISTICSENSORS_API TArray<FLinearColor> TakeLinearColor(int32 Num);

        /** Keep Array for a later Take of its type and count, or free it: when it is below MinKeptBytes, the
         *  recycler is closed, no Take has registered its count, its key already holds MaxIdlePerCount, or its key's
         *  idle bytes and it would pass MaxIdleBytes. Where only other keys' idle arrays stand in the way of
         *  MaxIdleBytes, they are freed first, the key taken least recently first, until it fits. With
         *  rs.Debug.PoisonRecycledArrays 1 (not in shipping builds) a kept array's elements are first filled with
         *  PoisonByte, and the array is marked poisoned. The first poisoned keep after a Startup logs
         *  "RecycledArrays: poison is on; ...", and the first Take served by a poisoned array "RecycledArrays: a take
         *  was served by a poisoned array (<type>, <count> elements)" (LogRealisticSensors, Log, once each): the second
         *  is a run's proof that poison was applied AND reused. Array is left empty either way.
         *  @param Array  The array, moved in. */
        REALISTICSENSORS_API void Give(TArray<uint8>&& Array);
        /** As Give(TArray<uint8>&&). @param Array  The array, moved in. */
        REALISTICSENSORS_API void Give(TArray<uint32>&& Array);
        /** As Give(TArray<uint8>&&). @param Array  The array, moved in. */
        REALISTICSENSORS_API void Give(TArray<float>&& Array);
        /** As Give(TArray<uint8>&&). @param Array  The array, moved in. */
        REALISTICSENSORS_API void Give(TArray<FColor>&& Array);
        /** As Give(TArray<uint8>&&). @param Array  The array, moved in. */
        REALISTICSENSORS_API void Give(TArray<FLinearColor>&& Array);

        namespace Private
        {
            inline TArray<uint8> TakeOf(uint8*, int32 Num) { return TakeUint8(Num); }
            inline TArray<uint32> TakeOf(uint32*, int32 Num) { return TakeUint32(Num); }
            inline TArray<float> TakeOf(float*, int32 Num) { return TakeFloat(Num); }
            inline TArray<FColor> TakeOf(FColor*, int32 Num) { return TakeColor(Num); }
            inline TArray<FLinearColor> TakeOf(FLinearColor*, int32 Num) { return TakeLinearColor(Num); }
            inline FKeyStats KeyStatsOf(uint8*, int32 Num) { return GetKeyStatsUint8(Num); }
            inline FKeyStats KeyStatsOf(uint32*, int32 Num) { return GetKeyStatsUint32(Num); }
            inline FKeyStats KeyStatsOf(float*, int32 Num) { return GetKeyStatsFloat(Num); }
            inline FKeyStats KeyStatsOf(FColor*, int32 Num) { return GetKeyStatsColor(Num); }
            inline FKeyStats KeyStatsOf(FLinearColor*, int32 Num) { return GetKeyStatsLinearColor(Num); }
        }

        /** Take for element type T (uint8, uint32, float, FColor or FLinearColor).
         *  @param Num  Element count; 0 or less gives an empty array.
         *  @return An array of exactly Num elements, contents uninitialized. */
        template <typename T>
        TArray<T> Take(int32 Num)
        {
            return Private::TakeOf(static_cast<T*>(nullptr), Num);
        }

        /** GetKeyStats for element type T (uint8, uint32, float, FColor or FLinearColor).
         *  @param Num  Element count.
         *  @return The (T, Num) key's counters and idle set. */
        template <typename T>
        FKeyStats GetKeyStats(int32 Num)
        {
            return Private::KeyStatsOf(static_cast<T*>(nullptr), Num);
        }

        /** Make Out an array of exactly Num elements, contents unspecified, for its owner to write in full. Where
         *  Out's own buffer already holds Num elements it is kept and sized, as SetNumUninitialized does (an owner
         *  that keeps its array from frame to frame keeps it, warm); else what it holds is given back and a taken
         *  array put in its place.
         *  @param Out  The array to size.
         *  @param Num  Element count; 0 or less empties Out (its buffer kept). */
        template <typename T>
        void TakeInto(TArray<T>& Out, int32 Num)
        {
            if (Num <= 0)
            {
                Out.Reset();
                return;
            }
            if (Out.Max() >= Num)
            {
                Out.SetNumUninitialized(Num, EAllowShrinking::No);
                return;
            }
            Give(MoveTemp(Out));
            Out = Take<T>(Num);
        }

        /** Gives its arrays back when it goes out of scope: a compute's whole-picture temporaries (an array moved
         *  out meanwhile, into a payload, is empty and gives nothing). */
        template <typename T>
        class TGiveOnExit
        {
        public:
            /** @param InArrays  The arrays given back at the end of the scope; each must outlive this guard. */
            explicit TGiveOnExit(std::initializer_list<TArray<T>*> InArrays) : Arrays(InArrays) {}
            ~TGiveOnExit()
            {
                for (TArray<T>* Array : Arrays)
                {
                    Give(MoveTemp(*Array));
                }
            }
            TGiveOnExit(const TGiveOnExit&) = delete;
            TGiveOnExit& operator=(const TGiveOnExit&) = delete;

        private:
            TArray<TArray<T>*, TInlineAllocator<4>> Arrays;
        };
    }
}
