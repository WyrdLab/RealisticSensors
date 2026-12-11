// ThermalActorPatternMeanBudget.h
//
// The ISM/HISM instance budgets of UThermalWorldSubsystem::ComputeActorSunPatternMean and the signature
// hash its table cache keys on. Private to the module; shared with the console probe that measures them
// (`rs.Thermal.ProbePatternMeanCost`, ThermalConsoleCommands.cpp), so the probe reports the strides the
// build actually uses.
#pragma once

#include "CoreMinimal.h"

namespace RsThermalPatternMean
{
    /** Per-COMPONENT fold budget when folding ISM/HISM instances (instances x the mesh's baked
     *  bins, ADR-0038 — it was instances x LOD0 triangles while the build read triangles). Past it
     *  the instances are strided uniformly and the mean becomes an approximation over the sampled
     *  subset. The table is built at most once per pose change; one bin fold is a 3-vector scale,
     *  a quaternion rotate and an octahedral bin index — MEASURED in
     *  RealisticSensors.Thermal.MeshSunTableParity (its log states ns per fold), so 4M folds is a
     *  sub-second one-off, while a 50k-instance field of a 1000-bin mesh (50M) is not. */
    inline constexpr int32 ActorNormalMaxBinFolds = 4000000;

    /** The uniform instance stride the pattern-mean build applies to an ISM/HISM whose
     *  instances x baked bins exceed the budget above. BOTH passes call it: the build
     *  folds every Stride-th instance, and the SIGNATURE hashes every Stride-th instance
     *  too — otherwise a 50k-instance field pays a full instance walk on EVERY capture to
     *  key a table built from a sample of it, which is the cost the budget exists to bound.
     *  CONSEQUENCE, stated because it is a real gap: an instance that moves between two
     *  stride samples does not change the signature and the table is not rebuilt. That is
     *  the same bound the mean itself already carries — it is an approximation over exactly
     *  this subset — not a new one. The instance COUNT is hashed unstrided by the caller, so
     *  adding or removing one instance always rebuilds. */
    inline int32 RsInstanceStride(int32 NumInst, int32 BinsPerInstance, int64& OutTotalFolds)
    {
        OutTotalFolds = (int64)NumInst * (int64)FMath::Max(1, BinsPerInstance);
        if (OutTotalFolds <= (int64)ActorNormalMaxBinFolds) { return 1; }
        return (int32)FMath::DivideAndRoundUp(OutTotalFolds, (int64)ActorNormalMaxBinFolds);
    }

    /** The SIGNATURE walk's own cap (review A4): at most this many instances of one ISM/HISM are
     *  hashed per call, however many the fold samples. The fold budget above is per REBUILD (once
     *  per pose change); the signature walk runs on EVERY call, i.e. every capture, for every member
     *  key of the actor — so it is bounded on its own. Before ADR-0038 both used the triangle
     *  budget's stride; the bin budget folds more instances (bins < triangles), and hashing all of
     *  those every capture was the per-capture regression this cap removes (numbers:
     *  rs.Thermal.ProbePatternMeanCost on M1, ADR-0038 Consequences).
     *  CONSEQUENCE: an instance the fold measures but the signature does not sample can be
     *  re-posed without a rebuild — the same gap RsInstanceStride states, at a coarser stride. The
     *  instance COUNT is still hashed unstrided. */
    inline constexpr int32 ActorNormalMaxSignatureInstances = 2048;

    inline int32 RsSignatureStride(int32 NumInst, int32 FoldStride)
    {
        return FMath::Max(FoldStride, FMath::DivideAndRoundUp(NumInst, ActorNormalMaxSignatureInstances));
    }

    /** Fold one float into a cache signature at ~1e-4 resolution: fine enough that a real pose
     *  change always rebuilds (the fence rotates 45 deg), coarse enough that float jitter in a
     *  quaternion cannot restart the build every capture. */
    FORCEINLINE uint32 RsHashQuantised(uint32 Seed, double V)
    {
        return HashCombine(Seed, (uint32)FMath::RoundToInt(V * 10000.0));
    }
}
