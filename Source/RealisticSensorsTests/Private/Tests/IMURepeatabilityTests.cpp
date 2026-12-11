// An IMU's noise is repeatable: it comes from the sensor's own seeded stream
// (RS ADR-0040, "what step 1 needs first").
//
// PURPOSE
// The IMU's white noise was drawn from the engine's global generator (FMath::FRand), whose
// state depends on everything else in the process that drew from it: two identical runs wrote
// different readings. The sensor now owns a stream seeded from Config.NoiseSeed, restarted at
// init and at every session start.
//
//   IMU.Repeat.NoiseFollowsTheSeed   noise on: two sessions with one seed write the same value
//                                    columns (the two time columns apart), another seed other
//                                    values; the seed is in sensor_config.json
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi \
//     -ExecCmds="Automation RunTests RealisticSensors.IMU.Repeat; Quit"

#include "Misc/AutomationTest.h"
#include "../TestWorldHelpers.h"
#include "HAL/FileManager.h"
#include "InertialSensors/IMUSensor.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    constexpr int32 SamplesPerSession = 6;

    /**
     * One session on an initialized Manual IMU: the session-start hook, SamplesPerSession captures
     * 0.125 s apart from StartSeconds while the sensor moves along X, the session-end hook (which
     * writes the rows). Returns the CSV's data rows WITHOUT their two time columns; empty when the
     * file is not as expected.
     */
    TArray<FString> RunSession(UIMUSensor* Imu, double StartSeconds)
    {
        ISensorInterface* Sensor = Imu;
        const FString Csv = Imu->GetExportBasePath() / TEXT("imu_data.csv");
        IFileManager::Get().Delete(*Csv, /*RequireExists*/ false, /*EvenReadOnly*/ true, /*Quiet*/ true);

        Sensor->OnRecordingSessionStarted();
        int64 PreviousNs = INDEX_NONE;
        for (int32 i = 0; i < SamplesPerSession; ++i)
        {
            const double T = i * 0.125;
            Imu->SetWorldLocation(FVector(50.0 * T * T, 0.0, 0.0));     // 1 m/s^2 along X
            const FSensorTimingInfo Timing = FSensorTimingInfo::AtCapture(i, StartSeconds + T, PreviousNs);
            PreviousNs = Timing.CaptureEndNs;
            Imu->PerformCapture(Timing);
        }
        Sensor->OnRecordingSessionEnded();

        FString Text;
        TArray<FString> Lines;
        if (!FFileHelper::LoadFileToString(Text, *Csv)) { return {}; }
        Text.ParseIntoArrayLines(Lines);
        if (Lines.Num() != SamplesPerSession + 1 || !Lines[0].StartsWith(TEXT("capture_start_ns,capture_end_ns,accel_x,")))
        {
            return {};
        }
        TArray<FString> Values;
        for (int32 i = 1; i < Lines.Num(); ++i)
        {
            FString Start, AfterStart, End, Rest;
            if (!Lines[i].Split(TEXT(","), &Start, &AfterStart) || !AfterStart.Split(TEXT(","), &End, &Rest)) { return {}; }
            Values.Add(Rest);
        }
        return Values;
    }

    int32 CountDifferingRows(const TArray<FString>& A, const TArray<FString>& B)
    {
        if (A.Num() != SamplesPerSession || B.Num() != SamplesPerSession) { return -1; }
        int32 Differing = 0;
        for (int32 i = 0; i < SamplesPerSession; ++i) { Differing += A[i] != B[i] ? 1 : 0; }
        return Differing;
    }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSIMURepeatNoiseSeedTest,
    "RealisticSensors.IMU.Repeat.NoiseFollowsTheSeed", TestFlags)

bool FRSIMURepeatNoiseSeedTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    const FString OutDir = FPaths::Combine(FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir()),
                                           TEXT("RealisticSensorsTests"), TEXT("IMURepeat"));
    IFileManager::Get().DeleteDirectory(*OutDir, /*RequireExists*/ false, /*Tree*/ true);

    UIMUSensor* Imu = NewObject<UIMUSensor>(Fx.HostActor);
    Imu->GetCommonSettings().ControlMode = ESensorControlMode::Manual;
    Imu->GetCommonSettings().bExportFrameMetadata = false;
    Imu->GetCommonSettings().OutputPath = OutDir;   // absolute: used as-is
    Imu->Config.AccelerometerNoise.WhiteNoiseSigma = 0.1f;
    Imu->Config.GyroscopeNoise.WhiteNoiseSigma = 0.01f;
    Imu->Config.NoiseSeed = 4242;
    Fx.HostActor->AddInstanceComponent(Imu);
    Imu->RegisterComponent();
    ISensorInterface* Sensor = Imu;
    Sensor->InitializeSensor();

    const TArray<FString> Quiet = [&]()
    {
        // The same motion with the noise off: what the noisy sessions must differ from.
        const FIMUConfig Noisy = Imu->Config;
        Imu->Config.AccelerometerNoise.WhiteNoiseSigma = 0.0f;
        Imu->Config.GyroscopeNoise.WhiteNoiseSigma = 0.0f;
        const TArray<FString> Rows = RunSession(Imu, 5.0);
        Imu->Config = Noisy;
        return Rows;
    }();
    const TArray<FString> A = RunSession(Imu, 5.0);
    const TArray<FString> B = RunSession(Imu, 50.0);   // other world times, the same windows

    FString Config;
    FFileHelper::LoadFileToString(Config, *(OutDir / TEXT("sensor_config.json")));
    TestTrue(TEXT("sensor_config.json carries imu_config.noise_seed 4242"), Config.Contains(TEXT("\"noise_seed\": 4242")));

    Imu->Config.NoiseSeed = 4243;
    const TArray<FString> C = RunSession(Imu, 5.0);

    if (!TestEqual(TEXT("each session wrote its rows"), Quiet.Num() + A.Num() + B.Num() + C.Num(), 4 * SamplesPerSession))
    {
        Sensor->ShutdownSensor();
        return false;
    }
    TestEqual(TEXT("precondition: the noise reaches every row"), CountDifferingRows(Quiet, A), SamplesPerSession);
    for (int32 i = 0; i < SamplesPerSession; ++i)
    {
        TestEqual(FString::Printf(TEXT("row %d: the same seed writes the same values in two sessions"), i), B[i], A[i]);
    }
    TestEqual(TEXT("another seed writes other values, in every row"), CountDifferingRows(A, C), SamplesPerSession);

    Sensor->ShutdownSensor();
    IFileManager::Get().DeleteDirectory(*OutDir, /*RequireExists*/ false, /*Tree*/ true);
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
