// One thermal frame made and delivered by a test, without a capture or a readback: the capture-time copy the sensor
// makes now, pixels the test made up (RGBA32f, so exact), RS::Thermal::ComputeFrame run on the calling thread, and the
// delivery the frame worker's frames get.
#pragma once

#include "CoreMinimal.h"
#include "CameraSensors/Segmentation/Thermal/ThermalFrameCompute.h"
#include "TestCameraSensor.h"
#include "TestPolledSensors.h"
#include "TestSinkFakes.h"
#include "Dom/JsonObject.h"
#include "Misc/Paths.h"
#include "Policies/CondensedJsonPrintPolicy.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"

namespace RealisticSensorsTests
{
    /** One material-pass pixel (Thermal/ThermalPixelDecode.h): a surface.
     *  @param T_C  Surface temperature, deg C; NaN = no thermal data at this pixel. */
    inline FLinearColor ThermalSurfacePixel(float T_C, float Eps = 1.0f, float SkyView = 1.0f)
    {
        return FLinearColor(Eps, FMath::Abs(T_C), T_C < 0.0f ? SkyView + 2.0f : SkyView, 1.0f);
    }

    /** One that mirrors, as RsThermalEncodeMirrorPixel writes it (RealisticSensors.Thermal.PixelDecode.Mirror holds the shader's text
     *  to this).
     *  @param Place  The reflected radiance's place, linear in radiance.
     *  @param Knee   Where the stored one bends; 1: nowhere. */
    inline FLinearColor ThermalMirrorPixel(float T_C, float Eps, float Place, float Knee = 1.0f)
    {
        constexpr float Step = 0.0009765625f, FineShare = 0.625f;
        float Stored = Place;
        if (Knee > 0.0f && Knee < 1.0f)
        {
            Stored = Place <= Knee ? Place * FineShare / Knee : FineShare + (Place - Knee) * (1.0f - FineShare) / (1.0f - Knee);
        }
        const float X = FMath::Clamp(Stored, Step, 1.0f - Step);
        return FLinearColor(Eps, FMath::Abs(T_C), T_C < 0.0f ? 8.0f + 8.0f * X : 4.0f + 4.0f * X, 1.0f);
    }

    /** The input of TimingInfo's frame as Sensor would hand it over now: its copy (MakeOwnCopy), Pixels at Width x Height
     *  landed as they are, a memory of its own (no previous frame), no id pass, no live view. */
    inline RS::Thermal::FFrameInput MakeThermalFrame(UTestQueuedThermalSensor& Sensor, const FSensorTimingInfo& TimingInfo,
        const TArray<FLinearColor>& Pixels, int32 Width, int32 Height)
    {
        RS::Thermal::FFrameInput In;
        In.Timing = TimingInfo;
        In.Settings = Sensor.MakeOwnCopy(TimingInfo);
        In.Pixels = MakeHdr32ReadbackFrame(Pixels, Width, Height);
        In.Memory = MakeShared<RS::Thermal::FFrameMemory, ESPMode::ThreadSafe>();
        return In;
    }

    /** Compute In and deliver it as Sensor's frame. @return Whether it was delivered. */
    inline bool DeliverThermalFrame(UTestQueuedThermalSensor& Sensor, RS::Thermal::FFrameInput&& In)
    {
        const int64 Frame = In.Timing.FrameNumber;
        return DeliverAsCapturedFrame(Sensor, Frame, RS::Thermal::ComputeFrame(MoveTemp(In)));
    }

    /** The frame metadata Sensor writes for a one-pixel material-mode frame with TimingInfo, as JSON text without white
     *  space (the record's own is laid out for reading).
     *  @param Edit  Changes the frame's capture-time copy before it is computed.
     *  @return "" when none was written. */
    inline FString DeliveredThermalMetadata(UTestQueuedThermalSensor& Sensor, const FSensorTimingInfo& TimingInfo,
        TFunctionRef<void(FThermalFrameSettings&)> Edit = [](FThermalFrameSettings&) {})
    {
        TScopedSink<FRecordingSink> Fake(TEXT("rs_test_thermal_metadata"));
        Sensor.Config.SourceMode = EThermalSourceMode::Material;
        FSensorCommonSettings& Common = Sensor.GetCommonSettings();
        Common.ControlMode = ESensorControlMode::Manual;
        Common.Sinks = { Fake.Name };
        Common.OutputPath = FPaths::ProjectSavedDir() / TEXT("RealisticSensorsTests") / TEXT("ThermalMetadata");
        Common.bExportFrameMetadata = true;
        Common.MetadataSubfolder = TEXT("metadata");
        RS::Thermal::FFrameInput In = MakeThermalFrame(Sensor, TimingInfo, { ThermalSurfacePixel(20.0f) }, 1, 1);
        Edit(In.Settings);
        DeliverThermalFrame(Sensor, MoveTemp(In));
        const FSensorOutputRecord* Meta = Fake->Records.FindByPredicate([](const FSensorOutputRecord& R) { return R.Channel == TEXT("metadata"); });
        TSharedPtr<FJsonObject> Json;
        if (!Meta || !FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Meta->Payload->GetText()), Json) || !Json) { return FString(); }
        FString Out;
        FJsonSerializer::Serialize(Json.ToSharedRef(), TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&Out));
        return Out;
    }
}
