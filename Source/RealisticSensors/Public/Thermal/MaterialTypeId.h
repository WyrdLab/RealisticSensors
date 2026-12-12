// MaterialTypeId.h — pure encode/decode for the `debug_material_type` GT mask
// (ADR-0023). Header-only so it is unit-testable without a sensor or a render
// target (mirrors SlotKeyResolve.h).
//
// The material-type id is produced by a GATED SECOND capture pass (seg-style
// dual-pass), NOT by riding the main thermal pass: `M_ThermalPass` is Opaque and
// emissive-only, so the main RGBA16f pass has no material-writable free channel
// (RGB = ε/T/F_sky; A is emergent coverage). When the channel is requested,
// `M_ThermalPass` itself writes the id to emissive in place of the result of
// `MF_ThermalEncode` (its scalars `bEmitMaterialId` and `MaterialTypeId`) into a
// second RT; the C++ reads that RT's R channel:
//
//   round(R) = 0 -> 0  Background   (the id RT clears to 0 — the id encodes validity)
//   round(R) = 1 -> 1  Untyped      (valid, but no library material type:
//                                    inline / fallback / ambient / actor-default)
//   round(R) >= 2-> library material type at index round(R) - 2
//
// Reserving 1 for untyped (and starting library types at 2) is the ADR-0023 fix to
// the earlier `1+typeIndex` scheme (ADR-0023 records it), which aliased untyped-valid pixels — every MID
// that never sets the param renders id=1 — onto the FIRST library type. Exact in
// 16-bit float for ids up to 2048.
#pragma once

#include "CoreMinimal.h"

namespace RS { namespace MaterialTypeId {

/** No thermal data (id sample < 0.5 — the id RT's clear value). */
inline constexpr int32 Background = 0;
/** Valid pixel with no library material type (the default `MaterialTypeId`). */
inline constexpr int32 Untyped = 1;
/** The id of library type at `Types` index 0; type index i is `FirstType + i`. */
inline constexpr int32 FirstType = 2;

/** The `MaterialTypeId` scalar value for a library type at its raw `Types` index.
 *  @param LibraryIndex  The type's index in the library's `Types`. Not checked:
 *                       a negative index gives Untyped, Background or a negative
 *                       id, and an index above 2046 gives an id the 16-bit id
 *                       target cannot hold exactly.
 *  @return FirstType + LibraryIndex. */
inline int32 EncodeLibraryIndex(int32 LibraryIndex)
{
    return FirstType + LibraryIndex;
}

/** Decode a raw id-pass channel sample (the second-pass emissive R) to an integer
 *  id. Sample < 0.5 => Background, and so is a non-finite sample: a NaN is not < 0.5
 *  and neither is +Inf, and RoundToInt has no answer for either, while a pixel that
 *  carries no number carries no material.
 *  @param Sample  The id pass's R channel at one pixel. A finite sample at or above
 *                 2^30 is past RoundToInt's range here; the 16-bit id target holds at
 *                 most 65504, so the sensor never reads one.
 *  @return Background (0) when Sample < 0.5 (negative samples included) or is not
 *          finite (NaN, +Inf); otherwise Sample rounded to the nearest integer. */
inline int32 DecodeIdSample(float Sample)
{
    return (Sample < 0.5f || !FMath::IsFinite(Sample)) ? Background : FMath::RoundToInt(Sample);
}

/** Library `Types` index for a decoded id, or INDEX_NONE if it is not a library
 *  type (Background or Untyped).
 *  @param Id  A decoded id (DecodeIdSample).
 *  @return Id - FirstType when Id >= FirstType, not checked against the
 *          library's size; INDEX_NONE for any smaller Id. */
inline int32 LibraryIndexForId(int32 Id)
{
    return (Id >= FirstType) ? (Id - FirstType) : INDEX_NONE;
}

} } // namespace RS::MaterialTypeId
