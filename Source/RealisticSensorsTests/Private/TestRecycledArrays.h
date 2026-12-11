// The tests' hold on RS::RecycledArrays (Core/RecycledArrays.h): one process runs every test, and the recycler and
// rs.Debug.PoisonRecycledArrays are process-wide, so a test that uses them resets both at its start and its end
// (FScopedRecycler). Reset is the module's own path: Shutdown, then Startup.
#pragma once

#include "CoreMinimal.h"
#include "Core/RecycledArrays.h"
#include "HAL/IConsoleManager.h"

namespace RealisticSensorsTests
{
    /** Empty the recycler and zero its counters, as a module shutdown and startup do. */
    inline void ResetRecycler()
    {
        RS::RecycledArrays::Shutdown();
        RS::RecycledArrays::Startup();
    }

    /** A test's use of the recycler: reset, and rs.Debug.PoisonRecycledArrays set to bPoison at code priority, at
     *  construction; reset, and the variable put back as it was, when it goes. The value is set explicitly either way:
     *  a run that set the variable process-wide (at launch, for a poisoned run) still gets a "no poison" half that
     *  has none (lifting the code layer, Unset, would bring the outer value back instead).
     *  bPoisonFound is false when the variable does not exist (a shipping build: no test runs there) or did not take
     *  the value (set at a higher priority than code, from the console). */
    struct FScopedRecycler
    {
        explicit FScopedRecycler(bool bPoison = false)
        {
            ResetRecycler();
            Var = IConsoleManager::Get().FindConsoleVariable(TEXT("rs.Debug.PoisonRecycledArrays"));
            if (Var)
            {
                PreviousValue = Var->GetInt();
                bPreviousByCode = (Var->GetFlags() & ECVF_SetByMask) == ECVF_SetByCode;
                Var->Set(bPoison ? 1 : 0, ECVF_SetByCode);
                bPoisonFound = Var->GetInt() == (bPoison ? 1 : 0);
            }
        }
        ~FScopedRecycler()
        {
            if (Var)
            {
                if (bPreviousByCode)
                {
                    Var->Set(PreviousValue, ECVF_SetByCode);
                }
                else
                {
                    Var->Unset(ECVF_SetByCode);   // the value of the priority below code, as before this scope
                }
            }
            ResetRecycler();
        }
        FScopedRecycler(const FScopedRecycler&) = delete;
        FScopedRecycler& operator=(const FScopedRecycler&) = delete;

        bool bPoisonFound = false;

    private:
        IConsoleVariable* Var = nullptr;
        int32 PreviousValue = 0;
        bool bPreviousByCode = false;
    };

    /** Count arrays of Num elements of T kept in the recycler: taken (new, the count registered) and given back, so
     *  filled with the poison byte when the poison is on.
     *  @param Num    Element count; at least RS::RecycledArrays::MinKeptBytes of T, or nothing is kept.
     *  @param Count  Arrays. */
    template <typename T>
    void PreloadRecycler(int32 Num, int32 Count)
    {
        TArray<TArray<T>> Arrays;
        for (int32 i = 0; i < Count; ++i)
        {
            Arrays.Add(RS::RecycledArrays::Take<T>(Num));
        }
        for (TArray<T>& A : Arrays)
        {
            RS::RecycledArrays::Give(MoveTemp(A));
        }
    }

    /** Count arrays of Num elements of T kept in the recycler filled with zeros, what fresh pages gave a taker
     *  before the recycler: the reference run of a test under poison takes these, so an element its taker does not
     *  write reads 0 there and the poison byte in the poisoned run. Needs the poison off (FScopedRecycler(false)).
     *  @param Num    Element count; at least RS::RecycledArrays::MinKeptBytes of T, or nothing is kept.
     *  @param Count  Arrays. */
    template <typename T>
    void PreloadRecyclerZeroed(int32 Num, int32 Count)
    {
        TArray<TArray<T>> Arrays;
        for (int32 i = 0; i < Count; ++i)
        {
            Arrays.Add(RS::RecycledArrays::Take<T>(Num));
            FMemory::Memzero(Arrays.Last().GetData(), static_cast<SIZE_T>(Num) * sizeof(T));
        }
        for (TArray<T>& A : Arrays)
        {
            RS::RecycledArrays::Give(MoveTemp(A));
        }
    }

    /** Whether every byte of Array is RS::RecycledArrays::PoisonByte. */
    template <typename T>
    bool IsAllPoison(const TArray<T>& Array)
    {
        const uint8* Bytes = reinterpret_cast<const uint8*>(Array.GetData());
        const int64 Num = static_cast<int64>(Array.Num()) * sizeof(T);
        for (int64 i = 0; i < Num; ++i)
        {
            if (Bytes[i] != RS::RecycledArrays::PoisonByte)
            {
                return false;
            }
        }
        return true;
    }
}
