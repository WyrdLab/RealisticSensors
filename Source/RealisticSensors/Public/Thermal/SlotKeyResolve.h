// SlotKeyResolve.h — pure per-slot-override key resolution (ADR-0022).
// SlotName set → GROUP: every slot index whose name matches. Else → the single
// SlotIndex. Header-only so it is unit-testable without a mesh component.
#pragma once
#include "CoreMinimal.h"

/** The material slot indices one per-slot override or binding key covers
 *  (ADR-0022).
 *  @param SlotNames  The mesh's slot names by index.
 *  @param SlotName   The key's slot name; when not None, it selects every slot
 *                    of that name (compared as FNames, so ignoring case).
 *  @param SlotIndex  The key's slot index, used only when SlotName is None.
 *                    Not checked against SlotNames: a negative or out-of-range
 *                    index is returned as is.
 *  @return Every index whose name equals SlotName, in ascending order (empty
 *          when none does); or just SlotIndex when SlotName is None. */
inline TArray<int32> ResolveOverrideSlotIndices(
    const TArray<FName>& SlotNames, FName SlotName, int32 SlotIndex)
{
    TArray<int32> Out;
    if (!SlotName.IsNone())
    {
        for (int32 i = 0; i < SlotNames.Num(); ++i)
        {
            if (SlotNames[i] == SlotName) { Out.Add(i); }
        }
        return Out;   // name miss → empty (explicit; never silent index fallback)
    }
    Out.Add(SlotIndex);
    return Out;
}
