#pragma once
// ==============================================================================
// WAVESURFER — perceptual spectral unmasking engine (JUCE-free, header-only)
//
// Signal flow (audio thread):
//   in ─┬─────────────────────────────────────────────── dry (bypass / delta)
//       ├─ Mid ─ DC blocker ─ 32 TPT band-pass (analysis only, never summed)
//       │        └─ mean-square per control block ─ Kalman (dB) ─ masking model
//       │                                                         │
//       └─ [20 ms lookahead delay] ─ 16 TPT bells ◄── band gains ◄─┘
//            └─ loudness match ─ Output ─ delta / bypass crossfade ─ safety clip ─ out
//
// Gain law (control rate) has two references:
//   EAR  — ISO 226 weighting + Bark masking: Recover lifts masked bands, Tame cuts dominant ones
//   PINK — long-term balance vs pink noise:  Recover lifts bands below, Tame cuts bands above
// Boost shifts the listening level along the ISO 226 contours (global, ignores the limits).
//
// Everything expensive runs at CONTROL RATE (~1.5 kHz, every N samples):
// Kalman, perceptual weighting, two-pass spreading, gain law, bell coefficients, loudness.
// Audio rate cost = 32 SVF band-passes (mono) + 16 bells x channels.
// ==============================================================================
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <functional>
#include <vector>

namespace wavesurfer {

// Deliberate exact comparisons (the bit-exact null path depends on them).
template <typename T> inline bool exactly(T a, T b) noexcept { return std::equal_to<T>()(a, b); }

// ==============================================================================
// TRANSPARENT SOFT CLIPPER (unchanged from the original — verified correct)
// Unity through |x| <= 0.9, soft knee to exactly 1.0 at |x| == 1.2, hard clip after.
// fastTanh's Padé fit is only tanh-like on [-3, 3]; at ±3 it hits ±1 with zero slope.
// d/dx = 9(x²-9)² / (27+9x²)²  -> monotonic, C1 at both ends of the knee.
// ==============================================================================
inline float fastTanh(float x) {
    x = std::clamp(x, -3.0f, 3.0f);
    const float x2 = x * x;
    return x * (27.0f + x2) / (27.0f + 9.0f * x2);
}

inline float transparentSoftClip(float x) {
    const float threshold = 0.9f;
    const float ax = std::abs(x);
    if (ax <= threshold)
        return x;

    const float sign = (x < 0.0f) ? -1.0f : 1.0f;
    const float headroom = 1.0f - threshold;
    const float shaped = std::min(1.0f, fastTanh((ax - threshold) / headroom));
    return sign * (threshold + headroom * shaped);
}

// ==============================================================================
// KALMAN FILTER FOR ENVELOPE TRACKING (kept, fixed)
// With constant Q and R a scalar random-walk Kalman converges to a one-pole with
// steady-state gain K. We choose K from a time constant, then solve Q exactly:
//     K = 1 - exp(-1 / (tau * rate)),   Q = K² R / (1 - K)
// so the time constant is identical at every sample rate (old code scaled Q by
// 1/fs, which is wrong: K ~ sqrt(Q/R), so tau drifted by sqrt(rate ratio)).
// Runs at control rate on dB levels.
// ==============================================================================
struct KalmanEnvelope {
    float x = -120.0f;
    float P = 1.0f;
    float Q = 0.001f;
    float R = 0.05f;

    void reset(float initial = -120.0f) noexcept { x = initial; P = 1.0f; }

    void prepare(double updateRateHz, double tauSeconds) noexcept {
        const double rate = std::max(1.0, updateRateHz);
        const double tau  = std::max(1.0e-4, tauSeconds);
        const double K    = std::clamp(1.0 - std::exp(-1.0 / (tau * rate)), 1.0e-7, 0.999);
        R = 0.05f;
        Q = static_cast<float>(K * K * R / (1.0 - K));
        reset();
    }

    float process(float measurement) noexcept {
        if (! std::isfinite(measurement))   // NaN guard: hold state
            return x;
        const float P_pred = P + Q;
        const float K = P_pred / (P_pred + R);
        x += K * (measurement - x);
        P = (1.0f - K) * P_pred;
        if (P < 1.0e-20f) P = 1.0e-20f;
        return x;
    }

    // Steady-state gain implied by the current Q/R (for tests).
    float steadyStateGain() const noexcept {
        const double q = Q, r = R;
        const double M = 0.5 * (q + std::sqrt(q * q + 4.0 * q * r));
        return static_cast<float>(M / (M + r));
    }
};

// ==============================================================================
// SMALL HELPERS
// ==============================================================================
struct LinearSmoother {           // replacement for juce::SmoothedValue (no JUCE dep)
    float current = 0.0f, target = 0.0f, step = 0.0f;
    int   remaining = 0, rampLength = 1;

    void prepare(double rateHz, double seconds) noexcept {
        rampLength = std::max(1, static_cast<int>(std::lround(rateHz * seconds)));
        remaining = 0;
    }
    void setCurrentAndTarget(float v) noexcept { current = target = v; remaining = 0; step = 0.0f; }
    void setTarget(float v) noexcept {
        if (exactly(v, target)) return;
        target = v;
        remaining = rampLength;
        step = (target - current) / static_cast<float>(rampLength);
    }
    float next() noexcept {
        if (remaining > 0) { current += step; if (--remaining == 0) current = target; }
        return current;
    }
    // advance n steps at once (for control-rate use)
    float skip(int n) noexcept {
        if (remaining <= 0) return current;
        if (n >= remaining) { current = target; remaining = 0; }
        else { current += step * static_cast<float>(n); remaining -= n; }
        return current;
    }
    bool isSmoothing() const noexcept { return remaining > 0; }
};

inline float dbToGain(float db) noexcept { return std::pow(10.0f, db * 0.05f); }

// Zwicker critical-band rate (Bark)
inline double barkOf(double f) noexcept {
    return 13.0 * std::atan(0.00076 * f) + 3.5 * std::atan((f / 7500.0) * (f / 7500.0));
}

// Terhardt absolute threshold of hearing, dB SPL
inline double thresholdInQuietDb(double f) noexcept {
    const double k = std::clamp(f, 20.0, 22000.0) / 1000.0;
    return 3.64 * std::pow(k, -0.8) - 6.5 * std::exp(-0.6 * (k - 3.3) * (k - 3.3)) + 1.0e-3 * k * k * k * k;
}

// ISO 226:2003 equal-loudness contour: SPL needed at f for a given phon level.
inline double iso226SplDb(double f, double phon) noexcept {
    static constexpr double F[29]  = { 20, 25, 31.5, 40, 50, 63, 80, 100, 125, 160, 200, 250, 315, 400,
                                       500, 630, 800, 1000, 1250, 1600, 2000, 2500, 3150, 4000, 5000,
                                       6300, 8000, 10000, 12500 };
    static constexpr double AF[29] = { 0.532, 0.506, 0.480, 0.455, 0.432, 0.409, 0.387, 0.367, 0.349, 0.330,
                                       0.315, 0.301, 0.288, 0.276, 0.267, 0.259, 0.253, 0.250, 0.246, 0.244,
                                       0.243, 0.243, 0.243, 0.242, 0.242, 0.245, 0.254, 0.271, 0.301 };
    static constexpr double LU[29] = { -31.6, -27.2, -23.0, -19.1, -15.9, -13.0, -10.3, -8.1, -6.2, -4.5,
                                       -3.1, -2.0, -1.1, -0.4, 0.0, 0.3, 0.5, 0.0, -2.7, -4.1, -1.0, 1.7,
                                       2.5, 1.2, -2.1, -7.1, -11.2, -10.7, -3.1 };
    static constexpr double TF[29] = { 78.5, 68.7, 59.5, 51.1, 44.0, 37.5, 31.5, 26.5, 22.1, 17.9, 14.4,
                                       11.4, 8.6, 6.2, 4.4, 3.0, 2.2, 2.4, 3.5, 1.7, -1.3, -4.2, -6.0, -5.4,
                                       -1.5, 6.0, 12.6, 13.9, 12.3 };
    const double fc = std::clamp(f, 20.0, 12500.0);
    int i = 0;
    while (i < 27 && F[i + 1] < fc) ++i;
    const double t  = (std::log(fc) - std::log(F[i])) / (std::log(F[i + 1]) - std::log(F[i]));
    const double af = AF[i] + t * (AF[i + 1] - AF[i]);
    const double lu = LU[i] + t * (LU[i + 1] - LU[i]);
    const double tf = TF[i] + t * (TF[i + 1] - TF[i]);
    const double Af = 4.47e-3 * (std::pow(10.0, 0.025 * phon) - 1.15)
                    + std::pow(0.4 * std::pow(10.0, (tf + lu) / 10.0 - 9.0), af);
    double lp = (10.0 / af) * std::log10(Af) - lu + 94.0;
    if (f > 12500.0) // extend above the table with half the threshold rise, capped
        lp += std::min(15.0, 0.5 * (thresholdInQuietDb(f) - thresholdInQuietDb(12500.0)));
    return lp;
}

// Magnitude (dB) of a TPT/Simper bell at frequency f. Exact for the digital filter:
// TPT maps f -> analog w = tan(pi f/fs)/tan(pi fc/fs); H = (1-w²+j k A² w)/(1-w²+j k w)
inline float bellMagnitudeDb(double f, double fc, double q, double gainDb, double fs) noexcept {
    if (exactly(gainDb, 0.0)) return 0.0f;
    const double A  = std::pow(10.0, gainDb / 40.0);
    const double k  = 1.0 / (q * A);
    const double ny = 0.4999 * fs;
    const double w  = std::tan(3.14159265358979 * std::min(f, ny) / fs)
                    / std::tan(3.14159265358979 * std::min(fc, ny) / fs);
    const double re = 1.0 - w * w;
    const double num = re * re + (k * A * A * w) * (k * A * A * w);
    const double den = re * re + (k * w) * (k * w);
    return static_cast<float>(10.0 * std::log10(num / den));
}


// K-weighting (ITU-R BS.1770) power response at f, analog approximation:
// 2nd-order RLB high-pass at 38 Hz (Q 0.5) x high shelf +4 dB around 1.5 kHz.
inline double kWeightPower(double f) noexcept {
    const double fh = 38.0, q = 0.5;
    const double hp = (f * f) * (f * f) / ((fh * fh - f * f) * (fh * fh - f * f) + (f * fh / q) * (f * fh / q));
    const double G = std::pow(10.0, 4.0 / 20.0), fs_ = 1500.0;
    const double shelf = (fs_ * fs_ + G * G * f * f) / (fs_ * fs_ + f * f);
    return hp * shelf;
}

// ==============================================================================
// PARAMETERS
// ==============================================================================
enum class Reference { Ear = 0, Pink = 1, Track = 2 };

// Character constants of the Recover/Tame laws. Defaults are the shipped values; the fitting tool
// (Tools/fit) trains them against Gullfoss renders. Set before prepare(); never from the audio thread.
struct Tuning {
    float  recoverSlope  = 1.0f;    // dB of lift per dB masked
    float  tameSlope     = 1.2f;    // dB of cut per dB of prominence
    float  tameDeadzone  = 1.0f;    // dB of prominence ignored
    float  maxGainDb     = 12.0f;   // adaptive limit per band (adaptive + Boost: +3 dB)
    double spreadUpDb    = 12.0;    // masker spreading toward higher f, dB/Bark
    double spreadDownDb  = 25.0;    // masker spreading toward lower f, dB/Bark
    double envCycles     = 4.0;     // band envelope time constant, cycles of the band
    double envMaxS       = 0.25;    // ... capped at this many seconds
    double gainSmoothS   = 0.04;    // curve smoothing
    double lowGainCycles = 60.0;    // adaptive gains below 400 Hz move no faster than this many cycles
    float  splRefDb      = 93.0f;   // assumed SPL of a 0 dBFS sine (monitoring level)
    float  bandSide      = 0.2f;    // curve smoothing across bands: side weight (centre = 1 - 2*side)
    float  promOuterW    = 2.0f;    // prominence: weight of the +-2,3 neighbours vs +-1
    double earPhon       = 70.0;    // equal-loudness contour used for the Ear weighting
    // Ear mode tonal pull. Gullfoss's long-term curve is ~k x the input's deviation from pink (R2 0.96-0.98 on
    // its demo renders); these values are [fitted] to those renders with Tools/fit (v1.3.0, see progress.md).
    float  balanceSlope  = 0.4727f; // [fitted] fraction of the deviation corrected per 100 % (0 = off)
    float  balanceSat    = 0.0f;    // [fitted] k(a) = slope * a / (1 + sat * a)
    float  balanceTiltDbOct = -0.9454f; // [fitted] target relative to pink, dB/octave around 1 kHz
    double balanceTauS   = 0.5;     // [fitted, flat 0.03-1.5 s] measurement time constant (>= 20 cycles of the band)
    float  balanceDeadzone = 0.5f;  // [estimate] dB around the target left alone
    float  balanceAudRefDb = 100.0f;// [fitted] audibility gate for the pull's boosts (SPL of a 0 dBFS sine)
    float  earMaxGainDb  = 15.0f;   // [fitted] Ear-mode limit per band (Gullfoss 200 % reaches ~+15 dB up top)
    float  earMix        = 0.0f;    // [fitted] weight of the band-local masking law: any weight made the match worse
    // Bias, Pink mode and empty-region protection (Ear + Pink; Ref Track keeps its own fixed values)
    float  biasDb        = 0.0f;    // Bias threshold shift, dB (v1.3: 3; mostly cancelled by the loudness match)
    float  biasSplit     = 0.75f;   // [design] Bias +-100 % scales Recover by (1 +- this), Tame by (1 -+ this): Ear/Pink
    float  pinkSlope     = 1.3f;    // [fitted, 12 dry files] Pink: delivers ~70 % of the deviation at 100 % (0.7 gave ~40 %)
    float  pinkDeadzone  = 1.0f;    // Pink: dB around the line left alone
    double pinkTauS      = 3.0;     // [fitted] Pink: balance time constant (less wobble, same delivery) ...
    double pinkTauCycles = 40.0;    // ... but at least this many cycles of the band
    float  emptyDb       = 18.0f;   // deeper than this below the line = intentionally empty: no boost ...
    float  emptyFadeDb   = 6.0f;    // [fitted] ... fading to none over this many dB further down (12 lifted a bass stem's top)
    double loudPowS      = 0.4;     // [fitted] loudness match: power-averaged levels (0 = Kalman dB levels, as v1.3.0)
    // Pink mode target shape (all 0 = pure pink). Commercial masters: ~5 dB/oct 100 Hz-4 kHz, steeper above,
    // low cut ~60 Hz (Pestana et al., AES 135, 772 number-one singles); more percussion -> more bass and air
    // (Elowsson & Friberg, AES 2017).
    float  pinkTiltDbOct = -2.0f;   // [published, Pestana]  target vs pink around 1 kHz, dB/oct
    float  pinkHfKneeHz  = 4000.0f; // ... extra slope above this
    float  pinkHfExtraDbOct = -2.0f; // [estimate] ... dB/oct
    float  pinkLowCutHz  = 60.0f;   // [published, Pestana]  target rolls off below this (0 = off) ...
    float  pinkLowCutDbOct = 12.0f; // [estimate] ... at this many dB/oct
    float  pinkTolExtraDb = 3.0f;   // [estimate] tolerance band: extra deadzone toward 25 Hz and 16 kHz (masters vary most there)
    float  percSmileDb   = 2.0f;    // [estimate] percussion-aware target: up to +- this at the low (<100 Hz) and high (>6 kHz) ends
    float  percLo        = 0.8f;    // [fitted to the 12 dry files] onset-flux (dB per 10 ms) that counts as not percussive ...
    float  percHi        = 1.6f;    // [fitted to the 12 dry files] ... and as fully percussive
};   // Track: match a loaded reference song

struct Params {
    float recover  = 0.0f;   // 0..2 (200%)  lift masked / below-target bands
    float tame     = 0.0f;   // 0..2 (200%)  cut dominant / above-target bands
    float bias     = 0.0f;   // -1..1  moves the Recover/Tame split (+ gives Recover more range)
    float brighten = 0.0f;   // -1..1  prefers darker/brighter unmasking outcomes (needs Recover/Tame)
    float boostDb  = 0.0f;   // -50..50 listening-level shift on the ISO 226 contours (global)
    float outputDb = 0.0f;   // -12..12 output gain
    float amount   = 1.0f;   // 0..1   scales the whole curve; 0 = bit-exact pass-through
    float lowHz    = 20.0f;  // Recover/Tame limits (Boost is global)
    float highHz   = 20000.0f;
    Reference reference = Reference::Ear;
    bool  gainMatch  = true;  // loudness preservation (predictive, equal loudness at 80 phon)
    bool  lookahead  = false; // 20 ms lookahead (adds reported latency)
    bool  delta      = false;
    bool  bypass     = false;
    bool  safetyClip = false;
};

// ==============================================================================
// ENGINE
// ==============================================================================
class WaveSurferEngine {
public:
    static constexpr int   NUM_BANDS    = 32;
    static constexpr int   NUM_BELLS    = 16;
    static constexpr int   MAX_CTRL     = 256;     // max control block (= scratch size)
    static constexpr float GM_LIMIT_DB  = 12.0f;   // loudness match range
    static constexpr int   BOOST_ROWS   = 101;     // -50..+50 dB in 1 dB rows
    static constexpr double LOOKAHEAD_S = 0.020;

    // GUI-readable state (written by audio thread, read by message thread)
    struct Snapshot {
        std::array<std::atomic<float>, NUM_BANDS> bandFreq {}, bandLevelDb {}, bandGainDb {};
        std::array<std::atomic<float>, NUM_BELLS> bellFreq {}, bellGainDb {};
        std::atomic<float> bellQ { 2.0f }, sampleRate { 48000.0f };
        std::atomic<float> inPeak[2] {}, outPeak[2] {};
        std::atomic<float> gainMatchDb { 0.0f };
        std::atomic<float> recoverDb { 0.0f }, tameDb { 0.0f }, brightDelta { 0.0f };
        std::atomic<int>   latency { 0 }, reference { 0 };
        std::array<std::atomic<float>, NUM_BANDS> refTargetDb {};   // reference shape (mean 0), Track mode
        std::atomic<bool>  refLoaded { false };
        std::atomic<float> percussion { 0.5f };                          // Pink: percussion estimate 0..1
        std::atomic<float> percFlux { 0.0f };                            // ... raw onset flux, dB per 10 ms
        std::atomic<uint32_t> counter { 0 };
    };

    void prepare(double sampleRate, int /*maxBlock*/ = 512) {
        fs = std::max(8000.0, sampleRate);
        ctrlN = std::clamp(static_cast<int>(std::lround(fs / 1500.0)), 8, MAX_CTRL);
        ctrlRate = fs / ctrlN;

        // ---- band layout: 32 log-spaced bands, kept below 0.45 fs -------------
        fTop = std::min(20000.0, 0.45 * fs);
        fBot = 20.0;
        const double r = std::pow(fTop / fBot, 1.0 / (NUM_BANDS - 1));
        const double bandQ = std::sqrt(r) / (r - 1.0);
        const double w1k = iso226SplDb(1000.0, 70.0);
        for (int b = 0; b < NUM_BANDS; ++b) {
            const double fc = fBot * std::pow(r, b);
            bandFreq[b] = static_cast<float>(fc);
            const double g = std::tan(3.14159265358979 * fc / fs);
            const double k = 1.0 / bandQ;
            const double a1 = 1.0 / (1.0 + g * (g + k));
            ba1[b] = static_cast<float>(a1);
            ba2[b] = static_cast<float>(g * a1);
            ba3[b] = static_cast<float>(g * g * a1);
            bandNorm[b] = static_cast<float>(k * k);   // v1*k = unity-peak band-pass, squared

            // Kalman: slower for low bands so the envelope never follows the waveform
            kalman[b].prepare(ctrlRate, std::clamp(tune.envCycles / fc, 0.015, std::max(0.015, tune.envMaxS)));
            // average in POWER before going to dB: dB-averaging noisy low bands biases them low
            powCoeff[b]  = static_cast<float>(1.0 - std::exp(-1.0 / (std::clamp(1.5 / fc, 0.002, 0.06) * ctrlRate)));
            slowCoeffB[b] = static_cast<float>(1.0 - std::exp(-1.0 / (std::max(std::max(0.05, tune.pinkTauS), tune.pinkTauCycles / fc) * ctrlRate)));
            lmCoeff = static_cast<float>(1.0 - std::exp(-1.0 / (std::max(0.01, tune.loudPowS) * ctrlRate)));
            percEvery = std::max(1, (int) std::lround(0.010 * ctrlRate));
            percCoeff = static_cast<float>(1.0 - std::exp(-1.0 / (4.0 / 0.010)));
            balCoeff[b]   = static_cast<float>(1.0 - std::exp(-1.0 / (std::max(std::max(0.05, tune.balanceTauS), 20.0 / fc) * ctrlRate)));

            // perceptual tables
            weightDb[b]    = static_cast<float>(iso226SplDb(1000.0, tune.earPhon) - iso226SplDb(fc, tune.earPhon));
            weightLin[b]   = static_cast<float>(std::pow(10.0, weightDb[b] / 10.0));
            thresholdDb[b] = static_cast<float>(thresholdInQuietDb(fc));
            tiltShape[b]   = static_cast<float>(std::clamp(std::log2(fc / 1000.0) / 4.0, -1.0, 1.0));
            {   // Pink target shape and tolerance band (Tuning; all zero = pure pink, flat tolerance)
                const double lf = std::log2(fc / 1000.0);
                double t = tune.pinkTiltDbOct * lf;
                if (fc > tune.pinkHfKneeHz) t += tune.pinkHfExtraDbOct * std::log2(fc / tune.pinkHfKneeHz);
                if (tune.pinkLowCutHz > 0.0f && fc < tune.pinkLowCutHz) t -= tune.pinkLowCutDbOct * std::log2(tune.pinkLowCutHz / fc);
                pinkShape[b] = static_cast<float>(t);
                const double eLow = std::clamp(std::log2(100.0 / fc) / 2.0, 0.0, 1.0), eHigh = std::clamp(std::log2(fc / 6000.0) / std::log2(16000.0 / 6000.0), 0.0, 1.0);
                pinkTol[b] = static_cast<float>(tune.pinkTolExtraDb * std::max(eLow, eHigh));
                smileShape[b] = static_cast<float>(std::max(std::clamp(std::log2(250.0 / fc) / std::log2(2.5), 0.0, 1.0),
                                                            std::clamp(std::log2(fc / 2500.0) / std::log2(2.4), 0.0, 1.0)));
            }
            log2Freq[b]    = static_cast<float>(std::log2(fc));
            barkZ[b]       = static_cast<float>(barkOf(fc));
            kPow[b]        = static_cast<float>(kWeightPower(fc));
            // loudness match follows the ear at mixing level, not BS.1770: K-weighting counts 50 Hz almost like
            // 1 kHz, so cutting the kick made the make-up gain lift 150-400 Hz by ~1.2 dB (muddy)
            loudW[b]       = static_cast<float>(std::pow(10.0, (iso226SplDb(1000.0, LOUDNESS_PHON) - iso226SplDb(fc, LOUDNESS_PHON)) / 10.0));

            // Boost table: equal-loudness balance at (70 + B) phon relative to 70 phon, 0 dB at 1 kHz
            for (int row = 0; row < BOOST_ROWS; ++row) {
                const double phon = std::clamp(70.0 + (row - 50), 20.0, 100.0);
                const double wB = iso226SplDb(1000.0, phon) - iso226SplDb(fc, phon);
                boostTable[row][b] = row == 50 ? 0.0f : static_cast<float>(wB - (w1k - iso226SplDb(fc, 70.0)));
            }
        }

        // spreading coefficients (per neighbour step, in linear power)
        for (int b = 0; b < NUM_BANDS; ++b) {
            const double dzUp = b > 0 ? barkOf(bandFreq[b]) - barkOf(bandFreq[b - 1]) : 0.0;
            aUp[b] = static_cast<float>(std::pow(10.0, -tune.spreadUpDb * dzUp / 10.0));
            const double dzDn = b < NUM_BANDS - 1 ? barkOf(bandFreq[b + 1]) - barkOf(bandFreq[b]) : 0.0;
            aDn[b] = static_cast<float>(std::pow(10.0, -tune.spreadDownDb * dzDn / 10.0));
        }
        {   // pink calibration: what each analysis band reads for ideal pink noise (incl. DC blocker)
            const double ny = 0.4999 * fs, dcRr = std::exp(-2.0 * 3.14159265358979 * 5.0 / fs);
            double ref[NUM_BANDS], mean = 0.0;
            for (int b = 0; b < NUM_BANDS; ++b) {
                const double wc = std::tan(3.14159265358979 * bandFreq[b] / fs), k = (r - 1.0) / std::sqrt(r);
                double sum = 0.0;
                for (int i = 0; i < 4000; ++i) {                       // log-spaced: pink = equal weight per ln f
                    const double f = 5.0 * std::pow(ny / 5.0, (i + 0.5) / 4000.0);
                    const double w = std::tan(3.14159265358979 * f / fs) / wc;
                    const double bp = (k * w) * (k * w) / ((1 - w * w) * (1 - w * w) + (k * w) * (k * w));
                    const double om = 2.0 * 3.14159265358979 * f / fs;   // DC blocker |1-z^-1|^2/|1-Rz^-1|^2
                    const double dc = (2 - 2 * std::cos(om)) / (1 + dcRr * dcRr - 2 * dcRr * std::cos(om));
                    sum += bp * dc;
                }
                ref[b] = 10.0 * std::log10(sum);
                mean += ref[b];
            }
            mean /= NUM_BANDS;
            for (int b = 0; b < NUM_BANDS; ++b) pinkRefDb[b] = static_cast<float>(ref[b] - mean);
        }
        {   // masking ratio of a perceptually flat spectrum (normalisation reference)
            float E[NUM_BANDS]; std::fill(E, E + NUM_BANDS, 1.0f);
            float Mo[NUM_BANDS]; othersMasking(E, Mo);
            for (int b = 0; b < NUM_BANDS; ++b) mr0[b] = -10.0f * std::log10(Mo[b] + 1.0e-30f);
        }

        // ---- bells: 16 log-spaced over the same range ------------------------
        const double rb = std::pow(fTop / fBot, 1.0 / (NUM_BELLS - 1));
        bellQ = std::sqrt(rb) / (rb - 1.0);
        for (int i = 0; i < NUM_BELLS; ++i) {
            bellFreq[i] = static_cast<float>(fBot * std::pow(rb, i));
            bellG[i] = static_cast<float>(std::tan(3.14159265358979 * bellFreq[i] / fs));
        }
        for (int b = 0; b < NUM_BANDS; ++b)       // warped band->bell frequency ratios for the exact response
            for (int k = 0; k < NUM_BELLS; ++k)
                wTab[b][k] = static_cast<float>(std::tan(3.14159265358979 * std::min((double) bandFreq[b], 0.4999 * fs) / fs) / bellG[k]);
        {   // least-squares fit of the 16 bells to the 32-band curve: G = (M^T M + l I)^-1 M^T, M = dB per dB.
            // Replaces the old pairing + single overlap factor, which delivered only ~half the gain above
            // 5 kHz (bilinear cramping) and in the low end; G is applied per update (512 MACs).
            double M[NUM_BANDS][NUM_BELLS], A[NUM_BELLS][NUM_BELLS + NUM_BANDS];
            for (int b = 0; b < NUM_BANDS; ++b)
                for (int k = 0; k < NUM_BELLS; ++k)
                    M[b][k] = bellMagnitudeDb(std::min((double) bandFreq[b], 0.4999 * fs), bellFreq[k], bellQ, 6.0, fs) / 6.0;
            for (int i = 0; i < NUM_BELLS; ++i) {
                for (int j = 0; j < NUM_BELLS; ++j) {
                    double v = (i == j) ? FIT_REGULARISE : 0.0;
                    for (int b = 0; b < NUM_BANDS; ++b) v += M[b][i] * M[b][j];
                    A[i][j] = v;
                }
                for (int b = 0; b < NUM_BANDS; ++b) A[i][NUM_BELLS + b] = M[b][i];
            }
            for (int c = 0; c < NUM_BELLS; ++c) {                 // Gauss-Jordan with partial pivoting
                int piv = c;
                for (int r2 = c + 1; r2 < NUM_BELLS; ++r2) if (std::abs(A[r2][c]) > std::abs(A[piv][c])) piv = r2;
                if (piv != c) for (int j = 0; j < NUM_BELLS + NUM_BANDS; ++j) std::swap(A[c][j], A[piv][j]);
                const double d = A[c][c];
                for (int j = 0; j < NUM_BELLS + NUM_BANDS; ++j) A[c][j] /= d;
                for (int r2 = 0; r2 < NUM_BELLS; ++r2) {
                    if (r2 == c) continue;
                    const double m = A[r2][c];
                    if (std::abs(m) > 0.0) for (int j = 0; j < NUM_BELLS + NUM_BANDS; ++j) A[r2][j] -= m * A[c][j];
                }
            }
            for (int k = 0; k < NUM_BELLS; ++k)
                for (int b = 0; b < NUM_BANDS; ++b) fitG[k][b] = static_cast<float>(A[k][NUM_BELLS + b]);
        }

        // ---- DC blocker (analysis path only, so the audio path can null) -----
        dcR = static_cast<float>(std::exp(-2.0 * 3.14159265358979 * 5.0 / fs));

        // ---- lookahead delay line (allocated here, never on the audio thread) -
        lookN = std::max(1, static_cast<int>(std::lround(LOOKAHEAD_S * fs)));
        for (auto& rbuf : ring) rbuf.assign(static_cast<size_t>(lookN), 0.0f);

        // ---- smoothers -------------------------------------------------------
        const double ramp = 0.05;
        sRecover.prepare(ctrlRate, ramp);  sTame.prepare(ctrlRate, ramp);
        sBias.prepare(ctrlRate, ramp);     sBrighten.prepare(ctrlRate, ramp);
        sAmount.prepare(ctrlRate, ramp);   sBoost.prepare(ctrlRate, ramp);
        sLow.prepare(ctrlRate, 0.1);       sHigh.prepare(ctrlRate, 0.1);
        sOut.prepare(fs, ramp);
        sBypass.prepare(fs, 0.02);
        sDelta.prepare(fs, 0.02);
        sLook.prepare(fs, 0.02);
        auto coeff = [this](double tau) { return static_cast<float>(1.0 - std::exp(-1.0 / (tau * ctrlRate))); };
        gainSmoothCoeff = coeff(std::max(0.001, tune.gainSmoothS));
        for (int b = 0; b < NUM_BANDS; ++b) {    // adaptive part in the bass: >= LOW_GAIN_CYCLES cycles; fades out 200-400 Hz
            const double f = bandFreq[b], fade = std::clamp((400.0 - f) / 200.0, 0.0, 1.0);
            rawSlowCoeff[b] = coeff(std::max(0.001, fade * tune.lowGainCycles / f));
        }
        gmGainCoeff     = coeff(0.3);
        meterCoeff      = coeff(0.25);

        // ---- publish static info for the GUI ---------------------------------
        for (int b = 0; b < NUM_BANDS; ++b) snap.bandFreq[(size_t) b].store(bandFreq[b], std::memory_order_relaxed);
        for (int i = 0; i < NUM_BELLS; ++i) snap.bellFreq[(size_t) i].store(bellFreq[i], std::memory_order_relaxed);
        snap.bellQ.store(static_cast<float>(bellQ), std::memory_order_relaxed);
        snap.sampleRate.store(static_cast<float>(fs), std::memory_order_relaxed);

        reset();
        paramsInitialised = false;   // first setParameters() snaps all smoothers
    }

    void reset() noexcept {
        std::fill(std::begin(bic1), std::end(bic1), 0.0f);
        std::fill(std::begin(bic2), std::end(bic2), 0.0f);
        std::fill(std::begin(acc), std::end(acc), 0.0f);
        for (auto& k : kalman) k.reset();
        for (int c = 0; c < 2; ++c)
            for (int i = 0; i < NUM_BELLS; ++i) { eic1[c][i] = 0.0f; eic2[c][i] = 0.0f; }
        for (int i = 0; i < NUM_BELLS; ++i) {
            ea1[i] = 1.0f / (1.0f + bellG[i] * (bellG[i] + 1.0f)); ea2[i] = bellG[i] * ea1[i]; ea3[i] = bellG[i] * ea2[i];
            em1[i] = 0.0f; appliedBellDb[i] = 0.0f; bellActive[i] = false;
        }
        std::fill(std::begin(gainSmoothed), std::end(gainSmoothed), 0.0f);
        std::fill(std::begin(rawSlow), std::end(rawSlow), 0.0f);
        std::fill(std::begin(gainTarget), std::end(gainTarget), 0.0f);
        std::fill(std::begin(levelDb), std::end(levelDb), -120.0f);
        std::fill(std::begin(slowDb), std::end(slowDb), -120.0f);
        std::fill(std::begin(powS), std::end(powS), 0.0f);
        std::fill(std::begin(slowPow), std::end(slowPow), 0.0f);
        std::fill(std::begin(balPow), std::end(balPow), 0.0f); balSeeded = false;
        std::fill(std::begin(lmPow), std::end(lmPow), 0.0f);
        std::fill(std::begin(percPrev), std::end(percPrev), -150.0f); percFlux = 0.5f * (tune.percLo + tune.percHi); percTick = 0;
        std::fill(std::begin(respPow), std::end(respPow), 1.0f);
        for (auto& rbuf : ring) std::fill(rbuf.begin(), rbuf.end(), 0.0f);
        ringPos = 0;
        dcX1 = dcY1 = 0.0f;
        ctrlCount = 0;
        gmDb = 0.0f; gmGainCur = gmGainNext = 1.0f; gmStep = 0.0f;
        recoverMeter = tameMeter = brightMeter = 0.0f;
        peakIn[0] = peakIn[1] = peakOut[0] = peakOut[1] = 0.0f;
    }

    void setParameters(const Params& p) noexcept {
        auto fin = [](float v, float lo, float hi, float def) { return std::isfinite(v) ? std::clamp(v, lo, hi) : def; };
        const float rec = fin(p.recover, 0.f, 2.f, 0.f),   tam = fin(p.tame, 0.f, 2.f, 0.f);
        const float bia = fin(p.bias, -1.f, 1.f, 0.f),     bri = fin(p.brighten, -1.f, 1.f, 0.f);
        const float amt = fin(p.amount, 0.f, 1.f, 1.f),    bst = fin(p.boostDb, -50.f, 50.f, 0.f);
        const float out = fin(p.outputDb, -24.f, 24.f, 0.f);
        float lo = fin(p.lowHz, 10.f, 30000.f, 20.f), hi = fin(p.highHz, 10.f, 30000.f, 20000.f);
        if (lo > hi) std::swap(lo, hi);                       // crossed limits behave as swapped
        const float l2lo = std::log2(lo), l2hi = std::log2(hi);
        const float byp = p.bypass ? 1.0f : 0.0f, dlt = p.delta ? 1.0f : 0.0f, lka = p.lookahead ? 1.0f : 0.0f;

        if (! paramsInitialised) {                             // no fade-in from 0 after prepare
            sRecover.setCurrentAndTarget(rec); sTame.setCurrentAndTarget(tam);
            sBias.setCurrentAndTarget(bia);    sBrighten.setCurrentAndTarget(bri);
            sAmount.setCurrentAndTarget(amt);  sBoost.setCurrentAndTarget(bst);
            sOut.setCurrentAndTarget(out);
            sLow.setCurrentAndTarget(l2lo);    sHigh.setCurrentAndTarget(l2hi);
            sBypass.setCurrentAndTarget(byp);  sDelta.setCurrentAndTarget(dlt);
            sLook.setCurrentAndTarget(lka);
            paramsInitialised = true;
        } else {
            sRecover.setTarget(rec); sTame.setTarget(tam); sBias.setTarget(bia); sBrighten.setTarget(bri);
            sAmount.setTarget(amt);  sBoost.setTarget(bst); sOut.setTarget(out);
            sLow.setTarget(l2lo);    sHigh.setTarget(l2hi);
            sBypass.setTarget(byp);  sDelta.setTarget(dlt); sLook.setTarget(lka);
        }
        gainMatchOn = p.gainMatch;
        clipOn = p.safetyClip;
        lookaheadOn = p.lookahead;
        reference = p.reference;
    }

    // In-place processing. 1 or 2 channels; any block size (including 0).
    void process(float* const* ch, int numChannels, int numSamples) noexcept {
        if (numSamples <= 0 || ch == nullptr || ring[0].empty()) return;   // not prepared
        const int nc = std::clamp(numChannels, 0, 2);
        if (nc == 0) return;
        float* L = ch[0];
        float* R = nc > 1 ? ch[1] : nullptr;

        int pos = 0;
        while (pos < numSamples) {
            const int len = std::min(numSamples - pos, ctrlN - ctrlCount);
            processChunk(L + pos, R ? R + pos : nullptr, len);
            pos += len;
            ctrlCount += len;
            if (ctrlCount >= ctrlN) { controlUpdate(); ctrlCount = 0; }
        }

        // publish meters: accumulate max until the GUI takes it (takePeaks)
        if (! R) { peakIn[1] = peakIn[0]; peakOut[1] = peakOut[0]; }
        for (int c = 0; c < 2; ++c) {
            if (peakIn[c]  > snap.inPeak[c].load(std::memory_order_relaxed))  snap.inPeak[c].store(peakIn[c], std::memory_order_relaxed);
            if (peakOut[c] > snap.outPeak[c].load(std::memory_order_relaxed)) snap.outPeak[c].store(peakOut[c], std::memory_order_relaxed);
        }
        peakIn[0] = peakIn[1] = peakOut[0] = peakOut[1] = 0.0f;
        snap.latency.store(getLatencySamples(), std::memory_order_relaxed);
        snap.counter.fetch_add(1, std::memory_order_release);
    }

    const Snapshot& getSnapshot() const noexcept { return snap; }

    // Character constants (fitting tool). Takes effect at the next prepare().
    void setTuning(const Tuning& t) noexcept { tune = t; }
    const Tuning& getTuning() const noexcept { return tune; }

    // ---- Reference track (Track mode) ------------------------------------------
    // The target is a long-term band balance, pink-calibrated (pink noise = flat), given as
    // (frequency, dB) points from analyseReference(). Call after prepare(), from any non-audio
    // thread: it only writes atomics. n < 2 clears the reference.
    void setReferenceCurve(const float* freqHz, const float* db, int n) noexcept {
        if (freqHz == nullptr || db == nullptr || n < 2) { refLoaded.store(false); snap.refLoaded.store(false); return; }
        float t[NUM_BANDS]; float mean = 0.0f;
        for (int b = 0; b < NUM_BANDS; ++b) {
            const float lf = log2Freq[b];
            int i = 0; while (i < n - 2 && std::log2(std::max(1.0f, freqHz[i + 1])) < lf) ++i;
            const float l0 = std::log2(std::max(1.0f, freqHz[i])), l1 = std::log2(std::max(1.0f, freqHz[i + 1]));
            const float u = std::clamp(l1 > l0 ? (lf - l0) / (l1 - l0) : 0.0f, 0.0f, 1.0f);   // hold the edges
            float v = db[i] + u * (db[i + 1] - db[i]);
            if (! std::isfinite(v)) v = 0.0f;
            t[b] = std::clamp(v, -80.0f, 80.0f); mean += t[b];
        }
        mean /= NUM_BANDS;
        for (int b = 0; b < NUM_BANDS; ++b) {
            refTarget[(size_t) b].store(t[b] - mean, std::memory_order_relaxed);
            snap.refTargetDb[(size_t) b].store(t[b] - mean, std::memory_order_relaxed);
        }
        refLoaded.store(true); snap.refLoaded.store(true);
    }
    bool hasReference() const noexcept { return refLoaded.load(); }

    // Offline analysis: feed a song through a separate engine with analysis on, then read its
    // long-term (power-averaged, silence-gated) band balance in the same calibration Track mode uses.
    void beginAnalysis() noexcept { analysing = true; std::fill(std::begin(anaPow), std::end(anaPow), 0.0); anaCount = 0; }
    bool getAnalysis(float* freqHz, float* db) const noexcept {   // NUM_BANDS entries each
        if (anaCount < 10) return false;
        for (int b = 0; b < NUM_BANDS; ++b) {
            freqHz[b] = bandFreq[b];
            db[b] = static_cast<float>(10.0 * std::log10(anaPow[b] / static_cast<double>(anaCount) + 1.0e-30) + 3.0103) - pinkRefDb[b];
        }
        return true;
    }
    // GUI thread: read-and-reset peak meters (benign race: a lost reset only shows a peak twice)
    void takePeaks(float in[2], float out[2]) const noexcept {
        for (int c = 0; c < 2; ++c) {
            in[c]  = snap.inPeak[c].exchange(0.0f, std::memory_order_relaxed);
            out[c] = snap.outPeak[c].exchange(0.0f, std::memory_order_relaxed);
        }
    }
    double getSampleRate() const noexcept { return fs; }
    int    getControlBlock() const noexcept { return ctrlN; }
    int    getLatencySamples() const noexcept { return lookaheadOn ? lookN : 0; }
    int    getLookaheadSamples() const noexcept { return lookN; }
    float  getBandFreq(int b) const noexcept { return bandFreq[b]; }
    float  getBandGainDb(int b) const noexcept { return gainSmoothed[b]; }
    float  getBandTargetDb(int b) const noexcept { return gainTarget[b]; }
    float  getBandLevelDb(int b) const noexcept { return levelDb[b]; }
    float  getBellFreq(int i) const noexcept { return bellFreq[i]; }
    float  getBellGainDb(int i) const noexcept { return appliedBellDb[i]; }
    double getBellQ() const noexcept { return bellQ; }
    float  getGainMatchDb() const noexcept { return gmDb; }
    float  getBrightnessDelta() const noexcept { return brightMeter; }
    float  getRecoverActivityDb() const noexcept { return recoverMeter; }
    float  getTameActivityDb() const noexcept { return tameMeter; }
    float  getBoostCurveDb(int b, float boost) const noexcept { return boostCurve(b, boost); }
    const KalmanEnvelope& getKalman(int b) const noexcept { return kalman[b]; }

    // Total applied EQ response (dB) at f — what the GUI draws.
    float responseDb(double f) const noexcept {
        float s = 0.0f;
        for (int i = 0; i < NUM_BELLS; ++i) s += bellMagnitudeDb(f, bellFreq[i], bellQ, appliedBellDb[i], fs);
        return s;
    }

private:
    static constexpr float  INPUT_CEILING = 1000.0f;        // +60 dBFS
    static constexpr float  OUTPUT_CEILING = 15.8f;         // +23.97 dBFS: above anything a mix should reach
    // Ear mode gain law
    static constexpr double LOUDNESS_PHON = 80.0;           // [estimate] typical mixing level for the loudness match
    static constexpr float  BIAS_RECOVER_DB = 4.0f;         // Bias moves the Recover threshold by this much
    static constexpr float  BIAS_TAME_DB    = 3.0f;         // ... and the Tame threshold by this much
    // Pink mode gain law
    static constexpr float  PINK_EMPTY_DB = 18.0f;          // robust line: bands further than this are left out (Ref Track: no boost)
    static constexpr double FIT_REGULARISE = 0.01;          // bell fit: keeps gains tame where the curve is ill-posed
    static constexpr float  TRACK_SLOPE    = 1.0f;          // Ref Track: fraction of the deviation corrected at 100%
    static constexpr float  TRACK_DEADZONE = 0.5f;          // Ref Track: dB around the target left alone
    static constexpr float  BRIGHTEN_DB   = 6.0f;           // Brighten preference tilt at +-4 octaves from 1 kHz
    static constexpr float  BRIGHTEN_SPLIT_DB = 4.0f;       // Brighten also tilts the Recover/Tame split

    // ---------------------------------------------------------------------------
    void processChunk(float* L, float* R, int n) noexcept {
        float dryL[MAX_CTRL], dryR[MAX_CTRL], mid[MAX_CTRL];
        float* ringL = ring[0].data();
        float* ringR = ring[1].data();

        // 1) sanitize, analysis input (undelayed = the lookahead), delay line, dry copy
        for (int i = 0; i < n; ++i) {
            float l = sanitize(L[i]);
            float r = R ? sanitize(R[i]) : l;
            peakIn[0] = std::max(peakIn[0], std::abs(l));
            if (R) peakIn[1] = std::max(peakIn[1], std::abs(r));
            const float m = 0.5f * (l + r);
            const float y = m - dcX1 + dcR * dcY1;                    // DC blocker (analysis only)
            dcX1 = m; dcY1 = y;
            mid[i] = y;

            // delay line always runs, so switching lookahead on has history to read
            const float la = sLook.next();
            const float dl = ringL[ringPos]; ringL[ringPos] = l;
            const float dr = ringR[ringPos]; ringR[ringPos] = r;
            if (++ringPos >= lookN) ringPos = 0;
            if (exactly(la, 1.0f))      { l = dl; r = dr; }
            else if (! exactly(la, 0.0f)) { l += la * (dl - l); r += la * (dr - r); }

            L[i] = l; dryL[i] = l;
            if (R) { R[i] = r; dryR[i] = r; }
        }

        // 2) analysis bank: 32 TPT band-passes, band-inner loop (vectorises) --
        for (int i = 0; i < n; ++i) {
            const float x = mid[i];
            for (int b = 0; b < NUM_BANDS; ++b) {
                const float v3 = x - bic2[b];
                const float v1 = ba1[b] * bic1[b] + ba2[b] * v3;
                const float v2 = bic2[b] + ba2[b] * bic1[b] + ba3[b] * v3;
                bic1[b] = 2.0f * v1 - bic1[b];
                bic2[b] = 2.0f * v2 - bic2[b];
                acc[b] += v1 * v1;
            }
        }

        // 3) bell cascade, L and R interleaved for ILP --------------------------
        for (int k = 0; k < NUM_BELLS; ++k) {
            const float m1 = em1[k];
            if (exactly(m1, 0.0f)) continue;            // exact unity: skip (keeps null)
            const float a1 = ea1[k], a2 = ea2[k], a3 = ea3[k];
            float l1 = eic1[0][k], l2 = eic2[0][k];
            if (R) {
                float r1 = eic1[1][k], r2 = eic2[1][k];
                for (int i = 0; i < n; ++i) {
                    const float xl = L[i], xr = R[i];
                    const float lv3 = xl - l2, rv3 = xr - r2;
                    const float lv1 = a1 * l1 + a2 * lv3, rv1 = a1 * r1 + a2 * rv3;
                    const float lv2 = l2 + a2 * l1 + a3 * lv3, rv2 = r2 + a2 * r1 + a3 * rv3;
                    l1 = 2.0f * lv1 - l1; l2 = 2.0f * lv2 - l2;
                    r1 = 2.0f * rv1 - r1; r2 = 2.0f * rv2 - r2;
                    L[i] = xl + m1 * lv1;
                    R[i] = xr + m1 * rv1;
                }
                eic1[1][k] = r1; eic2[1][k] = r2;
            } else {
                for (int i = 0; i < n; ++i) {
                    const float xl = L[i];
                    const float lv3 = xl - l2;
                    const float lv1 = a1 * l1 + a2 * lv3;
                    const float lv2 = l2 + a2 * l1 + a3 * lv3;
                    l1 = 2.0f * lv1 - l1; l2 = 2.0f * lv2 - l2;
                    L[i] = xl + m1 * lv1;
                }
            }
            eic1[0][k] = l1; eic2[0][k] = l2;
        }

        // 4) output stage ------------------------------------------------------
        for (int i = 0; i < n; ++i) {
            const float outGain = dbToGainFast(sOut.next());
            const float byp = sBypass.next();
            const float dlt = sDelta.next();
            gmGainCur += gmStep;
            const float gm = gmGainCur;

            float wl = gm * L[i];
            float wr = R ? gm * R[i] : 0.0f;
            wl -= dlt * dryL[i];                         // delta: what the EQ changed
            if (R) wr -= dlt * dryR[i];
            wl *= outGain; wr *= outGain;

            float yl, yr;                                // click-free bypass (dry is aligned), exact at the ends
            if (exactly(byp, 1.0f))      { yl = dryL[i]; yr = R ? dryR[i] : 0.0f; }
            else if (exactly(byp, 0.0f)) { yl = wl; yr = wr; }
            else { yl = wl + byp * (dryL[i] - wl); yr = R ? wr + byp * (dryR[i] - wr) : 0.0f; }
            if (clipOn) { yl = transparentSoftClip(yl); yr = transparentSoftClip(yr); }
            // safety stage, last operation (QRA rule 1.5): never non-finite, never above +24 dBFS
            yl = std::isfinite(yl) ? std::clamp(yl, -OUTPUT_CEILING, OUTPUT_CEILING) : 0.0f;
            yr = std::isfinite(yr) ? std::clamp(yr, -OUTPUT_CEILING, OUTPUT_CEILING) : 0.0f;

            L[i] = yl;
            peakOut[0] = std::max(peakOut[0], std::abs(yl));
            if (R) { R[i] = yr; peakOut[1] = std::max(peakOut[1], std::abs(yr)); }
        }
    }

    // NaN/inf -> 0, |x| > +60 dBFS -> clamped (garbage guard), denormal -> 0 (DAZ)
    static float sanitize(float x) noexcept {
        if (! std::isfinite(x)) return 0.0f;
        const float a = std::abs(x);
        if (a < 1.0e-30f) return 0.0f;
        return a > INPUT_CEILING ? (x > 0.0f ? INPUT_CEILING : -INPUT_CEILING) : x;
    }

    static float dbToGainFast(float db) noexcept {
        return exactly(db, 0.0f) ? 1.0f : std::exp(db * 0.11512925464970229f);
    }

    float boostCurve(int b, float boost) const noexcept {
        if (exactly(boost, 0.0f)) return 0.0f;
        const float pos = std::clamp(boost + 50.0f, 0.0f, 100.0f);
        const int i = std::min(99, static_cast<int>(pos));
        const float t = pos - static_cast<float>(i);
        return boostTable[i][b] + t * (boostTable[i + 1][b] - boostTable[i][b]);
    }

    // Masking from OTHER bands only, O(N): forward (upward spread) + backward pass.
    void othersMasking(const float* E, float* Mo) const noexcept {
        float F[NUM_BANDS], B[NUM_BANDS];
        F[0] = E[0];
        for (int b = 1; b < NUM_BANDS; ++b) F[b] = E[b] + aUp[b] * F[b - 1];
        B[NUM_BANDS - 1] = E[NUM_BANDS - 1];
        for (int b = NUM_BANDS - 2; b >= 0; --b) B[b] = E[b] + aDn[b] * B[b + 1];
        for (int b = 0; b < NUM_BANDS; ++b) {
            const float up = b > 0 ? aUp[b] * F[b - 1] : 0.0f;
            const float dn = b < NUM_BANDS - 1 ? aDn[b] * B[b + 1] : 0.0f;
            Mo[b] = up + dn;
        }
    }

    // Ear mode: masking + prominence (Gullfoss-style unmasking)
    void earLaw(float recover, float tame, float bias, float brighten, const float* aud, bool gate, float* raw) const noexcept {
        float Lp[NUM_BANDS], E[NUM_BANDS], Mo[NUM_BANDS], dev[NUM_BANDS], prom[NUM_BANDS];
        // 0 dBFS full-scale sine ~ 93 dB SPL (assumed monitoring reference)
        for (int b = 0; b < NUM_BANDS; ++b)
            Lp[b] = levelDb[b] + tune.splRefDb + weightDb[b] - brighten * BRIGHTEN_DB * tiltShape[b];
        for (int b = 0; b < NUM_BANDS; ++b) E[b] = std::pow(10.0f, (Lp[b] - 100.0f) * 0.1f);
        othersMasking(E, Mo);
        for (int b = 0; b < NUM_BANDS; ++b)
            dev[b] = (Lp[b] - 100.0f) - 10.0f * std::log10(Mo[b] + 1.0e-30f) - mr0[b];   // <0: masked
        for (int b = 0; b < NUM_BANDS; ++b) {                  // prominence vs wider neighbours
            float s = 0.0f, w = 0.0f;
            for (int j = -3; j <= 3; ++j) {
                const int i = b + j;
                if (i < 0 || i >= NUM_BANDS || j == 0) continue;
                const float wt = std::abs(j) == 1 ? 1.0f : tune.promOuterW;
                s += wt * Lp[i]; w += wt;
            }
            prom[b] = Lp[b] - s / w;
            if (b < 3 || b > NUM_BANDS - 4) prom[b] *= 0.5f;
        }
        for (int b = 0; b < NUM_BANDS; ++b) {
            // Bias moves the split: + lets more bands count as masked, fewer as dominant
            // Brighten tilts that split by frequency: + favours Recover up high and Tame down low
            const float tilt   = brighten * BRIGHTEN_SPLIT_DB * tiltShape[b];
            const float masked = std::max(0.0f, -dev[b] + bias * BIAS_RECOVER_DB + tilt) * tune.recoverSlope;
            const float hot    = std::max(0.0f, prom[b] - tune.tameDeadzone - bias * BIAS_TAME_DB - tilt) * tune.tameSlope;
            const float gRec = recover * softLimit(masked, tune.maxGainDb);
            const float gTam = -tame * softLimit(hot, tune.maxGainDb);
            raw[b] = gRec * aud[b] + (gate ? gTam : 0.0f);
        }
    }

    // Ear mode tonal pull, measured from Gullfoss: a partial correction of the long-term balance toward pink
    // (plus a tilt), Recover lifting what sits below it and Tame cutting what sits above. Adds to the masking law.
    void earBalance(float recover, float tame, float bias, float brighten, const float* taper,
                    bool gate, float* raw) const noexcept {
        if (tune.earMix > 0.0f && ! exactly(tune.earMix, 1.0f)) for (int b = 0; b < NUM_BANDS; ++b) raw[b] *= tune.earMix;
        if (! (tune.balanceSlope > 0.0f) || ! gate || ! balSeeded) return;
        float aud[NUM_BANDS];
        for (int b = 0; b < NUM_BANDS; ++b)
            aud[b] = std::clamp((levelDb[b] + tune.balanceAudRefDb - thresholdDb[b]) / 15.0f, 0.0f, 1.0f);
        float v[NUM_BANDS];
        for (int b = 0; b < NUM_BANDS; ++b)
            v[b] = balDb[b] - tune.balanceTiltDbOct * (log2Freq[b] - L2_1K) - brighten * BRIGHTEN_DB * tiltShape[b];
        float mean = 0.0f, ws = 0.0f;
        for (int b = 0; b < NUM_BANDS; ++b) { const float w = aud[b] * taper[b]; mean += w * v[b]; ws += w; }
        if (ws < 1.0e-3f) return;
        mean /= ws;
        float m2 = 0.0f, w2 = 0.0f;
        for (int b = 0; b < NUM_BANDS; ++b)
            if (std::abs(v[b] - mean) < PINK_EMPTY_DB) { const float w = aud[b] * taper[b]; m2 += w * v[b]; w2 += w; }
        if (w2 > 1.0e-3f) mean = m2 / w2;
        const float sR = std::clamp(1.0f + bias * tune.biasSplit, 0.0f, 2.0f), sT = std::clamp(1.0f - bias * tune.biasSplit, 0.0f, 2.0f);
        const float kR = sR * tune.balanceSlope * recover / (1.0f + std::max(0.0f, tune.balanceSat) * recover);
        const float kT = sT * tune.balanceSlope * tame / (1.0f + std::max(0.0f, tune.balanceSat) * tame);
        for (int b = 0; b < NUM_BANDS; ++b) {
            const float d = v[b] - mean;
            const float under = std::max(0.0f, -d - tune.balanceDeadzone + bias * tune.biasDb);
            const float over  = std::max(0.0f,  d - tune.balanceDeadzone - bias * tune.biasDb);
            const float empty = std::clamp((d + tune.emptyDb + tune.emptyFadeDb) / std::max(0.5f, tune.emptyFadeDb), 0.0f, 1.0f);
            raw[b] += softLimit(kR * under, tune.earMaxGainDb) * empty * aud[b] - softLimit(kT * over, tune.earMaxGainDb);
        }
    }

    // Pink mode: pull the long-term balance toward pink noise (flat per band here)
    // Track mode uses the same law with a reference song's balance as the target instead of flat.
    void pinkLaw(float recover, float tame, float bias, float brighten, const float* aud, const float* taper,
                 bool gate, const float* tgtIn, float* raw, bool pinkMode = false) const noexcept {
        const float* target = pinkMode ? nullptr : tgtIn;          // Track constants only for Ref Track
        const float* shape  = tgtIn;
        float v[NUM_BANDS];
        for (int b = 0; b < NUM_BANDS; ++b) v[b] = slowDb[b] - (shape ? shape[b] : 0.0f) - brighten * BRIGHTEN_DB * tiltShape[b];
        // robust level of the pink line: weighted mean, then again without empty/outlier bands
        float mean = 0.0f, ws = 0.0f;
        for (int b = 0; b < NUM_BANDS; ++b) { const float w = aud[b] * taper[b]; mean += w * v[b]; ws += w; }
        if (! gate || ws < 1.0e-3f) { std::fill(raw, raw + NUM_BANDS, 0.0f); return; }
        mean /= ws;
        float m2 = 0.0f, w2 = 0.0f;
        for (int b = 0; b < NUM_BANDS; ++b)
            if (std::abs(v[b] - mean) < PINK_EMPTY_DB) { const float w = aud[b] * taper[b]; m2 += w * v[b]; w2 += w; }
        if (w2 > 1.0e-3f) mean = m2 / w2;

        // with a target (Pink's shape or a reference song): "empty" is a property of the music, so judge it against pink
        float vp[NUM_BANDS], meanP = mean;
        const bool shaped = shape != nullptr;   // Pink target and Ref Track alike (lesson 42)
        if (shaped) {
            float a = 0.0f, w = 0.0f;
            for (int b = 0; b < NUM_BANDS; ++b) { vp[b] = v[b] + shape[b]; const float q = aud[b] * taper[b]; a += q * vp[b]; w += q; }
            meanP = a / w;
            float a2 = 0.0f, w2p = 0.0f;
            for (int b = 0; b < NUM_BANDS; ++b)
                if (std::abs(vp[b] - meanP) < PINK_EMPTY_DB) { const float q = aud[b] * taper[b]; a2 += q * vp[b]; w2p += q; }
            if (w2p > 1.0e-3f) meanP = a2 / w2p;
        }
        for (int b = 0; b < NUM_BANDS; ++b) {
            const float d = v[b] - mean;                                         // + above the target, - below
            const float dE = shaped ? vp[b] - meanP : d;                         // vs pink, for empty protection
            const float dz = target ? TRACK_DEADZONE : tune.pinkDeadzone + pinkTol[b], sl = target ? TRACK_SLOPE : tune.pinkSlope;
            const float bDb = target ? BIAS_TAME_DB : tune.biasDb;
            const float eDb = tune.emptyDb, eFade = std::max(0.5f, tune.emptyFadeDb);   // same empty rule for Pink and Ref Track
            const float under = std::max(0.0f, -d - dz + bias * bDb);
            const float over  = std::max(0.0f,  d - dz - bias * bDb);
            const float empty = std::clamp((dE + eDb + eFade) / eFade, 0.0f, 1.0f);  // don't fill holes
            const float sR = target ? 1.0f : std::clamp(1.0f + bias * tune.biasSplit, 0.0f, 2.0f);
            const float sT = target ? 1.0f : std::clamp(1.0f - bias * tune.biasSplit, 0.0f, 2.0f);
            const float gRec = sR * recover * softLimit(sl * under, tune.maxGainDb) * empty;
            const float gTam = -sT * tame * softLimit(sl * over, tune.maxGainDb);
            raw[b] = gRec * aud[b] + gTam;
        }
    }

    // ---------------------------------------------------------------------------
    void controlUpdate() noexcept {
        const float invN = 1.0f / static_cast<float>(ctrlN);
        const float recover  = sRecover.skip(1);
        const float tame     = sTame.skip(1);
        const float bias     = sBias.skip(1);
        const float brighten = sBrighten.skip(1);
        const float amount   = sAmount.skip(1);
        const float boost    = sBoost.skip(1);
        const float l2lo     = sLow.skip(1);
        const float l2hi     = sHigh.skip(1);

        // --- 0) filter health: NaN/inf recovery + denormal flush --------------
        bool bad = false;
        for (int b = 0; b < NUM_BANDS; ++b) {
            if (! std::isfinite(bic1[b]) || ! std::isfinite(bic2[b]) || ! std::isfinite(acc[b])) bad = true;
            if (std::abs(bic1[b]) < 1.0e-15f) bic1[b] = 0.0f;
            if (std::abs(bic2[b]) < 1.0e-15f) bic2[b] = 0.0f;
        }
        for (int c = 0; c < 2; ++c)
            for (int k = 0; k < NUM_BELLS; ++k) {
                if (! std::isfinite(eic1[c][k]) || ! std::isfinite(eic2[c][k])) bad = true;
                if (std::abs(eic1[c][k]) < 1.0e-15f) eic1[c][k] = 0.0f;
                if (std::abs(eic2[c][k]) < 1.0e-15f) eic2[c][k] = 0.0f;
            }
        if (std::abs(dcY1) < 1.0e-15f) dcY1 = 0.0f;
        if (! std::isfinite(dcY1) || ! std::isfinite(dcX1)) bad = true;
        if (bad) {
            std::fill(std::begin(bic1), std::end(bic1), 0.0f);
            std::fill(std::begin(bic2), std::end(bic2), 0.0f);
            std::fill(std::begin(acc), std::end(acc), 0.0f);
            for (int c = 0; c < 2; ++c) for (int k = 0; k < NUM_BELLS; ++k) eic1[c][k] = eic2[c][k] = 0.0f;
            dcX1 = dcY1 = 0.0f;
        }

        // --- 1) band levels -> Kalman (dB) -> long-term level --------------------
        float totalPow = 0.0f, P[NUM_BANDS];
        for (int b = 0; b < NUM_BANDS; ++b) {
            const float ms = std::min(acc[b] * bandNorm[b] * invN, 1.0e12f);
            acc[b] = 0.0f;
            anaMs[b] = ms;
            totalPow += ms;
            powS[b] += powCoeff[b] * (ms - powS[b]);
            slowPow[b] += slowCoeffB[b] * (ms - slowPow[b]);
            const float db = std::clamp(10.0f * std::log10(powS[b] + 1.0e-20f) + 3.0103f, -150.0f, 60.0f); // full-scale sine = 0 dBFS
            levelDb[b] = kalman[b].process(db);
            slowDb[b] = 10.0f * std::log10(slowPow[b] + 1.0e-20f) + 3.0103f - pinkRefDb[b];   // pink reads flat
            // loudness match: power-averaged (dB-domain averaging under-reads spiky hats/kicks, lesson 18)
            lmPow[b] += lmCoeff * (ms - lmPow[b]);
            P[b] = tune.loudPowS > 0.0 ? lmPow[b] : std::pow(10.0f, levelDb[b] * 0.1f);
        }
        const bool gate = totalPow > 1.0e-9f;   // ~ -90 dBFS total
        if (tune.percSmileDb > 0.0f && gate && ++percTick >= percEvery) {   // onset flux every ~10 ms, averaged over ~4 s
            percTick = 0; float flux = 0.0f; int nb = 0;
            for (int b = 0; b < NUM_BANDS; ++b) {
                const float db = 10.0f * std::log10(powS[b] + 1.0e-20f);
                if (bandFreq[b] > 40.0f && bandFreq[b] < 12000.0f && db > -80.0f) { flux += std::max(0.0f, db - percPrev[b]); ++nb; }
                percPrev[b] = db;
            }
            if (nb > 0) percFlux += percCoeff * (flux / (float) nb - percFlux);
        }
        if (tune.balanceSlope > 0.0f && gate) {   // Ear tonal pull: seeded on the first sound, so it doesn't sweep in
            for (int b = 0; b < NUM_BANDS; ++b) {
                const float ms = anaMs[b];
                balPow[b] = balSeeded ? balPow[b] + balCoeff[b] * (ms - balPow[b]) : ms;
                balDb[b] = 10.0f * std::log10(balPow[b] + 1.0e-20f) + 3.0103f - pinkRefDb[b];
            }
            balSeeded = true;
        }
        if (analysing && gate) {                   // reference analysis (offline engine only)
            for (int b = 0; b < NUM_BANDS; ++b) anaPow[b] += anaMs[b];
            ++anaCount;
        }

        // --- 2) audibility + limit taper ----------------------------------------
        float aud[NUM_BANDS], taper[NUM_BANDS];
        for (int b = 0; b < NUM_BANDS; ++b) {
            aud[b] = gate ? std::clamp((levelDb[b] + tune.splRefDb - thresholdDb[b]) / 15.0f, 0.0f, 1.0f) : 0.0f;
            const float tl = smoothstep((log2Freq[b] - l2lo) * 3.0f + 0.5f);
            const float th = smoothstep((l2hi - log2Freq[b]) * 3.0f + 0.5f);
            taper[b] = tl * th;
        }

        // --- 3) adaptive law (Recover/Tame) ---------------------------------------
        float raw[NUM_BANDS];
        if (exactly(recover, 0.0f) && exactly(tame, 0.0f))
            std::fill(raw, raw + NUM_BANDS, 0.0f);              // Bias/Brighten do nothing alone
        else if (reference == Reference::Pink) {
            const float p = std::clamp((percFlux - tune.percLo) / std::max(0.01f, tune.percHi - tune.percLo), 0.0f, 1.0f);
            snap.percussion.store(p, std::memory_order_relaxed);
            snap.percFlux.store(percFlux, std::memory_order_relaxed);
            float tgt[NUM_BANDS];
            for (int b = 0; b < NUM_BANDS; ++b) tgt[b] = pinkShape[b] + tune.percSmileDb * (2.0f * p - 1.0f) * smileShape[b];
            pinkLaw(recover, tame, bias, brighten, aud, taper, gate, tgt, raw, true);
        }
        else if (reference == Reference::Track) {
            if (refLoaded.load(std::memory_order_relaxed)) {
                float tgt[NUM_BANDS];
                for (int b = 0; b < NUM_BANDS; ++b) tgt[b] = refTarget[(size_t) b].load(std::memory_order_relaxed);
                pinkLaw(recover, tame, bias, brighten, aud, taper, gate, tgt, raw, false);
            } else std::fill(raw, raw + NUM_BANDS, 0.0f);   // nothing loaded yet: no correction
        }
        else {
            if (tune.earMix > 0.0f) earLaw(recover, tame, bias, brighten, aud, gate, raw);
            else std::fill(raw, raw + NUM_BANDS, 0.0f);
            earBalance(recover, tame, bias, brighten, taper, gate, raw);
        }

        // --- 3b) low bands follow the bass line, not each kick: slow the adaptive part only ----
        //     (Amount, Boost and the limits below keep their normal 40 ms response)
        for (int b = 0; b < NUM_BANDS; ++b) {
            float r = rawSlow[b] + rawSlowCoeff[b] * (raw[b] - rawSlow[b]);
            if (std::abs(r - raw[b]) < 1.0e-4f || ! std::isfinite(r)) r = std::isfinite(raw[b]) ? raw[b] : 0.0f;
            rawSlow[b] = r; raw[b] = r;
        }

        // --- 4) curve: smooth across bands, limits, Boost, Amount ------------------
        const float lawMax = reference == Reference::Ear ? std::max(tune.maxGainDb, tune.earMaxGainDb) : tune.maxGainDb;
        for (int b = 0; b < NUM_BANDS; ++b) {
            const float lo = raw[std::max(0, b - 1)], hi = raw[std::min(NUM_BANDS - 1, b + 1)];
            float g = std::clamp(tune.bandSide * lo + (1.0f - 2.0f * tune.bandSide) * raw[b] + tune.bandSide * hi, -lawMax, lawMax) * taper[b];
            g += boostCurve(b, boost);                                   // Boost is global (ignores limits)
            g = std::clamp(g, -(lawMax + 3.0f), lawMax + 3.0f) * amount;
            if (! std::isfinite(g)) g = 0.0f;
            gainTarget[b] = g;
            float gs = gainSmoothed[b] + gainSmoothCoeff * (g - gainSmoothed[b]);
            if (std::abs(gs - g) < 1.0e-4f) gs = g;                    // snap -> exact 0 dB possible
            gainSmoothed[b] = gs;
        }

        // --- 5) bell coefficients ---------------------------------------------
        for (int k = 0; k < NUM_BELLS; ++k) {
            float fit = 0.0f;
            for (int b = 0; b < NUM_BANDS; ++b) fit += fitG[k][b] * gainSmoothed[b];
            if (std::abs(fit) < 0.005f || ! std::isfinite(fit)) fit = 0.0f;   // far-away bells stay off (CPU, exact null)
            const float gdb = std::clamp(fit, -18.0f, 18.0f);
            appliedBellDb[k] = gdb;
            if (exactly(gdb, 0.0f)) { em1[k] = 0.0f; bellActive[k] = false; continue; }
            if (! bellActive[k]) {                       // waking up: start from clean state
                eic1[0][k] = eic2[0][k] = eic1[1][k] = eic2[1][k] = 0.0f;
                bellActive[k] = true;
            }
            const float A = std::pow(10.0f, gdb / 40.0f);
            const float kq = 1.0f / (static_cast<float>(bellQ) * A);
            const float g = bellG[k];
            const float a1 = 1.0f / (1.0f + g * (g + kq));
            ea1[k] = a1; ea2[k] = g * a1; ea3[k] = g * g * a1;
            em1[k] = kq * (A * A - 1.0f);
        }

        // --- 5b) exact applied response at each band centre (linear power) ---------
        for (int b = 0; b < NUM_BANDS; ++b) respPow[b] = 1.0f;
        for (int k = 0; k < NUM_BELLS; ++k) {
            if (exactly(em1[k], 0.0f)) continue;
            const float A = std::pow(10.0f, appliedBellDb[k] / 40.0f), A2 = A * A;
            const float kq = 1.0f / (static_cast<float>(bellQ) * A);
            for (int b = 0; b < NUM_BANDS; ++b) {
                const float w = wTab[b][k], re = 1.0f - w * w, re2 = re * re;
                const float nu = kq * A2 * w, de = kq * w;
                respPow[b] *= (re2 + nu * nu) / (re2 + de * de);
            }
        }

        // --- 6) predictive loudness match (perceived loudness, no feedback) -------
        //     loudness_out / loudness_in = sum P W 10^(G/10) / sum P W, W = equal loudness at 80 phon. Exact when G == 0.
        bool anyGain = false;
        for (int b = 0; b < NUM_BANDS; ++b) anyGain |= ! exactly(gainSmoothed[b], 0.0f);
        float sIn = 0.0f, sOutK = 0.0f, cIn = 0.0f, cOut = 0.0f, wIn = 0.0f, wOut = 0.0f;
        float recSum = 0.0f, tamSum = 0.0f, nIn = 0.0f;
        if (anyGain && gate) {
            for (int b = 0; b < NUM_BANDS; ++b) {
                const float gp = respPow[b];
                sIn += P[b] * loudW[b]; sOutK += P[b] * loudW[b] * gp;
                const float pw = P[b] * weightLin[b];
                cIn += barkZ[b] * pw; wIn += pw; cOut += barkZ[b] * pw * gp; wOut += pw * gp;
                if (taper[b] > 0.5f) { nIn += 1.0f; recSum += std::max(0.0f, gainSmoothed[b]); tamSum += std::min(0.0f, gainSmoothed[b]); }
            }
        }
        float gmTarget = 0.0f;
        if (gainMatchOn && anyGain) {
            if (gate && sIn > 1.0e-7f && sOutK > 1.0e-12f)
                gmTarget = std::clamp(10.0f * std::log10(sIn / sOutK), -GM_LIMIT_DB, GM_LIMIT_DB);
            else
                gmTarget = gmDb;                                         // hold in silence
        }
        gmDb += gmGainCoeff * (gmTarget - gmDb);
        if (std::abs(gmDb - gmTarget) < 1.0e-4f && exactly(gmTarget, 0.0f)) gmDb = 0.0f;
        gmGainNext = exactly(gmDb, 0.0f) ? 1.0f : std::pow(10.0f, gmDb * 0.05f);
        gmStep = (gmGainNext - gmGainCur) * invN;
        if (exactly(gmGainNext, 1.0f) && std::abs(gmGainCur - 1.0f) < 1.0e-6f) { gmGainCur = 1.0f; gmStep = 0.0f; }

        // --- 7) meters: Recover/Tame activity, brightness shift (Bark) --------------
        const float recNow = nIn > 0.0f ? recSum / nIn : 0.0f;
        const float tamNow = nIn > 0.0f ? tamSum / nIn : 0.0f;
        const float briNow = (wIn > 0.0f && wOut > 0.0f) ? cOut / wOut - cIn / wIn : 0.0f;
        recoverMeter += meterCoeff * (recNow - recoverMeter);
        tameMeter    += meterCoeff * (tamNow - tameMeter);
        if (gate || ! anyGain) brightMeter += meterCoeff * ((std::isfinite(briNow) ? briNow : 0.0f) - brightMeter);

        // --- 8) publish to GUI ----------------------------------------------------
        for (int b = 0; b < NUM_BANDS; ++b) {
            snap.bandLevelDb[(size_t) b].store(levelDb[b], std::memory_order_relaxed);
            snap.bandGainDb[(size_t) b].store(gainSmoothed[b], std::memory_order_relaxed);
        }
        for (int k = 0; k < NUM_BELLS; ++k) snap.bellGainDb[(size_t) k].store(appliedBellDb[k], std::memory_order_relaxed);
        snap.gainMatchDb.store(gmDb, std::memory_order_relaxed);
        snap.recoverDb.store(recoverMeter, std::memory_order_relaxed);
        snap.tameDb.store(tameMeter, std::memory_order_relaxed);
        snap.brightDelta.store(brightMeter, std::memory_order_relaxed);
        snap.reference.store(static_cast<int>(reference), std::memory_order_relaxed);
    }

    static float softLimit(float x, float m) noexcept { return m * std::tanh(x / m); }   // x>=0
    static float smoothstep(float t) noexcept { t = std::clamp(t, 0.0f, 1.0f); return t * t * (3.0f - 2.0f * t); }

    // ---- state -------------------------------------------------------------------
    double fs = 48000.0, ctrlRate = 1500.0, fTop = 20000.0, fBot = 20.0, bellQ = 2.0;
    int ctrlN = 32, ctrlCount = 0, lookN = 960, ringPos = 0;
    bool paramsInitialised = false, gainMatchOn = true, clipOn = false, lookaheadOn = false;
    Reference reference = Reference::Ear;

    alignas(32) float ba1[NUM_BANDS] {}, ba2[NUM_BANDS] {}, ba3[NUM_BANDS] {};
    alignas(32) float bic1[NUM_BANDS] {}, bic2[NUM_BANDS] {}, acc[NUM_BANDS] {};
    float bandNorm[NUM_BANDS] {}, bandFreq[NUM_BANDS] {}, log2Freq[NUM_BANDS] {}, barkZ[NUM_BANDS] {};
    float weightDb[NUM_BANDS] {}, weightLin[NUM_BANDS] {}, thresholdDb[NUM_BANDS] {}, tiltShape[NUM_BANDS] {};
    float mr0[NUM_BANDS] {}, kPow[NUM_BANDS] {}, loudW[NUM_BANDS] {};
    // reference track: target shape (written by message thread, read by audio thread) and offline analysis
    std::array<std::atomic<float>, NUM_BANDS> refTarget {};
    std::atomic<bool> refLoaded { false };
    bool analysing = false; double anaPow[NUM_BANDS] {}; long anaCount = 0; float anaMs[NUM_BANDS] {};
    float aUp[NUM_BANDS] {}, aDn[NUM_BANDS] {};
    float levelDb[NUM_BANDS] {}, slowDb[NUM_BANDS] {}, gainTarget[NUM_BANDS] {}, gainSmoothed[NUM_BANDS] {};
    float powS[NUM_BANDS] {}, slowPow[NUM_BANDS] {}, powCoeff[NUM_BANDS] {}, slowCoeffB[NUM_BANDS] {};
    float pinkRefDb[NUM_BANDS] {}, respPow[NUM_BANDS] {};
    float wTab[NUM_BANDS][NUM_BELLS] {};
    float boostTable[BOOST_ROWS][NUM_BANDS] {};
    KalmanEnvelope kalman[NUM_BANDS];

    float bellFreq[NUM_BELLS] {}, bellG[NUM_BELLS] {}, appliedBellDb[NUM_BELLS] {};
    float ea1[NUM_BELLS] {}, ea2[NUM_BELLS] {}, ea3[NUM_BELLS] {}, em1[NUM_BELLS] {};
    float eic1[2][NUM_BELLS] {}, eic2[2][NUM_BELLS] {};
    float fitG[NUM_BELLS][NUM_BANDS] {};
    Tuning tune;
    bool  bellActive[NUM_BELLS] {};

    std::vector<float> ring[2];

    float dcR = 0.999f, dcX1 = 0.0f, dcY1 = 0.0f;
    float rawSlow[NUM_BANDS] {}, rawSlowCoeff[NUM_BANDS] {};
    float balPow[NUM_BANDS] {}, balDb[NUM_BANDS] {}, balCoeff[NUM_BANDS] {}; bool balSeeded = false;
    float lmPow[NUM_BANDS] {}, lmCoeff = 0.01f;
    float pinkShape[NUM_BANDS] {}, pinkTol[NUM_BANDS] {}, smileShape[NUM_BANDS] {};
    float percPrev[NUM_BANDS] {}, percFlux = 0.0f, percCoeff = 0.0f; int percTick = 0, percEvery = 15;
    static constexpr float L2_1K = 9.965784f;                    // log2(1000)
    float gainSmoothCoeff = 0.02f, gmGainCoeff = 0.002f, meterCoeff = 0.003f;
    float gmDb = 0.0f, gmGainCur = 1.0f, gmGainNext = 1.0f, gmStep = 0.0f;
    float recoverMeter = 0.0f, tameMeter = 0.0f, brightMeter = 0.0f;

    float peakIn[2] {}, peakOut[2] {};

    LinearSmoother sRecover, sTame, sBias, sBrighten, sAmount, sBoost, sLow, sHigh;   // control rate
    LinearSmoother sOut, sBypass, sDelta, sLook;                                     // audio rate

    mutable Snapshot snap;
};

} // namespace wavesurfer
