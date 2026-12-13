#!/usr/bin/env python3
"""Train WaveSurfer's Recover/Tame character constants against Gullfoss renders.

Each training pair is a dry passage plus the same passage rendered through Gullfoss at a known
Recover/Tame setting. Gullfoss's moving EQ is measured as out/in band power over time
(1/3-octave bands, 0.25 s smoothing); WaveSurfer renders the same dry audio at the same setting
(Gullfoss X % = WaveSurfer X/100, both run to 200 %) and is measured the same way. The fit
minimises the weighted squared difference of the two curves over frames and bands.

Usage:
  gullfoss_fit.py report  [tuning.json]        compare current (or given) tuning with Gullfoss
  gullfoss_fit.py fit     out.json             fit on the training pairs, report held-out pairs
  gullfoss_fit.py selftest                     fit back a hidden WaveSurfer tuning (must recover it)
Audio is read from $GF_DIR (default /home/claude/gf/in); libwsfit.so from $WSFIT_LIB.
"""
import ctypes, json, os, sys, time
from concurrent.futures import ThreadPoolExecutor
import numpy as np
from scipy import signal, optimize
from scipy.io import wavfile

GF_DIR = os.environ.get("GF_DIR", "/home/claude/gf/in")
LIB = ctypes.CDLL(os.environ.get("WSFIT_LIB", "/home/claude/gf/libwsfit.so"))
NT = LIB.ws_tuning_count()
FIELDS = ["recoverSlope", "tameSlope", "tameDeadzone", "maxGainDb", "spreadUpDb", "spreadDownDb", "envCycles",
          "envMaxS", "gainSmoothS", "lowGainCycles", "splRefDb", "bandSide", "promOuterW", "earPhon",
          "balanceSlope", "balanceSat", "balanceTiltDbOct", "balanceTauS", "balanceDeadzone", "earMix",
          "balanceAudRefDb", "earMaxGainDb", "biasDb", "pinkSlope", "pinkDeadzone", "pinkTauS", "pinkTauCycles",
          "emptyDb", "emptyFadeDb", "loudPowS", "biasSplit",
          "pinkTiltDbOct", "pinkHfKneeHz", "pinkHfExtraDbOct", "pinkLowCutHz", "pinkLowCutDbOct", "pinkTolExtraDb", "percSmileDb",
          "percLo", "percHi", "_reserved"]
assert len(FIELDS) == NT


def default_tuning():
    t = (ctypes.c_double * NT)(); LIB.ws_default_tuning(t); return np.array(t[:])


# trainable subset and bounds (lowGainCycles stays fixed: it guards the low end against kick-rate wobble)
FIT = {"recoverSlope": (0.2, 6.0), "tameSlope": (0.2, 6.0), "tameDeadzone": (0.0, 8.0), "maxGainDb": (6.0, 24.0),
       "spreadUpDb": (4.0, 30.0), "spreadDownDb": (8.0, 45.0), "envCycles": (1.0, 60.0), "envMaxS": (0.05, 1.5),
       "gainSmoothS": (0.005, 0.6), "splRefDb": (70.0, 110.0), "bandSide": (0.0, 0.33), "promOuterW": (0.0, 4.0),
       "earPhon": (30.0, 90.0), "balanceSlope": (0.0, 1.5), "balanceSat": (0.0, 2.0), "balanceTiltDbOct": (-1.5, 1.5),
       "balanceTauS": (0.03, 8.0), "balanceDeadzone": (0.0, 3.0), "earMix": (0.0, 1.5),
       "balanceAudRefDb": (80.0, 110.0), "earMaxGainDb": (6.0, 24.0)}
LOGSCALE = {"recoverSlope", "tameSlope", "envCycles", "envMaxS", "gainSmoothS", "spreadUpDb", "spreadDownDb", "maxGainDb",
            "balanceTauS"}

# ---------------------------------------------------------------- data ----
def load(name):
    fs, x = wavfile.read(os.path.join(GF_DIR, name + ".wav"))
    x = x.astype(np.float32)
    if x.ndim == 1: x = np.stack([x, x], 1)
    return fs, x[:, :2]


class Pair:
    def __init__(self, label, dry, proc, rec, tame, offset=0, t0=0.5, t1=None, bias=0.0):
        self.label, self.rec, self.tame, self.bias = label, rec, tame, bias
        self.fs, d = load(dry); fs2, p = load(proc); assert fs2 == self.fs
        d = d[offset:]; n = min(len(d), len(p))
        self.dry, self.proc = np.ascontiguousarray(d[:n]), p[:n]
        self.t0, self.t1 = t0, (t1 if t1 is not None else n / self.fs - 0.5)
        self.H_gf, self.W = measure(self.dry, self.proc, self.fs, self.t0, self.t1)


EDGES = np.geomspace(40, 15000, 27)          # 26 third-octave-ish bands, under the MP3 low-pass
CENTRES = np.sqrt(EDGES[:-1] * EDGES[1:])


def band_power(x, fs, t0, t1):
    f, t, S = signal.stft(x.sum(1), fs, nperseg=4096, noverlap=4096 - 1024)
    P = np.abs(S) ** 2
    B = np.stack([P[(f >= EDGES[i]) & (f < EDGES[i + 1])].sum(0) for i in range(len(EDGES) - 1)], 1)
    k = max(1, int(round(0.25 * fs / 1024)))                       # 0.25 s smoothing in power
    B = signal.lfilter(np.ones(k) / k, 1, B, axis=0)
    m = (t >= t0) & (t <= t1)
    return B[m]


def measure(dry, out, fs, t0, t1):
    Pi, Po = band_power(dry, fs, t0, t1), band_power(out, fs, t0, t1)
    H = 10 * np.log10((Po + 1e-20) / (Pi + 1e-20))
    floor = Pi.max() * 10 ** (-60 / 10)                             # ignore bands/frames near silence
    W = (Pi > floor).astype(float) * (Pi > Pi.max(0, keepdims=True) * 1e-4)
    return H, W


def pairs_all():
    return [
        Pair("guitar 15/15", "Bypassed-AcousticGuitar", "15Recover15Tame-AcousticGuitar", 0.15, 0.15),
        Pair("guitar 30/30", "Bypassed-AcousticGuitar", "30Recover30Tame-AcousticGuitar", 0.30, 0.30),
        Pair("orch 100/100", "Bypassed-switchto30Recover30Tame30Bias-Orchestral", "100Recover100Tame-Orchestral", 1.0, 1.0,
             offset=1058, t1=14.0),
        Pair("orch 200/200", "Bypassed-switchto30Recover30Tame30Bias-Orchestral", "200Recover200Tame-Orchestral", 2.0, 2.0,
             offset=1058, t1=14.0),
    ]


# ------------------------------------------------------------- engine ----
def render(pair, tune):
    n = len(pair.dry)
    L = np.ascontiguousarray(pair.dry[:, 0]); R = np.ascontiguousarray(pair.dry[:, 1])
    oL = np.empty(n, np.float32); oR = np.empty(n, np.float32)
    fp = ctypes.POINTER(ctypes.c_float)
    t = (ctypes.c_double * NT)(*tune)
    LIB.ws_render(L.ctypes.data_as(fp), R.ctypes.data_as(fp), ctypes.c_int(n), ctypes.c_double(pair.fs),
                  ctypes.c_float(pair.rec), ctypes.c_float(pair.tame), ctypes.c_float(pair.bias), ctypes.c_float(0.0),
                  ctypes.c_int(0), t, ctypes.c_int(NT), oL.ctypes.data_as(fp), oR.ctypes.data_as(fp))
    return np.stack([oL, oR], 1)


POOL = ThreadPoolExecutor(2)


def curves(pairs, tune):
    outs = list(POOL.map(lambda p: render(p, tune), pairs))
    return [measure(p.dry, o, p.fs, p.t0, p.t1)[0] for p, o in zip(pairs, outs)]


def errors(pairs, tune, targets=None):
    """Per pair: rms curve error (dB), rms of the long-term mean curve error, time-variation ratio."""
    res = []
    for p, H in zip(pairs, curves(pairs, tune)):
        T = p.H_gf if targets is None else targets[pairs.index(p)]
        W = p.W
        e = H - T
        rms = np.sqrt(np.sum(W * e * e) / np.sum(W))
        mH = np.sum(W * H, 0) / np.maximum(np.sum(W, 0), 1e-9); mT = np.sum(W * T, 0) / np.maximum(np.sum(W, 0), 1e-9)
        lt = np.sqrt(np.mean((mH - mT) ** 2))
        vH = np.sqrt(np.sum(W * (H - mH) ** 2) / np.sum(W)); vT = np.sqrt(np.sum(W * (T - mT) ** 2) / np.sum(W))
        res.append(dict(label=p.label, rms=rms, longterm=lt, var_ws=vH, var_gf=vT, mean_ws=mH, mean_gf=mT))
    return res


def loss(pairs, tune, targets=None):
    return float(np.mean([r["rms"] ** 2 for r in errors(pairs, tune, targets)]))


# ------------------------------------------------------------- fitting ----
KEYS = [k for k in FIT if k in os.environ.get("FIT_KEYS", ",".join(FIT)).split(",")]


def to_x(tune):
    x = []
    for k in KEYS:
        lo, hi = FIT[k]; v = np.clip(tune[FIELDS.index(k)], lo, hi)
        x.append((np.log(v / lo) / np.log(hi / lo)) if k in LOGSCALE else (v - lo) / (hi - lo))
    return np.array(x)


def from_x(x, base):
    t = base.copy()
    for k, u in zip(KEYS, np.clip(x, 0, 1)):
        lo, hi = FIT[k]
        t[FIELDS.index(k)] = lo * (hi / lo) ** u if k in LOGSCALE else lo + u * (hi - lo)
    return t


def fit(pairs, start, targets=None, maxfev=700, log=print):
    base = start.copy(); best = [np.inf, None]; n = [0]; t0 = time.time()

    def f(x):
        v = loss(pairs, from_x(x, base), targets); n[0] += 1
        if v < best[0]:
            best[0], best[1] = v, x.copy()
            log(f"  eval {n[0]:4d}  loss {v:.3f}  (rms {np.sqrt(v):.2f} dB)  {time.time() - t0:.0f}s")
        return v
    x0 = to_x(start)
    # coarse multi-start on the most influential constants, then Powell on all
    r = optimize.minimize(f, x0, method="Powell", options=dict(maxfev=maxfev, xtol=1e-3, ftol=1e-4))
    return from_x(best[1], base), best[0]


def show(res, title):
    print(f"\n{title}")
    print(f"{'pair':14s} {'curve rms':>9s} {'long-term':>9s} {'movement WS/GF':>15s}")
    for r in res:
        print(f"{r['label']:14s} {r['rms']:8.2f}  {r['longterm']:8.2f}  {r['var_ws']:6.2f} / {r['var_gf']:5.2f}")
    for r in res:
        print(f"  {r['label']}: long-term curve (Hz: Gullfoss / WaveSurfer, dB)")
        idx = [0, 4, 8, 12, 15, 18, 21, 24, 25]
        print("   " + "  ".join(f"{CENTRES[i]:>6.0f}" for i in idx))
        print("   " + "  ".join(f"{r['mean_gf'][i]:+6.1f}" for i in idx) + "   Gullfoss")
        print("   " + "  ".join(f"{r['mean_ws'][i]:+6.1f}" for i in idx) + "   WaveSurfer")


def main():
    cmd = sys.argv[1] if len(sys.argv) > 1 else "report"
    tune = default_tuning()
    if cmd == "report":
        if len(sys.argv) > 2:
            d = json.load(open(sys.argv[2])); tune = np.array([d.get(k, v) for k, v in zip(FIELDS, tune)])
        P = pairs_all(); show(errors(P, tune), "WaveSurfer vs Gullfoss")
    elif cmd == "selftest":
        P = pairs_all()
        hidden = from_x(np.random.default_rng(7).uniform(0.15, 0.85, len(KEYS)), tune)
        targets = curves(P, hidden)
        print("hidden:", {k: round(hidden[FIELDS.index(k)], 3) for k in KEYS})
        print("start loss vs hidden: %.3f" % loss(P, tune, targets))
        got, v = fit(P, tune, targets, maxfev=int(os.environ.get("MAXFEV", "400")))
        print("final loss %.4f (rms %.3f dB)" % (v, np.sqrt(v)))
        for k in KEYS: print(f"  {k:14s} hidden {hidden[FIELDS.index(k)]:8.3f}  fitted {got[FIELDS.index(k)]:8.3f}")
    elif cmd == "fit":
        out = sys.argv[2] if len(sys.argv) > 2 else "tuning.json"
        P = pairs_all()
        train = [P[1], P[2]]; test = [P[0], P[3]]                      # guitar 30 + orch 100 / guitar 15 + orch 200
        show(errors(P, tune), "BEFORE (shipped tuning)")
        start = tune.copy(); start[FIELDS.index("balanceSlope")] = float(os.environ.get("BAL0", "0.3"))
        got, v = fit(train, start, maxfev=int(os.environ.get("MAXFEV", "900")))
        show(errors(P, got), "AFTER (trained on guitar 30/30 + orch 100/100; 15/15 and 200/200 held out)")
        pinned = [k for k in KEYS if min(abs(got[FIELDS.index(k)] - FIT[k][0]), abs(got[FIELDS.index(k)] - FIT[k][1]))
                  < 0.01 * (FIT[k][1] - FIT[k][0])]
        print("constants on a bound:", pinned or "none")
        json.dump({k: float(got[FIELDS.index(k)]) for k in FIELDS}, open(out, "w"), indent=2)
        print("wrote", out)


if __name__ == "__main__":
    main()
