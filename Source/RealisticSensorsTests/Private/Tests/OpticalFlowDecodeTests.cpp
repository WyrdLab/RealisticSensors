// OpticalFlowDecodeTests.cpp — the units and signs of the optical-flow sensor's output.
//
// PURPOSE
// The sensor documents its output as PIXEL displacement, and writes Middlebury `.flo`, whose
// convention is +x right, +y down. What it wrote was the engine's screen-space velocity times the
// image size: that velocity spans 2 units across the image with +y UP, so every value was twice
// the displacement with y inverted (measured with a pure camera rotation, whose displacement at
// the image centre is f * tan(angle) whatever the scene: a 7.44 px step read -14.90 / +14.81).
// And Config.MaxFlow, documented as the largest encodable flow as a fraction of the image, cut
// the flow at half of that on one side and not at all on the other.
//
//   OpticalFlow.Decode.PixelsNowMinusPreviousYDown   an engine velocity through the material's
//                                                    formula with the scale C++ pushes, decoded:
//                                                    pixels moved, +x right, +y down
//   OpticalFlow.Decode.HandBuiltPixels               encoded values written out here -> pixels;
//                                                    a pixel at rest is +0, not -0
//   OpticalFlow.Decode.ClampsAtMaxFlow               the ends of the encoding, and anything past
//                                                    them, are MaxFlow x the image size
//   OpticalFlow.Decode.NaNStaysNaN                   a NaN in the readback is a NaN in the flow,
//                                                    not a saturated value; an infinity is the limit
//   OpticalFlow.MaxFlow.UnusableIsTheDefault         zero, negative, NaN and infinite MaxFlow are
//                                                    not limits: the default is used
//   OpticalFlow.MaxFlow.DecodeUsesWhatWasPushed      the decode uses the MaxFlow whose scale the
//                                                    material got at init, not the live property;
//                                                    a re-init takes the new value; an unusable one
//                                                    is an Error and the default
//   OpticalFlow.MaxFlow.RedundantInitChangesNothing  InitializeSensor on a sensor that is already
//                                                    initialized (the base returns early; any
//                                                    caller may call it again) takes no new
//                                                    MaxFlow and makes no new material
//   OpticalFlow.Config.SaysUnitsAndLimit             sensor_config.json names the convention of the
//                                                    flow files and the limit as a fraction of the
//                                                    image (a capture without the field is older:
//                                                    twice the displacement, y up)
//
// WHERE THE EXPECTED VALUES COME FROM
// From the definition, not from the decoder: flow = (pixel now) - (pixel in the previous frame)
// of one scene point. The engine's velocity is the same difference in clip space — x right, y
// UP, the image 2 units wide and 2 high — so a move of (px, py) pixels (py down) on a W x H
// image is the velocity (2 px / W, -2 py / H). The material (M_OpticalFlow, not edited by the
// sensor) writes velocity / MaxFlowScale + 0.5. Every number below is exact in float32.
//
// No renderer: the decode is a static function, and the two tests that need a sensor initialise
// one in a transient world (-nullrhi).
// NOTE: what the material really writes is not tested here — MaterialEncode below is this file's
// copy of its graph. The testbed's stages/scripts/verify_optical_flow.py holds that, on a rendered capture.
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi \
//     -ExecCmds="Automation RunTests RealisticSensors.OpticalFlow; Quit"

#include "Misc/AutomationTest.h"
#include "../TestWorldHelpers.h"
#include "../TestSinkFakes.h"
#include "../TestPolledSensors.h"
#include "CameraSensors/OpticalFlowSensor.h"
#include "Core/SensorMetadata.h"
#include "Dom/JsonObject.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"

#include <limits>

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    struct FFlowCase
    {
        const TCHAR* What;
        float R;
        float G;
        float Dx;
        float Dy;
    };

    /** M_OpticalFlow's graph: SceneTexture:Velocity.rg / MaxFlowScale + 0.5. */
    FLinearColor MaterialEncode(float VelocityX, float VelocityY, float MaxFlowScale)
    {
        return FLinearColor(VelocityX / MaxFlowScale + 0.5f, VelocityY / MaxFlowScale + 0.5f, 0.0f, 1.0f);
    }

    /** Decode the cases as one Width x Height image (the pixel count is not checked by the decode). */
    void TestDecode(FAutomationTestBase& Test, const TArray<FFlowCase>& Cases, int32 Width, int32 Height, float MaxFlow)
    {
        TArray<FLinearColor> Encoded;
        for (const FFlowCase& Case : Cases)
        {
            Encoded.Add(FLinearColor(Case.R, Case.G, 0.0f, 1.0f));
        }

        TArray<float> Dx, Dy;
        UOpticalFlowSensor::DecodeFlowPixels(Encoded, Width, Height, MaxFlow, Dx, Dy);
        if (!Test.TestEqual(TEXT("one dx per pixel"), Dx.Num(), Cases.Num())
            || !Test.TestEqual(TEXT("one dy per pixel"), Dy.Num(), Cases.Num()))
        {
            return;
        }
        for (int32 i = 0; i < Cases.Num(); ++i)
        {
            if (Dx[i] != Cases[i].Dx || Dy[i] != Cases[i].Dy)
            {
                Test.AddError(FString::Printf(TEXT("%s (%dx%d, MaxFlow %g, encoded %g, %g): decoded (%g, %g) px, expected (%g, %g)"),
                    Cases[i].What, Width, Height, MaxFlow, Cases[i].R, Cases[i].G, Dx[i], Dy[i], Cases[i].Dx, Cases[i].Dy));
            }
        }
    }
}

// ----------------------------------------------------------------------------
// Velocity -> material -> decode
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSFlowDecodeConventionTest, "RealisticSensors.OpticalFlow.Decode.PixelsNowMinusPreviousYDown", TestFlags)

bool FRSFlowDecodeConventionTest::RunTest(const FString& Parameters)
{
    // 8 x 4 pixels: a clip unit is 4 px across and 2 px down, so a factor or an axis mix-up shows.
    const int32 Width = 8;
    const int32 Height = 4;

    // MaxFlow 0.5 is half the image: one clip unit. The material must put it at the end of the
    // encoding, 0.5 above the bias: MaxFlowScale 2. (A quarter of the image: MaxFlowScale 1.)
    TestEqual(TEXT("MaxFlowScale pushed for MaxFlow 0.5"), UOpticalFlowSensor::MaterialScaleForMaxFlow(0.5f), 2.0f);
    TestEqual(TEXT("MaxFlowScale pushed for MaxFlow 0.25"), UOpticalFlowSensor::MaterialScaleForMaxFlow(0.25f), 1.0f);

    for (const float MaxFlow : { 0.5f, 0.25f })
    {
        const float Scale = UOpticalFlowSensor::MaterialScaleForMaxFlow(MaxFlow);
        const FLinearColor Rest = MaterialEncode(0.0f, 0.0f, Scale);
        // 1 px right and 1 px DOWN: velocity (2 * 1 / 8, -2 * 1 / 4).
        const FLinearColor RightDown = MaterialEncode(0.25f, -0.5f, Scale);
        // 1.5 px left and 0.5 px UP: velocity (-2 * 1.5 / 8, 2 * 0.5 / 4).
        const FLinearColor LeftUp = MaterialEncode(-0.375f, 0.25f, Scale);
        TestDecode(*this, {
            { TEXT("at rest"),                    Rest.R,      Rest.G,       0.0f,  0.0f },
            { TEXT("1 px right, 1 px down"),      RightDown.R, RightDown.G,  1.0f,  1.0f },
            { TEXT("1.5 px left, 0.5 px up"),     LeftUp.R,    LeftUp.G,    -1.5f, -0.5f },
        }, Width, Height, MaxFlow);
    }
    return true;
}

// ----------------------------------------------------------------------------
// Encoded pixels written out by hand
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSFlowDecodeHandBuiltTest, "RealisticSensors.OpticalFlow.Decode.HandBuiltPixels", TestFlags)

bool FRSFlowDecodeHandBuiltTest::RunTest(const FString& Parameters)
{
    // MaxFlow 0.5 on 8 x 4: R 0..1 is -4..+4 px (left..right), G 0..1 is +2..-2 px (G grows UP,
    // the engine's y; the output's y grows down).
    TestDecode(*this, {
        { TEXT("the bias"),                     0.5f,   0.5f,    0.0f,  0.0f },
        { TEXT("R an eighth above the bias"),   0.625f, 0.5f,    1.0f,  0.0f },
        { TEXT("G a quarter above the bias"),   0.5f,   0.75f,   0.0f, -1.0f },
        { TEXT("R and G below the bias"),       0.25f,  0.375f, -2.0f,  0.5f },
    }, 8, 4, 0.5f);

    // A static frame is all +0.0: the bytes of a `.flo` or EXR of zeros, not of -0.0.
    TArray<float> Dx, Dy;
    UOpticalFlowSensor::DecodeFlowPixels({ FLinearColor(0.5f, 0.5f, 0.0f, 1.0f) }, 8, 4, 0.5f, Dx, Dy);
    if (TestEqual(TEXT("one pixel decoded"), Dx.Num() + Dy.Num(), 2))
    {
        TestFalse(TEXT("dx of a pixel at rest is -0.0"), FMath::IsNegativeOrNegativeZero(Dx[0]));
        TestFalse(TEXT("dy of a pixel at rest is -0.0"), FMath::IsNegativeOrNegativeZero(Dy[0]));
    }
    return true;
}

// ----------------------------------------------------------------------------
// The clamp
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSFlowDecodeClampTest, "RealisticSensors.OpticalFlow.Decode.ClampsAtMaxFlow", TestFlags)

bool FRSFlowDecodeClampTest::RunTest(const FString& Parameters)
{
    // MaxFlow x the image size in each axis: half of 8 x 4 is (4, 2) px, a quarter is (2, 1).
    // The capture cuts the encoded value at 0 and NOT at 1 (measured: a rotation past MaxFlow
    // read exactly the limit one way and four times it the other), so values past 1 arrive.
    TestDecode(*this, {
        { TEXT("the ends: right, down"),        1.0f,   0.0f,    4.0f,  2.0f },
        { TEXT("the ends: left, up"),           0.0f,   1.0f,   -4.0f, -2.0f },
        { TEXT("past the ends: right, down"),   1.75f, -0.25f,   4.0f,  2.0f },
        { TEXT("past the ends: left, up"),     -3.0f,   9.0f,   -4.0f, -2.0f },
    }, 8, 4, 0.5f);
    TestDecode(*this, {
        { TEXT("the ends: right, down"),        1.0f,   0.0f,    2.0f,  1.0f },
        { TEXT("past the ends: left, up"),     -1.0f,   2.5f,   -2.0f, -1.0f },
    }, 8, 4, 0.25f);
    return true;
}

// ----------------------------------------------------------------------------
// A NaN is not a flow
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSFlowDecodeNaNTest, "RealisticSensors.OpticalFlow.Decode.NaNStaysNaN", TestFlags)

bool FRSFlowDecodeNaNTest::RunTest(const FString& Parameters)
{
    const float NaN = std::numeric_limits<float>::quiet_NaN();
    const float Inf = std::numeric_limits<float>::infinity();

    TArray<float> Dx, Dy;
    UOpticalFlowSensor::DecodeFlowPixels({
        FLinearColor(NaN, 0.625f, 0.0f, 1.0f),      // x unknown, y half a pixel up
        FLinearColor(0.625f, NaN, 0.0f, 1.0f),      // x one pixel right, y unknown
        FLinearColor(Inf, -Inf, 0.0f, 1.0f),        // past both ends: the limits
    }, 8, 4, 0.5f, Dx, Dy);
    if (!TestEqual(TEXT("three pixels decoded"), Dx.Num() + Dy.Num(), 6))
    {
        return false;
    }
    // A clamp that returned a bound for a NaN wrote +4 px here: a saturated flow, as data.
    TestTrue(TEXT("a NaN in R is a NaN dx"), FMath::IsNaN(Dx[0]));
    TestEqual(TEXT("... and the pixel's dy is its own"), Dy[0], -0.5f);
    TestEqual(TEXT("a NaN in G leaves the pixel's dx its own"), Dx[1], 1.0f);
    TestTrue(TEXT("... and is a NaN dy"), FMath::IsNaN(Dy[1]));
    TestEqual(TEXT("+infinity in R is the limit"), Dx[2], 4.0f);
    TestEqual(TEXT("-infinity in G is the limit"), Dy[2], 2.0f);
    return true;
}

// ----------------------------------------------------------------------------
// MaxFlow: what is usable, and which value the decode uses
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSFlowMaxFlowSanitizeTest, "RealisticSensors.OpticalFlow.MaxFlow.UnusableIsTheDefault", TestFlags)

bool FRSFlowMaxFlowSanitizeTest::RunTest(const FString& Parameters)
{
    const float Default = FOpticalFlowConfig().MaxFlow;
    TestEqual(TEXT("the default MaxFlow is half the image"), Default, 0.5f);

    for (const float Usable : { 0.01f, 0.25f, 0.5f, 1.0f, 2.0f })
    {
        bool bUsable = false;
        TestEqual(FString::Printf(TEXT("MaxFlow %g is kept"), Usable), UOpticalFlowSensor::SanitizeMaxFlow(Usable, bUsable), Usable);
        TestTrue(FString::Printf(TEXT("MaxFlow %g is usable"), Usable), bUsable);
    }
    for (const float Unusable : { 0.0f, -0.5f, std::numeric_limits<float>::quiet_NaN(),
                                  std::numeric_limits<float>::infinity(), -std::numeric_limits<float>::infinity() })
    {
        bool bUsable = true;
        TestEqual(FString::Printf(TEXT("MaxFlow %g becomes the default"), Unusable), UOpticalFlowSensor::SanitizeMaxFlow(Unusable, bUsable), Default);
        TestFalse(FString::Printf(TEXT("MaxFlow %g is reported unusable"), Unusable), bUsable);
    }
    return true;
}

namespace
{
    template <typename T = UOpticalFlowSensor>
    T* MakeFlowSensor(RealisticSensorsTests::FControllerFixture& Fx)
    {
        T* S = NewObject<T>(Fx.HostActor);
        S->GetCommonSettings().ControlMode = ESensorControlMode::Manual;
        S->GetCommonSettings().bExportConfigMetadata = false;
        S->GetCommonSettings().bExportFrameMetadata = false;
        S->bUsingLumen = false;
        S->ImageWidth = 8;
        S->ImageHeight = 4;
        return S;
    }

    /** optical_flow_config of the sensor_config.json the sensor writes, parsed back from its text. */
    TSharedPtr<FJsonObject> FlowConfigOf(const UCameraSensorBase& Sensor)
    {
        FSensorMetadataBuilder Builder;
        Sensor.PopulateConfigMetadata(Builder);
        TSharedPtr<FJsonObject> Root;
        FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Builder.ToJSON()), Root);
        const TSharedPtr<FJsonObject>* Flow = nullptr;
        return (Root.IsValid() && Root->TryGetObjectField(TEXT("optical_flow_config"), Flow)) ? *Flow : nullptr;
    }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSFlowDecodeUsesPushedScaleTest, "RealisticSensors.OpticalFlow.MaxFlow.DecodeUsesWhatWasPushed", TestFlags)

bool FRSFlowDecodeUsesPushedScaleTest::RunTest(const FString& Parameters)
{
    // The two unusable values below: one Error each, naming the value.
    AddExpectedErrorPlain(TEXT("is not a positive finite fraction of the image"), EAutomationExpectedErrorFlags::Contains, 2);

    RealisticSensorsTests::FControllerFixture Fx;
    UTestPolledFlowSensor* S = MakeFlowSensor<UTestPolledFlowSensor>(Fx);
    Fx.HostActor->AddInstanceComponent(S);
    S->RegisterComponent();

    // The end of the encoding in x, the other end in y: +MaxFlow x (8, 4) px. Every pixel of a frame that lands; the
    // flow it is written with is pixel 0 of its raw EXR record.
    RealisticSensorsTests::TScopedSink<RealisticSensorsTests::FRecordingSink> Fake(TEXT("rs_test_flow_pushed_scale"));
    S->GetCommonSettings().Sinks = { Fake.Name };
    S->Outputs = { FOpticalFlowOutputConfig(true, TEXT("raw"), EOpticalFlowOutputType::FlowRawEXR) };
    int64 NextFrame = 0;
    auto FlowWritten = [S, &Fake, &NextFrame]()
    {
        FReadbackFrame Tick;
        Tick.Frame = NextFrame++;
        Tick.TimingInfo = FSensorTimingInfo::AtCapture(Tick.Frame, 1.0 + 0.1 * Tick.Frame, INDEX_NONE);
        Tick.TimingInfo.CameraIntrinsics = S->DescribeCamera();
        S->Landed.Frame = Tick.Frame;
        S->Landed.Timing = Tick.TimingInfo;
        S->Landed.Pixels.Init(FLinearColor(1.0f, 0.0f, 0.0f, 1.0f), S->ImageWidth * S->ImageHeight);
        Fake->Records.Reset();
        RealisticSensorsTests::ExportThroughFrameWorker(*S, Tick);
        const bool bRaw = Fake->Records.Num() == 1 && Fake->Records[0].GetKind() == ESensorRecordKind::HdrImage;
        const FLinearColor Px = bRaw ? Fake->Records[0].Payload->GetHdr()[0] : FLinearColor(-999.0f, -999.0f, 0.0f);
        return FVector2f(Px.R, Px.G);
    };
    auto ScalePushed = [S]() { return S->FlowMID ? S->FlowMID->K2_GetScalarParameterValue(TEXT("MaxFlowScale")) : -1.0f; };

    // --- a quarter of the image ---
    S->Config.MaxFlow = 0.25f;
    S->InitializeSensor();
    FVector2f Written;
    if (!TestNotNull(TEXT("the flow material instance exists after init"), S->FlowMID.Get()))
    {
        return false;
    }
    TestEqual(TEXT("init at 0.25: the material's MaxFlowScale"), ScalePushed(), 1.0f);
    Written = FlowWritten();
    TestEqual(TEXT("init at 0.25: dx at the end of the encoding"), Written.X, 2.0f);
    TestEqual(TEXT("init at 0.25: dy at the end of the encoding"), Written.Y, 1.0f);

    // --- the property changed mid-session: the material still has the old scale, so the decode
    //     must too (it read the live value: 4x the true flow here, with nothing said) ---
    S->Config.MaxFlow = 1.0f;
    TestEqual(TEXT("a changed property is not pushed until the next init"), ScalePushed(), 1.0f);
    Written = FlowWritten();
    TestEqual(TEXT("changed mid-session: dx is still decoded with what the material has"), Written.X, 2.0f);
    TestEqual(TEXT("changed mid-session: dy is still decoded with what the material has"), Written.Y, 1.0f);
    const TSharedPtr<FJsonObject> MidSession = FlowConfigOf(*S);
    TestEqual(TEXT("changed mid-session: the config states what the material has"),
        MidSession.IsValid() ? MidSession->GetNumberField(TEXT("max_flow_fraction_of_image")) : -1.0, 0.25);

    // --- the next init takes it: material and decode move together ---
    S->ShutdownSensor();
    S->InitializeSensor();
    TestEqual(TEXT("re-init at 1.0: the material's MaxFlowScale"), ScalePushed(), 4.0f);
    Written = FlowWritten();
    TestEqual(TEXT("re-init at 1.0: dx at the end of the encoding"), Written.X, 8.0f);
    TestEqual(TEXT("re-init at 1.0: dy at the end of the encoding"), Written.Y, 4.0f);

    // --- unusable values (the RPC config does not apply ClampMin): an Error, and the default ---
    for (const float Unusable : { 0.0f, std::numeric_limits<float>::quiet_NaN() })
    {
        S->ShutdownSensor();
        S->Config.MaxFlow = Unusable;
        S->InitializeSensor();
        TestEqual(FString::Printf(TEXT("init at %g: the material's MaxFlowScale is the default's"), Unusable), ScalePushed(), 2.0f);
        Written = FlowWritten();
        TestEqual(FString::Printf(TEXT("init at %g: dx is decoded with the default"), Unusable), Written.X, 4.0f);
        TestEqual(FString::Printf(TEXT("init at %g: dy is decoded with the default"), Unusable), Written.Y, 2.0f);
    }
    S->ShutdownSensor();
    return true;
}

// ----------------------------------------------------------------------------
// A redundant InitializeSensor is not an initialisation
// ----------------------------------------------------------------------------
//
// UCameraSensorBase::InitializeSensor returns at once for a sensor that is already initialized,
// and callers rely on that (it is public: a caller that cannot tell whether a session has
// initialized the sensor already may call it again). The override snapshotted MaxFlow and made a new material instance
// BEFORE asking: the scale moved mid-session while the sensor_config.json on disk — which that
// call does not rewrite — kept the old limit. Through the public surface only: the base's
// InitializeSensor, the material in the post-process chain, and the config the sensor writes.

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSFlowRedundantInitTest, "RealisticSensors.OpticalFlow.MaxFlow.RedundantInitChangesNothing", TestFlags)

bool FRSFlowRedundantInitTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UOpticalFlowSensor* S = MakeFlowSensor(Fx);
    Fx.HostActor->AddInstanceComponent(S);
    S->RegisterComponent();
    UCameraSensorBase* Base = S;   // InitializeSensor / ShutdownSensor are public on the base

    auto Material = [S]() -> UMaterialInstanceDynamic*
    {
        const TArray<FWeightedBlendable>& Chain = S->PostProcessSettings.WeightedBlendables.Array;
        return Chain.Num() == 1 ? Cast<UMaterialInstanceDynamic>(Chain[0].Object) : nullptr;
    };
    auto LimitInConfig = [S]()
    {
        const TSharedPtr<FJsonObject> Flow = FlowConfigOf(*S);
        return Flow.IsValid() ? Flow->GetNumberField(TEXT("max_flow_fraction_of_image")) : -1.0;
    };

    S->Config.MaxFlow = 0.25f;
    Base->InitializeSensor();
    UMaterialInstanceDynamic* const First = Material();
    if (!TestNotNull(TEXT("init: one flow material instance in the post-process chain"), First))
    {
        return false;
    }
    TestEqual(TEXT("init at 0.25: the material's MaxFlowScale"), First->K2_GetScalarParameterValue(TEXT("MaxFlowScale")), 1.0f);
    S->FramesExported = 7;   // as a session leaves it

    // The property changes, and something calls InitializeSensor again without a shutdown.
    S->Config.MaxFlow = 1.0f;
    Base->InitializeSensor();
    TestTrue(TEXT("still initialized"), S->IsInitialized());
    TestTrue(TEXT("a redundant init makes no new material instance"), Material() == First);
    TestEqual(TEXT("a redundant init leaves the material's MaxFlowScale"),
        Material() ? Material()->K2_GetScalarParameterValue(TEXT("MaxFlowScale")) : -1.0f, 1.0f);
    TestEqual(TEXT("a redundant init leaves the limit the config states"), LimitInConfig(), 0.25);
    TestEqual(TEXT("a redundant init does not restart the frame count"), S->FramesExported, static_cast<int64>(7));

    // A real initialisation (after a shutdown) does take the new value.
    Base->ShutdownSensor();
    Base->InitializeSensor();
    TestTrue(TEXT("a real init makes its material instance"), Material() != nullptr && Material() != First);
    TestEqual(TEXT("a real init pushes the new MaxFlowScale"),
        Material() ? Material()->K2_GetScalarParameterValue(TEXT("MaxFlowScale")) : -1.0f, 4.0f);
    TestEqual(TEXT("a real init states the new limit"), LimitInConfig(), 1.0);
    TestEqual(TEXT("a real init restarts the frame count"), S->FramesExported, static_cast<int64>(0));
    Base->ShutdownSensor();
    return true;
}

// ----------------------------------------------------------------------------
// sensor_config.json says what the files hold
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSFlowConfigUnitsTest, "RealisticSensors.OpticalFlow.Config.SaysUnitsAndLimit", TestFlags)

bool FRSFlowConfigUnitsTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    UOpticalFlowSensor* S = MakeFlowSensor(Fx);

    const TSharedPtr<FJsonObject> Default = FlowConfigOf(*S);
    if (!TestTrue(TEXT("the config has an optical_flow_config object"), Default.IsValid()))
    {
        return false;
    }
    // The string is written out here: a reader keys on it, so renaming it is a format change.
    FString Convention;
    TestTrue(TEXT("flow_convention is written"), Default->TryGetStringField(TEXT("flow_convention"), Convention));
    TestEqual(TEXT("flow_convention"), Convention, FString(TEXT("px_now_minus_previous_x_right_y_down")));
    TestEqual(TEXT("the limit, as a fraction of the image (default)"),
        Default->GetNumberField(TEXT("max_flow_fraction_of_image")), 0.5);
    TestFalse(TEXT("max_flow_uv is gone (renamed, not aliased)"), Default->HasField(TEXT("max_flow_uv")));

    S->Config.MaxFlow = 1.0f;
    const TSharedPtr<FJsonObject> Whole = FlowConfigOf(*S);
    TestEqual(TEXT("the limit follows Config.MaxFlow before init"),
        Whole.IsValid() ? Whole->GetNumberField(TEXT("max_flow_fraction_of_image")) : -1.0, 1.0);

    S->Config.MaxFlow = -1.0f;
    const TSharedPtr<FJsonObject> Unusable = FlowConfigOf(*S);
    TestEqual(TEXT("an unusable MaxFlow is written as the default the sensor will use"),
        Unusable.IsValid() ? Unusable->GetNumberField(TEXT("max_flow_fraction_of_image")) : -1.0, 0.5);
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
