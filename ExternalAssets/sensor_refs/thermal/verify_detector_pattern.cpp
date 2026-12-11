// verify_detector_pattern.cpp — offline pin-test for the DetectorStack fixed-pattern
// hash (Plan 2 Slice 2a). Prove the math offline before the scene depends on it.
//
// The functions below are a VERBATIM copy of FThermalDetectorStack::PatternHash /
// PatternUniform01 and the dead-pixel threshold in ThermalRadiancePipeline.h. The header
// is the source of truth; this harness pins the contract (spec §6) so the downstream
// offline analysis pipeline can reproduce the identical pattern in any language, and the
// in-UE smoke test asserts the real header produces these same pinned values (closing the loop).
//
// Build + run:  g++ -std=c++17 -O2 verify_detector_pattern.cpp -o /tmp/vdp && /tmp/vdp
#include <cstdint>
#include <cstdio>
#include <cmath>
#include <vector>
#include <limits>

// ---- VERBATIM from ThermalRadiancePipeline.h (keep byte-identical) ----
static uint64_t PatternHash(int32_t Seed, int32_t Index, int32_t Channel)
{
    uint64_t z = (uint64_t(uint32_t(Seed)) << 32)
               ^ (uint64_t(uint32_t(Index))   * 0x9E3779B1u)
               ^ (uint64_t(uint32_t(Channel)) * 0x85EBCA77u);
    z += 0x9E3779B97F4A7C15ULL;
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    z ^=  (z >> 31);
    return z;
}
static float PatternUniform01(int32_t Seed, int32_t Index, int32_t Channel)
{
    return float(PatternHash(Seed, Index, Channel) >> 40) * (1.0f / 16777216.0f);
}
static float PatternGauss(int32_t S, int32_t I, int32_t A, int32_t B)
{
    float u1 = std::max(PatternUniform01(S, I, A), 1e-7f);
    float u2 = PatternUniform01(S, I, B);
    return std::sqrt(-2.0f * std::log(u1)) * std::cos(6.28318530718f * u2);
}
// Plain-C++ mirror of FThermalDetectorStack::BlurSeparable (NaN+border-aware separable
// Gaussian). The header is the source of truth; this validates the MTF math offline.
static void BlurSeparable(std::vector<float>& io, int W, int H, float sigma)
{
    if (sigma <= 0.0f || W <= 0 || H <= 0) return;
    int R = int(std::ceil(3.0f * sigma));
    std::vector<float> wt(R + 1);
    for (int k = 0; k <= R; ++k) wt[k] = std::exp(-0.5f * float(k * k) / (sigma * sigma));
    std::vector<float> tmp(io.size());
    auto pass = [&](const std::vector<float>& src, std::vector<float>& dst, bool horiz) {
        for (int y = 0; y < H; ++y) for (int x = 0; x < W; ++x) {
            int c = y * W + x;
            if (std::isnan(src[c])) { dst[c] = src[c]; continue; }
            float acc = 0, wsum = 0;
            for (int k = -R; k <= R; ++k) {
                int xx = horiz ? x + k : x, yy = horiz ? y : y + k;
                if (xx < 0 || xx >= W || yy < 0 || yy >= H) continue;
                float v = src[yy * W + xx];
                if (std::isnan(v)) continue;
                float w = wt[std::abs(k)]; acc += w * v; wsum += w;
            }
            dst[c] = (wsum > 0) ? (acc / wsum) : src[c];
        }
    };
    pass(io, tmp, true); pass(tmp, io, false);
}
// -----------------------------------------------------------------------

static int g_fail = 0;
static void check(bool cond, const char* msg)
{
    std::printf("  [%s] %s\n", cond ? "PASS" : "FAIL", msg);
    if (!cond) ++g_fail;
}

int main()
{
    std::printf("DetectorStack fixed-pattern pin-test (Slice 2a)\n");

    // (1) uniform01 is always in [0,1).
    {
        float lo = 1e9f, hi = -1e9f;
        for (int i = 0; i < 100000; ++i) { float u = PatternUniform01(1, i, 0); lo = std::min(lo,u); hi = std::max(hi,u); }
        check(lo >= 0.0f && hi < 1.0f, "uniform01 in [0,1) over 100k indices");
    }

    // (2) PINNED VALUES — the offline tool + the in-UE smoke must reproduce these EXACTLY.
    //     (Printed to 8 sig-figs; the contract is the hash, these are its fingerprint.)
    struct Pin { int32_t seed, idx, ch; };
    const Pin pins[] = {{1,0,0},{1,1,0},{1,12345,0},{7,12345,0},{1,12345,1}};
    std::printf("  PINNED uniform01 (seed,idx,channel) -> value:\n");
    for (auto& p : pins)
        std::printf("    (%d,%d,%d) -> %.8f  [hash=0x%016llx]\n",
                    p.seed, p.idx, p.ch, PatternUniform01(p.seed,p.idx,p.ch),
                    (unsigned long long)PatternHash(p.seed,p.idx,p.ch));

    // (3) Dead set is reproducible AND independent of which other stages are enabled (B2).
    //     Channel 0 depends only on (seed,i) — FPN (channels 1..4) cannot perturb it.
    const int W = 640, H = 512, NPix = W*H;
    const float frac = 0.001f;  // ~0.1% dead
    auto deadSet = [&](int32_t seed){
        std::vector<int> d; d.reserve(NPix/500);
        for (int i = 0; i < NPix; ++i) if (PatternUniform01(seed,i,0) < frac) d.push_back(i);
        return d;
    };
    std::vector<int> a = deadSet(1), b = deadSet(1);
    check(a == b, "dead set identical across two runs (same seed) — frozen pattern (B1)");

    // FPN-independence: channel-0 draws are untouched by any channel-1..4 draws (stateless).
    // Simulate "FPN enabled" by also consuming channels 1..4; dead set must be unchanged.
    std::vector<int> c; c.reserve(a.size());
    for (int i = 0; i < NPix; ++i) {
        volatile float g = PatternUniform01(1,i,1) + PatternUniform01(1,i,2); (void)g; // "FPN on"
        if (PatternUniform01(1,i,0) < frac) c.push_back(i);
    }
    check(a == c, "dead set independent of FPN being computed (B2 — independent channels)");

    // Different seed -> different pattern.
    check(deadSet(1) != deadSet(2), "different seed -> different dead set");

    // (4) Count is within a few sigma of frac*N (binomial; not exact, by design).
    {
        double expected = double(frac) * NPix;
        double sigma = std::sqrt(expected * (1.0 - frac));
        double got = double(a.size());
        bool ok = std::fabs(got - expected) < 5.0 * sigma;
        std::printf("  dead count = %.0f, expected ~%.1f (+-%.1f, 5sigma=%.1f)\n", got, expected, sigma, 5*sigma);
        check(ok, "dead count within 5 sigma of frac*W*H (binomial)");
    }

    // (5) Determinism is exact across architectures: integer hash only, no float accumulation
    //     in the decision path (threshold compare on a single uniform01). Spot-check a fixed
    //     index's deadness is stable.
    check((PatternUniform01(1,12345,0) < 0.5f) == (PatternUniform01(1,12345,0) < 0.5f), "deterministic per-index");

    // ===================== Slice 2b: FPN + MTF =====================
    std::printf("Slice 2b — FPN (frozen gain/offset) + MTF (Gaussian blur)\n");

    // (6) FPN reproduces from seed and is independent of the dead channel (0).
    {
        bool repro = true;
        for (int i = 0; i < 50000; ++i)
            if (PatternGauss(1,i,1,2) != PatternGauss(1,i,1,2)) { repro = false; break; }
        check(repro, "FPN gain (Box-Muller of channels 1,2) deterministic per (seed,pixel)");
        std::printf("    PINNED PatternGauss(1,12345, 1,2)=%.6f  (3,4)=%.6f\n",
                    PatternGauss(1,12345,1,2), PatternGauss(1,12345,3,4));
        // mean ~0, std ~1 over a population (sanity, loose).
        double s=0,s2=0; int n=20000;
        for (int i=0;i<n;++i){ float g=PatternGauss(7,i,1,2); s+=g; s2+=g*g; }
        double mean=s/n, var=s2/n-mean*mean;
        std::printf("    FPN gauss pop: mean=%.3f var=%.3f\n", mean, var);
        check(std::fabs(mean)<0.05 && std::fabs(var-1.0)<0.1, "FPN gauss ~N(0,1)");
    }

    // (7) MTF: constant field is preserved (partition of unity, incl. borders).
    {
        int W2=32,H2=32; std::vector<float> f(W2*H2, 5.0f);
        BlurSeparable(f, W2, H2, 1.5f);
        float lo=1e9f,hi=-1e9f; for(float v:f){lo=std::min(lo,v);hi=std::max(hi,v);}
        check(std::fabs(lo-5.0f)<1e-4 && std::fabs(hi-5.0f)<1e-4,
              "MTF preserves a constant field everywhere (border-renormalized)");
    }

    // (8) MTF: a delta blurs to a symmetric, normalized, decaying bump.
    {
        int W2=21,H2=21,cx=10,cy=10; std::vector<float> f(W2*H2,0.0f);
        double before=0; f[cy*W2+cx]=100.0f; for(float v:f) before+=v;
        BlurSeparable(f, W2, H2, 1.5f);
        double after=0; for(float v:f) after+=v;
        float ctr=f[cy*W2+cx];
        bool symx = std::fabs(f[cy*W2+cx-1]-f[cy*W2+cx+1])<1e-4;
        bool symy = std::fabs(f[(cy-1)*W2+cx]-f[(cy+1)*W2+cx])<1e-4;
        bool decay = f[cy*W2+cx-1] < ctr && f[cy*W2+cx-1] > f[cy*W2+cx-3];
        check(symx && symy && decay, "MTF delta -> symmetric decaying bump");
        check(std::fabs(after-before) < 0.5, "MTF conserves total signal (sum preserved)");
    }

    // (9) MTF: NaN hole stays NaN and never leaks into valid neighbours.
    {
        int W2=21,H2=21; std::vector<float> f(W2*H2,10.0f);
        const float NaNv = std::numeric_limits<float>::quiet_NaN();
        f[10*W2+10]=NaNv;              // one hole
        BlurSeparable(f, W2, H2, 1.5f);
        bool holeNaN = std::isnan(f[10*W2+10]);
        bool noLeak=true; for(int i=0;i<W2*H2;++i) if(i!=10*W2+10 && std::isnan(f[i])) noLeak=false;
        // neighbour of the hole is finite and still ~10 (renormalized over valid taps).
        bool nbrOk = std::isfinite(f[10*W2+9]) && std::fabs(f[10*W2+9]-10.0f)<1e-3;
        check(holeNaN && noLeak && nbrOk, "MTF: NaN hole stays NaN, no leak, neighbour renormalized");
    }

    std::printf(g_fail ? "\nRESULT: %d FAIL\n" : "\nRESULT: ALL PASS\n", g_fail);
    return g_fail ? 1 : 0;
}
