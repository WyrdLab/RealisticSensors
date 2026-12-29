// ThermalUseRecipes.cpp — see Thermal/ThermalUseRecipes.h.
#include "Thermal/ThermalUseRecipes.h"

int32 UThermalUseRecipes::Edits = 0;

const FThermalUseRecipe* UThermalUseRecipes::Find(const FName Name) const
{
    return Name.IsNone() ? nullptr : Recipes.FindByPredicate([Name](const FThermalUseRecipe& Recipe) { return Recipe.Name == Name; });
}

bool FThermalUseRecipe::StandsFor(const FString& Label) const
{
    const FString Asked = Label.TrimStartAndEnd();
    return !Asked.IsEmpty() && ForLabels.ContainsByPredicate([&Asked](const FString& Known) { return Known.TrimStartAndEnd().Equals(Asked, ESearchCase::IgnoreCase); });
}

#if WITH_EDITOR
void UThermalUseRecipes::PostEditChangeProperty(FPropertyChangedEvent& Event)
{
    Super::PostEditChangeProperty(Event);
    ++Edits;
}
#endif

namespace RS::Thermal::Use
{
    FQuat FrontRotation(const EThermalUseFront Front)
    {
        switch (Front)
        {
        case EThermalUseFront::MinusX: return FRotator(0.0, 180.0, 0.0).Quaternion();
        case EThermalUseFront::PlusY:  return FRotator(0.0, 90.0, 0.0).Quaternion();
        case EThermalUseFront::MinusY: return FRotator(0.0, -90.0, 0.0).Quaternion();
        default:                       return FQuat::Identity;
        }
    }

    bool GoesBy(const FThermalUsePart& Part, const FString& Name)
    {
        auto Holds = [&Name](const FString& Word) { return !Word.IsEmpty() && Name.Contains(Word, ESearchCase::IgnoreCase); };
        return Part.Words.ContainsByPredicate(Holds) && !Part.NotWords.ContainsByPredicate(Holds);
    }

    int32 EndOfWheel(const FThermalUsePart& Part, const FString& Name)
    {
        FString Rest = Name.ToLower();
        for (const FString& Word : Part.Words) { if (!Word.IsEmpty()) { Rest.ReplaceInline(*Word.ToLower(), TEXT(" ")); } }
        if (Rest.Contains(TEXT("front"))) { return 1; }
        if (Rest.Contains(TEXT("rear")) || Rest.Contains(TEXT("back"))) { return -1; }
        for (TCHAR& C : Rest.GetCharArray()) { if (C && !FChar::IsAlpha(C)) { C = TEXT(' '); } }
        TArray<FString> Short;
        Rest.ParseIntoArrayWS(Short);
        int32 Sides = 0;
        for (const FString& One : Short)
        {
            if (One == TEXT("f") || One == TEXT("fl") || One == TEXT("fr") || One == TEXT("lf") || One == TEXT("rf")) { return 1; }
            if (One == TEXT("b") || One == TEXT("bl") || One == TEXT("br") || One == TEXT("lb") || One == TEXT("rb")
                || One == TEXT("rl") || One == TEXT("rr") || One == TEXT("lr")) { return -1; }
            Sides += One == TEXT("l") || One == TEXT("r");
        }
        // NOTE: an r alone may be right as well as rear. With a second letter for the side one of the two is the rear.
        return Sides >= 2 && Short.Contains(TEXT("r")) ? -1 : 0;
    }

    TOptional<EThermalUseFront> FrontByParts(const FThermalUseRecipe& Recipe, const FBox& Box, TConstArrayView<FModelPart> Parts)
    {
        if (!Box.IsValid) { return {}; }
        const FVector Middle = Box.GetCenter();
        FVector Wheels[2] = { FVector::ZeroVector, FVector::ZeroVector }, Others = FVector::ZeroVector;   // front and rear
        int32 Num[2] = {};
        for (const FThermalUsePart& Part : Recipe.Parts)
        {
            // How far in front of the middle the recipe has it, as a share of the length: 0.35 for a hood.
            const double InFront = Part.bGuess ? 0.5 - Part.GuessPlace.X : 0.0;
            for (const FModelPart& Model : Parts)
            {
                const FString Name = Model.Name.ToString();
                if (!GoesBy(Part, Name)) { continue; }
                if (Part.Kind == EThermalUsePartKind::Wheels)
                {
                    const int32 End = EndOfWheel(Part, Name);
                    if (End == 0) { continue; }
                    Wheels[End < 0] += Model.Center - Middle;
                    ++Num[End < 0];
                }
                else if (!Model.bOther) { Others += InFront * (Model.Center - Middle); }
            }
        }
        for (int32 i = 0; i < 2; ++i) { if (Num[i] > 0) { Wheels[i] /= Num[i]; } }   // an end without one: the middle
        const bool bWheels = Num[0] + Num[1] > 0;
        const FVector Way = bWheels ? Wheels[0] - Wheels[1] : Others;
        // Along its length alone: the one wheel or pipe it names lies at a side too.
        const FVector Size = Box.GetSize();
        const bool bAlongY = Size.Y > Size.X;
        const double Along = bAlongY ? Way.Y : Way.X;
        // Too near the middle to say: a wheel's end by a tenth of the length, a hood that lies a tenth of it from the middle.
        if (FMath::Abs(Along) < (bWheels ? 0.1 : 0.1 * 0.35) * (bAlongY ? Size.Y : Size.X)) { return {}; }
        return bAlongY ? (Along > 0.0 ? EThermalUseFront::PlusY : EThermalUseFront::MinusY) : (Along > 0.0 ? EThermalUseFront::PlusX : EThermalUseFront::MinusX);
    }

    namespace
    {
        /** A wheel in the vehicle's own directions. */
        struct FWheel
        {
            FName RidesOn;
            FVector Center = FVector::ZeroVector;
            double Radius = 0.0, HalfWidth = 0.0;
            int32 Quadrant = 0;
        };

        const TCHAR* const CornerNames[4] = {TEXT("front_left"), TEXT("front_right"), TEXT("rear_left"), TEXT("rear_right")};

        /** The wheels the model names, then the corners it left empty. */
        TArray<FWheel> FindWheels(const FThermalUsePart& Part, const FBox& Body, const FQuat& ToActor, TConstArrayView<FModelPart> Parts,
                                  TArray<FString>& OutPlaces)
        {
            const FVector Size = Body.GetSize();
            const double L = Size.X, W = Size.Y;
            // The proportions of an ordinary car of today (4.5 m long, 1.8 m wide, 1.5 m high, wheels 0.65 m across): read
            // off a few side views, not a standard. They only place what the model itself does not name.
            const double Radius = 0.072 * L, HalfWidth = 0.09 * W;
            auto QuadrantOf = [&Body](const FVector& C) { return (C.X < Body.GetCenter().X ? 2 : 0) + (C.Y > Body.GetCenter().Y ? 1 : 0); };
            TArray<FWheel> Wheels;
            auto InCorner = [&Wheels](const int32 q) { return Wheels.ContainsByPredicate([q](const FWheel& Wheel) { return Wheel.Quadrant == q; }); };
            for (const FModelPart& Named : Parts)
            {
                if (!GoesBy(Part, Named.Name.ToString())) { continue; }
                FWheel Wheel;
                Wheel.RidesOn = Named.Name;
                Wheel.Center = ToActor.UnrotateVector(Named.Center);
                const FVector Half = ToActor.UnrotateVector(Named.HalfExtent).GetAbs();
                if (Half.GetMax() > 0.0)
                {
                    Wheel.Radius = FMath::Max(Half.X, Half.Z);
                    Wheel.HalfWidth = FMath::Clamp(Half.Y, 0.03 * W, 0.15 * W);
                    if (Wheel.Radius < 0.5 * Radius || Wheel.Radius > 1.8 * Radius) { continue; }   // a wheel nut, or four wheels in one mesh
                }
                else   // a bone or a socket: as high above the bottom as the hub it stands for
                {
                    Wheel.Radius = FMath::Clamp(Wheel.Center.Z - Body.Min.Z, 0.5 * Radius, 1.5 * Radius);
                    Wheel.HalfWidth = HalfWidth;
                }
                if (!Body.ExpandBy(0.1 * Size).IsInsideOrOn(Wheel.Center)) { continue; }
                const bool bSame = Wheels.ContainsByPredicate([&](const FWheel& Other)
                {
                    const FVector D = (Other.Center - Wheel.Center).GetAbs();
                    return FMath::Max(D.X, D.Z) < Radius && D.Y < 0.3 * W;
                });
                // Room is kept for a wheel in each corner still empty.
                Wheel.Quadrant = QuadrantOf(Wheel.Center);
                int32 Empty = 0;
                for (int32 q = 0; q < 4; ++q) { Empty += q != Wheel.Quadrant && !InCorner(q); }
                if (bSame || Wheels.Num() + 1 + Empty > MaxWheels) { continue; }
                Wheels.Add(Wheel);
                OutPlaces.Add(FString::Printf(TEXT("%s %s by its name '%s' (%s)"), *Part.Name.ToString(), CornerNames[Wheel.Quadrant], *Named.Name.ToString(), Named.Kind));
            }
            for (int32 q = 0; q < 4; ++q)
            {
                if (InCorner(q)) { continue; }
                OutPlaces.Add(FString::Printf(TEXT("%s %s %s"), *Part.Name.ToString(), CornerNames[q], Part.bGuess ? TEXT("guessed") : TEXT("not named, left out")));
                if (!Part.bGuess) { continue; }
                FWheel& Wheel = Wheels.AddDefaulted_GetRef();
                const double FromNose = q < 2 ? 0.195 : 1.0 - 0.215, FromLeft = (q & 1) ? 1.0 - 0.09 : 0.09;
                Wheel.Center = FVector(Body.Max.X - FromNose * L, Body.Min.Y + FromLeft * W, Body.Min.Z + Radius);
                Wheel.Radius = Radius;
                Wheel.HalfWidth = HalfWidth;
                Wheel.Quadrant = q;
            }
            return Wheels;
        }
    }

    TArray<FThermalUseSpot> PlaceRecipe(const FThermalUseRecipe& Recipe, const FBox& Box, const EThermalUseFront Front,
                                        TConstArrayView<FModelPart> Parts, TArray<FString>& OutPlaces)
    {
        OutPlaces.Reset();
        TArray<FThermalUseSpot> Spots;
        if (!Box.IsValid) { return Spots; }
        const FQuat ToActor = FrontRotation(Front);
        const FBox Body = Box.TransformBy(FTransform(ToActor.Inverse()));
        const FVector Size = Body.GetSize();
        if (Size.GetMin() < MinSide_cm) { return Spots; }

        // One part of the model: its box, in the actor's axes, and the spots on it.
        auto Add = [&](const FThermalUsePart& Part, const FName RidesOn, const FVector& Center, const FVector& Half, const FQuat& Turn, const FString& Tail)
        {
            for (const FThermalUseRecipeSpot& From : Part.Spots)
            {
                FThermalUseSpot& Spot = Spots.AddDefaulted_GetRef();
                static_cast<FThermalUseLaw&>(Spot) = From;
                Spot.Name = FName(From.Name.ToString() + Tail);
                Spot.RidesOn = RidesOn;
                FQuat Own = Turn;
                FVector Along = Half;   // the box's half size along the spot's axes
                if (!From.Turn.IsZero())
                {
                    const FQuat InBox = From.Turn.Quaternion();
                    Own = Turn * InBox;
                    for (int32 Axis = 0; Axis < 3; ++Axis)
                    {
                        Along[Axis] = (FTransform(InBox).GetUnitAxis(static_cast<EAxis::Type>(EAxis::X + Axis)) * Half).Size();
                    }
                }
                Spot.Local = FTransform(Own, Center + Turn.RotateVector(From.Place * Half));
                Spot.HalfExtent_cm = From.HalfSize * Along;
            }
        };

        for (const FThermalUsePart& Part : Recipe.Parts)
        {
            if (Part.Kind == EThermalUsePartKind::Wheels)
            {
                const FQuat Axle = FQuat::FindBetweenNormals(FVector::UpVector, FVector::RightVector);
                int32 InCorner[4] = {};
                for (const FWheel& Wheel : FindWheels(Part, Body, ToActor, Parts, OutPlaces))
                {
                    const int32 Which = ++InCorner[Wheel.Quadrant];
                    Add(Part, Wheel.RidesOn, ToActor.RotateVector(Wheel.Center), FVector(Wheel.Radius, Wheel.Radius, Wheel.HalfWidth), ToActor * Axle,
                        FString::Printf(TEXT("_%s"), CornerNames[Wheel.Quadrant]) + (Which > 1 ? FString::Printf(TEXT("_%d"), Which) : FString()));
                }
                continue;
            }
            // NOTE: every one the model names counts: a car with an exhaust on either side has two. A name counts once, as
            //       what rides on it is found by its name (UThermalUseComponent::FindRide).
            const FVector Guess = Part.GuessHalfSize * Size;
            TArray<FName> Named;
            const FModelPart* Hinge = nullptr;
            for (const FModelPart& Model : Parts)
            {
                if (Model.bOther || Named.Contains(Model.Name) || !GoesBy(Part, Model.Name.ToString())) { continue; }
                if (Model.bHinge)
                {
                    if (!Hinge) { Hinge = &Model; }
                    continue;
                }
                Named.Add(Model.Name);
                const bool bSized = Model.HalfExtent.GetMax() > 0.0;
                const FVector Half = bSized ? ToActor.UnrotateVector(Model.HalfExtent).GetAbs() : Guess * ToActor.UnrotateVector(Model.Scale).GetAbs();
                Add(Part, Model.Name, Model.Center, Half.ComponentMax(FVector(bSized ? MinPartHalf_cm : 0.0)), Model.Turn * ToActor,
                    Named.Num() > 1 ? FString::Printf(TEXT("_%d"), Named.Num()) : FString());
                OutPlaces.Add(FString::Printf(TEXT("%s by its name '%s' (%s)"), *Part.Name.ToString(), *Model.Name.ToString(), Model.Kind));
            }
            if (Named.Num() > 0) { continue; }
            // NOTE: never at the hinge: a hood's lies at the windscreen, half a metre behind the hood's middle.
            OutPlaces.Add(FString::Printf(TEXT("%s %s"), *Part.Name.ToString(), !Part.bGuess ? Hinge ? TEXT("of no known size, left out") : TEXT("not named, left out")
                : Hinge ? *FString::Printf(TEXT("guessed, riding on '%s' (%s)"), *Hinge->Name.ToString(), Hinge->Kind) : TEXT("guessed")));
            if (!Part.bGuess) { continue; }
            const FVector At(Body.Max.X - Part.GuessPlace.X * Size.X, Body.Min.Y + Part.GuessPlace.Y * Size.Y, Body.Min.Z + Part.GuessPlace.Z * Size.Z);
            Add(Part, Hinge ? Hinge->Name : FName(), ToActor.RotateVector(At), Guess, ToActor, FString());
        }
        return Spots;
    }
}
