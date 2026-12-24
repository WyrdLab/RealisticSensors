// SegmentationLookupTests.cpp — a segmentation sensor with instances by stencil draws (RS ADR-0052): the world lends
// each labelled mesh's instance number to its stencil inside the sensor's capture (the low byte for the class render,
// the high byte for a second render in a world that draws twice), and the class picture is looked up from the number.
//
// PURPOSE
// The instance picture used to come from a material swap; it now comes from the stencil draws, and the CLASS picture
// of such a sensor depends on the lookup. These pin the decode (number = low + 256 x high; high byte 255: a class and no
// instance; a number with no entry: unlabelled), that each frame decodes with the tables of its own capture, that a
// frame knows which pictures it expects (the design's C1: a frame drawn once in flight when the world switches to two
// draws exports whole and is counted complete), that the second picture of a frame drawn twice is a REQUIRED part (the
// owner's answer, question 4: it is waited for, never a companion given up after two ticks), that a sensor which is not
// one of the world's instance readers draws at rest (the design's C3), that each frame's metadata states its draws, and
// that a fresh sensor writes its instance picture at frame 0 (no warm-up: nothing swaps a material any more).
//
//   Segmentation.Lookup.ClassAndInstanceFromOneDraw
//       One draw: each pixel's low byte is its number; the class-id, colorized and instance images are the instance
//       tables' class of it; a number with no class (0, or past the table) is unlabelled, black in the instance image.
//       Nothing is enqueued for a second draw.
//   Segmentation.Lookup.FromTwoDraws
//       Two draws: numbers above 255 from the low byte of the class render and the high byte of the second.
//   Segmentation.Lookup.UnknownNumberIsUnlabelled
//       A number past the table, or with a class-0 entry: class 0, the palette colour of 0, a black instance pixel.
//   Segmentation.Lookup.ReservedHighByteIsAClassAndNoInstance
//       High byte 255 (what a labelled mesh past the limit wears during a loan): the low byte is its class, and it has
//       no instance; the class is not looked up.
//   Segmentation.Lookup.FrameInFlightDecodesWithItsOwnTables
//       Frame 0 captured with one set of instance tables, the labels changed, frame 1 captured with another: each
//       decodes with its own capture's.
//   Segmentation.Lookup.OneDrawFrameInFlightAtTheSwitchIsExported
//       A controller session: two frames drawn once, then the world switches to two draws and a third frame is drawn
//       twice. All three are exported with their pictures, and the session's stats count all three complete: nothing
//       missed, nothing dropped or unaccounted, no lost data.
//   Segmentation.Lookup.SecondPictureIsARequiredPartOfATwiceDrawnFrame
//       A frame drawn twice whose class render landed waits for its second picture past a companion's two-tick bound,
//       and is exported whole once it lands; no channel counts it. The real second-draw queue is not a companion (a
//       synchronous flush waits for it the long bound).
//   Segmentation.Lookup.NotAnInstanceReaderDecodesAtRest
//       A sensor started with instances off and switched on never asked for the numbers: its frames are drawn at rest
//       (no instance tables recorded), its class picture is the stencils' classes, and it writes no instance image.
//   Segmentation.Lookup.FrameMetadataStatesTheDraws
//       A frame drawn once says `instance_draws` 1, one drawn twice 2, one drawn at rest (instances switched off) has
//       no such key.
//   Segmentation.Lookup.FrameZeroHasAnInstancePicture
//       A freshly started sensor's frame 0 has its instance picture, and its sensor_config.json declares no warm-up.
//   Segmentation.Lookup.SwitchedOnAfterStartStaysAtRestAfterARescan
//       A sensor started with instance output off, switched on, then rescanned (rescan_sensor's route), beside another
//       sensor that makes the world number its instances: in a world drawn twice and in one drawn once it never
//       becomes an instance reader (decided at its start), its frame is drawn at rest, with its class picture and no
//       instance picture, and its session's stats show nothing refused, unaccounted or lost.
//   Segmentation.Lookup.TwiceDrawnFrameWithoutItsSecondPictureIsANamedLoss
//       A controller session in a world drawn twice: a frame whose class render landed and whose second picture never
//       does is dropped whole at the session-end drain, a named loss (frames_dropped_incomplete, the Warning, the LOST
//       DATA line), never an unaccounted frame or a frame refused at its gather.
//   Segmentation.Lookup.RealCaptureLendsEachByteAndReturnsTheRest
//       The REAL capture (not a fake's) of a sensor in a world with two labelled meshes, one numbered past 255, and a
//       mesh holding a thermal private number: at the first render each mesh shows the low byte of its number (0 for
//       the private number's mesh), at the second the high byte, and after the capture every resting value is back.
//
// The two draws checked against each other (RS ADR-0052 decision 15): each picture's green and blue hold the depth
// token of the labelled surface its draw saw; where they differ the pixel is written with no label and counted.
//   Segmentation.Lookup.DisagreeingTokensAreUnlabelledAndCounted
//       Pixels whose green differs, whose blue differs, and one with a not-a-number token against a number: each is
//       class 0, class 0's colour, a black instance pixel; one not-a-number bit pattern on both sides agrees (the
//       compare is by bits) and keeps its label; every other pixel as before; the frame's InstanceMismatchPixels and
//       its metadata's instance_mismatch_pixels are their number; one Warning.
//   Segmentation.Lookup.CheckedFrameWithNoImageIsCounted
//       A checked frame drawn twice whose sensor asks for no image is still walked: its count is in its record and its
//       metadata.
//   Segmentation.Lookup.MaterialAskedIsTheOneDrawn
//       A sensor started with a stencil material without the marker, whose Config.StencilMaterial is then set to the
//       shipped one (not what its renders use: the material is applied at the start): its frame drawn twice is joined
//       unchecked, its bytes as before, the Warning naming the drawn material's reason.
//   Segmentation.Lookup.DisagreeingClassOnlyPairIsUnlabelled
//       The class-only pair (high byte 255) with tokens that differ is unlabelled too.
//   Segmentation.Lookup.MismatchCountOnlyOnACheckedFrame
//       A frame drawn twice whose tokens agree says instance_mismatch_pixels 0; a frame drawn once and one drawn at
//       rest have no such key and an InstanceMismatchPixels of -1. The default stencil material carries the marker.
//   Segmentation.Lookup.SessionStatsTotalTheMismatches
//       A controller session's session-end session_stats has instance_mismatch_pixels and instance_mismatch_frames,
//       their totals over its checked frames; the next session's start writes neither, nor does its end when it
//       checked no frame.
//   Segmentation.Lookup.MismatchWarnsOncePerSession
//       Three frames with disagreeing pixels in one session: one Warning; one more such frame in the next: one more.
//   Segmentation.Lookup.MaterialWithoutTheTokenJoinsUnchecked
//       A stencil material without the parameter DepthTokenScale: tokens that differ change nothing (the join as
//       before), no frame key, no session keys, and one "joined unchecked" Warning for two frames.
//   Segmentation.Lookup.MaterialReadingTheSceneJoinsUnchecked
//       A stencil material that carries the parameter and also reads the scene's colour (the shipped material's debug
//       view, which writes no token; said by the test sensor's seam, since under -nullrhi no material is compiled):
//       the same as above, its Warning naming that reason.
//
// WHAT IS DRIVEN
// The real capture's frame settings (RecordFrameSettings: the draws and the instance tables), the real rendezvous, the
// gather, the frame worker and the delivery. The seams are UTestQueuedSegSensor's (TestPolledSensors.h): its two
// readback queues are fakes the test lands frames in (the second listed and filled as the real one is), its class pass
// holds StencilPattern (the low bytes) and its second picture HighPattern (the high bytes); nothing renders, so the
// world's loan itself is not driven here (RealisticSensors.Labels.Loan.*). The world's instance tables are given
// numbers no small scene hands out (FRsLabelTablesTestAccess::SetInstanceTables).
//
// HOW TO RUN
//   UnrealEditor-Cmd.exe <Project.uproject> -unattended -nullrhi \
//     -ExecCmds="Automation RunTests RealisticSensors.Segmentation.Lookup;Quit" -ReportExportPath=<dir>

#include "Misc/AutomationTest.h"
#include "../TestWorldHelpers.h"
#include "../TestSinkFakes.h"
#include "../TestPolledSensors.h"
#include "../TestNullRhiReadback.h"
#include "Engine/StaticMeshActor.h"
#include "Components/StaticMeshComponent.h"
#include "Control/SensorWorldSubsystem.h"
#include "Core/SensorOutput.h"
#include "Dom/JsonObject.h"
#include "Misc/Paths.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Materials/Material.h"
#include <limits>

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    using RealisticSensorsTests::FRecordingSink;
    using RealisticSensorsTests::TScopedSink;

    constexpr int32 W = 8;
    constexpr int32 H = 2;

    FString LookupFolder(const TCHAR* Leaf)
    {
        return FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir() / TEXT("RealisticSensorsTests")
            / TEXT("SegLookup") / Leaf);
    }

    FSensorTimingInfo LookupTiming(int64 Frame)
    {
        return FSensorTimingInfo::AtCapture(Frame, 1.0 + 0.1 * Frame, Frame == 0 ? INDEX_NONE : 1000000000 + 100000000 * (Frame - 1));
    }

    /** A distinct colour per palette entry, so a pixel coloured from the wrong class shows. */
    FColor LutColor(int32 ClassID)
    {
        return FColor(static_cast<uint8>(ClassID), static_cast<uint8>((ClassID * 37 + 11) & 0xFF),
            static_cast<uint8>(255 - ClassID), 255);
    }

    /** A segmentation sensor with instances by stencil draws (unless !bInstances: started class-only), started with
     *  StencilMaterial when given (else the class default, MI_SemanticStencil), its fake second draw queue, the class default outputs (raw, raw_colorized, raw_instance), no config, no frame metadata, no live
     *  view, listing Sinks under Folder in Mode; initialized unless Group (its session initializes it). */
    UTestQueuedSegSensor* MakeLookupSeg(RealisticSensorsTests::FControllerFixture& Fx, const TArray<FName>& Sinks,
        const FString& Folder, ESensorControlMode Mode = ESensorControlMode::Manual, bool bInstances = true,
        UMaterialInterface* StencilMaterial = nullptr)
    {
        UTestQueuedSegSensor* Seg = NewObject<UTestQueuedSegSensor>(Fx.HostActor);
        if (StencilMaterial) { Seg->Config.StencilMaterial = StencilMaterial; }   // applied at the start: what is drawn
        FSensorCommonSettings& Common = Seg->GetCommonSettings();
        Common.ControlMode = Mode;
        Common.Sinks = Sinks;
        Common.OutputPath = Folder;
        Common.bExportConfigMetadata = false;
        Common.bExportFrameMetadata = false;
        Common.MetadataSubfolder = TEXT("metadata");
        Seg->Config.bEnableInstanceOutput = bInstances;
        Seg->bFakeInstancePass = true;
        Seg->bEnableVisualizationRT = false;
        Seg->ImageWidth = W;
        Seg->ImageHeight = H;
        Fx.HostActor->AddInstanceComponent(Seg);
        Seg->RegisterComponent();
        if (Mode == ESensorControlMode::Manual)
        {
            static_cast<ISensorInterface*>(Seg)->InitializeSensor();   // protected on the segmentation sensor
        }
        Seg->SetClassColors(LutColor);
        return Seg;
    }

    USensorWorldSubsystem& WorldOf(RealisticSensorsTests::FControllerFixture& Fx)
    {
        return *Fx.World->GetSubsystem<USensorWorldSubsystem>();
    }

    /** Land Frame (its second picture too when bSecond), capture Next (its rendezvous gathers Frame), deliver. */
    void Deliver(UTestQueuedSegSensor* Seg, int64 Frame, int64 Next, bool bSecond)
    {
        Seg->Land(Frame);
        if (bSecond) { Seg->LandInstance(Frame); }
        Seg->PerformCapture(LookupTiming(Next));
        Seg->GetFramePipelineForTest().FlushFrameWorker();
    }

    const FSensorOutputRecord* FindImage(const FRecordingSink& Sink, const TCHAR* Channel, int64 Frame)
    {
        return Sink.Records.FindByPredicate([Channel, Frame](const FSensorOutputRecord& R)
        {
            return R.HasFrame() && R.FrameNumber == Frame && R.Channel == Channel && R.GetKind() == ESensorRecordKind::LdrImage;
        });
    }

    /** The lookup, written out: what pixel (Low, High) of a frame decodes to under ClassOfInstance. */
    struct FLookupModel
    {
        TArray<uint8> ClassOfInstance;

        uint8 ClassOf(uint8 Low, uint8 High) const
        {
            if (High == 255) { return Low; }
            const int32 Number = Low + 256 * High;
            return ClassOfInstance.IsValidIndex(Number) ? ClassOfInstance[Number] : 0;
        }
        FColor Instance(uint8 Low, uint8 High) const
        {
            const uint8 C = ClassOf(Low, High);
            return High != 255 && C != 0 ? FColor(C, High, Low, 255) : FColor(0, 0, 0, 255);
        }
    };

    /** Every pixel of Frame's three images in Sink against Model over Seg's patterns; What names the case. With
     *  bChecked (a frame drawn twice and checked, RS ADR-0052 decision 15) a pixel whose tokens disagree
     *  (Seg->TokensDisagreeAt) is expected unlabelled: class 0, class 0's colour, a black instance pixel. */
    void ExpectFrame(FAutomationTestBase& Test, const FRecordingSink& Sink, const UTestQueuedSegSensor* Seg, int64 Frame,
        const FLookupModel& Model, const FString& What, bool bChecked = false)
    {
        const FSensorOutputRecord* Raw = FindImage(Sink, TEXT("raw"), Frame);
        const FSensorOutputRecord* Color = FindImage(Sink, TEXT("raw_colorized"), Frame);
        const FSensorOutputRecord* Inst = FindImage(Sink, TEXT("raw_instance"), Frame);
        if (!Test.TestTrue(FString::Printf(TEXT("%s: frame %lld's class, colorized and instance images were emitted"), *What, Frame),
            Raw && Color && Inst && Raw->Payload->GetLdr().Num() == W * H && Color->Payload->GetLdr().Num() == W * H
            && Inst->Payload->GetLdr().Num() == W * H))
        {
            return;
        }
        int32 Wrong = 0;
        for (int32 i = 0; i < W * H; ++i)
        {
            const uint8 Low = Seg->StencilAt(i);
            const uint8 High = Seg->HighAt(i);
            const bool bUnlabelled = bChecked && Seg->TokensDisagreeAt(i);
            const uint8 C = bUnlabelled ? 0 : Model.ClassOf(Low, High);
            const FColor WantRaw(C, C, C, 255);
            const FColor Got[3] = { Raw->Payload->GetLdr()[i], Color->Payload->GetLdr()[i], Inst->Payload->GetLdr()[i] };
            const FColor Want[3] = { WantRaw, LutColor(C), bUnlabelled ? FColor(0, 0, 0, 255) : Model.Instance(Low, High) };
            for (int32 k = 0; k < 3; ++k)
            {
                if (Got[k] != Want[k])
                {
                    if (Wrong == 0)
                    {
                        Test.AddError(FString::Printf(TEXT("%s: frame %lld pixel %d (low %d, high %d) image %d = %s, want %s"), *What,
                            Frame, i, Low, High, k, *Got[k].ToString(), *Want[k].ToString()));
                    }
                    ++Wrong;
                }
            }
        }
        Test.TestEqual(FString::Printf(TEXT("%s: frame %lld wrong pixels"), *What, Frame), Wrong, 0);
    }

    /** Frame's metadata record in Sink, parsed; null when there is none. */
    TSharedPtr<FJsonObject> FrameMetadata(const FRecordingSink& Sink, int64 Frame)
    {
        const FSensorOutputRecord* Rec = Sink.Records.FindByPredicate([Frame](const FSensorOutputRecord& R)
        {
            return R.HasFrame() && R.FrameNumber == Frame && R.Extension == TEXT("json") && R.GetKind() == ESensorRecordKind::Text;
        });
        TSharedPtr<FJsonObject> Root;
        if (!Rec || !FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Rec->Payload->GetText()), Root))
        {
            return nullptr;
        }
        return Root;
    }

    /** The session_stats of each sensor_config.json record in Sink, in the order they were emitted (null for one that
     *  does not parse or has none). */
    TArray<TSharedPtr<FJsonObject>> ConfigSessionStats(const FRecordingSink& Sink)
    {
        TArray<TSharedPtr<FJsonObject>> Out;
        for (const FSensorOutputRecord& R : Sink.Records)
        {
            if (R.HasFrame() || R.FileStem != TEXT("sensor_config")) { continue; }
            TSharedPtr<FJsonObject> Root;
            const TSharedPtr<FJsonObject>* Stats = nullptr;
            Out.Add(FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(R.Payload->GetText()), Root) && Root.IsValid()
                && Root->TryGetObjectField(TEXT("session_stats"), Stats) ? *Stats : TSharedPtr<FJsonObject>());
        }
        return Out;
    }

    /** A token no other test value equals, exact in a half-float: a pixel given it in one picture only disagrees. */
    const FVector2f GreenDiffers(2.0f, 0.25f);    // DefaultToken (1.5, 0.25) with another green
    const FVector2f BlueDiffers(1.5f, 0.5f);      // DefaultToken with another blue

    /** One pixel's token, for TokensWith. */
    struct FPixelToken
    {
        int32 Pixel;
        FVector2f Token;
    };

    /** W x H tokens, each DefaultToken except Changed's pixels. */
    TArray<FVector2f> TokensWith(const UTestQueuedSegSensor* Seg, std::initializer_list<FPixelToken> Changed)
    {
        TArray<FVector2f> Out;
        Out.Init(Seg->DefaultToken, W * H);
        for (const FPixelToken& C : Changed) { Out[C.Pixel] = C.Token; }
        return Out;
    }

    /** The Warning a delivered frame with disagreeing pixels says, once per session (RS ADR-0052 decision 15). */
    const TCHAR* const DisagreeWarning = TEXT("the two instance draws disagree on");
    /** The two reasons the Warning of a frame drawn twice and joined unchecked gives (once per session); each text
     *  occurs only in that Warning. */
    const TCHAR* const NoParameterReason = TEXT("has no scalar parameter DepthTokenScale above 0");
    const TCHAR* const ReadsSceneReason = TEXT("also reads the scene's colour (its debug view, bEnableSceneView)");
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSSegLookupOneDrawTest,
    "RealisticSensors.Segmentation.Lookup.ClassAndInstanceFromOneDraw", TestFlags)

bool FRSSegLookupOneDrawTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FRecordingSink> Fake(TEXT("rs_test_seg_lookup_one"));
    UTestQueuedSegSensor* Seg = MakeLookupSeg(Fx, { Fake.Name }, LookupFolder(TEXT("OneDraw")));
    if (!TestTrue(TEXT("precondition: initialized, one of the world's instance readers"),
        Seg->IsInitialized() && WorldOf(Fx).IsInstanceReader(Seg))) { return false; }
    FLookupModel Model;
    Model.ClassOfInstance = { 0, 7, 7, 3, 0 };   // 1 and 2: two meshes of class 7; 3: class 3; 4: a number no mesh holds
    FRsLabelTablesTestAccess::SetInstanceTables(WorldOf(Fx), Model.ClassOfInstance, /*Draws*/ 1);
    Seg->StencilPattern = { 0, 1, 2, 3, 4, 9, 200, 255 };
    Fake->Records.Reset();

    Seg->PerformCapture(LookupTiming(0));
    TestEqual(TEXT("one draw: nothing enqueued for a second draw"), Seg->FakeInstanceQueue.Entries.Num(), 0);
    Deliver(Seg, 0, 1, /*bSecond*/ false);
    ExpectFrame(*this, *Fake, Seg, 0, Model, TEXT("one draw"));
    static_cast<ISensorInterface*>(Seg)->ShutdownSensor();
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSSegLookupTwoDrawsTest,
    "RealisticSensors.Segmentation.Lookup.FromTwoDraws", TestFlags)

bool FRSSegLookupTwoDrawsTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FRecordingSink> Fake(TEXT("rs_test_seg_lookup_two"));
    UTestQueuedSegSensor* Seg = MakeLookupSeg(Fx, { Fake.Name }, LookupFolder(TEXT("TwoDraws")));
    if (!TestTrue(TEXT("precondition: initialized, one of the world's instance readers"),
        Seg->IsInitialized() && WorldOf(Fx).IsInstanceReader(Seg))) { return false; }
    FLookupModel Model;
    Model.ClassOfInstance.SetNumZeroed(600);
    Model.ClassOfInstance[1] = 7;
    Model.ClassOfInstance[258] = 5;   // high 1, low 2
    Model.ClassOfInstance[513] = 9;   // high 2, low 1
    FRsLabelTablesTestAccess::SetInstanceTables(WorldOf(Fx), Model.ClassOfInstance, /*Draws*/ 2);
    Seg->StencilPattern = { 2, 1, 1, 0, 12, 88, 255, 3 };
    Seg->HighPattern = { 1, 2, 0, 0, 255, 1, 255, 0 };
    Fake->Records.Reset();

    Seg->PerformCapture(LookupTiming(0));
    TestEqual(TEXT("two draws: the second draw was enqueued for frame 0"), Seg->FakeInstanceQueue.Entries.Num(), 1);
    Deliver(Seg, 0, 1, /*bSecond*/ true);
    ExpectFrame(*this, *Fake, Seg, 0, Model, TEXT("two draws"));
    TestTrue(TEXT("the second picture was polled inside the frame's gather"),
        Seg->InstancePolled.Contains(0) && !Seg->InstancePolledInGather.Contains(false));
    static_cast<ISensorInterface*>(Seg)->ShutdownSensor();
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSSegLookupUnknownTest,
    "RealisticSensors.Segmentation.Lookup.UnknownNumberIsUnlabelled", TestFlags)

bool FRSSegLookupUnknownTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FRecordingSink> Fake(TEXT("rs_test_seg_lookup_unknown"));
    UTestQueuedSegSensor* Seg = MakeLookupSeg(Fx, { Fake.Name }, LookupFolder(TEXT("Unknown")));
    if (!TestTrue(TEXT("precondition: initialized"), Seg->IsInitialized())) { return false; }
    FLookupModel Model;
    Model.ClassOfInstance = { 0, 7, 0 };   // 2: an entry of class 0 (a number no live mesh holds)
    FRsLabelTablesTestAccess::SetInstanceTables(WorldOf(Fx), Model.ClassOfInstance, /*Draws*/ 2);
    // (1, 0): number 1, class 7, the control; (2, 0): an entry of class 0; (3, 0) and (0, 3), (1, 1): past the table.
    Seg->StencilPattern = { 1, 2, 3, 0, 1, 2, 3, 0 };
    Seg->HighPattern = { 0, 0, 0, 3, 1, 1, 1, 0 };
    Fake->Records.Reset();

    Seg->PerformCapture(LookupTiming(0));
    Deliver(Seg, 0, 1, /*bSecond*/ true);
    ExpectFrame(*this, *Fake, Seg, 0, Model, TEXT("unknown numbers"));
    if (const FSensorOutputRecord* Inst = FindImage(*Fake, TEXT("raw_instance"), 0))
    {
        int32 Labelled = 0;
        for (const FColor& P : Inst->Payload->GetLdr()) { Labelled += P != FColor(0, 0, 0, 255) ? 1 : 0; }
        TestEqual(TEXT("only the control's two pixels have an instance (the check is not vacuous)"), Labelled, 2);
    }
    static_cast<ISensorInterface*>(Seg)->ShutdownSensor();
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSSegLookupReservedHighByteTest,
    "RealisticSensors.Segmentation.Lookup.ReservedHighByteIsAClassAndNoInstance", TestFlags)

bool FRSSegLookupReservedHighByteTest::RunTest(const FString& Parameters)
{
    static_assert(RS::Labels::ClassOnlyHighByte == 255, "the model below reads high byte 255 as the class-only pair");
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FRecordingSink> Fake(TEXT("rs_test_seg_lookup_reserved"));
    UTestQueuedSegSensor* Seg = MakeLookupSeg(Fx, { Fake.Name }, LookupFolder(TEXT("Reserved")));
    if (!TestTrue(TEXT("precondition: initialized"), Seg->IsInitialized())) { return false; }
    FLookupModel Model;
    Model.ClassOfInstance.SetNumZeroed(65280);   // every number below 65,280 has an entry; 255 x 256 + 12 is past it
    Model.ClassOfInstance[1] = 7;
    FRsLabelTablesTestAccess::SetInstanceTables(WorldOf(Fx), Model.ClassOfInstance, /*Draws*/ 2);
    // High 255: class 12, class 0, class 255, each with no instance; (1, 0): number 1, class 7, the control.
    Seg->StencilPattern = { 12, 0, 255, 1, 12, 0, 255, 1 };
    Seg->HighPattern = { 255, 255, 255, 0, 255, 255, 255, 0 };
    Fake->Records.Reset();

    Seg->PerformCapture(LookupTiming(0));
    Deliver(Seg, 0, 1, /*bSecond*/ true);
    ExpectFrame(*this, *Fake, Seg, 0, Model, TEXT("class-only pair"));
    if (const FSensorOutputRecord* Raw = FindImage(*Fake, TEXT("raw"), 0))
    {
        TestEqual(TEXT("the class-only pair's low byte is its class (pixel 0: class 12)"), Raw->Payload->GetLdr()[0], FColor(12, 12, 12, 255));
    }
    static_cast<ISensorInterface*>(Seg)->ShutdownSensor();
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSSegLookupOwnTablesTest,
    "RealisticSensors.Segmentation.Lookup.FrameInFlightDecodesWithItsOwnTables", TestFlags)

bool FRSSegLookupOwnTablesTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FRecordingSink> Fake(TEXT("rs_test_seg_lookup_own_tables"));
    UTestQueuedSegSensor* Seg = MakeLookupSeg(Fx, { Fake.Name }, LookupFolder(TEXT("OwnTables")));
    if (!TestTrue(TEXT("precondition: initialized"), Seg->IsInitialized())) { return false; }
    USensorWorldSubsystem& WS = WorldOf(Fx);
    Seg->StencilPattern = { 1, 2, 0, 1, 2, 0, 1, 2 };
    FLookupModel A;
    A.ClassOfInstance = { 0, 7, 3 };
    FLookupModel B;
    B.ClassOfInstance = { 0, 9, 0 };   // number 1 now class 9; number 2 gone
    FRsLabelTablesTestAccess::SetInstanceTables(WS, A.ClassOfInstance, /*Draws*/ 1);
    Fake->Records.Reset();

    Seg->PerformCapture(LookupTiming(0));   // frame 0: tables A
    FRsLabelTablesTestAccess::MoveLabelGeneration(WS);
    FRsLabelTablesTestAccess::SetInstanceTables(WS, B.ClassOfInstance, /*Draws*/ 1);
    Seg->PerformCapture(LookupTiming(1));   // frame 1: tables B, frame 0 still in flight
    TestTrue(TEXT("the two frames recorded two blocks"), Seg->RecordedInstanceTables(0) != Seg->RecordedInstanceTables(1)
        && Seg->RecordedInstanceTables(0).IsValid() && Seg->RecordedInstanceTables(1).IsValid());
    Seg->Land(0);
    Seg->Land(1);
    Seg->PerformCapture(LookupTiming(2));
    Seg->PerformCapture(LookupTiming(3));
    Seg->GetFramePipelineForTest().FlushFrameWorker();
    ExpectFrame(*this, *Fake, Seg, 0, A, TEXT("frame 0 with its capture's tables"));
    ExpectFrame(*this, *Fake, Seg, 1, B, TEXT("frame 1 with its capture's tables"));
    static_cast<ISensorInterface*>(Seg)->ShutdownSensor();
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSSegLookupSwitchInFlightTest,
    "RealisticSensors.Segmentation.Lookup.OneDrawFrameInFlightAtTheSwitchIsExported", TestFlags)

bool FRSSegLookupSwitchInFlightTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FRecordingSink> Fake(TEXT("rs_test_seg_lookup_switch"));
    Fx.Controller->Sinks = { Fake.Name };
    UTestQueuedSegSensor* Seg = MakeLookupSeg(Fx, {}, FString(), ESensorControlMode::Group);
    Seg->GetCommonSettings().bExportConfigMetadata = true;   // the session-end config, with its session_stats
    Fx.Controller->RegisterSensor(TScriptInterface<ISensorInterface>(Seg));
    Fx.Controller->StartCapturing();
    USensorWorldSubsystem& WS = WorldOf(Fx);
    if (!TestTrue(TEXT("precondition: the session initialized the sensor, one of the world's instance readers"),
        Seg->IsInitialized() && WS.IsInstanceReader(Seg))) { return false; }
    Seg->SetClassColors(LutColor);   // after the session's start, which built them from the world's data asset
    FLookupModel Model;
    Model.ClassOfInstance = { 0, 7 };
    Seg->StencilPattern = { 1, 0 };
    FRsLabelTablesTestAccess::SetInstanceTables(WS, Model.ClassOfInstance, /*Draws*/ 1);

    Fx.Controller->CaptureNow();   // drawn once
    Fx.Controller->CaptureNow();   // drawn once
    // The world switches to two draws between captures (a number above 255 handed out): the second-draw slot is listed
    // from here, while the two frames drawn once are still in flight.
    FRsLabelTablesTestAccess::MoveLabelGeneration(WS);
    FRsLabelTablesTestAccess::SetInstanceTables(WS, Model.ClassOfInstance, /*Draws*/ 2);
    Fx.Controller->CaptureNow();   // drawn twice
    TArray<int64> Frames;
    Seg->CapturedTimings.GetKeys(Frames);
    Frames.Sort();
    if (!TestEqual(TEXT("precondition: three frames captured, none exported"), Frames.Num() == 3 && Seg->Gathered.Num() == 0, true))
    {
        return false;
    }
    TestTrue(TEXT("precondition: only the third frame enqueued a second draw"),
        Seg->FakeInstanceQueue.Entries.Num() == 1 && Seg->FakeInstanceQueue.Entries[0].Frame == Frames[2]);
    for (const int64 Frame : Frames) { Seg->Land(Frame); }
    Seg->LandInstance(Frames[2]);
    Fx.Controller->CaptureNow();   // the rendezvous now lists the second-draw slot: frames drawn once must not wait for it
    TArray<int64> All;
    Seg->CapturedTimings.GetKeys(All);
    All.Sort();
    if (!TestEqual(TEXT("precondition: a fourth frame, drawn twice"), All.Num(), 4)) { return false; }
    Seg->Land(All[3]);
    Seg->LandInstance(All[3]);
    Fx.Controller->StopCapturing();   // the drain exports what is left

    for (const int64 Frame : Frames)
    {
        TestNotNull(FString::Printf(TEXT("frame %lld has its class picture"), Frame), FindImage(*Fake, TEXT("raw"), Frame));
        TestNotNull(FString::Printf(TEXT("frame %lld has its instance picture"), Frame), FindImage(*Fake, TEXT("raw_instance"), Frame));
        ExpectFrame(*this, *Fake, Seg, Frame, Model, FString::Printf(TEXT("frame %lld"), Frame));
    }
    // The session's stats, as its session-end config writes them (and as the LOST DATA line reads them).
    const FReadbackRendezvous& Rv = Seg->GetRendezvous();
    TestFalse(TEXT("the session lost nothing (no LOST DATA line)"), Rv.LostAnything());
    TestEqual(TEXT("frames dropped incomplete"), Rv.GetStats().FramesDroppedIncomplete, int64(0));
    TestEqual(TEXT("frames unaccounted"), Rv.FramesUnaccounted(), int64(0));
    const FSensorOutputRecord* Config = nullptr;
    for (const FSensorOutputRecord& R : Fake->Records)
    {
        if (!R.HasFrame() && R.FileStem == TEXT("sensor_config")) { Config = &R; }
    }
    TSharedPtr<FJsonObject> Root;
    const TSharedPtr<FJsonObject>* Stats = nullptr;
    if (TestTrue(TEXT("the session-end config parses, with session_stats"), Config
        && FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Config->Payload->GetText()), Root) && Root.IsValid()
        && Root->TryGetObjectField(TEXT("session_stats"), Stats)))
    {
        double Exported = -1.0, Complete = -1.0;
        (*Stats)->TryGetNumberField(TEXT("frames_exported"), Exported);
        (*Stats)->TryGetNumberField(TEXT("frames_complete"), Complete);
        TestEqual(TEXT("session_stats: the frames exported"), static_cast<int64>(Exported), static_cast<int64>(All.Num()));
        TestEqual(TEXT("session_stats: every exported frame complete"), static_cast<int64>(Complete), static_cast<int64>(Exported));
        const TSharedPtr<FJsonObject>* Channels = nullptr;
        TestTrue(TEXT("session_stats: no channel counts a missing second picture"),
            (*Stats)->TryGetObjectField(TEXT("channels"), Channels) && !(*Channels)->HasField(TEXT("instance")));
    }
    static_cast<ISensorInterface*>(Seg)->ShutdownSensor();
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSSegLookupSecondPictureRequiredTest,
    "RealisticSensors.Segmentation.Lookup.SecondPictureIsARequiredPartOfATwiceDrawnFrame", TestFlags)

bool FRSSegLookupSecondPictureRequiredTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FRecordingSink> Fake(TEXT("rs_test_seg_lookup_required"));
    UTestQueuedSegSensor* Seg = MakeLookupSeg(Fx, { Fake.Name }, LookupFolder(TEXT("Required")));
    if (!TestTrue(TEXT("precondition: initialized, with its real second-draw queue"),
        Seg->IsInitialized() && Seg->GetSecondDrawQueue())) { return false; }
    TestFalse(TEXT("the second-draw queue is no companion: a synchronous flush waits for it the long bound"),
        Seg->GetSecondDrawQueue()->IsCompanion());
    FLookupModel Model;
    Model.ClassOfInstance.SetNumZeroed(300);
    Model.ClassOfInstance[257] = 4;
    FRsLabelTablesTestAccess::SetInstanceTables(WorldOf(Fx), Model.ClassOfInstance, /*Draws*/ 2);
    Seg->StencilPattern = { 1 };
    Seg->HighPattern = { 1 };
    Fake->Records.Reset();

    Seg->PerformCapture(LookupTiming(0));
    Seg->Land(0);   // its class render landed, its second picture not yet
    const int32 Ticks = FReadbackRendezvous::CompanionTimeoutTicks + 3;
    for (int64 Next = 1; Next <= Ticks; ++Next) { Seg->PerformCapture(LookupTiming(Next)); }
    TestFalse(TEXT("frame 0 waits for its second picture past a companion's tick bound"), Seg->Gathered.Contains(0));
    Seg->LandInstance(0);
    Seg->PerformCapture(LookupTiming(Ticks + 1));
    Seg->GetFramePipelineForTest().FlushFrameWorker();
    TestTrue(TEXT("once it landed, frame 0 was gathered"), Seg->Gathered.Contains(0));
    ExpectFrame(*this, *Fake, Seg, 0, Model, TEXT("frame 0, whole"));
    TestNull(TEXT("no channel counts the second picture"), Seg->GetRendezvous().GetStats().Channels.Find(TEXT("instance")));
    static_cast<ISensorInterface*>(Seg)->ShutdownSensor();
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSSegLookupNotAReaderTest,
    "RealisticSensors.Segmentation.Lookup.NotAnInstanceReaderDecodesAtRest", TestFlags)

bool FRSSegLookupNotAReaderTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FRecordingSink> Fake(TEXT("rs_test_seg_lookup_not_reader"));
    UTestQueuedSegSensor* Seg = MakeLookupSeg(Fx, { Fake.Name }, LookupFolder(TEXT("NotAReader")), ESensorControlMode::Manual,
        /*bInstances*/ false);
    USensorWorldSubsystem& WS = WorldOf(Fx);
    if (!TestTrue(TEXT("precondition: started class-only, no instance reader"), Seg->IsInitialized() && !WS.IsInstanceReader(Seg)))
    {
        return false;
    }
    Seg->Config.bEnableInstanceOutput = true;   // switched on while started: it stands
    // Were the class picture looked up from the stencils as numbers, it would be all 0 (no number has a class here).
    FRsLabelTablesTestAccess::SetInstanceTables(WS, { 0 }, /*Draws*/ 1);
    Seg->StencilPattern = { 7, 0, 3, 12 };
    Fake->Records.Reset();

    Seg->PerformCapture(LookupTiming(0));
    TestTrue(TEXT("the switch on stood"), Seg->Config.bEnableInstanceOutput);
    TestFalse(TEXT("frame 0 was recorded at rest: no instance tables"), Seg->RecordedInstanceTables(0).IsValid());
    TestEqual(TEXT("nothing was enqueued for a second draw"), Seg->FakeInstanceQueue.Entries.Num(), 0);
    Deliver(Seg, 0, 1, /*bSecond*/ false);
    const FSensorOutputRecord* Raw = FindImage(*Fake, TEXT("raw"), 0);
    if (TestTrue(TEXT("frame 0's class picture was emitted"), Raw && Raw->Payload->GetLdr().Num() == W * H))
    {
        int32 Wrong = 0;
        for (int32 i = 0; i < W * H; ++i)
        {
            const uint8 S = Seg->StencilAt(i);   // the world's tables: every value not handed out is itself
            Wrong += Raw->Payload->GetLdr()[i] != FColor(S, S, S, 255) ? 1 : 0;
        }
        TestEqual(TEXT("the class picture is the stencils' classes, read at rest"), Wrong, 0);
    }
    TestNull(TEXT("no instance image (it never asked for the numbers)"), FindImage(*Fake, TEXT("raw_instance"), 0));
    static_cast<ISensorInterface*>(Seg)->ShutdownSensor();
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSSegLookupMetadataTest,
    "RealisticSensors.Segmentation.Lookup.FrameMetadataStatesTheDraws", TestFlags)

bool FRSSegLookupMetadataTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FRecordingSink> Fake(TEXT("rs_test_seg_lookup_metadata"));
    UTestQueuedSegSensor* Seg = MakeLookupSeg(Fx, { Fake.Name }, LookupFolder(TEXT("Metadata")));
    if (!TestTrue(TEXT("precondition: initialized"), Seg->IsInitialized())) { return false; }
    Seg->GetCommonSettings().bExportFrameMetadata = true;
    USensorWorldSubsystem& WS = WorldOf(Fx);
    FRsLabelTablesTestAccess::SetInstanceTables(WS, { 0, 7 }, /*Draws*/ 1);
    Seg->StencilPattern = { 1 };
    Fake->Records.Reset();

    Seg->PerformCapture(LookupTiming(0));   // drawn once
    FRsLabelTablesTestAccess::MoveLabelGeneration(WS);
    FRsLabelTablesTestAccess::SetInstanceTables(WS, { 0, 7 }, /*Draws*/ 2);
    Seg->PerformCapture(LookupTiming(1));   // drawn twice
    Seg->Config.bEnableInstanceOutput = false;
    Seg->PerformCapture(LookupTiming(2));   // drawn at rest
    Seg->Land(0);
    Seg->Land(1);
    Seg->LandInstance(1);
    Seg->Land(2);
    for (int64 Next = 3; Next < 6; ++Next) { Seg->PerformCapture(LookupTiming(Next)); }
    Seg->GetFramePipelineForTest().FlushFrameWorker();

    const int64 Want[3] = { 1, 2, 0 };
    for (int64 Frame = 0; Frame < 3; ++Frame)
    {
        const TSharedPtr<FJsonObject> Meta = FrameMetadata(*Fake, Frame);
        if (!TestTrue(FString::Printf(TEXT("frame %lld's metadata was emitted"), Frame), Meta.IsValid())) { continue; }
        double Draws = -1.0;
        const bool bHas = Meta->TryGetNumberField(TEXT("instance_draws"), Draws);
        if (Want[Frame] == 0)
        {
            TestFalse(FString::Printf(TEXT("frame %lld, drawn at rest: no instance_draws"), Frame), bHas);
        }
        else
        {
            TestTrue(FString::Printf(TEXT("frame %lld: instance_draws %lld"), Frame, Want[Frame]),
                bHas && static_cast<int64>(Draws) == Want[Frame]);
        }
    }
    static_cast<ISensorInterface*>(Seg)->ShutdownSensor();
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSSegLookupFrameZeroTest,
    "RealisticSensors.Segmentation.Lookup.FrameZeroHasAnInstancePicture", TestFlags)

bool FRSSegLookupFrameZeroTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FRecordingSink> Fake(TEXT("rs_test_seg_lookup_frame_zero"));
    UTestQueuedSegSensor* Seg = NewObject<UTestQueuedSegSensor>(Fx.HostActor);
    {
        FSensorCommonSettings& Common = Seg->GetCommonSettings();
        Common.ControlMode = ESensorControlMode::Manual;
        Common.Sinks = { Fake.Name };
        Common.OutputPath = LookupFolder(TEXT("FrameZero"));
        Common.bExportConfigMetadata = true;   // the start's sensor_config.json, with its warm-up declaration
        Common.bExportFrameMetadata = false;
        Seg->Config.bEnableInstanceOutput = true;
        Seg->bFakeInstancePass = true;
        Seg->bEnableVisualizationRT = false;
        Seg->ImageWidth = W;
        Seg->ImageHeight = H;
        Fx.HostActor->AddInstanceComponent(Seg);
        Seg->RegisterComponent();
        static_cast<ISensorInterface*>(Seg)->InitializeSensor();
    }
    if (!TestTrue(TEXT("precondition: a freshly started sensor"), Seg->IsInitialized())) { return false; }
    int32 Configs = 0;
    for (const FSensorOutputRecord& R : Fake->Records)
    {
        TSharedPtr<FJsonObject> Root;
        if (R.HasFrame() || R.FileStem != TEXT("sensor_config")
            || !FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(R.Payload->GetText()), Root) || !Root.IsValid())
        {
            continue;
        }
        ++Configs;
        int32 Frames = -1;
        const TSharedPtr<FJsonObject>* Channels = nullptr;
        TestTrue(TEXT("sensor_config.json declares no warm-up (warmup_frames 0, warmup_channels {})"),
            Root->TryGetNumberField(TEXT("warmup_frames"), Frames) && Frames == 0
            && Root->TryGetObjectField(TEXT("warmup_channels"), Channels) && (*Channels)->Values.Num() == 0);
    }
    TestTrue(TEXT("precondition: the start wrote sensor_config.json"), Configs > 0);
    Seg->SetClassColors(LutColor);
    FLookupModel Model;
    Model.ClassOfInstance = { 0, 7 };
    FRsLabelTablesTestAccess::SetInstanceTables(WorldOf(Fx), Model.ClassOfInstance, /*Draws*/ 1);
    Seg->StencilPattern = { 1, 0 };
    Fake->Records.Reset();

    Seg->PerformCapture(LookupTiming(0));
    Deliver(Seg, 0, 1, /*bSecond*/ false);
    TestNotNull(TEXT("frame 0 of a fresh sensor has its instance picture"), FindImage(*Fake, TEXT("raw_instance"), 0));
    ExpectFrame(*this, *Fake, Seg, 0, Model, TEXT("frame 0"));
    static_cast<ISensorInterface*>(Seg)->ShutdownSensor();
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSSegLookupSwitchedOnAfterStartTest,
    "RealisticSensors.Segmentation.Lookup.SwitchedOnAfterStartStaysAtRestAfterARescan", TestFlags)

bool FRSSegLookupSwitchedOnAfterStartTest::RunTest(const FString& Parameters)
{
    for (const bool bTwoDraws : { true, false })
    {
        const FString Arm = bTwoDraws ? TEXT("[a world drawn twice]") : TEXT("[a world drawn once]");
        RealisticSensorsTests::FControllerFixture Fx;
        USensorWorldSubsystem& WS = WorldOf(Fx);
        WS.bStartInstancesInTwoDraws = bTwoDraws;
        TScopedSink<FRecordingSink> Fake(bTwoDraws ? TEXT("rs_test_seg_lookup_switched_on_two") : TEXT("rs_test_seg_lookup_switched_on_one"));
        // Another sensor, started with instances on, makes the world number its instances (and draw twice with the
        // setting).
        UTestQueuedSegSensor* Other = MakeLookupSeg(Fx, {}, LookupFolder(bTwoDraws ? TEXT("OtherTwo") : TEXT("OtherOne")));
        Fx.Controller->Sinks = { Fake.Name };
        UTestQueuedSegSensor* Seg = MakeLookupSeg(Fx, {}, FString(), ESensorControlMode::Group, /*bInstances*/ false);
        Seg->bFakeInstancePass = false;   // as the real sensor: started class-only, it made no second target
        Seg->GetCommonSettings().bExportConfigMetadata = true;
        Fx.Controller->RegisterSensor(TScriptInterface<ISensorInterface>(Seg));
        Fx.Controller->StartCapturing();
        if (!TestTrue(Arm + TEXT(" precondition: both started, the other an instance reader, this one not"),
            Other->IsInitialized() && Seg->IsInitialized() && WS.IsInstanceReader(Other) && !WS.IsInstanceReader(Seg))
            || !TestEqual(Arm + TEXT(" precondition: the world's draws"), WS.InstanceDraws(), bTwoDraws ? 2 : 1))
        {
            return false;
        }
        Seg->Config.bEnableInstanceOutput = true;   // switched on while started: it stands
        Seg->Rescan();                              // rescan_sensor's route (rescan_world and a controller's the same)
        TestFalse(Arm + TEXT(" the rescan did not make it an instance reader"), WS.IsInstanceReader(Seg));
        Seg->StencilPattern = { 7, 0, 3, 12 };

        Fx.Controller->CaptureNow();
        TArray<int64> Frames;
        Seg->CapturedTimings.GetKeys(Frames);
        if (!TestEqual(Arm + TEXT(" precondition: one frame captured"), Frames.Num(), 1)) { return false; }
        Seg->Land(Frames[0]);
        Fx.Controller->StopCapturing();

        const FSensorOutputRecord* Raw = FindImage(*Fake, TEXT("raw"), Frames[0]);
        if (TestTrue(Arm + TEXT(" the frame has its class picture"), Raw && Raw->Payload->GetLdr().Num() == W * H))
        {
            int32 Wrong = 0;
            for (int32 i = 0; i < W * H; ++i)
            {
                const uint8 C = Seg->StencilAt(i);   // the world's tables: every value not handed out is itself
                Wrong += Raw->Payload->GetLdr()[i] != FColor(C, C, C, 255) ? 1 : 0;
            }
            TestEqual(Arm + TEXT(" the class picture is the stencils' classes, read at rest"), Wrong, 0);
        }
        TestNull(*(Arm + TEXT(" no instance picture")), FindImage(*Fake, TEXT("raw_instance"), Frames[0]));
        const FReadbackRendezvous& Rv = Seg->GetRendezvous();
        TestEqual(Arm + TEXT(" nothing refused at its gather"), Rv.GetStats().FramesRefusedAtExport, int64(0));
        TestEqual(Arm + TEXT(" nothing unaccounted"), Rv.FramesUnaccounted(), int64(0));
        TestFalse(Arm + TEXT(" nothing lost"), Rv.LostAnything());
        static_cast<ISensorInterface*>(Seg)->ShutdownSensor();
        static_cast<ISensorInterface*>(Other)->ShutdownSensor();
    }
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSSegLookupNamedLossTest,
    "RealisticSensors.Segmentation.Lookup.TwiceDrawnFrameWithoutItsSecondPictureIsANamedLoss", TestFlags)

bool FRSSegLookupNamedLossTest::RunTest(const FString& Parameters)
{
    AddExpectedMessagePlain(TEXT("dropped whole - a required part never landed (flush timed out)"), ELogVerbosity::Warning,
        EAutomationExpectedMessageFlags::Contains, 1);
    AddExpectedMessagePlain(TEXT("LOST DATA this session"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem& WS = WorldOf(Fx);
    WS.bStartInstancesInTwoDraws = true;
    TScopedSink<FRecordingSink> Fake(TEXT("rs_test_seg_lookup_named_loss"));
    Fx.Controller->Sinks = { Fake.Name };
    UTestQueuedSegSensor* Seg = MakeLookupSeg(Fx, {}, FString(), ESensorControlMode::Group);
    Fx.Controller->RegisterSensor(TScriptInterface<ISensorInterface>(Seg));
    Fx.Controller->StartCapturing();
    if (!TestTrue(TEXT("precondition: started, an instance reader of a world drawn twice"),
        Seg->IsInitialized() && WS.IsInstanceReader(Seg) && WS.InstanceDraws() == 2)) { return false; }

    Fx.Controller->CaptureNow();
    TArray<int64> Frames;
    Seg->CapturedTimings.GetKeys(Frames);
    if (!TestTrue(TEXT("precondition: one frame captured, drawn twice"), Frames.Num() == 1 && Seg->FakeInstanceQueue.Entries.Num() == 1))
    {
        return false;
    }
    Seg->Land(Frames[0]);   // its class render landed; its second picture never does
    Fx.Controller->StopCapturing();

    const FReadbackRendezvous& Rv = Seg->GetRendezvous();
    TestEqual(TEXT("dropped whole, a named loss (frames_dropped_incomplete)"), Rv.GetStats().FramesDroppedIncomplete, int64(1));
    TestEqual(TEXT("not unaccounted"), Rv.FramesUnaccounted(), int64(0));
    TestEqual(TEXT("not refused at its gather"), Rv.GetStats().FramesRefusedAtExport, int64(0));
    TestFalse(TEXT("never gathered"), Seg->Gathered.Contains(Frames[0]));
    TestNull(TEXT("no class picture of half a number"), FindImage(*Fake, TEXT("raw"), Frames[0]));
    static_cast<ISensorInterface*>(Seg)->ShutdownSensor();
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSSegLookupRealCaptureLoanTest,
    "RealisticSensors.Segmentation.Lookup.RealCaptureLendsEachByteAndReturnsTheRest", TestFlags)

bool FRSSegLookupRealCaptureLoanTest::RunTest(const FString& Parameters)
{
    // What this test judges (the stencils at each render) needs no GPU; under NullRHI every readback is refused.
    RealisticSensorsTests::ExpectNullRhiReadbackRefusals(*this, /*LostDataLines*/ 0);
    // Under NullRHI no material has compiled shaders, so a frame drawn twice is joined unchecked and says so once (RS
    // ADR-0052 decision 15). Declared ONLY there: with a GPU the start compiles the shipped material and the line must
    // not appear.
    if (!FApp::CanEverRender())
    {
        AddExpectedMessagePlain(TEXT("has no compiled shaders on this platform yet"), ELogVerbosity::Warning,
            EAutomationExpectedMessageFlags::Contains, 1);
    }
    RealisticSensorsTests::FControllerFixture Fx;
    USensorWorldSubsystem& WS = WorldOf(Fx);
    auto SpawnMesh = [&Fx](const TCHAR* Name, const TCHAR* Tag) -> UStaticMeshComponent*
    {
        FActorSpawnParameters Params;
        Params.Name = FName(Name);
        AStaticMeshActor* A = Fx.World->SpawnActor<AStaticMeshActor>(AStaticMeshActor::StaticClass(), FTransform::Identity, Params);
        if (A && Tag) { A->Tags.Add(FName(Tag)); }
        return A ? A->GetStaticMeshComponent() : nullptr;
    };
    UStaticMeshComponent* A = SpawnMesh(TEXT("LoanTestA"), TEXT("RS_Seg=7"));
    UStaticMeshComponent* B = SpawnMesh(TEXT("LoanTestB"), TEXT("RS_Seg=7"));
    UTestStencilWatchSeg* Seg = NewObject<UTestStencilWatchSeg>(Fx.HostActor);
    {
        FSensorCommonSettings& Common = Seg->GetCommonSettings();
        Common.ControlMode = ESensorControlMode::Manual;
        Common.OutputPath = LookupFolder(TEXT("RealCapture"));
        Common.bExportConfigMetadata = false;
        Common.bExportFrameMetadata = false;
        Seg->Config.bEnableInstanceOutput = true;
        Seg->bEnableVisualizationRT = false;
        Seg->ImageWidth = 16;
        Seg->ImageHeight = 16;
        Fx.HostActor->AddInstanceComponent(Seg);
        Seg->RegisterComponent();
        static_cast<ISensorInterface*>(Seg)->InitializeSensor();
    }
    if (!TestTrue(TEXT("precondition: started, an instance reader; A and B numbered 1 and 2"), A && B && Seg->IsInitialized()
        && WS.IsInstanceReader(Seg) && WS.InstanceIDOfMesh(A) == 1 && WS.InstanceIDOfMesh(B) == 2))
    {
        return false;
    }
    // A third labelled mesh past 255 (as if 299 numbers had been handed out), and a mesh holding a thermal private
    // number (no tag: it shows 0 to the instance draws).
    FRsLabelTablesTestAccess::SetNextInstanceNumber(WS, 300);
    UStaticMeshComponent* C = SpawnMesh(TEXT("LoanTestC"), TEXT("RS_Seg=7"));
    WS.NotifyActorMutated(C->GetOwner());
    UStaticMeshComponent* D = SpawnMesh(TEXT("LoanTestD"), nullptr);
    FRsLabelTablesTestAccess::HandOutPrivateNumber(WS, D, 200, 0);
    if (!TestTrue(TEXT("precondition: C numbered 300, the world draws twice"), WS.InstanceIDOfMesh(C) == 300 && WS.InstanceDraws() == 2))
    {
        return false;
    }
    Seg->Watched = { A, B, C, D };

    Seg->PerformCapture(LookupTiming(0));
    auto Join = [](const TArray<int32>& V) { return FString::JoinBy(V, TEXT(","), [](int32 X) { return LexToString(X); }); };
    if (TestEqual(TEXT("the capture made two renders"), Seg->SeenAtRender.Num(), 2))
    {
        TestEqual(TEXT("first render: the low byte of each number (300 -> 44), 0 for the private number's mesh"),
            Join(Seg->SeenAtRender[0]), FString(TEXT("1,2,44,0")));
        TestEqual(TEXT("second render: the high byte of each number"), Join(Seg->SeenAtRender[1]), FString(TEXT("0,0,1,0")));
    }
    TArray<int32> After;
    for (const UStaticMeshComponent* M : { A, B, C, D }) { After.Add(M->CustomDepthStencilValue); }
    TestEqual(TEXT("after the capture every resting value is back (the class 7; the private number 200)"), Join(After),
        FString(TEXT("7,7,7,200")));
    TestFalse(TEXT("no loan is left out"), FRsLabelTablesTestAccess::AreStencilsLent(WS));
    static_cast<ISensorInterface*>(Seg)->ShutdownSensor();
    return true;
}

// ----------------------------------------------------------------------------
// The two draws checked against each other (RS ADR-0052 decision 15)
// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSSegLookupDisagreeingTokensTest,
    "RealisticSensors.Segmentation.Lookup.DisagreeingTokensAreUnlabelledAndCounted", TestFlags)

bool FRSSegLookupDisagreeingTokensTest::RunTest(const FString& Parameters)
{
    // A Manual sensor outside any session: its account runs from its start, so one Warning.
    AddExpectedMessagePlain(DisagreeWarning, ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FRecordingSink> Fake(TEXT("rs_test_seg_lookup_disagree"));
    UTestQueuedSegSensor* Seg = MakeLookupSeg(Fx, { Fake.Name }, LookupFolder(TEXT("Disagree")));
    if (!TestTrue(TEXT("precondition: initialized, its stencil material (the default) writes the depth token"),
        Seg->IsInitialized() && Seg->MaterialWritesDepthTokenForTest())) { return false; }
    Seg->GetCommonSettings().bExportFrameMetadata = true;
    FLookupModel Model;
    Model.ClassOfInstance.SetNumZeroed(600);
    Model.ClassOfInstance[1] = 7;
    Model.ClassOfInstance[258] = 5;   // high 1, low 2
    Model.ClassOfInstance[513] = 9;   // high 2, low 1
    FRsLabelTablesTestAccess::SetInstanceTables(WorldOf(Fx), Model.ClassOfInstance, /*Draws*/ 2);
    Seg->StencilPattern = { 2, 1, 1, 0, 12, 88, 255, 3 };
    Seg->HighPattern = { 1, 2, 0, 0, 255, 1, 255, 0 };
    // Pixel 1 (number 513, class 9): green differs; pixel 2 (number 1, class 7): blue differs; pixel 8 (number 258,
    // class 5): the second picture's green is not a number, the first's a number. Each would be labelled without the
    // check. Pixel 9 (number 513, class 9): one not-a-number bit pattern in both pictures' green, so the tokens agree
    // (the compare is by bits) and it keeps its label: the class pass's green is narrowed to a half and widened back as
    // it lands, so the second picture is given exactly that pattern.
    const float NaN = std::numeric_limits<float>::quiet_NaN();
    const float LandedNaN = RealisticSensorsTests::AsLandedHdr16(FLinearColor(0.0f, NaN, 0.25f, 1.0f)).G;
    if (!TestTrue(TEXT("precondition: a not-a-number green lands as a not-a-number"), FMath::IsNaN(LandedNaN))) { return false; }
    const int32 Disagreeing[3] = { 1, 2, 8 };
    Seg->LowTokenPattern = TokensWith(Seg, { { 9, FVector2f(NaN, 0.25f) } });
    Seg->HighTokenPattern = TokensWith(Seg, { { 1, GreenDiffers }, { 2, BlueDiffers }, { 8, FVector2f(NaN, 0.25f) },
        { 9, FVector2f(LandedNaN, 0.25f) } });
    for (const int32 i : Disagreeing)
    {
        TestTrue(FString::Printf(TEXT("precondition: pixel %d would be labelled without the check"), i),
            Model.ClassOf(Seg->StencilAt(i), Seg->HighAt(i)) != 0 && Seg->TokensDisagreeAt(i));
    }
    TestTrue(TEXT("precondition: pixel 9 is labelled and its tokens agree"),
        Model.ClassOf(Seg->StencilAt(9), Seg->HighAt(9)) == 9 && !Seg->TokensDisagreeAt(9));
    Fake->Records.Reset();

    Seg->PerformCapture(LookupTiming(0));
    Deliver(Seg, 0, 1, /*bSecond*/ true);
    ExpectFrame(*this, *Fake, Seg, 0, Model, TEXT("disagreeing tokens"), /*bChecked*/ true);
    if (const FSensorOutputRecord* Raw = FindImage(*Fake, TEXT("raw"), 0))
    {
        TestEqual(TEXT("pixel 9, one not-a-number pattern on both sides, keeps its class 9"), Raw->Payload->GetLdr()[9],
            FColor(9, 9, 9, 255));
    }
    const int32* Delivered = Seg->DeliveredMismatch.Find(0);
    TestEqual(TEXT("the frame's InstanceMismatchPixels is the disagreeing pixels' number"), Delivered ? *Delivered : -99, 3);
    double Meta = -1.0;
    const TSharedPtr<FJsonObject> Root = FrameMetadata(*Fake, 0);
    TestTrue(TEXT("its metadata says instance_mismatch_pixels 3"),
        Root.IsValid() && Root->TryGetNumberField(TEXT("instance_mismatch_pixels"), Meta) && static_cast<int32>(Meta) == 3);
    static_cast<ISensorInterface*>(Seg)->ShutdownSensor();
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSSegLookupDisagreeingClassOnlyTest,
    "RealisticSensors.Segmentation.Lookup.DisagreeingClassOnlyPairIsUnlabelled", TestFlags)

bool FRSSegLookupDisagreeingClassOnlyTest::RunTest(const FString& Parameters)
{
    AddExpectedMessagePlain(DisagreeWarning, ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FRecordingSink> Fake(TEXT("rs_test_seg_lookup_disagree_class_only"));
    UTestQueuedSegSensor* Seg = MakeLookupSeg(Fx, { Fake.Name }, LookupFolder(TEXT("DisagreeClassOnly")));
    if (!TestTrue(TEXT("precondition: initialized, its stencil material writes the depth token"),
        Seg->IsInitialized() && Seg->MaterialWritesDepthTokenForTest())) { return false; }
    FLookupModel Model;
    Model.ClassOfInstance.SetNumZeroed(65280);
    Model.ClassOfInstance[1] = 7;
    FRsLabelTablesTestAccess::SetInstanceTables(WorldOf(Fx), Model.ClassOfInstance, /*Draws*/ 2);
    // High 255: the class-only pair (class 12, 0, 255); (1, 0): number 1, class 7.
    Seg->StencilPattern = { 12, 0, 255, 1, 12, 0, 255, 1 };
    Seg->HighPattern = { 255, 255, 255, 0, 255, 255, 255, 0 };
    // Pixel 0 (class 12, class-only): green differs; pixel 10 (class 255, class-only): blue differs.
    Seg->HighTokenPattern = TokensWith(Seg, { { 0, GreenDiffers }, { 10, BlueDiffers } });
    Fake->Records.Reset();

    Seg->PerformCapture(LookupTiming(0));
    Deliver(Seg, 0, 1, /*bSecond*/ true);
    ExpectFrame(*this, *Fake, Seg, 0, Model, TEXT("class-only pair, disagreeing"), /*bChecked*/ true);
    if (const FSensorOutputRecord* Raw = FindImage(*Fake, TEXT("raw"), 0))
    {
        TestEqual(TEXT("pixel 0, the class-only pair of class 12, is class 0"), Raw->Payload->GetLdr()[0], FColor(0, 0, 0, 255));
        TestEqual(TEXT("pixel 4, the same pair with agreeing tokens, is class 12 (the control)"), Raw->Payload->GetLdr()[4],
            FColor(12, 12, 12, 255));
    }
    const int32* Delivered = Seg->DeliveredMismatch.Find(0);
    TestEqual(TEXT("the frame's InstanceMismatchPixels"), Delivered ? *Delivered : -99, 2);
    static_cast<ISensorInterface*>(Seg)->ShutdownSensor();
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSSegLookupMismatchKeyTest,
    "RealisticSensors.Segmentation.Lookup.MismatchCountOnlyOnACheckedFrame", TestFlags)

bool FRSSegLookupMismatchKeyTest::RunTest(const FString& Parameters)
{
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FRecordingSink> Fake(TEXT("rs_test_seg_lookup_mismatch_key"));
    UTestQueuedSegSensor* Seg = MakeLookupSeg(Fx, { Fake.Name }, LookupFolder(TEXT("MismatchKey")));
    // Under -nullrhi too the default stencil material (MI_SemanticStencil, from M_SemanticStencil) loads and answers the
    // marker: without it no frame here would be checked.
    if (!TestTrue(TEXT("precondition: initialized, its default stencil material writes the depth token"),
        Seg->IsInitialized() && Seg->MaterialWritesDepthTokenForTest())) { return false; }
    Seg->GetCommonSettings().bExportFrameMetadata = true;
    USensorWorldSubsystem& WS = WorldOf(Fx);
    FRsLabelTablesTestAccess::SetInstanceTables(WS, { 0, 7 }, /*Draws*/ 1);
    Seg->StencilPattern = { 1 };
    Fake->Records.Reset();

    Seg->PerformCapture(LookupTiming(0));   // drawn once
    FRsLabelTablesTestAccess::MoveLabelGeneration(WS);
    FRsLabelTablesTestAccess::SetInstanceTables(WS, { 0, 7 }, /*Draws*/ 2);
    Seg->PerformCapture(LookupTiming(1));   // drawn twice, checked, tokens agree
    Seg->Config.bEnableInstanceOutput = false;
    Seg->PerformCapture(LookupTiming(2));   // drawn at rest
    Seg->Land(0);
    Seg->Land(1);
    Seg->LandInstance(1);
    Seg->Land(2);
    for (int64 Next = 3; Next < 6; ++Next) { Seg->PerformCapture(LookupTiming(Next)); }
    Seg->GetFramePipelineForTest().FlushFrameWorker();

    const TCHAR* Kind[3] = { TEXT("drawn once"), TEXT("drawn twice, tokens agree"), TEXT("drawn at rest") };
    const int32 Want[3] = { -1, 0, -1 };
    for (int64 Frame = 0; Frame < 3; ++Frame)
    {
        const int32* Delivered = Seg->DeliveredMismatch.Find(Frame);
        TestEqual(FString::Printf(TEXT("frame %lld (%s): InstanceMismatchPixels"), Frame, Kind[Frame]),
            Delivered ? *Delivered : -99, Want[Frame]);
        const TSharedPtr<FJsonObject> Meta = FrameMetadata(*Fake, Frame);
        if (!TestTrue(FString::Printf(TEXT("frame %lld's metadata was emitted"), Frame), Meta.IsValid())) { continue; }
        double Count = -1.0;
        const bool bHas = Meta->TryGetNumberField(TEXT("instance_mismatch_pixels"), Count);
        if (Want[Frame] < 0)
        {
            TestFalse(FString::Printf(TEXT("frame %lld (%s): no instance_mismatch_pixels"), Frame, Kind[Frame]), bHas);
        }
        else
        {
            TestTrue(FString::Printf(TEXT("frame %lld (%s): instance_mismatch_pixels 0"), Frame, Kind[Frame]),
                bHas && Count == 0.0);
        }
    }
    static_cast<ISensorInterface*>(Seg)->ShutdownSensor();
    return true;
}

// ----------------------------------------------------------------------------

namespace
{
    /** A Group segmentation sensor with instances under Fx's controller, session-end configs on, in a session the
     *  controller starts; the world's instance tables {0, 7} with Draws draws, set after the start (which numbers again).
     *  Null when the session did not start it as an instance reader. */
    UTestQueuedSegSensor* StartMismatchSession(FAutomationTestBase& Test, RealisticSensorsTests::FControllerFixture& Fx,
        UTestQueuedSegSensor* Seg, int32 Draws)
    {
        USensorWorldSubsystem& WS = WorldOf(Fx);
        Fx.Controller->StartCapturing();
        if (!Test.TestTrue(TEXT("precondition: the session started the sensor, one of the world's instance readers"),
            Seg->IsInitialized() && WS.IsInstanceReader(Seg)))
        {
            return nullptr;
        }
        Seg->SetClassColors(LutColor);
        FRsLabelTablesTestAccess::MoveLabelGeneration(WS);
        FRsLabelTablesTestAccess::SetInstanceTables(WS, { 0, 7 }, Draws);
        return Seg;
    }

    /** Capture one frame under Fx's controller; land it (its second picture too when bSecond). The frame number
     *  (a later session numbers its frames from 0 again); INDEX_NONE when nothing was captured. */
    int64 CaptureAndLand(RealisticSensorsTests::FControllerFixture& Fx, UTestQueuedSegSensor* Seg, bool bSecond)
    {
        const int32 Before = Seg->CapturedOrder.Num();
        Fx.Controller->CaptureNow();
        if (Seg->CapturedOrder.Num() == Before)
        {
            return INDEX_NONE;
        }
        const int64 Frame = Seg->CapturedOrder.Last();
        Seg->Land(Frame);
        if (bSecond) { Seg->LandInstance(Frame); }
        return Frame;
    }

    UTestQueuedSegSensor* MakeMismatchSessionSeg(RealisticSensorsTests::FControllerFixture& Fx, const FName SinkName)
    {
        Fx.Controller->Sinks = { SinkName };
        UTestQueuedSegSensor* Seg = MakeLookupSeg(Fx, {}, FString(), ESensorControlMode::Group);
        Seg->GetCommonSettings().bExportConfigMetadata = true;   // the session's configs, with their session_stats
        Fx.Controller->RegisterSensor(TScriptInterface<ISensorInterface>(Seg));
        Seg->StencilPattern = { 1, 0 };
        return Seg;
    }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSSegLookupSessionMismatchStatsTest,
    "RealisticSensors.Segmentation.Lookup.SessionStatsTotalTheMismatches", TestFlags)

bool FRSSegLookupSessionMismatchStatsTest::RunTest(const FString& Parameters)
{
    AddExpectedMessagePlain(DisagreeWarning, ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    RealisticSensorsTests::FControllerFixture Fx;
    WorldOf(Fx).bStartInstancesInTwoDraws = true;
    TScopedSink<FRecordingSink> Fake(TEXT("rs_test_seg_lookup_session_mismatch"));
    UTestQueuedSegSensor* Seg = MakeMismatchSessionSeg(Fx, Fake.Name);

    // Session 1, drawn twice: frame A disagrees on 3 pixels, frame B agrees.
    if (!StartMismatchSession(*this, Fx, Seg, /*Draws*/ 2)) { return false; }
    Seg->HighTokenPattern = TokensWith(Seg, { { 0, GreenDiffers }, { 5, BlueDiffers }, { 11, GreenDiffers } });
    const int64 A = CaptureAndLand(Fx, Seg, /*bSecond*/ true);
    const int64 B = CaptureAndLand(Fx, Seg, /*bSecond*/ true);   // its rendezvous gathers A with the tokens above
    Seg->GetFramePipelineForTest().FlushFrameWorker();
    TestTrue(TEXT("precondition: frame A was gathered before the tokens are made to agree"), Seg->Gathered.Contains(A));
    Seg->HighTokenPattern.Reset();
    Fx.Controller->StopCapturing();   // the drain gathers B, tokens agreeing
    const int32* MA = Seg->DeliveredMismatch.Find(A);
    const int32* MB = Seg->DeliveredMismatch.Find(B);
    TestTrue(TEXT("precondition: A disagreed on 3 pixels, B on none"), MA && *MA == 3 && MB && *MB == 0);
    TArray<TSharedPtr<FJsonObject>> Stats = ConfigSessionStats(*Fake);
    if (TestTrue(TEXT("session 1 wrote configs with session_stats"), Stats.Num() >= 2 && Stats.Last().IsValid()))
    {
        TestTrue(TEXT("session 1's first config has session_stats and no instance_mismatch_pixels"), Stats[0].IsValid()
            && !Stats[0]->HasField(TEXT("instance_mismatch_pixels")));
        double Pixels = -1.0, Frames = -1.0;
        TestTrue(TEXT("session 1's end: instance_mismatch_pixels 3"),
            Stats.Last()->TryGetNumberField(TEXT("instance_mismatch_pixels"), Pixels) && Pixels == 3.0);
        TestTrue(TEXT("session 1's end: instance_mismatch_frames 1"),
            Stats.Last()->TryGetNumberField(TEXT("instance_mismatch_frames"), Frames) && Frames == 1.0);
    }

    // Session 2, drawn once: no frame is checked.
    Fake->Records.Reset();
    if (!StartMismatchSession(*this, Fx, Seg, /*Draws*/ 1)) { return false; }
    TArray<TSharedPtr<FJsonObject>> StartStats = ConfigSessionStats(*Fake);
    if (TestTrue(TEXT("session 2's start wrote a config with session_stats"), StartStats.Num() >= 1 && StartStats.Last().IsValid()))
    {
        TestFalse(TEXT("session 2's start: back to no instance_mismatch_pixels"), StartStats.Last()->HasField(TEXT("instance_mismatch_pixels")));
        TestFalse(TEXT("session 2's start: back to no instance_mismatch_frames"), StartStats.Last()->HasField(TEXT("instance_mismatch_frames")));
    }
    Seg->HighTokenPattern = TokensWith(Seg, { { 0, GreenDiffers } });   // no second picture: nothing to compare
    const int64 C = CaptureAndLand(Fx, Seg, /*bSecond*/ false);
    Fx.Controller->StopCapturing();
    const int32* MC = Seg->DeliveredMismatch.Find(C);
    TestTrue(TEXT("precondition: session 2's frame was delivered, not checked"), MC && *MC == -1);
    Stats = ConfigSessionStats(*Fake);
    if (TestTrue(TEXT("session 2's end wrote a config with session_stats"), Stats.Num() >= 2 && Stats.Last().IsValid()))
    {
        TestFalse(TEXT("session 2's end, no frame checked: no instance_mismatch_pixels"), Stats.Last()->HasField(TEXT("instance_mismatch_pixels")));
        TestFalse(TEXT("session 2's end, no frame checked: no instance_mismatch_frames"), Stats.Last()->HasField(TEXT("instance_mismatch_frames")));
    }
    static_cast<ISensorInterface*>(Seg)->ShutdownSensor();
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSSegLookupMismatchWarnsOnceTest,
    "RealisticSensors.Segmentation.Lookup.MismatchWarnsOncePerSession", TestFlags)

bool FRSSegLookupMismatchWarnsOnceTest::RunTest(const FString& Parameters)
{
    // One in each of the two sessions, however many frames disagree.
    AddExpectedMessagePlain(DisagreeWarning, ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 2);
    RealisticSensorsTests::FControllerFixture Fx;
    WorldOf(Fx).bStartInstancesInTwoDraws = true;
    TScopedSink<FRecordingSink> Fake(TEXT("rs_test_seg_lookup_mismatch_warns"));
    UTestQueuedSegSensor* Seg = MakeMismatchSessionSeg(Fx, Fake.Name);
    Seg->HighTokenPattern = TokensWith(Seg, { { 3, BlueDiffers } });

    if (!StartMismatchSession(*this, Fx, Seg, /*Draws*/ 2)) { return false; }
    TArray<int64> Frames;
    for (int32 k = 0; k < 3; ++k) { Frames.Add(CaptureAndLand(Fx, Seg, /*bSecond*/ true)); }
    Fx.Controller->StopCapturing();
    int32 Disagreeing = 0;
    for (const int64 Frame : Frames)
    {
        const int32* M = Seg->DeliveredMismatch.Find(Frame);
        Disagreeing += M && *M == 1 ? 1 : 0;
    }
    TestEqual(TEXT("precondition: session 1 delivered three frames, each with one disagreeing pixel"), Disagreeing, 3);
    TArray<TSharedPtr<FJsonObject>> Stats = ConfigSessionStats(*Fake);
    double MismatchFrames = -1.0;
    TestTrue(TEXT("session 1's end: instance_mismatch_frames 3"), Stats.Num() > 0 && Stats.Last().IsValid()
        && Stats.Last()->TryGetNumberField(TEXT("instance_mismatch_frames"), MismatchFrames) && MismatchFrames == 3.0);

    if (!StartMismatchSession(*this, Fx, Seg, /*Draws*/ 2)) { return false; }
    const int64 Next = CaptureAndLand(Fx, Seg, /*bSecond*/ true);
    Fx.Controller->StopCapturing();
    const int32* M = Seg->DeliveredMismatch.Find(Next);
    TestTrue(TEXT("precondition: session 2's frame disagreed on one pixel"), M && *M == 1);
    static_cast<ISensorInterface*>(Seg)->ShutdownSensor();
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSSegLookupUncheckedMaterialTest,
    "RealisticSensors.Segmentation.Lookup.MaterialWithoutTheTokenJoinsUnchecked", TestFlags)

bool FRSSegLookupUncheckedMaterialTest::RunTest(const FString& Parameters)
{
    // Two frames drawn twice: one Warning (once per session, and once outside one: this Manual sensor's account runs
    // from its start), the "joined unchecked" Warning with this reason (its text is unique to that Warning).
    AddExpectedMessagePlain(NoParameterReason, ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    // The start applies a surface material (no post-process material is at hand without the marker): the base says so.
    AddExpectedMessagePlain(TEXT("is not a Post Process material"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FRecordingSink> Fake(TEXT("rs_test_seg_lookup_unchecked"));
    // Any material without the parameter DepthTokenScale, started with: the engine's default surface material.
    UTestQueuedSegSensor* Seg = MakeLookupSeg(Fx, { Fake.Name }, LookupFolder(TEXT("Unchecked")), ESensorControlMode::Manual,
        /*bInstances*/ true, UMaterial::GetDefaultMaterial(MD_Surface));
    if (!TestTrue(TEXT("precondition: initialized; the material it draws with does not write the token"),
        Seg->IsInitialized() && !Seg->MaterialWritesDepthTokenForTest())) { return false; }
    Seg->GetCommonSettings().bExportFrameMetadata = true;
    FLookupModel Model;
    Model.ClassOfInstance.SetNumZeroed(600);
    Model.ClassOfInstance[1] = 7;
    Model.ClassOfInstance[513] = 9;   // high 2, low 1
    FRsLabelTablesTestAccess::SetInstanceTables(WorldOf(Fx), Model.ClassOfInstance, /*Draws*/ 2);
    Seg->StencilPattern = { 1, 1, 0, 1 };
    Seg->HighPattern = { 2, 0, 0, 0 };
    Seg->HighTokenPattern = TokensWith(Seg, { { 0, GreenDiffers }, { 1, BlueDiffers }, { 5, GreenDiffers } });
    Fake->Records.Reset();

    Seg->PerformCapture(LookupTiming(0));
    Seg->PerformCapture(LookupTiming(1));
    Seg->Land(0);
    Seg->LandInstance(0);
    Seg->Land(1);
    Seg->LandInstance(1);
    for (int64 Next = 2; Next < 5; ++Next) { Seg->PerformCapture(LookupTiming(Next)); }
    Seg->GetFramePipelineForTest().FlushFrameWorker();
    for (int64 Frame = 0; Frame < 2; ++Frame)
    {
        // The join as before: the disagreeing pixels keep the class and instance of their bytes.
        ExpectFrame(*this, *Fake, Seg, Frame, Model, FString::Printf(TEXT("unchecked frame %lld"), Frame), /*bChecked*/ false);
        const int32* Delivered = Seg->DeliveredMismatch.Find(Frame);
        TestEqual(FString::Printf(TEXT("frame %lld: InstanceMismatchPixels -1 (not checked)"), Frame), Delivered ? *Delivered : -99, -1);
        const TSharedPtr<FJsonObject> Meta = FrameMetadata(*Fake, Frame);
        double Draws = -1.0;
        TestTrue(FString::Printf(TEXT("frame %lld: instance_draws 2 and no instance_mismatch_pixels"), Frame), Meta.IsValid()
            && Meta->TryGetNumberField(TEXT("instance_draws"), Draws) && Draws == 2.0
            && !Meta->HasField(TEXT("instance_mismatch_pixels")));
    }
    const TSharedRef<FJsonObject> Stats = Seg->SessionStatsForTest();
    TestFalse(TEXT("session_stats: no instance_mismatch_pixels"), Stats->HasField(TEXT("instance_mismatch_pixels")));
    TestFalse(TEXT("session_stats: no instance_mismatch_frames"), Stats->HasField(TEXT("instance_mismatch_frames")));
    static_cast<ISensorInterface*>(Seg)->ShutdownSensor();
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSSegLookupSceneColourMaterialTest,
    "RealisticSensors.Segmentation.Lookup.MaterialReadingTheSceneJoinsUnchecked", TestFlags)

bool FRSSegLookupSceneColourMaterialTest::RunTest(const FString& Parameters)
{
    // Two frames drawn twice: one Warning, naming the debug view's reason.
    AddExpectedMessagePlain(ReadsSceneReason, ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FRecordingSink> Fake(TEXT("rs_test_seg_lookup_reads_scene"));
    UTestQueuedSegSensor* Seg = MakeLookupSeg(Fx, { Fake.Name }, LookupFolder(TEXT("ReadsScene")));
    // The marker stays (the debug view is a switch on the same material); the seam says the compiled material also
    // reads the scene's colour. NOT covered here: a real material with bEnableSceneView on (no such asset in the suite).
    Seg->bMaterialReadsSceneColour = true;
    if (!TestTrue(TEXT("precondition: initialized, its stencil material carries the marker"),
        Seg->IsInitialized() && Seg->MaterialWritesDepthTokenForTest())) { return false; }
    Seg->GetCommonSettings().bExportFrameMetadata = true;
    FLookupModel Model;
    Model.ClassOfInstance.SetNumZeroed(600);
    Model.ClassOfInstance[1] = 7;
    Model.ClassOfInstance[513] = 9;   // high 2, low 1
    FRsLabelTablesTestAccess::SetInstanceTables(WorldOf(Fx), Model.ClassOfInstance, /*Draws*/ 2);
    Seg->StencilPattern = { 1, 1, 0, 1 };
    Seg->HighPattern = { 2, 0, 0, 0 };
    Seg->HighTokenPattern = TokensWith(Seg, { { 0, GreenDiffers }, { 1, BlueDiffers }, { 5, GreenDiffers } });
    Fake->Records.Reset();

    Seg->PerformCapture(LookupTiming(0));
    Seg->PerformCapture(LookupTiming(1));
    Seg->Land(0);
    Seg->LandInstance(0);
    Seg->Land(1);
    Seg->LandInstance(1);
    for (int64 Next = 2; Next < 5; ++Next) { Seg->PerformCapture(LookupTiming(Next)); }
    Seg->GetFramePipelineForTest().FlushFrameWorker();
    for (int64 Frame = 0; Frame < 2; ++Frame)
    {
        ExpectFrame(*this, *Fake, Seg, Frame, Model, FString::Printf(TEXT("debug-view frame %lld"), Frame), /*bChecked*/ false);
        const int32* Delivered = Seg->DeliveredMismatch.Find(Frame);
        TestEqual(FString::Printf(TEXT("frame %lld: InstanceMismatchPixels -1 (not checked)"), Frame), Delivered ? *Delivered : -99, -1);
        const TSharedPtr<FJsonObject> Meta = FrameMetadata(*Fake, Frame);
        TestTrue(FString::Printf(TEXT("frame %lld: no instance_mismatch_pixels"), Frame), Meta.IsValid()
            && !Meta->HasField(TEXT("instance_mismatch_pixels")));
    }
    const TSharedRef<FJsonObject> Stats = Seg->SessionStatsForTest();
    TestFalse(TEXT("session_stats: no instance_mismatch_pixels"), Stats->HasField(TEXT("instance_mismatch_pixels")));
    TestFalse(TEXT("session_stats: no instance_mismatch_frames"), Stats->HasField(TEXT("instance_mismatch_frames")));
    static_cast<ISensorInterface*>(Seg)->ShutdownSensor();
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSSegLookupCheckedNoImageTest,
    "RealisticSensors.Segmentation.Lookup.CheckedFrameWithNoImageIsCounted", TestFlags)

bool FRSSegLookupCheckedNoImageTest::RunTest(const FString& Parameters)
{
    AddExpectedMessagePlain(DisagreeWarning, ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FRecordingSink> Fake(TEXT("rs_test_seg_lookup_checked_no_image"));
    UTestQueuedSegSensor* Seg = MakeLookupSeg(Fx, { Fake.Name }, LookupFolder(TEXT("CheckedNoImage")));
    if (!TestTrue(TEXT("precondition: initialized, its stencil material writes the depth token"),
        Seg->IsInitialized() && Seg->MaterialWritesDepthTokenForTest())) { return false; }
    Seg->GetCommonSettings().bExportFrameMetadata = true;
    Seg->Outputs.Empty();   // no class, colour or instance image asked for (read at the capture)
    FRsLabelTablesTestAccess::SetInstanceTables(WorldOf(Fx), { 0, 7 }, /*Draws*/ 2);
    Seg->StencilPattern = { 1 };
    Seg->HighTokenPattern = TokensWith(Seg, { { 3, GreenDiffers }, { 12, BlueDiffers } });
    Fake->Records.Reset();

    Seg->PerformCapture(LookupTiming(0));
    Deliver(Seg, 0, 1, /*bSecond*/ true);
    const bool bAnyImage = Fake->Records.ContainsByPredicate([](const FSensorOutputRecord& R)
    {
        return R.HasFrame() && R.FrameNumber == 0 && R.GetKind() == ESensorRecordKind::LdrImage;
    });
    TestFalse(TEXT("precondition: frame 0 has no image"), bAnyImage);
    const int32* Delivered = Seg->DeliveredMismatch.Find(0);
    TestEqual(TEXT("the frame's InstanceMismatchPixels counts its 2 disagreeing pixels"), Delivered ? *Delivered : -99, 2);
    double Meta = -1.0;
    const TSharedPtr<FJsonObject> Root = FrameMetadata(*Fake, 0);
    TestTrue(TEXT("its metadata says instance_mismatch_pixels 2"),
        Root.IsValid() && Root->TryGetNumberField(TEXT("instance_mismatch_pixels"), Meta) && Meta == 2.0);
    static_cast<ISensorInterface*>(Seg)->ShutdownSensor();
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSSegLookupDrawnMaterialTest,
    "RealisticSensors.Segmentation.Lookup.MaterialAskedIsTheOneDrawn", TestFlags)

bool FRSSegLookupDrawnMaterialTest::RunTest(const FString& Parameters)
{
    // The start applies a surface material (no post-process material is at hand without the marker): the base says so.
    AddExpectedMessagePlain(TEXT("is not a Post Process material"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    AddExpectedMessagePlain(NoParameterReason, ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    RealisticSensorsTests::FControllerFixture Fx;
    TScopedSink<FRecordingSink> Fake(TEXT("rs_test_seg_lookup_drawn_material"));
    UMaterialInterface* Shipped = LoadObject<UMaterialInterface>(nullptr,
        TEXT("/RealisticSensors/Materials/MI_SemanticStencil.MI_SemanticStencil"));
    UTestQueuedSegSensor* Seg = NewObject<UTestQueuedSegSensor>(Fx.HostActor);
    {
        FSensorCommonSettings& Common = Seg->GetCommonSettings();
        Common.ControlMode = ESensorControlMode::Manual;
        Common.Sinks = { Fake.Name };
        Common.OutputPath = LookupFolder(TEXT("DrawnMaterial"));
        Common.bExportConfigMetadata = false;
        Common.bExportFrameMetadata = true;
        Seg->Config.bEnableInstanceOutput = true;
        Seg->Config.StencilMaterial = UMaterial::GetDefaultMaterial(MD_Surface);   // applied at the start: what is drawn
        Seg->bFakeInstancePass = true;
        Seg->bEnableVisualizationRT = false;
        Seg->ImageWidth = W;
        Seg->ImageHeight = H;
        Fx.HostActor->AddInstanceComponent(Seg);
        Seg->RegisterComponent();
        static_cast<ISensorInterface*>(Seg)->InitializeSensor();
    }
    if (!TestTrue(TEXT("precondition: initialized; the shipped material loads"), Seg->IsInitialized() && Shipped)) { return false; }
    Seg->SetClassColors(LutColor);
    Seg->Config.StencilMaterial = Shipped;   // written after the start, no restart: the renders still use the first
    FLookupModel Model;
    Model.ClassOfInstance.SetNumZeroed(600);
    Model.ClassOfInstance[1] = 7;
    Model.ClassOfInstance[513] = 9;   // high 2, low 1
    FRsLabelTablesTestAccess::SetInstanceTables(WorldOf(Fx), Model.ClassOfInstance, /*Draws*/ 2);
    Seg->StencilPattern = { 1, 1, 0, 1 };
    Seg->HighPattern = { 2, 0, 0, 0 };
    // The drawn material writes no token: the two pictures' green and blue would differ wherever the bytes do.
    Seg->HighTokenPattern = TokensWith(Seg, { { 0, GreenDiffers }, { 1, BlueDiffers }, { 5, GreenDiffers } });
    Fake->Records.Reset();

    Seg->PerformCapture(LookupTiming(0));
    Deliver(Seg, 0, 1, /*bSecond*/ true);
    ExpectFrame(*this, *Fake, Seg, 0, Model, TEXT("drawn material without the marker"), /*bChecked*/ false);
    const int32* Delivered = Seg->DeliveredMismatch.Find(0);
    TestEqual(TEXT("frame 0: InstanceMismatchPixels -1 (not checked)"), Delivered ? *Delivered : -99, -1);
    const TSharedPtr<FJsonObject> Meta = FrameMetadata(*Fake, 0);
    TestTrue(TEXT("frame 0: no instance_mismatch_pixels"), Meta.IsValid() && !Meta->HasField(TEXT("instance_mismatch_pixels")));
    static_cast<ISensorInterface*>(Seg)->ShutdownSensor();
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
