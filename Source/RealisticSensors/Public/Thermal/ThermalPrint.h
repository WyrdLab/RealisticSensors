// ThermalPrint.h — prints (RS ADR-0063): the warmth a touch leaves behind, which blurs and fades.
//
// Whoever adds a print says what touched where, how warm it was and for how long. How the print fades is worked out from
// that and from the material that was touched:
//
//   share    w(t): how far the touched surface has moved toward the toucher's temperature, 0 to 1, t seconds after the touch
//            ended. One calculation of heat along the depth (FFade): a slab with air on both faces, touched on one of them by
//            a thick body of the toucher's own material.
//   blur     the outline spreads in the surface by sigma = sqrt(2 x diffusivity x t) (Spread).
//
// At a pixel a print pulls the surface toward the toucher's temperature, T = T + w x (T_touch - T), the oldest print first
// (ThermalUse.h, HeatAt_C). UThermalWorldSubsystem::AddThermalPrint is the door in, UThermalUseComponent holds an actor's
// prints and lets them age on the thermal clock.
#pragma once

#include "CoreMinimal.h"
#include "Thermal/ThermalUse.h"
#include "ThermalPrint.generated.h"

struct FMaterialTypeEntry;
struct FMaterialThermal;
enum class EThermalMaterialPreset : uint8;

/** What touched, for how much heat it holds and gives. */
UENUM(BlueprintType)
enum class EThermalToucher : uint8
{
    /** A hand, a foot, an animal. */
    Skin,
    /** A metal can with a drink in it: counted as the water in it, since its wall is too thin to matter. */
    Can,
};

/** The shape of a print. */
UENUM(BlueprintType)
enum class EThermalPrintShape : uint8
{
    /** Everything within a ball, whichever way it faces. */
    Ball,
    /** A rectangle on the surface. */
    Box,
    /** A round patch on the surface. */
    Cylinder,
    /** The outline of a picture, laid on as PictureLay says. */
    Picture,
    /** A rectangle laid along a stretch from Position to To, which was touched at Position first. */
    Strip,
};

/** A touch, and where it was. It is over when it is added: the print starts at its full share (or Ago_s later). */
USTRUCT(BlueprintType)
struct REALISTICSENSORS_API FThermalPrint
{
    GENERATED_BODY()

    /** Its outline. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Thermal|Print")
    EThermalPrintShape Shape = EThermalPrintShape::Box;

    /** What Position, Normal and To count from: the name of one of the actor's components, or of a bone or socket of its
     *  meshes, in cm along its own axes (its scale is not read). None: the world. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Thermal|Print")
    FName On;

    /** The point that was touched, on the surface: the middle of the print; for a strip the older end of it. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Thermal|Print")
    FVector Position = FVector::ZeroVector;

    /** The way out of the surface there. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Thermal|Print")
    FVector Normal = FVector::UpVector;

    /** How far the print is turned on the surface, degrees, clockwise for who looks at the surface. At 0 its upper edge lies
     *  toward the world's up, on a floor or a ceiling toward the world's +X. A strip and a ball do not read it. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Thermal|Print")
    float Turn_deg = 0.0f;

    /** Half its size, cm: to the right, down, and how far the surface may lie from the point along Normal; each from
     *  MinHalfSize_cm to MaxHalfSize_cm. A strip reads the second as half its width and not the first. A picture wrapped round
     *  a pipe: half its width along the surface, half its height, and the pipe's radius. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Thermal|Print")
    FVector HalfSize_cm = FVector(8.0, 10.0, 5.0);

    /** A strip's newer end. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Thermal|Print", meta = (EditCondition = "Shape == EThermalPrintShape::Strip"))
    FVector To = FVector::ZeroVector;

    /** How long after its older end a strip's newer end was touched, s. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Thermal|Print", meta = (ClampMin = "0.0", EditCondition = "Shape == EThermalPrintShape::Strip"))
    float Between_s = 0.0f;

    /** The picture of a Picture print: its red channel, linear, 0 to 1, times the share. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Thermal|Print", meta = (EditCondition = "Shape == EThermalPrintShape::Picture"))
    TObjectPtr<UTexture> Picture;

    /** How a Picture print is laid onto the surface. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Thermal|Print", meta = (EditCondition = "Shape == EThermalPrintShape::Picture"))
    EThermalPictureLay PictureLay = EThermalPictureLay::Flat;

    /** The rectangle of the model's texture layout a picture fills (EThermalPictureLay::ByTexture). */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Thermal|Print", meta = (EditCondition = "Shape == EThermalPrintShape::Picture && PictureLay == EThermalPictureLay::ByTexture"))
    FVector2D LayoutFrom = FVector2D(0.0, 0.0);
    /** Its other corner. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Thermal|Print", meta = (EditCondition = "Shape == EThermalPrintShape::Picture && PictureLay == EThermalPictureLay::ByTexture"))
    FVector2D LayoutTo = FVector2D(1.0, 1.0);

    /** The outer part of the shape over which it falls to nothing when it is new, as a share of its smaller half size. A
     *  picture does not read it. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Thermal|Print", meta = (ClampMin = "0.0", ClampMax = "1.0"))
    float SoftEdge = 0.2f;

    /** How warm the toucher was, °C. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Thermal|Print")
    float Touch_C = 33.0f;

    /** How long it touched, s. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Thermal|Print", meta = (ClampMin = "0.0"))
    float Touched_s = 5.0f;

    /** What touched: how much heat it holds and gives. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Thermal|Print")
    EThermalToucher Toucher = EThermalToucher::Skin;

    /** How long ago the touch ended, s of the thermal clock; for a strip, at its newer end. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Thermal|Print", meta = (ClampMin = "0.0"))
    float Ago_s = 0.0f;

    /** The material that was touched: a type of the thermal sensor's library, or the name of a preset (Concrete, Plaster).
     *  None: found from the mesh's own slot at the point. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Thermal|Print")
    FName Material;

    /** The share just after the touch, above 0 and up to 1, in place of the calculated one. 0: calculated. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Thermal|Print", meta = (ClampMin = "0.0", ClampMax = "1.0"))
    float FirstShare = 0.0f;

    /** The time after which half of the first share is left, s, in place of the calculated one: the calculated fade is
     *  stretched to it. 0: calculated. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Realistic Sensors|Thermal|Print", meta = (ClampMin = "0.0"))
    float HalfLeft_s = 0.0f;
};

/** What a new print became. */
USTRUCT(BlueprintType)
struct FThermalPrintResult
{
    GENERATED_BODY()

    /** Its number in this world, from 1 on; every touch that was not refused has one. */
    UPROPERTY(BlueprintReadOnly, Category = "Realistic Sensors|Thermal|Print")
    int32 Id = 0;

    /** Whether it is held and drawn. Not where nothing of it is left to see (a share below 0.001), nor where the object is full
     *  and this one would be its faintest. */
    UPROPERTY(BlueprintReadOnly, Category = "Realistic Sensors|Thermal|Print")
    bool bKept = false;
    /** Why it is not kept, in words. */
    UPROPERTY(BlueprintReadOnly, Category = "Realistic Sensors|Thermal|Print")
    FString WhyNotKept;

    /** The component it lies on. */
    UPROPERTY(BlueprintReadOnly, Category = "Realistic Sensors|Thermal|Print")
    FName Component;

    /** The material its fade was worked out for. */
    UPROPERTY(BlueprintReadOnly, Category = "Realistic Sensors|Thermal|Print")
    FString Material;
    /** How that material was found, in words. */
    UPROPERTY(BlueprintReadOnly, Category = "Realistic Sensors|Thermal|Print")
    FString MaterialFrom;

    /** The share just after the touch, 0 to 1. */
    UPROPERTY(BlueprintReadOnly, Category = "Realistic Sensors|Thermal|Print")
    float FirstShare = 0.0f;

    /** The time after the touch at which half of that is left, s; the blur of the outline is not counted. */
    UPROPERTY(BlueprintReadOnly, Category = "Realistic Sensors|Thermal|Print")
    float HalfLeft_s = 0.0f;

    /** Where nothing was added: the setting of the print that stood in the way, or Actor. */
    UPROPERTY(BlueprintReadOnly, Category = "Realistic Sensors|Thermal|Print")
    FName Refused;
};

namespace RS::Thermal::Print
{
    /** A print with a share below this is taken away. */
    inline constexpr double GoneShare = 0.001;
    /** The most prints that may reach the middle of a new one, itself counted: many large ones on one place are dear, since a
     *  pixel there reads them all (RS ADR-0063). */
    inline constexpr int32 MaxOnOnePlace = 32;
    /** The least and the most a print's half size may be, cm: 0.1 mm and a kilometre. Far beyond them the numbers the shader
     *  reads are not finite. */
    inline constexpr double MinHalfSize_cm = 0.01, MaxHalfSize_cm = 100000.0;

    /** What a material is for a touch. */
    struct FTouched
    {
        double Conductivity_W_per_mK = 1.4;
        double Density_kg_per_m3 = 2400.0;
        double SpecificHeat_J_per_kgK = 880.0;
        double Thickness_mm = 100.0;

        bool operator==(const FTouched& O) const = default;
        /** @return How fast heat spreads in it, m2/s. */
        double Diffusivity_m2_per_s() const { return Conductivity_W_per_mK / (Density_kg_per_m3 * SpecificHeat_J_per_kgK); }
    };

    /**
     * What touches: its conductivity, density and specific heat (its thickness is not read: it counts as thick).
     * @param Toucher  Which.
     * @return Its values.
     */
    REALISTICSENSORS_API FTouched ToucherOf(EThermalToucher Toucher);

    /**
     * What a material's own values say of a touch.
     * @param Thermal  The values.
     * @param Out      Gets them.
     * @return False when one of the four is not above 0, as Thickness_mm is where nobody has said it.
     */
    REALISTICSENSORS_API bool TouchedOf(const FMaterialThermal& Thermal, FTouched& Out);

    /**
     * What a material's own values say of a touch, or else those of the preset it was made from: one saved before there was a
     * thickness has none.
     * @param Thermal  The values.
     * @param Preset   The preset; Custom: none.
     * @param Out      Gets them; written only on success.
     * @return False when neither says all four.
     */
    REALISTICSENSORS_API bool TouchedOf(const FMaterialThermal& Thermal, EThermalMaterialPreset Preset, FTouched& Out);

    /**
     * What a library's type says of a touch: its own values; where its thickness was never said, as in a library saved before
     * there was one, all four of its preset; with no preset either, its own values at the thickness of concrete's.
     * @param Type  The type.
     * @return The values.
     */
    REALISTICSENSORS_API FTouched TouchedOf(const FMaterialTypeEntry& Type);

    /** How a touched surface comes back: the share of the toucher's temperature over the time since the touch. */
    class REALISTICSENSORS_API FFade
    {
    public:
        /**
         * Work it out: heat along the depth of a slab with air on both faces, touched on one of them for a time by a thick body
         * that starts at one temperature (implicit steps on a graded grid). Of the order of a millisecond.
         * @param Touched     The slab.
         * @param Toucher     The body.
         * @param Touched_s   How long it touches, s; above 0.
         * @param Air_W_per_m2K  What each face gives to the air, W/m2K.
         */
        FFade(const FTouched& Touched, const FTouched& Toucher, double Touched_s, double Air_W_per_m2K = AirLoss_W_per_m2K);

        /**
         * The share some time after the touch.
         * @param Since_s  The time, s; below 0 counts as 0.
         * @return The share, 0 to 1; 0 past the end of the table, where it is below GoneShare / 2 of the first one.
         */
        double ShareAt(double Since_s) const;

        /** @return The time at which half of the first share is left, s. */
        double HalfLeft_s() const;

        /**
         * The fade of a touch, worked out once for all prints that share it.
         * @param Touched    The slab.
         * @param Toucher    What touches it.
         * @param Touched_s  How long, s; above 0.
         * @return The fade; it lives as long as a print holds it.
         */
        static TSharedRef<const FFade> Shared(const FTouched& Touched, EThermalToucher Toucher, double Touched_s);

        /** What a face in still indoor air loses by convection and radiation together. */
        static constexpr double AirLoss_W_per_m2K = 10.0;

    private:
        /** The table's place of a time, in its own logarithm. */
        static double PlaceOf(double Since_s);
        /** The times' places, rising, and the share at each. */
        TArray<double> Places, Shares;
    };

    /** A print's outline after it has spread. */
    struct FSpread
    {
        FVector HalfExtent_cm = FVector::OneVector;
        /** What is left of its share in the middle: a small print loses its middle to its surroundings. */
        double Share = 1.0;
        /** The width of its soft edge as FDrawnSpot::SoftEdge has it for a print. */
        double SoftEdge = 1.0;
        /** How wide a picture is blurred, cm. */
        double Blur_cm = 0.0;
    };

    /**
     * How a print's outline looks once heat has spread it by a Gaussian. The warmth in it stays the same: exactly for a
     * rectangle, about for the others. A picture reads the mip of its tile that is blurred as much along its longer side, with a
     * filter that is wider along the shorter one (Use::PrintLongest); past the last mip, whose texels are an eighth of the longer
     * side (sigma = 1/14 of it), it grows and pales instead. One laid on by the texture layout cannot grow: past the last mip it
     * is blurred no further.
     * @param Shape         The shape as it is drawn (a strip is a Box).
     * @param Lay           How a picture lies.
     * @param HalfExtent_cm Half its size when it was new.
     * @param SoftEdge      Its soft edge then, as a share of its smaller half size.
     * @param Sigma_cm      How far heat has spread, one standard deviation.
     * @return The outline.
     */
    REALISTICSENSORS_API FSpread Spread(EThermalUseShape Shape, EThermalPictureLay Lay, const FVector& HalfExtent_cm, double SoftEdge, double Sigma_cm);
}
