// ThermalUseRecipes.h — which warm spots a kind of object has when it is in use, and where they lie (RS ADR-0062).
//
// A RECIPE ("Car", "Generator") is data in an asset: a list of PARTS (the hood, the exhaust, the wheels), each with the words
// a model may name it by, a place to guess where it names none, and its warm spots. PlaceRecipe puts one on a model.
#pragma once

#include "CoreMinimal.h"
#include "Engine/DataAsset.h"
#include "Thermal/ThermalUse.h"
#include "ThermalUseRecipes.generated.h"

/** What kind of part a recipe's part is. */
UENUM(BlueprintType)
enum class EThermalUsePartKind : uint8
{
    /** One part, or several that are alike: every one the model names gets the spots. */
    Part,
    /** The wheels: a named one must be as large as a wheel is and lie in or at the vehicle, one that is named twice counts
     *  once, and each corner of the vehicle without one gets a guessed one. */
    Wheels,
};

/** One warm spot of a recipe's part: its law, and its place and size as shares of the part's box. The box's axes are X to the
 *  vehicle's front, Y to its right and Z up; a wheel's are its disc (X and Y) and its axle (Z). */
USTRUCT(BlueprintType)
struct REALISTICSENSORS_API FThermalUseRecipeSpot : public FThermalUseLaw
{
    GENERATED_BODY()

    /** Its middle, from the middle of the part's box: 1 is the box's face, -1 the opposite one. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Thermal|Use")
    FVector Place = FVector::ZeroVector;

    /** Half its size along its own axes, as a share of the half size the part's box has along them: 1 is as large as the box.
     *  Above 1 it reaches past it, as a spot must on a thin part. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Thermal|Use")
    FVector HalfSize = FVector::OneVector;

    /** How it is turned against the part's box: a picture on an upright pipe looks out to one side. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Thermal|Use")
    FRotator Turn = FRotator::ZeroRotator;
};

/** A part of an object that is warm in use. */
USTRUCT(BlueprintType)
struct REALISTICSENSORS_API FThermalUsePart
{
    GENERATED_BODY()

    /** Its name in the log. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Thermal|Use")
    FName Name;

    /** One part, or the wheels. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Thermal|Use")
    EThermalUsePartKind Kind = EThermalUsePartKind::Part;

    /** What a model may call it: a component, bone or socket whose name holds one of these words is the part. Upper and lower
     *  case are the same. A mesh that is hidden when the recipe is placed is no part. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Thermal|Use")
    TArray<FString> Words;

    /** A name that holds one of these is not the part, whatever else it holds: a steering wheel is no wheel. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Thermal|Use")
    TArray<FString> NotWords;

    /** Where the model names no such part, or names it by a bone that does not show its size, guess it. Off: it is then left out. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Thermal|Use")
    bool bGuess = true;

    /** The middle of the guess: from the vehicle's nose, its left side and its bottom, as shares of its length, width and
     *  height. The wheels have their own. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Thermal|Use", meta = (EditCondition = "Kind == EThermalUsePartKind::Part && bGuess"))
    FVector GuessPlace = FVector(0.5);

    /** Half the size of the part's box, as shares of the vehicle's length, width and height. Where an empty marker or a socket
     *  names the part it is that box too, times the marker's own scale (not that of the bones above it). */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Thermal|Use", meta = (EditCondition = "Kind == EThermalUsePartKind::Part"))
    FVector GuessHalfSize = FVector(0.5);

    /** Its warm spots. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Thermal|Use")
    TArray<FThermalUseRecipeSpot> Spots;
};

/** The warm spots of one kind of object in use. */
USTRUCT(BlueprintType)
struct REALISTICSENSORS_API FThermalUseRecipe
{
    GENERATED_BODY()

    /** Its name, as an RS_ThermalUse= tag or a use component's Recipe gives it. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Thermal|Use")
    FName Name;

    /** The labels it stands for: an object of such a class, as segmentation names it ("Car"), gets this recipe by itself once it
     *  is seen to drive (RS ADR-0064). Upper and lower case are the same. Empty: by its name alone. A project's recipe that takes a
     *  name of the plugin's takes its labels too: its own list counts, an empty one as well. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Thermal|Use")
    TArray<FString> ForLabels;

    /** @param Label  The class name of a label.
     *  @return Whether it is one of ForLabels. */
    bool StandsFor(const FString& Label) const;

    /** Where its numbers come from, and which of them are guesses. Not read by anything. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Thermal|Use", meta = (MultiLine = "true"))
    FString Note;

    /** Its parts. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Thermal|Use")
    TArray<FThermalUsePart> Parts;
};

/**
 * UThermalUseRecipes — the recipes for objects in use, by name (RS ADR-0062).
 *
 * The plugin brings one with Car and ElectricCar. A project makes its own (a Data Asset of this class) and names it in
 * UThermalWorldSubsystem::UseRecipes: its recipes come beside the plugin's, and one of the same name takes its place.
 */
UCLASS(BlueprintType)
class REALISTICSENSORS_API UThermalUseRecipes : public UDataAsset
{
    GENERATED_BODY()

public:
    /** The recipes. Of two with one name the first counts. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Thermal|Use")
    TArray<FThermalUseRecipe> Recipes;

    /**
     * The recipe of a name.
     * @param Name  The name; upper and lower case are the same.
     * @return The recipe, or null. Not to be kept: an edit of the asset moves it.
     */
    const FThermalUseRecipe* Find(FName Name) const;

    /** How often an editor changed any such asset: an object that was placed at another count is placed again. */
    static int32 Edits;

#if WITH_EDITOR
    virtual void PostEditChangeProperty(FPropertyChangedEvent& Event) override;
#endif
};

namespace RS::Thermal::Use
{
    /** The shortest side of a box a recipe is placed on, cm: a flat mesh that is turned measures a hair above 0. */
    inline constexpr double MinSide_cm = 1.0;
    /** The least half size of a named part's box, cm: a spot is a share of it, and a sheet of metal has no depth. */
    inline constexpr double MinPartHalf_cm = 2.0;
    /** How many wheels one object can have. */
    inline constexpr int32 MaxWheels = 9;

    /**
     * Turn a vehicle's own directions (X to the front, Z up) into the actor's.
     * @param Front  Which way of the actor's axes the front points.
     * @return The rotation.
     */
    REALISTICSENSORS_API FQuat FrontRotation(EThermalUseFront Front);

    /** A component, bone or socket of a model, in the actor's own axes from its pivot, cm. */
    struct FModelPart
    {
        FName Name;
        /** What it is, for the log: component, bone, socket. */
        const TCHAR* Kind = TEXT("component");
        FVector Center = FVector::ZeroVector;
        /** Half its box along the actor's axes, turned by Turn: of a mesh, and of what a bone moves (BoxOfBone). 0 for a marker or a
         *  socket, which has no size. */
        FVector HalfExtent = FVector::ZeroVector;
        /** A marker's own turn, or how far a bone has turned its part from where it was made; and a marker's own scale. */
        FQuat Turn = FQuat::Identity;
        FVector Scale = FVector::OneVector;
        /** It is neither a mesh nor an empty marker: a camera, a lamp, a sound. Such a one can be a wheel's place, as it always
         *  could, and names no other part: a camera called HoodCam is no hood. */
        bool bOther = false;
        /** A bone nothing tells the size of: Center is the hinge its part turns on, never the part's middle. The part lies where
         *  the recipe guesses it, and rides on the bone. */
        bool bHinge = false;
    };

    /**
     * Whether a name is one the recipe's part goes by.
     * @param Part  The recipe's part.
     * @param Name  A component's, bone's or socket's name.
     * @return True when it holds one of the part's words and none of those that rule it out.
     */
    REALISTICSENSORS_API bool GoesBy(const FThermalUsePart& Part, const FString& Name);

    /**
     * Which end of a vehicle a wheel belongs to, by its name.
     * @param Part  The recipe's wheels.
     * @param Name  A name that goes by them (GoesBy).
     * @return 1 at the front (wheel_front_left, WheelFL, Tire_F_R), -1 at the rear (rear, back, RL, br), 0 when it does not say.
     */
    REALISTICSENSORS_API int32 EndOfWheel(const FThermalUsePart& Part, const FString& Name);

    /**
     * Which way a vehicle's front points, by the parts it names: from its rear wheels to its front ones; where its wheels do not
     * say, the way that brings the others nearest to where the recipe has them (a hood lies in front, an exhaust behind).
     * @param Recipe  The recipe.
     * @param Box     The model's own box in the actor's axes, cm.
     * @param Parts   Everything the model may name a part by, as PlaceRecipe takes it.
     * @return The axis, or nothing when no part says.
     */
    REALISTICSENSORS_API TOptional<EThermalUseFront> FrontByParts(const FThermalUseRecipe& Recipe, const FBox& Box, TConstArrayView<FModelPart> Parts);

    /**
     * A recipe's spots, placed on a model. What the model names lies where it is; the rest is guessed from the proportions of
     * its box, or left out where the recipe says so.
     * @param Recipe     The recipe.
     * @param Box        The model's own box in the actor's axes, cm.
     * @param Front      Which way its front points.
     * @param Parts      Everything the model may name a part by: components, then bones, then sockets.
     * @param OutPlaces  One text for each part and wheel: what named it, or that it is guessed or left out.
     * @return The spots, each with its transform in the ACTOR's axes from its pivot and RidesOn as it goes; none for a box with
     *         no size (MinSide_cm).
     */
    REALISTICSENSORS_API TArray<FThermalUseSpot> PlaceRecipe(const FThermalUseRecipe& Recipe, const FBox& Box, EThermalUseFront Front,
                                                             TConstArrayView<FModelPart> Parts, TArray<FString>& OutPlaces);
}
