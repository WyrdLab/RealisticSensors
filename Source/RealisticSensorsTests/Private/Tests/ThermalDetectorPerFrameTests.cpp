// ThermalDetectorPerFrameTests.cpp — the thermal detector settings are taken per frame, at capture
// (RS ADR-0048 decision 13, amended 2026-11-12).
//
// The detector stack (MTF -> FPN gain/offset -> NETD -> dead pixels) runs in the frame's computing, a
// few ticks after the capture. It used to read the live Config there, so a configure_sensor landing between a
// frame's capture and its export gave that frame the NEW settings, and nothing on disk said so:
// sensor_config.json `thermal_config` holds the settings as the session opened. Now each
// capture copies them (UThermalSensor::RecordFrameSettings), the computing fills the stack from that copy, and
// every frame's metadata carries them as `thermal_stats.detector`.
//
//   DetectorPerFrame.CaptureTimeSettings   frame 7 captured with NETD 0, then configure_sensor (the
//                                          /rpc route) sets NETD 0.5, then frame 8 is captured; both
//                                          export after the change. Frame 7's debug_measured_temp is
//                                          a verbatim copy of its clean channel and its detector.netd_c
//                                          is 0; frame 8 carries the noise and records 0.5.
//   DetectorPerFrame.EveryKeyOnEveryFrame  every frame's `thermal_stats.detector` holds thermal_config's
//                                          ten keys and the display window, stages off and on, with the
//                                          values the frame was captured under.
//
// The capture passes and the readback need a renderer a -nullrhi test world has not got, so the
// frames' pixels are the test's (UTestQueuedThermalSensor, TestPolledSensors.h); the capture, the gather, the
// computing and the delivery are the sensor's own.

#include "Misc/AutomationTest.h"
#include "../TestOnWorkerChecks.h"
#include "../TestRpcHelpers.h"
#include "../TestThermalFrames.h"
#include "../TestWorldHelpers.h"
#include "Api/SensorApiSubsystem.h"
#include "CameraSensors/Segmentation/ThermalSensor.h"
#include "Dom/JsonObject.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    constexpr int32 W = 16, H = 8;
    using OnWorkerChecks::Find;
    using OnWorkerChecks::Timing;

    /** thermal_config's ten detector keys, and the display window a stuck dead pixel reads. */
    const TCHAR* const DetectorKeys[] = {
        TEXT("netd_c"), TEXT("mtf_enabled"), TEXT("mtf_blur_sigma_pixels"), TEXT("fpn_enabled"), TEXT("fpn_gain_sigma"),
        TEXT("fpn_offset_sigma_c"), TEXT("dead_pixels_enabled"), TEXT("dead_pixel_fraction"), TEXT("dead_pixel_mode"),
        TEXT("fixed_pattern_seed"), TEXT("min_display_temp_c"), TEXT("max_display_temp_c") };

    /** A started Manual thermal sensor in material mode on the fixture's host, registered so configure_sensor finds it:
     *  every pixel a surface at 20 C, emissivity 0.9, its clean and measured channels written raw to Sink. */
    UTestQueuedThermalSensor* AddThermal(AActor* Host, const TCHAR* Name, FName Sink)
    {
        UTestQueuedThermalSensor* S = NewObject<UTestQueuedThermalSensor>(Host, FName(Name));
        FSensorCommonSettings& Common = S->GetCommonSettings();
        Common.ControlMode = ESensorControlMode::Manual;
        Common.Sinks = { Sink };
        Common.OutputPath = OnWorkerChecks::Folder(TEXT("Thermal"), Name);
        Common.bExportConfigMetadata = false;
        Common.MetadataSubfolder = TEXT("metadata");
        S->ImageWidth = W;
        S->ImageHeight = H;
        S->Config.SourceMode = EThermalSourceMode::Material;
        FThermalOutputConfig Clean(true, TEXT("raw"), EThermalOutputType::TemperatureRawEXR);
        FThermalOutputConfig Measured(true, TEXT("measured"), EThermalOutputType::TemperatureRawEXR);
        Measured.DebugChannel = EThermalDebugChannel::MeasuredTemperature;
        S->Outputs = { Clean, Measured };
        S->Queued.PixelAt = [](int64, int32) { return RealisticSensorsTests::ThermalSurfacePixel(20.0f, 0.9f); };
        Host->AddInstanceComponent(S);
        S->RegisterComponent();
        static_cast<UCameraSensorBase*>(S)->InitializeSensor();
        return S;
    }

    /** Both frames captured: they land, and are gathered, computed and delivered in order. */
    void LandAndDeliver(UTestQueuedThermalSensor& S, int64 First, int64 Second)
    {
        S.Queued.Land(First);
        S.Queued.Land(Second);
        S.OnRecordingSessionEnded();
    }

    FString SensorId(const UActorComponent* Comp)
    {
        return FString::Printf(TEXT("%s::%s"), *Comp->GetOwner()->GetName(), *Comp->GetName());
    }

    /** A channel's float values in a frame's record; empty without one. */
    TArray<float> FieldOf(const RealisticSensorsTests::FRecordingSink& Sink, int64 Frame, const TCHAR* Channel)
    {
        TArray<float> Out;
        const FSensorOutputRecord* R = Find(Sink, Frame, Channel);
        if (R && R->GetKind() == ESensorRecordKind::HdrImage)
        {
            for (const FLinearColor& Px : R->Payload->GetHdr()) { Out.Add(Px.R); }
        }
        return Out;
    }

    /** A frame's `thermal_stats.detector` object, or null. */
    TSharedPtr<FJsonObject> DetectorOf(const FString& FrameJson)
    {
        TSharedPtr<FJsonObject> Root;
        if (!FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(FrameJson), Root) || !Root.IsValid()) { return nullptr; }
        const TSharedPtr<FJsonObject>* Stats = nullptr;
        const TSharedPtr<FJsonObject>* Detector = nullptr;
        if (!Root->TryGetObjectField(TEXT("thermal_stats"), Stats) || !(*Stats)->TryGetObjectField(TEXT("detector"), Detector))
        {
            return nullptr;
        }
        return *Detector;
    }
}

// ----------------------------------------------------------------------------
// A configure_sensor between a frame's capture and its export reaches the NEXT frame
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalDetectorPerFrameCaptureTimeTest,
    "RealisticSensors.Thermal.DetectorPerFrame.CaptureTimeSettings",
    TestFlags)

bool FRSThermalDetectorPerFrameCaptureTimeTest::RunTest(const FString& Parameters)
{
    // The capture resolves the environment at the sensor; a world with no climate says so. Not under test here.
    AddExpectedError(TEXT("\\[NoClimate\\]"), EAutomationExpectedErrorFlags::Contains, -1);
    RealisticSensorsTests::FControllerFixture Fx;
    USensorApiSubsystem* Api = Fx.World ? Fx.World->GetSubsystem<USensorApiSubsystem>() : nullptr;
    if (!Api) { AddError(TEXT("USensorApiSubsystem missing")); return false; }
    Api->ApiToken.Reset();
    RealisticSensorsTests::TScopedSink<RealisticSensorsTests::FRecordingSink> Fake(TEXT("rs_test_detector_per_frame"));
    UTestQueuedThermalSensor* S = AddThermal(Fx.HostActor, TEXT("DetectorPerFrameThermal"), Fake.Name);
    if (!OnWorkerChecks::Ready(*this, *S)) { return false; }
    if (!TestEqual(TEXT("precondition: NETD starts at 0 (the default)"), S->Config.NETD_C, 0.0f)) { return false; }

    // Frame 7 is captured under NETD 0.
    S->PerformCapture(Timing(7));

    // configure_sensor turns NETD on while frame 7 is in flight.
    const RealisticSensorsTests::FRpcReply R = RealisticSensorsTests::PostRpc(Api, FString::Printf(
        TEXT(R"({"jsonrpc": "2.0", "id": 1, "method": "configure_sensor", "params": {"sensor_id": "%s", "config": {"Config.NETD_C": 0.5}}})"),
        *SensorId(S)));
    TestTrue(FString::Printf(TEXT("configure_sensor applied (code %d %s)"), R.ErrorCode(), *R.ErrorMessage()),
        R.Body.IsValid() && R.Body->HasField(TEXT("result")));
    if (!TestEqual(TEXT("...the live Config holds NETD 0.5"), S->Config.NETD_C, 0.5f)) { return false; }

    // Frame 8 is captured under NETD 0.5.
    S->PerformCapture(Timing(8));

    // Both land now, after the change, frame 7 first.
    LandAndDeliver(*S, 7, 8);
    struct FExported { TArray<float> Clean, Measured; TSharedPtr<FJsonObject> Detector; };
    auto Export = [&Fake](int64 Frame)
    {
        const FSensorOutputRecord* Meta = Find(*Fake, Frame, TEXT("metadata"));
        return FExported{ FieldOf(*Fake, Frame, TEXT("raw")), FieldOf(*Fake, Frame, TEXT("measured")),
            Meta ? DetectorOf(Meta->Payload->GetText()) : nullptr };
    };
    const FExported F7 = Export(7);
    const FExported F8 = Export(8);

    if (!TestEqual(TEXT("frame 7: one clean value per pixel"), F7.Clean.Num(), W * H)
        || !TestEqual(TEXT("frame 7: one measured value per pixel"), F7.Measured.Num(), W * H)
        || !TestEqual(TEXT("frame 8: one measured value per pixel"), F8.Measured.Num(), W * H))
    {
        return false;
    }
    int32 FiniteClean = 0, Differ7 = 0, Differ8 = 0;
    for (int32 i = 0; i < W * H; ++i)
    {
        FiniteClean += FMath::IsFinite(F7.Clean[i]) ? 1 : 0;
        Differ7 += (F7.Measured[i] != F7.Clean[i]) ? 1 : 0;
        Differ8 += (F8.Measured[i] != F8.Clean[i]) ? 1 : 0;
    }
    TestEqual(TEXT("precondition: frame 7's clean channel is finite on every pixel"), FiniteClean, W * H);
    TestEqual(TEXT("frame 7 (captured under NETD 0, exported after NETD 0.5): debug_measured_temp is a verbatim copy "
                   "of its clean channel"), Differ7, 0);
    TestTrue(FString::Printf(TEXT("frame 8 (captured under NETD 0.5): the noise reached its measured channel "
                                  "(%d of %d pixels differ from clean)"), Differ8, W * H), Differ8 > W * H / 2);

    double Netd7 = -1.0, Netd8 = -1.0;
    TestTrue(TEXT("frame 7 carries thermal_stats.detector.netd_c"),
        F7.Detector.IsValid() && F7.Detector->TryGetNumberField(TEXT("netd_c"), Netd7));
    TestTrue(TEXT("frame 8 carries thermal_stats.detector.netd_c"),
        F8.Detector.IsValid() && F8.Detector->TryGetNumberField(TEXT("netd_c"), Netd8));
    TestEqual(TEXT("frame 7: detector.netd_c is 0, the setting it was captured under"), Netd7, 0.0);
    TestEqual(TEXT("frame 8: detector.netd_c is 0.5"), Netd8, 0.5, 1e-6);
    return true;
}

// ----------------------------------------------------------------------------
// Every frame carries every detector key, stage on or off
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSThermalDetectorPerFrameEveryKeyTest,
    "RealisticSensors.Thermal.DetectorPerFrame.EveryKeyOnEveryFrame",
    TestFlags)

bool FRSThermalDetectorPerFrameEveryKeyTest::RunTest(const FString& Parameters)
{
    AddExpectedError(TEXT("\\[NoClimate\\]"), EAutomationExpectedErrorFlags::Contains, -1);
    RealisticSensorsTests::FControllerFixture Fx;
    RealisticSensorsTests::TScopedSink<RealisticSensorsTests::FRecordingSink> Fake(TEXT("rs_test_detector_every_key"));
    UTestQueuedThermalSensor* S = AddThermal(Fx.HostActor, TEXT("DetectorEveryKeyThermal"), Fake.Name);
    if (!OnWorkerChecks::Ready(*this, *S)) { return false; }

    auto FrameDetector = [&Fake](int64 Frame)
    {
        const FSensorOutputRecord* Meta = Find(*Fake, Frame, TEXT("metadata"));
        return Meta ? DetectorOf(Meta->Payload->GetText()) : nullptr;
    };

    // Frame 1: every stage off (the defaults). Frame 2: every stage on, every value off its default.
    S->PerformCapture(Timing(1));
    S->Config.NETD_C = 0.05f;
    S->Config.bEnableMTF = true;
    S->Config.MTFBlurSigmaPixels = 1.5f;
    S->Config.bEnableFPN = true;
    S->Config.FPNGainSigma = 0.02f;
    S->Config.FPNOffsetSigmaC = 0.25f;
    S->Config.bEnableDeadPixels = true;
    S->Config.DeadPixelFraction = 0.001f;
    S->Config.DeadPixelMode = EThermalDeadPixelMode::StuckHot;
    S->Config.FixedPatternSeed = 4242;
    S->Config.MinDisplayTemp_C = -20.0f;
    S->Config.MaxDisplayTemp_C = 70.0f;
    S->PerformCapture(Timing(2));
    LandAndDeliver(*S, 1, 2);

    const TSharedPtr<FJsonObject> Off = FrameDetector(1);
    const TSharedPtr<FJsonObject> On = FrameDetector(2);
    if (!TestTrue(TEXT("frame 1 carries thermal_stats.detector"), Off.IsValid())
        || !TestTrue(TEXT("frame 2 carries thermal_stats.detector"), On.IsValid()))
    {
        return false;
    }
    for (const TCHAR* Key : DetectorKeys)
    {
        TestTrue(FString::Printf(TEXT("every stage off: frame 1 holds \"%s\""), Key), Off->HasField(Key));
        TestTrue(FString::Printf(TEXT("every stage on: frame 2 holds \"%s\""), Key), On->HasField(Key));
    }
    TestEqual(TEXT("exactly those keys (frame 1)"), Off->Values.Num(), (int32)UE_ARRAY_COUNT(DetectorKeys));

    // Frame 1 was captured BEFORE the edits: its values are the defaults, though it is read after them.
    bool bB = true;
    TestTrue(TEXT("frame 1: mtf_enabled false"), Off->TryGetBoolField(TEXT("mtf_enabled"), bB) && !bB);
    TestEqual(TEXT("frame 1: dead_pixel_mode StuckCold"), Off->GetStringField(TEXT("dead_pixel_mode")), FString(TEXT("StuckCold")));
    TestEqual(TEXT("frame 1: min_display_temp_c the default -10"), Off->GetNumberField(TEXT("min_display_temp_c")), -10.0);

    auto Bool = [&On](const TCHAR* Key) { bool B = false; return On->TryGetBoolField(Key, B) && B; };
    auto Num = [&On](const TCHAR* Key) { double V = -1.0; On->TryGetNumberField(Key, V); return V; };
    const double Tol = 1e-6;   // the JSON number is the float widened to double
    TestEqual(TEXT("frame 2: netd_c"), Num(TEXT("netd_c")), 0.05, Tol);
    TestTrue(TEXT("frame 2: mtf_enabled"), Bool(TEXT("mtf_enabled")));
    TestEqual(TEXT("frame 2: mtf_blur_sigma_pixels"), Num(TEXT("mtf_blur_sigma_pixels")), 1.5, Tol);
    TestTrue(TEXT("frame 2: fpn_enabled"), Bool(TEXT("fpn_enabled")));
    TestEqual(TEXT("frame 2: fpn_gain_sigma"), Num(TEXT("fpn_gain_sigma")), 0.02, Tol);
    TestEqual(TEXT("frame 2: fpn_offset_sigma_c"), Num(TEXT("fpn_offset_sigma_c")), 0.25, Tol);
    TestTrue(TEXT("frame 2: dead_pixels_enabled"), Bool(TEXT("dead_pixels_enabled")));
    TestEqual(TEXT("frame 2: dead_pixel_fraction"), Num(TEXT("dead_pixel_fraction")), 0.001, Tol);
    TestEqual(TEXT("frame 2: dead_pixel_mode"), On->GetStringField(TEXT("dead_pixel_mode")), FString(TEXT("StuckHot")));
    TestEqual(TEXT("frame 2: fixed_pattern_seed"), Num(TEXT("fixed_pattern_seed")), 4242.0);
    TestEqual(TEXT("frame 2: min_display_temp_c"), Num(TEXT("min_display_temp_c")), -20.0, Tol);
    TestEqual(TEXT("frame 2: max_display_temp_c"), Num(TEXT("max_display_temp_c")), 70.0, Tol);
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
