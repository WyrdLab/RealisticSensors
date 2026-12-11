// ThermalClimateBandTests.cpp — a banded climate profile's degenerate-band Warning (testbed 2.1i).
//
//   Thermal.ClimateBand.DegenerateWarnsOnce   UBandedClimateProfile::SelectProfileAt warns about a
//                                             degenerate band (Min > Max on an axis) once per band
//                                             region of each profile object, not on every call: it
//                                             runs per GetEnvironmentAt, so an env-field bake logged
//                                             up to W·H Warnings. A second degenerate region, or a
//                                             second profile, is its own Warning; the band still
//                                             matches nothing, and a valid band after it still wins.
//   Thermal.ClimateBand.InvalidBoxesWarnApart  two degenerate regions whose FBox::IsValid is 0 are told
//                                             apart by their Min and Max: TBox::operator== calls any two
//                                             boxes with IsValid 0 equal (UE 5.8 Box.h), so the second
//                                             was never said.
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi -NoTextureStreaming \
//     -ExecCmds="Automation RunTests RealisticSensors.Thermal.ClimateBand;Quit"

#include "Misc/AutomationTest.h"
#include "../TestWorldHelpers.h"
#include "Control/ThermalEnvironment.h"
#include "UObject/Package.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    const TCHAR* const DegenerateText = TEXT("band region is degenerate");

    FClimateBand Band(const FVector& Min, const FVector& Max, UThermalClimateProfile* Profile)
    {
        FClimateBand B;
        B.Region = FBox(Min, Max);
        B.Profile = Profile;
        return B;
    }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalClimateBandDegenerateWarnsOnceTest,
    "RealisticSensors.Thermal.ClimateBand.DegenerateWarnsOnce", TestFlags)

bool FRSThermalClimateBandDegenerateWarnsOnceTest::RunTest(const FString& Parameters)
{
    UThermalClimateProfile* Inner = NewObject<UThermalClimateProfile>(GetTransientPackage());
    UThermalClimateProfile* Valid = NewObject<UThermalClimateProfile>(GetTransientPackage());
    UBandedClimateProfile* Banded = NewObject<UBandedClimateProfile>(GetTransientPackage());
    // Min.X > Max.X: degenerate. Then a valid band that holds the query point.
    Banded->Bands.Add(Band(FVector(100, 0, 0), FVector(0, 100, 100), Inner));
    Banded->Bands.Add(Band(FVector(-1000), FVector(1000), Valid));

    // Three Warnings in all: this profile's region (once over many calls), the same profile's region
    // re-authored to another degenerate box, and a second profile carrying the first region.
    AddExpectedMessagePlain(DegenerateText, ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 3);
    RealisticSensorsTests::FTextCapture Said(DegenerateText);

    const FVector P(50, 50, 50);
    for (int32 i = 0; i < 5; ++i)
    {
        TestTrue(TEXT("the valid band after the degenerate one wins"), Banded->SelectProfileAt(P) == Valid);
    }
    TestEqual(TEXT("five selects over one degenerate band say it once"), Said.Num(), 1);

    // A different degenerate region is a different authoring mistake: said again, once.
    Banded->Bands[0].Region = FBox(FVector(0, 0, 100), FVector(100, 100, 0));
    for (int32 i = 0; i < 3; ++i) { Banded->SelectProfileAt(P); }
    TestEqual(TEXT("a re-authored degenerate region is said once more"), Said.Num(), 2);

    // Another profile object carrying the first region says it for itself.
    UBandedClimateProfile* Other = NewObject<UBandedClimateProfile>(GetTransientPackage());
    Other->Bands.Add(Band(FVector(100, 0, 0), FVector(0, 100, 100), Inner));
    for (int32 i = 0; i < 3; ++i)
    {
        TestTrue(TEXT("a profile whose only band is degenerate matches nothing"), Other->SelectProfileAt(P) == nullptr);
    }
    TestEqual(TEXT("a second profile says its own band once"), Said.Num(), 3);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalClimateBandInvalidBoxesWarnApartTest,
    "RealisticSensors.Thermal.ClimateBand.InvalidBoxesWarnApart", TestFlags)

bool FRSThermalClimateBandInvalidBoxesWarnApartTest::RunTest(const FString& Parameters)
{
    UThermalClimateProfile* Inner = NewObject<UThermalClimateProfile>(GetTransientPackage());
    UBandedClimateProfile* Banded = NewObject<UBandedClimateProfile>(GetTransientPackage());
    // Two different degenerate regions, each with IsValid 0 (an FBox set field by field, as a
    // Blueprint or a details panel can leave it).
    FClimateBand First = Band(FVector(100, 0, 0), FVector(0, 100, 100), Inner);
    FClimateBand Second = Band(FVector(0, 300, 0), FVector(100, 200, 100), Inner);
    First.Region.IsValid = 0;
    Second.Region.IsValid = 0;
    Banded->Bands.Add(First);
    Banded->Bands.Add(Second);

    AddExpectedMessagePlain(DegenerateText, ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 2);
    RealisticSensorsTests::FTextCapture Said(DegenerateText);
    for (int32 i = 0; i < 3; ++i)
    {
        TestTrue(TEXT("two degenerate bands match nothing"), Banded->SelectProfileAt(FVector(50, 50, 50)) == nullptr);
    }
    TestEqual(TEXT("each of the two regions is said once"), Said.Num(), 2);
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
