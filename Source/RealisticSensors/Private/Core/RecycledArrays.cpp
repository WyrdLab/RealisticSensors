#include "Core/RecycledArrays.h"
#include "Core/LogCategories.h"
#include "HAL/CriticalSection.h"
#include "HAL/IConsoleManager.h"
#include "Misc/ScopeLock.h"

// ============================================================================
// The store (one per process, in this module: RecycledArrays.h says why)
// ============================================================================

#if !UE_BUILD_SHIPPING
static TAutoConsoleVariable<int32> CVarPoisonRecycledArrays(
    TEXT("rs.Debug.PoisonRecycledArrays"), 0,
    TEXT("DIAGNOSTIC. 1: every array the recycler keeps (RS::RecycledArrays::Give) is first filled with a fixed ")
    TEXT("non-zero byte, so a taker that reads an element it did not write reads that, not the zeros of fresh ")
    TEXT("pages. Off (0) by default; read on every Give. Output is unchanged unless such a taker exists. At launch: ")
    TEXT("-ini:Engine:[ConsoleVariables]:rs.Debug.PoisonRecycledArrays=1. Its log lines (LogRealisticSensors, once ")
    TEXT("each per module start): \"RecycledArrays: poison is on; ...\" when the first array is kept poisoned, and ")
    TEXT("\"RecycledArrays: a take was served by a poisoned array ...\" when the first take reuses one: the proof a run ")
    TEXT("was poisoned AND reused."),
    // NOTE: not ECVF_Cheat. The engine refuses a cheat variable from the command line's ini override ("... marked
    // with ECVF_Cheat, this is only allowed in consolevariables.ini"), so a run that asked for poison ran without it.
    ECVF_Default);
#endif

// File-local names, prefixed and with no using-directive: this module builds unity, where another .cpp's anonymous
// namespace shares the translation unit.
namespace
{
    /** An idle array, and whether it was filled with PoisonByte when it was kept (rs.Debug.PoisonRecycledArrays):
     *  known from the give, never by reading its bytes. */
    template <typename T>
    struct TRecycledArraysKept
    {
        TArray<T> Array;
        bool bPoisoned = false;
    };

    /** One (type, count): its idle arrays, when it was last taken, and its counters. A count is a key once a Take
     *  has asked for it. */
    template <typename T>
    struct TRecycledArraysKey
    {
        TArray<TRecycledArraysKept<T>> Idle;
        /** The store's take tick at this key's last Take: the eviction order (least recently taken first). */
        uint64 LastTake = 0;
        RS::RecycledArrays::FKeyStats Stats;
    };

    /** The keys of one element type, by element count. */
    template <typename T>
    using TRecycledArraysByCount = TMap<int32, TRecycledArraysKey<T>>;

    /** Idle arrays evicted under the lock, freed after it (as Shutdown's are). */
    struct FRecycledArraysEvicted
    {
        TArray<TArray<uint8>> Uint8;
        TArray<TArray<uint32>> Uint32;
        TArray<TArray<float>> Float;
        TArray<TArray<FColor>> Color;
        TArray<TArray<FLinearColor>> LinearColor;

        TArray<TArray<uint8>>& Of(uint8*) { return Uint8; }
        TArray<TArray<uint32>>& Of(uint32*) { return Uint32; }
        TArray<TArray<float>>& Of(float*) { return Float; }
        TArray<TArray<FColor>>& Of(FColor*) { return Color; }
        TArray<TArray<FLinearColor>>& Of(FLinearColor*) { return LinearColor; }
    };

    struct FRecycledArraysStore
    {
        FCriticalSection Lock;
        bool bOpen = true;
        RS::RecycledArrays::FStats Stats;
        /** Whether each of the poison's two log lines was logged since the last Startup (once each). */
        bool bSaidPoisonKept = false;
        bool bSaidPoisonedTake = false;
        /** Counts every Take of a registered key: a key's LastTake orders the keys for eviction. */
        uint64 TakeTick = 0;
        TRecycledArraysByCount<uint8> Uint8;
        TRecycledArraysByCount<uint32> Uint32;
        TRecycledArraysByCount<float> Float;
        TRecycledArraysByCount<FColor> Color;
        TRecycledArraysByCount<FLinearColor> LinearColor;

        TRecycledArraysByCount<uint8>& Of(uint8*) { return Uint8; }
        TRecycledArraysByCount<uint32>& Of(uint32*) { return Uint32; }
        TRecycledArraysByCount<float>& Of(float*) { return Float; }
        TRecycledArraysByCount<FColor>& Of(FColor*) { return Color; }
        TRecycledArraysByCount<FLinearColor>& Of(FLinearColor*) { return LinearColor; }

        /** Every idle array moved out into the returned maps (freed by the caller after the lock), every key
         *  forgotten. Under the lock. */
        void TakeAllIdle(TRecycledArraysByCount<uint8>& OutUint8, TRecycledArraysByCount<uint32>& OutUint32,
            TRecycledArraysByCount<float>& OutFloat, TRecycledArraysByCount<FColor>& OutColor,
            TRecycledArraysByCount<FLinearColor>& OutLinearColor)
        {
            OutUint8 = MoveTemp(Uint8);
            OutUint32 = MoveTemp(Uint32);
            OutFloat = MoveTemp(Float);
            OutColor = MoveTemp(Color);
            OutLinearColor = MoveTemp(LinearColor);
            Uint8.Reset();
            Uint32.Reset();
            Float.Reset();
            Color.Reset();
            LinearColor.Reset();
            Stats.IdleArrays = 0;
            Stats.IdleBytes = 0;
        }
    };

    /** NOTE: made once and never destroyed. A payload or a readback frame may give its array back from a static's
     *  destructor or a thread that outlives the module's shutdown: the store is then closed (the Give frees), but it
     *  must still exist, whatever the order of static destruction. */
    FRecycledArraysStore& RecycledArraysStore()
    {
        static FRecycledArraysStore* const S = new FRecycledArraysStore();
        return *S;
    }

    bool RecycledArraysPoisonOn()
    {
#if !UE_BUILD_SHIPPING
        return CVarPoisonRecycledArrays.GetValueOnAnyThread() != 0;
#else
        return false;
#endif
    }

    /** The least recently taken key with an idle array, found so far over the five element types. */
    struct FRecycledArraysOldestKey
    {
        void* Key = nullptr;
        int32 Type = -1;   // which of FRecycledArraysStore's maps: 0 uint8, 1 uint32, 2 float, 3 FColor, 4 FLinearColor
        uint64 LastTake = TNumericLimits<uint64>::Max();
    };

    /** Consider ByCount's keys (map Type) for FRecycledArraysOldestKey, every key but Own. Under the lock. */
    template <typename T>
    void RecycledArraysFindOldest(TRecycledArraysByCount<T>& ByCount, int32 Type, const void* Own,
        FRecycledArraysOldestKey& Oldest)
    {
        for (TPair<int32, TRecycledArraysKey<T>>& Pair : ByCount)
        {
            TRecycledArraysKey<T>& Key = Pair.Value;
            if (&Key != Own && Key.Idle.Num() > 0 && Key.LastTake < Oldest.LastTake)
            {
                Oldest.Key = &Key;
                Oldest.Type = Type;
                Oldest.LastTake = Key.LastTake;
            }
        }
    }

    /** Move one idle array of Key into Out, counted as evicted. Under the lock. */
    template <typename T>
    void RecycledArraysEvictOne(FRecycledArraysStore& S, TRecycledArraysKey<T>& Key, FRecycledArraysEvicted& Out)
    {
        TArray<T> Array = Key.Idle.Pop(EAllowShrinking::No).Array;   // a member of the popped temporary: moved
        const int64 Freed = static_cast<int64>(Array.GetAllocatedSize());
        --Key.Stats.IdleArrays;
        Key.Stats.IdleBytes -= Freed;
        ++Key.Stats.IdleEvicted;
        --S.Stats.IdleArrays;
        S.Stats.IdleBytes -= Freed;
        ++S.Stats.IdleEvicted;
        Out.Of(static_cast<T*>(nullptr)).Add(MoveTemp(Array));
    }

    /** Move idle arrays of every key but Own (the giving key) into Out, the least recently taken key first, until
     *  the idle bytes and Bytes fit MaxIdleBytes. The caller has checked that Own's idle bytes and Bytes fit, so it
     *  always ends fitting. A few keys at most (the sizes a session's sensors take): a scan per eviction is cheap.
     *  Under the lock. */
    void RecycledArraysEvictForGive(FRecycledArraysStore& S, const void* Own, int64 Bytes, FRecycledArraysEvicted& Out)
    {
        while (S.Stats.IdleBytes + Bytes > RS::RecycledArrays::MaxIdleBytes)
        {
            FRecycledArraysOldestKey Oldest;
            RecycledArraysFindOldest(S.Uint8, 0, Own, Oldest);
            RecycledArraysFindOldest(S.Uint32, 1, Own, Oldest);
            RecycledArraysFindOldest(S.Float, 2, Own, Oldest);
            RecycledArraysFindOldest(S.Color, 3, Own, Oldest);
            RecycledArraysFindOldest(S.LinearColor, 4, Own, Oldest);
            switch (Oldest.Type)
            {
            case 0: RecycledArraysEvictOne(S, *static_cast<TRecycledArraysKey<uint8>*>(Oldest.Key), Out); break;
            case 1: RecycledArraysEvictOne(S, *static_cast<TRecycledArraysKey<uint32>*>(Oldest.Key), Out); break;
            case 2: RecycledArraysEvictOne(S, *static_cast<TRecycledArraysKey<float>*>(Oldest.Key), Out); break;
            case 3: RecycledArraysEvictOne(S, *static_cast<TRecycledArraysKey<FColor>*>(Oldest.Key), Out); break;
            case 4: RecycledArraysEvictOne(S, *static_cast<TRecycledArraysKey<FLinearColor>*>(Oldest.Key), Out); break;
            default: return;   // nothing left to evict: cannot happen while the caller's check holds
            }
        }
    }

    /** The element type's name in the poison's log lines. */
    const TCHAR* RecycledArraysElementName(uint8*) { return TEXT("uint8"); }
    const TCHAR* RecycledArraysElementName(uint32*) { return TEXT("uint32"); }
    const TCHAR* RecycledArraysElementName(float*) { return TEXT("float"); }
    const TCHAR* RecycledArraysElementName(FColor*) { return TEXT("FColor"); }
    const TCHAR* RecycledArraysElementName(FLinearColor*) { return TEXT("FLinearColor"); }

    template <typename T>
    TArray<T> RecycledArraysTake(int32 Num)
    {
        TArray<T> Out;
        if (Num <= 0)
        {
            return Out;
        }
        bool bSayPoisonedTake = false;
        if (static_cast<int64>(Num) * static_cast<int64>(sizeof(T)) >= RS::RecycledArrays::MinKeptBytes)
        {
            FRecycledArraysStore& S = RecycledArraysStore();
            FScopeLock Guard(&S.Lock);
            ++S.Stats.Takes;
            if (S.bOpen)
            {
                TRecycledArraysKey<T>& Key = S.Of(static_cast<T*>(nullptr)).FindOrAdd(Num);   // registers the count
                Key.LastTake = ++S.TakeTick;
                ++Key.Stats.Takes;
                if (Key.Idle.Num() > 0)
                {
                    TRecycledArraysKept<T> Kept = Key.Idle.Pop(EAllowShrinking::No);
                    Out = MoveTemp(Kept.Array);
                    const int64 Bytes = static_cast<int64>(Out.GetAllocatedSize());
                    ++S.Stats.TakesReused;
                    --S.Stats.IdleArrays;
                    S.Stats.IdleBytes -= Bytes;
                    ++Key.Stats.TakesReused;
                    --Key.Stats.IdleArrays;
                    Key.Stats.IdleBytes -= Bytes;
                    if (Kept.bPoisoned && !S.bSaidPoisonedTake)
                    {
                        S.bSaidPoisonedTake = true;
                        bSayPoisonedTake = true;
                    }
                }
            }
        }
        if (bSayPoisonedTake)
        {
            // Outside the lock. The proof a poisoned run needs: poison was applied AND a taker got such an array.
            UE_LOG(LogRealisticSensors, Log, TEXT("RecycledArrays: a take was served by a poisoned array (%s, %d elements)"),
                RecycledArraysElementName(static_cast<T*>(nullptr)), Num);
        }
        if (Out.Num() != Num)
        {
            // A new one, its buffer exactly Num elements (a growing SetNumUninitialized would add 3/8 slack). A kept
            // one has Num elements already: its buffer is kept.
            Out.Reserve(Num);
            Out.SetNumUninitialized(Num);
        }
        return Out;
    }

    template <typename T>
    void RecycledArraysGive(TArray<T>&& InArray)
    {
        // Owned here from now on: freed when this returns unless it is kept, after the lock is released. Evicted
        // arrays likewise (declared before the guard's scope).
        TArray<T> Array = MoveTemp(InArray);
        FRecycledArraysEvicted Evicted;
        const int32 Num = Array.Num();
        if (Num <= 0 || static_cast<int64>(Num) * static_cast<int64>(sizeof(T)) < RS::RecycledArrays::MinKeptBytes)
        {
            return;
        }
        const int64 Bytes = static_cast<int64>(Array.GetAllocatedSize());   // what keeping it holds
        const bool bPoisoned = RecycledArraysPoisonOn();
        if (bPoisoned)
        {
            // Before the lock: a kept array is never written once another thread can take it.
            FMemory::Memset(Array.GetData(), RS::RecycledArrays::PoisonByte, static_cast<SIZE_T>(Num) * sizeof(T));
        }
        bool bSayPoisonKept = false;
        {
            FRecycledArraysStore& S = RecycledArraysStore();
            FScopeLock Guard(&S.Lock);
            ++S.Stats.Gives;
            TRecycledArraysKey<T>* Key = S.bOpen ? S.Of(static_cast<T*>(nullptr)).Find(Num) : nullptr;
            if (Key)
            {
                ++Key->Stats.Gives;
            }
            // Over MaxIdleBytes only because of other keys' idle arrays: those go first. Over it with its own key's
            // alone, or over MaxIdlePerCount: freed, nothing evicted.
            if (!Key || Key->Idle.Num() >= RS::RecycledArrays::MaxIdlePerCount
                || Key->Stats.IdleBytes + Bytes > RS::RecycledArrays::MaxIdleBytes)
            {
                ++S.Stats.GivesFreed;
                if (Key)
                {
                    ++Key->Stats.GivesFreed;
                }
                return;   // the guard goes first, then Array: freed outside the lock
            }
            RecycledArraysEvictForGive(S, Key, Bytes, Evicted);
            Key->Idle.Add(TRecycledArraysKept<T>{ MoveTemp(Array), bPoisoned });
            ++S.Stats.GivesKept;
            ++S.Stats.IdleArrays;
            S.Stats.IdleBytes += Bytes;
            ++Key->Stats.GivesKept;
            ++Key->Stats.IdleArrays;
            Key->Stats.IdleBytes += Bytes;
            if (bPoisoned && !S.bSaidPoisonKept)
            {
                S.bSaidPoisonKept = true;
                bSayPoisonKept = true;
            }
        }
        if (bSayPoisonKept)
        {
            UE_LOG(LogRealisticSensors, Log,
                TEXT("RecycledArrays: poison is on; every array kept from now on is first filled with byte 0x%02X ")
                TEXT("(rs.Debug.PoisonRecycledArrays; the first: %s, %d elements)"),
                RS::RecycledArrays::PoisonByte, RecycledArraysElementName(static_cast<T*>(nullptr)), Num);
        }
    }

    template <typename T>
    RS::RecycledArrays::FKeyStats RecycledArraysKeyStats(int32 Num)
    {
        FRecycledArraysStore& S = RecycledArraysStore();
        FScopeLock Guard(&S.Lock);
        const TRecycledArraysKey<T>* Key = S.Of(static_cast<T*>(nullptr)).Find(Num);
        if (!Key)
        {
            return RS::RecycledArrays::FKeyStats();
        }
        RS::RecycledArrays::FKeyStats Out = Key->Stats;
        Out.bRegistered = true;
        return Out;
    }

    /** Frees every idle array after the lock is released: Shutdown's and EmptyIdle's. */
    void RecycledArraysFreeAll(bool bClose)
    {
        TRecycledArraysByCount<uint8> Uint8;
        TRecycledArraysByCount<uint32> Uint32;
        TRecycledArraysByCount<float> Float;
        TRecycledArraysByCount<FColor> Color;
        TRecycledArraysByCount<FLinearColor> LinearColor;
        {
            FRecycledArraysStore& S = RecycledArraysStore();
            FScopeLock Guard(&S.Lock);
            if (bClose)
            {
                S.bOpen = false;
            }
            S.TakeAllIdle(Uint8, Uint32, Float, Color, LinearColor);
        }
    }
}

namespace RS
{
    namespace RecycledArrays
    {
        FStats GetStats()
        {
            FRecycledArraysStore& S = RecycledArraysStore();
            FScopeLock Guard(&S.Lock);
            return S.Stats;
        }

        FKeyStats GetKeyStatsUint8(int32 Num) { return RecycledArraysKeyStats<uint8>(Num); }
        FKeyStats GetKeyStatsUint32(int32 Num) { return RecycledArraysKeyStats<uint32>(Num); }
        FKeyStats GetKeyStatsFloat(int32 Num) { return RecycledArraysKeyStats<float>(Num); }
        FKeyStats GetKeyStatsColor(int32 Num) { return RecycledArraysKeyStats<FColor>(Num); }
        FKeyStats GetKeyStatsLinearColor(int32 Num) { return RecycledArraysKeyStats<FLinearColor>(Num); }

        void Startup()
        {
            FRecycledArraysStore& S = RecycledArraysStore();
            FScopeLock Guard(&S.Lock);
            S.bOpen = true;
            S.bSaidPoisonKept = false;   // each of the poison's lines once per start
            S.bSaidPoisonedTake = false;
            const int32 IdleArrays = S.Stats.IdleArrays;
            const int64 IdleBytes = S.Stats.IdleBytes;
            S.Stats = FStats();
            S.Stats.IdleArrays = IdleArrays;   // 0 after a Shutdown; kept true if Startup is called on an open store
            S.Stats.IdleBytes = IdleBytes;
        }

        void Shutdown()
        {
            // The idle arrays are moved out under the lock and freed after it.
            RecycledArraysFreeAll(/*bClose*/ true);
        }

        void EmptyIdle()
        {
            RecycledArraysFreeAll(/*bClose*/ false);
        }

        TArray<uint8> TakeUint8(int32 Num) { return RecycledArraysTake<uint8>(Num); }
        TArray<uint32> TakeUint32(int32 Num) { return RecycledArraysTake<uint32>(Num); }
        TArray<float> TakeFloat(int32 Num) { return RecycledArraysTake<float>(Num); }
        TArray<FColor> TakeColor(int32 Num) { return RecycledArraysTake<FColor>(Num); }
        TArray<FLinearColor> TakeLinearColor(int32 Num) { return RecycledArraysTake<FLinearColor>(Num); }

        void Give(TArray<uint8>&& Array) { RecycledArraysGive(MoveTemp(Array)); }
        void Give(TArray<uint32>&& Array) { RecycledArraysGive(MoveTemp(Array)); }
        void Give(TArray<float>&& Array) { RecycledArraysGive(MoveTemp(Array)); }
        void Give(TArray<FColor>&& Array) { RecycledArraysGive(MoveTemp(Array)); }
        void Give(TArray<FLinearColor>&& Array) { RecycledArraysGive(MoveTemp(Array)); }
    }
}
