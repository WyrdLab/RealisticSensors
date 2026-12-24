// ThermalRenderSet.h — "which actors did this thermal frame actually draw?", as a pure function.
//
// WHY THIS EXISTS. Two thermal captures at the same pose, the same
// hour and the same config can still differ, because the foliage/grass residency race adds or
// drops actors between them. Nothing on disk said so, so the difference read as physics — a night
// frame's vegetation share differing from a day frame's looked like a thermal result rather than
// a different set of meshes having been drawn.
//
// This is an INSTRUMENT, not a fix: it changes no residency behaviour, waits for nothing, and
// forces nothing. It records which actors the resolve walk gave values to, so that two frames are
// DISTINGUISHABLE on disk: equal `render_set_hash` and equal `render_set_count` means the same
// set of actors was drawn.
#pragma once

#include "CoreMinimal.h"

namespace RS::Thermal
{
    /** splitmix64's finalizer over one actor NAME — the per-element mix the render-set accumulator
     *  sums.
     *
     *  THE NAME'S CRC, NOT `GetTypeHash(FName)`. An FName's hash is a per-process interning
     *  artefact: it depends on what else the editor happened to intern first, so the same scene
     *  captured in two runs would produce two different hashes and EVERY day-vs-night comparison
     *  would read as a residency mismatch — the exact false positive this instrument exists to
     *  rule out. `FCrc::StrCrc32` of the string is stable across processes and across machines.
     *
     *  The mixer constants are splitmix64's, the same ones `FThermalDetectorStack::PatternHash`
     *  uses, so this codebase has ONE spelling of "mix an integer" rather than two.
     *  @param ActorName  The name to hash; the CRC is of its characters, case included.
     *  @return splitmix64's finalizer applied to
     *          FCrc::StrCrc32(ActorName) + 0x9E3779B97F4A7C15. */
    FORCEINLINE uint64 RenderSetNameHash(const FString& ActorName)
    {
        uint64 z = uint64(FCrc::StrCrc32(*ActorName)) + 0x9E3779B97F4A7C15ULL;
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
        z ^= (z >> 31);
        return z;
    }

    /** Fold one actor into a running render-set accumulator.
     *
     *  A SUM, NOT A ROLLING HASH, AND THAT IS THE DESIGN. `ActorMIDBindings` is an array whose
     *  order follows registration and rescans, so two captures of the IDENTICAL set can walk it in
     *  different orders. A rolling hash would report that reordering as a residency change, which
     *  is a false positive in the one instrument whose whole job is to tell a residency change
     *  from a physics change. Summing a strong per-name mix is order-independent by construction.
     *
     *  What a sum gives up is collision resistance against an ADVERSARIAL set — irrelevant here,
     *  since nothing is choosing actor names to collide. What it still separates: an actor added
     *  or removed (the count moves too), and an actor swapped for a differently-named one at the
     *  same count. What it cannot separate: two actors swapping names with each other.
     *  @param InOutHash            The running hash (the frame's `render_set_hash`); gains
     *                              RenderSetNameHash("<Identity>#<NumComponents>"), wrapping
     *                              modulo 2^64.
     *  @param InOutCount           The running count of identities folded (`render_set_count`);
     *                              gains 1.
     *  @param InOutComponentCount  The running count of components
     *                              (`render_set_component_count`); gains NumComponents.
     *  @param Identity             The member's identity string.
     *  @param NumComponents        How many components drew through this member in this walk;
     *                              folded into the hash as well as counted. */
    FORCEINLINE void AccumulateRenderSet(uint64& InOutHash, int32& InOutCount,
                                         int32& InOutComponentCount,
                                         const FString& Identity, int32 NumComponents)
    {
        // THE COMPONENT COUNT IS FOLDED INTO THE HASH, not merely reported beside it — and that
        // is the whole point of the second round. A member is keyed per (actor, MATERIAL TYPE),
        // so every grass HISM on `Landscape_2` collapses to ONE key, and the key survives while
        // ANY of its components still resolves. Folding identity alone therefore produced a hash
        // that was CONSTANT across the residency race it exists to detect (measured on M1: count
        // 153, unchanged over f22-f30, day and night). Folding `identity#N` makes a member that
        // lost a component a different member.
        InOutHash += RenderSetNameHash(Identity + TEXT("#") + FString::FromInt(NumComponents));
        ++InOutCount;
        InOutComponentCount += NumComponents;
    }

    /** NAME STABILITY, stated because it bounds what a cross-run comparison means. The identity
     *  folded above is, for a tagged per-actor binding, the actor's `AActor::GetName()`, and for a
     *  member, `<addressable name>/<pooled key's Name>` with the addressable name its `RS_Name:`
     *  tag value, else its FName (`RS::Thermal::MakeActorKeyName`; UThermalSensor::
     *  FoldRenderSetAfterWalk). An actor's name is stable when it is PLACED (it is the name saved in
     *  the level), so two runs of the same level agree. A SPAWNED actor gets a numbered name
     *  (`BP_Thing_C_0`, `_1`, …) assigned in spawn order, so a scene that spawns its content can
     *  differ between runs for a reason that is not a residency change. M1's content is placed. A
     *  stage that spawns compares across runs only through members tagged `RS_Name:`; a per-actor
     *  binding's identity ignores the tag. */
}
