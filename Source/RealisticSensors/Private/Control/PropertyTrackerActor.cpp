#include "Control/PropertyTrackerActor.h"
#include "Control/SensorWorldSubsystem.h"
#include "UObject/UnrealType.h"
#include "Misc/DateTime.h"
#include "StructUtils/UserDefinedStruct.h"

FString APropertyTrackerActor::StripUserStructFieldSuffix(const FString& FieldName)
{
    // Ref: Engine/Source/Runtime/CoreUObject/Private/StructUtils/UserDefinedStruct.cpp,
    // UUserDefinedStruct::GetAuthoredNameForField (UE 5.8, lines ~299-313) — its RUNTIME branch,
    // copied: chop "_<32-hex GUID>", then everything from the last '_' (the "_<N>" counter).
    const int32 GuidStrLen = 32;
    const int32 MinimalPostfixLen = GuidStrLen + 3;
    if (FieldName.Len() > MinimalPostfixLen)
    {
        const FString WithoutGuid = FieldName.LeftChop(GuidStrLen + 1);
        int32 FirstCharToRemove = -1;
        if (WithoutGuid.FindLastChar(TCHAR('_'), FirstCharToRemove) && FirstCharToRemove > 0)
        {
            return WithoutGuid.Mid(0, FirstCharToRemove);
        }
    }
    return FieldName;
}

FString APropertyTrackerActor::MakeTrackedFieldKey(const UScriptStruct* StructType, const FProperty* Prop)
{
    // ONE spelling in the editor and a packaged build: from the property's FName alone. A
    // Blueprint (user-defined) struct field's FName is `<Authored>_<N>_<32-hex GUID>`, stripped by
    // StripUserStructFieldSuffix exactly as the RUNTIME branch of
    // UUserDefinedStruct::GetAuthoredNameForField does. That function itself is NOT used: in the
    // editor it first consults the struct's editor data and returns the friendly name
    // ("Engine Temp") where a cooked build returns "EngineTemp" — two keys for one field.
    // Native struct fields use GetName() unchanged (`bX`, not the display name "X").
    //
    // NOTE: the old GetDisplayNameText key ("Max Speed", editor-only metadata) is gone on
    // purpose — this is the cooked-stable key.
    const FString OriginalName = Prop->GetName();
    return StructType->IsA<UUserDefinedStruct>() ? StripUserStructFieldSuffix(OriginalName) : OriginalName;
}

APropertyTrackerActor::APropertyTrackerActor()
{
    PrimaryActorTick.bCanEverTick = false;
}

void APropertyTrackerActor::BeginPlay()
{
    Super::BeginPlay();

    if (USensorWorldSubsystem* Subsystem = GetWorld()->GetSubsystem<USensorWorldSubsystem>())
    {
        Subsystem->RegisterPropertyTracker(this);
    }
}

void APropertyTrackerActor::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
    if (UWorld* World = GetWorld())
    {
        if (USensorWorldSubsystem* Subsystem = World->GetSubsystem<USensorWorldSubsystem>())
        {
            Subsystem->UnregisterPropertyTracker(this);
        }
    }

    Super::EndPlay(EndPlayReason);
}

void APropertyTrackerActor::GatherTrackedValues_Implementation()
{
    // Default implementation does nothing.
    // Users override this in Blueprint or C++ to populate values.
}

void APropertyTrackerActor::SetTrackedFloat(const FString& Key, float Value)
{
    TrackedValues.Add(Key, FTrackedValue::FromFloat(Value));
}

void APropertyTrackerActor::SetTrackedInt(const FString& Key, int32 Value)
{
    TrackedValues.Add(Key, FTrackedValue::FromInt(Value));
}

void APropertyTrackerActor::SetTrackedBool(const FString& Key, bool Value)
{
    TrackedValues.Add(Key, FTrackedValue::FromBool(Value));
}

void APropertyTrackerActor::SetTrackedString(const FString& Key, const FString& Value)
{
    TrackedValues.Add(Key, FTrackedValue::FromString(Value));
}

void APropertyTrackerActor::SetTrackedJsonString(const FString& Key, const FString& JsonString)
{
    TrackedValues.Add(Key, FTrackedValue::FromJson(JsonString));
}

void APropertyTrackerActor::SetTrackedVector(const FString& Key, FVector Value)
{
    // Store as "Key_X", "Key_Y", "Key_Z"
    TrackedValues.Add(Key + TEXT("_X"), FTrackedValue::FromFloat(Value.X));
    TrackedValues.Add(Key + TEXT("_Y"), FTrackedValue::FromFloat(Value.Y));
    TrackedValues.Add(Key + TEXT("_Z"), FTrackedValue::FromFloat(Value.Z));
}

void APropertyTrackerActor::SetTrackedRotator(const FString& Key, FRotator Value)
{
    // Store as "Key_Pitch", "Key_Yaw", "Key_Roll"
    TrackedValues.Add(Key + TEXT("_Pitch"), FTrackedValue::FromFloat(Value.Pitch));
    TrackedValues.Add(Key + TEXT("_Yaw"), FTrackedValue::FromFloat(Value.Yaw));
    TrackedValues.Add(Key + TEXT("_Roll"), FTrackedValue::FromFloat(Value.Roll));
}

DEFINE_FUNCTION(APropertyTrackerActor::execSetTrackedStruct)
{
    P_GET_PROPERTY(FStrProperty, Prefix);

    Stack.StepCompiledIn<FStructProperty>(nullptr);
    void* StructPtr = Stack.MostRecentPropertyAddress;
    FStructProperty* StructProp = CastField<FStructProperty>(Stack.MostRecentProperty);

    P_FINISH;

    if (StructPtr && StructProp)
    {
        P_THIS->SetTrackedStructInternal(Prefix, StructProp->Struct, StructPtr);
    }
}

void APropertyTrackerActor::SetTrackedStructInternal(
    const FString& Prefix,
    const UScriptStruct* StructType,
    const void* StructPtr)
{
    if (!StructType || !StructPtr)
    {
        return;
    }

    // Handle known structs specially when passed directly
    if (StructType == TBaseStructure<FDateTime>::Get())
    {
        const FDateTime& DateTime = *static_cast<const FDateTime*>(StructPtr);
        FString Key = Prefix.IsEmpty() ? TEXT("DateTime") : Prefix;
        SetTrackedString(Key, DateTime.ToIso8601());
        return;
    }
    if (StructType == TBaseStructure<FVector>::Get())
    {
        FString Key = Prefix.IsEmpty() ? TEXT("Vector") : Prefix;
        SetTrackedVector(Key, *static_cast<const FVector*>(StructPtr));
        return;
    }
    if (StructType == TBaseStructure<FRotator>::Get())
    {
        FString Key = Prefix.IsEmpty() ? TEXT("Rotator") : Prefix;
        SetTrackedRotator(Key, *static_cast<const FRotator*>(StructPtr));
        return;
    }

    for (TFieldIterator<FProperty> It(StructType); It; ++It)
    {
        FProperty* Prop = *It;

        const FString PropName = MakeTrackedFieldKey(StructType, Prop);

        FString Key = Prefix.IsEmpty()
            ? PropName
            : FString::Printf(TEXT("%s.%s"), *Prefix, *PropName);
        const void* ValuePtr = Prop->ContainerPtrToValuePtr<void>(StructPtr);

        if (FFloatProperty* FloatProp = CastField<FFloatProperty>(Prop))
        {
            SetTrackedFloat(Key, FloatProp->GetPropertyValue(ValuePtr));
        }
        else if (FDoubleProperty* DoubleProp = CastField<FDoubleProperty>(Prop))
        {
            SetTrackedFloat(Key, static_cast<float>(DoubleProp->GetPropertyValue(ValuePtr)));
        }
        else if (FIntProperty* IntProp = CastField<FIntProperty>(Prop))
        {
            SetTrackedInt(Key, IntProp->GetPropertyValue(ValuePtr));
        }
        else if (FInt64Property* Int64Prop = CastField<FInt64Property>(Prop))
        {
            // Store int64 as string to avoid precision loss in JSON
            TrackedValues.Add(Key, FTrackedValue::FromString(FString::Printf(TEXT("%lld"), Int64Prop->GetPropertyValue(ValuePtr))));
        }
        else if (FBoolProperty* BoolProp = CastField<FBoolProperty>(Prop))
        {
            SetTrackedBool(Key, BoolProp->GetPropertyValue(ValuePtr));
        }
        else if (FStrProperty* StrProp = CastField<FStrProperty>(Prop))
        {
            SetTrackedString(Key, StrProp->GetPropertyValue(ValuePtr));
        }
        else if (FStructProperty* NestedStructProp = CastField<FStructProperty>(Prop))
        {
            // Check known types first for special formatting
            if (NestedStructProp->Struct == TBaseStructure<FVector>::Get())
            {
                SetTrackedVector(Key, *static_cast<const FVector*>(ValuePtr));
            }
            else if (NestedStructProp->Struct == TBaseStructure<FRotator>::Get())
            {
                SetTrackedRotator(Key, *static_cast<const FRotator*>(ValuePtr));
            }
            else if (NestedStructProp->Struct == TBaseStructure<FDateTime>::Get())
            {
                const FDateTime& DateTime = *static_cast<const FDateTime*>(ValuePtr);
                SetTrackedString(Key, DateTime.ToIso8601());
            }
            else
            {
                // Recurse into unknown nested structs (custom structs, FTransform, etc.)
                SetTrackedStructInternal(Key, NestedStructProp->Struct, ValuePtr);
            }
        }
    }
}
