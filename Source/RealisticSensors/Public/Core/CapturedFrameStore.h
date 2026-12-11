// ==========================================================================
// RealisticSensors Plugin - Captured Frame Store
// ==========================================================================
//
// PURPOSE:
//   A camera frame is exported a few ticks after its capture (its GPU readback lands 3-4 ticks
//   later), and whatever the export reads from the live sensor may have changed in between. A
//   sensor that must export a frame with what was true when it was CAPTURED keeps a copy per frame
//   here: recorded at the capture, taken out by the frame's export.
//
//   Entries are kept in capture order and keyed by frame number. A capture of a number already
//   held replaces that entry (it moves to the newest end); past the capacity the oldest entry is
//   dropped, so a frame that was captured and never exported (a dropped frame) leaves its entry
//   only until it is the oldest of more than Capacity. Taking a frame removes its entry; Find reads
//   it and leaves it. Game thread, like the captures and exports that use it.
//
// ==========================================================================
#pragma once

#include "CoreMinimal.h"

/** Per-frame copies of a value of type T, kept from a frame's capture to its export (see above). */
template <typename T>
class TCapturedFrameStore
{
public:
    /** @param InCapacity  How many entries are kept at most; 1 or more. */
    explicit TCapturedFrameStore(int32 InCapacity)
        : Capacity(FMath::Max(1, InCapacity))
    {
    }

    /**
     * Make Frame's entry, replacing an earlier entry of the same frame number, and drop the oldest
     * entries beyond the capacity. The new entry is default-constructed: the caller fills it in
     * place (a large T is then never copied).
     * @param Frame  The captured frame's number (FSensorTimingInfo::FrameNumber), the key its
     *               export takes the entry by.
     * @return The new entry, valid until the next Capture, Take or Empty.
     */
    T& Capture(int64 Frame)
    {
        Entries.RemoveAll([Frame](const TPair<int64, T>& Entry) { return Entry.Key == Frame; });
        if (Entries.Num() >= Capacity)
        {
            Entries.RemoveAt(0, Entries.Num() - Capacity + 1, EAllowShrinking::No);
        }
        TPair<int64, T>& Entry = Entries.AddDefaulted_GetRef();
        Entry.Key = Frame;
        return Entry.Value;
    }

    /**
     * Move Frame's entry out of the store.
     * @param Frame  The frame being exported.
     * @param Out    Receives the entry's value (moved); untouched when there is none.
     * @return false when no capture recorded Frame (never captured, dropped past the capacity,
     *         already taken, or emptied).
     */
    bool Take(int64 Frame, T& Out)
    {
        const int32 Index = Entries.IndexOfByPredicate([Frame](const TPair<int64, T>& Entry) { return Entry.Key == Frame; });
        if (Index == INDEX_NONE)
        {
            return false;
        }
        Out = MoveTemp(Entries[Index].Value);
        Entries.RemoveAt(Index, 1, EAllowShrinking::No);
        return true;
    }

    /**
     * Frame's entry, left in the store: for a frame exported in more than one step, each step but the
     * last reads it here and the last takes it (the DVS: its source RGB, then its batch).
     * @param Frame  The frame being exported.
     * @return The entry, valid until the next Capture, Take or Empty; null when no capture recorded Frame
     *         (as Take's false).
     */
    const T* Find(int64 Frame) const
    {
        const TPair<int64, T>* Entry = Entries.FindByPredicate([Frame](const TPair<int64, T>& E) { return E.Key == Frame; });
        return Entry ? &Entry->Value : nullptr;
    }

    /** Drop every entry: the frames they belong to will not be exported (teardown, a readback
     *  reset). */
    void Empty() { Entries.Empty(); }

    /** @return The number of entries held. */
    int32 Num() const { return Entries.Num(); }

    /** @param Frame  A frame number.
     *  @return true when an entry for Frame is held. */
    bool Contains(int64 Frame) const
    {
        return Entries.ContainsByPredicate([Frame](const TPair<int64, T>& Entry) { return Entry.Key == Frame; });
    }

    /** @return The most entries kept at once. */
    int32 GetCapacity() const { return Capacity; }

private:
    /** Oldest capture first. */
    TArray<TPair<int64, T>> Entries;
    int32 Capacity;
};
