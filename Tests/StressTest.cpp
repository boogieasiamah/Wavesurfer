// WaveSurfer — extreme-level quality check harness (no JUCE needed)
// Build:  g++ -std=c++17 -O2 -I../Source Tests/StressTest.cpp -o stress && ./stress
#include "dsp/WaveSurferDSP.h"
#include <chrono>
#include <cstdio>
#include <cstring>
#include <functional>
#include <limits>
#include <string>
#include <vector>
#include <algorithm>

using namespace wavesurfer;
using Clock = std::chrono::high_resolution_clock;

static int g_pass = 0, g_fail = 0;
static std::vector<std::string> g_failures;
#define CHECK(cond, ...) do { if (cond) ++g_pass; else { ++g_fail; char b_[512]; std::snprintf(b_, sizeof b_, __VA_ARGS__); \
    g_failures.push_back(b_); std::printf("    FAIL: %s\n", b_); } } while (0)

// ---------------------------------------------------------------- signals ----
struct Rng { uint64_t s = 0x9E3779B97F4A7C15ull; float next() { s ^= s << 13; s ^= s >> 7; s ^= s << 17; return (float)((s >> 11) * (1.0 / 9007199254740992.0)) * 2.0f - 1.0f; } };

struct Pink { // Paul Kellet's refined pink filter
    float b0=0,b1=0,b2=0,b3=0,b4=0,b5=0,b6=0; Rng r;
    float next() { float w = r.next(); b0=0.99886f*b0+w*0.0555179f; b1=0.99332f*b1+w*0.0750759f; b2=0.96900f*b2+w*0.1538520f;
        b3=0.86650f*b3+w*0.3104856f; b4=0.55000f*b4+w*0.5329522f; b5=-0.7616f*b5-w*0.0168980f; float p=b0+b1+b2+b3+b4+b5+b6+w*0.5362f; b6=w*0.115926f; return p*0.11f; }
};

enum class Sig { Pink, White, Sine1k, Sine20, SineHigh, Impulse, Silence, DC, Square, Hot, Tiny, Denormal, PinkPlusTone };
static const char* sigName(Sig s) { switch (s) { case Sig::Pink: return "pink"; case Sig::White: return "white"; case Sig::Sine1k: return "sine1k0dB";
    case Sig::Sine20: return "sine20Hz"; case Sig::SineHigh: return "sine0.45fs"; case Sig::Impulse: return "impulses"; case Sig::Silence: return "silence";
    case Sig::DC: return "DC"; case Sig::Square: return "square0dB"; case Sig::Hot: return "noise+24dB"; case Sig::Tiny: return "noise-120dB";
    case Sig::Denormal: return "denormal"; case Sig::PinkPlusTone: return "pink+2k"; } return "?"; }

static void gen(Sig s, double fs, int n, std::vector<float>& L, std::vector<float>& R, uint64_t seed = 1) {
    L.resize(n); R.resize(n); Pink pl, pr; pl.r.s ^= seed * 7919; pr.r.s ^= seed * 104729 + 3; Rng w; w.s ^= seed;
    const double tw = 2.0 * 3.14159265358979;
    for (int i = 0; i < n; ++i) {
        float l = 0, r = 0;
        switch (s) {
            case Sig::Pink: l = 0.5f * pl.next(); r = 0.5f * pr.next(); break;
            case Sig::White: l = 0.5f * w.next(); r = 0.5f * w.next(); break;
            case Sig::Sine1k: l = r = (float)std::sin(tw * 1000.0 * i / fs); break;
            case Sig::Sine20: l = r = (float)std::sin(tw * 20.0 * i / fs); break;
            case Sig::SineHigh: l = r = 0.9f * (float)std::sin(tw * 0.45 * fs * i / fs); break;
            case Sig::Impulse: l = r = (i % 4800 == 0) ? 1.0f : 0.0f; break;
            case Sig::Silence: break;
            case Sig::DC: l = r = 0.5f; break;
            case Sig::Square: l = r = (std::fmod(i * 100.0 / fs, 1.0) < 0.5) ? 1.0f : -1.0f; break;
            case Sig::Hot: l = 15.85f * w.next(); r = 15.85f * w.next(); break;
            case Sig::Tiny: l = 1e-6f * w.next(); r = 1e-6f * w.next(); break;
            case Sig::Denormal: l = 1e-39f * w.next(); r = 1e-39f * w.next(); break;
            case Sig::PinkPlusTone: l = 0.25f * pl.next() + 0.25f * (float)std::sin(tw * 2000.0 * i / fs); r = 0.25f * pr.next() + 0.25f * (float)std::sin(tw * 2000.0 * i / fs); break;
        }
        L[i] = l; R[i] = r;
    }
}

// run engine over buffers in blocks (blockSize<=0 -> random 1..2048)
static void run(WaveSurferEngine& e, std::vector<float>& L, std::vector<float>& R, int blockSize, bool stereo = true,
                std::function<void(int)> perBlock = nullptr, uint64_t seed = 42) {
    Rng r; r.s ^= seed; int pos = 0, n = (int)L.size(), blk = 0;
    while (pos < n) {
        int bs = blockSize > 0 ? blockSize : 1 + (int)((r.next() * 0.5f + 0.5f) * 2047.0f);
        bs = std::min(bs, n - pos);
        if (perBlock) perBlock(blk);
        float* ch[2] = { L.data() + pos, R.data() + pos };
        e.process(ch, stereo ? 2 : 1, bs);
        pos += bs; ++blk;
    }
}

static float peak(const std::vector<float>& v, int from = 0) { float p = 0; for (size_t i = from; i < v.size(); ++i) p = std::max(p, std::abs(v[i])); return p; }
static bool allFinite(const std::vector<float>& v) { for (float x : v) if (!std::isfinite(x)) return false; return true; }
static double rmsDb(const std::vector<float>& v, int from = 0) { double s = 0; for (size_t i = from; i < v.size(); ++i) s += (double)v[i] * v[i]; return 10 * std::log10(s / std::max<size_t>(1, v.size() - from) + 1e-30); }
static float maxDiff(const std::vector<float>& v, int from = 0) { float m = 0; for (size_t i = std::max(1, from); i < v.size(); ++i) m = std::max(m, std::abs(v[i] - v[i - 1])); return m; }

static Params P(float rec, float tam, float bias, float bri, float boost, float amt, float lo = 20, float hi = 20000) {
    Params p; p.recover = rec; p.tame = tam; p.bias = bias; p.brighten = bri; p.boostDb = boost; p.amount = amt; p.lowHz = lo; p.highHz = hi;
    p.gainMatch = false; return p;
}

// ITU-R BS.1770 K-weighted loudness (48 kHz coefficients), stereo sum, dB
static double kLoudness(const std::vector<float>& L, const std::vector<float>& R, int from) {
    auto kw = [](const std::vector<float>& x, int from_) {
        double s1[2] = {0,0}, s2[2] = {0,0}, acc = 0;
        const double b0 = 1.53512485958697, b1 = -2.69169618940638, b2 = 1.19839281085285, a1 = -1.69065929318241, a2 = 0.73248077421585;
        const double c1 = -1.99004745483398, c2 = 0.99007225036621;
        double x1 = 0, x2 = 0, y1 = 0, y2 = 0, z1 = 0, z2 = 0, w1 = 0, w2 = 0; (void) s1; (void) s2;
        for (size_t i = 0; i < x.size(); ++i) {
            double y = b0 * x[i] + b1 * x1 + b2 * x2 - a1 * y1 - a2 * y2; x2 = x1; x1 = x[i]; y2 = y1; y1 = y;
            double z = y - 2 * w1 + w2 - c1 * z1 - c2 * z2; w2 = w1; w1 = y; z2 = z1; z1 = z;
            if ((int) i >= from_) acc += z * z;
        }
        return acc / std::max<size_t>(1, x.size() - from_);
    };
    return -0.691 + 10 * std::log10(kw(L, from) + kw(R, from) + 1e-30);
}

// Perceived loudness, independent of the engine: 1/6-octave biquad bank, ISO 226 weighting at 80 phon
static double earLoudness(const std::vector<float>& L, const std::vector<float>& R, int from, double fs = 48000.0) {
    double tot = 0; const double pi = 3.14159265358979;
    for (double fc = 20.0; fc < 20000.0; fc *= std::pow(2.0, 1.0 / 6.0)) {
        const double q = 1.0 / (std::pow(2.0, 1.0 / 12.0) - std::pow(2.0, -1.0 / 12.0)), w = 2 * pi * fc / fs, al = std::sin(w) / (2 * q), a0 = 1 + al;
        const double b0 = al / a0, b2 = -al / a0, a1 = -2 * std::cos(w) / a0, a2 = (1 - al) / a0;
        double e = 0;
        for (const auto* x : { &L, &R }) { double z1 = 0, z2 = 0;
            for (size_t i = 0; i < x->size(); ++i) { const double in = (*x)[i], y = b0 * in + z1; z1 = -a1 * y + z2; z2 = b2 * in - a2 * y;
                if ((int) i >= from) e += y * y; } }
        tot += e * std::pow(10.0, (wavesurfer::iso226SplDb(1000.0, 80.0) - wavesurfer::iso226SplDb(fc, 80.0)) / 10.0);
    }
    return 10 * std::log10(tot + 1e-30);
}

// ================================================================== tests ====
static void testClipper() {
    std::puts("[T01] soft clipper: unity, continuity, monotonic, ceiling");
    bool unity = true, mono = true, ceil_ = true; float prev = -2;
    for (int i = -20000; i <= 20000; ++i) { float x = i * 1e-4f; float y = transparentSoftClip(x);
        if (std::abs(x) <= 0.9f && y != x) unity = false;
        if (y < prev - 1e-7f) mono = false;
        prev = y;
        if (std::abs(y) > 1.0f) ceil_ = false; }
    CHECK(unity, "clipper not unity below 0.9"); CHECK(mono, "clipper not monotonic"); CHECK(ceil_, "clipper exceeds 1.0");
    CHECK(std::abs(transparentSoftClip(1.2f) - 1.0f) < 1e-6f, "clipper(1.2) != 1");
    float d = (transparentSoftClip(0.9001f) - transparentSoftClip(0.8999f)) / 0.0002f;
    CHECK(std::abs(d - 1.0f) < 0.01f, "clipper slope at knee = %f", d);
    CHECK(transparentSoftClip(1e30f) == 1.0f && transparentSoftClip(-1e30f) == -1.0f, "clipper extreme input");
}

static void testKalman() {
    std::puts("[T02] Kalman: time constant identical across rates (old 1/fs scaling drifted)");
    double tauMeasured[3]; double rates[3] = { 44100.0 / 29, 96000.0 / 64, 384000.0 / 256 };
    for (int k = 0; k < 3; ++k) {
        KalmanEnvelope ke; ke.prepare(rates[k], 0.02); ke.reset(0.0f);
        for (int i = 0; i < 2000; ++i) ke.process(0.0f);               // converge P
        int n = 0; while (ke.process(1.0f) < 0.632f && n < 100000) ++n;
        tauMeasured[k] = (n + 1) / rates[k];
        double Kss = 1.0 - std::exp(-1.0 / (0.02 * rates[k]));
        CHECK(std::abs(ke.steadyStateGain() - Kss) / Kss < 1e-3, "steady-state K %g vs %g", ke.steadyStateGain(), Kss);
    }
    std::printf("    tau @ctrl rates: %.2f / %.2f / %.2f ms (target 20)\n", tauMeasured[0] * 1e3, tauMeasured[1] * 1e3, tauMeasured[2] * 1e3);
    for (int k = 0; k < 3; ++k) CHECK(std::abs(tauMeasured[k] - 0.02) < 0.0015, "tau %.3f ms", tauMeasured[k] * 1e3);
    // old formula for the record
    auto oldTau = [](double fs) { double Q = 0.001 * 44100 / fs, R = 0.05; double M = 0.5 * (Q + std::sqrt(Q * Q + 4 * Q * R)); double K = M / (M + R); return -1.0 / std::log(1 - K) / fs; };
    std::printf("    (old code: %.3f ms @44.1k vs %.3f ms @96k)\n", oldTau(44100) * 1e3, oldTau(96000) * 1e3);
    KalmanEnvelope ke; ke.prepare(1500, 0.02); ke.reset(-20); float before = ke.process(std::numeric_limits<float>::quiet_NaN());
    CHECK(std::isfinite(before) && before == -20.0f, "Kalman NaN guard");
}

static void testIso() {
    std::puts("[T03] ISO 226 + bell magnitude formula vs simulated filter");
    double l1k = iso226SplDb(1000, 70), l100 = iso226SplDb(100, 70), l3k = iso226SplDb(3150, 70);
    std::printf("    70 phon: 100Hz %.1f, 1k %.1f, 3.15k %.1f dB SPL\n", l100, l1k, l3k);
    CHECK(std::abs(l1k - 70) < 0.6, "ISO226 1k@70 = %.2f", l1k); CHECK(l100 > l1k + 5, "ISO226 low end"); CHECK(l3k < l1k, "ISO226 3k dip");
    // simulate one bell and compare to the closed form used by the GUI
    double fs = 48000, fc = 1000, q = 2.15, gdb = 9;
    double A = std::pow(10, gdb / 40), kq = 1 / (q * A), g = std::tan(3.14159265358979323846 * fc / fs), a1 = 1 / (1 + g * (g + kq)), a2 = g * a1, a3 = g * a2, m1 = kq * (A * A - 1);
    double worst = 0;
    for (double f : { 50.0, 300.0, 800.0, 1000.0, 1300.0, 5000.0, 18000.0 }) {
        double ic1 = 0, ic2 = 0, pk = 0; int N = (int)(fs * 0.5);
        for (int i = 0; i < N; ++i) { double x = std::sin(2 * 3.14159265358979323846 * f * i / fs); double v3 = x - ic2, v1 = a1 * ic1 + a2 * v3, v2 = ic2 + a2 * ic1 + a3 * v3;
            ic1 = 2 * v1 - ic1; ic2 = 2 * v2 - ic2; double y = x + m1 * v1; if (i > N / 2) pk = std::max(pk, std::abs(y)); }
        double meas = 20 * std::log10(pk), form = bellMagnitudeDb(f, fc, q, gdb, fs);
        worst = std::max(worst, std::abs(meas - form));
    }
    std::printf("    GUI curve formula max error: %.3f dB\n", worst);
    CHECK(worst < 0.05, "bell formula error %.3f dB", worst);
    CHECK(std::abs(bellMagnitudeDb(1000, 1000, q, 9, fs) - 9) < 0.01, "bell centre gain");
    CHECK(std::abs(bellMagnitudeDb(1000, 1000, q, 9, fs) + bellMagnitudeDb(1000, 1000, q, -9, fs)) < 0.01, "bell boost/cut symmetry");
}

static void testNull() {
    std::puts("[T04] bit-exact null: defaults, and Amount=0 with everything else maxed");
    for (int pass = 0; pass < 2; ++pass) {
        WaveSurferEngine e; e.prepare(48000); std::vector<float> L, R; gen(Sig::Pink, 48000, 48000 * 3, L, R);
        auto L0 = L, R0 = R;
        Params p = pass == 0 ? Params{} : P(2, 2, 1, 1, 50, 0, 20, 20000);
        if (pass == 1) { e.setParameters(P(1, 1, 1, 1, 0, 1)); std::vector<float> a = L, b = R; run(e, a, b, 512); } // get it busy first
        e.setParameters(p);
        run(e, L, R, 0);
        int from = 48000 * 2; bool exact = true;
        for (size_t i = from; i < L.size(); ++i) if (L[i] != L0[i] || R[i] != R0[i]) { exact = false; break; }
        CHECK(exact, "%s not bit-exact", pass == 0 ? "defaults" : "amount=0");
    }
}

static void loadTortureRef(WaveSurferEngine& e) {      // steep, uneven target: worst case for Track mode
    float f[8] = {20, 60, 200, 700, 2000, 5000, 12000, 20000}, d[8] = {30, -20, 25, -30, 20, -25, 30, -40};
    e.setReferenceCurve(f, d, 8);
}

static void testExtremeGrid() {
    std::puts("[T05] all 256 parameter corners x 6 signals x random toggles/modes (finite, bounded, clip ceiling)");
    const float corners[8][2] = { {0,2}, {0,2}, {-1,1}, {-1,1}, {-50,50}, {0,1}, {20,2000}, {1000,20000} };
    const Sig sigs[] = { Sig::Pink, Sig::Sine1k, Sig::Hot, Sig::Square, Sig::Impulse, Sig::PinkPlusTone };
    int runs = 0, bad = 0; float worstGainDb = -999; Rng tog;
    for (int c = 0; c < 256; ++c)
        for (Sig s : sigs) {
            WaveSurferEngine e; e.prepare(48000);
            Params p; float v[8]; for (int k = 0; k < 8; ++k) v[k] = corners[k][(c >> k) & 1];
            p = P(v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7]);
            p.gainMatch = tog.next() > 0; p.delta = tog.next() > 0.6f; p.safetyClip = tog.next() > 0;
            { const float m = tog.next(); p.reference = m > 0.33f ? Reference::Pink : m > -0.33f ? Reference::Track : Reference::Ear; }
            if (tog.next() > 0) loadTortureRef(e);
            p.lookahead = tog.next() > 0;
            p.outputDb = tog.next() > 0 ? 12.0f : -12.0f;
            e.setParameters(p);
            std::vector<float> L, R; gen(s, 48000, 24000, L, R, c + 1); float inPk = std::max(peak(L), peak(R));
            run(e, L, R, 0, true, nullptr, c);
            ++runs;
            bool ok = allFinite(L) && allFinite(R);
            float outPk = std::max(peak(L), peak(R));
            if (p.safetyClip && outPk > 1.0f) ok = false;
            float gdb = 20 * std::log10((outPk + 1e-12f) / (inPk + 1e-12f));
            if (!p.delta) worstGainDb = std::max(worstGainDb, gdb);
            if (gdb > 60.0f) ok = false;   // +18 bell +12 match +12 output + overlap margin
            if (!ok) { ++bad; if (bad < 6) std::printf("    bad corner %d sig %s outPk %g\n", c, sigName(s), outPk); }
        }
    std::printf("    %d runs, worst peak gain %.1f dB\n", runs, worstGainDb);
    CHECK(bad == 0, "%d of %d extreme runs failed", bad, runs);
}

static void testNaN() {
    std::puts("[T06] NaN / +inf / -inf / 1e30 injection -> finite output, full recovery");
    WaveSurferEngine e; e.prepare(48000); e.setParameters(P(1, 1, 0, 0.5f, 6, 1));
    std::vector<float> L, R; gen(Sig::Pink, 48000, 48000 * 3, L, R);
    const float nan = std::numeric_limits<float>::quiet_NaN(), inf = std::numeric_limits<float>::infinity();
    L[1000] = nan; R[2000] = inf; L[3000] = -inf; R[4000] = 1e30f; L[4001] = -1e30f; R[5000] = std::numeric_limits<float>::denorm_min();
    for (int i = 6000; i < 6100; ++i) L[i] = nan;
    run(e, L, R, 256);
    CHECK(allFinite(L) && allFinite(R), "non-finite output after injection");
    WaveSurferEngine ref; ref.prepare(48000); ref.setParameters(P(1, 1, 0, 0.5f, 6, 1));
    std::vector<float> L2, R2; gen(Sig::Pink, 48000, 48000 * 3, L2, R2); run(ref, L2, R2, 256);
    double d = std::abs(rmsDb(L, 96000) - rmsDb(L2, 96000));
    std::printf("    last-second level vs clean run: %.2f dB apart\n", d);
    CHECK(d < 1.0, "did not recover after 1e30 hit (%.2f dB)", d);
}

static void testRatesBlocks() {
    std::puts("[T07] sample rates 22.05k..384k x block sizes 1..8192 (finite + block-size determinism)");
    const double rates[] = { 22050, 44100, 48000, 88200, 96000, 176400, 192000, 352800, 384000 };
    const int blocks[] = { 1, 3, 32, 64, 441, 512, 4096, 8192, 0 };
    int mism = 0, nonfin = 0, total = 0;
    for (int ri = 0; ri < 9; ++ri) {
        const double fs = rates[ri];
        std::vector<float> refL, refR;
        for (int bs : blocks) {
            WaveSurferEngine e; e.prepare(fs, bs); Params p = P(1.6f, 1.2f, 0.2f, 0.3f, 10, 1); p.gainMatch = true;
            p.reference = ri % 3 == 2 ? Reference::Track : ri % 2 ? Reference::Pink : Reference::Ear; p.lookahead = ri % 3 == 0;
            loadTortureRef(e);
            e.setParameters(p);
            std::vector<float> L, R; gen(Sig::PinkPlusTone, fs, (int)(fs * 0.6), L, R);
            run(e, L, R, bs); ++total;
            if (!allFinite(L) || !allFinite(R)) ++nonfin;
            if (refL.empty()) { refL = L; refR = R; }
            else if (std::memcmp(refL.data(), L.data(), L.size() * 4) || std::memcmp(refR.data(), R.data(), R.size() * 4)) ++mism;
        }
        WaveSurferEngine e; e.prepare(fs);
        std::printf("    %6.0f Hz: ctrl block %3d, top band %.0f Hz\n", fs, e.getControlBlock(), e.getBandFreq(31));
    }
    CHECK(nonfin == 0, "%d non-finite runs", nonfin);
    CHECK(mism == 0, "%d of %d runs differ with block size (should be bit-identical)", mism, total);
}

static void testAutomation() {
    std::puts("[T08] automation torture: random jumps every 64 samples + bypass/delta toggles (click check)");
    WaveSurferEngine e; e.prepare(48000);
    std::vector<float> L, R; gen(Sig::Sine1k, 48000, 48000 * 4, L, R); for (auto& x : L) x *= 0.5f; for (auto& x : R) x *= 0.5f;
    float dIn = maxDiff(L);
    Rng r;
    run(e, L, R, 64, true, [&](int) {
        Params p = P(r.next() * .5f + .5f, r.next() * .5f + .5f, r.next(), r.next(), r.next() * 12, r.next() * .5f + .5f,
                     20 + (r.next() * .5f + .5f) * 1980, 1000 + (r.next() * .5f + .5f) * 19000);
        p.bypass = r.next() > 0.8f; p.delta = false; p.gainMatch = r.next() > 0;
        { const float m = r.next(); p.reference = m > 0.33f ? Reference::Pink : m > -0.33f ? Reference::Track : Reference::Ear; }
        if (r.next() > 0.9f) loadTortureRef(e);
        p.outputDb = 0; e.setParameters(p); });
    float dOut = maxDiff(L, 4800);
    std::printf("    max step in %.4f, out %.4f (ratio %.2f; boost+EQ allow up to ~%.1fx)\n", dIn, dOut, dOut / dIn, std::pow(10.0, 27 / 20.0));
    CHECK(allFinite(L) && allFinite(R), "non-finite under automation");
    CHECK(dOut / dIn < std::pow(10.0, 27 / 20.0) * 1.2, "discontinuity under automation (ratio %.2f)", dOut / dIn);

    // bypass toggling on a steady sine at unity settings should be seamless
    WaveSurferEngine b; b.prepare(48000);
    std::vector<float> L2, R2; gen(Sig::Sine1k, 48000, 48000 * 2, L2, R2); for (auto& x : L2) x *= 0.5f; for (auto& x : R2) x *= 0.5f;
    float din = maxDiff(L2); bool by = false;
    run(b, L2, R2, 480, true, [&](int k) { Params p = P(1, 1, 0, 1, 0, 1); if (k % 10 == 0) by = !by; p.bypass = by; b.setParameters(p); });
    float dout = maxDiff(L2, 4800);
    std::printf("    bypass toggling: step ratio %.2f\n", dout / din);
    CHECK(dout / din < 4.0f, "bypass click (ratio %.2f)", dout / din);
}

static void testBehaviour() {
    std::puts("[T09] behaviour: Tame cuts a resonance, Recover lifts masked bands, limits respected");
    // Tame
    { WaveSurferEngine e; e.prepare(48000); e.setParameters(P(0, 1, 0, 0, 0, 1));
      std::vector<float> L, R; gen(Sig::PinkPlusTone, 48000, 48000 * 3, L, R); run(e, L, R, 512);
      int b2k = 0; for (int b = 0; b < 32; ++b) if (std::abs(std::log2(e.getBandFreq(b) / 2000)) < std::abs(std::log2(e.getBandFreq(b2k) / 2000))) b2k = b;
      std::printf("    Tame: gain @%.0f Hz = %.2f dB, response @2k = %.2f dB\n", e.getBandFreq(b2k), e.getBandGainDb(b2k), e.responseDb(2000));
      CHECK(e.responseDb(2000) < -3.0f, "Tame did not cut the 2 kHz resonance (%.2f dB)", e.responseDb(2000)); }
    // Recover on a dark (falling) spectrum
    { WaveSurferEngine e; e.prepare(48000); e.setParameters(P(1, 0, 0, 0, 0, 1));
      std::vector<float> L, R; gen(Sig::Pink, 48000, 48000 * 3, L, R);
      float y1 = 0, y2 = 0; for (size_t i = 0; i < L.size(); ++i) { y1 += 0.06f * (L[i] - y1); y2 += 0.06f * (y1 - y2); L[i] = R[i] = y2 * 3; } // 2-pole LP ~460 Hz
      run(e, L, R, 512);
      float mx = -99, mn = 99; for (int b = 0; b < 32; ++b) { mx = std::max(mx, e.getBandGainDb(b)); mn = std::min(mn, e.getBandGainDb(b)); }
      std::printf("    Recover on dark mix: band gains %.2f .. %.2f dB\n", mn, mx);
      CHECK(mx > 1.0f && mn >= -0.01f && mx <= 12.0f, "Recover range wrong (%.2f..%.2f)", mn, mx); }
    // Limits
    { WaveSurferEngine e; e.prepare(48000); e.setParameters(P(1, 1, 0, 1, 0, 1, 2000, 4000));
      std::vector<float> L, R; gen(Sig::PinkPlusTone, 48000, 48000 * 2, L, R); run(e, L, R, 512);
      float outside = 0; for (int b = 0; b < 32; ++b) { float f = e.getBandFreq(b); if (f < 1400 || f > 5800) outside = std::max(outside, std::abs(e.getBandGainDb(b))); }
      CHECK(outside < 0.05f, "processing outside limits (%.3f dB)", outside); }
    // crossed limits behave like swapped
    { WaveSurferEngine a, b; a.prepare(48000); b.prepare(48000); a.setParameters(P(1, 1, 0, 0, 0, 1, 4000, 2000)); b.setParameters(P(1, 1, 0, 0, 0, 1, 2000, 4000));
      std::vector<float> L, R, L2, R2; gen(Sig::Pink, 48000, 48000, L, R); L2 = L; R2 = R; run(a, L, R, 512); run(b, L2, R2, 512);
      CHECK(!std::memcmp(L.data(), L2.data(), L.size() * 4), "crossed limits not handled as swapped"); }
    // Pink noise: moderate, bounded curve
    { WaveSurferEngine e; e.prepare(48000); e.setParameters(P(1, 1, 0, 0, 0, 1));
      std::vector<float> L, R; gen(Sig::Pink, 48000, 48000 * 3, L, R); run(e, L, R, 512);
      float m = 0; for (int b = 0; b < 32; ++b) m = std::max(m, std::abs(e.getBandGainDb(b)));
      std::printf("    pink noise, Recover+Tame 100%%: max |band gain| %.2f dB\n", m);
      CHECK(m <= 12.0f, "pink curve out of range"); }
}

static void testSilenceAfterLoud() {
    std::puts("[T10] loud -> near-silence: no noise-floor pumping");
    WaveSurferEngine e; e.prepare(48000); e.setParameters(P(1, 1, 1, 1, 0, 1));
    std::vector<float> L, R; gen(Sig::Pink, 48000, 48000 * 4, L, R);
    for (size_t i = 48000; i < L.size(); ++i) { L[i] *= 3e-6f; R[i] *= 3e-6f; } // -110 dBFS
    auto L0 = L; run(e, L, R, 512);
    float m = 0; for (int b = 0; b < 32; ++b) m = std::max(m, std::abs(e.getBandGainDb(b)));
    double lift = rmsDb(L, 48000 * 3) - rmsDb(L0, 48000 * 3);
    std::printf("    residual adaptive gain %.2f dB, level change %.2f dB\n", m, lift);
    CHECK(m < 0.5f, "gains stuck after signal dropped (%.2f dB)", m);
    CHECK(lift < 3.5, "noise floor lifted %.2f dB", lift);
}

static void testGainMatchDelta() {
    std::puts("[T11] gain match holds loudness; delta = wet - dry; mono == stereo-L");
    for (int mode = 0; mode < 2; ++mode) {
      const auto ref = mode ? Reference::Pink : Reference::Ear;
      std::vector<float> L0, R0; gen(Sig::Pink, 48000, 48000 * 6, L0, R0);
      for (int k = 0; k < (int) L0.size(); ++k) { L0[k] *= 0.6f; R0[k] *= 0.6f; }
      // shape the input so there is something to correct
      float y = 0; for (size_t k = 0; k < L0.size(); ++k) { y += 0.2f * (L0[k] - y); L0[k] = 0.5f * L0[k] + y; R0[k] = 0.5f * R0[k] + y; }
      Params p = P(2, 1, 0.5f, 1, 20, 1); p.reference = ref;
      WaveSurferEngine u; u.prepare(48000); u.setParameters(p);
      p.gainMatch = true; WaveSurferEngine e; e.prepare(48000); e.setParameters(p);
      auto L = L0, R = R0, L2 = L0, R2 = R0; run(e, L, R, 512); run(u, L2, R2, 512);
      const int from = 48000 * 3;
      double base = earLoudness(L0, R0, from), dm = earLoudness(L, R, from) - base, du = earLoudness(L2, R2, from) - base;
      const double kb = kLoudness(L0, R0, from), km = kLoudness(L, R, from) - kb;
      std::printf("    %s: perceived loudness change unmatched %+.2f dB, matched %+.2f dB (LUFS %+.2f)\n", mode ? "pink" : "ear ", du, dm, km);
      CHECK(std::abs(dm) < 0.75, "loudness match (%s) off by %.2f dB", mode ? "pink" : "ear", dm);
      CHECK(std::abs(km) < 3.0, "LUFS moved %.2f dB with loudness match (%s)", km, mode ? "pink" : "ear");
      CHECK(std::abs(du) > std::abs(dm), "loudness match had no effect (%s)", mode ? "pink" : "ear"); }
    { WaveSurferEngine w, d; w.prepare(48000); d.prepare(48000); Params p = P(1, 1, 0, 0.5f, 0, 1); w.setParameters(p); p.delta = true; d.setParameters(p);
      std::vector<float> L, R; gen(Sig::Pink, 48000, 48000 * 2, L, R); auto dry = L; auto L2 = L, R2 = R;
      run(w, L, R, 512); run(d, L2, R2, 512); float err = 0;
      for (size_t i = 48000; i < L.size(); ++i) err = std::max(err, std::abs(L2[i] - (L[i] - dry[i])));
      CHECK(err < 1e-5f, "delta mismatch %g", err); }
    { WaveSurferEngine s, m; s.prepare(48000); m.prepare(48000); Params q = P(1, 1, 0, 0.5f, 3, 1); q.gainMatch = true; q.lookahead = true;
      s.setParameters(q); m.setParameters(q);
      std::vector<float> L, R; gen(Sig::Pink, 48000, 48000, L, R); R = L; auto M = L, dummy = L;
      run(s, L, R, 512, true); run(m, M, dummy, 512, false);
      CHECK(!std::memcmp(L.data(), M.data(), L.size() * 4), "mono path differs from stereo L=R"); }
}

static void testNoLowMidLift() {
    std::puts("[T18] Tame + loudness match must not lift 150-400 Hz (the 'muddy' shift)");
    const double fs = 48000.0, pi = 3.14159265358979; const int n = (int) (16 * fs);
    std::vector<float> L(n), R(n); Rng r; double kph = 0, bph = 0;
    for (int i = 0; i < n; ++i) {   // kick + bass + chords + hats, kick/bass dominate
        const double t = i / fs, tb = std::fmod(t, 0.5);
        kph += 2 * pi * (50 + 90 * std::exp(-tb / 0.02)) / fs; bph += 2 * pi * 55.0 / fs;
        double ch = 0; for (double f0 : { 220.0, 277.2, 329.6 }) for (int h = 1; h <= 6; ++h) ch += std::sin(2 * pi * f0 * h * t) / (h * h * 0.7 + 0.3);
        const float x = (float) (0.9 * std::sin(kph) * std::exp(-tb / 0.18) + 0.35 * (std::sin(bph) + 0.5 * std::sin(2 * bph)) + 0.045 * ch
                                 + 0.1 * r.next() * std::exp(-std::fmod(t, 0.25) / 0.03));
        L[i] = R[i] = 0.25f * x; }
    auto band = [&](const std::vector<float>& x, double lo, double hi) {
        const double fc = std::sqrt(lo * hi), q = fc / (hi - lo), w = 2 * pi * fc / fs, al = std::sin(w) / (2 * q), a0 = 1 + al;
        const double b0 = al / a0, b2 = -al / a0, a1 = -2 * std::cos(w) / a0, a2 = (1 - al) / a0; double e = 0;
        for (int pass = 0; pass < 1; ++pass) { double z1 = 0, z2 = 0, y1s = 0, y2s = 0; double u1 = 0, u2 = 0; (void) y1s; (void) y2s;
            for (int i = 0; i < n; ++i) { const double y = b0 * x[i] + z1; z1 = -a1 * y + z2; z2 = b2 * x[i] - a2 * y;
                const double v = b0 * y + u1; u1 = -a1 * v + u2; u2 = b2 * y - a2 * v; if (i >= n / 2) e += v * v; } }
        return 10 * std::log10(e + 1e-30); };
    WaveSurferEngine e; e.prepare(fs); Params p = P(0, 1, 0, 0, 0, 1); p.gainMatch = true; e.setParameters(p);
    auto Lo = L, Ro = R; run(e, Lo, Ro, 512);
    const double sub = band(Lo, 20, 60) - band(L, 20, 60), lowMid = band(Lo, 150, 400) - band(L, 150, 400);
    std::printf("    Tame 100%%: 20-60 Hz %+.2f dB, 150-400 Hz %+.2f dB\n", sub, lowMid);
    CHECK(lowMid < 0.6, "Tame + loudness match lifted 150-400 Hz by %.2f dB", lowMid);
}

// RBJ shelf for shaping test signals (type 1 low shelf, 2 high shelf)
struct Shelf { double b0=1,b1=0,b2=0,a1=0,a2=0,z1=0,z2=0;
    Shelf(int type, double fs, double f0, double gdb) { const double A = std::pow(10.0, gdb / 40.0), w = 2 * 3.14159265358979 * f0 / fs, cw = std::cos(w), al = std::sin(w) / (2 * 0.7071);
        const double s2 = 2 * std::sqrt(A) * al, sg = type == 1 ? 1.0 : -1.0;
        const double B0 = A*((A+1) - sg*(A-1)*cw + s2), B1 = sg*2*A*((A-1) - sg*(A+1)*cw), B2 = A*((A+1) - sg*(A-1)*cw - s2);
        const double A0 = (A+1) + sg*(A-1)*cw + s2, A1 = -sg*2*((A-1) + sg*(A+1)*cw), A2 = (A+1) + sg*(A-1)*cw - s2;
        b0 = B0/A0; b1 = B1/A0; b2 = B2/A0; a1 = A1/A0; a2 = A2/A0; }
    float run(float x) { const double y = b0*x + z1; z1 = b1*x - a1*y + z2; z2 = b2*x - a2*y; return (float) y; } };

static bool analyse(double fs, const std::vector<float>& L, const std::vector<float>& R, float* f, float* d) {
    WaveSurferEngine a; a.prepare(fs); a.setParameters(Params{}); a.beginAnalysis();
    auto l = L, r = R; run(a, l, r, 4096); return a.getAnalysis(f, d);
}

static void testTrack() {
    std::puts("[T19] Ref Track: analysis calibration, matching toward a reference, rate mapping, garbage curves");
    float f[32], d[32];
    { std::vector<float> L, R; gen(Sig::Pink, 48000, 48000 * 20, L, R); analyse(48000, L, R, f, d);
      float lo = 99, hi = -99; for (int b = 0; b < 32; ++b) if (f[b] > 40 && f[b] < 16000) { lo = std::min(lo, d[b]); hi = std::max(hi, d[b]); }
      std::printf("    pink noise analyses flat within %.2f dB (40 Hz-16 kHz)\n", hi - lo);
      CHECK(hi - lo < 2.0f, "pink reference not flat (%.2f dB spread)", hi - lo); }
    auto shaped = [](double fs, int n, uint64_t seed, double lowDb, double highDb, std::vector<float>& L, std::vector<float>& R) {
        gen(Sig::Pink, fs, n, L, R, seed); Shelf a(1, fs, 120, lowDb), b(2, fs, 4000, highDb), c(1, fs, 120, lowDb), e2(2, fs, 4000, highDb);
        for (size_t k = 0; k < L.size(); ++k) { L[k] = 0.5f * b.run(a.run(L[k])); R[k] = 0.5f * e2.run(c.run(R[k])); } };
    float rf[32], rd[32];
    { std::vector<float> L, R; shaped(48000, 48000 * 20, 3, 6, -6, L, R); analyse(48000, L, R, rf, rd); }   // reference: warm, dark
    auto devFrom = [&](const float* x) { double m = 0; int n = 0; for (int b = 0; b < 32; ++b) if (rf[b] > 40 && rf[b] < 12000) { m += x[b] - rd[b]; ++n; } m /= n;
        double e = 0; for (int b = 0; b < 32; ++b) if (rf[b] > 40 && rf[b] < 12000) e += (x[b] - rd[b] - m) * (x[b] - rd[b] - m); return std::sqrt(e / n); };
    { std::vector<float> L, R; shaped(48000, 48000 * 24, 9, -4, 4, L, R);            // input: thin and bright
      float inF[32], inD[32]; analyse(48000, L, R, inF, inD);
      WaveSurferEngine e; e.prepare(48000); Params p = P(1, 1, 0, 0, 0, 1); p.reference = Reference::Track; e.setReferenceCurve(rf, rd, 32); e.setParameters(p);
      auto Lo = L, Ro = R; run(e, Lo, Ro, 512);
      std::vector<float> Lt(Lo.begin() + 48000 * 12, Lo.end()), Rt(Ro.begin() + 48000 * 12, Ro.end());
      float oF[32], oD[32]; analyse(48000, Lt, Rt, oF, oD);
      const double before = devFrom(inD), after = devFrom(oD);
      std::printf("    thin/bright input vs warm/dark reference: balance error %.2f dB -> %.2f dB (Rec/Tame 100%%)\n", before, after);
      CHECK(after < 0.6 * before, "Track mode didn't move toward the reference (%.2f -> %.2f dB)", before, after); }
    { std::vector<float> L, R; shaped(44100, 44100 * 20, 3, 6, -6, L, R); float f44[32], d44[32]; analyse(44100, L, R, f44, d44);
      WaveSurferEngine a, b; a.prepare(96000); b.prepare(96000); a.setReferenceCurve(rf, rd, 32); b.setReferenceCurve(f44, d44, 32);
      float worst = 0; const auto& sa = a.getSnapshot(); const auto& sb = b.getSnapshot();
      for (int k = 0; k < 32; ++k) if (a.getBandFreq(k) > 40 && a.getBandFreq(k) < 16000)
          worst = std::max(worst, std::abs(sa.refTargetDb[(size_t) k].load() - sb.refTargetDb[(size_t) k].load()));
      std::printf("    same reference analysed at 44.1k vs 48k, used at 96k: max difference %.2f dB\n", worst);
      CHECK(worst < 1.5f, "reference mapping across rates off by %.2f dB", worst); }
    { WaveSurferEngine e; e.prepare(48000); Params p = P(2, 2, 0, 0, 0, 1); p.reference = Reference::Track; e.setParameters(p);
      std::vector<float> L, R; gen(Sig::Pink, 48000, 48000 * 2, L, R); auto L0 = L; run(e, L, R, 512);
      CHECK(!std::memcmp(L.data(), L0.data(), L.size() * 4), "Track mode without a reference is not a bit-exact pass-through"); }
    { WaveSurferEngine e; e.prepare(48000); Params p = P(2, 2, 1, 1, 50, 1); p.reference = Reference::Track; e.setParameters(p);
      const float nan = std::numeric_limits<float>::quiet_NaN(), inf = std::numeric_limits<float>::infinity();
      float gf[4] = {nan, 100, inf, -5}, gd[4] = {inf, nan, 1e30f, -1e30f}; e.setReferenceCurve(gf, gd, 4);
      e.setReferenceCurve(gf, gd, 1); e.setReferenceCurve(nullptr, nullptr, 32); e.setReferenceCurve(gf, gd, 4);
      std::vector<float> L, R; gen(Sig::Hot, 48000, 48000 * 2, L, R); run(e, L, R, 333);
      CHECK(allFinite(L) && allFinite(R), "garbage reference curve produced non-finite output"); }
}

static void testEarTrained() {
    std::puts("[T20] Ear mode (trained on Gullfoss renders): dark input gets its top lifted, no sub boost");
    // orchestral-like: pink tilted -4 dB/oct around 1 kHz via a low shelf +8 dB / high shelf -10 dB
    std::vector<float> L, R; gen(Sig::Pink, 48000, 48000 * 16, L, R, 21);
    Shelf a(1, 48000, 200, 8), b(2, 48000, 3000, -10), c(1, 48000, 200, 8), d(2, 48000, 3000, -10);
    for (size_t k = 0; k < L.size(); ++k) { L[k] = 0.3f * b.run(a.run(L[k])); R[k] = 0.3f * d.run(c.run(R[k])); }
    float prevLift = 0.0f;
    for (float amt : { 1.0f, 2.0f }) {
        WaveSurferEngine e; e.prepare(48000); Params p = P(amt, amt, 0, 0, 0, 1); p.gainMatch = true; e.setParameters(p);
        auto Lo = L, Ro = R; run(e, Lo, Ro, 512);
        const float top = e.responseDb(10000.0), sub = e.responseDb(50.0), mid = e.responseDb(1000.0);
        std::printf("    Recover/Tame %3.0f%%: 50 Hz %+.1f dB, 1 kHz %+.1f dB, 10 kHz %+.1f dB\n", amt * 100, sub, mid, top);
        CHECK(top - mid > 1.0f && top - mid < 16.0f, "dark input: top lift vs 1 kHz %.1f dB out of range", top - mid);
        CHECK(sub - mid < 0.5f, "dark input: sub boosted %.1f dB vs 1 kHz", sub - mid);
        CHECK(top - mid > prevLift, "top lift doesn't grow with Recover/Tame (%.1f -> %.1f dB)", prevLift, top - mid);
        prevLift = top - mid;
    }
}

// mean applied curve over the last half of a run (exact bell response at 32 log-spaced points)
static Tuning purePink() {   // Pink mode with the v1.4 target shape switched off (pure pink, as before)
    Tuning t; t.pinkTiltDbOct = 0; t.pinkHfExtraDbOct = 0; t.pinkLowCutHz = 0; t.pinkTolExtraDb = 0; t.percSmileDb = 0; return t;
}

static std::vector<float> meanCurve(Reference ref, float amt, float bias, const std::vector<float>& L, const std::vector<float>& R,
                                    const Tuning& tu = Tuning()) {
    WaveSurferEngine e; e.setTuning(tu); e.prepare(48000); Params p = P(amt, amt, bias, 0, 0, 1); p.reference = ref; p.gainMatch = true; e.setParameters(p);
    std::vector<float> c(32, 0.0f); int n = 0; auto l = L, r = R;
    for (size_t i = 0; i < l.size(); i += 512) {
        float* ch[2] = { l.data() + i, r.data() + i }; e.process(ch, 2, (int) std::min<size_t>(512, l.size() - i));
        if (i > l.size() / 2 && (i / 512) % 8 == 0) { for (int k = 0; k < 32; ++k) c[(size_t) k] += e.responseDb(40.0 * std::pow(400.0, k / 31.0)); ++n; }
    }
    for (auto& v : c) v /= (float) std::max(1, n);
    return c;
}

static void testBiasAndEmpty() {
    std::puts("[T21] Bias leans Recover vs Tame (audible), empty regions of a stem stay empty");
    std::vector<float> L, R; gen(Sig::Pink, 48000, 48000 * 16, L, R, 33);                 // uneven mix: warm, dark top
    { Shelf a(1, 48000, 150, 7), b(2, 48000, 5000, -8), c(1, 48000, 150, 7), d(2, 48000, 5000, -8);
      for (size_t k = 0; k < L.size(); ++k) { L[k] = 0.3f * b.run(a.run(L[k])); R[k] = 0.3f * d.run(c.run(R[k])); } }
    for (Reference ref : { Reference::Ear, Reference::Pink }) {
        // Bias's job doesn't depend on the target, so Pink checks it against pure pink, where this top is the buried region
        const Tuning tu = ref == Reference::Pink ? purePink() : Tuning();
        auto m = meanCurve(ref, 0.5f, -1.0f, L, R, tu), p = meanCurve(ref, 0.5f, 1.0f, L, R, tu);
        double mm = 0, pm = 0; for (int k = 0; k < 32; ++k) { mm += m[(size_t) k]; pm += p[(size_t) k]; } mm /= 32; pm /= 32;
        double d2 = 0; for (int k = 0; k < 32; ++k) { const double x = (p[(size_t) k] - pm) - (m[(size_t) k] - mm); d2 += x * x; }
        const double top = (p[28] - pm) - (m[28] - mm);                                  // ~9 kHz: the buried region here
        std::printf("    %s 50%%: curve change Bias -100 -> +100 %.2f dB rms, buried top %+.1f dB\n", ref == Reference::Ear ? "Ear " : "Pink", std::sqrt(d2 / 32), top);
        CHECK(std::sqrt(d2 / 32) > 0.3, "Bias barely changes the curve (%s)", ref == Reference::Ear ? "Ear" : "Pink");
        CHECK(top > 0.0, "Bias +100 doesn't lift the buried region more than -100 (%s)", ref == Reference::Ear ? "Ear" : "Pink");
    }
    // bass stem: pink low-passed (4 x 250 Hz) so the top is 40+ dB down
    std::vector<float> BL, BR; gen(Sig::Pink, 48000, 48000 * 16, BL, BR, 34);
    { Shelf l1(2, 48000, 250, -24), l2(2, 48000, 500, -24), r1(2, 48000, 250, -24), r2(2, 48000, 500, -24);
      for (size_t k = 0; k < BL.size(); ++k) { BL[k] = 0.5f * l2.run(l1.run(BL[k])); BR[k] = 0.5f * r2.run(r1.run(BR[k])); } }
    for (Reference ref : { Reference::Ear, Reference::Pink }) {
        auto c = meanCurve(ref, 1.0f, 0.0f, BL, BR);   // EQ (bells) only: the loudness make-up is separate and broadband
        float worst = -99; for (int k = 28; k < 32; ++k) worst = std::max(worst, c[(size_t) k]);         // ~8-16 kHz: 40+ dB down
        std::printf("    %s 100%% on a bass stem: EQ on the empty top (8-16 kHz) %+.1f dB\n", ref == Reference::Ear ? "Ear " : "Pink", worst);
        CHECK(worst < 3.0f, "%s boosts a bass stem's empty top by %.1f dB", ref == Reference::Ear ? "Ear" : "Pink", worst);
    }
}

static void testEdgeCalls() {
    std::puts("[T12] edge calls: 0 samples, null pointers, 0 channels, process before setParameters, re-prepare");
    WaveSurferEngine e; e.prepare(44100);
    std::vector<float> L(64, 0.1f), R(64, 0.1f); float* ch[2] = { L.data(), R.data() };
    e.process(ch, 2, 64);           // before setParameters
    e.process(ch, 2, 0); e.process(nullptr, 2, 64); e.process(ch, 0, 64); e.process(ch, 5, 64);
    e.prepare(192000); e.setParameters(P(1, 1, 1, 1, 12, 1)); e.process(ch, 2, 64);
    e.prepare(22050); e.process(ch, 2, 64);
    Params bad; bad.recover = std::numeric_limits<float>::quiet_NaN(); bad.boostDb = std::numeric_limits<float>::infinity(); bad.lowHz = -5;
    e.setParameters(bad); e.process(ch, 2, 64);
    CHECK(allFinite(L) && allFinite(R), "edge calls produced non-finite output");
}

static void testDenormal() {
    std::puts("[T13] denormal inputs without FTZ (no slowdown)");
    auto timeIt = [](Sig s) { WaveSurferEngine e; e.prepare(48000); e.setParameters(P(1, 1, 0, 0.5f, 0, 1));
        std::vector<float> L, R; gen(s, 48000, 48000 * 4, L, R);
        // warm up with pink so bells are active, then switch signal
        std::vector<float> wl, wr; gen(Sig::Pink, 48000, 48000, wl, wr); run(e, wl, wr, 512);
        auto t0 = Clock::now(); run(e, L, R, 512); return std::chrono::duration<double>(Clock::now() - t0).count(); };
    double tn = timeIt(Sig::Pink), td = timeIt(Sig::Denormal), ts = timeIt(Sig::Silence);
    std::printf("    pink %.1f ms, denormal %.1f ms, silence %.1f ms (4 s audio)\n", tn * 1e3, td * 1e3, ts * 1e3);
    CHECK(td < tn * 2.5, "denormal slowdown x%.1f", td / tn);
}

static void testLongRun() {
    std::puts("[T14] long run: 60 s @192k, max settings, +24 dB noise bursts");
    WaveSurferEngine e; e.prepare(192000); Params p = P(1, 1, -1, 1, 12, 1); p.gainMatch = true; e.setParameters(p);
    bool fin = true; std::vector<float> L, R; float worst = 0;
    for (int s = 0; s < 60; ++s) { gen(s % 7 == 3 ? Sig::Hot : Sig::Pink, 192000, 192000, L, R, s + 11); run(e, L, R, 0, true, nullptr, s);
        fin &= allFinite(L) && allFinite(R); worst = std::max(worst, peak(L)); }
    std::printf("    worst output peak %.1f\n", worst);
    CHECK(fin, "non-finite in long run");
}

// ============================================================ v1.1 checks ====
static int bandNear(const WaveSurferEngine& e, double f) {
    int best = 0; for (int b = 1; b < 32; ++b) if (std::abs(std::log2(e.getBandFreq(b) / f)) < std::abs(std::log2(e.getBandFreq(best) / f))) best = b; return best;
}

static void testPink() {
    std::puts("[T15] Pink reference: pink stays flat (target off), bright tilt gets tamed, empty sub isn't filled");
    { WaveSurferEngine e; e.setTuning(purePink()); e.prepare(48000); Params p = P(2, 2, 0, 0, 0, 1); p.reference = Reference::Pink; e.setParameters(p);
      std::vector<float> L, R; gen(Sig::Pink, 48000, 48000 * 8, L, R); run(e, L, R, 512);
      float m = 0; for (int b = 0; b < 32; ++b) m = std::max(m, std::abs(e.getBandGainDb(b)));
      std::printf("    pink noise in Pink mode (200%%/200%%): max |band gain| %.2f dB\n", m);
      CHECK(m < 1.5f, "pink noise not left flat in Pink mode (%.2f dB)", m); }
    { WaveSurferEngine e; e.prepare(48000); Params p = P(1, 1, 0, 0, 0, 1); p.reference = Reference::Pink; e.setParameters(p);
      std::vector<float> L, R; gen(Sig::Pink, 48000, 48000 * 8, L, R); run(e, L, R, 512);
      const float top = e.getBandGainDb(bandNear(e, 12000)) - e.getBandGainDb(bandNear(e, 1000));
      const float low = e.getBandGainDb(bandNear(e, 100)) - e.getBandGainDb(bandNear(e, 1000));
      const float sub = e.getBandGainDb(bandNear(e, 25)) - e.getBandGainDb(bandNear(e, 100));
      std::printf("    pink noise toward the commercial target (100%%): 12 kHz %+.1f, 100 Hz %+.1f, 25 vs 100 Hz %+.1f dB (vs 1 kHz)\n", top, low, sub);
      CHECK(top < -3.0f && low > 1.0f && sub < 0.0f, "commercial target: pink noise not darkened with a low cut"); }
    { WaveSurferEngine e; e.prepare(48000); Params p = P(0, 1, 0, 0, 0, 1); p.reference = Reference::Pink; e.setParameters(p);
      std::vector<float> L, R; gen(Sig::Pink, 48000, 48000 * 8, L, R);
      float x1 = 0, h = 0; for (size_t k = 0; k < L.size(); ++k) { h = 0.75f * (h + L[k] - x1); x1 = L[k]; L[k] = R[k] = L[k] + 1.5f * h; } // bright tilt
      run(e, L, R, 512);
      const float g8 = e.getBandGainDb(bandNear(e, 8000)), g200 = e.getBandGainDb(bandNear(e, 200));
      std::printf("    bright-tilted noise, Tame 100%%: 8 kHz %.2f dB, 200 Hz %.2f dB\n", g8, g200);
      CHECK(g8 < -2.0f && g8 < g200 - 2.0f, "Pink mode didn't tame the bright tilt (8k %.2f, 200 %.2f)", g8, g200); }
    { WaveSurferEngine e; e.prepare(48000); Params p = P(2, 0, 1, 0, 0, 1); p.reference = Reference::Pink; e.setParameters(p);
      std::vector<float> L, R; gen(Sig::Pink, 48000, 48000 * 8, L, R);
      double s1 = 0, s2 = 0, s3 = 0, s4 = 0; const double a = std::exp(-2 * 3.14159265358979 * 120.0 / 48000);   // 4-pole HPF @120 Hz
      for (size_t k = 0; k < L.size(); ++k) { double x = L[k]; s1 = a * (s1 + x) - a * x + (1 - a) * 0 + 0; double y1 = x - (x - s1);
          (void) y1; s1 = a * s1 + (1 - a) * x; double h1 = x - s1; s2 = a * s2 + (1 - a) * h1; double h2 = h1 - s2;
          s3 = a * s3 + (1 - a) * h2; double h3 = h2 - s3; s4 = a * s4 + (1 - a) * h3; double h4 = h3 - s4; L[k] = R[k] = (float) h4; }
      run(e, L, R, 512);
      float sub = -99; for (int b = 0; b < 32; ++b) if (e.getBandFreq(b) < 35) sub = std::max(sub, e.getBandGainDb(b));
      std::printf("    high-passed (120 Hz) mix, Recover 200%%, Bias +100%%: max gain below 35 Hz %.2f dB\n", sub);
      CHECK(sub < 1.0f, "Pink mode filled an empty sub region (%.2f dB)", sub); }
}

static void testBiasBrightenBoost() {
    std::puts("[T16] Bias moves the split, Brighten/Bias alone are a null, Boost follows ISO 226");
    auto meanGain = [](float bias) { WaveSurferEngine e; e.prepare(48000); e.setParameters(P(1, 0, bias, 0, 0, 1));
        std::vector<float> L, R; gen(Sig::PinkPlusTone, 48000, 48000 * 3, L, R); run(e, L, R, 512);
        float s = 0; for (int b = 0; b < 32; ++b) s += e.getBandGainDb(b); return s / 32; };
    const float gm = meanGain(-1), gp = meanGain(1);
    std::printf("    Recover only: mean gain Bias -100%% %.2f dB, +100%% %.2f dB\n", gm, gp);
    CHECK(gp > gm + 0.5f, "Bias doesn't move the split with Recover alone (%.2f vs %.2f)", gm, gp);

    { WaveSurferEngine e; e.prepare(48000); e.setParameters(P(0, 0, 1, 1, 0, 1));
      std::vector<float> L, R; gen(Sig::PinkPlusTone, 48000, 48000 * 2, L, R); auto L0 = L;
      run(e, L, R, 512); CHECK(!std::memcmp(L.data(), L0.data(), L.size() * 4), "Brighten/Bias changed audio with Recover=Tame=0"); }

    { WaveSurferEngine e; e.prepare(48000);
      const int b40 = bandNear(e, 40), b1k = bandNear(e, 1000), b3k = bandNear(e, 3150);
      const float up40 = e.getBoostCurveDb(b40, 20), up1k = e.getBoostCurveDb(b1k, 20), up3k = e.getBoostCurveDb(b3k, 20);
      const float dn40 = e.getBoostCurveDb(b40, -20);
      std::printf("    Boost +20: 40 Hz %+.1f, 1 kHz %+.1f, 3.15 kHz %+.1f dB | Boost -20: 40 Hz %+.1f dB\n", up40, up1k, up3k, dn40);
      CHECK(up40 > 2.0f && std::abs(up1k) < 0.6f && dn40 < -2.0f, "Boost curve wrong");
      CHECK(exactly(e.getBoostCurveDb(b40, 0.0f), 0.0f), "Boost 0 not exactly flat");
      // Boost works alone (global) and ignores the frequency limits
      WaveSurferEngine g; g.prepare(48000); g.setParameters(P(0, 0, 0, 0, 20, 1, 1000, 2000));
      std::vector<float> L, R; gen(Sig::Pink, 48000, 48000, L, R); run(g, L, R, 512);
      CHECK(g.getBandGainDb(b40) > 2.0f, "Boost didn't act alone / outside limits (%.2f)", g.getBandGainDb(b40)); }

    { auto bright = [](float bri) { WaveSurferEngine e; e.prepare(48000); e.setParameters(P(1, 1, 0, bri, 0, 1));
        std::vector<float> L, R; gen(Sig::PinkPlusTone, 48000, 48000 * 3, L, R); run(e, L, R, 512); return e.getBrightnessDelta(); };
      const float bd = bright(-1), bu = bright(1);
      std::printf("    brightness meter: Brighten -100%% %+.3f Bark, +100%% %+.3f Bark\n", bd, bu);
      CHECK(bu > bd + 0.05f, "Brighten doesn't move perceived brightness (%.3f vs %.3f)", bd, bu); }
}

static void testLookahead() {
    std::puts("[T17] lookahead: reported latency, bit-exact delayed bypass and null, delta silence");
    for (double fs : { 44100.0, 48000.0, 96000.0 }) {
        const int N = (int) std::lround(0.02 * fs);
        auto check = [&](Params p, const char* what, bool expectZero) {
            WaveSurferEngine e; e.prepare(fs); p.lookahead = true; e.setParameters(p);
            std::vector<float> L, R; gen(Sig::Pink, fs, (int) fs, L, R); auto L0 = L, R0 = R;
            run(e, L, R, 0);
            CHECK(e.getLatencySamples() == N, "latency %d != %d", e.getLatencySamples(), N);
            bool ok = true;
            for (size_t i = (size_t) N; i < L.size(); ++i) {
                const float want = expectZero ? 0.0f : L0[i - (size_t) N];
                if (L[i] != want || R[i] != (expectZero ? 0.0f : R0[i - (size_t) N])) { ok = false; break; }
            }
            CHECK(ok, "%s @%.0f not bit-exact", what, fs);
        };
        Params byp = P(2, 2, 1, 1, 30, 1); byp.bypass = true; check(byp, "bypass + lookahead", false);
        check(P(2, 2, 1, 1, 30, 0), "Amount 0 + lookahead", false);
        Params d = P(0, 0, 0, 0, 0, 1); d.delta = true; check(d, "delta at unity + lookahead", true);
    }
    WaveSurferEngine e; e.prepare(48000); e.setParameters(P(0, 0, 0, 0, 0, 1));
    CHECK(e.getLatencySamples() == 0, "latency without lookahead should be 0");
}

static void benchmark() {
    std::puts("[CPU] single core, stereo, block 512, Recover 70% / Tame 50%, Boost, loudness match, lookahead (worst case)");
    std::puts("      per-block time = fastest of 5 repeats (removes OS/VM scheduling noise)");
    for (double fs : { 44100.0, 48000.0, 96000.0, 192000.0 }) {
        const int secs = 10, bs = 512; std::vector<float> L0, R0; gen(Sig::Pink, fs, (int)fs * secs, L0, R0);
        const int nb = (int)L0.size() / bs; std::vector<double> best(nb, 1e9);
        for (int rep = 0; rep < 5; ++rep) {
            WaveSurferEngine e; e.prepare(fs); Params p = P(0.7f, 0.5f, 0, 0.3f, 6, 1); p.gainMatch = true; p.lookahead = true;
            if (fs == 48000.0 && rep % 2) p.reference = Reference::Pink;
            e.setParameters(p);
            auto L = L0, R = R0;
            for (int k = 0; k < nb; ++k) { float* ch[2] = { L.data() + k * bs, R.data() + k * bs }; auto t0 = Clock::now(); e.process(ch, 2, bs);
                best[k] = std::min(best[k], std::chrono::duration<double>(Clock::now() - t0).count()); }
        }
        double total = 0, worst = 0; for (int k = 10; k < nb; ++k) { total += best[k]; worst = std::max(worst, best[k]); }
        double avg = total / (nb - 10), blockDur = bs / fs;
        std::printf("    %6.0f Hz: avg %.3f%% of one core, worst block %.3f%% (x%.2f of avg)\n", fs, 100 * avg / blockDur, 100 * worst / blockDur, worst / avg);
    }
}

int main() {
    std::puts("=== WaveSurfer extreme-level quality check ===");
    testClipper(); testKalman(); testIso(); testNull(); testExtremeGrid(); testNaN(); testRatesBlocks();
    testAutomation(); testBehaviour(); testSilenceAfterLoud(); testGainMatchDelta(); testEdgeCalls(); testDenormal(); testLongRun();
    testPink(); testBiasBrightenBoost(); testLookahead(); testNoLowMidLift(); testTrack(); testEarTrained(); testBiasAndEmpty();
    benchmark();
    std::printf("\n=== %d checks passed, %d failed ===\n", g_pass, g_fail);
    for (auto& f : g_failures) std::printf("  - %s\n", f.c_str());
    return g_fail ? 1 : 0;
}
