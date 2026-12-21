// What a camera sensor's capture logs when its readback enqueues are refused — under NullRHI (-nullrhi: the fast
// lane, no GPU), or on any RHI when a test releases the render target's resource — declared once for the tests that
// capture with real readback queues and judge something other than pixels (counters, instance_map.json, session and
// file state) — all of which work without a GPU.
#pragma once

#include "CoreMinimal.h"
#include "Misc/App.h"
#include "Misc/AutomationTest.h"

namespace RealisticSensorsTests
{
    /** What a capture logs when every readback enqueue is refused: "No render target resource", one Warning per
     *  refused part, and each frame whose required part was refused is a named drop
     *  (FReadbackRendezvous::NoteEnqueueRefused). A session that ends then says LOST DATA: LostDataLines of them,
     *  exactly (0 = the test ends no session).
     *  The LOST DATA line is matched in full: every frame captured is a drop refused at enqueue,
     *  and nothing else was lost — nothing exported, overflowed, discarded, unaccounted or skipped
     *  by the export queue — so any OTHER loss in the test stays a Warning.
     *  Declared on any RHI: for a test that FORCES the refusal (a released render-target resource), so the
     *  lines are expected with a GPU too. A test that is refused only because NullRHI is the RHI uses
     *  ExpectNullRhiReadbackRefusals. */
    inline void ExpectReadbackRefusals(FAutomationTestBase& Test, int32 LostDataLines)
    {
        Test.AddExpectedMessagePlain(TEXT("SensorAsyncReadback: No render target resource"), ELogVerbosity::Warning,
            EAutomationExpectedMessageFlags::Contains, 0);
        if (LostDataLines > 0)
        {
            // FReadbackRendezvous::SummaryLine; \1 = frames captured.
            Test.AddExpectedMessage(TEXT("LOST DATA this session: captured (\\d+), exported 0 \\(complete 0, at session end 0\\), ")
                TEXT("dropped \\1 \\(overflow 0, incomplete \\1\\), discarded at end 0, UNACCOUNTED 0, max 0/tick, ")
                TEXT("files skipped by the export queue 0 \\(waited for it 0 time\\(s\\), 0 ms\\); ")
                TEXT("of the incomplete, a required part refused at enqueue \\1(;|$)"),
                ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, LostDataLines);
        }
    }

    /** ExpectReadbackRefusals, declared ONLY under NullRHI, where no render target has a resource and every
     *  enqueue is refused: with a GPU these are real losses. FApp::CanEverRender is false under -nullrhi (it
     *  parses the flag) and needs no RHI module link. */
    inline void ExpectNullRhiReadbackRefusals(FAutomationTestBase& Test, int32 LostDataLines)
    {
        if (FApp::CanEverRender())
        {
            return;
        }
        ExpectReadbackRefusals(Test, LostDataLines);
    }

    /** Under NullRHI only: material-mode thermal's capture refuses to draw, its tables having no render resource
     *  (UThermalSensor::LoadBranchTables: one Error per sensor, the first capture it is asked for; RS ADR-0057), and
     *  makes no render and no walk. With a GPU that Error is a real fault.
     *  @param Test     The test that captures a material-mode sensor.
     *  @param Sensors  How many material-mode sensors capture: the Error's exact count (0: one or more). */
    inline void ExpectNullRhiThermalTableRefusal(FAutomationTestBase& Test, int32 Sensors)
    {
        if (FApp::CanEverRender())
        {
            return;
        }
        Test.AddExpectedMessagePlain(TEXT("a table has no render resource. This sensor draws NO thermal picture"),
            ELogVerbosity::Error, EAutomationExpectedMessageFlags::Contains, Sensors);
    }
}
