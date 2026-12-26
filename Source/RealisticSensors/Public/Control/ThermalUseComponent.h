#pragma once

#include "CoreMinimal.h"
#include "Components/ActorComponent.h"
#include "Thermal/ThermalUse.h"
#include "ThermalUseComponent.generated.h"

class USceneComponent;
class UThermalWorldSubsystem;

/** One spot of a use component as it is now. */
USTRUCT(BlueprintType)
struct FThermalUseReading
{
    GENERATED_BODY()

    /** The spot's name, as its list gives it. */
    UPROPERTY(BlueprintReadOnly, Category = "Realistic Sensors|Thermal|Use")
    FName Name;

    /** Its rise now, °C, at the warmest point of the spot. */
    UPROPERTY(BlueprintReadOnly, Category = "Realistic Sensors|Thermal|Use")
    float Rise_C = 0.0f;

    /** False while the part it rides on is gone: it is not drawn then. */
    UPROPERTY(BlueprintReadOnly, Category = "Realistic Sensors|Thermal|Use")
    bool bOnItsPart = true;
};

/**
 * UThermalUseComponent — an object in use looks warm to the thermal camera (RS ADR-0061): a car's bonnet, grille, tyres,
 * wheel centres, exhaust and underbody, each a soft warm spot on the object's own surface.
 *
 * It holds the state of use (engine on or off, speed) and how far each spot has followed it. The spots move on the
 * world's THERMAL clock (UThermalWorldSubsystem): with that clock frozen nothing changes after the start, which is a
 * settled one, at the speed the actor is first seen to move at (MeasureSpeed). A steady-state solve or a spin-up leaves
 * them as they are: the state of use is declared, not solved for.
 * Material mode draws the spots; stencil mode does not.
 *
 * One tag on the actor makes one (UThermalWorldSubsystem::RescanActorForThermalTags):
 *   RS_ThermalUse=Car[,engine=on|off][,speed=<km/h>][,parked=<minutes>][,rise=<factor>][,front=+x|-x|+y|-y]
 * An actor carries one component; a second one on the same actor is not read. Of several good tags the first counts,
 * and a tag on an actor whose component was made by hand overrides that component's settings.
 */
UCLASS(ClassGroup = "RealisticSensors", meta = (BlueprintSpawnableComponent))
class REALISTICSENSORS_API UThermalUseComponent : public UActorComponent
{
    GENERATED_BODY()

public:
    UThermalUseComponent();

    /** Which spots it carries, and where: a preset places its own on the actor's meshes when it is first needed. */
    UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Realistic Sensors|Thermal|Use")
    EThermalUsePreset Preset = EThermalUsePreset::Car;

    /** Which way of the actor's own axes the vehicle's front points; read by the presets. */
    UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Realistic Sensors|Thermal|Use")
    EThermalUseFront Front = EThermalUseFront::PlusX;

    /** The engine runs: the spots that need it are warm, or on their way there. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Thermal|Use")
    bool bEngineOn = true;

    /** The speed the spots follow, km/h. Below 0: the speed the actor is seen to move at. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Thermal|Use")
    float SpeedOverride_kmh = -1.0f;

    /** A factor on every rise. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Thermal|Use", meta = (ClampMin = "0.0"))
    float RiseScale = 1.0f;

    /** 0 or more: it starts as a car parked that many minutes ago after a town drive, its engine off. Below 0: it
     *  starts settled at the state of use given above. */
    UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Realistic Sensors|Thermal|Use")
    float StartParked_min = -1.0f;

    /** The spots of EThermalUsePreset::Custom, at most 240 (RS::Thermal::Use::MaxSpots). A preset does not read them.
     *  The list may change at any time: a spot whose name stays keeps its warmth, a new name starts settled. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Thermal|Use", meta = (EditCondition = "Preset == EThermalUsePreset::Custom"))
    TArray<FThermalUseSpot> Spots;

    /**
     * The speed the spots follow now.
     * @return SpeedOverride_kmh, or the measured speed, km/h.
     */
    UFUNCTION(BlueprintCallable, Category = "Realistic Sensors|Thermal|Use")
    float GetSpeed_kmh() const;

    /**
     * Change the state of use. The spots then follow it on the thermal clock, from the state they had before: a change
     * that comes before the first picture starts them at the state declared until now.
     * @param bEngine    The engine runs (bEngineOn).
     * @param Speed_kmh  SpeedOverride_kmh; below 0: the speed the actor is seen to move at.
     * @param Rise       RiseScale.
     */
    UFUNCTION(BlueprintCallable, Category = "Realistic Sensors|Thermal|Use")
    void SetUse(bool bEngine, float Speed_kmh, float Rise);

    /**
     * Make it a car that was parked some time ago after a town drive: its engine goes off and every spot takes the
     * rise it has then.
     * @param Minutes  How long ago; below 0 or not finite: nothing changes.
     * @return False when nothing changed.
     */
    UFUNCTION(BlueprintCallable, Category = "Realistic Sensors|Thermal|Use")
    bool SetParkedSince(float Minutes);

    /**
     * Each spot's rise now.
     * @return One reading per spot; empty while a preset finds no visible mesh to place its spots on.
     */
    UFUNCTION(BlueprintCallable, Category = "Realistic Sensors|Thermal|Use")
    TArray<FThermalUseReading> GetSpotRises();

    /**
     * Let the spots follow the state of use for a while. The subsystem calls it as its thermal clock moves.
     * @param Dt_s  Seconds of the thermal clock.
     */
    void Advance(double Dt_s);

    /**
     * Take the actor's movement since the last call into the measured speed: smoothed over about a second, a jump
     * (more than 100 m/s) not counted. The subsystem calls it every world tick.
     *
     * The first speed seen is taken as it is, and the spots settle at it once more, whatever the thermal clock does: a
     * car that drives already when a recording starts is warm as driven, under a frozen clock too. Not where a speed or
     * a parking time was given, nor after SetUse.
     * @param Dt_s  Seconds of the world's own clock.
     */
    void MeasureSpeed(float Dt_s);

    /**
     * Take what an RS_ThermalUse= tag asks for. The same text again changes nothing, so a rescan of the actor's tags
     * neither starts the spots over nor undoes what was set since.
     * @param Tag   What the tag asks for.
     * @param Text  The tag's text.
     * @return True when the text was a new one: the spots then start over.
     */
    bool ApplyTag(const RS::Thermal::Use::FUseTag& Tag, const FString& Text);

    /** The text of the tag last applied; empty: none. */
    FString AppliedTag;
    /** Made for a tag: it goes when the tag goes. */
    bool bMadeByTag = false;

    /**
     * The spots as this instant's picture draws them, at the pose the actor has now.
     * @param ColumnOf  Gives the column of the index picture for a type name of the sensor's library, or INDEX_NONE.
     * @return The spots with their world transforms.
     */
    TArray<RS::Thermal::Use::FDrawnSpot> DrawnSpots(TFunctionRef<int32(FName)> ColumnOf);

    /** @return How many spots it carries, drawn now or not. */
    int32 NumSpots() const { return Active().Num(); }

    virtual void OnRegister() override;
    virtual void OnUnregister() override;

private:
    /** Place a preset's spots and give every spot its first state, once. When the list in force changed since, a spot
     *  whose name stays keeps its state, and a new one starts settled.
     *  @return False while there is nothing to place them on. */
    bool EnsureStarted();
    /** Place the preset's spots on the actor's meshes (Placed). A box they cannot be placed on (none, or without a size)
     *  is judged once, and again when it is another box.
     *  @return False with no visible mesh or one without a size. */
    bool Place();
    /** The spots in force: the preset's, or the hand-made list's first MaxSpots. */
    TConstArrayView<FThermalUseSpot> Active() const;
    RS::Thermal::Use::FDrive Drive() const;

    /** What a name of a spot stands for on the actor. */
    struct FRide
    {
        TWeakObjectPtr<const USceneComponent> Component;
        /** A bone or socket of it, or none. */
        FName Socket;

        bool IsThere() const;
        /** Its place and turn in the world, no scale. */
        FTransform Transform() const;
    };
    /** @return False when the actor has no part of that name; no name stands for its root. */
    bool FindRide(FName Name, FRide& Out) const;

    /** A spot of the list in force, as it stands now. */
    struct FLive
    {
        /** The spot's own Name and RidesOn when this was made: how a change of the list is seen. */
        FName Name, RidesOn;
        RS::Thermal::Use::FState State;
        FRide Ride;
    };
    /** Find the spot's part, again when it is gone. @return False while the actor has none of that name. */
    bool FollowPart(FLive& Spot);

    TArray<FThermalUseSpot> Placed;
    /** One for each spot in force (Active), in its order. */
    TArray<FLive> Live;
    bool bStarted = false;
    /** The box no spots could be placed on. */
    TOptional<FBox> RefusedBox;
    bool bSaidNoMesh = false, bSaidNoSize = false;
    /** The parts a line has said are gone. */
    TSet<FName> SaidGone;

    float MeasuredSpeed_kmh = 0.0f;
    TOptional<FVector> LastLocation;
    /** How many measured steps still settle the spots at the speed seen in them.
     *  NOTE: two, not one: a sequence can move its car from where the level has it to where its track starts within the
     *  first step, and under a frozen clock that false speed would stay for the whole recording. The second step sets
     *  it right. */
    static constexpr int32 SettlingSteps = 2;
    int32 StepsToSettle = SettlingSteps;

    TWeakObjectPtr<UThermalWorldSubsystem> CachedSubsystem;
};
