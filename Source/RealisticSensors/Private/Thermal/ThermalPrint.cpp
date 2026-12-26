// ThermalPrint.cpp — see Thermal/ThermalPrint.h.
#include "Thermal/ThermalPrint.h"

#include "Algo/BinarySearch.h"
#include "Thermal/MaterialThermalLibrary.h"

namespace RS::Thermal::Print
{
    FTouched ToucherOf(const EThermalToucher Toucher)
    {
        // Ordinary handbook values, no source of their own. Skin: warm living tissue, the values the fade was first worked out
        // and checked with (RS ADR-0063). Can: water that stands still; what stirs in a can would make its print stronger.
        return Toucher == EThermalToucher::Can ? FTouched{ 0.60, 1000.0, 4186.0, 0.0 } : FTouched{ 0.37, 1100.0, 3400.0, 0.0 };
    }

    bool TouchedOf(const FMaterialThermal& Thermal, FTouched& Out)
    {
        const FTouched Read{ Thermal.Conductivity_W_per_mK, Thermal.Density_kg_per_m3, Thermal.SpecificHeat_J_per_kgK, Thermal.Thickness_mm };
        for (const double V : { Read.Conductivity_W_per_mK, Read.Density_kg_per_m3, Read.SpecificHeat_J_per_kgK, Read.Thickness_mm })
        {
            if (!(V > 0.0) || !FMath::IsFinite(V)) { return false; }
        }
        Out = Read;
        return true;
    }

    bool TouchedOf(const FMaterialThermal& Thermal, const EThermalMaterialPreset Preset, FTouched& Out)
    {
        // Old data: what was stamped before Thickness_mm was there holds none, and may hold the struct's own density, specific heat
        // and conductivity, which its preset did not set then.
        return TouchedOf(Thermal, Out) || (Preset != EThermalMaterialPreset::Custom && TouchedOf(GetThermalPresetProperties(Preset), Out));
    }

    FTouched TouchedOf(const FMaterialTypeEntry& Type)
    {
        FTouched Out;
        if (TouchedOf(Type.Thermal, Type.ThermalPreset, Out)) { return Out; }
        FMaterialThermal Own = Type.Thermal;
        Own.Thickness_mm = FTouched().Thickness_mm;
        TouchedOf(Own, Out);
        return Out;
    }

    double FFade::PlaceOf(const double Since_s)
    {
        constexpr double First_s = 0.01;   // the first step: below it the share has hardly moved
        return FMath::Loge(FMath::Max(Since_s, 0.0) + First_s);
    }

    FFade::FFade(const FTouched& Touched, const FTouched& Toucher, const double Touched_s, const double Air_W_per_m2K)
    {
        // Cells from the touching face outward: the toucher's, last to first, then the slab's. Both grids are fine at the face and
        // grow away from it, since a short touch lives in the first tenths of a millimetre.
        constexpr int32 SlabCells = 96, ToucherCells = 64, NumCells = ToucherCells + SlabCells, TouchSteps = 128;
        constexpr double FirstStep_s = 0.01, Growth = 0.05, Longest_s = 30.0 * 86400.0;

        auto Edge = [](int32 i, int32 Num, double Deep) { return FMath::Square(static_cast<double>(i) / Num) * Deep; };
        TArray<double> Capacity, Middle;   // J/m2K of a cell; its middle's distance from the face, m
        Capacity.SetNumUninitialized(NumCells);
        Middle.SetNumUninitialized(NumCells);
        auto Lay = [&](const FTouched& Of, double Deep, int32 Num, TFunctionRef<int32(int32)> At)
        {
            for (int32 i = 0; i < Num; ++i)
            {
                const double A = Edge(i, Num, Deep), B = Edge(i + 1, Num, Deep);
                Capacity[At(i)] = Of.Density_kg_per_m3 * Of.SpecificHeat_J_per_kgK * (B - A);
                Middle[At(i)] = 0.5 * (A + B);
            }
        };
        // Six times how far heat gets in the time: what lies deeper takes no part.
        Lay(Toucher, 6.0 * FMath::Sqrt(Toucher.Diffusivity_m2_per_s() * Touched_s), ToucherCells, [](int32 i) { return ToucherCells - 1 - i; });
        Lay(Touched, Touched.Thickness_mm * 1e-3, SlabCells, [](int32 i) { return ToucherCells + i; });

        TArray<double> Through;   // W/m2K between a cell and the next
        Through.SetNumZeroed(NumCells);
        for (int32 i = 0; i + 1 < NumCells; ++i)
        {
            Through[i] = i == ToucherCells - 1
                ? 1.0 / (Middle[i] / Toucher.Conductivity_W_per_mK + Middle[i + 1] / Touched.Conductivity_W_per_mK)
                : (i < ToucherCells ? Toucher : Touched).Conductivity_W_per_mK / FMath::Abs(Middle[i + 1] - Middle[i]);
        }

        // One implicit step of the cells from First on; the slab's far face, and its near one once it is free, give to the air at 0.
        TArray<double> T, Upper;
        T.SetNumUninitialized(NumCells);
        Upper.SetNumUninitialized(NumCells);
        for (int32 i = 0; i < NumCells; ++i) { T[i] = i < ToucherCells ? 1.0 : 0.0; }
        auto Step = [&](const int32 First, const double Dt_s)
        {
            for (int32 i = First; i < NumCells; ++i)
            {
                const double Before = i > First ? Through[i - 1] : First > 0 ? Air_W_per_m2K : 0.0;
                const double After = i + 1 < NumCells ? Through[i] : Air_W_per_m2K;
                const double Held = Capacity[i] / Dt_s;
                const double Left = i > First ? Before * Upper[i - 1] : 0.0;
                const double Down = Held + Before + After - Left;
                Upper[i] = i + 1 < NumCells ? After / Down : 0.0;
                T[i] = (Held * T[i] + (i > First ? Before * T[i - 1] : 0.0)) / Down;
            }
            for (int32 i = NumCells - 2; i >= First; --i) { T[i] += Upper[i] * T[i + 1]; }
        };

        for (int32 i = 0; i < TouchSteps; ++i)
        {
            Step(0, Touched_s * (FMath::Square((i + 1.0) / TouchSteps) - FMath::Square(static_cast<double>(i) / TouchSteps)));
        }
        // NOTE: a share has a floor, so that every material, however strange its numbers, has a first share to divide by and a second
        // one: the table ends by what is left of the first.
        auto Share = [](const double S, const double Most) { constexpr double Least = 1e-12; return S > Least ? FMath::Min(S, Most) : Least; };
        const double FromIt = Toucher.Conductivity_W_per_mK / Middle[ToucherCells - 1], Into = Touched.Conductivity_W_per_mK / Middle[ToucherCells];
        Places.Add(PlaceOf(0.0));
        Shares.Add(Share((T[ToucherCells - 1] * FromIt + T[ToucherCells] * Into) / (FromIt + Into), 1.0));   // where the two meet
        for (double t = 0.0; t < Longest_s && Shares.Last() >= 0.5 * GoneShare * Shares[0];)
        {
            const double Dt_s = FMath::Max(Growth * t, FirstStep_s);
            Step(ToucherCells, Dt_s);
            t += Dt_s;
            Places.Add(PlaceOf(t));
            Shares.Add(Share(T[ToucherCells], Shares.Last()));
        }
    }

    double FFade::ShareAt(const double Since_s) const
    {
        const double Place = PlaceOf(Since_s);
        const int32 After = Algo::UpperBound(Places, Place);
        if (After == 0) { return Shares[0]; }
        if (After == Places.Num()) { return Place == Places.Last() ? Shares.Last() : 0.0; }
        return FMath::Lerp(Shares[After - 1], Shares[After], (Place - Places[After - 1]) / (Places[After] - Places[After - 1]));
    }

    double FFade::HalfLeft_s() const
    {
        const double Half = 0.5 * Shares[0];
        int32 i = 1;
        while (i < Shares.Num() - 1 && Shares[i] > Half) { ++i; }
        const double Fell = Shares[i - 1] - Shares[i];
        return FMath::Exp(FMath::Lerp(Places[i - 1], Places[i], Fell > 0.0 ? FMath::Clamp((Shares[i - 1] - Half) / Fell, 0.0, 1.0) : 1.0)) - FMath::Exp(PlaceOf(0.0));
    }

    TSharedRef<const FFade> FFade::Shared(const FTouched& Touched, const EThermalToucher Toucher, const double Touched_s)
    {
        check(IsInGameThread());
        struct FKept
        {
            FTouched Touched;
            EThermalToucher Toucher;
            double Touched_s;
            TWeakPtr<const FFade> Fade;
        };
        static TArray<FKept> Kept;
        Kept.RemoveAllSwap([](const FKept& K) { return !K.Fade.IsValid(); });
        for (const FKept& K : Kept)
        {
            if (K.Touched == Touched && K.Toucher == Toucher && K.Touched_s == Touched_s) { return K.Fade.Pin().ToSharedRef(); }
        }
        const TSharedRef<const FFade> New = MakeShared<const FFade>(Touched, ToucherOf(Toucher), Touched_s);
        Kept.Add({ Touched, Toucher, Touched_s, New });
        return New;
    }

    FSpread Spread(const EThermalUseShape Shape, const EThermalPictureLay Lay, const FVector& Half, const double SoftEdge, const double Sigma_cm)
    {
        FSpread Out;
        Out.HalfExtent_cm = Half;
        Out.Blur_cm = FMath::Sqrt(3.0) * Sigma_cm;   // a texel that wide, read as the shader reads a blurred print (RsThermalPictureSoft)
        const double Var = Sigma_cm * Sigma_cm;
        if (Shape == EThermalUseShape::Picture)
        {
            Out.SoftEdge = 0.5;   // of the depth: a surface further than half of it from the point fades out
            if (Lay == EThermalPictureLay::ByTexture) { return Out; }
            // Past the last mip the picture is stretched and pales by as much. A picture's own spread is a guess: a fifth of its half
            // size squared, a little less than a full rectangle's third.
            constexpr double Own = 0.2, LastMip = 1.0 / 48.0;   // its texel is a quarter of the longer half size
            const int32 Long = Half.X >= Half.Y ? 0 : 1, Short = 1 - Long;
            const double L2 = Half[Long] * Half[Long], S2 = Half[Short] * Half[Short];
            const double NewL2 = FMath::Max((Own * L2 + Var) / (Own + LastMip), L2);
            // The filter spreads the shorter side by as many cm as the longer, up to PrintLongest texels of its own.
            double NewS2 = (Own * S2 + Var - LastMip * NewL2) / Own;
            constexpr double Most = FMath::Square(static_cast<double>(Use::PrintLongest));
            if (NewL2 > Most * NewS2) { NewS2 = (Own * S2 + Var) / (Own + LastMip * Most); }
            Out.HalfExtent_cm[Long] = FMath::Sqrt(NewL2);
            Out.HalfExtent_cm[Short] = FMath::Sqrt(FMath::Max(NewS2, S2));
            Out.Share = Half.X * Half.Y / (Out.HalfExtent_cm.X * Out.HalfExtent_cm.Y);
            return Out;
        }

        // The edge is a smooth step of a width W; one of that kind spreads by W / sqrt(20).
        const double Smaller = FMath::Min(Half.X, Half.Y);
        const double Edge = FMath::Clamp(SoftEdge, 0.01, 1.0) * Smaller, Wide2 = Edge * Edge + 20.0 * Var;
        if (Shape == EThermalUseShape::Box)
        {
            // Each axis by itself: its flat part shrinks as its edge widens about the same place; once none is left it is one hump, as
            // wide and as full as the spread rectangle.
            const double Wide = FMath::Sqrt(Wide2);
            for (const int32 Axis : { 0, 1 })
            {
                const double Flat = Half[Axis] - 0.5 * Edge;   // to the middle of its edge
                if (Flat >= 0.5 * Wide)
                {
                    Out.HalfExtent_cm[Axis] = Flat + 0.5 * Wide;
                    continue;
                }
                Out.HalfExtent_cm[Axis] = FMath::Sqrt((Flat * Flat / 3.0 + Wide2 / 20.0) * 7.5);
                Out.Share *= 2.0 * Flat / Out.HalfExtent_cm[Axis];
            }
            Out.SoftEdge = Wide;
            return Out;
        }
        // Round: the same with the area in place of the length. An oval counts as the round one of its area.
        const double R = FMath::Sqrt(Half.X * Half.Y), Flat = R - 0.5 * Edge, Area = Flat * Flat + Edge * Edge / 20.0;
        double Reach, Share = 1.0;
        if (Wide2 <= Area / 0.3)
        {
            Reach = FMath::Sqrt(FMath::Max(Area - Wide2 / 20.0, 0.0)) + 0.5 * FMath::Sqrt(Wide2);
            Out.SoftEdge = FMath::Sqrt(Wide2) / Reach;
        }
        else
        {
            Reach = FMath::Sqrt(Area / 0.3 + 8.4 * (Wide2 - Area / 0.3) / 20.0);
            Out.SoftEdge = 1.0;
            Share = Area / (0.3 * Reach * Reach);
        }
        Out.HalfExtent_cm.X += Reach - R;
        Out.HalfExtent_cm.Y += Reach - R;
        Out.Share = Share * Reach * Reach / (Out.HalfExtent_cm.X * Out.HalfExtent_cm.Y);
        return Out;
    }
}
