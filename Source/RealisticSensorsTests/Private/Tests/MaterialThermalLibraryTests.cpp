// MaterialThermalLibraryTests.cpp — resolver unit tests (no render).
#include "Misc/AutomationTest.h"
#include "Thermal/MaterialThermalLibrary.h"
#include "Thermal/SlotKeyResolve.h"
#include "Thermal/MaterialTypeId.h"
#include "Materials/Material.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Engine/StaticMesh.h"
#include "../TestWorldHelpers.h"
#include "CameraSensors/Segmentation/ThermalSensor.h"
#include "Components/StaticMeshComponent.h"
#include "UObject/Package.h"
#include "Math/Float16.h"

#include <limits>

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;
}

// Exact match: a base material registered to a type resolves to that type.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSMatLibExactMatchTest,
    "RealisticSensors.MaterialLibrary.Resolve.ExactMatch",
    TestFlags)
bool FRSMatLibExactMatchTest::RunTest(const FString& Parameters)
{
    UMaterial* Base = NewObject<UMaterial>(GetTransientPackage());
    TMap<const UMaterialInterface*, FName> Map;
    Map.Add(Base, FName("Glass"));

    TestEqual(TEXT("base material resolves to its type"),
        ResolveTypeForMaterial(Base, Map), FName("Glass"));
    return true;
}

// Parent-walk: a MID parented to a registered base resolves via its parent.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSMatLibParentWalkTest,
    "RealisticSensors.MaterialLibrary.Resolve.ParentWalk",
    TestFlags)
bool FRSMatLibParentWalkTest::RunTest(const FString& Parameters)
{
    UMaterial* Base = NewObject<UMaterial>(GetTransientPackage());
    UMaterialInstanceDynamic* Mid = UMaterialInstanceDynamic::Create(Base, GetTransientPackage());
    TMap<const UMaterialInterface*, FName> Map;
    Map.Add(Base, FName("Glass"));

    TestEqual(TEXT("MID resolves via parent chain"),
        ResolveTypeForMaterial(Mid, Map), FName("Glass"));
    return true;
}

// Miss: an unregistered material resolves to None.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSMatLibMissTest,
    "RealisticSensors.MaterialLibrary.Resolve.Miss",
    TestFlags)
bool FRSMatLibMissTest::RunTest(const FString& Parameters)
{
    UMaterial* A = NewObject<UMaterial>(GetTransientPackage());
    UMaterial* B = NewObject<UMaterial>(GetTransientPackage());
    TMap<const UMaterialInterface*, FName> Map;
    Map.Add(A, FName("Glass"));

    TestEqual(TEXT("unregistered material resolves to None"),
        ResolveTypeForMaterial(B, Map), NAME_None);
    return true;
}

// Precedence: explicit override type wins over the library match.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSMatLibPrecedenceOverrideWinsTest,
    "RealisticSensors.MaterialLibrary.Precedence.OverrideWins",
    TestFlags)
bool FRSMatLibPrecedenceOverrideWinsTest::RunTest(const FString& Parameters)
{
    UMaterialThermalLibrary* Lib = NewObject<UMaterialThermalLibrary>(GetTransientPackage());
    FMaterialTypeEntry Glass; Glass.TypeName = FName("Glass"); Glass.Thermal.Emissivity = 0.92f;
    FMaterialTypeEntry Chrome; Chrome.TypeName = FName("Chrome"); Chrome.Thermal.Emissivity = 0.05f;
    Lib->Types = { Glass, Chrome };

    FMaterialThermal ActorDefault; ActorDefault.Emissivity = 0.95f;
    // Library would say Glass(0.92); explicit override says Chrome(0.05) → 0.05 wins.
    FMaterialThermal Out = Lib->ResolveSlotThermal(
        /*OverrideType*/ FName("Chrome"),
        /*LibraryType*/  FName("Glass"),
        /*ActorDefault*/ ActorDefault);
    TestEqual(TEXT("override type wins"), Out.Emissivity, 0.05f);
    return true;
}

// Precedence: with no override, the library match is used.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSMatLibPrecedenceLibraryTest,
    "RealisticSensors.MaterialLibrary.Precedence.Library",
    TestFlags)
bool FRSMatLibPrecedenceLibraryTest::RunTest(const FString& Parameters)
{
    UMaterialThermalLibrary* Lib = NewObject<UMaterialThermalLibrary>(GetTransientPackage());
    FMaterialTypeEntry Glass; Glass.TypeName = FName("Glass"); Glass.Thermal.Emissivity = 0.92f;
    Lib->Types = { Glass };
    FMaterialThermal ActorDefault; ActorDefault.Emissivity = 0.95f;

    FMaterialThermal Out = Lib->ResolveSlotThermal(NAME_None, FName("Glass"), ActorDefault);
    TestEqual(TEXT("library match used when no override"), Out.Emissivity, 0.92f);
    return true;
}

// Precedence: no override + no library match → actor default (no regression).
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSMatLibPrecedenceActorDefaultTest,
    "RealisticSensors.MaterialLibrary.Precedence.ActorDefault",
    TestFlags)
bool FRSMatLibPrecedenceActorDefaultTest::RunTest(const FString& Parameters)
{
    UMaterialThermalLibrary* Lib = NewObject<UMaterialThermalLibrary>(GetTransientPackage());
    FMaterialThermal ActorDefault; ActorDefault.Emissivity = 0.95f;
    FMaterialThermal Out = Lib->ResolveSlotThermal(NAME_None, NAME_None, ActorDefault);
    TestEqual(TEXT("actor default used on full miss"), Out.Emissivity, 0.95f);
    return true;
}

// Preset stamp: ApplyThermalPreset writes the handbook bundle into Thermal.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSMatLibPresetStampTest,
    "RealisticSensors.MaterialLibrary.Preset.Stamp",
    TestFlags)
bool FRSMatLibPresetStampTest::RunTest(const FString& Parameters)
{
    FMaterialTypeEntry Entry;
    Entry.ApplyThermalPreset(EThermalMaterialPreset::Glass);
    const FMaterialThermal Expected = GetThermalPresetProperties(EThermalMaterialPreset::Glass);
    TestEqual(TEXT("stamp copies preset emissivity"),
        Entry.Thermal.Emissivity, Expected.Emissivity);
    return true;
}

// Match rule (substring): case-insensitive contains.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSMatLibSubstringMatchTest,
    "RealisticSensors.MaterialLibrary.Match.Substring",
    TestFlags)
bool FRSMatLibSubstringMatchTest::RunTest(const FString& Parameters)
{
    FMaterialMatchRule R; R.Pattern = TEXT("glass"); R.Mode = EMaterialMatchMode::Substring;
    TestTrue (TEXT("substring hit (case-insensitive)"), MaterialNameMatchesRule(TEXT("M_CarGlass_01"), R));
    TestFalse(TEXT("substring miss"),                   MaterialNameMatchesRule(TEXT("M_Chrome"), R));
    return true;
}

// Match rule (wildcard): * and ? globbing, case-insensitive.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSMatLibWildcardMatchTest,
    "RealisticSensors.MaterialLibrary.Match.Wildcard",
    TestFlags)
bool FRSMatLibWildcardMatchTest::RunTest(const FString& Parameters)
{
    FMaterialMatchRule R; R.Pattern = TEXT("M_*_Tire*"); R.Mode = EMaterialMatchMode::Wildcard;
    TestTrue (TEXT("wildcard hit"),  MaterialNameMatchesRule(TEXT("M_Car_Tire_FL"), R));
    TestFalse(TEXT("wildcard miss"), MaterialNameMatchesRule(TEXT("M_Car_Body"), R));
    return true;
}

// Scan rule resolver: first matching rule wins, honouring the Field (ADR-0022).
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSScanRuleFirstWinsTest,
    "RealisticSensors.MaterialLibrary.Scan.RuleFirstWins",
    TestFlags)
bool FRSScanRuleFirstWinsTest::RunTest(const FString& Parameters)
{
    TArray<FScanRule> Rules = {
        { TEXT("glass"), EMaterialMatchMode::Substring, EMatchField::SlotName, FName("AutoGlass") },
        { TEXT("*"),     EMaterialMatchMode::Wildcard,  EMatchField::SlotName, FName("Fallback")  },
    };
    TestEqual(TEXT("slot 'glass' → first rule"),
        MatchScanRule(TEXT("glass"), EMatchField::SlotName, Rules), FName("AutoGlass"));
    TestEqual(TEXT("material-field rule ignored for slot query"),
        MatchScanRule(TEXT("M_Chrome"), EMatchField::MaterialName,
            { { TEXT("chrome"), EMaterialMatchMode::Substring, EMatchField::MaterialName, FName("Chrome") } }),
        FName("Chrome"));
    return true;
}

// Material binding reverse-map: a registered material resolves to its type (ADR-0022 rung 3).
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSMatBindReverseTest,
    "RealisticSensors.MaterialLibrary.Binding.MaterialReverse",
    TestFlags)
bool FRSMatBindReverseTest::RunTest(const FString& Parameters)
{
    UMaterial* Base = NewObject<UMaterial>(GetTransientPackage());
    UMaterialThermalLibrary* Lib = NewObject<UMaterialThermalLibrary>(GetTransientPackage());
    FMaterialBinding B; B.Material = Base; B.TypeName = FName("Chrome");
    Lib->MaterialBindings = { B };

    TMap<const UMaterialInterface*, FName> Map;
    Lib->BuildReverseMap(Map);
    TestEqual(TEXT("material binding → type"),
        ResolveTypeForMaterial(Base, Map), FName("Chrome"));
    return true;
}

// Mesh-slot binding: a slot name resolves to its type within a mesh (ADR-0022 rung 2).
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSMeshSlotBindTest,
    "RealisticSensors.MaterialLibrary.Binding.MeshSlot",
    TestFlags)
bool FRSMeshSlotBindTest::RunTest(const FString& Parameters)
{
    UObject* MeshAsset = NewObject<UStaticMesh>(GetTransientPackage());
    UMaterialThermalLibrary* Lib = NewObject<UMaterialThermalLibrary>(GetTransientPackage());
    FMeshThermalBinding MB; MB.Mesh = MeshAsset;
    MB.Slots = { { FName("glass"), 0, FName("AutoGlass") } };  // by name
    Lib->MeshBindings = { MB };

    const TArray<FName> SlotNames = { FName("body"), FName("glass") };
    TestEqual(TEXT("mesh slot 'glass' → AutoGlass"),
        Lib->ResolveMeshSlotType(MeshAsset, SlotNames, /*idx*/ 1), FName("AutoGlass"));
    TestEqual(TEXT("non-binding mesh → None"),
        Lib->ResolveMeshSlotType(NewObject<UStaticMesh>(GetTransientPackage()), SlotNames, 1), NAME_None);
    return true;
}

// Slot-key resolution: SlotName → group of matching indices; else single SlotIndex;
// name miss → empty (never silent index fallback). (ADR-0022.)
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSSlotKeyResolveTest,
    "RealisticSensors.MaterialLibrary.SlotKey.Resolve",
    TestFlags)
bool FRSSlotKeyResolveTest::RunTest(const FString& Parameters)
{
    const TArray<FName> SlotNames = { FName("glass"), FName("body"), FName("glass") };

    // Name = group: matches BOTH 'glass' slots (indices 0 and 2).
    const TArray<int32> ByName = ResolveOverrideSlotIndices(SlotNames, FName("glass"), 0);
    TestEqual(TEXT("name matches both glass slots"), ByName.Num(), 2);
    TestTrue (TEXT("includes 0"), ByName.Contains(0));
    TestTrue (TEXT("includes 2"), ByName.Contains(2));

    // No name → single index.
    const TArray<int32> ByIndex = ResolveOverrideSlotIndices(SlotNames, NAME_None, 1);
    TestEqual(TEXT("index single"), ByIndex.Num(), 1);
    TestEqual(TEXT("index is 1"),   ByIndex[0], 1);

    // Name miss → empty (do not silently fall back to index).
    const TArray<int32> Miss = ResolveOverrideSlotIndices(SlotNames, FName("chrome"), 1);
    TestEqual(TEXT("name miss → empty"), Miss.Num(), 0);
    return true;
}

// Per-rule mesh filter: empty → all; include → only listed; exclude → all but listed.
// Keyed by asset ref, not index (ADR-0022 mesh-scope, 2026-06-30).
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSScanMeshFilterTest,
    "RealisticSensors.MaterialLibrary.Scan.MeshFilter",
    TestFlags)
bool FRSScanMeshFilterTest::RunTest(const FString& Parameters)
{
    UObject* Car = NewObject<UStaticMesh>(GetTransientPackage());
    UObject* Bld = NewObject<UStaticMesh>(GetTransientPackage());
    FScanRule R; R.TypeName = FName("Glass");
    TestTrue (TEXT("empty filter → all"),           ScanRuleAppliesToMesh(R, Car));
    R.MeshFilter = { Car };
    // Default mode is Exclude: the listed mesh is removed, all others apply.
    TestFalse(TEXT("exclude: listed skipped"),      ScanRuleAppliesToMesh(R, Car));
    TestTrue (TEXT("exclude: unlisted applies"),    ScanRuleAppliesToMesh(R, Bld));
    R.MeshFilterMode = EMeshFilterMode::IncludeOnly;
    TestTrue (TEXT("includeonly: listed applies"),  ScanRuleAppliesToMesh(R, Car));
    TestFalse(TEXT("includeonly: unlisted skipped"),ScanRuleAppliesToMesh(R, Bld));
    return true;
}

// debug_material_type id codec (ADR-0023). Pins the exact scheme the earlier `1+typeIndex`
// note got wrong (ADR-0023 records it): library types start at 2, with 1 reserved for valid-but-untyped, so an
// untyped-valid pixel never aliases the first type. (Transport = the gated second
// pass's emissive R; the codec is channel-agnostic.)
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSMaterialTypeIdCodecTest,
    "RealisticSensors.MaterialLibrary.MaterialTypeId.Codec",
    TestFlags)
bool FRSMaterialTypeIdCodecTest::RunTest(const FString& Parameters)
{
    using namespace RS::MaterialTypeId;

    // Encoding: library index i -> id 2+i (untyped=1 reserved).
    TestEqual(TEXT("library index 0 -> id 2"), EncodeLibraryIndex(0), 2);
    TestEqual(TEXT("library index 3 -> id 5"), EncodeLibraryIndex(3), 5);

    // Decode: sample<0.5 is background; otherwise round to the nearest integer id.
    TestEqual(TEXT("R=0.0 -> background 0"),      DecodeIdSample(0.0f),  Background);
    TestEqual(TEXT("R=0.49 -> background 0"),     DecodeIdSample(0.49f), Background);
    TestEqual(TEXT("R=1.0 -> untyped 1"),         DecodeIdSample(1.0f),  Untyped);
    TestEqual(TEXT("R=1.4 -> untyped 1 (round)"), DecodeIdSample(1.4f),  Untyped);
    TestEqual(TEXT("R=2.0 -> first type 2"),      DecodeIdSample(2.0f),  FirstType);
    TestEqual(TEXT("R=5.6 -> id 6 (round)"),      DecodeIdSample(5.6f),  6);

    // Round-trip + untyped is not a library type.
    TestEqual(TEXT("roundtrip library index 4"),
        LibraryIndexForId(DecodeIdSample((float)EncodeLibraryIndex(4))), 4);
    TestEqual(TEXT("untyped -> no library index"),
        LibraryIndexForId(Untyped), (int32)INDEX_NONE);
    TestEqual(TEXT("background -> no library index"),
        LibraryIndexForId(Background), (int32)INDEX_NONE);
    return true;
}

// A non-finite id sample decodes as Background (testbed 2.1i, FIXME fix): NaN is not < 0.5 and
// +Inf is not either, so both used to reach RoundToInt, whose float-to-int conversion is
// undefined there. -Inf was already Background (it is < 0.5).
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSMaterialTypeIdNonFiniteTest,
    "RealisticSensors.MaterialLibrary.MaterialTypeId.NonFiniteIsBackground",
    TestFlags)
bool FRSMaterialTypeIdNonFiniteTest::RunTest(const FString& Parameters)
{
    using namespace RS::MaterialTypeId;
    const float NaN = std::numeric_limits<float>::quiet_NaN();
    const float Inf = std::numeric_limits<float>::infinity();
    TestEqual(TEXT("NaN -> background 0"),  DecodeIdSample(NaN),  Background);
    TestEqual(TEXT("-NaN -> background 0"), DecodeIdSample(-NaN), Background);
    TestEqual(TEXT("+Inf -> background 0"), DecodeIdSample(Inf),  Background);
    TestEqual(TEXT("-Inf -> background 0"), DecodeIdSample(-Inf), Background);
    // The 16-bit float id target can hold both: a half NaN and a half +Inf, widened as the sensor reads them.
    FFloat16 HalfNaN, HalfInf;
    HalfNaN.Encoded = 0x7E00;
    HalfInf.Encoded = 0x7C00;
    TestEqual(TEXT("half NaN -> background 0"),  DecodeIdSample(HalfNaN.GetFloat()), Background);
    TestEqual(TEXT("half +Inf -> background 0"), DecodeIdSample(HalfInf.GetFloat()), Background);
    return true;
}

// Bit-identical for every finite sample the old decode defined: against a COPY of the pre-fix
// function (RS 0ebf45bc). Every finite 16-bit float (the id target's whole domain), then a strided
// walk over the 32-bit float bit patterns, skipping the non-finite ones and those at or above 2^30
// (where the old RoundToInt was undefined too: on SSE it converts 2x + 0.5, UnrealPlatformMathSSE.h).
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSMaterialTypeIdFiniteUnchangedTest,
    "RealisticSensors.MaterialLibrary.MaterialTypeId.FiniteDecodeUnchanged",
    TestFlags)
bool FRSMaterialTypeIdFiniteUnchangedTest::RunTest(const FString& Parameters)
{
    using namespace RS::MaterialTypeId;
    auto OldDecode = [](float Sample) -> int32
    {
        return (Sample < 0.5f) ? Background : FMath::RoundToInt(Sample);
    };
    int32 Compared = 0, Mismatches = 0;
    auto Check = [&](float S)
    {
        if (!FMath::IsFinite(S) || S >= 1073741824.0f) { return; }
        ++Compared;
        const int32 New = DecodeIdSample(S), Old = OldDecode(S);
        if (New != Old && ++Mismatches <= 10)
        {
            uint32 SBits;
            FMemory::Memcpy(&SBits, &S, sizeof(SBits));
            AddError(FString::Printf(TEXT("sample %.9g (0x%08x): old %d new %d"), S, SBits, Old, New));
        }
    };
    for (uint32 Bits = 0; Bits <= 0xFFFF; ++Bits)
    {
        FFloat16 H;
        H.Encoded = (uint16)Bits;
        Check(H.GetFloat());
    }
    const int32 HalfCompared = Compared;
    for (uint64 Bits = 0; Bits <= 0xFFFFFFFFull; Bits += 4099)
    {
        const uint32 B32 = (uint32)Bits;
        float S;
        FMemory::Memcpy(&S, &B32, sizeof(S));
        Check(S);
    }
    AddInfo(FString::Printf(TEXT("%d finite samples compared (%d of them half floats), %d mismatches"),
                            Compared, HalfCompared, Mismatches));
    TestTrue(TEXT("every finite half float was compared"), HalfCompared == 63488);
    TestEqual(TEXT("no finite sample decodes differently"), Mismatches, 0);
    return true;
}

// Script authoring: the preset values must be reachable from editor Python (a library serialises its
// own values, so a script writes them), and must be the values the preset stamps.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSMatLibThermalForPresetTest,
    "RealisticSensors.MaterialLibrary.ThermalForPreset",
    TestFlags)
bool FRSMatLibThermalForPresetTest::RunTest(const FString& Parameters)
{
    const UFunction* Fn = UMaterialThermalLibrary::StaticClass()->FindFunctionByName(TEXT("ThermalForPreset"));
    if (!TestNotNull(TEXT("ThermalForPreset is a reflected function"), Fn)) { return false; }
    TestTrue(TEXT("callable from script without an instance"),
        Fn->HasAllFunctionFlags(FUNC_Static | FUNC_BlueprintCallable));

    FMaterialTypeEntry Stamped;
    Stamped.ApplyThermalPreset(EThermalMaterialPreset::AluminumPolished);
    const FMaterialThermal Got = UMaterialThermalLibrary::ThermalForPreset(EThermalMaterialPreset::AluminumPolished);
    TestEqual(TEXT("emissivity is the preset's"), Got.Emissivity, Stamped.Thermal.Emissivity);
    TestEqual(TEXT("solar absorptivity is the preset's"), Got.SolarAbsorptivity, Stamped.Thermal.SolarAbsorptivity);
    TestTrue(TEXT("a polished metal is not the struct default"), Got.Emissivity < 0.5f);
    return true;
}

namespace
{
    /** A soft path no object exists at yet, and the material created AT it later — what a bound
     *  material that loads after sensor init looks like to the library. */
    struct FLateMaterial
    {
        FString PackageName;
        FSoftObjectPath Path;

        explicit FLateMaterial(const TCHAR* Leaf)
            : PackageName(FString::Printf(TEXT("/Temp/RealisticSensorsTests/%s_%s"), Leaf,
                                          *FGuid::NewGuid().ToString(EGuidFormats::Digits)))
            , Path(FString::Printf(TEXT("%s.M_Late"), *PackageName))
        {
        }

        UPackage* Package() const
        {
            UPackage* Pkg = CreatePackage(*PackageName);
            Pkg->SetFlags(RF_Transient);
            return Pkg;
        }
        UMaterial* Create() const
        {
            return NewObject<UMaterial>(Package(), FName(TEXT("M_Late")), RF_Transient);
        }
        /** The late material as an INSTANCE of an already-loaded parent. */
        UMaterialInstanceDynamic* CreateInstanceOf(UMaterialInterface* Parent) const
        {
            return UMaterialInstanceDynamic::Create(Parent, Package(), FName(TEXT("M_Late")));
        }
    };

    FMaterialBinding Bind(const TSoftObjectPtr<UMaterialInterface>& Material, const TCHAR* Type)
    {
        FMaterialBinding B;
        B.Material = Material;
        B.TypeName = FName(Type);
        return B;
    }
}

// The reverse map is a statement about what is loaded WHEN it is built: a bound material that
// loads later is absent from a map built before it and present in one built after — and
// building loads nothing (ADR-0022 rung 3).
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSMatBindRebuildLateMaterialTest,
    "RealisticSensors.MaterialLibrary.Binding.RebuildPicksUpLateMaterial",
    TestFlags)
bool FRSMatBindRebuildLateMaterialTest::RunTest(const FString& Parameters)
{
    const FLateMaterial Late(TEXT("Rebuild"));
    UMaterial* Loaded = NewObject<UMaterial>(GetTransientPackage());
    UMaterialThermalLibrary* Lib = NewObject<UMaterialThermalLibrary>(GetTransientPackage());
    Lib->MaterialBindings = { Bind(Loaded, TEXT("Chrome")),
                              Bind(TSoftObjectPtr<UMaterialInterface>(Late.Path), TEXT("Steel")) };

    TMap<const UMaterialInterface*, FName> Map;
    Lib->BuildReverseMap(Map);
    TestEqual(TEXT("only the loaded binding enters the map"), Map.Num(), 1);
    TestNull(TEXT("...and building loaded nothing"), Late.Path.ResolveObject());

    UMaterial* LateMat = Late.Create();
    if (!TestTrue(TEXT("precondition: the late material is at the bound path"),
            FSoftObjectPath(LateMat) == Late.Path)) { return false; }

    Lib->BuildReverseMap(Map);
    TestEqual(TEXT("rebuilt after the bound material loaded: both bindings"), Map.Num(), 2);
    TestEqual(TEXT("the late material resolves to its bound type"),
        ResolveTypeForMaterial(LateMat, Map), FName("Steel"));
    UMaterialInstanceDynamic* Mid = UMaterialInstanceDynamic::Create(LateMat, GetTransientPackage());
    TestEqual(TEXT("an instance parented to it resolves via the parent chain"),
        ResolveTypeForMaterial(Mid, Map), FName("Steel"));
    TestEqual(TEXT("the binding loaded all along is unchanged"),
        ResolveTypeForMaterial(Loaded, Map), FName("Chrome"));
    return true;
}

// End to end: a thermal sensor whose library was read BEFORE a bound material existed resolves a
// mesh slot using that material to its bound type's MID at the next capture walk — including a
// late INSTANCE whose parent is bound to another type, which never misses (it reads the parent's).
//
// NOT covered: that the resolve walk (ResolveBranchRows) calls RefreshMaterialTypeReverseMap. The capture needs
// render targets the -nullrhi world has not got, so the test calls what the walk calls first.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSMatLibLateMaterialResolvesTest,
    "RealisticSensors.MaterialLibrary.Binding.LateMaterialResolvesPerSlot",
    TestFlags)
bool FRSMatLibLateMaterialResolvesTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UThermalSensor* Sensor = NewObject<UThermalSensor>(Fx.HostActor);
    Fx.HostActor->AddInstanceComponent(Sensor);
    Sensor->RegisterComponent();
    if (!Sensor->Config.ThermalPassMaterial)
    {
        AddError(TEXT("Sensor has no Config.ThermalPassMaterial (M_ThermalPass did not load) "
                      "-- no type MID can be built, so this test proves nothing."));
        return false;
    }

    const FLateMaterial Late(TEXT("PerSlot"));
    const FLateMaterial LateChild(TEXT("PerSlotChild"));
    UMaterial* Parent = NewObject<UMaterial>(GetTransientPackage());   // loaded at init
    UMaterialThermalLibrary* Lib = NewObject<UMaterialThermalLibrary>(GetTransientPackage());
    FMaterialTypeEntry Steel;  Steel.TypeName  = FName("Steel");
    FMaterialTypeEntry Chrome; Chrome.TypeName = FName("Chrome");
    FMaterialTypeEntry Glass;  Glass.TypeName  = FName("Glass");
    Lib->Types = { Steel, Chrome, Glass };
    Lib->MaterialBindings = { Bind(TSoftObjectPtr<UMaterialInterface>(Late.Path), TEXT("Steel")),
                              Bind(Parent, TEXT("Chrome")),
                              Bind(TSoftObjectPtr<UMaterialInterface>(LateChild.Path), TEXT("Glass")) };
    Sensor->Config.MaterialLibrary = Lib;

    // What InitializeSensor does with the library (the -nullrhi world has no render target to
    // initialize the whole sensor against).
    Sensor->BuildMaterialTypeMIDs();
    auto TypeMID = [Sensor](const TCHAR* Type) -> UMaterialInstanceDynamic*
    {
        const TObjectPtr<UMaterialInstanceDynamic>* M = Sensor->MaterialTypeMIDs.Find(FName(Type));
        return M ? M->Get() : nullptr;
    };
    if (!TypeMID(TEXT("Steel")) || !TypeMID(TEXT("Chrome")) || !TypeMID(TEXT("Glass")))
    {
        AddError(TEXT("a type MID was not built"));
        return false;
    }
    TestEqual(TEXT("precondition: only the parent was loaded at init"), Sensor->MaterialTypeReverseMap.Num(), 1);

    UStaticMeshComponent* Mesh = NewObject<UStaticMeshComponent>(Fx.HostActor);
    Fx.HostActor->AddInstanceComponent(Mesh);
    Mesh->RegisterComponent();

    // The bound materials arrive (an actor spawned mid-run brought them in).
    UMaterial* LateMat = Late.Create();
    UMaterialInstanceDynamic* ChildMat = LateChild.CreateInstanceOf(Parent);
    if (!TestTrue(TEXT("precondition: the late instance is at its bound path"),
            ChildMat && FSoftObjectPath(ChildMat) == LateChild.Path)) { return false; }

    Sensor->RefreshMaterialTypeReverseMap();   // the next capture walk begins

    // FIRST, before any slot has missed: a late instance whose PARENT is bound to another type.
    // The parent walk always hits, so nothing ever "misses" — only a rebuild puts the
    // instance's own binding in front of its parent's.
    Mesh->SetMaterial(0, ChildMat);
    if (!TestTrue(TEXT("precondition: the mesh slot carries the late instance"),
            Mesh->GetMaterial(0) == ChildMat)) { return false; }
    UMaterialInstanceDynamic* Got = Sensor->ResolvePerSlotMID(Mesh, 0, /*ActorMID*/ nullptr);
    TestFalse(TEXT("next walk: a late instance does not read its bound PARENT's type"), Got == TypeMID(TEXT("Chrome")));
    TestTrue(TEXT("next walk: a late instance resolves to its OWN bound type's MID"), Got == TypeMID(TEXT("Glass")));

    Mesh->SetMaterial(0, LateMat);
    TestTrue(TEXT("next walk: a late material resolves to its bound type's MID"),
        Sensor->ResolvePerSlotMID(Mesh, 0, nullptr) == TypeMID(TEXT("Steel")));
    TestEqual(TEXT("the map holds all three bindings"), Sensor->MaterialTypeReverseMap.Num(), 3);
    return true;
}

#endif
