// A LiDAR whose frames a test can hold in the frame worker, lose, seed with points or look at as they are handed over,
// and a scene of boxes for it to scan. The capture, the pipeline and the delivery are the sensor's own.
#pragma once

#include "CoreMinimal.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/StaticMesh.h"
#include "Engine/StaticMeshActor.h"
#include "Engine/World.h"
#include "LiDARSensors/LiDARSensor.h"
#include "TestFrameWorkerOwner.h"
#include "TestLiDARSensor.generated.h"

UCLASS()
class UTestLiDARSensor : public ULiDARSensor
{
    GENERATED_BODY()

public:
    /** The points of the last frame handed over (every capture's, but a dropped or refused one's). */
    TArray<FLiDARPoint> HandedOver;
    /** When set, every frame is handed over with these points in place of its own. */
    TOptional<TArray<FLiDARPoint>> SeedPoints;
    /** Frames whose capture leaves no settings copy: refused. */
    TSet<int64> LoseCopyOf;
    /** The frame whose computing is held: it opens HoldStarted, then waits for HoldRelease without a bound (the test
     *  opens it). INDEX_NONE: none. */
    int64 HoldFrame = INDEX_NONE;
    FRSFrameWorkerGateRef HoldStarted = MakeShared<FRSFrameWorkerGate, ESPMode::ThreadSafe>();
    FRSFrameWorkerGateRef HoldRelease = MakeShared<FRSFrameWorkerGate, ESPMode::ThreadSafe>();

    const FReadbackRendezvous& GetRendezvous() const { return Pipeline.GetRendezvous(); }
    virtual void OnRecordingSessionEnded() override { Super::OnRecordingSessionEnded(); }   // public, as a camera sensor's

protected:
    virtual void RecordFrameSettings(int64 Frame) override
    {
        if (LoseCopyOf.Contains(Frame)) { Pipeline.ReleaseFrame(Frame); }   // the pipeline's was made just before
    }
    virtual FSensorFrameCompute MakeFrameCompute(FLiDARFrameInput&& Input) override
    {
        if (SeedPoints.IsSet())
        {
            Input.Points = SeedPoints.GetValue();
            Input.Description.PointCount = Input.Points.Num();
        }
        HandedOver = Input.Points;
        const int64 Frame = Input.Timing.FrameNumber;
        FSensorFrameCompute Compute = Super::MakeFrameCompute(MoveTemp(Input));
        if (Frame != HoldFrame) { return Compute; }
        return [Compute = MoveTemp(Compute), Started = HoldStarted, Release = HoldRelease]() mutable
        {
            Started->Open();
            Release->WaitUnbounded();
            return Compute();
        };
    }
};

namespace RealisticSensorsTests
{
    /** Four blocking boxes round the origin, 5 m out on +X, +Y, -X, -Y (in that order: the order
     *  a rotating scan that starts at azimuth 0 first meets them), each tagged with its own class
     *  (RS_Seg=10, 20, 30, 40) so a point's class says which box it hit. Each is the engine's cube
     *  mesh scaled to the box: the world labels MESH components from their tags while the LiDAR reads
     *  labels (RS ADR-0051), as segmentation always did. */
    struct FBoxScene
    {
        TArray<UStaticMeshComponent*> Boxes;

        explicit FBoxScene(UWorld* World)
        {
            UStaticMesh* Cube = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube"));   // 100 cm, centred
            const FVector Centres[] = { FVector(500, 0, 0), FVector(0, 500, 0), FVector(-500, 0, 0), FVector(0, -500, 0) };
            for (int32 i = 0; i < UE_ARRAY_COUNT(Centres); ++i)
            {
                AStaticMeshActor* Actor = World->SpawnActor<AStaticMeshActor>(Centres[i], FRotator::ZeroRotator);
                UStaticMeshComponent* Box = Actor->GetStaticMeshComponent();
                Box->SetMobility(EComponentMobility::Movable);   // before SetStaticMesh: a Static component refuses it
                Box->SetStaticMesh(Cube);
                const FVector Extent = i % 2 == 0 ? FVector(50, 300, 300) : FVector(300, 50, 300);
                Box->SetWorldScale3D(Extent / 50.0);
                Box->SetCollisionEnabled(ECollisionEnabled::QueryOnly);
                Box->SetCollisionResponseToAllChannels(ECR_Block);
                Actor->Tags.Add(FName(*FString::Printf(TEXT("RS_Seg=%d"), 10 * (i + 1))));
                Boxes.Add(Box);
            }
        }
    };
}
