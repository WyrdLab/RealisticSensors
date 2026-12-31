// ThermalEnvFormat.cpp — the runtime environment state's JSON format (RS ADR-0048); see the header.
#include "Control/ThermalEnvFormat.h"

#include "Control/ThermalWorldLog.h"
#include "Control/ThermalWorldSubsystem.h"
#include "Control/WeatherEnvironmentVolume.h"
#include "Core/RsJson.h"   // RS::Json::KeyString — every key at its full length
#include "Thermal/ThermalLevelKeys.h"   // MakeActorKeyName — ADR-0024's one spelling
#include "Algo/Sort.h"
#include "Dom/JsonValue.h"

namespace RS::Thermal::EnvFormat
{
namespace
{
    /** One row of the field table before its names are made: the member it reads, its range. */
    struct FFieldSpec
    {
        EThermalEnvOverrideField Field;
        EKind Kind;
        TOptional<float> FThermalEnvOverrides::* Number;
        double Min;
        double Max;
    };

    /** Above any float a field can hold: a Number with no upper clamp is bounded only by being finite
     *  as a float. */
    constexpr double FloatMax = 3.4028234663852886e38;

    TOptional<float>& NumberOf(FThermalEnvOverrides& O, const FEnvField& F) { return O.*(F.Number); }
    const TOptional<float>& NumberOf(const FThermalEnvOverrides& O, const FEnvField& F) { return O.*(F.Number); }

    bool IsSet(const FThermalEnvOverrides& O, const FEnvField& F)
    {
        switch (F.Kind)
        {
        case EKind::Number: return NumberOf(O, F).IsSet();
        case EKind::Enum:   return O.ClearSkyModel.IsSet();
        case EKind::Vector: return O.WindVelocity_m_per_s.IsSet();
        }
        return false;
    }

    FString JoinPath(const FString& Path, const FString& Key) { return Path + TEXT(".") + Key; }

    bool Refuse(FProblem& Out, EProblem Kind, const FString& Field, FString Message)
    {
        Out.Kind = Kind;
        Out.Field = Field;
        Out.Message = MoveTemp(Message);
        return false;
    }

    const TCHAR* JsonTypeName(EJson Type)
    {
        switch (Type)
        {
        case EJson::String:  return TEXT("a string");
        case EJson::Number:  return TEXT("a number");
        case EJson::Boolean: return TEXT("a boolean");
        case EJson::Array:   return TEXT("an array");
        case EJson::Object:  return TEXT("an object");
        default:             return TEXT("null");
        }
    }

    bool ToFloat(double D, float& Out)
    {
        if (!FMath::IsFinite(D) || FMath::Abs(D) > FloatMax) { return false; }
        Out = static_cast<float>(D);
        return true;
    }

    /** One field's value, read and checked into Out. */
    bool ReadValue(const FEnvField& F, const TSharedPtr<FJsonValue>& V, const FString& Path, FThermalEnvOverrides& Out,
                   FProblem& OutProblem)
    {
        switch (F.Kind)
        {
        case EKind::Number:
        {
            float Value = 0.0f;
            if (V->Type != EJson::Number)
            {
                return Refuse(OutProblem, EProblem::BadValue, Path,
                    FString::Printf(TEXT("'%s' is a number or null, not %s"), *Path, JsonTypeName(V->Type)));
            }
            const double D = V->AsNumber();
            if (!ToFloat(D, Value) || D < F.Min || D > F.Max)
            {
                return Refuse(OutProblem, EProblem::BadValue, Path, F.Max >= FloatMax
                    ? FString::Printf(TEXT("'%s' is %.15g; it takes a finite number of at least %g"), *Path, D, F.Min)
                    : FString::Printf(TEXT("'%s' is %.15g; it takes %g to %g"), *Path, D, F.Min, F.Max));
            }
            NumberOf(Out, F) = Value;
            return true;
        }
        case EKind::Enum:
        {
            FString S;
            if (V->Type == EJson::String && V->TryGetString(S))
            {
                // NOTE: ignoring case, as the schema checker's dialect matches a string enum (ADR-0044).
                if (S.Equals(TEXT("humidity"), ESearchCase::IgnoreCase)) { Out.ClearSkyModel = EClearSkyModel::Humidity; return true; }
                if (S.Equals(TEXT("fixed"), ESearchCase::IgnoreCase))    { Out.ClearSkyModel = EClearSkyModel::Fixed;    return true; }
            }
            return Refuse(OutProblem, EProblem::BadValue, Path,
                FString::Printf(TEXT("'%s' is \"humidity\", \"fixed\" or null"), *Path));
        }
        case EKind::Vector:
        {
            const TArray<TSharedPtr<FJsonValue>>* Items = nullptr;
            FVector W = FVector::ZeroVector;
            bool bOk = V->Type == EJson::Array && V->TryGetArray(Items) && Items->Num() == 3;
            for (int32 i = 0; bOk && i < 3; ++i)
            {
                float C = 0.0f;
                bOk = (*Items)[i].IsValid() && (*Items)[i]->Type == EJson::Number && ToFloat((*Items)[i]->AsNumber(), C);
                W[i] = C;
            }
            if (!bOk)
            {
                return Refuse(OutProblem, EProblem::BadValue, Path,
                    FString::Printf(TEXT("'%s' is a world vector [x, y, z] of finite numbers, m/s, or null"), *Path));
            }
            Out.WindVelocity_m_per_s = W;
            return true;
        }
        }
        return false;
    }

    /** One group's fields into Out. */
    bool ReadGroup(EGroup Group, const TSharedPtr<FJsonObject>& Obj, const FString& Path, FLayerChange& Out,
                   FProblem& OutProblem)
    {
        for (const auto& KV : Obj->Values)
        {
            const FString Key = RS::Json::KeyString(KV.Key);
            const FString At = JoinPath(Path, Key);
            const FEnvField* F = Fields().FindByPredicate([&Key](const FEnvField& X) { return X.WireName.Equals(Key, ESearchCase::IgnoreCase); });
            if (!F || F->Group != Group)
            {
                return Refuse(OutProblem, EProblem::UnknownKey, At, F
                    ? FString::Printf(TEXT("'%s': %s is a %s field, not a %s one"), *At, *F->WireName,
                                      GroupName(F->Group), GroupName(Group))
                    : FString::Printf(TEXT("'%s' is not a %s field (RS ADR-0048 decision 4)"), *At, GroupName(Group)));
            }
            if (!KV.Value.IsValid() || KV.Value->IsNull())
            {
                Out.Cleared.Add(F->Field);
            }
            else if (!ReadValue(*F, KV.Value, At, Out.Set, OutProblem))
            {
                return false;
            }
        }
        return true;
    }

    /** One layer, an object, into Out. Volume: the volume layer (its profile decides 4a); null for the world. */
    bool ReadLayer(const TSharedPtr<FJsonObject>& Obj, const FString& Path, const AWeatherEnvironmentVolume* Volume,
                   FLayerChange& Out, FProblem& OutProblem)
    {
        for (const auto& KV : Obj->Values)
        {
            const FString Key = RS::Json::KeyString(KV.Key);
            const FString At = JoinPath(Path, Key);
            const bool bClimate = Key.Equals(TEXT("climate"), ESearchCase::IgnoreCase);
            if (!bClimate && !Key.Equals(TEXT("weather"), ESearchCase::IgnoreCase))
            {
                return Refuse(OutProblem, EProblem::UnknownKey, At,
                    FString::Printf(TEXT("'%s': a layer holds 'climate' and 'weather'"), *At));
            }
            const TSharedPtr<FJsonValue>& V = KV.Value;
            if (!V.IsValid() || V->IsNull())
            {
                (bClimate ? Out.bClearClimate : Out.bClearWeather) = true;
                continue;
            }
            if (V->Type != EJson::Object)
            {
                return Refuse(OutProblem, EProblem::BadValue, At,
                    FString::Printf(TEXT("'%s' is an object or null, not %s"), *At, JsonTypeName(V->Type)));
            }
            if (!ReadGroup(bClimate ? EGroup::Climate : EGroup::Weather, V->AsObject(), At, Out, OutProblem)) { return false; }
        }
        // ADR-0048 decision 4a: a climate override on a volume with no climate profile has nothing to act
        // on (the climate fields are read where a profile is applied), so it refuses the whole call.
        if (Volume && !Volume->ClimateProfile)
        {
            for (const FEnvField& F : Fields())
            {
                if (F.Group == EGroup::Climate && IsSet(Out.Set, F))
                {
                    const FString At = JoinPath(JoinPath(Path, TEXT("climate")), F.WireName);
                    return Refuse(OutProblem, EProblem::NoClimateProfile, At, FString::Printf(
                        TEXT("'%s': volume '%s' has no climate profile, so a climate override has nothing to act on "
                             "(RS ADR-0048 decision 4a)"), *At, *VolumeName(Volume)));
                }
            }
        }
        return true;
    }

    /** A climate field a profile does not read, and why; empty when it reads it. Model: the clear-sky
     *  model in effect on the layer (its override, else the profile's). */
    FString UnreadBy(const UThermalClimateProfile& P, EThermalEnvOverrideField Field, const TOptional<EClearSkyModel>& Model)
    {
        const bool bRange = Field == EThermalEnvOverrideField::AirTemperatureRange_C;
        const bool bPeak  = Field == EThermalEnvOverrideField::AirTemperaturePeakHour_h;
        if ((bRange || bPeak) && P.AirTemperatureCurve) { return TEXT("an air-temperature curve"); }
        if (bPeak && P.DiurnalShapeCurve)               { return TEXT("a diurnal shape curve"); }
        if (Field == EThermalEnvOverrideField::ClearSkyTemperature_C && Model.Get(P.ClearSkyModel) == EClearSkyModel::Humidity)
        {
            return TEXT("the humidity sky model");
        }
        return FString();
    }

    /** ADR-0048 decision 4a, the accepted cases: each climate field Set holds that the layer does not read. */
    void AddUnreadLines(const FString& Layer, const UThermalClimateProfile& Profile, const AWeatherEnvironmentVolume* Volume,
                        const FThermalEnvOverrides& Set, const FThermalEnvOverrides& Current, TArray<FString>& Out)
    {
        // The profiles the layer may apply: the profile, and each band's of a banded one (whose own
        // fields apply outside every band) — a field read in one band and not another is named.
        TArray<TPair<FString, const UThermalClimateProfile*>> Applied;
        Applied.Emplace(FString::Printf(TEXT("profile '%s'"), *Profile.GetName()), &Profile);
        if (const UBandedClimateProfile* Banded = Cast<UBandedClimateProfile>(&Profile))
        {
            Applied[0].Key = FString::Printf(TEXT("banded profile '%s' (its base fields)"), *Profile.GetName());
            for (int32 i = 0; i < Banded->Bands.Num(); ++i)
            {
                if (const UThermalClimateProfile* P = Banded->Bands[i].Profile)
                {
                    Applied.Emplace(FString::Printf(TEXT("band %d of '%s' ('%s')"), i, *Profile.GetName(), *P->GetName()), P);
                }
            }
        }
        for (const FEnvField& F : Fields())
        {
            if (F.Group != EGroup::Climate || !IsSet(Set, F)) { continue; }
            // A climate field a volume's inherit flag hands to the layer below. The mean feeds the air
            // and the fixed sky's reference air, so only both flags take it.
            if (Volume)
            {
                const bool bAir = Volume->bInherit_AirTemperature, bSky = Volume->bInherit_Sky;
                const TCHAR* Flag = nullptr;
                switch (F.Field)
                {
                case EThermalEnvOverrideField::AirTemperatureMean_C:     Flag = (bAir && bSky) ? TEXT("bInherit_AirTemperature and bInherit_Sky") : nullptr; break;
                case EThermalEnvOverrideField::AirTemperatureRange_C:
                case EThermalEnvOverrideField::AirTemperaturePeakHour_h: Flag = bAir ? TEXT("bInherit_AirTemperature") : nullptr; break;
                case EThermalEnvOverrideField::ClearSkyModel:
                case EThermalEnvOverrideField::ClearSkyTemperature_C:    Flag = bSky ? TEXT("bInherit_Sky") : nullptr; break;
                default: break;
                }
                if (Flag)
                {
                    Out.Add(FString::Printf(TEXT("%s climate.%s: not read, the volume's %s takes it from the layer below"),
                                            *Layer, *F.WireName, Flag));
                    continue;
                }
            }
            TArray<FString> Where;
            for (const TPair<FString, const UThermalClimateProfile*>& A : Applied)
            {
                const FString Why = UnreadBy(*A.Value, F.Field, Current.ClearSkyModel);
                if (!Why.IsEmpty()) { Where.Add(FString::Printf(TEXT("%s, under %s"), *A.Key, *Why)); }
            }
            if (!Where.IsEmpty())
            {
                Out.Add(FString::Printf(TEXT("%s climate.%s: not read by %s"), *Layer, *F.WireName,
                                        *FString::Join(Where, TEXT("; by "))));
            }
        }
    }

    TSharedPtr<FJsonValue> ValueToJson(const FThermalEnvOverrides& O, const FEnvField& F)
    {
        switch (F.Kind)
        {
        case EKind::Number:
            return MakeShared<FJsonValueNumber>(NumberOf(O, F).GetValue());
        case EKind::Enum:
            return MakeShared<FJsonValueString>(O.ClearSkyModel.GetValue() == EClearSkyModel::Fixed ? TEXT("fixed") : TEXT("humidity"));
        case EKind::Vector:
        {
            const FVector& W = O.WindVelocity_m_per_s.GetValue();
            TArray<TSharedPtr<FJsonValue>> Items;
            Items.Add(MakeShared<FJsonValueNumber>(W.X));
            Items.Add(MakeShared<FJsonValueNumber>(W.Y));
            Items.Add(MakeShared<FJsonValueNumber>(W.Z));
            return MakeShared<FJsonValueArray>(Items);
        }
        }
        return MakeShared<FJsonValueNull>();
    }
}

const TArray<FEnvField>& Fields()
{
    static const TArray<FEnvField> Table = []
    {
        using O = FThermalEnvOverrides;
        using E = EThermalEnvOverrideField;
        // In FThermalEnvOverrides' order, which FieldNames gives; the ranges are the asset fields'
        // clamps (UThermalClimateProfile, AWeatherEnvironmentVolume).
        const FFieldSpec Specs[] = {
            { E::AirTemperatureMean_C,            EKind::Number, &O::AirTemperatureMean_C,            -90.0, 70.0 },
            { E::AirTemperatureRange_C,           EKind::Number, &O::AirTemperatureRange_C,             0.0, 40.0 },
            { E::AirTemperaturePeakHour_h,        EKind::Number, &O::AirTemperaturePeakHour_h,          0.0, 24.0 },
            { E::ClearSkyModel,                   EKind::Enum,   nullptr,                                0.0,  0.0 },
            { E::ClearSkyTemperature_C,           EKind::Number, &O::ClearSkyTemperature_C,           -90.0, 30.0 },
            { E::ConvectionCoefficient_W_per_m2K, EKind::Number, &O::ConvectionCoefficient_W_per_m2K,   0.0, FloatMax },
            { E::SolarBulkGain_C,                 EKind::Number, &O::SolarBulkGain_C,                   0.0, FloatMax },
            { E::SolarSurfaceGain_C,              EKind::Number, &O::SolarSurfaceGain_C,                0.0, FloatMax },
            { E::AirTemperature_C,                EKind::Number, &O::AirTemperature_C,                -90.0, 70.0 },
            { E::Humidity_pct,                    EKind::Number, &O::Humidity_pct,                      0.0, 100.0 },
            { E::CloudCover_frac,                 EKind::Number, &O::CloudCover_frac,                   0.0,  1.0 },
            { E::PrecipitationRate_mm_per_h,      EKind::Number, &O::PrecipitationRate_mm_per_h,        0.0, FloatMax },
            { E::Wetness_frac,                    EKind::Number, &O::Wetness_frac,                     -1.0,  1.0 },
            { E::WindVelocity_m_per_s,            EKind::Vector, nullptr,                                0.0,  0.0 },
        };
        const TArray<FString> Names = FThermalEnvOverrides::FieldNames();
        check(Names.Num() == static_cast<int32>(UE_ARRAY_COUNT(Specs)));
        TArray<FEnvField> Out;
        for (int32 i = 0; i < Names.Num(); ++i)
        {
            FEnvField F;
            F.Field = Specs[i].Field;
            // The climate group is the eight fields before AirTemperature_C (FThermalEnvOverrides::ClimateOnly).
            F.Group = static_cast<uint8>(Specs[i].Field) < static_cast<uint8>(E::AirTemperature_C) ? EGroup::Climate : EGroup::Weather;
            F.Kind = Specs[i].Kind;
            F.CppName = Names[i];
            F.WireName = CppToWire(Names[i]);
            F.Number = Specs[i].Number;
            F.Min = Specs[i].Min;
            F.Max = Specs[i].Max;
            Out.Add(MoveTemp(F));
        }
        return Out;
    }();
    return Table;
}

const TCHAR* GroupName(EGroup Group)
{
    return Group == EGroup::Climate ? TEXT("climate") : TEXT("weather");
}

const TArray<FString>& Units()
{
    static const TArray<FString> List = {
        TEXT("C"), TEXT("h"), TEXT("pct"), TEXT("frac"), TEXT("mm_per_h"), TEXT("m_per_s"), TEXT("W_per_m2K"),
    };
    return List;
}

FString FindUnit(const FString& Name, bool bWire)
{
    FString Best;
    for (const FString& Unit : Units())
    {
        const FString Suffix = TEXT("_") + (bWire ? Unit.ToLower() : Unit);
        if (Name.Len() > Suffix.Len() && Name.EndsWith(Suffix, ESearchCase::CaseSensitive) && Unit.Len() > Best.Len())
        {
            Best = Unit;
        }
    }
    return Best;
}

FString CppToWire(const FString& CppName)
{
    const FString Unit = FindUnit(CppName, /*bWire=*/false);
    const FString Base = Unit.IsEmpty() ? CppName : CppName.LeftChop(Unit.Len() + 1);
    FString Snake;
    for (int32 i = 0; i < Base.Len(); ++i)
    {
        const TCHAR Ch = Base[i];
        if (FChar::IsUpper(Ch) && i > 0) { Snake += TEXT("_"); }
        Snake.AppendChar(FChar::ToLower(Ch));
    }
    return Unit.IsEmpty() ? Snake : Snake + TEXT("_") + Unit.ToLower();
}

FString WireToCpp(const FString& WireName)
{
    const FString Unit = FindUnit(WireName, /*bWire=*/true);
    const FString Base = Unit.IsEmpty() ? WireName : WireName.LeftChop(Unit.Len() + 1);
    TArray<FString> Parts;
    Base.ParseIntoArray(Parts, TEXT("_"));
    FString Pascal;
    for (const FString& Part : Parts)
    {
        Pascal += Part.Left(1).ToUpper() + Part.Mid(1);
    }
    return Unit.IsEmpty() ? Pascal : Pascal + TEXT("_") + Unit;
}

FString VolumeName(const AWeatherEnvironmentVolume* Volume)
{
    return RS::Thermal::MakeActorKeyName(Volume).ToString();
}

AWeatherEnvironmentVolume* FindVolume(const UThermalWorldSubsystem& Subsys, const FString& Name, FString& OutWhyNot)
{
    // NOTE: never the editor label, which is not cooked; a TAGGED volume answers to its RS_Name only,
    // not to its FName (ADR-0024's rule yields one name). Matched as sent, ignoring case: no trim.
    AWeatherEnvironmentVolume* Found = nullptr;
    for (AWeatherEnvironmentVolume* Vol : Subsys.GetRegisteredEnvironmentVolumes())
    {
        if (!VolumeName(Vol).Equals(Name, ESearchCase::IgnoreCase)) { continue; }
        if (Found)
        {
            // Two volumes carrying one RS_Name (a copy-pasted tagged actor): either would be an arbitrary pick.
            OutWhyNot = FString::Printf(TEXT("registered volumes '%s' and '%s' share the name '%s' (give each a distinct "
                                             "RS_Name tag)"), *Found->GetPathName(), *Vol->GetPathName(), *Name);
            return nullptr;
        }
        Found = Vol;
    }
    if (!Found)
    {
        OutWhyNot = FString::Printf(TEXT("no registered weather volume is named '%s' (its RS_Name tag, else its FName; "
                                         "RS ADR-0024)"), *Name);
    }
    return Found;
}

bool ReadChanges(const UThermalWorldSubsystem& Subsys, const TSharedPtr<FJsonObject>& Doc, FChanges& Out, FProblem& OutProblem)
{
    Out = FChanges();
    if (!Doc.IsValid()) { return true; }
    for (const auto& KV : Doc->Values)
    {
        const FString Key = RS::Json::KeyString(KV.Key);
        const TSharedPtr<FJsonValue>& V = KV.Value;
        const bool bNull = !V.IsValid() || V->IsNull();
        if (Key.Equals(TEXT("world"), ESearchCase::IgnoreCase))
        {
            Out.bWorld = true;
            if (bNull) { Out.World.bClearAll = true; continue; }
            if (V->Type != EJson::Object)
            {
                return Refuse(OutProblem, EProblem::BadValue, TEXT("world"),
                    FString::Printf(TEXT("'world' is a layer object or null, not %s"), JsonTypeName(V->Type)));
            }
            if (!ReadLayer(V->AsObject(), TEXT("world"), nullptr, Out.World, OutProblem)) { return false; }
        }
        else if (Key.Equals(TEXT("volumes"), ESearchCase::IgnoreCase))
        {
            if (bNull) { Out.bClearAllVolumes = true; continue; }
            if (V->Type != EJson::Object)
            {
                return Refuse(OutProblem, EProblem::BadValue, TEXT("volumes"),
                    FString::Printf(TEXT("'volumes' is an object of volume name to layer, or null; not %s"), JsonTypeName(V->Type)));
            }
            for (const auto& Entry : V->AsObject()->Values)
            {
                const FString Name = RS::Json::KeyString(Entry.Key);
                const FString At = JoinPath(TEXT("volumes"), Name);
                FString WhyNot;
                AWeatherEnvironmentVolume* Vol = FindVolume(Subsys, Name, WhyNot);
                if (!Vol)
                {
                    return Refuse(OutProblem, EProblem::VolumeNotFound, At, FString::Printf(TEXT("'%s': %s"), *At, *WhyNot));
                }
                FVolumeChange& Change = Out.Volumes.AddDefaulted_GetRef();
                Change.Volume = Vol;
                const TSharedPtr<FJsonValue>& Layer = Entry.Value;
                if (!Layer.IsValid() || Layer->IsNull()) { Change.Change.bClearAll = true; continue; }
                if (Layer->Type != EJson::Object)
                {
                    return Refuse(OutProblem, EProblem::BadValue, At,
                        FString::Printf(TEXT("'%s' is a layer object or null, not %s"), *At, JsonTypeName(Layer->Type)));
                }
                if (!ReadLayer(Layer->AsObject(), At, Vol, Change.Change, OutProblem)) { return false; }
            }
        }
        else
        {
            return Refuse(OutProblem, EProblem::UnknownKey, Key,
                FString::Printf(TEXT("'%s': a change holds 'world' and 'volumes' (RS ADR-0048 decision 2)"), *Key));
        }
    }
    return true;
}

TArray<FString> ApplyChanges(UThermalWorldSubsystem& Subsys, const FChanges& Changes)
{
    // Clears first, then values: within one layer a key is either null or a value, so the order only
    // matters across levels ("climate": null beside a weather value), where it is the document's meaning.
    auto ApplyLayer = [&Subsys](const AWeatherEnvironmentVolume* Volume, const FLayerChange& C)
    {
        for (const FEnvField& F : Fields())
        {
            const bool bClear = C.bClearAll || C.Cleared.Contains(F.Field)
                || (F.Group == EGroup::Climate ? C.bClearClimate : C.bClearWeather);
            if (bClear) { Subsys.ClearEnvOverride(Volume, F.Field); }
        }
        Subsys.MergeEnvOverrides(Volume, C.Set);
    };
    if (Changes.bWorld) { ApplyLayer(nullptr, Changes.World); }
    if (Changes.bClearAllVolumes)
    {
        FLayerChange ClearAll;
        ClearAll.bClearAll = true;
        for (const AWeatherEnvironmentVolume* Vol : Subsys.GetRegisteredEnvironmentVolumes()) { ApplyLayer(Vol, ClearAll); }
    }
    for (const FVolumeChange& V : Changes.Volumes) { ApplyLayer(V.Volume, V.Change); }

    // ADR-0048 decision 4a, the accepted cases, judged on the state just written (the call may have set
    // the sky model in the same breath).
    TArray<FString> Lines;
    if (Changes.bWorld)
    {
        const UThermalClimateProfile& Bedrock =
            Subsys.DefaultClimateProfile ? *Subsys.DefaultClimateProfile : *GetDefault<UThermalClimateProfile>();
        AddUnreadLines(TEXT("world"), Bedrock, nullptr, Changes.World.Set, Subsys.GetWorldEnvOverrides(), Lines);
    }
    for (const FVolumeChange& V : Changes.Volumes)
    {
        if (!V.Volume->ClimateProfile) { continue; }   // a climate value there was refused (ReadLayer)
        const FThermalEnvOverrides* Current = Subsys.FindVolumeEnvOverrides(V.Volume);
        AddUnreadLines(FString::Printf(TEXT("volume '%s'"), *VolumeName(V.Volume)), *V.Volume->ClimateProfile, V.Volume,
                       V.Change.Set, Current ? *Current : FThermalEnvOverrides(), Lines);
    }
    if (!Lines.IsEmpty())
    {
        UE_LOG(LogThermalWorld, Warning,
            TEXT("Environment overrides set but not read (RS ADR-0048 decision 4a; kept, in case the model changes): %s"),
            *FString::Join(Lines, TEXT("; ")));
    }
    return Lines;
}

TSharedRef<FJsonObject> ValuesToJson(const FThermalEnvOverrides& Values, bool bEveryField)
{
    // The fields in sorted wire-name order (the header's NOTE): the groups are, already.
    static const TArray<const FEnvField*> Sorted = []()
    {
        TArray<const FEnvField*> S;
        for (const FEnvField& F : Fields()) { S.Add(&F); }
        Algo::Sort(S, [](const FEnvField* A, const FEnvField* B) { return FCString::Strcmp(*A->WireName, *B->WireName) < 0; });
        return S;
    }();
    TSharedRef<FJsonObject> Out = MakeShared<FJsonObject>();
    for (const EGroup Group : { EGroup::Climate, EGroup::Weather })
    {
        TSharedRef<FJsonObject> G = MakeShared<FJsonObject>();
        for (const FEnvField* FieldPtr : Sorted)
        {
            const FEnvField& F = *FieldPtr;
            if (F.Group != Group) { continue; }
            if (IsSet(Values, F))  { G->SetField(F.WireName, ValueToJson(Values, F)); }
            else if (bEveryField)  { G->SetField(F.WireName, MakeShared<FJsonValueNull>()); }
        }
        if (bEveryField || G->Values.Num() > 0) { Out->SetObjectField(GroupName(Group), G); }
    }
    return Out;
}

TSharedRef<FJsonObject> LayerToJson(const UThermalWorldSubsystem& Subsys, const AWeatherEnvironmentVolume* Volume)
{
    TSharedRef<FJsonObject> Out = MakeShared<FJsonObject>();
    Out->SetObjectField(TEXT("authored"), ValuesToJson(Subsys.GetAuthoredEnvLayer(Volume), /*bEveryField=*/true));
    const FThermalEnvOverrides* Overrides = Volume ? Subsys.FindVolumeEnvOverrides(Volume) : &Subsys.GetWorldEnvOverrides();
    Out->SetObjectField(TEXT("overrides"), ValuesToJson(Overrides ? *Overrides : FThermalEnvOverrides(), /*bEveryField=*/false));
    return Out;
}

TSharedRef<FJsonObject> VolumesToJson(const UThermalWorldSubsystem& Subsys, const TArray<AWeatherEnvironmentVolume*>& Volumes,
                                      TArray<const AWeatherEnvironmentVolume*>& OutLeftOut)
{
    OutLeftOut.Reset();
    // Which volume keeps a shared name is decided in the given order; the keys then go out sorted.
    TArray<TPair<FString, const AWeatherEnvironmentVolume*>> Kept;
    TSet<FString> Taken;   // NOTE: FString's hash and == ignore case, as FJsonObject's keys do (ADR-0044 decision 6)
    for (const AWeatherEnvironmentVolume* Vol : Volumes)
    {
        const FString Name = VolumeName(Vol);
        if (Taken.Contains(Name)) { OutLeftOut.Add(Vol); continue; }
        Taken.Add(Name);
        Kept.Emplace(Name, Vol);
    }
    Algo::Sort(Kept, [](const TPair<FString, const AWeatherEnvironmentVolume*>& A,
                        const TPair<FString, const AWeatherEnvironmentVolume*>& B)
    {
        return FCString::Strcmp(*A.Key, *B.Key) < 0;
    });
    TSharedRef<FJsonObject> Out = MakeShared<FJsonObject>();
    for (const TPair<FString, const AWeatherEnvironmentVolume*>& K : Kept)
    {
        Out->SetObjectField(K.Key, LayerToJson(Subsys, K.Value));
    }
    return Out;
}

TSharedRef<FJsonObject> StateToJson(const UThermalWorldSubsystem* Subsys, TArray<const AWeatherEnvironmentVolume*>& OutLeftOut)
{
    // No subsystem: the class default holds no profile, no overrides and no volume, so it writes what a
    // world with nothing in it would.
    const UThermalWorldSubsystem& S = Subsys ? *Subsys : *GetDefault<UThermalWorldSubsystem>();
    TSharedRef<FJsonObject> Out = MakeShared<FJsonObject>();
    Out->SetObjectField(TEXT("volumes"), VolumesToJson(S, S.GetRegisteredEnvironmentVolumes(), OutLeftOut));
    Out->SetObjectField(TEXT("world"), LayerToJson(S, nullptr));
    return Out;
}

TSharedRef<FJsonObject> EnvironmentToJson(const FThermalEnvironment& Env)
{
    FThermalEnvOverrides V;
    V.ClearSkyModel                   = Env.ClearSkyModel;
    V.ConvectionCoefficient_W_per_m2K = Env.ConvectionCoefficient_W_per_m2K;
    V.SolarBulkGain_C                 = Env.SolarBulkGain_C;
    V.SolarSurfaceGain_C              = Env.SolarSurfaceGain_C;
    V.AirTemperature_C                = Env.AirTemperature_C;
    V.Humidity_pct                    = Env.Humidity_pct;
    V.CloudCover_frac                 = Env.CloudCover;
    V.PrecipitationRate_mm_per_h      = Env.PrecipitationIntensity;
    V.Wetness_frac                    = Env.Wetness;
    V.WindVelocity_m_per_s            = Env.WindVelocity;
    return ValuesToJson(V, /*bEveryField=*/false);
}
}
