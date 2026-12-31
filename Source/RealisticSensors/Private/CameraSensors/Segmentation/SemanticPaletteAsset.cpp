#include "CameraSensors/Segmentation/SemanticPaletteAsset.h"
#include "Core/LogCategories.h"
#include "Misc/DataValidation.h"

// ============================================================================
// Class color generation
//
// Two schemes, because they answer two different questions.
//
// ADD-TIME (GenerateGoldenAngleColor) does not know how many classes the palette
// will end up with, so it walks the hue circle by the golden angle — the standard
// answer for "give me the next color in an open-ended sequence".
//
// REDISTRIBUTE (BuildDistributedColors) DOES know the final count, and when you know
// N, spreading evenly over N beats any open-ended walk. Measured min ΔE over the
// palette (higher is more distinguishable):
//
//     classes    golden-angle    even+value-cycling
//        16           9.7               20.4
//        19           9.7               19.2
//        32           3.8               13.2
//
// Both cycle VALUE as well as hue. Hue alone was the original defect: hue is not
// perceptually uniform, greens occupy a wide arc the eye discriminates poorly, and
// with only one axis in play two classes landing in that arc have no lightness or
// saturation difference to fall back on. A real 19-class palette shipped with four
// pairs under ΔE 13 — Block_Wood, Fence and Pallet were three greens that defeated
// visual inspection of the segmentation output.
// ============================================================================

namespace
{
    // Value levels, cycled so that hue-adjacent classes also differ in lightness.
    // Floored well above black: class 0 is black and means "unlabeled", so a dim
    // class must never approach it, and dim classes vanish in downscaled views.
    constexpr uint8 ValueLevels[] = { 230, 190, 150 };
    constexpr int32 NumValueLevels = UE_ARRAY_COUNT(ValueLevels);
    constexpr uint8 ColorSaturation = 191;

    FColor MakeClassColor(float HueDegrees, uint8 Value)
    {
        const uint8 H = static_cast<uint8>(FMath::Fmod(HueDegrees, 360.0f) / 360.0f * 255.0f);
        return FLinearColor::MakeFromHSV8(H, ColorSaturation, Value).ToFColor(false);
    }

    int32 GreatestCommonDivisor(int32 A, int32 B)
    {
        while (B != 0) { const int32 T = B; B = A % B; A = T; }
        return A;
    }

    // sRGB -> CIELAB, so distances match perception rather than storage.
    FVector ColorToLab(const FColor& C)
    {
        auto ToLinear = [](uint8 Channel) -> float
        {
            const float V = Channel / 255.0f;
            return (V <= 0.04045f) ? (V / 12.92f) : FMath::Pow((V + 0.055f) / 1.055f, 2.4f);
        };
        const float R = ToLinear(C.R), G = ToLinear(C.G), B = ToLinear(C.B);

        const float X = (R * 0.4124f + G * 0.3576f + B * 0.1805f) / 0.95047f;
        const float Y = (R * 0.2126f + G * 0.7152f + B * 0.0722f) / 1.00000f;
        const float Z = (R * 0.0193f + G * 0.1192f + B * 0.9505f) / 1.08883f;

        auto Pivot = [](float T) -> float
        {
            return (T > 0.008856f) ? FMath::Pow(T, 1.0f / 3.0f) : (7.787f * T + 16.0f / 116.0f);
        };
        const float FX = Pivot(X), FY = Pivot(Y), FZ = Pivot(Z);

        return FVector(116.0f * FY - 16.0f, 500.0f * (FX - FY), 200.0f * (FY - FZ));
    }
}

static FColor GenerateGoldenAngleColor(uint8 ClassID)
{
    if (ClassID == 0) return FColor::Black;

    const float Hue = FMath::Fmod(ClassID * 137.508f, 360.0f);
    return MakeClassColor(Hue, ValueLevels[ClassID % NumValueLevels]);
}

/**
 * N colors spread evenly over the hue circle, then PERMUTED so that consecutive
 * indices land far apart rather than side by side.
 *
 * The permutation matters: classes with adjacent IDs are usually the ones seen
 * together (a forklift beside its forks), and plain i*360/N would give them
 * neighbouring hues — 19 degrees apart at N=19, which in the green arc is nothing.
 * Stepping by a stride near the golden ratio of N keeps full even coverage while
 * putting consecutive IDs most of a circle apart. The stride must be coprime with N
 * or the walk closes early and only covers part of the circle.
 */
static void BuildDistributedColors(int32 Count, TArray<FColor>& OutColors)
{
    OutColors.Reset(Count);
    if (Count <= 0) { return; }

    int32 Stride = FMath::Max(1, FMath::RoundToInt(Count * 0.381966f));
    while (Stride > 1 && GreatestCommonDivisor(Stride, Count) != 1) { --Stride; }
    if (GreatestCommonDivisor(Stride, Count) != 1) { Stride = 1; }

    for (int32 i = 0; i < Count; ++i)
    {
        const int32 Slot = (i * Stride) % Count;
        OutColors.Add(MakeClassColor(Slot * 360.0f / Count,
                                     ValueLevels[Slot % NumValueLevels]));
    }
}

// ============================================================================
// Thermal Material Preset Properties
// ============================================================================

// Build a `FMaterialThermal` for a preset. ε / α / fixed / FixedTemperature_C
// values match the prior table (FLIR / NASA / engineering handbook references).
// τ-preset, BulkTempOffset_C, micro-variation, and Tier-2 physics are assigned
// per-preset where there's a physically meaningful default — otherwise left at
// the struct's generic defaults (Medium τ, no offset, no micro-variation,
// concrete-like Tier-2 phys). Prints read Tier-2 phys (RS ADR-0063); task
// #76 will refine.
// ADR-0033 — WHICH PRESETS CARRY A FORCE-RESTORE GROUND TERM (`GroundThermalInertia_tiu`).
//
// ADR-0028 gave the LANDSCAPE one storage state and named mesh levels as the follow-up;
// ADR-0029 decision 4 confirmed by reading that the mechanism is already per-material and
// per-level (resolver, seed, advance, τ and the diluted push all read `L.Mat`), so nothing
// but the NUMBERS was missing. These are the numbers.
//
// WHAT THE TERM ACTUALLY MODELS, since "ground" reads narrower than it is: a semi-infinite
// medium of thermal inertia `P = sqrt(k·ρ·c)` beneath the radiating skin, which banks the
// diurnal harmonic and gives it back. For open ground that medium is the soil. For a
// pavement or a masonry wall it is THE MATERIAL'S OWN MASS — which is exactly what Oke's
// Table 7.4 tabulates it for (it is the urban-fabric table of an urban surface-energy-balance
// text, and its rows ARE walls and roads). So the discriminator is not "does soil lie under
// it" but "is there a diurnal damping depth of this stuff under the surface I am rendering".
// A dense-concrete damping depth is 0.141 m and a brick's 0.130 m (note §5), so a real wall
// or slab is about one damping depth thick and the half-space form is defensible for it; a
// 2 mm steel panel, a pane of glass, a tarpaulin or a leaf is not, at any P.
//
// THE TABLE (values: Oke 1987 Table 2.1 natural / Table 7.4 construction, read via
// ADR-0028's appendix §5; `h_g = 6.030e-3·P`):
//     Soil     1000   Asphalt  1205   Concrete 1785   Brick 1065   Stone 2220
//     — everything else 0.
// `0` is a PHYSICAL statement ("no diurnal store beneath this skin"), not a compatibility
// switch, and it reproduces the pre-ADR-0033 model bit-for-bit. Each 0 below that could
// plausibly have been otherwise carries its own one-line reason at the case.
//
// TWO CONSEQUENCES A READER MUST NOT BE SURPRISED BY.
//  1. `P > 0` REPLACES the `ThermalInertia` preset as the level's τ (ADR-0028 decision 2):
//     `τ = C_g/H`, `C_g = P/sqrt(2ω)`. MEASURED on a `Concrete` type level by
//     `RealisticSensors.Thermal.Ground.PresetTable`: `τ` **7455.8 s** against the `Slow`
//     preset's 14400 (h_g 10.7636, dilution 0.45780), and on M1's 2220-tiu `Stone` cliffs
//     **6141 s**. That is the point — a derived diurnal time constant outranks a tuned one —
//     but it means these four presets no longer honour their inertia preset ON A LEVEL.
//     (A per-object COMPONENT still does: only a level runs the force-restore pair.)
//  2. It is not a default a scene opts into. `USemanticPaletteAsset_CARLA` and
//     `_Cityscapes` are native-class assets whose `.uasset`s serialise no `Classes` array,
//     so their constructors rebuild the table through `ApplyThermalPreset` AT LOAD — Road
//     and RoadLine (Asphalt), Sidewalk / Building / Bridge (Concrete), Wall (Brick),
//     Terrain and Ground (Soil) all gain a ground term with no asset edit, in this project
//     and in a consumer project at its next pin bump. A `UMaterialThermalLibrary` asset does
//     NOT: its `ApplyThermalPreset` runs only from `PostEditChangeChainProperty`, so
//     `DA_S14_ThermalLibrary`, `DA_MaterialThermalLibraryExample` and M1's
//     `DA_MedCoasts_ThermalLibrary` carry their own serialised values and are unmoved by
//     anything typed here. Content that wants the term authors it.
// Blast radius measured, not assumed — see ADR-0033 "Consequences".
//
// NOTE: `Stone` (2220) was added AFTER ADR-0033 shipped, on its review's recommendation
// (2026-09-24): two libraries already hand-typed a `Stone` type (M1's at 2220, `DA_S14`'s at
// Custom / P = 0), which is the signal that the table was missing a row. Like every other
// preset it reaches a scene ONLY through a native-class palette's `ApplyThermalPreset` at
// load, and NO shipped palette maps a class to it today (CARLA and Cityscapes have no rock
// class), so its blast radius at the time of adding is ZERO — it is a name a library or a
// tag (`RS_Thermal=stone`) can now pick, not a change to any existing scene.
FMaterialThermal GetThermalPresetProperties(EThermalMaterialPreset Preset)
{
    FMaterialThermal Out;

    // Density, specific heat, conductivity and thickness: how the print of a touch fades (RS ADR-0063). The first three are
    // ordinary handbook values. NOTE: every thickness is a guess at a common sheet, board, wall or layer of the material, with no
    // source; a library that knows its scene says its own.
    auto Body = [&Out](float Density_kg_per_m3, float SpecificHeat_J_per_kgK, float Conductivity_W_per_mK, float Thickness_mm)
    {
        Out.Density_kg_per_m3 = Density_kg_per_m3;
        Out.SpecificHeat_J_per_kgK = SpecificHeat_J_per_kgK;
        Out.Conductivity_W_per_mK = Conductivity_W_per_mK;
        Out.Thickness_mm = Thickness_mm;
    };

    // NOTE: how much rain stays on each (WaterHold_mm, RS ADR-0066) has no source: 0.25 mm of asphalt and 0.4 mm of the rougher
    // ones were fitted to the cooling of a watered street in Paris (arXiv 1412.2165); a smooth surface keeps drops only.

    switch (Preset)
    {
        case EThermalMaterialPreset::Blackbody:
            Out.Emissivity = 1.00f; Out.SolarAbsorptivity = 1.00f;
            Out.ThermalInertia = EThermalInertia::Medium;
            Out.WaterHold_mm = 0.05f;
            Body(2700.0f, 900.0f, 200.0f, 5.0f);   // a calibration plate: blackened aluminium
            break;

        case EThermalMaterialPreset::Skin:
            Out.Emissivity = 0.98f; Out.SolarAbsorptivity = 0.00f;
            Out.bFixedTemperature = true;  Out.FixedTemperature_C = 37.0f;
            Out.ThermalInertia = EThermalInertia::Fast;
            Out.AbsorptionDetail = 0.0f;   // its colour misleads: skin reflects much of the near-infrared (ADR-0058)
            Out.WaterHold_mm = 0.0f;   // left out: a wet person or cloth is not modelled
            Body(1050.0f, 3500.0f, 0.30f, 50.0f);   // a limb
            break;

        case EThermalMaterialPreset::Vegetation:
            // Foliage runs cool from evapotranspirative latent heat loss
            // (typical -2 °C vs. surrounding air on a sunny day).
            Out.Emissivity = 0.97f; Out.SolarAbsorptivity = 0.75f;
            Out.ThermalInertia = EThermalInertia::Fast;
            // NOTE(ADR-0029 decision 3): this −2 °C IS a crude transpiration proxy. Since the
            // ADR-0033 offset fix (2026-09-24) it enters the blend as a SOURCE beside the solar
            // rise, so the ×4 air coupling below dilutes it like any flux: a leaf keeps
            // `−2·W_env/H`, about a third of it at the generic 10.9 W/m²K (Ground.OffsetCountedOnce
            // logs −0.674). Until then it was added OUTSIDE the blend and landed on `T_eq` whole
            // however tightly the leaf was coupled — the proxy outweighing the physics it stood
            // in for, which is the measurement below. So this preset's vegetation now reads
            // WARMER than it did by roughly 2·(1 − W_env/H) ≈ 1.3 K, in every scene whose palette
            // maps a class to it (CARLA/Cityscapes class 9, a consumer project at its next bump).
            // That CONTENT call was made for M1
            // on 2026-09-21 and went the other way: `DA_MedCoasts_ThermalLibrary` set its
            // `Vegetation` offset to 0, because dry-season Mediterranean pine and scrub barely
            // transpire at 14:00 and the proxy was outweighing the physics it stands in for —
            // measured at air − 2.54 with it and air − 0.50 without, on M1's r5 / r6 flights
            // (`score_out_r{5,6}.txt`, CLASS TABLE day rows, 30 frames each).
            // It stays HERE at −2 all the same: this preset answers for every scene, including
            // irrigated lawn and temperate broadleaf in leaf, where a crude latent term is
            // closer than none — and removing it would warm every existing vegetation surface
            // by 2 K. A scene that knows its species authors its own, as M1 now does.
            Out.BulkTempOffset_C = -2.0f;
            // ADR-0029 decision 5: `AirCouplingScale` = 4, the BROADLEAF figure, because a
            // leaf is not a flat slab. The generic `h_c = 4 + 5·v^0.8` is a wall's number; a
            // few-centimetre leaf has a thin boundary layer and trades heat with the air
            // roughly four times faster, from both faces (research note §7: broadleaf ≈ 45
            // W/m²K, ×4, range 30–60; needle/scrub ×7). 4 and not 7 because this preset
            // answers for EVERY scene and "Vegetation" is one word for both canopies — the
            // conservative end of the researched band belongs in a default, and a scene that
            // knows it is Mediterranean pine authors 7 in its own library (M1 does).
            //
            // THE BLAST RADIUS IS MEASURED, NOT ASSUMED — this preset is not a default a
            // scene opts into. `USemanticPaletteAsset_CARLA` and `_Cityscapes` are
            // native-class assets whose `.uasset`s serialise no `Classes` array at all, so
            // their constructors rebuild the table through `ApplyThermalPreset` at LOAD and
            // this number reaches every consumer of those palettes with no asset edit:
            //   · `Content/SensorPresets/CameraSensors/Segmentation/DA_SEG_CARLA.uasset`
            //   · `Content/SensorPresets/CameraSensors/Segmentation/DA_SEG_Cityscapes.uasset`
            //   · S09's `class_id=9` noon level: 47.980 -> 31.694 °C (no stage check samples
            //     it — that number is read off `get_levels`, not off a check).
            //   · A consumer project consumes this same RS branch: its sunlit vegetation-class
            //     content drops ~16 °C at its next pin bump. Cross-project, and deliberate.
            // A first pass shipped this 4, review reverted it to 1 pending the owner; the
            // owner's direction of 2026-09-21 — "now is the time" to make RS's defaults
            // correct rather than conservative, a default's blast radius to be measured and
            // recorded rather than a reason to withhold it — SUPERSEDES that revert.
            //
            // Ref: ADR-0029's appendix §7. Every figure there is
            // derived from second-hand textbook correlations, not measured on any scene.
            // NOTE: `Wood` stays at 1 on purpose — a trunk is a thick bark cylinder whose
            // defect is inertia, not coupling (note §7 row (c)). No other preset in the enum
            // denotes thin leaves or grass.
            Out.AirCouplingScale = 4.0f;
            // Leafy/clumpy → high noise + moderate curvature (ADR-0010 M2/M3).
            Out.CurvatureGain = 0.5f; Out.NoiseScale = 0.04f; Out.NoiseAmplitude_C = 1.5f;
            Out.AbsorptionDetail = 0.0f;   // its colour misleads: a dark green leaf is bright in near-infrared (ADR-0058)
            Out.WaterHold_mm = 0.4f;
            Body(800.0f, 3600.0f, 0.40f, 0.3f);   // one leaf
            break;

        case EThermalMaterialPreset::Water:
            // ADR-0033: `GroundThermalInertia_tiu` stays 0, and NOT because water is thin.
            // Water is its own case: the note's still-water row (P = 1545) carries an explicit
            // "do not use this for open water" (§5 note (b)) — real water stores heat by
            // MIXING and by solar penetration to depth, neither of which is conduction into a
            // motionless half-space, and both of which make its effective inertia far larger
            // than 1545. A wrong big number here would look like physics. The `Slow` preset
            // stays as the honest placeholder until water gets a model of its own.
            Out.Emissivity = 0.96f; Out.SolarAbsorptivity = 0.06f;
            Out.ThermalInertia = EThermalInertia::Slow;
            Out.AbsorptionDetail = 0.0f;   // what is seen in it is its bed or a reflection, not its surface (ADR-0058)
            Out.WaterHold_mm = 0.0f;   // it is water already
            Body(1000.0f, 4186.0f, 0.60f, 1000.0f);   // still water; one that stirs forgets a touch at once
            break;

        case EThermalMaterialPreset::Ice:
            // ADR-0033: 0, because ONE preset named "Ice / Snow" cannot carry one P. The
            // note's §5 rows span a factor of SIXTEEN across the things this preset denotes —
            // fresh snow 130, old snow 595, ice 2080 — and a snow cover is besides the ADR's
            // own worst case, a thin LAYER over a soil of quite different inertia (Dickinson:
            // major errors). Picking any of the three as "the" default would put a number two
            // orders out of place on the other two. Content that knows which it has authors it.
            Out.Emissivity = 0.97f; Out.SolarAbsorptivity = 0.20f;
            Out.ThermalInertia = EThermalInertia::Slow;
            Out.WaterHold_mm = 0.0f;   // and rain on ice is not modelled
            Body(917.0f, 2100.0f, 2.20f, 100.0f);   // ice, not snow
            break;

        case EThermalMaterialPreset::Soil:
            Out.Emissivity = 0.93f; Out.SolarAbsorptivity = 0.70f;
            Out.ThermalInertia = EThermalInertia::Slow;
            // ADR-0033: bare earth IS the half-space the model was written for, and this is
            // the same number the landscape ships (`FThermalConfig::LandscapeThermal`, 1000 —
            // ADR-0028 decision 5), so a soil MESH and the soil UNDER it agree by default
            // instead of by coincidence. Ref: Oke (1987) Table 2.1 via research note §5 —
            // dry sandy 620 / dry clay 600, saturated 2550 / 2210; 1000 is dry-to-moist
            // mineral soil. Moisture spans a factor of four (note (c) there), so a scene that
            // knows whether its ground is wet authors its own.
            Out.GroundThermalInertia_tiu = 1000.0f;
            // Rough, granular → high curvature + noise.
            Out.CurvatureGain = 1.0f; Out.NoiseScale = 0.02f; Out.NoiseAmplitude_C = 2.0f;
            Out.WaterHold_mm = 0.4f;
            Body(1600.0f, 1200.0f, 0.52f, 1000.0f);   // sqrt(k rho c) = 1000, the inertia above
            break;

        case EThermalMaterialPreset::Stone:
            // ADR-0033 follow-up. Ref: Oke (1987) Table 2.1 via research note §5 — stone (av.)
            // P = 2220 tiu (ρ 2680, k 2.19, C 2.25 MJ m⁻³K⁻¹), damping depth 0.163 m, the
            // densest natural row in the table. A boulder, an outcrop or a cliff face is many
            // damping depths of the same rock, so this is the one preset for which the
            // half-space form is not a stretch at all (ADR-0033 decision 2's threshold).
            // ρ / c / k below are Oke's own row (c = C/ρ = 840 J/kg·K).
            Out.GroundThermalInertia_tiu = 2220.0f;
            // NOTE: ε, α, the inertia preset and the micro-variation are COPIED from `Concrete`
            // (cast aggregate — the nearest rock-like preset the table already had), not cited.
            // Real rock spans a lot: ε ~0.90–0.96 across granite, sandstone and limestone, and
            // α from ~0.45 (pale limestone) to ~0.8 (dark basalt). The inertia preset is moot
            // on a LEVEL — P > 0 replaces it with the derived τ = C_g/H (ADR-0028 decision 2) —
            // and only a per-object component still reads it. A scene that knows its rock
            // authors its own ε/α in its library, as M1 does.
            Out.Emissivity = 0.91f; Out.SolarAbsorptivity = 0.60f;
            Out.ThermalInertia = EThermalInertia::Slow;
            Out.CurvatureGain = 0.3f; Out.NoiseScale = 0.01f; Out.NoiseAmplitude_C = 0.3f;
            Out.WaterHold_mm = 0.4f;
            Body(2680.0f, 840.0f, 2.19f, 200.0f);
            break;

        case EThermalMaterialPreset::Asphalt:
            Out.Emissivity = 0.93f; Out.SolarAbsorptivity = 0.85f;
            Out.ThermalInertia = EThermalInertia::Slow;
            // ADR-0033. Ref: Oke (1987) Table 7.4 via research note §5 — asphalt P = 1205 tiu
            // (ρ 2110, k 0.75, C 1.94 MJ m⁻³K⁻¹), damping depth 0.102 m.
            // DEBT(physics): a road is the ADR's own named error case. Real asphalt is a
            // 5–10 cm wearing course over a granular base over subgrade, i.e. LAYERED ground,
            // and Dickinson (1988) warns of major errors for exactly that; force-restore sees
            // one homogeneous half-space and this P is the WEARING COURSE's. It is right for
            // the first few hours after sunrise and sunset (the surface feels its own layer)
            // and progressively wrong across the rest of the diurnal swing. The proper version
            // is a 2–3 node column, which ADR-0028 already names as the replacement.
            Out.GroundThermalInertia_tiu = 1205.0f;
            // Mostly smooth, slight aggregate texture.
            Out.CurvatureGain = 0.2f; Out.NoiseScale = 0.005f; Out.NoiseAmplitude_C = 0.4f;
            Out.WaterHold_mm = 0.25f;
            Body(2300.0f, 920.0f, 0.75f, 100.0f);
            break;

        case EThermalMaterialPreset::Concrete:
            Out.Emissivity = 0.91f; Out.SolarAbsorptivity = 0.60f;
            Out.ThermalInertia = EThermalInertia::Slow;
            // ADR-0033. Ref: Oke (1987) Table 7.4 via research note §5 — DENSE concrete
            // P = 1785 tiu (ρ 2400, k 1.51, C 2.11), damping depth 0.141 m. Dense and not
            // aerated: the same table's aerated row is P = 150, a factor of twelve down, and
            // this preset's own Tier-2 ρ = 2400 says which one it denotes.
            // NOTE: this preset answers for a slab on grade AND for a building wall, and only
            // the slab has soil under it. The wall is still defensible — its own 0.141 m
            // damping depth is about its thickness, so the mass storing the diurnal harmonic
            // is the wall itself — but two things it does NOT model: a conditioned interior
            // holding the far face near 21 °C (this `T_d` is the wall's own running daily
            // mean, which for a heated building is too cold in winter and too warm in summer),
            // and a thin precast panel, which is not a half-space at all. One P per type.
            Out.GroundThermalInertia_tiu = 1785.0f;
            // Smooth surface, mild form-line variation.
            Out.CurvatureGain = 0.3f; Out.NoiseScale = 0.01f; Out.NoiseAmplitude_C = 0.3f;
            Out.WaterHold_mm = 0.4f;
            Body(2400.0f, 880.0f, 1.40f, 100.0f);
            break;

        case EThermalMaterialPreset::Brick:
            Out.Emissivity = 0.93f; Out.SolarAbsorptivity = 0.70f;
            Out.ThermalInertia = EThermalInertia::Slow;
            // ADR-0033. Ref: Oke (1987) Table 7.4 via research note §5 — brick (av.)
            // P = 1065 tiu (ρ 1830, k 0.83, C 1.37), damping depth 0.130 m, i.e. a real
            // one-brick wall is about one damping depth thick. Same conditioned-interior and
            // thin-veneer caveats as `Concrete` above; a brick VENEER over a stud cavity is
            // not a half-space and wants its own authored value.
            Out.GroundThermalInertia_tiu = 1065.0f;
            // Mortar grooves → high curvature.
            Out.CurvatureGain = 1.5f; Out.NoiseScale = 0.03f; Out.NoiseAmplitude_C = 0.8f;
            Out.WaterHold_mm = 0.4f;
            Body(2000.0f, 840.0f, 0.70f, 100.0f);
            break;

        case EThermalMaterialPreset::Plaster:
            // ADR-0033: 0. Plaster/stucco is a 15–25 mm RENDER, a tenth of a damping depth —
            // the mass storing the diurnal harmonic behind it belongs to the masonry, which is
            // `Brick` or `Concrete`. A rendered wall should be tagged as its substrate, not as
            // its skin. Oke's tables carry no plaster row either, so there is nothing to cite.
            Out.Emissivity = 0.91f; Out.SolarAbsorptivity = 0.50f;
            Out.ThermalInertia = EThermalInertia::Medium;
            Out.WaterHold_mm = 0.4f;
            Body(750.0f, 1000.0f, 0.17f, 12.5f);   // plasterboard
            break;

        case EThermalMaterialPreset::Wood:
            Out.Emissivity = 0.90f; Out.SolarAbsorptivity = 0.60f;
            Out.ThermalInertia = EThermalInertia::Medium;
            // ADR-0033: 0, and this is the one genuinely split case. A TRUNK is massive —
            // P = sqrt(k·ρ·c) from this preset's own Tier-2 row is sqrt(0.15·600·1700) ≈ 390
            // tiu, low but not nothing, and a metre of oak is several damping depths — while a
            // PLANK, a fence rail or a door is a 20 mm sheet and no half-space at all. The
            // preset is one word for both and the shipped palettes use it for `Fence`, so the
            // sheet wins the default. NOTE: content authors ~390 on a trunk type if it wants
            // one. (This mirrors ADR-0029's call to leave `Wood` at `AirCouplingScale` 1: a
            // trunk's defect really is inertia, and this is where that defect would be paid.)
            // Grain texture → fine noise.
            Out.CurvatureGain = 0.4f; Out.NoiseScale = 0.05f; Out.NoiseAmplitude_C = 1.0f;
            Out.WaterHold_mm = 0.2f;
            Body(600.0f, 1700.0f, 0.15f, 20.0f);
            break;

        case EThermalMaterialPreset::Glass:
            Out.Emissivity = 0.90f; Out.SolarAbsorptivity = 0.15f;
            Out.ThermalInertia = EThermalInertia::Medium;
            Out.AbsorptionDetail = 0.0f;   // what is seen through it is not its surface (ADR-0058)
            Out.WaterHold_mm = 0.05f;
            Body(2500.0f, 840.0f, 1.05f, 4.0f);
            break;

        case EThermalMaterialPreset::Plastic:
            Out.Emissivity = 0.92f; Out.SolarAbsorptivity = 0.50f;
            Out.ThermalInertia = EThermalInertia::Fast;
            Out.WaterHold_mm = 0.05f;
            Body(1200.0f, 1700.0f, 0.20f, 3.0f);
            break;

        case EThermalMaterialPreset::Rubber:
            Out.Emissivity = 0.95f; Out.SolarAbsorptivity = 0.90f;
            Out.ThermalInertia = EThermalInertia::Fast;
            Out.WaterHold_mm = 0.05f;
            Body(1150.0f, 1900.0f, 0.20f, 10.0f);
            break;

        case EThermalMaterialPreset::Fabric:
            Out.Emissivity = 0.90f; Out.SolarAbsorptivity = 0.50f;
            Out.ThermalInertia = EThermalInertia::Fast;
            Out.WaterHold_mm = 0.0f;   // left out, as skin is
            Body(300.0f, 1300.0f, 0.06f, 1.0f);
            break;

        case EThermalMaterialPreset::PaintBlack:
            Out.Emissivity = 0.95f; Out.SolarAbsorptivity = 0.90f;
            Out.ThermalInertia = EThermalInertia::Medium;
            Out.WaterHold_mm = 0.05f;
            Body(750.0f, 1000.0f, 0.17f, 12.5f);   // what lies under the paint counts, and is not known: a wall board
            break;

        case EThermalMaterialPreset::PaintWhite:
            Out.Emissivity = 0.92f; Out.SolarAbsorptivity = 0.20f;
            Out.ThermalInertia = EThermalInertia::Medium;
            Out.WaterHold_mm = 0.05f;
            Body(750.0f, 1000.0f, 0.17f, 12.5f);   // what lies under the paint counts, and is not known: a wall board
            break;

        case EThermalMaterialPreset::AluminumPolished:
            Out.Emissivity = 0.05f; Out.SolarAbsorptivity = 0.15f;
            Out.ThermalInertia = EThermalInertia::Fast;
            Out.WaterHold_mm = 0.05f;
            Body(2700.0f, 900.0f, 240.0f, 2.0f);
            break;

        case EThermalMaterialPreset::AluminumOxidized:
            Out.Emissivity = 0.25f; Out.SolarAbsorptivity = 0.40f;
            Out.ThermalInertia = EThermalInertia::Fast;
            Out.WaterHold_mm = 0.05f;
            Body(2700.0f, 900.0f, 240.0f, 2.0f);
            break;

        case EThermalMaterialPreset::SteelPolished:
            Out.Emissivity = 0.10f; Out.SolarAbsorptivity = 0.40f;
            Out.ThermalInertia = EThermalInertia::Medium;
            Out.WaterHold_mm = 0.05f;
            Body(7850.0f, 500.0f, 50.0f, 1.0f);   // plain steel; stainless conducts a third of it
            break;

        case EThermalMaterialPreset::SteelOxidized:
            Out.Emissivity = 0.80f; Out.SolarAbsorptivity = 0.70f;
            Out.ThermalInertia = EThermalInertia::Medium;
            Out.WaterHold_mm = 0.05f;
            Body(7850.0f, 500.0f, 50.0f, 1.0f);
            break;

        case EThermalMaterialPreset::CopperPolished:
            Out.Emissivity = 0.03f; Out.SolarAbsorptivity = 0.25f;
            Out.ThermalInertia = EThermalInertia::Fast;
            Out.WaterHold_mm = 0.05f;
            Body(8960.0f, 385.0f, 401.0f, 1.0f);
            break;

        case EThermalMaterialPreset::IronCast:
            Out.Emissivity = 0.65f; Out.SolarAbsorptivity = 0.70f;
            Out.ThermalInertia = EThermalInertia::Medium;
            Out.WaterHold_mm = 0.05f;
            Body(7200.0f, 450.0f, 50.0f, 10.0f);   // cast iron; pure iron conducts 80
            break;

        case EThermalMaterialPreset::SkyLWIR:
            Out.Emissivity = 1.00f; Out.SolarAbsorptivity = 0.00f;
            Out.bFixedTemperature = true;  Out.FixedTemperature_C = -40.0f;
            Out.WaterHold_mm = 0.0f;
            break;

        case EThermalMaterialPreset::Custom:
        default:
            // Generic "I didn't pick a preset" — Out is already struct defaults
            // (ε=0.95, α=0.7, τ=Medium, no offset, no micro-variation,
            // concrete-like Tier-2 phys, no thickness).
            Out.SolarAbsorptivity = 0.50f;  // legacy palette default differed from struct default (0.7) — preserve old behavior
            break;
    }
    return Out;
}

// ============================================================================
// FSemanticClassEntry - Thermal Preset Helpers
// ============================================================================

void FSemanticClassEntry::ApplyThermalPreset(EThermalMaterialPreset Preset)
{
    ThermalPreset = Preset;
    if (Preset != EThermalMaterialPreset::Custom)
    {
        Thermal = GetThermalPresetProperties(Preset);
    }
}

FMaterialThermal FSemanticClassEntry::GetEffectiveMaterialThermal() const
{
    // The inline `Thermal` struct is authoritative. The preset enum only
    // STAMPS values into it (via ApplyThermalPreset on edit / in palette ctors);
    // it is not re-resolved at runtime. This lets a user pick "Concrete" to get
    // sensible starting values, then bump CurvatureGain / NoiseAmplitude_C for
    // micro-variation — and have those edits actually take effect.
    return Thermal;
}

void FillWaterHoldFromPreset(FMaterialThermal& Thermal, EThermalMaterialPreset Preset)
{
    if (Thermal.WaterHold_mm < 0.0f && Preset != EThermalMaterialPreset::Custom)
    {
        Thermal.WaterHold_mm = GetThermalPresetProperties(Preset).WaterHold_mm;
    }
}

void USemanticPaletteAsset::PostLoad()
{
    Super::PostLoad();
    for (FSemanticClassEntry& Entry : Classes) { FillWaterHoldFromPreset(Entry.Thermal, Entry.ThermalPreset); }
}

// ============================================================================
// Constructor
// ============================================================================

USemanticPaletteAsset::USemanticPaletteAsset()
{
    Classes.Add(FSemanticClassEntry(0, TEXT("None"), FColor::Black));
}

// ============================================================================
// Editor: Auto-assign ClassID/color on array add, stamp presets on change
// ============================================================================

#if WITH_EDITOR
void USemanticPaletteAsset::PostEditChangeChainProperty(FPropertyChangedChainEvent& PropertyChangedEvent)
{
    Super::PostEditChangeChainProperty(PropertyChangedEvent);

    if (!PropertyChangedEvent.Property)
    {
        return;
    }

    FName PropertyName = PropertyChangedEvent.Property->GetFName();

    // Auto-assign ClassID and color on array add
    if (PropertyName == GET_MEMBER_NAME_CHECKED(USemanticPaletteAsset, Classes))
    {
        if (PropertyChangedEvent.ChangeType == EPropertyChangeType::ArrayAdd && Classes.Num() > 0)
        {
            // The new entry is at the event's index when the editor gives one (an insert), else last.
            const int32 EventIndex = PropertyChangedEvent.GetArrayIndex(
                GET_MEMBER_NAME_CHECKED(USemanticPaletteAsset, Classes).ToString());
            const int32 NewIndex = Classes.IsValidIndex(EventIndex) ? EventIndex : Classes.Num() - 1;

            // NOTE: one above the highest OTHER ID, else the lowest free one — never MaxID + 1 in a
            // uint8, which wrapped 255 to 0 and duplicated class 0 (testbed 2.1i).
            TBitArray<> Taken(false, 256);
            int32 MaxID = 0;
            for (int32 i = 0; i < Classes.Num(); i++)
            {
                if (i == NewIndex) { continue; }
                Taken[Classes[i].ClassID] = true;
                MaxID = FMath::Max(MaxID, static_cast<int32>(Classes[i].ClassID));
            }
            int32 NewID = MaxID + 1;
            if (NewID > 255)
            {
                NewID = Taken.Find(false);
            }
            if (NewID == INDEX_NONE)
            {
                UE_LOG(LogRealisticSensors, Error,
                    TEXT("SemanticPaletteAsset '%s': the new class was not added: every ClassID 0..255 is taken "
                         "(a class ID is one stencil value, 0..255)."),
                    *GetName());
                Classes.RemoveAt(NewIndex);
            }
            else
            {
                FSemanticClassEntry& NewEntry = Classes[NewIndex];
                NewEntry.ClassID = static_cast<uint8>(NewID);
                NewEntry.Color = GenerateGoldenAngleColor(NewEntry.ClassID);
            }
        }
    }

    // Stamp preset values when ThermalPreset changes
    if (PropertyName == GET_MEMBER_NAME_CHECKED(FSemanticClassEntry, ThermalPreset))
    {
        int32 ArrayIndex = PropertyChangedEvent.GetArrayIndex(
            GET_MEMBER_NAME_CHECKED(USemanticPaletteAsset, Classes).ToString());

        if (ArrayIndex != INDEX_NONE && Classes.IsValidIndex(ArrayIndex))
        {
            FSemanticClassEntry& Entry = Classes[ArrayIndex];
            if (Entry.ThermalPreset != EThermalMaterialPreset::Custom)
            {
                Entry.ApplyThermalPreset(Entry.ThermalPreset);
            }
        }
    }
}
#endif

// ============================================================================
// Color Distribution
// ============================================================================

void USemanticPaletteAsset::RedistributeClassColors()
{
    if (bLockColors)
    {
        UE_LOG(LogRealisticSensors, Warning,
            TEXT("RedistributeClassColors: '%s' is locked (bLockColors). No colors changed. "
                 "Clear the lock to redistribute — but do NOT do that on a palette whose "
                 "colors follow an external standard (CARLA, Cityscapes)."),
            *GetName());
        return;
    }

    // Ordered by ClassID, not by row order: dragging rows around in the editor must
    // not repaint the palette, and two palettes with the same IDs should agree.
    TArray<FSemanticClassEntry*> Ordered;
    Ordered.Reserve(Classes.Num());
    for (FSemanticClassEntry& Entry : Classes)
    {
        // Class 0 is "unlabeled" and is black by definition — it is not part of the
        // distribution, and handing it a hue would make background look like a class.
        if (Entry.ClassID != 0)
        {
            Ordered.Add(&Entry);
        }
    }
    Ordered.Sort([](const FSemanticClassEntry& A, const FSemanticClassEntry& B)
    {
        return A.ClassID < B.ClassID;
    });

    if (Ordered.Num() == 0)
    {
        UE_LOG(LogRealisticSensors, Warning,
            TEXT("RedistributeClassColors: '%s' has no classes to distribute."), *GetName());
        return;
    }

    TArray<FColor> NewColors;
    BuildDistributedColors(Ordered.Num(), NewColors);
    for (int32 i = 0; i < Ordered.Num(); ++i)
    {
        Ordered[i]->Color = NewColors[i];
    }

    for (FSemanticClassEntry& Entry : Classes)
    {
        if (Entry.ClassID == 0)
        {
            Entry.Color = FColor::Black;
        }
    }

#if WITH_EDITOR
    Modify();
    MarkPackageDirty();
#endif

    // Report the result rather than assuming it. The point of redistributing is
    // legibility, and legibility is measurable — a palette that still has a pair
    // under ~10 has not achieved it and the user should be told, not left to
    // discover it while squinting at a segmentation overlay.
    const float MinDeltaE = GetMinColorDeltaE();
    UE_LOG(LogRealisticSensors, Log,
        TEXT("RedistributeClassColors: '%s' redistributed %d classes; "
             "minimum perceptual distance dE=%.1f (%s)"),
        *GetName(), Ordered.Num(), MinDeltaE,
        MinDeltaE >= 20.0f ? TEXT("comfortably distinct")
                           : (MinDeltaE >= 10.0f ? TEXT("distinguishable, but tight")
                                                 : TEXT("TOO CLOSE — some classes will look alike")));
}

void USemanticPaletteAsset::RenumberClassIDsInListOrder()
{
    if (bLockClassIDs)
    {
        UE_LOG(LogRealisticSensors, Warning,
            TEXT("RenumberClassIDsInListOrder: '%s' is locked (bLockClassIDs). No IDs changed. "
                 "Clear the lock only while AUTHORING a palette — renumbering after captures "
                 "exist makes those captures disagree with it, and breaks any hardcoded ID."),
            *GetName());
        return;
    }

    if (Classes.Num() == 0)
    {
        UE_LOG(LogRealisticSensors, Warning,
            TEXT("RenumberClassIDsInListOrder: '%s' has no classes."), *GetName());
        return;
    }

    // Capture the old numbering BEFORE touching anything. This log is the only record
    // of what moved, and it is what a user needs to fix whatever referenced the old IDs.
    TArray<TPair<uint8, FString>> Before;
    Before.Reserve(Classes.Num());
    for (const FSemanticClassEntry& Entry : Classes)
    {
        Before.Add(TPair<uint8, FString>(Entry.ClassID, Entry.ClassName));
    }

    uint8 NextID = 1;
    bool bOverflowed = false;
    for (FSemanticClassEntry& Entry : Classes)
    {
        // 0 is the reserved "unlabeled" sentinel rather than an ordinary class, so it
        // keeps its number wherever the row happens to sit in the list.
        if (Entry.ClassID == 0)
        {
            continue;
        }

        if (NextID == 0)   // wrapped past 255
        {
            bOverflowed = true;
            break;
        }
        Entry.ClassID = NextID++;
    }

    if (bOverflowed)
    {
        UE_LOG(LogRealisticSensors, Error,
            TEXT("RenumberClassIDsInListOrder: '%s' has more than 255 non-zero classes; "
                 "IDs beyond 255 cannot be represented in the stencil buffer. Renumbering "
                 "stopped part-way — this palette is now inconsistent and needs manual repair."),
            *GetName());
    }

#if WITH_EDITOR
    Modify();
    MarkPackageDirty();
#endif

    int32 Changed = 0;
    FString Mapping;
    for (int32 i = 0; i < Classes.Num(); ++i)
    {
        const uint8 OldID = Before[i].Key;
        const uint8 NewID = Classes[i].ClassID;
        if (OldID != NewID)
        {
            ++Changed;
            Mapping += FString::Printf(TEXT("\n    %3d -> %3d  %s"), OldID, NewID, *Before[i].Value);
        }
    }

    if (Changed == 0)
    {
        UE_LOG(LogRealisticSensors, Log,
            TEXT("RenumberClassIDsInListOrder: '%s' was already sequential in list order; "
                 "nothing changed."), *GetName());
        return;
    }

    UE_LOG(LogRealisticSensors, Log,
        TEXT("RenumberClassIDsInListOrder: '%s' renumbered %d of %d classes:%s"),
        *GetName(), Changed, Classes.Num(), *Mapping);

    // Color is derived from ClassID, so every color is now attached to a number its
    // class no longer has. Say so rather than leaving a palette that looks fine and is
    // internally inconsistent.
    UE_LOG(LogRealisticSensors, Warning,
        TEXT("RenumberClassIDsInListOrder: '%s' colors still follow the OLD numbering. "
             "Run RedistributeClassColors to bring them back in line%s."),
        *GetName(),
        bLockColors ? TEXT(" (clear bLockColors first)") : TEXT(""));
}

float USemanticPaletteAsset::GetMinColorDeltaE() const
{
    TArray<FVector> Labs;
    Labs.Reserve(Classes.Num());
    for (const FSemanticClassEntry& Entry : Classes)
    {
        if (Entry.ClassID != 0)
        {
            Labs.Add(ColorToLab(Entry.Color));
        }
    }

    if (Labs.Num() < 2)
    {
        return 0.0f;
    }

    float MinDeltaE = TNumericLimits<float>::Max();
    for (int32 i = 0; i < Labs.Num(); ++i)
    {
        for (int32 j = i + 1; j < Labs.Num(); ++j)
        {
            MinDeltaE = FMath::Min(MinDeltaE, static_cast<float>(FVector::Dist(Labs[i], Labs[j])));
        }
    }
    return MinDeltaE;
}

// ============================================================================
// Lookup Helpers
// ============================================================================

int32 USemanticPaletteAsset::FindClassIDByName(const FString& Name) const
{
    FString SearchName = Name.TrimStartAndEnd().ToLower();

    for (const FSemanticClassEntry& Entry : Classes)
    {
        if (Entry.ClassName.TrimStartAndEnd().ToLower() == SearchName)
        {
            return static_cast<int32>(Entry.ClassID);
        }
    }

    return -1;
}

FColor USemanticPaletteAsset::GetColorForClassID(uint8 ClassID) const
{
    for (const FSemanticClassEntry& Entry : Classes)
    {
        if (Entry.ClassID == ClassID)
        {
            return Entry.Color;
        }
    }

    return FColor::Black;
}

TArray<FString> USemanticPaletteAsset::DescribeDuplicateClassIDs() const
{
    TArray<FString> Lines;
    TArray<FString> Names[256];
    for (const FSemanticClassEntry& Entry : Classes)
    {
        Names[Entry.ClassID].Add(FString::Printf(TEXT("'%s'"), *Entry.ClassName));
    }
    for (int32 Id = 0; Id < 256; ++Id)
    {
        if (Names[Id].Num() > 1)
        {
            Lines.Add(FString::Printf(TEXT("ClassID %d is used by %d entries: %s"), Id, Names[Id].Num(),
                *FString::Join(Names[Id], TEXT(", "))));
        }
    }
    return Lines;
}

bool USemanticPaletteAsset::LogDuplicateClassIDs(const FString& SensorName) const
{
    const TArray<FString> Duplicates = DescribeDuplicateClassIDs();
    if (Duplicates.IsEmpty())
    {
        return false;
    }
    UE_LOG(LogRealisticSensors, Error,
        TEXT("'%s': palette '%s' has duplicate class IDs -- %s. Such an ID is drawn with its LAST entry's color and ")
        TEXT("thermal values and named after its FIRST; give each entry its own ClassID (the asset's Validate lists them)."),
        *SensorName, *GetPathName(), *FString::Join(Duplicates, TEXT("; ")));
    return true;
}

#if WITH_EDITOR
EDataValidationResult USemanticPaletteAsset::IsDataValid(FDataValidationContext& Context) const
{
    EDataValidationResult Result = Super::IsDataValid(Context);
    const TArray<FString> Duplicates = DescribeDuplicateClassIDs();
    for (const FString& Line : Duplicates)
    {
        Context.AddError(FText::FromString(FString::Printf(TEXT("%s: %s (each entry needs its own ClassID)"), *GetName(), *Line)));
    }
    return Duplicates.IsEmpty() ? CombineDataValidationResults(Result, EDataValidationResult::Valid) : EDataValidationResult::Invalid;
}
#endif

FString USemanticPaletteAsset::GetClassNameForID(uint8 ClassID) const
{
    for (const FSemanticClassEntry& Entry : Classes)
    {
        if (Entry.ClassID == ClassID)
        {
            return Entry.ClassName;
        }
    }

    return FString();
}

void USemanticPaletteAsset::BuildColorLUT(FColor OutLUT[256]) const
{
    for (int32 i = 0; i < 256; i++)
    {
        OutLUT[i] = FColor(0, 0, 0, 255);
    }

    for (const FSemanticClassEntry& Entry : Classes)
    {
        OutLUT[Entry.ClassID] = Entry.Color;
        OutLUT[Entry.ClassID].A = 255;
    }
}

void USemanticPaletteAsset::BuildThermalLUT(
    float OutTemperature[256], float OutEmissivity[256],
    bool OutFixed[256], float OutSolarAbsorptivity[256]) const
{
    // Defaults for unmapped IDs
    for (int32 i = 0; i < 256; i++)
    {
        OutTemperature[i] = 20.0f;
        OutEmissivity[i] = 0.95f;
        OutFixed[i] = false;
        OutSolarAbsorptivity[i] = 0.5f;
    }

    for (const FSemanticClassEntry& Entry : Classes)
    {
        const FMaterialThermal Eff = Entry.GetEffectiveMaterialThermal();
        OutEmissivity[Entry.ClassID]        = Eff.Emissivity;
        OutSolarAbsorptivity[Entry.ClassID] = Eff.SolarAbsorptivity;
        OutFixed[Entry.ClassID]             = Eff.bFixedTemperature;
        OutTemperature[Entry.ClassID]       = Eff.FixedTemperature_C;
    }
}

// ============================================================================
// Built-in Palettes
// ============================================================================

USemanticPaletteAsset_CARLA::USemanticPaletteAsset_CARLA()
{
    PaletteName = TEXT("CARLA");
    Description = TEXT("CARLA simulator semantic segmentation palette (29 classes).\nSource: https://carla.readthedocs.io/en/latest/ref_sensors/#semantic-segmentation-camera");

    Classes = {
        {  0, TEXT("None"),          FColor(0, 0, 0)         },
        {  1, TEXT("Road"),          FColor(128, 64, 128)    },
        {  2, TEXT("Sidewalk"),      FColor(244, 35, 232)    },
        {  3, TEXT("Building"),      FColor(70, 70, 70)      },
        {  4, TEXT("Wall"),          FColor(102, 102, 156)   },
        {  5, TEXT("Fence"),         FColor(190, 153, 153)   },
        {  6, TEXT("Pole"),          FColor(153, 153, 153)   },
        {  7, TEXT("TrafficLight"),  FColor(250, 170, 30)    },
        {  8, TEXT("TrafficSign"),   FColor(220, 220, 0)     },
        {  9, TEXT("Vegetation"),    FColor(107, 142, 35)    },
        { 10, TEXT("Terrain"),       FColor(152, 251, 152)   },
        { 11, TEXT("Sky"),           FColor(70, 130, 180)    },
        { 12, TEXT("Pedestrian"),    FColor(220, 20, 60)     },
        { 13, TEXT("Rider"),         FColor(255, 0, 0)       },
        { 14, TEXT("Car"),           FColor(0, 0, 142)       },
        { 15, TEXT("Truck"),         FColor(0, 0, 70)        },
        { 16, TEXT("Bus"),           FColor(0, 60, 100)      },
        { 17, TEXT("Train"),         FColor(0, 80, 100)      },
        { 18, TEXT("Motorcycle"),    FColor(0, 0, 230)       },
        { 19, TEXT("Bicycle"),       FColor(119, 11, 32)     },
        { 20, TEXT("Static"),        FColor(110, 190, 160)   },
        { 21, TEXT("Dynamic"),       FColor(170, 120, 50)    },
        { 22, TEXT("Other"),         FColor(55, 90, 80)      },
        { 23, TEXT("Water"),         FColor(45, 60, 150)     },
        { 24, TEXT("RoadLine"),      FColor(157, 234, 50)    },
        { 25, TEXT("Ground"),        FColor(81, 0, 81)       },
        { 26, TEXT("Bridge"),        FColor(150, 100, 100)   },
        { 27, TEXT("RailTrack"),     FColor(230, 150, 140)   },
        { 28, TEXT("GuardRail"),     FColor(180, 165, 180)   },
    };

    // Thermal presets for CARLA classes
    Classes[1].ApplyThermalPreset(EThermalMaterialPreset::Asphalt);          // Road
    Classes[2].ApplyThermalPreset(EThermalMaterialPreset::Concrete);         // Sidewalk
    Classes[3].ApplyThermalPreset(EThermalMaterialPreset::Concrete);         // Building
    Classes[4].ApplyThermalPreset(EThermalMaterialPreset::Brick);            // Wall
    Classes[5].ApplyThermalPreset(EThermalMaterialPreset::Wood);             // Fence
    Classes[6].ApplyThermalPreset(EThermalMaterialPreset::SteelPolished);    // Pole
    Classes[7].ApplyThermalPreset(EThermalMaterialPreset::Plastic);          // TrafficLight
    Classes[8].ApplyThermalPreset(EThermalMaterialPreset::AluminumOxidized); // TrafficSign
    Classes[9].ApplyThermalPreset(EThermalMaterialPreset::Vegetation);       // Vegetation
    Classes[10].ApplyThermalPreset(EThermalMaterialPreset::Soil);            // Terrain
    Classes[11].ApplyThermalPreset(EThermalMaterialPreset::SkyLWIR);         // Sky
    Classes[12].ApplyThermalPreset(EThermalMaterialPreset::Skin);            // Pedestrian
    Classes[13].ApplyThermalPreset(EThermalMaterialPreset::Skin);            // Rider
    Classes[14].ApplyThermalPreset(EThermalMaterialPreset::PaintBlack);      // Car
    Classes[15].ApplyThermalPreset(EThermalMaterialPreset::PaintBlack);      // Truck
    Classes[16].ApplyThermalPreset(EThermalMaterialPreset::PaintBlack);      // Bus
    Classes[17].ApplyThermalPreset(EThermalMaterialPreset::SteelOxidized);   // Train
    Classes[18].ApplyThermalPreset(EThermalMaterialPreset::PaintBlack);      // Motorcycle
    Classes[19].ApplyThermalPreset(EThermalMaterialPreset::Rubber);          // Bicycle
    Classes[23].ApplyThermalPreset(EThermalMaterialPreset::Water);           // Water
    Classes[24].ApplyThermalPreset(EThermalMaterialPreset::Asphalt);         // RoadLine
    Classes[25].ApplyThermalPreset(EThermalMaterialPreset::Soil);            // Ground
    Classes[26].ApplyThermalPreset(EThermalMaterialPreset::Concrete);        // Bridge
    Classes[27].ApplyThermalPreset(EThermalMaterialPreset::SteelPolished);   // RailTrack
    Classes[28].ApplyThermalPreset(EThermalMaterialPreset::SteelPolished);   // GuardRail
}

USemanticPaletteAsset_Cityscapes::USemanticPaletteAsset_Cityscapes()
{
    PaletteName = TEXT("Cityscapes");
    Description = TEXT("Cityscapes 19 evaluation classes + void (trainId mapping).\nSource: https://www.cityscapes-dataset.com/dataset-overview/");

    Classes = {
        {  0, TEXT("Void"),          FColor(0, 0, 0)         },
        {  1, TEXT("Road"),          FColor(128, 64, 128)    },
        {  2, TEXT("Sidewalk"),      FColor(244, 35, 232)    },
        {  3, TEXT("Building"),      FColor(70, 70, 70)      },
        {  4, TEXT("Wall"),          FColor(102, 102, 156)   },
        {  5, TEXT("Fence"),         FColor(190, 153, 153)   },
        {  6, TEXT("Pole"),          FColor(153, 153, 153)   },
        {  7, TEXT("TrafficLight"),  FColor(250, 170, 30)    },
        {  8, TEXT("TrafficSign"),   FColor(220, 220, 0)     },
        {  9, TEXT("Vegetation"),    FColor(107, 142, 35)    },
        { 10, TEXT("Terrain"),       FColor(152, 251, 152)   },
        { 11, TEXT("Sky"),           FColor(70, 130, 180)    },
        { 12, TEXT("Person"),        FColor(220, 20, 60)     },
        { 13, TEXT("Rider"),         FColor(255, 0, 0)       },
        { 14, TEXT("Car"),           FColor(0, 0, 142)       },
        { 15, TEXT("Truck"),         FColor(0, 0, 70)        },
        { 16, TEXT("Bus"),           FColor(0, 60, 100)      },
        { 17, TEXT("Train"),         FColor(0, 80, 100)      },
        { 18, TEXT("Motorcycle"),    FColor(0, 0, 230)       },
        { 19, TEXT("Bicycle"),       FColor(119, 11, 32)     },
    };

    Classes[1].ApplyThermalPreset(EThermalMaterialPreset::Asphalt);          // Road
    Classes[2].ApplyThermalPreset(EThermalMaterialPreset::Concrete);         // Sidewalk
    Classes[3].ApplyThermalPreset(EThermalMaterialPreset::Concrete);         // Building
    Classes[4].ApplyThermalPreset(EThermalMaterialPreset::Brick);            // Wall
    Classes[5].ApplyThermalPreset(EThermalMaterialPreset::Wood);             // Fence
    Classes[6].ApplyThermalPreset(EThermalMaterialPreset::SteelPolished);    // Pole
    Classes[7].ApplyThermalPreset(EThermalMaterialPreset::Plastic);          // TrafficLight
    Classes[8].ApplyThermalPreset(EThermalMaterialPreset::AluminumOxidized); // TrafficSign
    Classes[9].ApplyThermalPreset(EThermalMaterialPreset::Vegetation);       // Vegetation
    Classes[10].ApplyThermalPreset(EThermalMaterialPreset::Soil);            // Terrain
    Classes[11].ApplyThermalPreset(EThermalMaterialPreset::SkyLWIR);         // Sky
    Classes[12].ApplyThermalPreset(EThermalMaterialPreset::Skin);            // Person
    Classes[13].ApplyThermalPreset(EThermalMaterialPreset::Skin);            // Rider
    Classes[14].ApplyThermalPreset(EThermalMaterialPreset::PaintBlack);      // Car
    Classes[15].ApplyThermalPreset(EThermalMaterialPreset::PaintBlack);      // Truck
    Classes[16].ApplyThermalPreset(EThermalMaterialPreset::PaintBlack);      // Bus
    Classes[17].ApplyThermalPreset(EThermalMaterialPreset::SteelOxidized);   // Train
    Classes[18].ApplyThermalPreset(EThermalMaterialPreset::PaintBlack);      // Motorcycle
    Classes[19].ApplyThermalPreset(EThermalMaterialPreset::Rubber);          // Bicycle
}
