// ThermalShadowMemory.cpp — see Thermal/ThermalShadowMemory.h.
#include "Thermal/ThermalShadowMemory.h"
#include "Thermal/ThermalEquilibrium.h"   // DiurnalOmega_rad_per_s

#include <cmath>

namespace RS::Thermal::ShadowMemory
{
    namespace
    {
        /** x per second of a ground surface: (H/P)² = 1/(2ω·tau²). */
        double GroundRate_per_s(const double Tau_s)
        {
            return 1.0 / (2.0 * static_cast<double>(DiurnalOmega_rad_per_s) * Tau_s * Tau_s);
        }

        /** The spacing aimed at around an age, minutes: MapAges_min's own steps, linear between their middles. */
        double SpacingAt_min(const double Age_min)
        {
            auto Middle = [](int32 i) { return 0.5 * (MapAges_min[i] + MapAges_min[i + 1]); };
            auto Step = [](int32 i) { return MapAges_min[i + 1] - MapAges_min[i]; };
            constexpr int32 Last = MaxMaps - 2;
            if (Age_min <= Middle(0)) { return Step(0); }
            for (int32 i = 0; i < Last; ++i)
            {
                if (Age_min <= Middle(i + 1))
                {
                    return FMath::Lerp(Step(i), Step(i + 1), (Age_min - Middle(i)) / (Middle(i + 1) - Middle(i)));
                }
            }
            return Step(Last);
        }
    }

    double ErfcScaled(const double X)
    {
        // Past 10 the factors run out of a double's range at 26; the asymptotic series is good to 1e-8 there already.
        if (X < 10.0) { return std::exp(X * X) * std::erfc(X); }
        const double Q = 1.0 / (2.0 * X * X);
        return (1.0 - Q * (1.0 - 3.0 * Q * (1.0 - 5.0 * Q * (1.0 - 7.0 * Q)))) / (X * std::sqrt(UE_DOUBLE_PI));
    }

    double AnsweredShare(const FAnswer& Answer, const double Age_s)
    {
        if (!(Age_s > 0.0)) { return 0.0; }
        if (!(Answer.Tau_s > 0.0)) { return 1.0; }
        return Answer.bGround ? 1.0 - ErfcScaled(std::sqrt(Age_s * GroundRate_per_s(Answer.Tau_s)))
                              : -std::expm1(-Age_s / Answer.Tau_s);
    }

    double AnsweredShareIntegral(const FAnswer& Answer, const double Age_s)
    {
        if (!(Age_s > 0.0)) { return 0.0; }
        if (!(Answer.Tau_s > 0.0)) { return Age_s; }
        if (!Answer.bGround) { return Age_s + Answer.Tau_s * std::expm1(-Age_s / Answer.Tau_s); }
        // The integral of exp(x)·erfc(√x) is exp(x)·erfc(√x) + 2·√(x/π) − 1.
        const double C = GroundRate_per_s(Answer.Tau_s);
        const double RootX = std::sqrt(Age_s * C);
        return Age_s - (ErfcScaled(RootX) + 2.0 * RootX / std::sqrt(UE_DOUBLE_PI) - 1.0) / C;
    }

    double MapWeights(const FAnswer& Answer, TConstArrayView<double> Ages_s, TArrayView<double> Out)
    {
        check(Out.Num() == Ages_s.Num());
        const int32 Num = Ages_s.Num();
        if (Num == 0) { return 1.0; }
        for (double& W : Out) { W = 0.0; }
        double Share = AnsweredShare(Answer, Ages_s[0]), Integral = AnsweredShareIntegral(Answer, Ages_s[0]);
        for (int32 k = 0; k + 1 < Num; ++k)
        {
            const double NextShare = AnsweredShare(Answer, Ages_s[k + 1]);
            const double NextIntegral = AnsweredShareIntegral(Answer, Ages_s[k + 1]);
            const double Span = Ages_s[k + 1] - Ages_s[k];
            // The integral of R' over the falling and the rising half of the hats between the two, by parts. Two maps
            // of one age share an empty span: the older takes the rest.
            if (Span > 0.0)
            {
                const double Mean = FMath::Clamp((NextIntegral - Integral) / Span, Share, NextShare);
                Out[k]     += Mean - Share;
                Out[k + 1] += NextShare - Mean;
            }
            Share = NextShare;
            Integral = NextIntegral;
        }
        if (Num > 1)
        {
            const double Floor = AnsweredShareIntegral(Answer, MapInterval_s) / MapInterval_s;   // Out[0] at that age
            const double Lack = FMath::Clamp(Floor - Out[0], 0.0, Out[1]);
            Out[0] += Lack;
            Out[1] -= Lack;
        }
        return 1.0 - Share;
    }

    double SunBeforeOldest(const FAnswer& Answer, const double OldestAge_s, const double OldestSun,
                           TConstArrayView<double> HourlySun)
    {
        const double First = AnsweredShare(Answer, OldestAge_s);
        if (!(First < 1.0) || !(OldestSun > 0.0) || HourlySun.Num() == 0) { return 1.0; }
        double Share = First, Sum = 0.0, Plain = 0.0;
        for (int32 h = 0; h < HourlySun.Num(); ++h)
        {
            const double Next = AnsweredShare(Answer, OldestAge_s + (h + 1) * 3600.0);
            Sum += (Next - Share) * HourlySun[h];
            Plain += HourlySun[h] / HourlySun.Num();
            Share = Next;
        }
        return FMath::Min((Sum + (1.0 - Share) * Plain) / ((1.0 - First) * OldestSun), 1.0);
    }

    int32 MapToDrop(TConstArrayView<double> PastAges_s)
    {
        const int32 Num = PastAges_s.Num();
        check(Num >= 3);
        if (PastAges_s[Num - 2] >= MapAges_min[MaxMaps - 1] * 60.0) { return Num - 1; }
        int32 Drop = 1;
        double Least = TNumericLimits<double>::Max();
        for (int32 i = 1; i + 1 < Num; ++i)
        {
            const double Room = (PastAges_s[i + 1] - PastAges_s[i - 1]) / SpacingAt_min(PastAges_s[i] / 60.0);
            if (Room < Least) { Least = Room; Drop = i; }
        }
        return Drop;
    }

    bool ClockRan(const double Gap_s, const double Seconds, const double Hours)
    {
        constexpr double Slack_s = 60.0, Drift = 0.4;
        const double Off_s = std::remainder(Seconds - Hours * 3600.0, 86400.0);
        return Gap_s >= 0.0 && Gap_s <= 3600.0 + Slack_s && FMath::Abs(Off_s) <= Slack_s + Drift * FMath::Max(Seconds, 0.0);
    }
}
