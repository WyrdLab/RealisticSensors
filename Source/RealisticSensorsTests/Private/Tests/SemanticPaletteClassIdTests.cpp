// SemanticPaletteClassIdTests.cpp — a palette's ClassIDs are unique (testbed 2.1i).
//
//   Palette.ClassIds.DuplicatesAreInvalid   IsDataValid (the editor's asset validation) is Invalid
//                                           for a palette where two entries share a ClassID, with
//                                           one error per duplicated ID naming the ID and its
//                                           entries; a palette of unique IDs is Valid.
//   Palette.ClassIds.EditorAddNeverWraps    the editor's add (an ArrayAdd on Classes) gives the new
//                                           entry one above the highest ID, else (255 is taken)
//                                           the lowest ID no entry has — never 255 + 1 wrapped to 0,
//                                           which duplicated class 0. With all 256 IDs taken the
//                                           add is refused: the entry is removed, with an Error.
//   Palette.ClassIds.SensorInitNamesDuplicates
//                                           a segmentation or thermal sensor initialized with a
//                                           palette that still has duplicates logs one Error naming
//                                           them (its LUTs take the last entry of an ID, the
//                                           instance records' names the first); it still initializes.
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi -NoTextureStreaming \
//     -ExecCmds="Automation RunTests RealisticSensors.Palette.ClassIds;Quit"

#include "Misc/AutomationTest.h"
#include "Control/SensorWorldSubsystem.h"
#include "../TestWorldHelpers.h"
#include "CameraSensors/Segmentation/SemanticPaletteAsset.h"
#include "CameraSensors/Segmentation/SemanticSegmentationSensor.h"
#include "CameraSensors/Segmentation/ThermalSensor.h"
#include "Misc/DataValidation.h"
#include "UObject/UnrealType.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    USemanticPaletteAsset* MakePalette(std::initializer_list<TPair<int32, const TCHAR*>> Entries)
    {
        USemanticPaletteAsset* Palette = NewObject<USemanticPaletteAsset>();
        Palette->PaletteName = TEXT("DupTest");
        Palette->Classes.Reset();
        for (const TPair<int32, const TCHAR*>& E : Entries)
        {
            Palette->Classes.Add(FSemanticClassEntry(static_cast<uint8>(E.Key), E.Value, FColor::Red));
        }
        return Palette;
    }

#if WITH_EDITOR
    /** What the Details panel's "+" does: append an entry, then PostEditChangeChainProperty(ArrayAdd). */
    void EditorAdd(USemanticPaletteAsset* Palette)
    {
        FProperty* ClassesProp = FindFProperty<FProperty>(USemanticPaletteAsset::StaticClass(),
            GET_MEMBER_NAME_CHECKED(USemanticPaletteAsset, Classes));
        Palette->Classes.AddDefaulted();
        FEditPropertyChain Chain;
        Chain.AddHead(ClassesProp);
        FPropertyChangedEvent Event(ClassesProp, EPropertyChangeType::ArrayAdd);
        FPropertyChangedChainEvent ChainEvent(Chain, Event);
        Palette->PostEditChangeChainProperty(ChainEvent);
    }
#endif
}

#if WITH_EDITOR
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSPaletteDuplicatesInvalidTest,
    "RealisticSensors.Palette.ClassIds.DuplicatesAreInvalid", TestFlags)

bool FRSPaletteDuplicatesInvalidTest::RunTest(const FString& Parameters)
{
    {
        const USemanticPaletteAsset* Unique = MakePalette({ {0, TEXT("None")}, {1, TEXT("Car")}, {2, TEXT("Tree")} });
        FDataValidationContext Context;
        TestEqual(TEXT("unique IDs: Valid"), static_cast<int32>(Unique->IsDataValid(Context)), static_cast<int32>(EDataValidationResult::Valid));
        TestEqual(TEXT("...with no error"), Context.GetNumErrors(), 0u);
    }
    {
        const USemanticPaletteAsset* Dups = MakePalette({ {0, TEXT("None")}, {3, TEXT("Car")}, {3, TEXT("Truck")}, {7, TEXT("A")}, {7, TEXT("B")}, {7, TEXT("C")} });
        FDataValidationContext Context;
        TestEqual(TEXT("two duplicated IDs: Invalid"), static_cast<int32>(Dups->IsDataValid(Context)), static_cast<int32>(EDataValidationResult::Invalid));
        TestEqual(TEXT("...one error per duplicated ID"), Context.GetNumErrors(), 2u);
        TArray<FText> Warnings, Errors;
        Context.SplitIssues(Warnings, Errors);
        const FString All = FString::JoinBy(Errors, TEXT(" | "), [](const FText& T) { return T.ToString(); });
        TestTrue(FString::Printf(TEXT("...naming ID 3 and its entries (got: %s)"), *All), All.Contains(TEXT("ClassID 3 is used by 2 entries: 'Car', 'Truck'")));
        TestTrue(FString::Printf(TEXT("...naming ID 7 and its entries (got: %s)"), *All), All.Contains(TEXT("ClassID 7 is used by 3 entries: 'A', 'B', 'C'")));
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSPaletteEditorAddNeverWrapsTest,
    "RealisticSensors.Palette.ClassIds.EditorAddNeverWraps", TestFlags)

bool FRSPaletteEditorAddNeverWrapsTest::RunTest(const FString& Parameters)
{
    AddExpectedErrorPlain(TEXT("every ClassID 0..255 is taken"), EAutomationExpectedErrorFlags::Contains, 1);

    USemanticPaletteAsset* Palette = MakePalette({ {0, TEXT("None")}, {4, TEXT("Car")} });
    EditorAdd(Palette);
    TestEqual(TEXT("below 255: one above the highest ID"), static_cast<int32>(Palette->Classes.Last().ClassID), 5);

    Palette = MakePalette({ {0, TEXT("None")}, {1, TEXT("Car")}, {255, TEXT("Top")} });
    EditorAdd(Palette);
    TestEqual(TEXT("255 taken: the lowest free ID, not 255 + 1 wrapped to 0"), static_cast<int32>(Palette->Classes.Last().ClassID), 2);

    Palette = NewObject<USemanticPaletteAsset>();
    Palette->Classes.Reset();
    for (int32 Id = 0; Id < 256; ++Id)
    {
        Palette->Classes.Add(FSemanticClassEntry(static_cast<uint8>(Id), FString::Printf(TEXT("C%d"), Id), FColor::Red));
    }
    EditorAdd(Palette);
    TestEqual(TEXT("all 256 taken: the add is refused (the entry removed)"), Palette->Classes.Num(), 256);
    FDataValidationContext Context;
    TestEqual(TEXT("...and the palette has no duplicate"), static_cast<int32>(Palette->IsDataValid(Context)), static_cast<int32>(EDataValidationResult::Valid));
    return true;
}
#endif // WITH_EDITOR

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSPaletteSensorInitNamesDuplicatesTest,
    "RealisticSensors.Palette.ClassIds.SensorInitNamesDuplicates", TestFlags)

bool FRSPaletteSensorInitNamesDuplicatesTest::RunTest(const FString& Parameters)
{
    AddExpectedErrorPlain(TEXT("ClassID 3 is used by 2 entries: 'Car', 'Truck'"), EAutomationExpectedErrorFlags::Contains, 2);

    RealisticSensorsTests::FControllerFixture Fx;
    USemanticPaletteAsset* Palette = MakePalette({ {0, TEXT("None")}, {3, TEXT("Car")}, {3, TEXT("Truck")} });

    auto Prepare = [&Fx](UCameraSensorBase* S)
    {
        S->GetCommonSettings().ControlMode = ESensorControlMode::Manual;
        S->GetCommonSettings().OutputPath = TEXT("RealisticSensorsTests/PaletteClassIds");
        S->GetCommonSettings().bExportConfigMetadata = false;
        S->GetCommonSettings().bExportFrameMetadata = false;
        S->ImageWidth = 16;
        S->ImageHeight = 16;
        Fx.HostActor->AddInstanceComponent(S);
        S->RegisterComponent();
    };

    // The world's data asset (RS ADR-0051): every sensor that reads labels uses it.
    FString Why;
    TestTrue(TEXT("precondition: the world takes the palette"),
        Fx.World->GetSubsystem<USensorWorldSubsystem>()->SetLabelDefinition(Palette, TEXT("RS_Seg="), Why));
    USemanticSegmentationSensor* Seg = NewObject<USemanticSegmentationSensor>(Fx.HostActor, FName(TEXT("SegDupPalette")));
    Seg->Config.bEnableInstanceOutput = false;
    Seg->Outputs.RemoveAll([](const FSemanticOutputConfig& O) { return O.OutputType == ESemanticOutputType::InstanceID; });
    Prepare(Seg);
    static_cast<ISensorInterface*>(Seg)->InitializeSensor();
    TestTrue(TEXT("the segmentation sensor still initializes"), Seg->IsInitialized());

    UThermalSensor* Thermal = NewObject<UThermalSensor>(Fx.HostActor, FName(TEXT("ThermalDupPalette")));
    Thermal->Config.SourceMode = EThermalSourceMode::Stencil;
    Prepare(Thermal);
    static_cast<ISensorInterface*>(Thermal)->InitializeSensor();
    TestTrue(TEXT("the thermal sensor still initializes"), Thermal->IsInitialized());

    static_cast<ISensorInterface*>(Seg)->ShutdownSensor();
    static_cast<ISensorInterface*>(Thermal)->ShutdownSensor();
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
