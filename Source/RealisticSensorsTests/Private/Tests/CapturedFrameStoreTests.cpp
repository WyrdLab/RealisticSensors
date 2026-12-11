// TCapturedFrameStore (Core/CapturedFrameStore.h): the per-frame copies a sensor keeps from a frame's capture
// to its export.
//
// PURPOSE
// A camera frame is exported ticks after it is captured, and an export must use what was true at the capture
// (segmentation's decode tables, a camera's output settings). The store holds one entry per captured frame, in
// capture order, keyed by frame number. These tests pin its rules, without a sensor:
//
//   Core.CapturedFrameStore.ReplacesSameFrame        a capture of a frame number already held replaces that
//                                                    entry (one entry, the new value, moved to the newest end)
//   Core.CapturedFrameStore.DropsOldestPastCapacity  past the capacity the OLDEST capture is dropped, the
//                                                    newest ones kept
//   Core.CapturedFrameStore.TakeMovesOut             a take hands back the frame's value and removes it; the
//                                                    other entries stay
//   Core.CapturedFrameStore.TakeOfMissingFrame       a take of a frame never captured, or taken already, is
//                                                    false and leaves its output alone
//   Core.CapturedFrameStore.EmptyDropsAll            Empty leaves nothing to take
//   Core.CapturedFrameStore.FindLeavesTheEntry       a find reads the frame's value and leaves it to be found
//                                                    again and taken; a frame never captured, or taken, finds
//                                                    nothing
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi \
//     -ExecCmds="Automation RunTests RealisticSensors.Core.CapturedFrameStore;Quit" -ReportExportPath=<dir>

#include "Misc/AutomationTest.h"
#include "Core/CapturedFrameStore.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    /** A value that is not trivially copied, as the stores' real ones (strings) are not. */
    using FValue = FString;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSCapturedFrameStoreReplacesTest,
    "RealisticSensors.Core.CapturedFrameStore.ReplacesSameFrame", TestFlags)

bool FRSCapturedFrameStoreReplacesTest::RunTest(const FString& Parameters)
{
    TCapturedFrameStore<FValue> Store(4);
    Store.Capture(5) = TEXT("first capture of 5");
    Store.Capture(6) = TEXT("6");
    Store.Capture(5) = TEXT("second capture of 5");

    TestEqual(TEXT("one entry per frame number"), Store.Num(), 2);

    // The replaced entry moved to the newest end: a capacity of 2 reached by one more capture drops 6, not 5.
    TCapturedFrameStore<FValue> Two(2);
    Two.Capture(5) = TEXT("a");
    Two.Capture(6) = TEXT("b");
    Two.Capture(5) = TEXT("c");
    Two.Capture(7) = TEXT("d");
    TestFalse(TEXT("the older capture (6) was dropped"), Two.Contains(6));
    TestTrue(TEXT("the re-captured frame (5) is newer than 6 and was kept"), Two.Contains(5));

    FValue Out;
    TestTrue(TEXT("frame 5 can be taken"), Store.Take(5, Out));
    TestEqual(TEXT("frame 5's value is its LATEST capture's"), Out, FValue(TEXT("second capture of 5")));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSCapturedFrameStoreCapacityTest,
    "RealisticSensors.Core.CapturedFrameStore.DropsOldestPastCapacity", TestFlags)

bool FRSCapturedFrameStoreCapacityTest::RunTest(const FString& Parameters)
{
    TCapturedFrameStore<FValue> Store(3);
    TestEqual(TEXT("the capacity is the one given"), Store.GetCapacity(), 3);
    for (int64 Frame = 0; Frame < 5; ++Frame)
    {
        Store.Capture(Frame) = FString::Printf(TEXT("%lld"), Frame);
    }
    TestEqual(TEXT("never more than the capacity"), Store.Num(), 3);
    TestFalse(TEXT("frame 0 (oldest) was dropped"), Store.Contains(0));
    TestFalse(TEXT("frame 1 was dropped"), Store.Contains(1));
    for (int64 Frame = 2; Frame < 5; ++Frame)
    {
        FValue Out;
        TestTrue(FString::Printf(TEXT("frame %lld (one of the newest 3) is kept"), Frame), Store.Take(Frame, Out));
        TestEqual(FString::Printf(TEXT("frame %lld's own value"), Frame), Out, FString::Printf(TEXT("%lld"), Frame));
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSCapturedFrameStoreTakeTest,
    "RealisticSensors.Core.CapturedFrameStore.TakeMovesOut", TestFlags)

bool FRSCapturedFrameStoreTakeTest::RunTest(const FString& Parameters)
{
    TCapturedFrameStore<FValue> Store(8);
    Store.Capture(10) = TEXT("ten");
    Store.Capture(11) = TEXT("eleven");
    Store.Capture(12) = TEXT("twelve");

    // Taken out of order: a frame is exported when its readback lands, not when it is the oldest held.
    FValue Out;
    TestTrue(TEXT("frame 11 is taken"), Store.Take(11, Out));
    TestEqual(TEXT("its value"), Out, FValue(TEXT("eleven")));
    TestFalse(TEXT("frame 11 is no longer held"), Store.Contains(11));
    TestEqual(TEXT("the others stay"), Store.Num(), 2);
    TestTrue(TEXT("frame 10 stays"), Store.Contains(10));
    TestTrue(TEXT("frame 12 stays"), Store.Contains(12));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSCapturedFrameStoreTakeMissingTest,
    "RealisticSensors.Core.CapturedFrameStore.TakeOfMissingFrame", TestFlags)

bool FRSCapturedFrameStoreTakeMissingTest::RunTest(const FString& Parameters)
{
    TCapturedFrameStore<FValue> Store(8);
    Store.Capture(1) = TEXT("one");

    FValue Out = TEXT("untouched");
    TestFalse(TEXT("a frame never captured cannot be taken"), Store.Take(2, Out));
    TestEqual(TEXT("...and the output is left alone"), Out, FValue(TEXT("untouched")));

    TestTrue(TEXT("frame 1 is taken once"), Store.Take(1, Out));
    Out = TEXT("untouched");
    TestFalse(TEXT("...and not twice"), Store.Take(1, Out));
    TestEqual(TEXT("...the second take leaves the output alone"), Out, FValue(TEXT("untouched")));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSCapturedFrameStoreEmptyTest,
    "RealisticSensors.Core.CapturedFrameStore.EmptyDropsAll", TestFlags)

bool FRSCapturedFrameStoreEmptyTest::RunTest(const FString& Parameters)
{
    TCapturedFrameStore<FValue> Store(8);
    Store.Capture(1) = TEXT("one");
    Store.Capture(2) = TEXT("two");
    Store.Empty();

    TestEqual(TEXT("nothing is held"), Store.Num(), 0);
    FValue Out;
    TestFalse(TEXT("frame 1 cannot be taken"), Store.Take(1, Out));
    TestFalse(TEXT("frame 2 cannot be taken"), Store.Take(2, Out));

    Store.Capture(1) = TEXT("one again");
    TestTrue(TEXT("a capture after Empty is held"), Store.Take(1, Out));
    TestEqual(TEXT("...with its own value"), Out, FValue(TEXT("one again")));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSCapturedFrameStoreFindTest,
    "RealisticSensors.Core.CapturedFrameStore.FindLeavesTheEntry", TestFlags)

bool FRSCapturedFrameStoreFindTest::RunTest(const FString& Parameters)
{
    TCapturedFrameStore<FValue> Store(8);
    Store.Capture(3) = TEXT("three");
    Store.Capture(4) = TEXT("four");

    // A frame exported in two steps (the DVS: its source RGB, then its batch) reads its entry, then takes it.
    const FValue* Found = Store.Find(3);
    if (TestNotNull(TEXT("frame 3 is found"), Found))
    {
        TestEqual(TEXT("its value"), *Found, FValue(TEXT("three")));
    }
    TestTrue(TEXT("a find leaves the entry: frame 3 is found again"), Store.Find(3) != nullptr);
    TestEqual(TEXT("...and nothing was removed"), Store.Num(), 2);
    FValue Out;
    TestTrue(TEXT("...and it can still be taken"), Store.Take(3, Out));
    TestEqual(TEXT("...with the same value"), Out, FValue(TEXT("three")));
    TestNull(TEXT("a taken frame finds nothing"), Store.Find(3));
    TestNull(TEXT("a frame never captured finds nothing"), Store.Find(9));
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
