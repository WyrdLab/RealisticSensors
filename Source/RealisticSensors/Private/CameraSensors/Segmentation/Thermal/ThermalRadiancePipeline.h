// Thermal radiance pipeline — the CPU stages that turn the decoded thermal
// G-buffer (ε, T_surf, F_sky) into a measured apparent-temperature image.
//
// Refactored in place: these were one fused loop inside
// a frame's computing (ThermalFrameCompute.cpp). Split into named stages so the
// radiance seam (CONTEXT.md § "Radiance & sensor pipeline") is explicit and the
// spectral ladder (R-grey → R-band → R-spectral) has somewhere to plug in:
//
//   RadianceModel (physics)  →  DetectorStack (hardware)  →  Display (view)
//
// Pure structs by design: the R-band
// Widger-Woodall LUT (Slice 1) is validated offline against a Python reference
// before it touches an expensive UE round-trip.
#pragma once

#include "CoreMinimal.h"
#include "Math/RandomStream.h"
#include "CameraSensors/Segmentation/Thermal/ThermalInBandLUT.h"
#include <limits>   // std::numeric_limits<float>::quiet_NaN() — dead-pixel "Dead" mode

// ---------------------------------------------------------------------------
// RadianceModel — the physics filter on top of thermal STATE.
// ---------------------------------------------------------------------------

/** One pixel's radiance and its apparent temperature.
 *  Radiance is the native currency L (R-grey: Kelvin⁴ with σ absorbed; R-band:
 *  in-band radiance W/m²·sr). ApparentTempC is P⁻¹(L). */
struct FThermalRadianceResult
{
    float Radiance;       // native radiance L (units depend on SpectralMode)
    float ApparentTempC;  // P⁻¹(L): blackbody temp producing L in this band, °C
};

// The radiance fidelity ladder, one rung at a time (CONTEXT.md):
//   R-grey  — P(T) = σ·T⁴ (σ absorbed → work in Kelvin⁴). Degenerate K=1 case.
//   R-band  — P(T) = ∫_band B(λ,T)dλ via the Widger-Woodall LUT (ThermalInBandLUT.h).
// Built once per capture from the sensor config; the per-pixel Evaluate is a pure
// function of (T_surf, ε, F_sky) + two precomputed environment endpoints.
struct FThermalRadianceModel
{
    bool bRBand = false;        // false → R-grey (default); true → R-band
    FThermalInBandLUT BandLUT;  // valid only when bRBand

    void InitRGrey() { bRBand = false; }

    // DEBT(perf): the LUT is rebuilt each capture (cheap: 501 Widger-Woodall evals).
    // R-band is opt-in, not the hot default; cache on the sensor when it earns it.
    void InitRBand(float BandLowMicrons, float BandHighMicrons)
    {
        bRBand = true;
        const float Lo = FMath::Min(BandLowMicrons, BandHighMicrons);
        const float Hi = FMath::Max(BandLowMicrons, BandHighMicrons);
        BandLUT.Build(double(Lo) * 1e-6, double(Hi) * 1e-6, 200.0f, 450.0f, 501);
    }

    // Environment endpoint for temperature T_C in the mode's native units:
    // Kelvin⁴ for R-grey, in-band radiance for R-band. The caller precomputes the
    // sky/air endpoints ONCE per capture and passes them into Evaluate.
    float EnvEndpoint(float T_C) const
    {
        const float T_K = T_C + 273.15f;
        if (bRBand)
        {
            return BandLUT.RadianceAtK(T_K);
        }
        return T_K * T_K * T_K * T_K;
    }

    // Evaluate at-surface radiance + apparent temperature for one pixel.
    //   L     = ε·P(T_surf) + (1−ε)·P_env,  P_env = F_sky·SkyEndpoint + (1−F_sky)·AirEndpoint
    //   T_app = P⁻¹(L)
    // The ε ≥ 0.99 opaque fast-path returns T_surf directly: P(T_env) drops out, the
    // inverse is exact, and skipping the round-trip avoids drift (R-grey: bit-identical
    // to the pre-refactor code; R-band: avoids LUT-interpolation round-trip error).
    //
    // NOTE: NETD / detector noise is NOT applied here — that is the DetectorStack,
    // in the measured (apparent-T) domain.
    FThermalRadianceResult Evaluate(
        float T_surfaceC, float Eps, float Fsky,
        float SkyEndpoint, float AirEndpoint) const
    {
        FThermalRadianceResult Out;
        const float T_surfK = T_surfaceC + 273.15f;

        if (Eps >= 0.99f)
        {
            // Opaque: radiance is the pure surface term; apparent == surface.
            Out.Radiance      = bRBand ? BandLUT.RadianceAtK(T_surfK)
                                       : T_surfK * T_surfK * T_surfK * T_surfK;
            Out.ApparentTempC = T_surfaceC;
            return Out;
        }

        return Balance(T_surfaceC, Eps, Fsky * SkyEndpoint + (1.0f - Fsky) * AirEndpoint);
    }

    // The balance itself, with no opaque shortcut: L = ε·P(T_surf) + (1−ε)·P_env. A mirroring pixel (RS ADR-0060) comes
    // here directly: its ε moves with the view through 0.99, and the shortcut's step (up to 1 % of the environment's
    // difference) would draw an edge across a smooth surface.
    FThermalRadianceResult Balance(float T_surfaceC, float Eps, float P_env) const
    {
        FThermalRadianceResult Out;
        const float T_surfK = T_surfaceC + 273.15f;

        if (bRBand)
        {
            const float P_surf = BandLUT.RadianceAtK(T_surfK);
            Out.Radiance      = Eps * P_surf + (1.0f - Eps) * P_env;
        }
        else
        {
            const float T_surfK4 = T_surfK * T_surfK * T_surfK * T_surfK;
            Out.Radiance      = Eps * T_surfK4 + (1.0f - Eps) * P_env;
        }

        Out.ApparentTempC = ApparentTempC(Out.Radiance);
        return Out;
    }

    // The blackbody temperature, °C, that gives a radiance in the mode's native units.
    float ApparentTempC(float Radiance) const
    {
        return bRBand ? BandLUT.ApparentTempK(Radiance) - 273.15f : FMath::Pow(Radiance, 0.25f) - 273.15f;
    }
};

// ---------------------------------------------------------------------------
// DetectorStack — sensor non-idealities, ordered toggleable passes.
// ---------------------------------------------------------------------------

// Applied in the MEASURED (apparent-T, °C) domain, not on raw radiance: NETD is
// a temperature-referenced spec (mK), so an LWIR microbolometer's noise lives
// here (Plan-2 decision 2026-06-26; CONTEXT.md detector-stack note amended to match).
//
// ORDER (physical signal chain — Plan 2 Slice 2 spec §1.1):
//   MTF/optics blur → gain/offset (FPN) → NETD read-noise → dead pixels
// Each stage is independently toggleable per sensor and defaults OFF, so an
// all-off stack is the identity (measured == clean). Slice 2a implements the
// whole-image pass + NETD (moved here) + dead pixels; MTF + FPN are Slice 2b.
//
// FIXED-PATTERN DETERMINISM (spec §3): FPN and dead-pixel patterns are FROZEN per
// sensor — the same sites/values every frame, like real hardware. They use a
// STATELESS per-pixel hash of (FixedPatternSeed, pixelIndex, stageChannel), NOT a
// sequential RNG: stateless + order-independent + portable to a non-UE offline
// post-process (the "both" decision — same pattern reproducible in any language).
// NETD is the exception: it is *temporal* read-noise, re-rolled each frame via the
// caller's NoiseRNG, and is NOT part of the reproducible fixed-pattern contract.
struct FThermalDetectorStack
{
    // --- MTF / optics blur (Slice 2b, deterministic spatial) ---
    bool  bEnableMTF        = false;
    float MTFSigmaPixels    = 0.0f; // Gaussian PSF σ in pixels; ≤ 0 → identity

    // --- Gain/offset FPN (Slice 2b, frozen) ---
    bool  bEnableFPN        = false;
    float FPNGainSigma      = 0.0f; // fixed gain spread (fraction)
    float FPNOffsetSigmaC   = 0.0f; // fixed offset spread (°C)

    // --- NETD (temporal read noise) ---
    float NETD_C = 0.0f;            // Gaussian read-noise σ in °C; ≤ 0 → passthrough

    // --- Dead pixels (Slice 2a, frozen) ---
    bool  bEnableDeadPixels = false;
    float DeadPixelFraction = 0.0f; // 0..1 of the FULL W·H grid (spec §5.1)
    int32 FixedPatternSeed  = 1;    // seeds the stateless hash
    // Resolved stuck value the caller fills from Config (Min/MaxDisplayTemp_C + mode);
    // header stays UE-type-free apart from FRandomStream so it g++-compiles offline.
    enum class EDeadMode : uint8 { StuckCold, StuckHot, Dead };
    EDeadMode DeadMode      = EDeadMode::StuckCold;
    float DeadStuckValueC   = 0.0f; // value emitted at a dead+valid pixel (NaN for Dead mode)

    bool AnyStageEnabled() const
    {
        return (bEnableMTF && MTFSigmaPixels > 0.0f)
            || (bEnableFPN && (FPNGainSigma > 0.0f || FPNOffsetSigmaC > 0.0f))
            || NETD_C > 0.0f
            || bEnableDeadPixels;
    }

    // ---- Stateless fixed-pattern hash (spec §3/§6 — the offline contract). ----
    // splitmix64 finalizer over a mix of (seed, index, channel). The constants and
    // the top-24-bit → [0,1) extraction are the ENTIRE contract; an offline tool in
    // any language reproduces the identical pattern. Do NOT change without updating
    // the spec §6 pseudocode (the downstream analysis pipeline pins to it).
    // NOTE: channel assignments — 0 = dead mask; 1..4 = FPN gain/offset (Slice 2b).
    static uint64 PatternHash(int32 Seed, int32 Index, int32 Channel)
    {
        uint64 z = (uint64(uint32(Seed)) << 32)
                 ^ (uint64(uint32(Index))   * 0x9E3779B1u)
                 ^ (uint64(uint32(Channel)) * 0x85EBCA77u);
        z += 0x9E3779B97F4A7C15ULL;
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
        z ^=  (z >> 31);
        return z;
    }
    static float PatternUniform01(int32 Seed, int32 Index, int32 Channel)
    {
        return float(PatternHash(Seed, Index, Channel) >> 40) * (1.0f / 16777216.0f); // [0,1)
    }
    // Standard-normal sample from two independent hash channels (Box-Muller). Used for
    // FPN gain (channels 1,2) and offset (channels 3,4) — frozen per (seed,pixel).
    static float PatternGauss(int32 Seed, int32 Index, int32 ChA, int32 ChB)
    {
        const float u1 = FMath::Max(PatternUniform01(Seed, Index, ChA), 1e-7f);
        const float u2 = PatternUniform01(Seed, Index, ChB);
        return FMath::Sqrt(-2.0f * FMath::Loge(u1)) * FMath::Cos(UE_TWO_PI * u2);
    }

    // Separable Gaussian blur of an apparent-T raster IN PLACE, NaN- AND border-aware:
    // each output is Σ(w·valid in-bounds tap)/Σ(w over the same), so NaN holes and the
    // image border do not bias the result inward. A NaN center stays NaN (the optics
    // can't invent a reading on an unlabeled pixel). Two passes (H then V) via scratch.
    // NOTE: separable-with-renormalization approximates a true 2D renormalized kernel
    // only near holes/borders; away from holes they coincide. Plausible-model rung.
    static void BlurSeparable(TArray<float>& InOut, int32 W, int32 H, float Sigma)
    {
        if (Sigma <= 0.0f || W <= 0 || H <= 0) { return; }
        const int32 R = FMath::CeilToInt(3.0f * Sigma);
        TArray<float> Wt; Wt.SetNumUninitialized(R + 1);
        for (int32 k = 0; k <= R; ++k) { Wt[k] = FMath::Exp(-0.5f * float(k * k) / (Sigma * Sigma)); }

        TArray<float> Tmp; Tmp.SetNumUninitialized(InOut.Num());

        auto Pass = [&](const TArray<float>& Src, TArray<float>& Dst, bool bHoriz)
        {
            for (int32 y = 0; y < H; ++y)
            for (int32 x = 0; x < W; ++x)
            {
                const int32 c = y * W + x;
                if (FMath::IsNaN(Src[c])) { Dst[c] = Src[c]; continue; } // hole stays a hole
                float acc = 0.0f, wsum = 0.0f;
                for (int32 k = -R; k <= R; ++k)
                {
                    const int32 xx = bHoriz ? x + k : x;
                    const int32 yy = bHoriz ? y : y + k;
                    if (xx < 0 || xx >= W || yy < 0 || yy >= H) { continue; } // border: drop tap
                    const float v = Src[yy * W + xx];
                    if (FMath::IsNaN(v)) { continue; }                       // NaN tap: drop
                    const float w = Wt[FMath::Abs(k)];
                    acc += w * v; wsum += w;
                }
                Dst[c] = (wsum > 0.0f) ? (acc / wsum) : Src[c];
            }
        };
        Pass(InOut, Tmp, true);   // horizontal → Tmp
        Pass(Tmp, InOut, false);  // vertical   → InOut
    }

    // Per-pixel NETD primitive (verbatim from the pre-refactor loop). Kept for the
    // whole-image pass below; the old call site is gone (NETD now lives in the stack).
    float ApplyNETD(float ApparentTempC, FRandomStream& RNG) const
    {
        if (NETD_C <= 0.0f)
        {
            return ApparentTempC;
        }
        const float U1 = FMath::Max(RNG.FRand(), 1e-8f);
        const float U2 = RNG.FRand();
        const float GaussNoise = FMath::Sqrt(-2.0f * FMath::Loge(U1)) * FMath::Cos(UE_TWO_PI * U2);
        return ApparentTempC + NETD_C * GaussNoise;
    }

    // Run the ordered stack over an entire apparent-T raster IN PLACE.
    //   InOut    — measured raster (starts as a copy of the clean apparent-T image)
    //   ValidMask— ValidMask[i] == false where the pixel is the NaN "unlabeled" sentinel;
    //              a detector artifact must never invent a reading there nor erase the NaN.
    //   Width/Height — the focal-plane grid (the raster the frame's pixels landed at).
    //   NoiseRNG — per-frame temporal stream for NETD only.
    // Order: (MTF → FPN — Slice 2b) → NETD → dead pixels. NaN pixels pass through every stage.
    void ApplyImage(TArray<float>& InOut, const TArray<bool>& ValidMask,
                    int32 Width, int32 Height, FRandomStream& NoiseRNG) const
    {
        const int32 N = InOut.Num();

        // --- MTF / optics blur (deterministic; spatial; FIRST in the chain) ---
        // Blurs the scene before the detector reads it; must precede read-noise so the
        // noise is not spatially correlated (spec §1.1).
        if (bEnableMTF && MTFSigmaPixels > 0.0f)
        {
            BlurSeparable(InOut, Width, Height, MTFSigmaPixels);
        }

        // --- Gain/offset FPN (frozen; per valid pixel) ---
        // measured = gain·measured + offset, gain≈1±σ_gain, offset≈0±σ_off, frozen per
        // (seed,pixel) via the stateless hash (channels 1..4). NOTE: channels — 1,2 = gain
        // Box-Muller pair; 3,4 = offset pair (the offline-contract assignment, spec §6).
        if (bEnableFPN && (FPNGainSigma > 0.0f || FPNOffsetSigmaC > 0.0f))
        {
            for (int32 i = 0; i < N; ++i)
            {
                if (!ValidMask[i]) { continue; }
                const float Gain   = 1.0f + FPNGainSigma   * PatternGauss(FixedPatternSeed, i, 1, 2);
                const float Offset =        FPNOffsetSigmaC * PatternGauss(FixedPatternSeed, i, 3, 4);
                InOut[i] = Gain * InOut[i] + Offset;
            }
        }

        // --- NETD read-noise (temporal; per valid pixel) ---
        if (NETD_C > 0.0f)
        {
            for (int32 i = 0; i < N; ++i)
            {
                if (ValidMask[i])
                {
                    InOut[i] = ApplyNETD(InOut[i], NoiseRNG);
                }
            }
        }

        // --- Dead pixels (frozen; full-grid hash threshold; applied LAST) ---
        if (bEnableDeadPixels && DeadPixelFraction > 0.0f)
        {
            for (int32 i = 0; i < N; ++i)
            {
                // Dead SITE is grid-fixed: decided by the hash alone, not the
                // per-frame valid set. Emit the stuck value only where the pixel is valid;
                // a dead site on an unlabeled (NaN) pixel keeps the sentinel.
                if (ValidMask[i] && PatternUniform01(FixedPatternSeed, i, 0) < DeadPixelFraction)
                {
                    InOut[i] = (DeadMode == EDeadMode::Dead)
                                 ? std::numeric_limits<float>::quiet_NaN()
                                 : DeadStuckValueC;
                }
            }
        }
    }
};

// ---------------------------------------------------------------------------
// Display — the VIEW leg: how a measured field becomes a display window for
// normalization/colorize. The third stage of RadianceModel → DetectorStack →
// Display (header comment). Plan 2 rung (b).
// ---------------------------------------------------------------------------
//
// Owns only WINDOW resolution (the [min,max] a temperature channel normalizes
// against). Palette + polarity stay in RS::Thermal::ValueToColor (they need UE
// FColor/HSV); this struct is the UE-light, offline-checkable math — the AGC
// window is a pure function of the field, like the detector hash is of (seed,i).
//
// Two modes:
//   Manual — the static [MinDisplayTemp_C, MaxDisplayTemp_C] window (legacy default).
//   AGC    — auto-gain: percentile-CLIP of the scene, the robust real-camera form.
//            A bare min/max window would be blown out by a single outlier (a
//            StuckCold dead pixel at −30, a hot spec); the low/high percentiles
//            ignore the tails, so contrast tracks the bulk of the scene.
struct FThermalDisplay
{
    enum class EWindowMode : uint8 { Manual, AGC };
    EWindowMode WindowMode = EWindowMode::Manual;

    // Manual window (the existing static knobs, mirrored from Config).
    float ManualMinC = -10.0f;
    float ManualMaxC =  50.0f;

    // AGC percentile-clip params (fractions in [0,1]).
    float AGCLowPercentile  = 0.02f;  // 2nd percentile → window low
    float AGCHighPercentile = 0.98f;  // 98th percentile → window high
    float AGCMinSpanC       = 1.0f;   // floor on (high−low) so a flat scene can't divide-by-tiny

    // Resolve the [min,max] display window for a field. NaN pixels are excluded.
    // Manual → the static knobs; AGC → percentile-clip over the finite values.
    void ResolveWindow(const TArray<float>& Field, float& OutMin, float& OutMax) const
    {
        if (WindowMode != EWindowMode::AGC)
        {
            OutMin = ManualMinC; OutMax = ManualMaxC;
            return;
        }

        // DEBT(perf): full sort of every finite pixel per channel per frame — fine for
        // the stage suite (one 512² sort), but a calibrated dataset run should use a
        // partial selection (nth_element) for just the two percentile ranks.
        TArray<float> V;
        V.Reserve(Field.Num());
        for (float f : Field) { if (!FMath::IsNaN(f)) { V.Add(f); } }
        if (V.Num() == 0)
        {
            OutMin = ManualMinC; OutMax = ManualMaxC;   // nothing to gain on → fall back
            return;
        }
        V.Sort();

        const float Lo = FMath::Clamp(AGCLowPercentile,  0.0f, 1.0f);
        const float Hi = FMath::Clamp(AGCHighPercentile, 0.0f, 1.0f);
        auto Pctile = [&V](float P) -> float
        {
            const int32 Idx = FMath::Clamp(FMath::RoundToInt(P * float(V.Num() - 1)), 0, V.Num() - 1);
            return V[Idx];
        };
        float WinLo = Pctile(FMath::Min(Lo, Hi));
        float WinHi = Pctile(FMath::Max(Lo, Hi));

        if (WinHi - WinLo < AGCMinSpanC)   // flat / near-uniform scene: widen symmetrically
        {
            const float Mid = 0.5f * (WinLo + WinHi);
            WinLo = Mid - 0.5f * AGCMinSpanC;
            WinHi = Mid + 0.5f * AGCMinSpanC;
        }
        OutMin = WinLo; OutMax = WinHi;
    }
};
