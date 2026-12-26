// ThermalSkyTiltTests.cpp — the reflected sky depends on the surface's TILT (RS ADR-0032).
//
// Seven PURE tests, no world: the research note's §4 tilt table reproduced; the identity that
// makes beta = 0 a no-op against ADR-0031; monotonicity in beta; the F_sky <-> cos beta
// round-trip; what the CONSUMER (the sensor's own radiance model) actually does with it; the
// "landscape and stencil pixels do not move" case; and the render-set accumulator.
//
// WHERE THE EXPECTED NUMBERS COME FROM. Every number below was computed OUTSIDE this codebase, in
// a throwaway Python model of the note's §2.2 angular equation integrated over a tilted plane's
// visible sky (a 2-D quadrature first, then the 1-D azimuth-closed-form reduction the C++ uses,
// checked against each other to 6 decimals), with an independent Simpson band-Planck integral and
// a bisection inverse. The §4 rows were then compared against the note's own printed table, which
// was computed independently of the plugin. Nothing here was read off the code under test.
//
// WHY THE NOTE'S PRINTED §4 VALUES ARE NOT THE TIGHT BOUND — the same reason ThermalSkyInbandTests
// gives for §5, plus one more. (a) The note's chain and RS's differ in the LEVEL: RS scales the
// angular SHAPE so that beta = 0 lands exactly on Eq. 11, while the note used the integral's own
// beta = 0 value; the two differ by the `2E3(b) ~ e^(-1.7b)` approximation Eq. 11 carries, a
// factor of 1.0049 here. (b) The note's §5 CORRECTION recomputed its hemispherical row with Eq. 2
// as -10.42 C against the -10.7 the §4 table prints, and RS reproduces the CORRECTED number. So
// the §4 rows are asserted to 0.6 C — loose enough for both documented differences, tight enough
// that a coefficient typo (whole degrees) fails.
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -run=Automation -unattended -nullrhi \
//     -ExecCmds="Automation RunTests RealisticSensors.Thermal; Quit"

#include "Misc/AutomationTest.h"
#include "Thermal/ThermalSky.h"
#include "Thermal/ThermalRenderSet.h"
#include "Control/ThermalEnvironment.h"
// The sensor's OWN radiance model — see the PrivateIncludePaths note in the Build.cs.
#include "CameraSensors/Segmentation/Thermal/ThermalRadiancePipeline.h"

#include <limits>

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    constexpr EAutomationTestFlags TiltTestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    /** The note's §4 table, to 0.6 C / 0.012 in eps_w — see the header comment for the two
     *  documented differences this has to straddle. */
    constexpr float NoteTol_C   = 0.6f;
    constexpr float NoteTolEps  = 0.012f;

    /** Agreement with MY independent recompute of the SAME chain RS ships. 0.05 C is "the same
     *  arithmetic": nothing in this chain is tuned, so anything that moves it moves it by
     *  degrees, not by hundredths. */
    constexpr float RecomputeTol_C = 0.05f;

    /** The note's §4 / §5 reference case: 26.35 C air at 50 % RH (P_w 17.13 hPa, T_dp 15.1 C). */
    constexpr float RefAir_C = 26.35f;
    constexpr float RefRH    = 50.0f;

    /** Resolve the reference sky the way the world does, so the tests read the SAME numbers the
     *  render does rather than a parallel chain. */
    RS::Thermal::FSkyResolveResult ResolveRef(float Air_C = RefAir_C, float RH = RefRH,
                                              float Cloud = 0.0f)
    {
        RS::Thermal::FSkyResolveInputs In;
        In.AirTemperature_C = Air_C;
        In.Humidity_pct     = RH;
        In.CloudCover       = Cloud;
        In.Model            = EClearSkyModel::Humidity;
        return RS::Thermal::ResolveSky(In);
    }

    RS::Thermal::FSkyTiltTable BuildRef(const RS::Thermal::FSkyResolveResult& R, float Air_C = RefAir_C)
    {
        return RS::Thermal::BuildSkyTiltTable(R.InbandTotalEmissivityLBL, R.InbandClearEmissivity,
                                              R.CloudFractionEffective, Air_C);
    }

    /** eps_w at a tilt in DEGREES, through the table's own interpolator. */
    float EpsWAtDeg(const RS::Thermal::FSkyTiltTable& T, float Deg)
    {
        return T.EvaluateAtCosTilt(FMath::Cos(FMath::DegreesToRadians(Deg)));
    }
}

// ============================================================================
// 1. The research note's §4 tilt table, four rows, reproduced
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalSkyTiltNoteTableTest,
    "RealisticSensors.Thermal.Sky.Tilt.NoteTable",
    TiltTestFlags)

bool FRSThermalSkyTiltNoteTableTest::RunTest(const FString& Parameters)
{
    const RS::Thermal::FSkyResolveResult R = ResolveRef();
    const RS::Thermal::FSkyTiltTable T = BuildRef(R);

    // in-band note §4, the 26.35 C / 50 % column: beta, F_sky, sky-part eps, sky-part T,
    // T_refl against a ground at 30 C with eps = 1 for the non-sky half.
    struct FRow { float Deg; float F; float EpsW; float TSkyPart_C; float TRefl_C; };
    const FRow Rows[] = {
        { 0.0f,  1.00f, 0.527f, -10.7f, -10.7f },
        { 30.0f, 0.93f, 0.554f,  -8.2f,  -5.0f },
        { 60.0f, 0.75f, 0.608f,  -3.2f,  +6.3f },
        { 90.0f, 0.50f, 0.679f,  +2.9f, +17.3f },
    };

    const float BAir = RS::Thermal::BandRadiance(RefAir_C + RS::Thermal::CelsiusToKelvin);
    const float BGnd = RS::Thermal::BandRadiance(30.0f + RS::Thermal::CelsiusToKelvin);

    for (const FRow& Row : Rows)
    {
        const float CosB = FMath::Cos(FMath::DegreesToRadians(Row.Deg));

        // F_sky is ANALYTIC — (1 + cos beta)/2 — so it is asserted tight. If this drifts, the
        // channel inversion is wrong and every row below is meaningless.
        TestEqual(FString::Printf(TEXT("note4 beta=%.0f F_sky"), Row.Deg),
                  RS::Thermal::SkyViewFactorFromTilt(CosB), Row.F, 0.005f);

        const float EpsW = EpsWAtDeg(T, Row.Deg);
        TestEqual(FString::Printf(TEXT("note4 beta=%.0f eps_w"), Row.Deg),
                  EpsW, Row.EpsW, NoteTolEps);

        // The sky PART's own apparent temperature: B^-1(eps_w * B(T_air)).
        const float TSkyPart = RS::Thermal::SkyTemperatureInbandFromEmissivity(EpsW, RefAir_C);
        TestEqual(FString::Printf(TEXT("note4 beta=%.0f T_sky-part"), Row.Deg),
                  TSkyPart, Row.TSkyPart_C, NoteTol_C);

        // The whole reflected background: the sky part over F, a 30 C blackbody ground over 1-F.
        const float F = RS::Thermal::SkyViewFactorFromTilt(CosB);
        const float TRefl = RS::Thermal::BandTemperatureK(F * EpsW * BAir + (1.0f - F) * BGnd)
                          - RS::Thermal::CelsiusToKelvin;
        TestEqual(FString::Printf(TEXT("note4 beta=%.0f T_refl"), Row.Deg),
                  TRefl, Row.TRefl_C, NoteTol_C);
    }

    // MY independent recompute of the chain RS actually ships (ratio-normalised to Eq. 11), which
    // is tighter than the note's printed column and is what catches a real regression.
    TestEqual(TEXT("recompute beta=0 eps_w"),  EpsWAtDeg(T, 0.0f),  0.5302f, 0.0015f);
    TestEqual(TEXT("recompute beta=30 eps_w"), EpsWAtDeg(T, 30.0f), 0.5572f, 0.0015f);
    TestEqual(TEXT("recompute beta=60 eps_w"), EpsWAtDeg(T, 60.0f), 0.6123f, 0.0015f);
    TestEqual(TEXT("recompute beta=90 eps_w"), EpsWAtDeg(T, 90.0f), 0.6838f, 0.0015f);
    return true;
}

// ============================================================================
// 2. THE IDENTITY: beta = 0 IS ADR-0031's hemispherical sky, exactly
// ============================================================================
//
// This is the test that says every face-up surface in the suite is unmoved — S12's three
// horizontal plates, the landscape under any outdoor profile, and every stencil-mode frame.
// EXACT equality (not a tolerance): the table is built by scaling a SHAPE RATIO onto the
// resolve's own clear-sky value and re-applying the same cloud term, so entry 0 is the same
// float that came out of the resolve. A tolerance here would hide a refactor that recomputed
// entry 0 through the integral instead and shifted it by the Eq. 11 approximation (~0.3 K).
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalSkyTiltHemisphericalIdentityTest,
    "RealisticSensors.Thermal.Sky.Tilt.HemisphericalIdentity",
    TiltTestFlags)

bool FRSThermalSkyTiltHemisphericalIdentityTest::RunTest(const FString& Parameters)
{
    // Four cases spanning both models, clear and overcast, and the grey indoor ceiling — the
    // identity has to hold for all of them or some scene's face-up content moves.
    struct FCase { const TCHAR* Name; float Air; float RH; float Cloud; EClearSkyModel Model; float Fixed; };
    const FCase Cases[] = {
        { TEXT("humidity clear"),    26.35f, 50.0f, 0.0f, EClearSkyModel::Humidity, 0.0f   },
        { TEXT("humidity overcast"), 18.10f, 50.0f, 1.0f, EClearSkyModel::Humidity, 0.0f   },
        { TEXT("humidity dry cold"),  5.00f, 70.0f, 0.3f, EClearSkyModel::Humidity, 0.0f   },
        { TEXT("fixed indoor grey"), 21.00f, 50.0f, 0.0f, EClearSkyModel::Fixed,    21.5f  },
    };

    for (const FCase& C : Cases)
    {
        RS::Thermal::FSkyResolveInputs In;
        In.AirTemperature_C = C.Air;
        In.Humidity_pct     = C.RH;
        In.CloudCover       = C.Cloud;
        In.Model            = C.Model;
        In.FixedClearSkyTemperature_C  = C.Fixed;
        In.FixedClearSkyReferenceAir_C = C.Air;
        const RS::Thermal::FSkyResolveResult R = RS::Thermal::ResolveSky(In);
        const RS::Thermal::FSkyTiltTable T = BuildRef(R, C.Air);

        TestEqual(FString::Printf(TEXT("%s: table[0] == SkyInbandEmissivity EXACTLY"), C.Name),
                  T.WindowEmissivity[0], R.InbandEmissivity);

        // And therefore the temperature a beta = 0 pixel reflects is the frame's own sky.
        TestEqual(FString::Printf(TEXT("%s: beta=0 sky T == SkyTemperatureInband_C"), C.Name),
                  RS::Thermal::SkyTemperatureInbandFromEmissivity(EpsWAtDeg(T, 0.0f), C.Air),
                  R.SkyTemperatureInband_C, 1e-3f);

        // The GREY case additionally has to be FLAT: a ceiling has no angular structure, so a
        // tilted indoor surface must reflect the same ceiling a face-up one does.
        if (C.Model == EClearSkyModel::Fixed)
        {
            TestEqual(TEXT("grey ceiling is flat in beta"),
                      EpsWAtDeg(T, 90.0f), EpsWAtDeg(T, 0.0f), 1e-6f);
        }
    }
    return true;
}

// ============================================================================
// 3. Monotone in beta — a leaning plane sees a WARMER sky
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalSkyTiltMonotoneTest,
    "RealisticSensors.Thermal.Sky.Tilt.MonotoneInBeta",
    TiltTestFlags)

bool FRSThermalSkyTiltMonotoneTest::RunTest(const FString& Parameters)
{
    const RS::Thermal::FSkyResolveResult R = ResolveRef();
    const RS::Thermal::FSkyTiltTable T = BuildRef(R);

    // The physics: tilting away from the zenith trades cold zenith sky for warm horizon sky, so
    // eps_w rises with beta — STRICTLY, at every one of the 18 cells. A non-monotone table would
    // mean the angular equation or the visible-solid-angle weighting has a sign error somewhere
    // in the middle of the range, which a four-row spot check would step straight over.
    // NON-DECREASING everywhere, and STRICTLY increasing while below saturation. The distinction
    // is physics, not tolerance: `eps_s(θ)` tends to 1 at the horizon (the atmosphere is opaque
    // along an infinite slant path), so a steep underside sees a sky that IS a blackbody at air
    // temperature and the table legitimately flattens at 1. Asserting strict increase across the
    // saturated tail would be asserting that an emissivity can exceed 1.
    for (int32 j = 1; j < RS::Thermal::TiltTableEntries; ++j)
    {
        const float Prev = T.WindowEmissivity[j - 1], Cur = T.WindowEmissivity[j];
        TestTrue(FString::Printf(TEXT("eps_w never decreases at entry %d (%.4f >= %.4f)"),
                                 j, Cur, Prev), Cur >= Prev - 1e-6f);
        if (Prev < 0.999f)
        {
            TestTrue(FString::Printf(TEXT("eps_w strictly increases at entry %d (%.4f > %.4f)"),
                                     j, Cur, Prev), Cur > Prev);
        }
    }

    // And the whole span is the size the note says it is: a wall's sky part is far warmer than a
    // roof's. Guards against a table that is monotone but nearly flat (e.g. the shape ratio
    // accidentally collapsing to 1).
    const float SpanK = RS::Thermal::SkyTemperatureInbandFromEmissivity(EpsWAtDeg(T, 90.0f), RefAir_C)
                      - RS::Thermal::SkyTemperatureInbandFromEmissivity(EpsWAtDeg(T, 0.0f), RefAir_C);
    TestTrue(FString::Printf(TEXT("roof-to-wall sky span is 10-20 K (got %.2f)"), SpanK),
             SpanK > 10.0f && SpanK < 20.0f);
    return true;
}

// ============================================================================
// 4. The channel round-trip: F_sky -> cos beta -> F_sky
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalSkyTiltCosRoundTripTest,
    "RealisticSensors.Thermal.Sky.Tilt.CosRoundTrip",
    TiltTestFlags)

bool FRSThermalSkyTiltCosRoundTripTest::RunTest(const FString& Parameters)
{
    // The inversion the decode performs is only as good as its round-trip. Walk the whole [0,1]
    // channel range, not the three convenient angles.
    for (int32 i = 0; i <= 100; ++i)
    {
        const float F = float(i) / 100.0f;
        const float CosB = RS::Thermal::CosTiltFromSkyViewFactor(F);
        TestEqual(FString::Printf(TEXT("F=%.2f round-trips"), F),
                  RS::Thermal::SkyViewFactorFromTilt(CosB), F, 1e-6f);
    }
    // The three anchors, stated so the relationship is readable rather than only asserted.
    TestEqual(TEXT("face-up F=1 -> cos beta = 1"),   RS::Thermal::CosTiltFromSkyViewFactor(1.0f),  1.0f,  1e-6f);
    TestEqual(TEXT("vertical F=0.5 -> cos beta = 0"), RS::Thermal::CosTiltFromSkyViewFactor(0.5f),  0.0f,  1e-6f);
    TestEqual(TEXT("face-down F=0 -> cos beta = -1"), RS::Thermal::CosTiltFromSkyViewFactor(0.0f), -1.0f,  1e-6f);
    return true;
}

// ============================================================================
// 5. THE CONSUMER: what the sensor's radiance model actually renders
// ============================================================================
//
// The tests above prove the sky. This one proves the PICTURE changed, by running the sensor's own
// FThermalRadianceModel — the same struct ComputeTemperatureField uses — on ADR-0031's inputs and
// on ADR-0032's, and asserting the difference. Without this, every number above could be right
// and the render still reflect the old single sky (that is exactly the hole ADR-0031's own
// `TODO(test)` records at the endpoint line).
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalSkyTiltConsumerTest,
    "RealisticSensors.Thermal.Sky.Tilt.ConsumerDeltas",
    TiltTestFlags)

bool FRSThermalSkyTiltConsumerTest::RunTest(const FString& Parameters)
{
    const RS::Thermal::FSkyResolveResult R = ResolveRef();
    const RS::Thermal::FSkyTiltTable T = BuildRef(R);

    FThermalRadianceModel Rad;
    Rad.InitRBand(RS::Thermal::InbandLowMicrons, RS::Thermal::InbandHighMicrons);

    constexpr float Eps     = 0.05f;             // bare metal — where the reflected term is the picture
    constexpr float TSurf_C = 30.0f;
    const float TGround_C   = RefAir_C + 20.0f;  // a sunlit ground, the daytime case

    // ADR-0031's endpoints: ONE hemispherical sky, and AIR for the non-sky half.
    const float SkyHemiEnd = Rad.EnvEndpoint(R.SkyTemperatureInband_C);
    const float AirEnd     = Rad.EnvEndpoint(RefAir_C);
    // ADR-0032's: a per-tilt sky, and the GROUND for the non-sky half.
    const float GroundEnd  = Rad.EnvEndpoint(TGround_C);

    // Hand arithmetic, computed offline (see the header): the three rows are
    //   beta=0 : -7.907 -> -7.907   delta  +0.000 K   (the identity, on the CONSUMER side)
    //   beta=45: -1.986 -> +5.472   delta  +7.457 K
    //   beta=90: +10.858 -> +27.090 delta +16.232 K
    struct FRow { float Deg; float Old_C; float New_C; float Delta_K; };
    const FRow Rows[] = {
        {  0.0f,  -7.907f,  -7.907f,  0.000f },
        { 45.0f,  -1.986f,  +5.472f,  7.457f },
        { 90.0f, +10.858f, +27.090f, 16.232f },
    };

    for (const FRow& Row : Rows)
    {
        const float CosB = FMath::Cos(FMath::DegreesToRadians(Row.Deg));
        const float F    = RS::Thermal::SkyViewFactorFromTilt(CosB);
        const float SkyTiltEnd = Rad.EnvEndpoint(
            RS::Thermal::SkyTemperatureInbandFromEmissivity(T.EvaluateAtCosTilt(CosB), RefAir_C));

        const float Old = Rad.Evaluate(TSurf_C, Eps, F, SkyHemiEnd, AirEnd).ApparentTempC;
        const float New = Rad.Evaluate(TSurf_C, Eps, F, SkyTiltEnd,  GroundEnd).ApparentTempC;

        TestEqual(FString::Printf(TEXT("beta=%.0f ADR-0031 apparent"), Row.Deg),
                  Old, Row.Old_C, RecomputeTol_C);
        TestEqual(FString::Printf(TEXT("beta=%.0f ADR-0032 apparent"), Row.Deg),
                  New, Row.New_C, RecomputeTol_C);
        TestEqual(FString::Printf(TEXT("beta=%.0f delta"), Row.Deg),
                  New - Old, Row.Delta_K, RecomputeTol_C);
    }

    // The SIGN is the headline of the ADR: a vertical low-eps surface was rendered far too COLD.
    TestTrue(TEXT("a vertical bare-metal face warms by more than 10 K"),
             (Rows[2].Delta_K > 10.0f));
    return true;
}

// ============================================================================
// 6. Landscape and stencil pixels do not move (no gate needed — see ADR-0032)
// ============================================================================
//
// Neither carries a per-pixel normal: both fill F_sky uniformly with the profile's SkyOpenness.
// Every outdoor climate preset authors that at 1.0, so both land on beta = 0 and are unchanged.
// This test pins the CLAIM, not just the arithmetic: it asserts the ADR's stated reason (openness
// 1 -> beta 0 -> the hemispherical row) rather than asserting a gate that does not exist.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalSkyTiltUniformSkyViewTest,
    "RealisticSensors.Thermal.Sky.Tilt.UniformSkyViewUnchanged",
    TiltTestFlags)

bool FRSThermalSkyTiltUniformSkyViewTest::RunTest(const FString& Parameters)
{
    const RS::Thermal::FSkyResolveResult R = ResolveRef();
    const RS::Thermal::FSkyTiltTable T = BuildRef(R);

    FThermalRadianceModel Rad;
    Rad.InitRBand(RS::Thermal::InbandLowMicrons, RS::Thermal::InbandHighMicrons);

    // The landscape/stencil case: openness 1 (every outdoor preset), so F = 1 for every pixel.
    constexpr float F = 1.0f;
    const float CosB  = RS::Thermal::CosTiltFromSkyViewFactor(F);
    TestEqual(TEXT("uniform F=1 recovers beta=0"), CosB, 1.0f, 1e-6f);

    const float SkyHemiEnd = Rad.EnvEndpoint(R.SkyTemperatureInband_C);
    const float SkyTiltEnd = Rad.EnvEndpoint(
        RS::Thermal::SkyTemperatureInbandFromEmissivity(T.EvaluateAtCosTilt(CosB), RefAir_C));
    const float AirEnd     = Rad.EnvEndpoint(RefAir_C);
    const float GroundEnd  = Rad.EnvEndpoint(RefAir_C + 20.0f);

    // Across the emissivity range terrain and stencil classes actually use.
    for (float Eps : { 0.05f, 0.50f, 0.93f, 0.98f })
    {
        const float Old = Rad.Evaluate(20.0f, Eps, F, SkyHemiEnd, AirEnd).ApparentTempC;
        const float New = Rad.Evaluate(20.0f, Eps, F, SkyTiltEnd,  GroundEnd).ApparentTempC;
        // 1e-3 K, not exact equality: the two paths reach the same sky through one extra band-LUT
        // round-trip (eps_w -> T -> endpoint), whose interpolation error is ~1e-4 K. The GROUND
        // endpoint differs by 20 K and must not show up at all, because F = 1 zeroes its weight.
        TestEqual(FString::Printf(TEXT("eps=%.2f face-up pixel unmoved"), Eps), New, Old, 1e-3f);
    }
    return true;
}

// ============================================================================
// 7. The render-set accumulator separates different sets
// ============================================================================
//
// SCOPE, STATED HONESTLY. This proves the INSTRUMENT: that the accumulator distinguishes two
// different sets of actors and does NOT distinguish two orderings of the same set. It does not
// prove the wiring — that the thing being accumulated really is what the thermal pass drew —
// which needs a world and a capture, and is instead evidenced by the M1 day-vs-night pair whose
// hashes are reported beside their vegetation shares.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalRenderSetHashTest,
    "RealisticSensors.Thermal.RenderSet.Hash",
    TiltTestFlags)

bool FRSThermalRenderSetHashTest::RunTest(const FString& Parameters)
{
    auto Fold = [](const TArray<FString>& Names, uint64& H, int32& N)
    {
        H = 0; N = 0; int32 C = 0;
        for (const FString& S : Names) { RS::Thermal::AccumulateRenderSet(H, N, C, S, 1); }
    };

    const TArray<FString> Full     = { TEXT("Grass_01"), TEXT("Grass_02"), TEXT("Car_Body"), TEXT("Truck") };
    const TArray<FString> Reversed = { TEXT("Truck"), TEXT("Car_Body"), TEXT("Grass_02"), TEXT("Grass_01") };
    const TArray<FString> Hidden   = { TEXT("Grass_01"), TEXT("Car_Body"), TEXT("Truck") };          // one dropped
    const TArray<FString> Swapped  = { TEXT("Grass_01"), TEXT("Grass_03"), TEXT("Car_Body"), TEXT("Truck") };

    uint64 HF, HR, HH, HS; int32 NF, NR, NH, NS;
    Fold(Full, HF, NF); Fold(Reversed, HR, NR); Fold(Hidden, HH, NH); Fold(Swapped, HS, NS);

    // ORDER INDEPENDENCE — the property that keeps a binding-array reshuffle from reading as a
    // residency change. This is the false positive the instrument exists to avoid.
    TestEqual(TEXT("same set, different order -> same hash"), HR, HF);
    TestEqual(TEXT("same set, different order -> same count"), NR, NF);

    // THE RED CASE: one actor hidden (the residency race's signature) must be visible on disk.
    TestNotEqual(TEXT("one actor dropped -> hash differs"), HH, HF);
    TestEqual(TEXT("one actor dropped -> count drops"), NH, NF - 1);

    // Same COUNT, different membership — the case a count alone would miss, which is why the
    // hash is on the wire beside it rather than instead of it.
    TestEqual(TEXT("swapped set keeps the count"), NS, NF);
    TestNotEqual(TEXT("swapped set -> hash differs"), HS, HF);

    // An empty walk is 0/0, not a stale set.
    uint64 HE = 0; int32 NE = 0;
    Fold({}, HE, NE);
    TestEqual(TEXT("empty render set hashes to 0"), HE, uint64(0));
    TestEqual(TEXT("empty render set counts 0"), NE, 0);
    return true;
}


// ============================================================================
// 8. PARTIAL residency inside one member key is visible
// ============================================================================
//
// THE RED THIS EXISTS FOR. A member key is per (actor, material type), so every grass HISM on
// `Landscape_2` collapses to ONE key, and the key survives while ANY of its components still
// resolves. Round 1 folded the key's NAME only, so the hash was CONSTANT across exactly the
// residency race it was built to detect — measured on M1: render_set_count 153, identical for
// f22-f30, day and night. Folding the resolved COMPONENT COUNT into the hash is what makes a
// dropped HISM visible.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalRenderSetComponentsTest,
    "RealisticSensors.Thermal.RenderSet.Components",
    TiltTestFlags)

bool FRSThermalRenderSetComponentsTest::RunTest(const FString& Parameters)
{
    auto Fold = [](const TArray<TPair<FString, int32>>& Members,
                   uint64& H, int32& N, int32& C)
    {
        H = 0; N = 0; C = 0;
        for (const TPair<FString, int32>& M : Members)
        {
            RS::Thermal::AccumulateRenderSet(H, N, C, M.Key, M.Value);
        }
    };

    // One landscape actor whose grass type holds 12 HISM components, plus two other members.
    const TArray<TPair<FString, int32>> Full =
        { {TEXT("Landscape_2/Vegetation"), 12}, {TEXT("Car/Body"), 1}, {TEXT("Truck/Paint"), 1} };
    // The race: ONE grass HISM did not resolve this frame. Same key, same key COUNT.
    const TArray<TPair<FString, int32>> OneHISMDropped =
        { {TEXT("Landscape_2/Vegetation"), 11}, {TEXT("Car/Body"), 1}, {TEXT("Truck/Paint"), 1} };
    const TArray<TPair<FString, int32>> Reordered =
        { {TEXT("Truck/Paint"), 1}, {TEXT("Landscape_2/Vegetation"), 12}, {TEXT("Car/Body"), 1} };

    uint64 HF, HD, HR; int32 NF, ND, NR, CF, CD, CR;
    Fold(Full, HF, NF, CF);
    Fold(OneHISMDropped, HD, ND, CD);
    Fold(Reordered, HR, NR, CR);

    // The key count CANNOT see it — this is the round-1 blindness, asserted so the reason the
    // component count exists is on the record rather than in a commit message.
    TestEqual(TEXT("key count is BLIND to a dropped component"), ND, NF);

    // The hash and the component count both do.
    TestNotEqual(TEXT("dropped component -> hash differs"), HD, HF);
    TestEqual(TEXT("component count drops by one"), CD, CF - 1);
    TestEqual(TEXT("full set counts every component"), CF, 14);

    // And order independence survives the widening.
    TestEqual(TEXT("reordered -> same hash"), HR, HF);
    TestEqual(TEXT("reordered -> same component count"), CR, CF);
    return true;
}

// ============================================================================
// 9. Round 2 — IsValid is a check on the INPUTS, so the ADR-0031 fallback is reachable
// ============================================================================
//
// Round 1's `IsValid()` read `WindowEmissivity[0] > 0`, which `BuildSkyTiltTable` can never
// produce false for: it floors its clear-sky input at KINDA_SMALL_NUMBER before writing entry 0.
// So `ComputeTemperatureField`'s "no resolve behind this environment -> ADR-0031" branch was
// unreachable, and a hand-built all-zero environment would have reflected the band inverse's
// 150 K bracket floor (about -123 C) rather than falling back.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalSkyTiltValidityTest,
    "RealisticSensors.Thermal.Sky.Tilt.InputValidity",
    TiltTestFlags)

bool FRSThermalSkyTiltValidityTest::RunTest(const FString& Parameters)
{
    // A real resolve is valid.
    const RS::Thermal::FSkyResolveResult R = ResolveRef();
    TestTrue(TEXT("a resolved sky builds a VALID table"), BuildRef(R).IsValid());

    // An environment that never went through the resolve carries zeros. THIS is the case the
    // fallback exists for, and the case round 1 could not detect.
    TestFalse(TEXT("all-zero environment -> INVALID"),
              RS::Thermal::BuildSkyTiltTable(0.0f, 0.0f, 0.0f, 0.0f).IsValid());
    TestFalse(TEXT("zero clear eps_w -> INVALID"),
              RS::Thermal::BuildSkyTiltTable(0.81f, 0.0f, 0.0f, 20.0f).IsValid());
    TestFalse(TEXT("NaN air -> INVALID"),
              RS::Thermal::BuildSkyTiltTable(0.81f, 0.53f, 0.0f,
                                             std::numeric_limits<float>::quiet_NaN()).IsValid());
    // The indoor ceiling (eps_w > 1) is LEGITIMATE and must stay valid.
    TestTrue(TEXT("indoor ceiling eps_w > 1 stays VALID"),
             RS::Thermal::BuildSkyTiltTable(1.0f, 1.0079f, 0.0f, 21.0f).IsValid());
    return true;
}

// ============================================================================
// 9b. The shortcuts of the tilt table and of the band inverse give the floats of the long way
// ============================================================================
namespace
{
    /** TiltSkyPartShape's sum with nothing kept: every node's angle, weight and emissivity worked out in one loop. */
    float LongTiltShape(float Es, float Beta)
    {
        const float SinB = FMath::Sin(Beta), CosB = FMath::Cos(Beta);
        const double Step = double(HALF_PI) / 256.0;
        double Num = 0.0, Den = 0.0;
        for (int32 i = 0; i < 256; ++i)
        {
            const double Th = (double(i) + 0.5) * Step, St = FMath::Sin(Th), Ct = FMath::Cos(Th);
            const double A = St * double(SinB), B = Ct * double(CosB), AbsA = FMath::Abs(A);
            double Ring = 0.0;
            if (B >= AbsA) { Ring = 2.0 * PI * B; }
            else if (B > -AbsA)
            {
                const double Phi0 = FMath::Acos(FMath::Clamp(-B / A, -1.0, 1.0));
                Ring = 2.0 * B * Phi0 + 2.0 * A * FMath::Sin(Phi0);
            }
            if (Ring <= 0.0) { continue; }
            const double W = Ring * St * Step;
            Num += double(RS::Thermal::SkyAngularEmissivity(Es, float(Ct))) * W;
            Den += W;
        }
        return Den <= 0.0 ? RS::Thermal::SkyAngularEmissivity(Es, 0.0f) : float(Num / Den);
    }

    /** BandTemperatureK asking the radiance at every halving. */
    float LongBandTemperatureK(float L)
    {
        double Lo = 150.0, Hi = 700.0;
        if (L <= RS::Thermal::BandRadiance(float(Lo))) { return float(Lo); }
        if (L >= RS::Thermal::BandRadiance(float(Hi))) { return float(Hi); }
        while (Hi - Lo > 1e-4)
        {
            const double Mid = 0.5 * (Lo + Hi);
            if (RS::Thermal::BandRadiance(float(Mid)) < L) { Lo = Mid; } else { Hi = Mid; }
        }
        return float(0.5 * (Lo + Hi));
    }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalSkyShortcutsExactTest,
    "RealisticSensors.Thermal.Sky.Tilt.ShortcutsAreExact",
    TiltTestFlags)

bool FRSThermalSkyShortcutsExactTest::RunTest(const FString& Parameters)
{
    using namespace RS::Thermal;
    int32 WrongRows = 0, WrongShapes = 0, WrongTemperatures = 0;
    for (float Es = 0.30f; Es < 1.05f; Es += 0.0171f)
    {
        const float Ew = 0.55f;
        const FSkyTiltTable Table = BuildSkyTiltTable(Es, Ew, 0.0f, 20.0f);   // no cloud: the row is the shape's share of Ew
        const auto Long = [Es](float Beta) { return Es >= 1.0f ? 1.0f : LongTiltShape(Es, Beta); };
        const float Shape0 = Long(0.0f);
        for (int32 j = 0; j < TiltTableEntries; ++j)
        {
            const float Beta = FMath::DegreesToRadians(float(j) * TiltTableStepDeg), Shape = Long(Beta);
            WrongRows += Table.WindowEmissivity[j] != FMath::Min(Ew * (Shape / Shape0), 1.0f);
            WrongShapes += TiltSkyPartShape(Es, Beta) != Shape;
        }
    }
    TestEqual(TEXT("every row of the tilt table"), WrongRows, 0);
    TestEqual(TEXT("and TiltSkyPartShape itself"), WrongShapes, 0);
    // A step that is no round part of the guide's quarter kelvin or of a halving; the ends and beyond them too.
    for (float T = 148.0f; T < 702.0f; T += 0.0371f)
    {
        const float L = BandRadiance(T);
        WrongTemperatures += BandTemperatureK(L) != LongBandTemperatureK(L);
    }
    TestEqual(TEXT("every temperature of a band radiance"), WrongTemperatures, 0);
    TestEqual(TEXT("no radiance"), BandTemperatureK(0.0f), 150.0f);
    return true;
}

// ============================================================================
// 10. Round 2 — the table runs past 90 deg, so an UNDERSIDE is not clamped
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalSkyTiltUndersideTest,
    "RealisticSensors.Thermal.Sky.Tilt.Underside",
    TiltTestFlags)

bool FRSThermalSkyTiltUndersideTest::RunTest(const FString& Parameters)
{
    const RS::Thermal::FSkyResolveResult R = ResolveRef();
    const RS::Thermal::FSkyTiltTable T = BuildRef(R);

    TestEqual(TEXT("the table spans 0..180 deg"), RS::Thermal::TiltTableEntries, 37);

    // An underside reads F_sky < 0.5 and inverts past 90 deg. Offline recompute of the same
    // chain: eps_w is 0.6838 at 90 and 0.7766 at 120 -- clamping to the 90 row under-reads it.
    TestEqual(TEXT("eps_w at beta=120"), EpsWAtDeg(T, 120.0f), 0.7766f, 0.0025f);
    TestEqual(TEXT("eps_w at beta=150"), EpsWAtDeg(T, 150.0f), 0.9044f, 0.0025f);
    TestTrue(TEXT("beta=120 is warmer than the beta=90 row it used to clamp to"),
             EpsWAtDeg(T, 120.0f) > EpsWAtDeg(T, 90.0f) + 0.05f);

    // Non-decreasing across the WHOLE extended range — including the β = 180° row, whose visible
    // sky is empty and whose value is the GRAZING limit (≈ 1), not a fallback to the hemisphere.
    for (int32 j = 1; j < RS::Thermal::TiltTableEntries; ++j)
    {
        TestTrue(FString::Printf(TEXT("eps_w never decreases at entry %d (%.4f >= %.4f)"),
                                 j, T.WindowEmissivity[j], T.WindowEmissivity[j - 1]),
                 T.WindowEmissivity[j] >= T.WindowEmissivity[j - 1] - 1e-6f);
    }
    TestTrue(TEXT("the beta=180 row is the grazing limit, not the hemispherical value"),
             T.WindowEmissivity[RS::Thermal::TiltTableEntries - 1] > 0.95f);
    // And the identity still holds after the extension.
    TestEqual(TEXT("entry 0 is STILL the hemispherical value"),
              T.WindowEmissivity[0], R.InbandEmissivity);
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
