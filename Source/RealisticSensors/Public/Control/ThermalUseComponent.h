#pragma once

#include "CoreMinimal.h"
#include "Components/ActorComponent.h"
#include "Thermal/ThermalDriving.h"
#include "Thermal/ThermalPrint.h"
#include "Thermal/ThermalUse.h"
#include "ThermalUseComponent.generated.h"

class USceneComponent;
class UTexture;
class UThermalUseRecipes;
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
 * wheel centres, exhaust and underbody, each a soft warm spot on the object's own surface. Which spots, and where on the
 * model, a recipe says (RS ADR-0062; UThermalUseRecipes).
 *
 * It holds the state of use (engine on or off, speed) and how far each spot has followed it. The spots move on the
 * world's THERMAL clock (UThermalWorldSubsystem): with that clock frozen nothing changes after the start, which is a
 * settled one, at the speed the actor is first seen to move at (MeasureSpeed). A steady-state solve or a spin-up leaves
 * them as they are: the state of use is declared, not solved for.
 * Material mode draws the spots; stencil mode does not.
 *
 * It also holds the actor's PRINTS (RS ADR-0063), which have nothing to do with the state of use: what touched the actor
 * leaves its warmth there, which blurs and fades on the same clock. UThermalWorldSubsystem::AddThermalPrint adds one, and
 * makes a component without a recipe where the actor has none.
 *
 * One tag on the actor makes one (UThermalWorldSubsystem::RescanActorForThermalTags):
 *   RS_ThermalUse=<recipe>[,engine=on|off][,speed=<km/h>][,parked=<minutes>][,rise=<factor>][,front=+x|-x|+y|-y]
 *   RS_ThermalUse=off
 * A labelled car without that tag gets one by itself once it is seen to drive (RS ADR-0064; StartAsSeen).
 * An actor carries one component; a second one on the same actor is not read. Of several good tags the first counts,
 * and a tag on an actor whose component was made by hand overrides that component's settings.
 */
UCLASS(ClassGroup = "RealisticSensors", meta = (BlueprintSpawnableComponent))
class REALISTICSENSORS_API UThermalUseComponent : public UActorComponent
{
    GENERATED_BODY()

public:
    UThermalUseComponent();

    /** The recipe whose spots it carries, by name (UThermalUseRecipes): Car, ElectricCar, or one of the project's own. They
     *  are placed on the actor's meshes when they are first needed. None: the Spots below. */
    UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Realistic Sensors|Thermal|Use", meta = (GetOptions = "RecipeOptions"))
    FName Recipe = TEXT("Car");

    /** Which way of the actor's own axes the vehicle's front points; read when a recipe is placed. */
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

    /** Its spots when Recipe is None, at most 240 (RS::Thermal::Use::MaxSpots). A recipe does not read them, and the
     *  editor does not let them be changed then (CanEditChange).
     *  The list may change at any time: a spot whose name stays keeps its warmth, a new name starts settled. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Thermal|Use")
    TArray<FThermalUseSpot> Spots;

    /**
     * The speed the spots follow now.
     * @return SpeedOverride_kmh, or the measured speed, km/h.
     */
    UFUNCTION(BlueprintCallable, Category = "Realistic Sensors|Thermal|Use")
    float GetSpeed_kmh() const;

    /**
     * Change the state of use. The spots then follow it on the thermal clock, from the state they had before: a change
     * that comes before the first picture starts them at the state declared until now. An object that is warm by its label
     * is from now on as this says: its engine no longer goes on and off by itself.
     * @param bEngine    The engine runs (bEngineOn).
     * @param Speed_kmh  SpeedOverride_kmh; below 0: the speed the actor is seen to move at.
     * @param Rise       RiseScale.
     */
    UFUNCTION(BlueprintCallable, Category = "Realistic Sensors|Thermal|Use")
    void SetUse(bool bEngine, float Speed_kmh, float Rise);

    /**
     * Make it a car that was parked some time ago after a town drive: its engine goes off and every spot takes the
     * rise it has then. As SetUse, it ends what the label does.
     * @param Minutes  How long ago; below 0 or not finite: nothing changes.
     * @return False when nothing changed.
     */
    UFUNCTION(BlueprintCallable, Category = "Realistic Sensors|Thermal|Use")
    bool SetParkedSince(float Minutes);

    /**
     * Each spot's rise now.
     * @return One reading per spot; empty while a recipe finds no visible mesh to place its spots on.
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
     *
     * Of an object that is warm by its label it also sees whether it drives and which way round it is (StartAsSeen).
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

    /**
     * Take the settings of a tag, or of what stands for one; the spots start over.
     * @param Tag  The settings; without a recipe it has the spots of its own list.
     */
    void TakeUse(const RS::Thermal::Use::FUseTag& Tag);

    /**
     * Start as the vehicle its label says it is, seen to drive (RS ADR-0064): settled at the speed of its first second, its front by the parts it
     * names, else by the way it drives. From then on its engine idles while it stands, goes off once it has stood for
     * UThermalWorldSubsystem::LabelledVehicleIdle_min of the thermal clock, and runs again when it drives; its front is turned
     * round once it has driven a clear way, and more, the other way (FDriving::Front).
     * @param InLabel   The class name of its label.
     * @param InRecipe  The recipe that stands for it.
     * @param Seen      What was seen of its movement.
     */
    void StartAsSeen(const FString& InLabel, FName InRecipe, const RS::Thermal::Use::FDriving& Seen);

    /** @return Whether it is warm by its label, and nothing has been said about it since: no tag, SetUse or SetParkedSince. */
    bool IsByLabel() const { return !Label.IsEmpty(); }

    /** @return Whether it was warm by its label and nothing is left of it: it stands, its engine is off and no spot is warmer than what is around it. */
    bool IsColdAgain() const;

    /**
     * Whether a way of an actor's own axes is the way a vehicle of its shape drives.
     * @param Actor  The actor.
     * @param Way    The way.
     * @return False across its length; true along it, and for a model as wide as it is long or without a visible mesh.
     */
    static bool DrivesAlongItsLength(const AActor& Actor, EThermalUseFront Way);

    /** The text of the tag last applied; empty: none. */
    FString AppliedTag;
    /** An RS_ThermalUse=off tag that was on it is gone. */
    void NoLongerOff() { bOff = false; }
    /** Made for a tag: it goes when the tag goes, unless it holds prints. */
    bool bMadeByTag = false;
    /** Made for a print: it goes with its last one. */
    bool bMadeForPrints = false;

    /**
     * Take a print. Where the object is full, the faintest goes for it: MaxPrintsBeside of them beside its spots, and
     * Print::MaxOnOnePlace that reach one place. The new one counts too: where it is the faintest, all that were there stay.
     * @param Print       What touched it.
     * @param Id          Its number.
     * @param On          The component it lies on.
     * @param Socket      The bone or socket of that it rides on; none: the component itself.
     * @param World       Its place and turn in the world now: Z out of the surface; the middle of a strip, its X toward To.
     * @param HalfExtent_cm Half its size along these axes.
     * @param Touched     What was touched.
     * @param WhyNot      Why it is not kept, in words; untouched when it is.
     * @return False when it is not kept: it is the faintest, or nothing of it is left to see (Print::GoneShare).
     */
    bool AddPrint(const FThermalPrint& Print, int32 Id, const USceneComponent& On, FName Socket, const FTransform& World,
                  const FVector& HalfExtent_cm, const RS::Thermal::Print::FTouched& Touched, FString& WhyNot);

    /**
     * Take prints away.
     * @param Id  The one with this number; 0: all.
     * @return How many went.
     */
    int32 RemovePrints(int32 Id = 0);

    /**
     * What a name stands for on an actor: one of its components, or a bone or socket of one.
     * @param Actor         The actor.
     * @param Name          The name.
     * @param OutComponent  The component; written only on success.
     * @param OutSocket     The bone or socket of it; none: the component itself.
     * @return False when the actor has no part of that name.
     */
    static bool FindPart(const AActor& Actor, FName Name, const USceneComponent*& OutComponent, FName& OutSocket);

    /** @return How many prints it holds. */
    int32 NumPrints() const { return Prints.Num(); }

    /** @return Whether it has anything to draw or a use to follow: a recipe or spots that no tag switched off, or prints. */
    bool HoldsAnything() const { return (!bOff && (!Recipe.IsNone() || Spots.Num() > 0)) || Prints.Num() > 0; }

    /** @return How many heat lines its spots and prints take (RS::Thermal::Use::LinesFor). A recipe is placed first. */
    int32 NumLines();

    /**
     * The spots, then the prints from the oldest on, as this instant's picture draws them, at the pose the actor has now.
     * @param ColumnOf  Gives the column of the index picture for a type name of the sensor's library, or INDEX_NONE.
     * @return They, with their world transforms; a print's Place is INDEX_NONE.
     */
    TArray<RS::Thermal::Use::FDrawnSpot> DrawnSpots(TFunctionRef<int32(FName)> ColumnOf);

    /**
     * The pictures its spots and prints have for a shape.
     * @param Out  Gets each, once.
     */
    void AddPictures(TArray<UTexture*>& Out);

    /** @return How many spots it carries, drawn now or not. A recipe is placed first, or the first picture of an object would
     *  be given room for none. */
    int32 NumSpots();

    virtual void OnRegister() override;
    virtual void OnUnregister() override;
#if WITH_EDITOR
    virtual void PostEditChangeProperty(FPropertyChangedEvent& Event) override;
    virtual bool CanEditChange(const FProperty* Property) const override;
#endif

private:
    /** @return None and the names of the recipes there are: the choices of Recipe in the editor. */
    UFUNCTION()
    TArray<FName> RecipeOptions() const;

    /** Take a step of the world into Driving: its engine runs again when it drives, and it is turned round when it drove more the other way. */
    void SeeDriving(double Dt_s);
    /** Place a recipe's spots and give every spot its first state, once. When the list in force changed since, a spot
     *  whose name stays keeps its state, and a new one starts settled.
     *  @return False while there is nothing to place them on, and while a tag says off. */
    bool EnsureStarted();
    /** Give every spot the rise it has after a long time of what the object does now. */
    void Settle();
    /** @return The box of an actor's visible meshes in its own axes, without its scale, cm; not valid without one. */
    static FBox ModelBox(const AActor& Actor);
    /** Place the recipe's spots on the actor's meshes (Placed). A box they cannot be placed on (none, or without a size)
     *  is judged once, and again when it is another box.
     *  @return False with no recipe of that name, no visible mesh or one without a size. */
    bool Place();
    /** What the actor's components are now, as one number: another when one comes, goes, is hidden or shown. */
    uint32 PartsKey() const;
    /** Let the recipe be placed again, and every spot start over, at the next need. */
    void StartOver();
    /** The spots in force: the recipe's, or the hand-made list's first MaxSpots. */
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

    /** A print, as it stands now. */
    struct FHeldPrint
    {
        /** Shape, edge, temperature and time between the ends are read from here on; its places and its picture are not. */
        FThermalPrint Is;
        /** Null once somebody has deleted it by force. */
        TWeakObjectPtr<UTexture> Picture;
        int32 Id = 0;
        FRide Ride;
        /** Its place and turn on what it rides on. */
        FTransform Local;
        FVector HalfExtent_cm = FVector::OneVector;
        /** How long ago the touch ended, s of the thermal clock; for a strip, at its newer end. */
        double Age_s = 0.0;
        double Diffusivity_m2_per_s = 0.0;
        TSharedPtr<const RS::Thermal::Print::FFade> Fade;

        double ShareAt(double Since_s) const;
        RS::Thermal::Use::FDrawnSpot Drawn() const;
    };
    /** From the oldest on. */
    TArray<FHeldPrint> Prints;
    /** Their pictures, kept from garbage collection. */
    UPROPERTY(Transient)
    TArray<TObjectPtr<UTexture>> PrintPictures;
    /** Take away the prints that Gone names. @return How many. */
    int32 RemovePrintsIf(TFunctionRef<bool(const FHeldPrint&)> Gone);
    bool bSaidPrintGone = false;

    /** The recipe's spots on this actor, once bPlaced. A UPROPERTY for their pictures. */
    UPROPERTY(Transient)
    TArray<FThermalUseSpot> Placed;
    bool bPlaced = false;
    /** The assets with the recipes, held from the first try to place one: neither the next car nor the next try waits for the disk. */
    UPROPERTY(Transient)
    TArray<TObjectPtr<UThermalUseRecipes>> RecipesInUse;
    /** UThermalUseRecipes::Edits when they were loaded; none yet: INDEX_NONE. */
    int32 RecipesAtEdit = INDEX_NONE;
    /** PartsKey when the recipe found no part at all on the actor. */
    uint32 NothingOn = 0;
    /** The recipe the log has said that of. */
    FName SaidNothing;
    /** The recipe a line has said there is none of. */
    FName SaidNoRecipe;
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

    /** An RS_ThermalUse=off tag on a component made by hand: its spots are not there. */
    bool bOff = false;
    /** The class name of the label it is warm by; empty: not so (IsByLabel). */
    FString Label;
    /** What is seen of its movement, while it is warm by its label. */
    RS::Thermal::Use::FDriving Driving;
    /** How much longer its spots settle at the speed it is seen at, s of the world's clock. */
    double SettleFor_s = 0.0;
    /** How long it has stood with its engine on, s of the thermal clock. */
    double Stood_s = 0.0;
    /** Its front is where the parts it names have it, and is not turned; it was turned round. For the log too. */
    bool bFrontByParts = false, bTurned = false;

    TWeakObjectPtr<UThermalWorldSubsystem> CachedSubsystem;
};
