// ==========================================================================
// RealisticSensors Plugin - Shared Material-Thermal Properties Struct
// ==========================================================================
//
// PURPOSE:
//   The canonical thermal-property bundle for a *kind of material*. Used by
//   three consumers, defined once so they cannot drift:
//     - The semantic palette's per-class thermal defaults (this is the
//       auto-realism baseline path of ADR-0010 — untagged actors render via
//       the per-class MID using these values).
//     - The (pending, task #76) `UMaterialThermalLibrary` data asset, which
//       names entries ("Asphalt", "Concrete", "Skin", "Steel", ...) so
//       palette entries and per-actor overrides can reference them by name.
//     - The (pending, task #78) `UThermalBodyComponent`, which carries a
//       skin/clothing material profile via this struct.
//
// CONTENTS:
//   - `FMaterialThermal` — the shared USTRUCT.
//
// CONSUMERS PICK FIELDS BY TIER:
//   - Tier-1 (relaxation): reads Emissivity, SolarAbsorptivity, ThermalInertia,
//     BulkTempOffset_C, and the `bFixedTemperature`/`FixedTemperature_C`
//     escape hatch.
//   - Tier-2 (resistance-network ODE): adds Density_kg_per_m3,
//     SpecificHeat_J_per_kgK, Conductivity_W_per_mK. Tier-1 ignores these.
//   - Per-pixel material pass (`M_ThermalPass`): adds CurvatureGain, NoiseScale,
//     NoiseAmplitude_C — the ADR-0010 micro-variation layers (M2 + M3).
//
// RELATED:
//   - `Control/ThermalObjectComponent.h` — per-actor thermal component (which
//     today carries scattered ε/α/τ-preset; over time those become an
//     `FMaterialThermal` member here too — orthogonal to P1, deferred).
//   - `CameraSensors/Segmentation/SemanticPaletteAsset.h` — embeds
//     `FMaterialThermal Thermal` in `FSemanticClassEntry`.
//   - `docs/adr/0010-default-surface-micro-variation.md` — the decision
//     record this struct serves.
//
// ==========================================================================
#pragma once

#include "CoreMinimal.h"
#include "Control/ThermalInertia.h"   // EThermalInertia (hoisted to break the include cycle with ThermalObjectComponent.h)
#include "Thermal/ThermalEquilibrium.h"   // RS::Thermal sanitisers — ONE spelling of "what this material IS", shared with the blend
#include "Thermal/ThermalWetness.h"       // RS::Thermal::Wet::SanitizeHold_mm — the same for the rain it holds
#include "MaterialThermal.generated.h"

/**
 * FMaterialThermal
 *
 * One material's thermal property bundle. Consumed by the per-class palette
 * (ADR-0010 auto-realism baseline), the material library's types, and per-actor
 * overrides (RS_Thermal= tags, slot overrides). Its Tier-2 fields (density,
 * specific heat, conductivity, thickness) say how a print fades (RS ADR-0063).
 *
 * Defaults are "generic medium-mass painted surface" — ε=0.95, α=0.7, τ=Medium,
 * no T-offset, no micro-variation, Tier-2 physics = concrete-ish. A fresh entry
 * with no editor edits will produce plausible (if generic) thermal imagery.
 */
USTRUCT(BlueprintType)
struct REALISTICSENSORS_API FMaterialThermal
{
    GENERATED_BODY()

    // ========================================================================
    // Tier-1 fields (relaxation toward T_eq + offset)
    // ========================================================================

    /** Longwave emissivity (0-1). Most painted / organic surfaces 0.9-0.98;
     *  bare metals 0.05-0.3; glass 0.85-0.95. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Thermal",
        meta = (ClampMin = "0.0", ClampMax = "1.0"))
    float Emissivity = 0.95f;

    /** Shortwave solar absorptivity (0-1). Dark surfaces 0.8-0.95; light 0.2-0.4;
     *  polished metals very low. Used only when bFixedTemperature is false. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Thermal",
        meta = (ClampMin = "0.0", ClampMax = "1.0"))
    float SolarAbsorptivity = 0.7f;

    /** Thermal-inertia preset drives Tier-1 τ (the speed at which the bulk
     *  relaxes toward T_eq). Fast ≈ 120 s (thin sheet/fabric), Medium ≈ 1800 s
     *  (typical prop/wall), Slow ≈ 14400 s (concrete/masonry/thick block). */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Thermal")
    EThermalInertia ThermalInertia = EThermalInertia::Medium;

    /** Sky-radiation form factor (0-1) the KEY's bulk energy balance sees — the
     *  fraction of this surface's longwave exchange that goes to the cold sky
     *  rather than to surrounding air/ground. Ref: ISO 13790 section 11.4.6.
     *  0.5 = an isotropic free-standing object (half its surface faces the sky);
     *  1.0 = open flat ground; 0 = fully enclosed. Read by
     *  `UThermalWorldSubsystem::AdvanceLevels` as `FThermalEqInputs::FSky`
     *  (surface-state contract section 4); it replaced the hard-coded 0.5 that the
     *  per-class bulk path used to carry.
     *
     *  NOTE: this is the BULK form factor, not the per-pixel sky-view the material
     *  writes into the B channel — that one is a normal-dependent render-time layer. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Thermal",
        meta = (ClampMin = "0.0", ClampMax = "1.0"))
    float SkyViewFactor = 0.5f;

    /**
     * Thermal inertia of the GROUND BENEATH this key, `P = sqrt(k·rho·c)` in tiu
     * (J m^-2 K^-1 s^-1/2). Drives the force-restore ground term: the key's level gains a
     * conductance `h_g = P·sqrt(omega/2)` toward its own deep temperature `T_d`, and its
     * time constant becomes `C_g/H` rather than the `ThermalInertia` preset above
     * (RS::Thermal::GroundConductance_W_per_m2K / LevelTau_s; ADR-0028 decisions 1/2).
     *
     * **0 means "no ground beneath this key", and that is a PHYSICAL value, not a
     * compatibility switch** — a free-standing body does not conduct into soil. It is the
     * default everywhere in C++. The one key RS itself ships with a non-zero P is the
     * LANDSCAPE (`FThermalConfig::LandscapeThermal`, 1000 — ADR-0028 decision 5); ADR-0029
     * decision 4 opened the term to ANY level, so a mesh resting on the ground may carry one
     * too and it is CONTENT that says which does — M1's library authors 1000 on its dirt
     * `Road` type. Non-finite or negative reads as 0 and the value is clamped to
     * `RS::Thermal::MaxGroundInertia_tiu`; see the sanitiser there.
     *
     * Ref: Oke (1987) Table 2.1 — dry sandy/clay soil 600-620, saturated 2200-2550,
     * asphalt 1205, dense concrete 1785, stone ~2220 (research note §5). Grass/canopy is
     * largely DECOUPLED from the soil store (Dickinson 1988 p. 1086), so a grassy scene
     * wants a low P, not a soil one. Every value here is a handbook property, never a
     * measurement of any particular scene.
     */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Thermal",
        meta = (ClampMin = "0.0", ClampMax = "5000.0"))
    float GroundThermalInertia_tiu = 0.0f;

    /**
     * How many times the GENERIC flat-slab air exchange this material gets, dimensionless
     * (ADR-0029 decision 1). `h_c = 4 + 5·v^0.8` is a building-physics number for a wall;
     * a leaf is a few centimetres across, so its boundary layer is thin and it trades heat
     * with the air four to seven times faster, from both faces. The equilibrium blend gains
     * `h_x = (scale − 1)·h_c` as one more weight toward the AIR temperature — outside
     * `W_env`, so a tightly-coupled leaf in full sun runs cooler than a slab as well as a
     * shaded one warmer — and its time constant shortens with it, through the same
     * `TauScale = W_baseline/W_actual` that already carries wind.
     *
     * **1 is a flat slab and is this STRUCT's default.** It adds a zero weight and
     * reproduces the pre-ADR-0029 model bit-for-bit. Values below 1 are a NEGATIVE weight,
     * not a sheltered surface, and are clamped out at the blend
     * (`RS::Thermal::MinAirCouplingScale`); shelter is a lower wind, which `v^0.8` carries.
     *
     * Ref: ADR-0029's appendix §7 at the 1.5 m/s reference
     * wind — needle / sclerophyll scrub canopy 7 (≈ 75 W/m²K, range 50–150), broadleaf
     * canopy 4 (≈ 45, range 30–60), twigs ≤ 3 cm 3, trunks 1 (a thick bark cylinder's
     * defect is inertia, not coupling). Every figure there is derived from second-hand
     * textbook correlations, not measured on any scene: the note's own §0 says which
     * sources were opened.
     *
     * **ONE RS preset ships more than 1: `Vegetation`, at 4** (ADR-0029 decision 5, the
     * conservative broadleaf end of the band). That is a DEFAULT with a measured blast
     * radius, not an opt-in: `GetThermalPresetProperties` is rebuilt at LOAD into the
     * native-class `DA_SEG_CARLA` / `DA_SEG_Cityscapes` palettes, which serialise no class
     * table, so it reaches every consumer of those palettes with no asset edit — S09's
     * class 9 at noon 47.980 -> 31.694 °C, and a consumer project's vegetation content at its
     * next pin bump. Every OTHER preset is 1. A scene that knows its species authors its
     * own number: M1's library carries 7 on its Vegetation type.
     *
     * The tag grammar stamps a preset by name, so `RS_Thermal=vegetation` on an
     * untagged-otherwise actor now mints an ActorOverride LEVEL whose solar gain is
     * DILUTED — the ADR-0029 decision 3 multiply at the bound Tier-1 push is live from an
     * authored route, not only from C++.
     *
     * LIMIT: this is one number per material at ONE reference wind. The real leaf
     * coefficient goes as `sqrt(u/d)` while ours rides the generic `v^0.8` times a
     * constant — close enough over 0.5–3 m/s, wrong in calm air. There is no latent
     * (transpiration) term either, so a well-watered broadleaf in full sun still runs
     * 2–4 K hot (note §4).
     */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Thermal",
        meta = (ClampMin = "1.0", ClampMax = "20.0"))
    float AirCouplingScale = 1.0f;

    /** Bias above the resolved balance, in °C — "this surface runs N K above its balance",
     *  i.e. a constant internal source calibrated at the reference exchange (`Q = W_env·N`).
     *  It enters the Tier-1 blend BESIDE the solar rise (`FThermalEqInputs::BulkTempOffsetC`),
     *  so on a flat slab with no ground it lifts `T_eq` by exactly N, an air-coupled leaf keeps
     *  `N·W_env/H` of it, and a ground-coupled level gets N back exactly once the ground (which
     *  carries it too) has caught up — at the seed and at the multi-day fixed point alike
     *  (ADR-0033 "The offset double-count"). Examples: live skin uses +5 (metabolic),
     *  evapotranspirative foliage uses -2 (latent cooling), bare passive surfaces use 0.
     *  Ignored when bFixedTemperature is true (FixedTemperature_C is absolute, no env
     *  coupling). */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Thermal")
    float BulkTempOffset_C = 0.0f;

    /** How much rain stays on it, mm; the rest runs off (RS ADR-0066). It says how long the surface stays wet, and from 0.2 mm on
     *  that it is porous, so it darkens. 0: it does not get wet. A shallow puddle is its depth. Below 0 (the default): not said;
     *  then 0.4 with a ground term, 0 at a fixed temperature, else 0.05, and in a library, palette or slot override saved before
     *  this field was there its preset says it. NOTE: the presets' values have no source; they fit one watered street. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Thermal",
        meta = (ClampMin = "-1.0", ClampMax = "100.0"))
    float WaterHold_mm = -1.0f;

    /** WaterHold_mm as every reader takes it, mm: sanitised, and answered where nobody has said it
     *  (RS::Thermal::Wet::SanitizeHold_mm).
     *  @return 0 to 100. */
    float GetWaterHold_mm() const
    {
        return RS::Thermal::Wet::SanitizeHold_mm(WaterHold_mm, bFixedTemperature, GroundThermalInertia_tiu);
    }

    // ========================================================================
    // Fixed-temperature escape hatch
    // ========================================================================

    /** If true, the surface renders at FixedTemperature_C exactly (no env
     *  coupling, no diurnal lag, no solar). Used for skin (37 °C in stencil
     *  mode), the sky LWIR background (-40 °C), and other "this thing is
     *  intrinsically held at a temperature" cases. False (default) means
     *  Tier-1 (or Tier-2) dynamics drive the bulk temperature. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Thermal")
    bool bFixedTemperature = false;

    /** FixedTemperature_C's default, °C. Also what GetLevelTuple counts for a material that is
     *  not fixed, so such a material keeps the tuple (and LevelHash) it had when the field was
     *  counted whatever its value. */
    static constexpr float DefaultFixedTemperature_C = 20.0f;

    /** Absolute surface temperature in °C, used when bFixedTemperature is true. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Thermal",
        meta = (ClampMin = "-273.15", ClampMax = "5500.0",
                EditCondition = "bFixedTemperature"))
    float FixedTemperature_C = DefaultFixedTemperature_C;

    // ========================================================================
    // Micro-variation (ADR-0010 layers M2 + M3 — per-pixel additive deviations)
    // M1 (SSAO-aware sky-view) lives in the shader and uses SkyOpenness, not
    // an FMaterialThermal field.
    // ========================================================================

    /** Curvature/cavity bias amplitude (°C). Per-pixel additive layer driven by
     *  the normal's screen-space derivative — concave valleys read warmer than
     *  convex tops. 0 disables. Rocks ≈ 1.5, smooth metal 0. (ADR-0010 M2.) */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Thermal|Micro-variation",
        meta = (ClampMin = "0.0", ClampMax = "10.0"))
    float CurvatureGain = 0.0f;

    /** World-position noise spatial frequency (1/cm). Perlin noise sampled at
     *  `WorldPosition · NoiseScale`. Smaller = larger blobs; larger = finer
     *  grain. 0 disables. Typical: 0.01 (~1 m blobs) for rocks/foliage.
     *  (ADR-0010 M3.) */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Thermal|Micro-variation",
        meta = (ClampMin = "0.0"))
    float NoiseScale = 0.0f;

    /** World-position noise amplitude (°C, ± about zero). Sub-degree to a few
     *  degrees of within-class variation. Differentiates HISMC foliage
     *  instances and breaks within-surface flatness. (ADR-0010 M3.) */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Thermal|Micro-variation",
        meta = (ClampMin = "0.0", ClampMax = "10.0"))
    float NoiseAmplitude_C = 0.0f;

    /** How much this material's own colour says about the sun it takes up, 0..1: multiplies the sensor's
     *  FThermalConfig::AbsorptionDetailStrength for its surfaces. 1 = a surface whose dark parts absorb more (mineral,
     *  paint, wood, plastic). 0 = one whose colour misleads: leaves and skin reflect much of the near-infrared half
     *  of sunlight, and glass and water let light through. A library or palette saved before this field existed
     *  reads 1 for every type, its leaves and glass included. (ADR-0058.) */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Thermal|Micro-variation",
        meta = (ClampMin = "0.0", ClampMax = "1.0"))
    float AbsorptionDetail = 1.0f;

    // ========================================================================
    // Tier-2 physics fields: what a touch leaves behind and how it fades (RS ADR-0063;
    // RS::Thermal::Print::TouchedOf). No level reads them, and the component's Tier-2
    // resistance-network solve takes its own VolumetricHeatCapacity_J_per_m3K
    // (UThermalObjectComponent), not these. Presets and RS_Thermal= tags write them.
    // ========================================================================

    /** Bulk density (kg/m³). Concrete ≈ 2400, steel ≈ 7850, water = 1000,
     *  wood ≈ 600, asphalt ≈ 2300, foam insulation ≈ 30. Read by prints. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Thermal|Tier-2",
        meta = (ClampMin = "0.0"))
    float Density_kg_per_m3 = 2400.0f;

    /** Specific heat capacity (J/kg·K). Water = 4186 (highest of common
     *  materials), aluminum ≈ 900, concrete ≈ 800, steel ≈ 500, wood ≈ 1700.
     *  Read by prints. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Thermal|Tier-2",
        meta = (ClampMin = "0.0"))
    float SpecificHeat_J_per_kgK = 800.0f;

    // Planned consumer: conduction-on-contact (a later/opt-in M3.10.x item).
    /** Thermal conductivity (W/m·K). Copper ≈ 400, aluminum ≈ 240, steel ≈ 50,
     *  concrete ≈ 1.0, brick ≈ 0.7, wood ≈ 0.15, foam ≈ 0.04. Read by prints. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Thermal|Tier-2",
        meta = (ClampMin = "0.0"))
    float Conductivity_W_per_mK = 1.0f;

    /** How thick a sheet, board or wall of it is, mm: a thin one takes a touch right through and gives it off from both faces.
     *  Read by prints. A preset's is an ordinary guess and no measurement. 0: not said, as in an asset saved before this field was
     *  there; a library's type then takes its preset's four values (RS::Thermal::Print::TouchedOf). */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Thermal|Tier-2",
        meta = (ClampMin = "0.0"))
    float Thickness_mm = 0.0f;

    // ========================================================================
    // The LEVEL-CONSUMED field set (surface-state contract sections 4/5)
    // ========================================================================
    //
    /**
     * One raw level field, already scaled, as the level tuple's integer: defined for every input.
     * Below 2^30 in magnitude it is `FMath::RoundToInt`, exactly what the tuple always gave. That
     * is where RoundToInt is defined: on SSE it converts `2·Scaled + 0.5` (UnrealPlatformMathSSE.h),
     * which leaves the int32 range from 2^30 on, and NaN or ±Inf have no conversion at all. So the
     * rest is spelled out: from 2^30 to 2^31 (either sign) a float is a whole number already (its
     * spacing is 128 there) and converts exactly; at or above 2^31, +Inf included, gives
     * MAX_int32; below -2^31, -Inf and NaN give MIN_int32. NaN shares the bottom with -Inf and the
     * huge negatives, values no material can mean, and stays apart from every value one can. NaN
     * is found with FMath::IsNaN, a classification, not a comparison: a /fp:fast build (the Game
     * target's default) does not promise IEEE comparisons with NaN.
     * @param Scaled  The field times its scale (1000 for thousandths, 100 for hundredths), in float.
     * @return RoundToInt(Scaled) for |Scaled| < 2^30; Scaled itself for 2^30 <= |Scaled| and
     *         -2^31 <= Scaled < 2^31; MAX_int32 at or above 2^31; MIN_int32 below -2^31 or for NaN.
     */
    static int32 QuantizeLevelValue(float Scaled)
    {
        if (FMath::IsNaN(Scaled))        { return MIN_int32; }
        if (Scaled >= 2147483648.0f)     { return MAX_int32; }       // 2^31, exact in float
        if (Scaled < -2147483648.0f)     { return MIN_int32; }       // -2^31
        if (Scaled >= 1073741824.0f || Scaled < -1073741824.0f)     // 2^30: a whole number already
        {
            return (int32)Scaled;
        }
        return FMath::RoundToInt(Scaled);
    }

    /**
     * Exactly the fields `UThermalWorldSubsystem::AdvanceLevels` reads when it steps a
     * level: eps and alpha and the sky-view factor feed the equilibrium, the inertia
     * preset is tau, and the fixed-temperature pair short-circuits the whole thing.
     *
     * THE SET EVERY CONSUMER OF A POOLED / REGISTERED LEVEL READS. Three things use it
     * and must not drift from AdvanceLevels — extend all three together:
     *   1. AdvanceLevels itself (what a level's physics actually depends on),
     *   2. the inline-override MID pool's content hash (two slots may share one MID and
     *      therefore one level only if they agree here),
     *   3. the re-seed rule in UThermalWorldSubsystem::RegisterLevel (a re-register
     *      whose material differs HERE invalidates the stored temperature).
     *
     * Micro-variation (CurvatureGain / NoiseScale / NoiseAmplitude_C / AbsorptionDetail) and the Tier-2
     * fields are deliberately OUT: they are per-pixel or ODE-only, no level reads them,
     * so re-tagging an actor's noise gain must not cost it its stored heat. FixedTemperature_C
     * is IN only for a fixed material: AdvanceLevels reads it only under bFixedTemperature (and
     * the pooled MID's shader blends it in with IsFixed as the weight), so for a material that
     * is not fixed the tuple carries DefaultFixedTemperature_C in its place. Every other field
     * is read for a fixed material too: a held level still publishes its blend state (solar
     * dilution, tau) from eps, alpha, the sky-view factor, P and the air scale, seeds its ground
     * from them, and the pooled MID renders with eps.
     *
     * Quantized once, so LevelEquals and LevelHash agree by construction (equal implies
     * same hash) and neither trips on a float that round-tripped through tag parsing.
     * ADR-0028: `GroundThermalInertia_tiu` joins the set. It is level physics twice over —
     * it is a weight in the blend AND (for P > 0) it REPLACES the inertia preset as tau —
     * so a level whose P changed cannot keep a temperature computed under the old P.
     * ADR-0029: `AirCouplingScale` joins it for the same reason — a weight in the blend,
     * and through `TauScale` a different tau.
     * RS ADR-0066: `WaterHold_mm` joins it: the level's wet twin holds that much, so two materials
     * that hold unlike amounts cannot share one film.
     *
     * The float fields are scaled and rounded to the nearest integer; OutInertia is the enum's
     * value and OutFixed the bool as they are. Emissivity, SolarAbsorptivity, BulkTempOffset_C,
     * FixedTemperature_C and SkyViewFactor have no sanitiser in the blend to share, and the
     * editor's ClampMin/ClampMax bound them in the Details panel only, so a value written from
     * code, a tag or a Blueprint can be anything: each goes through QuantizeLevelValue, which is
     * RoundToInt where RoundToInt is defined and spells out the rest (saturating outside the
     * int32 range, NaN with the bottom).
     *
     * @param OutEps       Emissivity in thousandths (QuantizeLevelValue).
     * @param OutAlpha     SolarAbsorptivity in thousandths (QuantizeLevelValue).
     * @param OutInertia   The ThermalInertia preset's enum value.
     * @param OutOffset    BulkTempOffset_C in hundredths of a °C (QuantizeLevelValue).
     * @param OutFixed     bFixedTemperature.
     * @param OutFixedT    FixedTemperature_C in hundredths of a °C (QuantizeLevelValue) when
     *                     bFixedTemperature is set; DefaultFixedTemperature_C in hundredths when
     *                     it is not, whatever FixedTemperature_C holds.
     * @param OutSkyView   SkyViewFactor in thousandths (QuantizeLevelValue).
     * @param OutGroundP   GroundThermalInertia_tiu after RS::Thermal::SanitizeGroundInertia_tiu
     *                     (non-finite or <= 0 gives 0, capped at 5000), in whole tiu.
     * @param OutAirScale  AirCouplingScale after RS::Thermal::SanitizeAirCouplingScale
     *                     (non-finite gives 1, clamped to [1, 20]), in hundredths.
     * @param OutWaterHold GetWaterHold_mm, in hundredths of a mm.
     */
    void GetLevelTuple(int32& OutEps, int32& OutAlpha, uint8& OutInertia,
                       int32& OutOffset, bool& OutFixed, int32& OutFixedT,
                       int32& OutSkyView, int32& OutGroundP, int32& OutAirScale,
                       int32& OutWaterHold) const
    {
        OutEps      = QuantizeLevelValue(Emissivity * 1000.f);
        OutAlpha    = QuantizeLevelValue(SolarAbsorptivity * 1000.f);
        OutInertia  = (uint8)ThermalInertia;
        OutOffset   = QuantizeLevelValue(BulkTempOffset_C * 100.f);
        OutFixed    = bFixedTemperature;
        OutFixedT   = QuantizeLevelValue((bFixedTemperature ? FixedTemperature_C : DefaultFixedTemperature_C) * 100.f);
        OutSkyView  = QuantizeLevelValue(SkyViewFactor * 1000.f);
        // BOTH QUANTISE THE SANITISED VALUE, THROUGH THE SAME HELPERS THE BLEND USES.
        // Quantising the raw one is wrong twice over: `RoundToInt` of a NaN or an Inf is
        // formally undefined, and — the silent half — 75 and 20 would be two different
        // levels and two different pooled MIDs while the blend treats them as one physics,
        // as would 0.5 and 1. This tuple's whole job is "would these give an identical
        // level?", so it has to ask the question the blend will actually answer.
        //
        // Whole tiu: the property is a handbook number in the hundreds, and quantizing
        // finer would only make a float round-trip through tag parsing look like an edit.
        OutGroundP  = FMath::RoundToInt(RS::Thermal::SanitizeGroundInertia_tiu(GroundThermalInertia_tiu));
        // Hundredths of a scale: the property is a small dimensionless multiplier in
        // [1, 20], so 0.01 is finer than any authored value and coarse enough that a
        // float round-trip through tag parsing is not an edit.
        OutAirScale = FMath::RoundToInt(RS::Thermal::SanitizeAirCouplingScale(AirCouplingScale) * 100.f);
        OutWaterHold = FMath::RoundToInt(GetWaterHold_mm() * 100.f);
    }

    /** True when `O` would give a level identical PHYSICS to this one. A false here makes
     *  UThermalWorldSubsystem::RegisterLevel cold-start the level and re-seed its deep
     *  temperature, so only a field the level reads may make it false: FixedTemperature_C
     *  counts only for a fixed material (GetLevelTuple).
     *  @param O  The material to compare with.
     *  @return true when all ten GetLevelTuple values are equal: two materials that differ
     *          only in FixedTemperature_C are equal when neither is fixed. */
    bool LevelEquals(const FMaterialThermal& O) const
    {
        int32 A[4]; uint8 AI; bool AF; int32 AFT, ASV, AGP, AAS, AWH;
        int32 B[4]; uint8 BI; bool BF; int32 BFT, BSV, BGP, BAS, BWH;
        GetLevelTuple(A[0], A[1], AI, A[2], AF, AFT, ASV, AGP, AAS, AWH);
        O.GetLevelTuple(B[0], B[1], BI, B[2], BF, BFT, BSV, BGP, BAS, BWH);
        return A[0] == B[0] && A[1] == B[1] && AI == BI && A[2] == B[2]
            && AF == BF && AFT == BFT && ASV == BSV && AGP == BGP && AAS == BAS && AWH == BWH;
    }

    /** Hash over the same set — for pooling keys that carry a level.
     *  @return HashCombine over the GetLevelTuple values; equal for any two materials LevelEquals calls
     *          equal. The water it holds counts only where it is not what a material like it holds when
     *          nobody has said it: the hash is in the name of an inline material's level
     *          (RS::Thermal::MakeInlineKey), and one that says nothing of water keeps its name. The
     *          presets that hold another amount, and so give a new name: Vegetation, Water, Ice,
     *          Asphalt, Plaster, Wood and Fabric. */
    uint32 LevelHash() const
    {
        int32 Eps, Alpha, Offset, FixedT, SkyView, GroundP, AirScale, WaterHold; uint8 Inertia; bool bFixed;
        GetLevelTuple(Eps, Alpha, Inertia, Offset, bFixed, FixedT, SkyView, GroundP, AirScale, WaterHold);
        uint32 H = GetTypeHash(Eps);
        H = HashCombine(H, GetTypeHash(Alpha));
        H = HashCombine(H, GetTypeHash(Inertia));
        H = HashCombine(H, GetTypeHash(Offset));
        H = HashCombine(H, GetTypeHash(bFixed));
        H = HashCombine(H, GetTypeHash(FixedT));
        H = HashCombine(H, GetTypeHash(SkyView));
        H = HashCombine(H, GetTypeHash(GroundP));
        H = HashCombine(H, GetTypeHash(AirScale));
        if (WaterHold != FMath::RoundToInt(RS::Thermal::Wet::DefaultHold_mm(bFixed, (float)GroundP) * 100.f))
        {
            H = HashCombine(H, GetTypeHash(WaterHold));
        }
        return H;
    }

    /** Tier-1 τ from the ThermalInertia preset, in seconds. Mirrors
     *  ``UThermalObjectComponent::GetThermalTimeConstant_s`` for the no-per-object-
     *  override branch — Fast ~120 s, Medium ~1800 s, Slow ~14400 s. Used by
     *  ADR-0010's per-class Tier-1 relaxation, which has no
     *  ``UThermalObjectComponent`` to read the preset from.
     *  @return 120 for Fast, 14400 for Slow, and 1800 for Medium or any other value, in
     *          seconds. */
    float GetTauSeconds() const
    {
        switch (ThermalInertia)
        {
        case EThermalInertia::Fast:   return 120.0f;
        case EThermalInertia::Slow:   return 14400.0f;
        case EThermalInertia::Medium:
        default:                      return 1800.0f;
        }
    }
};
