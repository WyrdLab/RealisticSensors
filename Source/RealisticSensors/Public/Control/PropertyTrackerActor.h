#pragma once

#include "CoreMinimal.h"
#include "GameFramework/Actor.h"
#include "PropertyTrackerActor.generated.h"

/**
 * Tracked value with type information for proper JSON serialization.
 */
USTRUCT()
struct FTrackedValue
{
    GENERATED_BODY()

    enum class EType : uint8 { Float, Int, Bool, String, Json };

    EType Type = EType::String;
    FString StringValue;
    double NumericValue = 0.0;
    bool BoolValue = false;

    /** A number, written as a JSON number.
     *  @param Value  The number; held as a double.
     *  @return The tracked value. */
    static FTrackedValue FromFloat(float Value)
    {
        FTrackedValue V;
        V.Type = EType::Float;
        V.NumericValue = Value;
        return V;
    }

    /** An integer, written as a JSON number.
     *  @param Value  The integer; held as a double (exact for every int32).
     *  @return The tracked value. */
    static FTrackedValue FromInt(int32 Value)
    {
        FTrackedValue V;
        V.Type = EType::Int;
        V.NumericValue = Value;
        return V;
    }

    /** A boolean, written as JSON true/false.
     *  @param Value  The boolean.
     *  @return The tracked value. */
    static FTrackedValue FromBool(bool Value)
    {
        FTrackedValue V;
        V.Type = EType::Bool;
        V.BoolValue = Value;
        return V;
    }

    /** A string, written as a JSON string.
     *  @param Value  The string.
     *  @return The tracked value. */
    static FTrackedValue FromString(const FString& Value)
    {
        FTrackedValue V;
        V.Type = EType::String;
        V.StringValue = Value;
        return V;
    }

    /** A JSON object's text, written as that object; text that does not parse as an object is
     *  written as a plain string (SetTrackedJsonString).
     *  @param Value  The JSON text, kept as given.
     *  @return The tracked value. */
    static FTrackedValue FromJson(const FString& Value)
    {
        FTrackedValue V;
        V.Type = EType::Json;
        V.StringValue = Value;
        return V;
    }
};

/**
 * APropertyTrackerActor
 *
 * Base class for tracking arbitrary properties during capture.
 * Users extend this in Blueprint or C++, override GatherTrackedValues,
 * and use the SetTracked* functions to populate values each frame.
 *
 * The WorldSubsystem discovers these actors and merges their values
 * into the TrackedActors JSON output.
 */
UCLASS(Blueprintable)
class REALISTICSENSORS_API APropertyTrackerActor : public AActor
{
    GENERATED_BODY()

public:
    APropertyTrackerActor();

    // ========================================================================
    // Configuration
    // ========================================================================

    /** If true, this tracker is excluded from WorldSubsystem capture. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite)
    bool bExcludeFromCapture = false;

    // ========================================================================
    // Value Gathering
    // ========================================================================

    /**
     * Override to populate tracked values each frame.
     * Called by WorldSubsystem before exporting metadata.
     * Use SetTracked* functions to set values.
     */
    UFUNCTION(BlueprintNativeEvent, Category = "Property Tracker")
    void GatherTrackedValues();

    // ========================================================================
    // Typed Setters
    // ========================================================================

    /**
     * Track a number for this frame (call from GatherTrackedValues; values are cleared before it).
     * @param Key    The value's key in the frame's TrackedActors record, under
     *               `properties.<tracker name>`; a '.' in it nests the value in an object.
     * @param Value  The number, written as a JSON number.
     */
    UFUNCTION(BlueprintCallable, Category = "Property Tracker")
    void SetTrackedFloat(const FString& Key, float Value);

    /**
     * Track an integer for this frame (call from GatherTrackedValues).
     * @param Key    The value's key in the frame's TrackedActors record, under
     *               `properties.<tracker name>`; a '.' in it nests the value in an object.
     * @param Value  The integer, written as a JSON number.
     */
    UFUNCTION(BlueprintCallable, Category = "Property Tracker")
    void SetTrackedInt(const FString& Key, int32 Value);

    /**
     * Track a boolean for this frame (call from GatherTrackedValues).
     * @param Key    The value's key in the frame's TrackedActors record, under
     *               `properties.<tracker name>`; a '.' in it nests the value in an object.
     * @param Value  The boolean, written as JSON true/false.
     */
    UFUNCTION(BlueprintCallable, Category = "Property Tracker")
    void SetTrackedBool(const FString& Key, bool Value);

    /**
     * Track a string for this frame (call from GatherTrackedValues).
     * @param Key    The value's key in the frame's TrackedActors record, under
     *               `properties.<tracker name>`; a '.' in it nests the value in an object.
     * @param Value  The string, written as a JSON string.
     */
    UFUNCTION(BlueprintCallable, Category = "Property Tracker")
    void SetTrackedString(const FString& Key, const FString& Value);

    /**
     * Track a JSON object for this frame (call from GatherTrackedValues).
     * @param Key         The value's key in the frame's TrackedActors record, under
     *                    `properties.<tracker name>`; a '.' in it nests the value in an object.
     * @param JsonString  A JSON object, written as that object; text that does not parse as an
     *                    object (an array, a bare value, a typo) is written as a plain string.
     */
    UFUNCTION(BlueprintCallable, Category = "Property Tracker")
    void SetTrackedJsonString(const FString& Key, const FString& JsonString);

    /**
     * Track a vector for this frame as three numbers, Key_X, Key_Y and Key_Z.
     * @param Key    The prefix of the three keys; a '.' in it nests them in an object.
     * @param Value  The vector.
     */
    UFUNCTION(BlueprintCallable, Category = "Property Tracker")
    void SetTrackedVector(const FString& Key, FVector Value);

    /**
     * Track a rotator for this frame as three numbers in degrees, Key_Pitch, Key_Yaw and Key_Roll.
     * @param Key    The prefix of the three keys; a '.' in it nests them in an object.
     * @param Value  The rotator.
     */
    UFUNCTION(BlueprintCallable, Category = "Property Tracker")
    void SetTrackedRotator(const FString& Key, FRotator Value);

    /** Set tracked values from any struct. Extracts supported property types automatically.
     *  @param Prefix  Each field is tracked as `Prefix.<field>`; empty tracks the bare field names.
     *                 A Vector, Rotator or DateTime passed directly is tracked under Prefix itself
     *                 ("Vector", "Rotator" or "DateTime" when Prefix is empty).
     *  @param Value   The struct. Float, double, int, int64 (as a string), bool and string fields are
     *                 tracked; nested structs are walked; other field types are skipped. */
    UFUNCTION(BlueprintCallable, CustomThunk, Category = "Property Tracker",
        meta = (CustomStructureParam = "Value"))
    void SetTrackedStruct(const FString& Prefix, const int32& Value);

    DECLARE_FUNCTION(execSetTrackedStruct);

    // ========================================================================
    // Access
    // ========================================================================

    /** Get current tracked values. Called by WorldSubsystem after GatherTrackedValues.
     *  @return Key to value, as the SetTracked* calls set them this frame. */
    const TMap<FString, FTrackedValue>& GetTrackedValues() const { return TrackedValues; }

    /** Clear all tracked values. Called automatically before GatherTrackedValues. */
    void ClearTrackedValues() { TrackedValues.Empty(); }

    /** SetTrackedStruct's body for a native caller: track every supported field of the struct at
     *  StructPtr under `Prefix.<field key>` (MakeTrackedFieldKey). Public so C++ can track a
     *  struct without the Blueprint thunk, and for RealisticSensorsTests.
     *  @param Prefix      The key prefix; empty keys each field by its own name alone (and an
     *                     FDateTime, FVector or FRotator passed directly by its type name).
     *  @param StructType  The struct's type; null does nothing.
     *  @param StructPtr   The struct's memory; null does nothing. A nested struct field recurses
     *                     under `<key>.`, except an FDateTime (one ISO 8601 string), an FVector
     *                     (three keys, `<key>_X/_Y/_Z`) and an FRotator (`<key>_Pitch/_Yaw/_Roll`);
     *                     fields of other types are skipped. */
    void SetTrackedStructInternal(const FString& Prefix, const UScriptStruct* StructType, const void* StructPtr);

    /** The tracked key for one struct field: the field's FName, with a Blueprint (user-defined)
     *  struct's `_<N>_<GUID>` suffix stripped. Identical in the editor and a packaged build
     *  (never the editor-only display name). Test: RealisticSensors.PropertyTracker.FieldKey.
     *  @param StructType  The struct that owns the field; must not be null.
     *  @param Prop        The field; must not be null.
     *  @return The field's key. */
    static FString MakeTrackedFieldKey(const UScriptStruct* StructType, const FProperty* Prop);

    /** A user-defined struct field's authored name from its FName `<Authored>_<N>_<32-hex GUID>`
     *  ("Name_12_<32 hex>" -> "Name"); a name too short to carry the suffix is returned as is.
     *  Pure string function - the RUNTIME branch of UUserDefinedStruct::GetAuthoredNameForField.
     *  @param FieldName  The field's FName as a string.
     *  @return The authored name; FieldName unchanged when it is 35 characters or shorter, or when
     *          no '_' is left (past the first character) once the GUID is cut. */
    static FString StripUserStructFieldSuffix(const FString& FieldName);

protected:
    virtual void BeginPlay() override;
    virtual void EndPlay(const EEndPlayReason::Type EndPlayReason) override;

private:
    TMap<FString, FTrackedValue> TrackedValues;
};
