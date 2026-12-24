// SegmentationPixelResolveTests.cpp — the segmentation sensor's per-pixel output as a function of the
// stencil and of the remap state, for every stencil value.
//
// PURPOSE
// A class-pass pixel of a frame drawn at rest holds a raw custom-stencil value; the class it denotes is the world's
// tables' (RS ADR-0051, USensorWorldSubsystem::GetLabelTables, copied by the frame at its capture): thermal's private
// number is its mesh's class, else the value itself. Every image the frame writes is a function of that class: the
// class-id image (c, c, c) and the colorized image (the palette colour of c). This pins both, over all 256 stencils,
// in two remap states, so a change to HOW the resolve is computed (testbed perf fix 1, 2026-11-12: a 256-entry
// table built once per frame instead of a map lookup per pixel) cannot change WHAT it gives. It is
// an equivalence pin: written against the per-pixel code and passing there before that change.
//
//   Segmentation.PixelResolve.EveryStencilAndRemap
//       A frame through the frame worker (its gather, after its capture recorded its tables: RecordFrameSettings;
//       its computing on a pool thread; its delivery) on a 16x16 class frame whose pixel i holds stencil i (landed
//       as the RGBA16f bytes a class pass reads back), its records taken by a recording sink, class only (since RS
//       ADR-0052 a sensor with instances looks its class up from the instance number: Segmentation.Lookup.*): (a) no
//       remap; (b) private numbers, one of class 0 (a thermal-only mesh: unlabeled). (Until the one-draw kind went, (b)
//       and a third case held its per-actor numbers.) The world is given records that hand the model's numbers out
//       (FRsLabelTablesTestAccess), so its tables are BUILT from them as a real scene's are. Each record's pixels equal
//       the model, and so does the frame's copy of the tables for every stencil.
//
// WHAT IS DRIVEN
// The real gather, frame worker and delivery (GatherAndSubmitFrame, then FlushFrameWorker). The seams
// are the two passes' polls (UTestPolledSegSensor, TestPolledSensors.h): under -nullrhi no readback lands.
//
// HOW TO RUN
//   See the header of WorldLabelTablesTests.cpp. Substitute the filter
//   RealisticSensors.Segmentation.PixelResolve.

#include "Misc/AutomationTest.h"
#include "../TestWorldHelpers.h"
#include "../TestSinkFakes.h"
#include "../TestPolledSensors.h"
#include "CameraSensors/Segmentation/SemanticSegmentationSensor.h"
#include "Control/SensorWorldSubsystem.h"
#include "Core/SensorOutput.h"
#include "Engine/StaticMeshActor.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    constexpr int32 PinW = 16, PinH = 16;   // 256 pixels: pixel i holds stencil i

    /** A distinct colour per palette entry, so a pixel coloured from the wrong class shows. */
    FColor PinLutColor(int32 ClassID)
    {
        return FColor(static_cast<uint8>(ClassID), static_cast<uint8>((ClassID * 37 + 11) & 0xFF),
            static_cast<uint8>(255 - ClassID), 255);
    }

    /** The resolve rule, written out: the private numbers, else the stencil itself. */
    struct FResolveModel
    {
        TMap<uint8, uint8> Declared;

        uint8 ClassOf(uint8 Stencil) const
        {
            if (const uint8* C = Declared.Find(Stencil)) { return *C; }
            return Stencil;
        }

        /** Give the world records that hand this model's numbers out (one mesh per private number), so its tables are
         *  built from them; the actors made are returned. */
        TArray<AActor*> HandOut(UWorld* World, USensorWorldSubsystem& WS) const
        {
            TArray<AActor*> Made;
            for (const TPair<uint8, uint8>& P : Declared)
            {
                AStaticMeshActor* A = World->SpawnActor<AStaticMeshActor>();
                FRsLabelTablesTestAccess::HandOutPrivateNumber(WS, A->GetStaticMeshComponent(), P.Key, P.Value);
                Made.Add(A);
            }
            return Made;
        }
    };

    FSensorTimingInfo PinTiming(int64 Frame)
    {
        FSensorTimingInfo Timing;
        Timing.FrameNumber = Frame;
        Timing.CaptureEndNs = 1000000000 + Frame * 33333333;
        Timing.CaptureStartNs = Timing.CaptureEndNs;
        return Timing;
    }

    /** The one record of Channel for Frame, or null. */
    const FSensorOutputRecord* FindImage(const RealisticSensorsTests::FRecordingSink& Sink, const FString& Channel,
        int64 Frame)
    {
        for (const FSensorOutputRecord* R : Sink.Frames(Channel))
        {
            if (R->FrameNumber == Frame && R->GetKind() == ESensorRecordKind::LdrImage) { return R; }
        }
        return nullptr;
    }

    /** A segmentation sensor with instance output off on the fixture's host, Manual, its outputs to Sink only, no
     *  config, no frame metadata, no live view, initialized (it has its frame worker). */
    UTestPolledSegSensor* MakePinSensor(RealisticSensorsTests::FControllerFixture& Fx, FName Sink)
    {
        UTestPolledSegSensor* Seg = NewObject<UTestPolledSegSensor>(Fx.HostActor);
        Seg->GetCommonSettings().ControlMode = ESensorControlMode::Manual;
        Seg->GetCommonSettings().Sinks = { Sink };
        Seg->GetCommonSettings().OutputPath = TEXT("RealisticSensorsTests/SegPixelResolve");
        Seg->GetCommonSettings().bExportConfigMetadata = false;
        Seg->GetCommonSettings().bExportFrameMetadata = false;
        Seg->bEnableVisualizationRT = false;
        Seg->Config.bEnableInstanceOutput = false;
        Seg->ImageWidth = PinW;
        Seg->ImageHeight = PinH;
        Fx.HostActor->AddInstanceComponent(Seg);
        Seg->RegisterComponent();
        static_cast<ISensorInterface*>(Seg)->InitializeSensor();
        return Seg;
    }

    /** Pixel i of a 16x16 class pass: stencil i (the material writes stencil / 255 to R). */
    TArray<FLinearColor> EveryStencilClassPass()
    {
        TArray<FLinearColor> Pixels;
        Pixels.SetNumUninitialized(PinW * PinH);
        for (int32 i = 0; i < PinW * PinH; ++i) { Pixels[i] = FLinearColor(static_cast<float>(i) / 255.0f, 0.0f, 0.0f, 1.0f); }
        return Pixels;
    }

    /** Record Frame's capture-time copies from Seg as it is now (as its capture does), land Landed's frames as
     *  Frame, gather it (the instance pass paired when bInstancePaired) and deliver it. */
    bool GatherPinFrame(UTestPolledSegSensor* Seg, const FSensorTimingInfo& Timing, bool bInstancePaired)
    {
        Seg->Landed.Frame = Timing.FrameNumber;
        Seg->Landed.Pixels = EveryStencilClassPass();
        Seg->Landed.Timing = Timing;
        Seg->LandedInstance.Frame = bInstancePaired ? Timing.FrameNumber : INDEX_NONE;
        Seg->LandedInstance.Timing = Timing;
        FReadbackFrame Tick;
        Tick.Frame = Timing.FrameNumber;
        Tick.TimingInfo = Timing;
        Tick.SlotNames = { TEXT("class"), TEXT("instance") };
        Tick.PerSlot = { FReadbackRendezvous::ECompanion::Matched,
            bInstancePaired ? FReadbackRendezvous::ECompanion::Matched : FReadbackRendezvous::ECompanion::Missed };
        Seg->GetFramePipelineForTest().RecordFrame(Timing.FrameNumber);   // what the frame's capture records (RecordFrameSettings)
        const bool bGathered = Seg->GetFramePipelineForTest().GatherAndSubmitFrame(Tick);   // ...and what the rendezvous export gathers
        Seg->GetFramePipelineForTest().FlushFrameWorker();
        Seg->Landed.Frame = INDEX_NONE;
        Seg->LandedInstance.Frame = INDEX_NONE;
        return bGathered;
    }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FRSSegPixelResolveEveryStencilTest,
    "RealisticSensors.Segmentation.PixelResolve.EveryStencilAndRemap",
    TestFlags)

bool FRSSegPixelResolveEveryStencilTest::RunTest(const FString& Parameters)
{
    using namespace RealisticSensorsTests;
    FControllerFixture Fx;
    USensorWorldSubsystem* Subsystem = GetSensorWorldSubsystemOrFail(*this, Fx.World);
    if (!Subsystem) { return false; }
    TScopedSink<FRecordingSink> Fake(TEXT("rs_test_seg_pin"));

    struct FCase
    {
        const TCHAR* Name;
        FResolveModel Model;
    };
    TArray<FCase> Cases;
    {
        FCase& C = Cases.AddDefaulted_GetRef();
        C.Name = TEXT("no remap");
    }
    {
        FCase& C = Cases.AddDefaulted_GetRef();
        C.Name = TEXT("private numbers");
        // 210 is a thermal-only mesh (class 0); 120 a private number of class 9; 6 (a target class) is not itself
        // translated.
        C.Model.Declared = { {200, 6}, {210, 0}, {120, 9}, {77, 0} };
    }

    int64 Frame = 0;
    for (const FCase& C : Cases)
    {
        UTestPolledSegSensor* Seg = MakePinSensor(Fx, Fake.Name);
        if (!TestTrue(FString::Printf(TEXT("[%s] precondition: initialized, with a frame worker"), C.Name),
            Seg->IsInitialized() && Seg->GetFramePipelineForTest().GetFrameWorkerForTest())) { continue; }
        Fake->Records.Reset();
        const TArray<AActor*> Holders = C.Model.HandOut(Fx.World, *Subsystem);
        for (int32 i = 0; i < 256; ++i) { Seg->ClassColorLUT[i] = PinLutColor(i); }

        const FSensorTimingInfo Timing = PinTiming(++Frame);
        TestTrue(FString::Printf(TEXT("[%s] the frame was gathered"), C.Name), GatherPinFrame(Seg, Timing, /*bInstancePaired*/ false));

        const FSensorOutputRecord* ClassRec = FindImage(*Fake, TEXT("raw"), Timing.FrameNumber);
        const FSensorOutputRecord* ColorRec = FindImage(*Fake, TEXT("raw_colorized"), Timing.FrameNumber);
        const bool bHaveRecords = TestTrue(FString::Printf(TEXT("[%s] class and colorized records emitted"), C.Name),
            ClassRec && ColorRec && ClassRec->Payload->GetLdr().Num() == 256 && ColorRec->Payload->GetLdr().Num() == 256);
        TestNull(FString::Printf(TEXT("[%s] instance output off: no instance record"), C.Name),
            FindImage(*Fake, TEXT("raw_instance"), Timing.FrameNumber));

        int32 Wrong = 0;
        for (int32 s = 0; s < 256; ++s)
        {
            const uint8 Stencil = static_cast<uint8>(s);
            const uint8 Class = C.Model.ClassOf(Stencil);
            FSegFrameTables Copy;
            Seg->BuildFrameTables(Copy);
            if (Copy.ClassOfStencil[s] != Class)
            {
                AddError(FString::Printf(TEXT("[%s] the frame's table reads %d as %d, model %d"), C.Name, s, Copy.ClassOfStencil[s], Class));
                ++Wrong;
            }
            if (!bHaveRecords) { continue; }
            const FColor WantClass(Class, Class, Class, 255);
            if (ClassRec->Payload->GetLdr()[s] != WantClass)
            {
                AddError(FString::Printf(TEXT("[%s] class-id pixel of stencil %d = %s, want %s"), C.Name, s,
                    *ClassRec->Payload->GetLdr()[s].ToString(), *WantClass.ToString()));
                ++Wrong;
            }
            if (ColorRec->Payload->GetLdr()[s] != PinLutColor(Class))
            {
                AddError(FString::Printf(TEXT("[%s] colorized pixel of stencil %d = %s, want %s"), C.Name, s,
                    *ColorRec->Payload->GetLdr()[s].ToString(), *PinLutColor(Class).ToString()));
                ++Wrong;
            }
        }
        TestEqual(FString::Printf(TEXT("[%s] wrong values over 256 stencils"), C.Name), Wrong, 0);

        static_cast<ISensorInterface*>(Seg)->ShutdownSensor();
        Seg->DestroyComponent();
        for (AActor* A : Holders) { A->Destroy(); }   // their records go with them
    }
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
