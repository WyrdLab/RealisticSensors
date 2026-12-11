// FrameCosts `solve_ms` books only a frame's own thermal solve.
//
// PURPOSE
// UThermalWorldSubsystem accumulates the wall time of every solve (Tick steps, SolveSteadyState,
// DiurnalSpinup, AdvanceSeconds) and the recorder consumes it at each in-session capture. Nothing
// consumed it at session start, so a 24 h spin-up run before start_recording was booked to the
// session's frame 0 (M1 rehearsal: frame 0 solve_ms 10627 / 10978 ms). Frame 0 must cover only
// the solves after its session began.
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi \
//     -ExecCmds="Automation RunTests RealisticSensors.WorldSubsystem.FrameCosts; Quit"

#include "Misc/AutomationTest.h"
#include "../TestWorldHelpers.h"
#include "Control/SensorWorldSubsystem.h"
#include "Control/ThermalWorldSubsystem.h"
#include "Core/SensorInterfaceUtils.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformTime.h"
#include "Misc/Paths.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSFrameCostPreSessionSolveTest,
    "RealisticSensors.WorldSubsystem.FrameCosts.PreSessionSolveIsNotFrame0s", TestFlags)

bool FRSFrameCostPreSessionSolveTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem* WS = Fx.World ? Fx.World->GetSubsystem<USensorWorldSubsystem>() : nullptr;
    UThermalWorldSubsystem* Thermal = Fx.World ? Fx.World->GetSubsystem<UThermalWorldSubsystem>() : nullptr;
    if (!WS || !Thermal) { AddError(TEXT("world subsystems missing")); return false; }

    // Pre-session thermal work, as a spin-up before start_recording: one level (a solve over an
    // empty registry returns before it is timed), advanced until it has cost >= 30 ms of wall time.
    FThermalLevelKey Key;
    Key.Scope = EThermalLevelScope::Type;
    Key.Name = FName(TEXT("FrameCostProbe"));
    Thermal->GetOrCreateLevel(Key);
    const double Start_s = FPlatformTime::Seconds();
    for (int32 i = 0; i < 400 && (FPlatformTime::Seconds() - Start_s) < 0.03; ++i)
    {
        Thermal->AdvanceSeconds(1000.0, 0.01f);
    }
    const double PreSessionMs = (FPlatformTime::Seconds() - Start_s) * 1000.0;
    if (!TestTrue(FString::Printf(TEXT("precondition: the pre-session solve took >= 30 ms (%.1f)"), PreSessionMs),
            PreSessionMs >= 30.0))
    {
        return false;
    }

    const TCHAR* Session = TEXT("FrameCostPreSession");
    const FString Dir = FPaths::Combine(FSensorInterfaceUtils::ResolveOutputPath(TEXT("RealisticSensorsTests")), Session);
    IFileManager::Get().DeleteDirectory(*Dir, /*RequireExists*/ false, /*Tree*/ true);
    if (!WS->StartRecording(ERSRecordingMode::Manual, 0.1f, Session, TEXT("RealisticSensorsTests")))
    {
        AddError(TEXT("the session did not start"));
        return false;
    }
    int64 Frame = 0;
    TArray<FSensorCaptureReport> Report;
    bool bFlushed = false;
    double FlushMs = 0.0;
    FString Error;
    TestTrue(TEXT("frame 0 captured"), WS->CaptureManual(Frame, Report, bFlushed, FlushMs, Error));
    const double Frame0SolveMs = WS->GetLastCaptureSolveMs();
    TestTrue(FString::Printf(TEXT("frame 0's solve_ms (%.1f ms) is not the pre-session solve (%.1f ms)"),
                 Frame0SolveMs, PreSessionMs),
        Frame0SolveMs < 0.5 * PreSessionMs);
    WS->StopRecording();
    IFileManager::Get().DeleteDirectory(*Dir, /*RequireExists*/ false, /*Tree*/ true);
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
