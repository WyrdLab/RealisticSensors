// Tests for semantic palette colour distribution.
//
// PURPOSE
// Palette colour is cosmetic — it reaches the colorized output, the visualization RT
// and sensor_config.json, and nothing else. But "cosmetic" is not "worthless": the
// shipped 19-class palette put Block_Wood, Fence and Pallet within dE 11 of each other,
// three greens that defeated visual inspection of the sensor's own output. Confirming
// a segmentation fix on 2026-08-05 required re-rendering with substitute colours
// because the real palette could not show whether two classes had separated.
//
// So the property under test is measurable, not aesthetic: after redistribution, the
// minimum perceptual distance between any two class colours must be large enough for
// an eye to separate them.
//
// HOW TO RUN
//   See the header of WorldLabelTablesTests.cpp for the full command line and the two
//   traps in it (`-run=Automation` does not work on this install; the report is UTF-8 with
//   BOM). Substitute the filter RealisticSensors.Palette.
//   A convenience wrapper may exist at Saved/rs_verify/run_automation.bat — that path is
//   gitignored, so do not rely on it from a fresh checkout.

#include "Misc/AutomationTest.h"
#include "CameraSensors/Segmentation/SemanticPaletteAsset.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    // dE ~10 is the point below which two colours read as the same to most viewers.
    // The pre-fix palette's worst pair sat at 9.0, which is why this floor exists.
    constexpr float MinAcceptableDeltaE = 12.0f;

    USemanticPaletteAsset* MakePalette(int32 NumClasses, bool bUnlocked = true)
    {
        USemanticPaletteAsset* Palette = NewObject<USemanticPaletteAsset>();
        Palette->bLockColors = !bUnlocked;
        Palette->Classes.Reset();

        // Class 0 is "unlabeled" and must stay black.
        FSemanticClassEntry Background;
        Background.ClassID = 0;
        Background.ClassName = TEXT("None");
        Background.Color = FColor::Black;
        Palette->Classes.Add(Background);

        for (int32 i = 1; i <= NumClasses; ++i)
        {
            FSemanticClassEntry Entry;
            Entry.ClassID = static_cast<uint8>(i);
            Entry.ClassName = FString::Printf(TEXT("Class%d"), i);
            Entry.Color = FColor::Black;   // deliberately unset
            Palette->Classes.Add(Entry);
        }
        return Palette;
    }
}

// ----------------------------------------------------------------------------
// Redistribution produces separable colours at realistic class counts
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSPaletteRedistributeSeparatesClassesTest,
    "RealisticSensors.Palette.Redistribute.SeparatesClasses",
    TestFlags)

bool FRSPaletteRedistributeSeparatesClassesTest::RunTest(const FString& Parameters)
{
    // 19 is a consumer project's real palette size; 32 is well past where the previous
    // hue-only scheme collapsed (measured min dE 3.8 there).
    for (const int32 NumClasses : { 8, 16, 19, 20, 24, 32 })
    {
        USemanticPaletteAsset* Palette = MakePalette(NumClasses);
        Palette->RedistributeClassColors();

        const float MinDeltaE = Palette->GetMinColorDeltaE();
        TestTrue(*FString::Printf(
                     TEXT("%d classes separate by at least dE %.0f (got %.1f)"),
                     NumClasses, MinAcceptableDeltaE, MinDeltaE),
                 MinDeltaE >= MinAcceptableDeltaE);
    }
    return true;
}

// ----------------------------------------------------------------------------
// Class 0 stays black; every other class gets a colour
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSPaletteRedistributeKeepsBackgroundBlackTest,
    "RealisticSensors.Palette.Redistribute.KeepsBackgroundBlack",
    TestFlags)

bool FRSPaletteRedistributeKeepsBackgroundBlackTest::RunTest(const FString& Parameters)
{
    USemanticPaletteAsset* Palette = MakePalette(19);
    Palette->RedistributeClassColors();

    for (const FSemanticClassEntry& Entry : Palette->Classes)
    {
        if (Entry.ClassID == 0)
        {
            TestEqual(TEXT("class 0 stays black"), Entry.Color, FColor::Black);
        }
        else
        {
            // A class left black would be invisible against the background and would
            // read as unlabeled in every downstream overlay.
            TestNotEqual(*FString::Printf(TEXT("class %d got a colour"), Entry.ClassID),
                         Entry.Color, FColor::Black);
        }
    }
    return true;
}

// ----------------------------------------------------------------------------
// Ordering is by ClassID, not by row order
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSPaletteRedistributeIsRowOrderIndependentTest,
    "RealisticSensors.Palette.Redistribute.IsRowOrderIndependent",
    TestFlags)

bool FRSPaletteRedistributeIsRowOrderIndependentTest::RunTest(const FString& Parameters)
{
    // The real palette stores ForkLiftForks (18) between 7 and 8 in row order, so this
    // is not hypothetical. Dragging rows in the editor must not repaint the palette.
    USemanticPaletteAsset* InOrder = MakePalette(19);
    InOrder->RedistributeClassColors();

    USemanticPaletteAsset* Shuffled = MakePalette(19);
    FSemanticClassEntry Moved = Shuffled->Classes[18];
    Shuffled->Classes.RemoveAt(18);
    Shuffled->Classes.Insert(Moved, 8);
    Shuffled->RedistributeClassColors();

    for (const FSemanticClassEntry& Entry : InOrder->Classes)
    {
        TestEqual(*FString::Printf(TEXT("class %d has the same colour in both row orders"),
                                   Entry.ClassID),
                  Shuffled->GetColorForClassID(Entry.ClassID), Entry.Color);
    }
    return true;
}

// ----------------------------------------------------------------------------
// The lock actually blocks redistribution
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSPaletteLockBlocksRedistributeTest,
    "RealisticSensors.Palette.Lock.BlocksRedistribute",
    TestFlags)

bool FRSPaletteLockBlocksRedistributeTest::RunTest(const FString& Parameters)
{
    // This is the guard standing between a misclick and silently reassigning the
    // CARLA / Cityscapes colours, which are published external conventions rather
    // than our choice. Output claiming to follow a standard it no longer follows is
    // worse than output that admits it is bespoke.
    USemanticPaletteAsset* Palette = MakePalette(19, /*bUnlocked=*/false);

    // Give class 3 a distinctive colour so a redistribute would obviously overwrite it.
    const FColor Sentinel(1, 2, 3, 255);
    for (FSemanticClassEntry& Entry : Palette->Classes)
    {
        if (Entry.ClassID == 3) { Entry.Color = Sentinel; }
    }

    AddExpectedError(TEXT("is locked"), EAutomationExpectedErrorFlags::Contains, 0);
    Palette->RedistributeClassColors();

    TestEqual(TEXT("locked palette keeps its colour"),
              Palette->GetColorForClassID(3), Sentinel);

    // And the lock is not permanent — clearing it lets the redistribute through.
    Palette->bLockColors = false;
    Palette->RedistributeClassColors();
    TestNotEqual(TEXT("unlocked palette redistributes"),
                 Palette->GetColorForClassID(3), Sentinel);
    return true;
}

// ----------------------------------------------------------------------------
// Redistribution is idempotent
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSPaletteRedistributeIsIdempotentTest,
    "RealisticSensors.Palette.Redistribute.IsIdempotent",
    TestFlags)

bool FRSPaletteRedistributeIsIdempotentTest::RunTest(const FString& Parameters)
{
    USemanticPaletteAsset* Palette = MakePalette(19);
    Palette->RedistributeClassColors();

    TArray<FColor> First;
    for (const FSemanticClassEntry& Entry : Palette->Classes) { First.Add(Entry.Color); }

    Palette->RedistributeClassColors();

    for (int32 i = 0; i < Palette->Classes.Num(); ++i)
    {
        TestEqual(TEXT("pressing the button twice changes nothing"),
                  Palette->Classes[i].Color, First[i]);
    }
    return true;
}

// ----------------------------------------------------------------------------
// Renumbering follows row order, preserves the unlabeled sentinel
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSPaletteRenumberFollowsRowOrderTest,
    "RealisticSensors.Palette.Renumber.FollowsRowOrder",
    TestFlags)

bool FRSPaletteRenumberFollowsRowOrderTest::RunTest(const FString& Parameters)
{
    USemanticPaletteAsset* Palette = MakePalette(6);
    Palette->bLockClassIDs = false;

    // Author-style edit: drag the last row up to position 2, and leave a gap by
    // hand-numbering one entry far away — both things a real palette accumulates.
    FSemanticClassEntry Moved = Palette->Classes.Last();
    Palette->Classes.RemoveAt(Palette->Classes.Num() - 1);
    Palette->Classes.Insert(Moved, 2);
    Palette->Classes[4].ClassID = 200;

    // Renumbering deliberately warns that colors now follow the OLD numbering. Declare it,
    // or it lands in the report as an unexplained Warning and erodes the only signal that
    // distinguishes a real pass from a fixture that silently skipped.
    AddExpectedError(TEXT("colors still follow the OLD numbering"),
                     EAutomationExpectedErrorFlags::Contains, 0);
    Palette->RenumberClassIDsInListOrder();

    // Row 0 is the ID-0 sentinel and keeps its number; the rest run 1..N in row order.
    TestEqual(TEXT("unlabeled sentinel keeps ID 0"), (int32)Palette->Classes[0].ClassID, 0);
    for (int32 i = 1; i < Palette->Classes.Num(); ++i)
    {
        TestEqual(*FString::Printf(TEXT("row %d gets ID %d"), i, i),
                  (int32)Palette->Classes[i].ClassID, i);
    }
    return true;
}

// ----------------------------------------------------------------------------
// The ID lock is separate from the colour lock
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSPaletteRenumberLockIsIndependentTest,
    "RealisticSensors.Palette.Renumber.LockIsIndependent",
    TestFlags)

bool FRSPaletteRenumberLockIsIndependentTest::RunTest(const FString& Parameters)
{
    // The whole reason the two locks are separate: unlocking a palette to recolour it
    // (cosmetic) must not also arm a renumber (which changes exported data).
    USemanticPaletteAsset* Palette = MakePalette(6, /*bUnlocked=*/true);  // colours unlocked
    TestTrue(TEXT("IDs stay locked when colours are unlocked"), Palette->bLockClassIDs);

    Palette->Classes[3].ClassID = 200;

    AddExpectedError(TEXT("is locked"), EAutomationExpectedErrorFlags::Contains, 0);
    Palette->RenumberClassIDsInListOrder();
    TestEqual(TEXT("locked palette keeps its IDs"), (int32)Palette->Classes[3].ClassID, 200);

    // Redistributing colours works regardless — it is gated by the other lock.
    Palette->RedistributeClassColors();
    TestNotEqual(TEXT("colours still redistribute while IDs are locked"),
                 Palette->Classes[3].Color, FColor::Black);
    return true;
}

// ----------------------------------------------------------------------------
// Renumber then redistribute is the authoring flow
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSPaletteRenumberThenRedistributeTest,
    "RealisticSensors.Palette.Renumber.ThenRedistribute",
    TestFlags)

bool FRSPaletteRenumberThenRedistributeTest::RunTest(const FString& Parameters)
{
    USemanticPaletteAsset* Palette = MakePalette(19);
    Palette->bLockClassIDs = false;

    // Sparse, out-of-order IDs — what a palette looks like after real editing.
    Palette->Classes[5].ClassID = 90;
    Palette->Classes[9].ClassID = 91;
    FSemanticClassEntry Moved = Palette->Classes[17];
    Palette->Classes.RemoveAt(17);
    Palette->Classes.Insert(Moved, 3);

    AddExpectedError(TEXT("colors still follow the OLD numbering"),
                     EAutomationExpectedErrorFlags::Contains, 0);
    Palette->RenumberClassIDsInListOrder();
    Palette->RedistributeClassColors();

    TSet<uint8> SeenIDs;
    for (const FSemanticClassEntry& Entry : Palette->Classes)
    {
        TestFalse(*FString::Printf(TEXT("ID %d is unique after renumber"), Entry.ClassID),
                  SeenIDs.Contains(Entry.ClassID));
        SeenIDs.Add(Entry.ClassID);
        TestTrue(TEXT("no ID exceeds the class count (no gaps left)"),
                 Entry.ClassID < Palette->Classes.Num());
    }

    TestTrue(TEXT("colours are separable after the full authoring flow"),
             Palette->GetMinColorDeltaE() >= MinAcceptableDeltaE);
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
