// IMUNoiseTests.cpp — an IMU's ConstantBias is applied whenever it is not zero (testbed 2.1i).
//
//   IMU.Noise.SmallBiasIsApplied   FIMUNoiseConfig::HasNoise — the gate before ApplyNoise adds the
//                                  bias — is true for any non-zero ConstantBias, however small, and
//                                  false only for an exactly zero bias with WhiteNoiseSigma 0. It
//                                  used FVector::IsNearlyZero (1e-4 per component), which dropped a
//                                  gyroscope bias of up to about 21 deg/h per axis without a word.
//                                  And the reading itself: a stationary sensor with gravity off and
//                                  zero sigmas reads exactly the bias on both instruments.
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi -NoTextureStreaming \
//     -ExecCmds="Automation RunTests RealisticSensors.IMU.Noise;Quit"

#include "Misc/AutomationTest.h"
#include "../TestWorldHelpers.h"
#include "InertialSensors/IMUSensor.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    FIMUNoiseConfig Noise(const FVector& Bias, float Sigma = 0.0f)
    {
        FIMUNoiseConfig N;
        N.ConstantBias = Bias;
        N.WhiteNoiseSigma = Sigma;
        return N;
    }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSIMUNoiseSmallBiasTest,
    "RealisticSensors.IMU.Noise.SmallBiasIsApplied", TestFlags)

bool FRSIMUNoiseSmallBiasTest::RunTest(const FString& Parameters)
{
    TestFalse(TEXT("a zero bias with sigma 0 is no noise"), Noise(FVector::ZeroVector).HasNoise());
    TestFalse(TEXT("...a negative-zero bias too"), Noise(FVector(-0.0, 0.0, -0.0)).HasNoise());
    // 1e-5 rad/s is about 2 deg/h: a gyroscope bias inside IsNearlyZero's 1e-4.
    TestTrue(TEXT("a 1e-5 bias on one axis is applied"), Noise(FVector(1e-5, 0.0, 0.0)).HasNoise());
    TestTrue(TEXT("a 1e-9 bias on another is applied"), Noise(FVector(0.0, 0.0, -1e-9)).HasNoise());
    TestTrue(TEXT("a bias at IsNearlyZero's tolerance on all three axes is applied"), Noise(FVector(9e-5, 9e-5, 9e-5)).HasNoise());
    TestTrue(TEXT("white noise alone is noise"), Noise(FVector::ZeroVector, 0.01f).HasNoise());
    TestTrue(TEXT("a large bias is noise (as before)"), Noise(FVector(0.5, 0.0, 0.0)).HasNoise());

    // The reading: a stationary sensor, gravity off, so the ideal values are zero and the reading
    // is the bias alone. Three samples make a full (finite-difference) reading.
    RealisticSensorsTests::FControllerFixture Fx;
    UIMUSensor* Imu = NewObject<UIMUSensor>(Fx.HostActor);
    Imu->GetCommonSettings().ControlMode = ESensorControlMode::Manual;
    Imu->Config.bIncludeGravity = false;
    const FVector AccelBias(1e-5, 0.0, -2e-6);
    const FVector GyroBias(0.0, 1e-5, 0.0);
    Imu->Config.AccelerometerNoise = Noise(AccelBias);
    Imu->Config.GyroscopeNoise = Noise(GyroBias);
    Imu->ComputeIMUReading(FTransform::Identity, /*bHasPrevious*/ false, 0.0);
    Imu->ComputeIMUReading(FTransform::Identity, /*bHasPrevious*/ true, 0.01);
    Imu->ComputeIMUReading(FTransform::Identity, /*bHasPrevious*/ true, 0.01);
    TestTrue(FString::Printf(TEXT("the accelerometer reads the ideal 0 plus the bias (got %s)"), *Imu->CurrentReading.Accelerometer.ToString()),
        Imu->CurrentReading.Accelerometer.Equals(AccelBias, 1e-12));
    TestTrue(FString::Printf(TEXT("the gyroscope reads the ideal 0 plus the bias (got %s)"), *Imu->CurrentReading.Gyroscope.ToString()),
        Imu->CurrentReading.Gyroscope.Equals(GyroBias, 1e-12));
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
