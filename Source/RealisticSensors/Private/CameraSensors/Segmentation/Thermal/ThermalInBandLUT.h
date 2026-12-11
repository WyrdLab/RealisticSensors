// In-band Planck radiance LUT — the R-band rung of the radiance fidelity ladder
// (Plan 2 Slice 1). PURE std-only (NO Unreal deps) by design so it can be
// unit-tested offline with a plain g++ harness before it ever touches UE.
//
// Validated against scripts/verify_inband_planck.py: the Widger-Woodall
// tail-difference equals a direct fine-quadrature Planck integral to ~1e-11, and
// the full-band limit reduces to graybody radiance σT⁴/π (the R-grey degenerate
// case). C++ pins @300K: LWIR 8–14µm = 54.933, MWIR 3–5µm = 1.866 W/(m²·sr).
//
// Ref: Widger & Woodall 1976, "Integration of the Planck blackbody radiation
// function", Bull. Am. Meteorol. Soc. 57(10), 1217–1219.
#pragma once

#include <cmath>
#include <vector>

struct FThermalInBandLUT
{
    // Physical constants (SI, exact post-2019 CODATA).
    static constexpr double H_PLANCK = 6.62607015e-34;   // [J·s]
    static constexpr double C_LIGHT  = 2.99792458e8;     // [m/s]
    static constexpr double K_BOLTZ  = 1.380649e-23;     // [J/K]
    static constexpr double C2_RAD   = H_PLANCK * C_LIGHT / K_BOLTZ;  // 2nd radiation const [m·K]

    // G(x) = ∫_x^∞ t³/(eᵗ−1) dt  via Widger-Woodall, Σ_{n≥1} e^{−nx}(x³/n+3x²/n²+6x/n³+6/n⁴).
    // DECREASING in x; G(0)=π⁴/15. Weakest as x→0; real IR band edges sit at x≳3.4
    // (LWIR 14µm@300K) so ~6 terms suffice — N=24 is comfortable headroom.
    static double GTail(double x, int NTerms = 24)
    {
        double s = 0.0;
        for (int n = 1; n <= NTerms; ++n)
        {
            const double dn = double(n);
            const double e  = std::exp(-dn * x);
            s += e * (x*x*x / dn + 3.0*x*x / (dn*dn) + 6.0*x / (dn*dn*dn) + 6.0 / (dn*dn*dn*dn));
        }
        return s;
    }

    // In-band radiance ∫_{λ1}^{λ2} B_λ(T) dλ  [W/(m²·sr)]; T in KELVIN.
    // SIGN trap: λ1<λ2 ⇒ x1>x2 ⇒ GTail(x2)>GTail(x1) ⇒ positive.
    // UNITS trap: this is RADIANCE (B_λ, no π). Exitance would be ×π.
    static double InBandRadianceK(double Lam1, double Lam2, double T_K)
    {
        const double x1 = C2_RAD / (Lam1 * T_K);   // larger  x (shorter λ edge)
        const double x2 = C2_RAD / (Lam2 * T_K);   // smaller x (longer  λ edge)
        const double kb4 = K_BOLTZ * K_BOLTZ * K_BOLTZ * K_BOLTZ;
        const double pref = 2.0 * kb4 / (H_PLANCK*H_PLANCK*H_PLANCK * C_LIGHT*C_LIGHT) * (T_K*T_K*T_K*T_K);
        return pref * (GTail(x2) - GTail(x1));
    }

    // --- the tabulated forward map T(K) → radiance, with its monotone inverse ---
    double Lam1 = 8.0e-6, Lam2 = 14.0e-6;
    float  TminK = 200.0f, TmaxK = 450.0f;   // −73 … +177 °C, generous for any scene
    std::vector<float> L;                    // L[i] = InBandRadianceK at TminK + i·dT

    void Build(double InLam1, double InLam2, float InTminK, float InTmaxK, int N)
    {
        Lam1 = InLam1; Lam2 = InLam2; TminK = InTminK; TmaxK = InTmaxK;
        L.resize(N);
        const double dT = (double(InTmaxK) - InTminK) / (N - 1);
        for (int i = 0; i < N; ++i)
        {
            L[i] = float(InBandRadianceK(InLam1, InLam2, double(InTminK) + i * dT));
        }
    }

    bool IsValid() const { return L.size() > 1; }

    // Forward: radiance at T (Kelvin), linear interp, clamped to grid.
    float RadianceAtK(float T_K) const
    {
        const int N = int(L.size());
        const float u = (T_K - TminK) / (TmaxK - TminK) * float(N - 1);
        if (u <= 0.0f)         return L.front();
        if (u >= float(N - 1)) return L.back();
        const int   i = int(u);
        const float f = u - float(i);
        return L[i] * (1.0f - f) + L[i + 1] * f;
    }

    // Inverse: apparent temperature (Kelvin) for radiance L_in (L is monotone ↑ in T).
    float ApparentTempK(float L_in) const
    {
        const int N = int(L.size());
        if (L_in <= L.front()) return TminK;
        if (L_in >= L.back())  return TmaxK;
        int lo = 0, hi = N - 1;
        while (hi - lo > 1)
        {
            const int mid = (lo + hi) / 2;
            if (L[mid] <= L_in) lo = mid; else hi = mid;
        }
        const float f  = (L_in - L[lo]) / (L[hi] - L[lo]);
        const float dT = (TmaxK - TminK) / float(N - 1);
        return TminK + (float(lo) + f) * dT;
    }
};
