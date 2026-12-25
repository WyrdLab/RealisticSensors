// The thermal camera's frames are computed on the camera base's frame worker (RS ADR-0049), in both source modes. The
// rendezvous's export GATHERS a frame on the game thread (its passes polled raw, its capture-time copy taken), a pool
// thread computes it (RS::Thermal::ComputeFrame), and the game thread DELIVERS it at the start of the sensor's next
// capture, or wherever the worker is flushed.
//
// PURPOSE
// Moving the per-pixel work off the game thread must change nothing but WHEN a frame's records reach the sinks.
// RealisticSensors.Thermal.OnWorker.Material.<name> and .Stencil.<name> run the checks every sensor on the worker shares
// (TestOnWorkerChecks.h; what each pins: DepthFlowOnWorkerTests.cpp's header): DeliveredInOrder,
// SynchronousDeliversInside, SessionEndDeliversEverything, FullWorkerLosesNothing, DropReleasesTheCopy, NoCopyIsLost,
// LiveViewSamePixels, UnderPoisonedRecycler.
//
// Thermal alone (RealisticSensors.Thermal.OnWorker.Material.<name>; the stencil table a frame was captured with is
// RealisticSensors.Labels.Readers.ThermalFrameExportsWithTheTableOfItsCapture's):
//   SettingsAreTheCaptures
//       For each setting a frame's computing reads (display window, AGC, AGC percentiles, palette, polarity, detector,
//       spectral mode, band limits, the library's type count, Outputs, the debug dump): one frame held in the worker and
//       one still in readback when it changes. Both are written as a frame captured before the change is, the frame
//       captured next as one captured after it, and the two differ (else the setting proves nothing).
//   MissingIdPassLeavesOnlyMaterialTypeOut
//       A frame whose material-id pass never arrived, and two whose pass landed at another size, are written whole but
//       for their material-type files, never with an earlier frame's mask; the size is said once.
//   LandedRaster
//       A frame captured after another size was written on the running sensor: its records and its detector work at the
//       size its pixels landed at.
//   HeatingRateOfThePreviousFrame
//       Three frames computed one after another, the first held: no rate on the first, then each frame against the one
//       computed before it, over their captures' thermal clock. A shutdown and a new initialization start it empty.
//   NoiseStreamRunsOn
//       With the noise stream started at a seed the test gives, the measured channel of three frames equals, bit for
//       bit, one stream run over the three clean pictures by FThermalDetectorStack itself; a new initialization goes on
//       with the stream where it stopped.
//   StageTimesOffTheGameThread
//       The `ThermalStageTiming:` line names the stages that ran on the worker, gives their times, and subtracts none of
//       them from the capture's game-thread total.
//
// WHAT IS DRIVEN
// The real capture (its render left out), gather, frame worker and delivery. The seams are UTestQueuedThermalSensor's
// (TestPolledSensors.h). Every sink is a recording fake.
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi \
//     -ExecCmds="Automation RunTests RealisticSensors.Thermal.OnWorker;Quit" -ReportExportPath=<dir>

#include "Misc/AutomationTest.h"
#include "../TestOnWorkerChecks.h"
#include "../TestThermalFrames.h"
#include "CameraSensors/Segmentation/Thermal/ThermalRadiancePipeline.h"
#include "HAL/IConsoleManager.h"
#include "Misc/OutputDevice.h"
#include "Thermal/MaterialThermalLibrary.h"
#include <limits>

#if WITH_DEV_AUTOMATION_TESTS

namespace ThermalOnWorker
{
    using namespace OnWorkerChecks;
    using RealisticSensorsTests::ThermalSurfacePixel;

    FThermalOutputConfig Output(const TCHAR* Sub, EThermalOutputType Type,
        EThermalDebugChannel Channel = EThermalDebugChannel::ApparentTemperature)
    {
        FThermalOutputConfig Cfg(true, Sub, Type);
        Cfg.DebugChannel = Channel;
        return Cfg;
    }

    /** Every channel raw and colorized, and one of each 8- and 16-bit encoding; the material type only when asked. */
    TArray<FThermalOutputConfig> EveryOutput(bool bMaterialType)
    {
        TArray<FThermalOutputConfig> Out;
        for (int32 c = 0; c <= static_cast<int32>(EThermalDebugChannel::ReflectedTemperature); ++c)
        {
            const EThermalDebugChannel Channel = static_cast<EThermalDebugChannel>(c);
            if (Channel == EThermalDebugChannel::MaterialType && !bMaterialType) { continue; }
            const FString Label = FThermalOutputConfig::GetDebugChannelLabel(Channel);
            Out.Add(Output(*(TEXT("raw_") + Label), EThermalOutputType::TemperatureRawEXR, Channel));
            Out.Add(Output(*(TEXT("color_") + Label), EThermalOutputType::Colorized, Channel));
        }
        Out.Add(Output(TEXT("norm16"), EThermalOutputType::TemperatureNorm16));
        Out.Add(Output(TEXT("gray8"), EThermalOutputType::Grayscale8));
        return Out;
    }

    /** Material mode: surfaces at 10 C, but 40 C at pixel 0. */
    struct FMaterialKit
    {
        using FSensor = UTestQueuedThermalSensor;
        static constexpr int32 LdrArrays = 11, HdrArrays = 10, FloatArrays = 9;
        static const TCHAR* Name() { return TEXT("ThermalMaterial"); }
        static const TCHAR* NoCopyError() { return TEXT("frame 1 has no capture-time settings and environment; not exported"); }

        static void Configure(FSensor& S)
        {
            S.Config.SourceMode = EThermalSourceMode::Material;
            S.Outputs = { Output(TEXT("raw_colorized"), EThermalOutputType::Colorized), Output(TEXT("raw"), EThermalOutputType::TemperatureRawEXR) };
            S.Queued.PixelAt = [](int64, int32 Index) { return ThermalSurfacePixel(Index == 0 ? 40.0f : 10.0f); };
        }
        static void DropColorized(FSensor& S) { S.Outputs.RemoveAt(0); }
        static void AllOutputs(FSensor& S)
        {
            S.Outputs = EveryOutput(/*bMaterialType*/ true);
            // Every detector stage but the read noise, whose stream runs on between the two runs compared.
            S.Config.bEnableMTF = true;
            S.Config.MTFBlurSigmaPixels = 1.0f;
            S.Config.bEnableFPN = true;
            S.Config.FPNOffsetSigmaC = 0.5f;
            S.Config.bEnableDeadPixels = true;
            S.Config.DeadPixelFraction = 0.01f;
            S.Queued.PixelAt = [](int64, int32 Index)
            {
                return Index % 101 == 7 ? FLinearColor(0.0f, 0.0f, 0.0f, 1.0f)   // background
                    : ThermalSurfacePixel(-15.0f + 0.1f * (Index % 997), 0.2f + 0.01f * (Index % 71), 0.01f * (Index % 100));
            };
        }
    };

    /** Stencil mode: class 3, but no label (black) at pixel 0. */
    struct FStencilKit
    {
        using FSensor = UTestQueuedThermalSensor;
        static constexpr int32 LdrArrays = 10, HdrArrays = 9, FloatArrays = 8;
        static const TCHAR* Name() { return TEXT("ThermalStencil"); }
        static const TCHAR* NoCopyError() { return FMaterialKit::NoCopyError(); }

        static void Configure(FSensor& S)
        {
            FMaterialKit::Configure(S);
            S.Config.SourceMode = EThermalSourceMode::Stencil;
            S.Queued.PixelAt = [](int64, int32 Index) { return FLinearColor(Index == 0 ? 0.0f : 3.0f / 255.0f, 0.0f, 0.0f, 1.0f); };
        }
        static void DropColorized(FSensor& S) { FMaterialKit::DropColorized(S); }
        static void AllOutputs(FSensor& S)
        {
            FMaterialKit::AllOutputs(S);
            S.Outputs = EveryOutput(/*bMaterialType*/ false);
            S.Queued.PixelAt = [](int64, int32 Index) { return FLinearColor((Index % 9) / 255.0f, 0.0f, 0.0f, 1.0f); };
        }
    };

    /** A test world has no climate, which the environment's resolve says as an Error. Not under test here. */
    bool WithoutClimate(FAutomationTestBase& Test, bool (*Check)(FAutomationTestBase&))
    {
        Test.AddExpectedError(TEXT("\\[NoClimate\\]"), EAutomationExpectedErrorFlags::Contains, -1);
        return Check(Test);
    }

    /** Frame's float values of Channel; empty without that record. */
    TArray<float> Field(const FRecordingSink& Sink, int64 Frame, const TCHAR* Channel)
    {
        TArray<float> Out;
        const FSensorOutputRecord* R = Find(Sink, Frame, Channel);
        if (R && R->GetKind() == ESensorRecordKind::HdrImage)
        {
            for (const FLinearColor& Px : R->Payload->GetHdr()) { Out.Add(Px.R); }
        }
        return Out;
    }

    // ------------------------------------------------------------------------

    /** A frame's image records: each channel, its encoding, format and quality, and a hash of its bytes, in order. */
    template <typename RecordsType>
    FString Images(const RecordsType& Records, TFunctionRef<bool(int32)> Keep = [](int32) { return true; })
    {
        FString Out;
        for (int32 i = 0; i < Records.Num(); ++i)
        {
            const auto& R = Records[i];
            if (!Keep(i) || R.Channel == TEXT("metadata")) { continue; }
            const FSensorPayload& P = *R.Payload;
            const bool bHdr = P.GetKind() == ESensorRecordKind::HdrImage;
            const uint32 Hash = bHdr ? FCrc::MemCrc32(P.GetHdr().GetData(), P.GetHdr().Num() * sizeof(FLinearColor))
                                     : FCrc::MemCrc32(P.GetLdr().GetData(), P.GetLdr().Num() * sizeof(FColor));
            Out += FString::Printf(TEXT("%s.%s:%d:%08x "), *R.Channel, *R.Extension, static_cast<int32>(R.Encoding), Hash);
        }
        return Out;
    }

    bool SettingsAreTheCaptures(FAutomationTestBase& Test)
    {
        FControllerFixture Fx;
        TScopedSink<FRecordingSink> Fake(TEXT("rs_test_thermal_settings"));
        UTestQueuedThermalSensor* S = Make<FMaterialKit>(Fx, { Fake.Name }, TEXT("Settings"));
        if (!Ready(Test, *S)) { return false; }
        FRSFrameWorkerGateRef LastRelease = S->Queued.HoldRelease;
        ON_SCOPE_EXIT { LastRelease->Open(); };
        UMaterialThermalLibrary* TwoTypes = NewObject<UMaterialThermalLibrary>(S);
        TwoTypes->Types.SetNum(2);
        S->Queued.PixelAt = [](int64, int32 Index) { return ThermalSurfacePixel(5.0f + 1.5f * Index, 0.6f, 0.5f); };

        const FThermalConfig BaseConfig = [S, TwoTypes]()
        {
            FThermalConfig C = S->Config;
            C.MaterialLibrary = TwoTypes;
            C.ColorPalette = EThermalColorPalette::Ironbow;
            return C;
        }();
        const TArray<FThermalOutputConfig> BaseOutputs = {
            Output(TEXT("raw"), EThermalOutputType::TemperatureRawEXR),
            Output(TEXT("measured"), EThermalOutputType::TemperatureRawEXR, EThermalDebugChannel::MeasuredTemperature),
            Output(TEXT("colorized"), EThermalOutputType::Colorized),
            Output(TEXT("gray8"), EThermalOutputType::Grayscale8),
            Output(TEXT("type_gray8"), EThermalOutputType::Grayscale8, EThermalDebugChannel::MaterialType),
        };

        /** One setting: Before (what the round starts from, on the base settings) and Change. */
        struct FRound
        {
            const TCHAR* Name;
            TFunction<void(UTestQueuedThermalSensor&)> Before;
            TFunction<void(UTestQueuedThermalSensor&)> Change;
        };
        const auto None = [](UTestQueuedThermalSensor&) {};
        const auto Agc = [](UTestQueuedThermalSensor& T) { T.Config.DisplayMode = EThermalDisplayMode::AGC; };
        const auto RBand = [](UTestQueuedThermalSensor& T) { T.Config.SpectralMode = EThermalSpectralMode::RBand; };
        const FRound Rounds[] = {
            { TEXT("the display window"), None, [](UTestQueuedThermalSensor& T) { T.Config.MaxDisplayTemp_C = 90.0f; } },
            { TEXT("the display mode"), None, Agc },
            { TEXT("the AGC low percentile"), Agc, [](UTestQueuedThermalSensor& T) { T.Config.AGCLowPercentile = 0.3f; } },
            { TEXT("the AGC high percentile"), Agc, [](UTestQueuedThermalSensor& T) { T.Config.AGCHighPercentile = 0.6f; } },
            { TEXT("the AGC minimum span"), Agc, [](UTestQueuedThermalSensor& T) { T.Config.AGCMinSpanC = 200.0f; } },
            { TEXT("the palette"), None, [](UTestQueuedThermalSensor& T) { T.Config.ColorPalette = EThermalColorPalette::WhiteHot; } },
            { TEXT("the polarity"), None, [](UTestQueuedThermalSensor& T) { T.Config.bInvertPolarity = true; } },
            { TEXT("the detector"), None, [](UTestQueuedThermalSensor& T) { T.Config.bEnableFPN = true; T.Config.FPNOffsetSigmaC = 2.0f; } },
            { TEXT("the spectral mode"), None, RBand },
            { TEXT("the band's low limit"), RBand, [](UTestQueuedThermalSensor& T) { T.Config.BandLowMicrons = 3.0f; } },
            { TEXT("the band's high limit"), RBand, [](UTestQueuedThermalSensor& T) { T.Config.BandHighMicrons = 9.0f; } },
            { TEXT("the library's type count"), None, [](UTestQueuedThermalSensor& T) { T.Config.MaterialLibrary->Types.SetNum(5); } },
            { TEXT("the outputs"), None, [](UTestQueuedThermalSensor& T) { T.Outputs[0].Subfolder = TEXT("raw_after"); T.Outputs.RemoveAt(3); } },
            { TEXT("the debug dump"), None, [](UTestQueuedThermalSensor& T) { T.Config.bExportAllDebugChannels = true; } },
        };

        /** The records a frame captured with the settings now holds, computed from its copy taken now. */
        const auto Expected = [S](int64 Frame)
        {
            TArray<FLinearColor> Pixels, Ids;
            for (int32 i = 0; i < W * H; ++i) { Pixels.Add(S->Queued.PixelAt(Frame, i)); Ids.Add(S->IdPixelAt(Frame, i)); }
            RS::Thermal::FFrameInput In = RealisticSensorsTests::MakeThermalFrame(*S, Timing(Frame), Pixels, W, H);
            In.Pixels = RealisticSensorsTests::MakeHdr16ReadbackFrame(Pixels, W, H);
            In.IdPixels = RealisticSensorsTests::MakeHdr16ReadbackFrame(Ids, W, H);
            return Images(RS::Thermal::ComputeFrame(MoveTemp(In)).Records);
        };
        const auto Delivered = [&Fake](int64 Frame)
        {
            return Images(Fake->Records, [&Fake, Frame](int32 i) { return Fake->Records[i].HasFrame() && Fake->Records[i].FrameNumber == Frame; });
        };

        int64 Frame = 0;
        for (const FRound& Round : Rounds)
        {
            TwoTypes->Types.SetNum(2);
            S->Config = BaseConfig;
            S->Outputs = BaseOutputs;
            Round.Before(*S);
            const FString Before = Expected(1000);
            S->Queued.HoldFrame = Frame;
            S->Queued.HoldStarted = MakeShared<FRSFrameWorkerGate, ESPMode::ThreadSafe>();
            S->Queued.HoldRelease = MakeShared<FRSFrameWorkerGate, ESPMode::ThreadSafe>();
            LastRelease = S->Queued.HoldRelease;

            S->PerformCapture(Timing(Frame));
            S->Queued.Land(Frame);
            S->PerformCapture(Timing(Frame + 1));   // gathers the first frame, held; the second is in readback
            const bool bHeld = S->Queued.HoldStarted->Wait(SafetySeconds);
            Round.Change(*S);
            LastRelease->Open();
            const FString After = Expected(1000);
            S->PerformCapture(Timing(Frame + 2));
            S->Queued.Land(Frame + 1);
            S->Queued.Land(Frame + 2);
            S->OnRecordingSessionEnded();

            Test.TestTrue(FString::Printf(TEXT("[%s] precondition: the first frame was held in the worker"), Round.Name), bHeld);
            Test.TestNotEqual(FString::Printf(TEXT("[%s] precondition: it changes a frame's records"), Round.Name), Before, After);
            Test.TestEqual(FString::Printf(TEXT("[%s] the frame in the worker: its capture's"), Round.Name), Delivered(Frame), Before);
            Test.TestEqual(FString::Printf(TEXT("[%s] the frame in readback: its capture's"), Round.Name), Delivered(Frame + 1), Before);
            Test.TestEqual(FString::Printf(TEXT("[%s] the frame captured next: the new"), Round.Name), Delivered(Frame + 2), After);
            Frame += 3;
        }
        return true;
    }

    bool MissingIdPassLeavesOnlyMaterialTypeOut(FAutomationTestBase& Test)
    {
        Test.AddExpectedMessagePlain(TEXT("material-id pass is 4x4 and its thermal pass 8x4"), ELogVerbosity::Warning,
            EAutomationExpectedMessageFlags::Contains, 1);
        FControllerFixture Fx;
        TScopedSink<FRecordingSink> Fake(TEXT("rs_test_thermal_id_pass"));
        UTestQueuedThermalSensor* S = Make<FMaterialKit>(Fx, { Fake.Name }, TEXT("IdPass"));
        if (!Ready(Test, *S)) { return false; }
        S->Outputs = {
            Output(TEXT("type_colorized"), EThermalOutputType::Colorized, EThermalDebugChannel::MaterialType),
            Output(TEXT("raw"), EThermalOutputType::TemperatureRawEXR),
            Output(TEXT("type"), EThermalOutputType::TemperatureRawEXR, EThermalDebugChannel::MaterialType),
            Output(TEXT("eps"), EThermalOutputType::TemperatureRawEXR, EThermalDebugChannel::Emissivity),
        };
        S->LoseIdPassOf = { 1 };
        for (int64 Frame = 0; Frame < 3; ++Frame) { S->PerformCapture(Timing(Frame)); }
        for (int64 Frame = 0; Frame < 3; ++Frame) { S->Queued.Land(Frame); }
        S->OnRecordingSessionEnded();
        S->LandedIdRaster = FIntPoint(4, 4);
        for (int64 Frame = 3; Frame < 5; ++Frame) { S->PerformCapture(Timing(Frame)); S->Queued.Land(Frame); }
        S->OnRecordingSessionEnded();

        const auto All = [](int64 F) { return FString::Printf(TEXT("%lld:type_colorized %lld:raw %lld:type %lld:eps %lld:metadata"), F, F, F, F, F); };
        const auto WithoutType = [](int64 F) { return FString::Printf(TEXT("%lld:raw %lld:eps %lld:metadata"), F, F, F); };
        Test.TestEqual(TEXT("frame 1 (no id pass) and frames 3 and 4 (another size) are whole but for their material-type files"),
            FrameRecords(*Fake), FString::Join(TArray<FString>{ All(0), WithoutType(1), All(2), WithoutType(3), WithoutType(4) }, TEXT(" ")));
        Test.TestTrue(TEXT("the ids are the pass's own"), Field(*Fake, 2, TEXT("type")).Num() == W * H
            && Field(*Fake, 2, TEXT("type"))[0] == 0.0f && Field(*Fake, 2, TEXT("type"))[2] == 2.0f);
        Test.TestEqual(TEXT("none unaccounted"), S->GetRendezvous().FramesUnaccounted(), int64(0));
        return true;
    }

    bool LandedRaster(FAutomationTestBase& Test)
    {
        FControllerFixture Fx;
        TScopedSink<FRecordingSink> Fake(TEXT("rs_test_thermal_raster"));
        UTestQueuedThermalSensor* S = Make<FMaterialKit>(Fx, { Fake.Name }, TEXT("Raster"));
        if (!Ready(Test, *S)) { return false; }
        S->Outputs.Add(Output(TEXT("measured"), EThermalOutputType::TemperatureRawEXR, EThermalDebugChannel::MeasuredTemperature));
        S->Config.bEnableMTF = true;   // reads a pixel's neighbours: by the width
        S->Config.MTFBlurSigmaPixels = 1.0f;
        S->PerformCapture(Timing(0));
        S->Queued.Land(0);
        S->ImageWidth = 2 * W;
        S->ImageHeight = 2 * H;
        S->Queued.LandedRaster = FIntPoint(W, H);
        S->PerformCapture(Timing(1));
        S->Queued.Land(1);
        S->OnRecordingSessionEnded();
        S->ImageWidth = W;
        S->ImageHeight = H;
        for (const TCHAR* Channel : { TEXT("raw_colorized"), TEXT("raw"), TEXT("measured") })
        {
            const FSensorOutputRecord* R = Find(*Fake, 1, Channel);
            if (Test.TestNotNull(FString::Printf(TEXT("frame 1's %s"), Channel), R))
            {
                Test.TestTrue(FString::Printf(TEXT("...%s is %dx%d, as landed (got %dx%d)"), Channel, W, H, R->Width, R->Height),
                    R->Width == W && R->Height == H);
            }
        }
        const TArray<float> Blurred = Field(*Fake, 1, TEXT("measured"));
        Test.TestTrue(TEXT("the detector's blur ran at the landed width: the same picture as frame 0's"),
            Blurred.Num() == W * H && Blurred == Field(*Fake, 0, TEXT("measured")) && Blurred != Field(*Fake, 1, TEXT("raw")));
        return true;
    }

    bool HeatingRateOfThePreviousFrame(FAutomationTestBase& Test)
    {
        FControllerFixture Fx;
        TScopedSink<FRecordingSink> Fake(TEXT("rs_test_thermal_heating"));
        UTestQueuedThermalSensor* S = Make<FMaterialKit>(Fx, { Fake.Name }, TEXT("Heating"));
        if (!Ready(Test, *S)) { return false; }
        ON_SCOPE_EXIT { S->Queued.HoldRelease->Open(); };
        S->Outputs = { Output(TEXT("raw"), EThermalOutputType::TemperatureRawEXR),
            Output(TEXT("rate"), EThermalOutputType::TemperatureRawEXR, EThermalDebugChannel::HeatingRate) };
        S->Queued.PixelAt = [](int64 Frame, int32 Index) { return ThermalSurfacePixel(static_cast<float>(10 + Frame * Frame + Index)); };
        S->ThermalSecondsOf = { { 0, 60.0 }, { 1, 120.0 }, { 2, 240.0 }, { 20, 600.0 }, { 21, 660.0 } };

        for (int64 Frame = 0; Frame < 3; ++Frame) { S->PerformCapture(Timing(Frame)); }
        for (int64 Frame = 0; Frame < 3; ++Frame) { S->Queued.Land(Frame); }
        S->Queued.HoldFrame = 0;
        for (int64 Frame = 3; S->Queued.Gathered.Num() < 3 && Frame < 7; ++Frame) { S->PerformCapture(Timing(Frame)); }
        Test.TestEqual(TEXT("precondition: three frames in the worker, the first held"), S->GetFramePipelineForTest().GetFrameWorkerForTest()->NumInFlight(), 3);
        S->Queued.HoldRelease->Open();
        S->GetFramePipelineForTest().FlushFrameWorker();

        const auto AllNaN = [](const TArray<float>& Rate)
        {
            return Rate.Num() == W * H && !Rate.ContainsByPredicate([](float V) { return !FMath::IsNaN(V); });
        };
        /** Frame's rate is its clean picture less Previous's, over Minutes. */
        const auto CheckRate = [&Test, &Fake](int64 Frame, int64 Previous, float Minutes)
        {
            const TArray<float> Now = Field(*Fake, Frame, TEXT("raw"));
            const TArray<float> Then = Field(*Fake, Previous, TEXT("raw"));
            const TArray<float> Rate = Field(*Fake, Frame, TEXT("rate"));
            if (!Test.TestTrue(FString::Printf(TEXT("frame %lld has its channels"), Frame),
                Now.Num() == W * H && Then.Num() == W * H && Rate.Num() == W * H)) { return; }
            int32 Wrong = 0;
            for (int32 i = 0; i < W * H; ++i) { Wrong += Rate[i] != (Now[i] - Then[i]) / Minutes ? 1 : 0; }
            Test.TestEqual(FString::Printf(TEXT("frame %lld: every pixel's rate against frame %lld over %g min (pixel 0: %g)"),
                Frame, Previous, Minutes, Rate[0]), Wrong, 0);
        };
        Test.TestTrue(TEXT("frame 0: no previous frame, no rate"), AllNaN(Field(*Fake, 0, TEXT("rate"))));
        CheckRate(1, 0, 1.0f);
        CheckRate(2, 1, 2.0f);

        static_cast<ISensorInterface*>(S)->ShutdownSensor();
        static_cast<UCameraSensorBase*>(S)->InitializeSensor();
        if (!Ready(Test, *S)) { return false; }
        S->Queued.FakeQueue.Entries.Reset();
        for (int64 Frame = 20; Frame < 22; ++Frame) { S->PerformCapture(Timing(Frame)); S->Queued.Land(Frame); }
        S->OnRecordingSessionEnded();
        Test.TestTrue(TEXT("the first frame after a new initialization: no rate"), AllNaN(Field(*Fake, 20, TEXT("rate"))));
        CheckRate(21, 20, 1.0f);
        return true;
    }

    bool NoiseStreamRunsOn(FAutomationTestBase& Test)
    {
        constexpr int32 Seed = 20407;
        FControllerFixture Fx;
        TScopedSink<FRecordingSink> Fake(TEXT("rs_test_thermal_noise"));
        UTestQueuedThermalSensor* S = Make<FMaterialKit>(Fx, { Fake.Name }, TEXT("Noise"));
        if (!Ready(Test, *S)) { return false; }
        ON_SCOPE_EXIT { S->Queued.HoldRelease->Open(); };
        S->Config.NETD_C = 0.5f;
        S->Outputs = { Output(TEXT("raw"), EThermalOutputType::TemperatureRawEXR),
            Output(TEXT("measured"), EThermalOutputType::TemperatureRawEXR, EThermalDebugChannel::MeasuredTemperature) };
        S->Queued.PixelAt = [](int64 Frame, int32 Index)
        {
            return ThermalSurfacePixel(Index == 5 ? std::numeric_limits<float>::quiet_NaN() : 10.0f + Frame + Index);   // pixel 5 draws no noise
        };
        S->SeedNoise(Seed);

        for (int64 Frame = 0; Frame < 3; ++Frame) { S->PerformCapture(Timing(Frame)); }
        for (int64 Frame = 0; Frame < 3; ++Frame) { S->Queued.Land(Frame); }
        S->Queued.HoldFrame = 0;
        for (int64 Frame = 3; S->Queued.Gathered.Num() < 3 && Frame < 7; ++Frame) { S->PerformCapture(Timing(Frame)); }
        Test.TestEqual(TEXT("precondition: three frames in the worker, the first held"), S->GetFramePipelineForTest().GetFrameWorkerForTest()->NumInFlight(), 3);
        S->Queued.HoldRelease->Open();
        S->GetFramePipelineForTest().FlushFrameWorker();
        static_cast<ISensorInterface*>(S)->ShutdownSensor();
        static_cast<UCameraSensorBase*>(S)->InitializeSensor();
        if (!Ready(Test, *S)) { return false; }
        S->Queued.FakeQueue.Entries.Reset();
        S->PerformCapture(Timing(20));
        S->Queued.Land(20);
        S->OnRecordingSessionEnded();

        FThermalDetectorStack Stack;
        Stack.NETD_C = 0.5f;
        FRandomStream Stream(Seed);
        for (const int64 Frame : { 0, 1, 2, 20 })
        {
            TArray<float> Want = Field(*Fake, Frame, TEXT("raw"));
            const TArray<float> Got = Field(*Fake, Frame, TEXT("measured"));
            if (!Test.TestTrue(FString::Printf(TEXT("frame %lld has its channels"), Frame), Want.Num() == W * H && Got.Num() == W * H)) { return false; }
            const TArray<float> Clean = Want;
            TArray<bool> Valid;
            for (const float V : Want) { Valid.Add(!FMath::IsNaN(V)); }
            Test.TestTrue(FString::Printf(TEXT("precondition: frame %lld has one pixel without data"), Frame), !Valid[5] && Valid[4]);
            Stack.ApplyImage(Want, Valid, W, H, Stream);
            Test.TestTrue(FString::Printf(TEXT("frame %lld: the measured channel is one stream's noise on the clean one, bit for bit"), Frame),
                FMemory::Memcmp(Want.GetData(), Got.GetData(), Want.Num() * sizeof(float)) == 0);
            Test.TestTrue(FString::Printf(TEXT("frame %lld: ...and there is noise"), Frame), Got[0] != Clean[0]);
        }
        return true;
    }

    /** Keeps the last log line that contains a text. */
    struct FLastLine final : public FOutputDevice
    {
        explicit FLastLine(const TCHAR* InNeedle) : Needle(InNeedle) { GLog->AddOutputDevice(this); }
        virtual ~FLastLine() override { GLog->RemoveOutputDevice(this); }
        virtual bool CanBeUsedOnMultipleThreads() const override { return true; }
        virtual void Serialize(const TCHAR* V, ELogVerbosity::Type, const FName&) override
        {
            if (FCString::Strstr(V, Needle)) { FScopeLock Guard(&Lock); Line = V; }
        }
        FString Get() { FScopeLock Guard(&Lock); return Line; }

    private:
        const TCHAR* Needle;
        FCriticalSection Lock;
        FString Line;
    };

    bool StageTimesOffTheGameThread(FAutomationTestBase& Test)
    {
        IConsoleVariable* Report = IConsoleManager::Get().FindConsoleVariable(TEXT("rs.Thermal.StageTiming"));
        if (!Test.TestNotNull(TEXT("rs.Thermal.StageTiming"), Report)) { return false; }
        const int32 Was = Report->GetInt();
        Report->Set(1, ECVF_SetByCode);
        ON_SCOPE_EXIT { Report->Set(Was, ECVF_SetByCode); };
        FControllerFixture Fx;
        TScopedSink<FRecordingSink> Fake(TEXT("rs_test_thermal_stages"));
        constexpr int32 Side = 512;   // large enough that each stage takes a time the line's three decimals show
        UTestQueuedThermalSensor* S = Make<FMaterialKit>(Fx, { Fake.Name }, TEXT("Stages"), ESensorControlMode::Manual, /*bLiveView*/ true, Side, Side);
        if (!Ready(Test, *S)) { return false; }
        S->Config.MaxDisplayTemp_C = 60.0f;
        S->PerformCapture(Timing(0));
        S->Queued.Land(0);
        S->PerformCapture(Timing(1));   // gathers frame 0
        if (!Test.TestTrue(TEXT("precondition: the frame finished computing"), WaitComputed(*S))) { return false; }
        FLastLine Said(TEXT("ThermalStageTiming:"));
        S->PerformCapture(Timing(2));   // delivers it
        GLog->Flush();
        const FString Line = Said.Get();

        const auto Value = [&Line](const FString& Key) { double V = -999.0; FParse::Value(*Line, *(Key + TEXT("=")), V); return V; };
        TArray<FString> Off;
        FString OffText;
        FParse::Value(*Line, TEXT("off_game_thread="), OffText, /*bShouldStopOnSeparator*/ false);
        Test.TestEqual(TEXT("the stages named as off the game thread"), OffText, FString(TEXT("decode,temp_field,range,out_raw,out_png,visualization")));
        OffText.ParseIntoArray(Off, TEXT(","));
        double OnGameThread = 0.0, OnWorker = 0.0;
        for (int32 i = 0; i < static_cast<int32>(RS::Thermal::EStage::Num); ++i)
        {
            const FString Stage = RS::Thermal::StageName(static_cast<RS::Thermal::EStage>(i));
            (Off.Contains(Stage) ? OnWorker : OnGameThread) += Value(Stage);
        }
        Test.TestTrue(FString::Printf(TEXT("the delivered frame's worker stages have times (%s)"), *Line),
            Value(TEXT("exported")) == 1.0 && Value(TEXT("decode")) > 0.0 && Value(TEXT("temp_field")) > 0.0 && Value(TEXT("range")) > 0.0
            && Value(TEXT("out_raw")) > 0.0 && Value(TEXT("out_png")) > 0.0 && OnWorker > 0.1);
        Test.TestEqual(TEXT("`other` is the total less the game-thread stages alone"), Value(TEXT("other")), Value(TEXT("total")) - OnGameThread, 0.02);
        return true;
    }
}

// ----------------------------------------------------------------------------

#define RS_THERMAL_WORKER_TEST(Mode, Leaf, Run) \
    IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSThermalOnWorker##Mode##Leaf##Test, "RealisticSensors.Thermal.OnWorker." #Mode "." #Leaf, ThermalOnWorker::TestFlags) \
    bool FRSThermalOnWorker##Mode##Leaf##Test::RunTest(const FString& Parameters) { return ThermalOnWorker::WithoutClimate(*this, &ThermalOnWorker::Run); }

/** One shared check in both source modes: RealisticSensors.Thermal.OnWorker.Material.<Leaf> and .Stencil.<Leaf>. */
#define RS_THERMAL_WORKER_TEST_SHARED(Leaf) \
    RS_THERMAL_WORKER_TEST(Material, Leaf, Leaf<ThermalOnWorker::FMaterialKit>) \
    RS_THERMAL_WORKER_TEST(Stencil, Leaf, Leaf<ThermalOnWorker::FStencilKit>)

RS_THERMAL_WORKER_TEST_SHARED(DeliveredInOrder)
RS_THERMAL_WORKER_TEST_SHARED(SynchronousDeliversInside)
RS_THERMAL_WORKER_TEST_SHARED(SessionEndDeliversEverything)
RS_THERMAL_WORKER_TEST_SHARED(FullWorkerLosesNothing)
RS_THERMAL_WORKER_TEST_SHARED(DropReleasesTheCopy)
RS_THERMAL_WORKER_TEST_SHARED(NoCopyIsLost)
RS_THERMAL_WORKER_TEST_SHARED(LiveViewSamePixels)
RS_THERMAL_WORKER_TEST_SHARED(UnderPoisonedRecycler)
RS_THERMAL_WORKER_TEST(Material, SettingsAreTheCaptures, SettingsAreTheCaptures)
RS_THERMAL_WORKER_TEST(Material, MissingIdPassLeavesOnlyMaterialTypeOut, MissingIdPassLeavesOnlyMaterialTypeOut)
RS_THERMAL_WORKER_TEST(Material, LandedRaster, LandedRaster)
RS_THERMAL_WORKER_TEST(Material, HeatingRateOfThePreviousFrame, HeatingRateOfThePreviousFrame)
RS_THERMAL_WORKER_TEST(Material, NoiseStreamRunsOn, NoiseStreamRunsOn)
RS_THERMAL_WORKER_TEST(Material, StageTimesOffTheGameThread, StageTimesOffTheGameThread)

#undef RS_THERMAL_WORKER_TEST_SHARED
#undef RS_THERMAL_WORKER_TEST

#endif // WITH_DEV_AUTOMATION_TESTS
