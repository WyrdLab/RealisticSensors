// SegmentationDrawsCheckedTests.cpp — the two draws of a frame checked against each other, on a real GPU (RS ADR-0052
// decision 15): material, two renders, readbacks, join and delivery, with the draws made to disagree on purpose.
//
// PURPOSE
// A world with more than 255 instance numbers is drawn twice per frame, and the two bytes of a number are joined per
// pixel. Each draw's stencil material also writes, in green and blue, the depth of the labelled surface it saw (the
// token); a pixel whose tokens differ between the two pictures is written unlabelled and counted. The unit tests
// (RealisticSensors.Segmentation.Lookup.*) feed the join made-up pictures; these render them.
//
// THE SCENE (built by every test; the host and its sensor at the origin looking along +X, 128 x 128, FOV 90)
//   - 256 small labelled cubes of class 6 in a grid below the view's centre, 10 m out: with the two below, 258
//     labelled meshes, so the world hands out numbers above 255 and draws twice;
//   - P3_B_Other, class 4, a 2 m square face 8 m out to the right; an UNLABELLED cube (P3_E_Occluder) stands in front
//     of part of it, 4 m out;
//   - P3_D_Target, class 10, a 2 m square face at exactly 5 m along the view axis to the left, nothing behind it.
//   Instance numbers follow actor NAME order (USensorWorldSubsystem::RenumberInstances, FRsActorOrder), so the names
//   make them: P3_A_Fill_000 1, P3_B_Other 2, P3_C_Fill_001..255 3..257, P3_D_Target 258 = 1 x 256 + 2. The target's
//   low byte joined with a high byte of 0 is 2: Other, another class. Every number is asserted, not assumed.
//
//   Segmentation.DrawsChecked.MeshHiddenInSecondDrawIsUnlabelledAndCounted
//       Frame 1 captured normally; frame 2 with the target hidden during the capture's SECOND render only (the test
//       sensor UTestSecondDrawHidingSeg, TestPolledSensors.h, through the sensor's virtual RenderCapturePass). Frame
//       1: InstanceMismatchPixels 0, the target on N pixels (a floor asserted). Frame 2: exactly those N pixels
//       unlabelled (class 0, class 0's colour, a black instance pixel), every other pixel of the three images as in
//       frame 1, InstanceMismatchPixels and the metadata's instance_mismatch_pixels N, one Warning.
//   Segmentation.DrawsChecked.UncheckedJoinGivesTheHiddenMeshAnotherClass
//       The same two frames, frame 2 joined UNCHECKED (its bDrawsChecked set false through the test sensor before its
//       gather): the join as it was before decision 15 gives the target's N pixels Other's class and number (4; high
//       byte 0, low byte 2), silently: no count, no key, no Warning. What the first test catches.
//   Segmentation.DrawsChecked.TokenValuesInTheLandedPictures
//       The token's values, read once from the two landed pictures of frame 1 (copied as they reach the gather): on
//       the target's face, green = 500 cm x the drawn material's DepthTokenScale within one half-float step, blue =
//       frac(500 / 16) within two steps, red the low byte of 258 (2) in the first picture and the high byte (1) in the
//       second; where nothing is drawn, green and blue bit-equal in both pictures and red 0 (the engine's far depth is
//       out of a half-float's range: its value is the graphics API's business); where the unlabelled cube stands in
//       front of Other, red, green and blue 0 in both.
//       Tolerances: green is the depth times a power of two, so only the half-float rounding of a depth read back
//       from the custom-depth buffer (a float device depth, converted to a view distance) can move it, by at most one
//       step. Blue is a remainder within 16 cm: the same depth error, a divide and a frac in the shader's float
//       arithmetic, then the half rounding; two steps (at 0.25 a step is 0.000244, a depth error of 0.004 cm).
//       These are the only assertions with a tolerance: the join itself compares by bits.
//       NOTE: measured 2026-11-23 (D3D12, DepthTokenScale 1/2048): green 0.24401855 and blue 0.24987793 in both
//       pictures, each ONE step below 500/2048 and 0.25. Both fit a depth of about 499.998 cm converted to a half by
//       rounding toward zero, not to nearest (an inference from the two values, not read in the API's rules). Where
//       nothing is drawn, green read 65504 (0x7bff) and blue 0.
//
// Each seen red (2026-11-23, working-tree edits, undone): the first with the join's check switched off in
// MakeLookupImages (InstanceMismatchPixels -1 on every frame, the target's 698 pixels of class 4); the second with frame
// 2 joined checked (698 counted, the pixels unlabelled, the Warning); the third expecting green at 1/1024.
//
// Not tested: the shipped material's bEnableOcclusionCorrection switch OFF (no helper in the suite makes a material
// instance with a static switch changed).
//
// Each needs a REAL RHI: under -nullrhi nothing renders, so each says "NOT RUN" in a Warning and returns true (the
// full lane's cpp-gpu step, which runs the suite with -RenderOffScreen, fails a NOT RUN).
//
// HOW TO RUN — with a real RHI, as the full lane's cpp-gpu step runs the suite. From WSL, against the testbed:
//   "/mnt/c/Program Files/Epic Games/UE_5.8/Engine/Binaries/Win64/UnrealEditor-Cmd.exe" \
//     '<testbed>\RealisticSensorsTestbed.uproject' \
//     -unattended -RenderOffScreen -NoLiveCoding -NoTextureStreaming \
//     '-ExecCmds=Automation RunTests RealisticSensors.Segmentation.DrawsChecked;Quit' '-ReportExportPath=<scratch>\drawschecked'

#include "Misc/AutomationTest.h"
#include "../TestWorldHelpers.h"
#include "../TestSinkFakes.h"
#include "../TestPolledSensors.h"
#include "Components/StaticMeshComponent.h"
#include "Control/SensorWorldSubsystem.h"
#include "Core/SensorOutput.h"
#include "Dom/JsonObject.h"
#include "Engine/StaticMesh.h"
#include "Engine/StaticMeshActor.h"
#include "Materials/MaterialInterface.h"
#include "Math/Float16Color.h"
#include "Misc/App.h"
#include "Misc/Paths.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
    constexpr EAutomationTestFlags TestFlags =
        EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

    using RealisticSensorsTests::FRecordingSink;
    using RealisticSensorsTests::TScopedSink;

    constexpr int32 Res = 128;
    constexpr uint8 FillerClass = 6;
    constexpr uint8 OtherClass = 4;
    constexpr uint8 TargetClass = 10;
    constexpr int32 NumFillers = 256;
    constexpr uint32 OtherNumber = 2;
    constexpr uint32 TargetNumber = 258;   // high byte 1, low byte 2: Other's number
    /** The target's face, along the view axis (its centre 550 cm out, 100 cm deep). */
    constexpr float TargetFaceDepthCm = 500.0f;
    /** The fewest pixels the target must cover (about 650 by the geometry). */
    constexpr int32 TargetPixelFloor = 400;

    /** Pixels (column, row) well inside the target's face (at least 5 px from its edges by the geometry). */
    const FIntPoint FacePixels[] = { FIntPoint(38, 51), FIntPoint(30, 45), FIntPoint(45, 58) };
    /** Nothing in front, nothing behind. */
    const FIntPoint SkyPixel(64, 10);
    /** The unlabelled cube's face, with Other behind it. */
    const FIntPoint OccludedPixel(88, 50);
    /** Other's face beside the cube's silhouette, in the same row and in the same column: Other is behind
     *  OccludedPixel. */
    const FIntPoint OtherBesidePixels[] = { FIntPoint(93, 50), FIntPoint(88, 56) };

    int32 IndexOf(const FIntPoint& P) { return P.Y * Res + P.X; }

    /** The Warning a delivered frame 2 with disagreeing pixels says (once per session; RS ADR-0052 decision 15). */
    const TCHAR* const Frame2DisagreeWarning = TEXT("frame 2: the two instance draws disagree on");

    const TCHAR* const NotRunWarning = TEXT("NOT RUN: under NullRHI nothing renders, so this test checked nothing. It runs "
        "with a real RHI only: -RenderOffScreen (command at the top of SegmentationDrawsCheckedTests.cpp)");

    /** A cube actor named Name, Center and Scale as given (the engine's cube is 100 cm, centred), no collision, the
     *  label tag Tag when given. Mobility Movable BEFORE SetStaticMesh: a spawned actor's component is Static and
     *  refuses a mesh change. */
    AStaticMeshActor* SpawnCube(UWorld* World, UStaticMesh* Mesh, const FString& Name, const FVector& Center,
        const FVector& Scale, const TCHAR* Tag)
    {
        FActorSpawnParameters Params;
        Params.Name = FName(*Name);
        AStaticMeshActor* A = World->SpawnActor<AStaticMeshActor>(AStaticMeshActor::StaticClass(), FTransform::Identity, Params);
        if (!A)
        {
            return nullptr;
        }
        UStaticMeshComponent* SMC = A->GetStaticMeshComponent();
        SMC->SetMobility(EComponentMobility::Movable);
        SMC->SetStaticMesh(Mesh);
        SMC->SetCollisionEnabled(ECollisionEnabled::NoCollision);
        A->SetActorLocation(Center);
        A->SetActorScale3D(Scale);
        if (Tag) { A->Tags.Add(FName(Tag)); }
        return A;
    }

    /** One delivered frame's three images, as the sink got them. */
    struct FFrameImages
    {
        TArray<FColor> Class;
        TArray<FColor> Colour;
        TArray<FColor> Instance;
        bool bComplete = false;
    };

    FFrameImages ImagesOf(const FRecordingSink& Sink, int64 Frame)
    {
        FFrameImages Out;
        int32 Found = 0;
        for (const FSensorOutputRecord& R : Sink.Records)
        {
            if (!R.HasFrame() || R.FrameNumber != Frame || R.GetKind() != ESensorRecordKind::LdrImage)
            {
                continue;
            }
            TArray<FColor>* Dst = R.Channel == TEXT("raw") ? &Out.Class
                : R.Channel == TEXT("raw_colorized") ? &Out.Colour
                : R.Channel == TEXT("raw_instance") ? &Out.Instance : nullptr;
            if (Dst && Dst->Num() == 0)
            {
                *Dst = R.Payload->GetLdr();
                ++Found;
            }
        }
        Out.bComplete = Found == 3 && Out.Class.Num() == Res * Res && Out.Colour.Num() == Res * Res
            && Out.Instance.Num() == Res * Res;
        return Out;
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

    /** The instance pixel of a mesh numbered Number of class Class: (class, high byte, low byte). */
    FColor InstancePixel(uint8 Class, uint32 Number)
    {
        return FColor(Class, static_cast<uint8>(Number >> 8), static_cast<uint8>(Number & 0xFF), 255);
    }

    /** The scene above, a started test sensor in it, and synchronous captures of it (each delivered inside the call). */
    struct FDrawsCheckedScene
    {
        RealisticSensorsTests::FControllerFixture Fx;
        TScopedSink<FRecordingSink> Fake;
        UTestSecondDrawHidingSeg* Seg = nullptr;
        AStaticMeshActor* Target = nullptr;
        AStaticMeshActor* Other = nullptr;
        AStaticMeshActor* Occluder = nullptr;
        TArray<AStaticMeshActor*> Fillers;
        int64 PreviousNs = INDEX_NONE;

        explicit FDrawsCheckedScene(const TCHAR* SinkName) : Fake(SinkName) {}

        ~FDrawsCheckedScene()
        {
            if (Seg && Seg->IsInitialized())
            {
                static_cast<ISensorInterface*>(Seg)->ShutdownSensor();
            }
        }

        /** Spawn the scene, start the sensor, and assert the preconditions: the numbers, two draws, and a drawn
         *  material whose frames are checked.
         *  @return false (an Error added) when a precondition fails. */
        bool Build(FAutomationTestBase& Test, const TCHAR* Leaf)
        {
            UStaticMesh* Cube = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube"));
            if (!Test.TestNotNull(TEXT("the engine's cube loads"), Cube))
            {
                return false;
            }
            const FString FillerTag = FString::Printf(TEXT("RS_Seg=%d"), FillerClass);
            const FString OtherTag = FString::Printf(TEXT("RS_Seg=%d"), OtherClass);
            const FString TargetTag = FString::Printf(TEXT("RS_Seg=%d"), TargetClass);
            for (int32 i = 0; i < NumFillers; ++i)
            {
                // 16 x 16, 40 cm cubes, 10 m out, below the view's centre: nothing of them is behind the target or Other.
                // The first sorts before Other, the rest after it (names: the numbers in the file's header).
                const FString Name = FString::Printf(TEXT("P3_%s_Fill_%03d"), i == 0 ? TEXT("A") : TEXT("C"), i);
                Fillers.Add(SpawnCube(Fx.World, Cube, Name, FVector(1000.0, -750.0 + 100.0 * (i % 16), -150.0 - 50.0 * (i / 16)),
                    FVector(0.4), *FillerTag));
            }
            Other = SpawnCube(Fx.World, Cube, TEXT("P3_B_Other"), FVector(850, 300, 100), FVector(1, 2, 2), *OtherTag);
            Target = SpawnCube(Fx.World, Cube, TEXT("P3_D_Target"), FVector(550, -200, 100), FVector(1, 2, 2), *TargetTag);
            Occluder = SpawnCube(Fx.World, Cube, TEXT("P3_E_Occluder"), FVector(450, 150, 100), FVector(1, 0.5, 0.5), nullptr);
            if (!Test.TestTrue(TEXT("the scene spawned"), Other && Target && Occluder && !Fillers.Contains(nullptr)))
            {
                return false;
            }

            Seg = NewObject<UTestSecondDrawHidingSeg>(Fx.HostActor, TEXT("DrawsCheckedSeg"));
            FSensorCommonSettings& Common = Seg->GetCommonSettings();
            Common.ControlMode = ESensorControlMode::Manual;
            Common.Sinks = { Fake.Name };
            Common.OutputPath = FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir() / TEXT("RealisticSensorsTests")
                / TEXT("DrawsChecked") / Leaf);
            Common.bExportConfigMetadata = false;
            Common.bExportFrameMetadata = true;
            Common.MetadataSubfolder = TEXT("metadata");
            Seg->Config.bEnableInstanceOutput = true;
            Seg->bEnableVisualizationRT = false;
            Seg->ImageWidth = Res;
            Seg->ImageHeight = Res;
            Seg->FOVAngle = 90.0f;
            Fx.HostActor->AddInstanceComponent(Seg);
            Seg->RegisterComponent();
            static_cast<ISensorInterface*>(Seg)->InitializeSensor();   // protected on the segmentation sensor
            Seg->HideInSecondDraw = Target;

            USensorWorldSubsystem* WS = Fx.World->GetSubsystem<USensorWorldSubsystem>();
            if (!Test.TestTrue(TEXT("precondition: the sensor started, one of the world's instance readers"),
                WS && Seg->IsInitialized() && WS->IsInstanceReader(Seg)))
            {
                return false;
            }
            int32 WrongFillers = 0;
            for (int32 i = 0; i < NumFillers; ++i)
            {
                const uint32 Want = i == 0 ? 1u : static_cast<uint32>(i) + 2u;
                WrongFillers += WS->InstanceIDOfMesh(Fillers[i]->GetStaticMeshComponent()) != Want;
            }
            const uint32 OtherGot = WS->InstanceIDOfMesh(Other->GetStaticMeshComponent());
            const uint32 TargetGot = WS->InstanceIDOfMesh(Target->GetStaticMeshComponent());
            const bool bNumbers = Test.TestEqual(TEXT("precondition: P3_A_Fill_000 is 1, P3_C_Fill_<i> is i + 2 (wrong ones)"),
                    WrongFillers, 0)
                & Test.TestEqual(TEXT("precondition: Other's number, in name order"), static_cast<int32>(OtherGot),
                    static_cast<int32>(OtherNumber))
                & Test.TestEqual(TEXT("precondition: the target's number, in name order (above 255; low byte = Other's)"),
                    static_cast<int32>(TargetGot), static_cast<int32>(TargetNumber))
                & Test.TestEqual(TEXT("precondition: the unlabelled cube has no number"),
                    static_cast<int32>(WS->InstanceIDOfMesh(Occluder->GetStaticMeshComponent())), 0)
                & Test.TestEqual(TEXT("precondition: the world draws twice"), WS->InstanceDraws(), 2);
            // Decision 15 checks a frame only when the drawn material carries the marker and its compiled shaders read
            // only depth and stencil: otherwise this would test the unchecked join.
            const bool bChecked = Test.TestTrue(TEXT("precondition: the drawn stencil material carries DepthTokenScale above 0"),
                    Seg->MaterialWritesDepthTokenForTest())
                & Test.TestTrue(TEXT("precondition: its compiled shaders read only depth and stencil"),
                    Seg->MaterialShadersForTest() == ESegStencilShaders::ReadsOnlyDepthAndStencil);
            return bNumbers && bChecked;
        }

        /** Capture Frame synchronously: rendered, read back, gathered, joined and delivered inside the call. */
        void Capture(int64 Frame)
        {
            FSensorTimingInfo Timing = FSensorTimingInfo::AtCapture(Frame, 1.0 + 0.1 * Frame, PreviousNs);
            PreviousNs = Timing.CaptureEndNs;
            Timing.bSynchronous = true;
            Seg->PerformCapture(Timing);
            Seg->GetFramePipelineForTest().FlushFrameWorker();
        }
    };

    /** Frames 0 (not data: a first capture), 1 (normal) and 2 (the target hidden in its second draw), delivered; their
     *  images in A and B; the target's pixels in frame 1 (its instance pixel). False (an Error added) when an image is
     *  missing or the target covers fewer than TargetPixelFloor pixels. */
    bool CaptureHiddenPair(FAutomationTestBase& Test, FDrawsCheckedScene& S, FFrameImages& A, FFrameImages& B,
        TArray<bool>& IsTarget, int32& N)
    {
        S.Seg->HideInFrames.Add(2);
        for (int64 Frame = 0; Frame < 3; ++Frame)
        {
            S.Capture(Frame);
        }
        A = ImagesOf(*S.Fake, 1);
        B = ImagesOf(*S.Fake, 2);
        if (!Test.TestTrue(TEXT("frames 1 and 2 delivered their class, colour and instance images"), A.bComplete && B.bComplete))
        {
            return false;
        }
        Test.TestEqual(TEXT("frame 2's second render ran with the target hidden, and no other"), S.Seg->RendersHidden, 1);
        const FColor TargetPx = InstancePixel(TargetClass, TargetNumber);
        IsTarget.Init(false, Res * Res);
        N = 0;
        for (int32 i = 0; i < Res * Res; ++i)
        {
            IsTarget[i] = A.Instance[i] == TargetPx;
            N += IsTarget[i];
        }
        Test.AddInfo(FString::Printf(TEXT("frame 1: the target covers N = %d pixels"), N));
        return Test.TestTrue(FString::Printf(TEXT("frame 1: the target covers %d pixels (floor %d)"), N, TargetPixelFloor),
            N >= TargetPixelFloor);
    }

    /** Frame 1 shows the scene as built: Other on its face, at least 200 fillers each on pixels of its own number,
     *  and nothing labelled at the sky pixel. */
    void ExpectSceneInFrameOne(FAutomationTestBase& Test, const FFrameImages& A)
    {
        int32 OtherPx = 0;
        TSet<uint32> FillerNumbers;
        for (int32 i = 0; i < Res * Res; ++i)
        {
            const FColor& P = A.Instance[i];
            OtherPx += P == InstancePixel(OtherClass, OtherNumber);
            if (P.R == FillerClass) { FillerNumbers.Add(P.G * 256u + P.B); }
        }
        Test.AddInfo(FString::Printf(TEXT("frame 1: Other on %d px, %d fillers seen by their own numbers"), OtherPx,
            FillerNumbers.Num()));
        Test.TestTrue(FString::Printf(TEXT("frame 1: Other is seen (%d px)"), OtherPx), OtherPx >= 100);
        Test.TestTrue(FString::Printf(TEXT("frame 1: %d of the %d fillers are seen, each by its own number"),
            FillerNumbers.Num(), NumFillers), FillerNumbers.Num() >= 200);
        Test.TestEqual(TEXT("frame 1: nothing labelled at the sky pixel"), A.Class[IndexOf(SkyPixel)], FColor(0, 0, 0, 255));
    }

    /** Every pixel of B's three images against A's: a target pixel as Want gives it, every other pixel equal. */
    void ExpectTargetPixelsOnly(FAutomationTestBase& Test, const FFrameImages& A, const FFrameImages& B,
        const TArray<bool>& IsTarget, const FColor& WantClass, const FColor& WantColour, const FColor& WantInstance,
        const TCHAR* What)
    {
        int32 WrongTarget = 0;
        int32 WrongElsewhere = 0;
        for (int32 i = 0; i < Res * Res; ++i)
        {
            const FColor Got[3] = { B.Class[i], B.Colour[i], B.Instance[i] };
            const FColor Want[3] = { IsTarget[i] ? WantClass : A.Class[i], IsTarget[i] ? WantColour : A.Colour[i],
                IsTarget[i] ? WantInstance : A.Instance[i] };
            for (int32 k = 0; k < 3; ++k)
            {
                if (Got[k] == Want[k]) { continue; }
                if (WrongTarget + WrongElsewhere == 0)
                {
                    Test.AddError(FString::Printf(TEXT("%s: frame 2 pixel (%d, %d) image %d = %s, want %s (%s)"), What,
                        i % Res, i / Res, k, *Got[k].ToString(), *Want[k].ToString(),
                        IsTarget[i] ? TEXT("a target pixel") : TEXT("as in frame 1")));
                }
                ++(IsTarget[i] ? WrongTarget : WrongElsewhere);
            }
        }
        Test.TestEqual(FString::Printf(TEXT("%s: the target's pixels of frame 2 as wanted (wrong values)"), What), WrongTarget, 0);
        Test.TestEqual(FString::Printf(TEXT("%s: every other pixel of frame 2 equals frame 1's (wrong values)"), What),
            WrongElsewhere, 0);
    }

    /** A half's bits as an ordered integer for a non-negative half: the steps between two of them. */
    int32 HalfSteps(const FFloat16& Got, float Want)
    {
        return FMath::Abs(static_cast<int32>(Got.Encoded) - static_cast<int32>(FFloat16(Want).Encoded));
    }

    /** The 8-bit value a channel holds as V / 255, as the join decodes it. */
    int32 Byte(const FFloat16& V)
    {
        return FMath::RoundToInt(FMath::Clamp(V.GetFloat() * 255.0f, 0.0f, 255.0f));
    }
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSSegDrawsCheckedHiddenTest,
    "RealisticSensors.Segmentation.DrawsChecked.MeshHiddenInSecondDrawIsUnlabelledAndCounted", TestFlags)

bool FRSSegDrawsCheckedHiddenTest::RunTest(const FString& Parameters)
{
    // FApp::CanEverRender is false under -nullrhi (it parses the flag), and needs no RHI module link.
    if (!FApp::CanEverRender())
    {
        AddWarning(NotRunWarning);
        return true;
    }
    // Frame 2's disagreement, once (a Manual sensor outside any session: its account runs from its start).
    AddExpectedMessagePlain(Frame2DisagreeWarning, ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
    FDrawsCheckedScene S(TEXT("rs_test_seg_draws_checked_hidden"));
    if (!S.Build(*this, TEXT("Hidden")))
    {
        return false;
    }
    FFrameImages A, B;
    TArray<bool> IsTarget;
    int32 N = 0;
    if (!CaptureHiddenPair(*this, S, A, B, IsTarget, N))
    {
        return false;
    }
    ExpectSceneInFrameOne(*this, A);
    const int32* Mismatch1 = S.Seg->DeliveredMismatch.Find(1);
    const int32* Mismatch2 = S.Seg->DeliveredMismatch.Find(2);
    TestEqual(TEXT("frame 1 was checked and its draws agree: InstanceMismatchPixels 0"), Mismatch1 ? *Mismatch1 : -99, 0);
    TestEqual(TEXT("frame 2: InstanceMismatchPixels is the target's pixels, N"), Mismatch2 ? *Mismatch2 : -99, N);
    AddInfo(FString::Printf(TEXT("InstanceMismatchPixels: frame 0 %d, frame 1 %d, frame 2 %d"),
        S.Seg->DeliveredMismatch.Contains(0) ? S.Seg->DeliveredMismatch[0] : -99, Mismatch1 ? *Mismatch1 : -99, Mismatch2 ? *Mismatch2 : -99));
    // Unlabelled: class 0, class 0's colour (frame 1's at the sky pixel, where nothing is labelled), no instance.
    ExpectTargetPixelsOnly(*this, A, B, IsTarget, FColor(0, 0, 0, 255), A.Colour[IndexOf(SkyPixel)], FColor(0, 0, 0, 255),
        TEXT("checked"));
    const TSharedPtr<FJsonObject> Meta1 = FrameMetadata(*S.Fake, 1);
    const TSharedPtr<FJsonObject> Meta2 = FrameMetadata(*S.Fake, 2);
    if (TestTrue(TEXT("frames 1 and 2 wrote their metadata"), Meta1.IsValid() && Meta2.IsValid()))
    {
        TestEqual(TEXT("frame 2's metadata: instance_draws 2"), Meta2->GetIntegerField(TEXT("instance_draws")), 2);
        TestEqual(TEXT("frame 1's metadata: instance_mismatch_pixels 0"),
            Meta1->HasField(TEXT("instance_mismatch_pixels")) ? Meta1->GetIntegerField(TEXT("instance_mismatch_pixels")) : -99, 0);
        TestEqual(TEXT("frame 2's metadata: instance_mismatch_pixels N"),
            Meta2->HasField(TEXT("instance_mismatch_pixels")) ? Meta2->GetIntegerField(TEXT("instance_mismatch_pixels")) : -99, N);
    }
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSSegDrawsCheckedUncheckedTest,
    "RealisticSensors.Segmentation.DrawsChecked.UncheckedJoinGivesTheHiddenMeshAnotherClass", TestFlags)

bool FRSSegDrawsCheckedUncheckedTest::RunTest(const FString& Parameters)
{
    if (!FApp::CanEverRender())
    {
        AddWarning(NotRunWarning);
        return true;
    }
    FDrawsCheckedScene S(TEXT("rs_test_seg_draws_checked_unchecked"));
    if (!S.Build(*this, TEXT("Unchecked")))
    {
        return false;
    }
    S.Seg->JoinUncheckedFrames.Add(2);
    FFrameImages A, B;
    TArray<bool> IsTarget;
    int32 N = 0;
    if (!CaptureHiddenPair(*this, S, A, B, IsTarget, N))
    {
        return false;
    }
    ExpectSceneInFrameOne(*this, A);
    const int32* Mismatch2 = S.Seg->DeliveredMismatch.Find(2);
    TestEqual(TEXT("frame 2, joined unchecked: no count (InstanceMismatchPixels -1)"), Mismatch2 ? *Mismatch2 : -99, -1);
    // The first draw saw the target (low byte 2), the second nothing (high byte 0): number 2, Other's, and its class.
    const int32 OtherAt = A.Instance.IndexOfByKey(InstancePixel(OtherClass, OtherNumber));
    if (!TestTrue(TEXT("precondition: Other is seen in frame 1 (its colour)"), OtherAt != INDEX_NONE))
    {
        return false;
    }
    ExpectTargetPixelsOnly(*this, A, B, IsTarget, FColor(OtherClass, OtherClass, OtherClass, 255), A.Colour[OtherAt],
        InstancePixel(OtherClass, OtherNumber), TEXT("unchecked"));
    const TSharedPtr<FJsonObject> Meta2 = FrameMetadata(*S.Fake, 2);
    if (TestTrue(TEXT("frame 2 wrote its metadata"), Meta2.IsValid()))
    {
        TestEqual(TEXT("frame 2's metadata: instance_draws 2"), Meta2->GetIntegerField(TEXT("instance_draws")), 2);
        TestFalse(TEXT("frame 2's metadata: no instance_mismatch_pixels (not checked)"),
            Meta2->HasField(TEXT("instance_mismatch_pixels")));
    }
    return true;
}

// ----------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRSSegDrawsCheckedTokenTest,
    "RealisticSensors.Segmentation.DrawsChecked.TokenValuesInTheLandedPictures", TestFlags)

bool FRSSegDrawsCheckedTokenTest::RunTest(const FString& Parameters)
{
    if (!FApp::CanEverRender())
    {
        AddWarning(NotRunWarning);
        return true;
    }
    FDrawsCheckedScene S(TEXT("rs_test_seg_draws_checked_token"));
    if (!S.Build(*this, TEXT("Token")))
    {
        return false;
    }
    S.Capture(0);
    S.Capture(1);
    const FFrameImages A = ImagesOf(*S.Fake, 1);
    const FSensorReadbackFrame* First = S.Seg->LandedFirst.Find(1);
    const FSensorReadbackFrame* Second = S.Seg->LandedSecond.Find(1);
    const int32 Bytes = Res * Res * static_cast<int32>(sizeof(FFloat16Color));
    auto IsHalfPicture = [Bytes](const FSensorReadbackFrame* F)
    {
        return F && F->Format == ESensorReadbackFormat::Hdr16f && F->Width == Res && F->Height == Res && F->Bytes.Num() == Bytes;
    };
    if (!TestTrue(TEXT("frame 1 delivered its images"), A.bComplete)
        || !TestTrue(TEXT("frame 1's two pictures landed as RGBA16f, 128 x 128"), IsHalfPicture(First) && IsHalfPicture(Second)))
    {
        return false;
    }
    const FFloat16Color* Low = reinterpret_cast<const FFloat16Color*>(First->Bytes.GetData());
    const FFloat16Color* High = reinterpret_cast<const FFloat16Color*>(Second->Bytes.GetData());

    float Scale = 0.0f;
    UMaterialInterface* Drawn = S.Seg->DrawnStencilMaterialForTest();
    if (!TestTrue(TEXT("the drawn material answers DepthTokenScale above 0"), Drawn
        && Drawn->GetScalarParameterValue(FMaterialParameterInfo(TEXT("DepthTokenScale")), Scale) && Scale > 0.0f))
    {
        return false;
    }
    AddInfo(FString::Printf(TEXT("DepthTokenScale %.10g (1/%g)"), Scale, 1.0f / Scale));
    const float WantGreen = TargetFaceDepthCm * Scale;
    const float WantBlue = FMath::Frac(TargetFaceDepthCm / 16.0f);
    for (const FIntPoint& P : FacePixels)
    {
        const int32 i = IndexOf(P);
        if (!TestEqual(FString::Printf(TEXT("precondition: (%d, %d) is on the target in frame 1"), P.X, P.Y), A.Instance[i],
            InstancePixel(TargetClass, TargetNumber)))
        {
            continue;
        }
        for (const FFloat16Color* Pic : { Low, High })
        {
            const TCHAR* Which = Pic == Low ? TEXT("first") : TEXT("second");
            TestTrue(FString::Printf(TEXT("(%d, %d), %s picture: green %.8g is 500 cm x DepthTokenScale = %.8g within one "
                "half-float step"), P.X, P.Y, Which, Pic[i].G.GetFloat(), WantGreen), HalfSteps(Pic[i].G, WantGreen) <= 1);
            TestTrue(FString::Printf(TEXT("(%d, %d), %s picture: blue %.8g is frac(500 / 16) = %.8g within two half-float "
                "steps"), P.X, P.Y, Which, Pic[i].B.GetFloat(), WantBlue), HalfSteps(Pic[i].B, WantBlue) <= 2);
        }
        AddInfo(FString::Printf(TEXT("(%d, %d): first picture R %g G %.8g B %.8g, second R %g G %.8g B %.8g"), P.X, P.Y,
            Low[i].R.GetFloat(), Low[i].G.GetFloat(), Low[i].B.GetFloat(), High[i].R.GetFloat(), High[i].G.GetFloat(),
            High[i].B.GetFloat()));
        TestEqual(FString::Printf(TEXT("(%d, %d): red of the first picture is the low byte of 258"), P.X, P.Y), Byte(Low[i].R),
            static_cast<int32>(TargetNumber & 0xFF));
        TestEqual(FString::Printf(TEXT("(%d, %d): red of the second picture is the high byte of 258"), P.X, P.Y), Byte(High[i].R),
            static_cast<int32>(TargetNumber >> 8));
    }

    const int32 Sky = IndexOf(SkyPixel);
    TestEqual(TEXT("precondition: nothing labelled at the sky pixel in frame 1"), A.Class[Sky], FColor(0, 0, 0, 255));
    TestEqual(TEXT("sky: green bit-equal in both pictures"), static_cast<int32>(Low[Sky].G.Encoded), static_cast<int32>(High[Sky].G.Encoded));
    TestEqual(TEXT("sky: blue bit-equal in both pictures"), static_cast<int32>(Low[Sky].B.Encoded), static_cast<int32>(High[Sky].B.Encoded));
    TestTrue(FString::Printf(TEXT("sky: red 0 in both pictures (%g, %g)"), Low[Sky].R.GetFloat(), High[Sky].R.GetFloat()),
        Low[Sky].R.GetFloat() == 0.0f && High[Sky].R.GetFloat() == 0.0f);
    AddInfo(FString::Printf(TEXT("sky: green %g, blue %g (half bits 0x%04x, 0x%04x)"), Low[Sky].G.GetFloat(),
        Low[Sky].B.GetFloat(), Low[Sky].G.Encoded, Low[Sky].B.Encoded));

    for (const FIntPoint& P : OtherBesidePixels)
    {
        TestEqual(FString::Printf(TEXT("precondition: Other is seen at (%d, %d), beside the unlabelled cube"), P.X, P.Y),
            A.Instance[IndexOf(P)], InstancePixel(OtherClass, OtherNumber));
    }
    const int32 Occ = IndexOf(OccludedPixel);
    TestEqual(TEXT("precondition: the unlabelled cube's pixel is unlabelled in frame 1"), A.Class[Occ], FColor(0, 0, 0, 255));
    for (const FFloat16Color* Pic : { Low, High })
    {
        TestTrue(FString::Printf(TEXT("unlabelled cube in front of Other, %s picture: red, green and blue 0 (%g, %g, %g)"),
            Pic == Low ? TEXT("first") : TEXT("second"), Pic[Occ].R.GetFloat(), Pic[Occ].G.GetFloat(), Pic[Occ].B.GetFloat()),
            Pic[Occ].R.GetFloat() == 0.0f && Pic[Occ].G.GetFloat() == 0.0f && Pic[Occ].B.GetFloat() == 0.0f);
    }
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
