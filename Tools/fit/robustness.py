#!/usr/bin/env python3
"""Robustness of Ear and Pink on dry material (no reference renders needed).

For each dry file and setting, measured from the audio (not from engine internals):
  delivery   achieved / intended correction of the long-term balance toward the mode's line
             (Pink: flat in 1/3-octave power = pink; Ear: pink tilted by balanceTiltDbOct), content bands only
  emptyLift  largest long-term boost in bands the input leaves intentionally empty (> emptyDb below the line)
  move       how much the curve moves (time std of out/in in 0.25 s frames, content bands, dB)
  wobble     low-end gain swing below 150 Hz (10-90 % range of 0.25 s frames, dB)
  loud       perceived loudness change (ISO 226 at 80 phon, 1/3-octave)
  boostShare share of the correction (|dB| weighted) that is boost, for the Bias calibration
Usage: robustness.py report [tuning.json] | fit-pink out.json | bias
Dry files: $DRY_DIR (default /home/claude/dry/in), first 30 s of each.
"""
import ctypes, json, os, re, sys
from concurrent.futures import ThreadPoolExecutor
import numpy as np
from scipy import signal, optimize
from scipy.io import wavfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import gullfoss_fit as G

DRY = os.environ.get("DRY_DIR", "/home/claude/dry/in")
HOLD = {"Mastering_Jazz_DRY", "PopRock_RoyalBlue01_Titan", "09_EDrums_TubeTech_DRY", "01_Bass_TubeTech_-0DRY"}
EDGES = np.geomspace(40, 16000, 27); CEN = np.sqrt(EDGES[:-1] * EDGES[1:])

# ISO 226 (from the engine header) for the 80-phon loudness weighting
_h = open(os.path.join(os.path.dirname(__file__), "../../Source/dsp/WaveSurferDSP.h")).read()
def _arr(n): return np.array([float(v) for v in re.search(n + r"\[29\]\s*=\s*\{([^}]*)\}", _h).group(1).replace("\n", " ").split(",")])
_F, _AF, _LU, _TF = _arr("F"), _arr("AF"), _arr("LU"), _arr("TF")
def iso226(f, phon):
    af, lu, tf = (np.interp(np.log(f), np.log(_F), a) for a in (_AF, _LU, _TF))
    Af = 4.47e-3 * (10 ** (0.025 * phon) - 1.15) + (0.4 * 10 ** ((tf + lu) / 10 - 9)) ** af
    return 10 / af * np.log10(Af) - lu + 94
W80 = 10 ** ((iso226(1000.0, 80) - iso226(CEN, 80)) / 10)


class Dry:
    def __init__(self, path):
        self.name = os.path.basename(path)[:-4]
        self.fs, x = wavfile.read(path)
        x = x.astype(np.float32)[: int(30 * self.fs)]
        self.dry = np.ascontiguousarray(x); self.rec = self.tame = self.bias = 0.0
        self.Pin = self.bands(self.dry)

    def bands(self, x):
        n = int(2 ** round(np.log2(0.093 * self.fs))); hop = n // 4
        f, t, S = signal.stft(x.sum(1), self.fs, nperseg=n, noverlap=n - hop)
        P = np.abs(S) ** 2
        B = np.stack([P[(f >= EDGES[i]) & (f < EDGES[i + 1])].sum(0) for i in range(26)], 1)
        k = max(1, int(round(0.25 * self.fs / hop)))
        B = signal.lfilter(np.ones(k) / k, 1, B, axis=0)
        return B[(t > 1.5) & (t < t[-1] - 0.3)]


def files():
    return [Dry(os.path.join(DRY, f)) for f in sorted(os.listdir(DRY)) if f.endswith(".wav")]


def render(d, tune, rec, tame, bias, ref):
    n = len(d.dry); L = np.ascontiguousarray(d.dry[:, 0]); R = np.ascontiguousarray(d.dry[:, 1])
    oL = np.empty(n, np.float32); oR = np.empty(n, np.float32); fp = ctypes.POINTER(ctypes.c_float)
    t = (ctypes.c_double * G.NT)(*tune)
    G.LIB.ws_render(L.ctypes.data_as(fp), R.ctypes.data_as(fp), ctypes.c_int(n), ctypes.c_double(d.fs), ctypes.c_float(rec),
                    ctypes.c_float(tame), ctypes.c_float(bias), ctypes.c_float(0.0), ctypes.c_int(ref), t, ctypes.c_int(G.NT),
                    oL.ctypes.data_as(fp), oR.ctypes.data_as(fp))
    return np.stack([oL, oR], 1)


CONTENT_DB, EMPTY_DB = 15.0, 24.0          # fixed scoring definitions (not tunable, so a fit can't move them)
SPEC = {0: None, 1: 0.7}                   # Pink at 100 % closes 70 % of the gap (Ear: its Gullfoss-fitted strength)


def target_line(tune, ref):
    """The line each mode pulls toward (dB vs pink): Ear's tilt, or Pink's target shape (static part, no percussion smile)."""
    f = lambda k: tune[G.FIELDS.index(k)]
    if ref == 0: return f("balanceTiltDbOct") * np.log2(CEN / 1000.0)
    t = f("pinkTiltDbOct") * np.log2(CEN / 1000.0)
    t += np.where(CEN > f("pinkHfKneeHz"), f("pinkHfExtraDbOct") * np.log2(np.maximum(CEN / f("pinkHfKneeHz"), 1.0)), 0.0)
    if f("pinkLowCutHz") > 0:
        t -= np.where(CEN < f("pinkLowCutHz"), f("pinkLowCutDbOct") * np.log2(np.maximum(f("pinkLowCutHz") / CEN, 1.0)), 0.0)
    return t


def line_dev(lvl, line):
    v = lvl - line
    m = v.mean(); keep = np.abs(v - m) < 18.0
    m = v[keep].mean(); d = v - m
    return d, np.abs(d) <= CONTENT_DB


def metrics(d, out, tune, ref, amount):
    Pout = d.bands(out)
    lin, lout = 10 * np.log10(d.Pin.mean(0) + 1e-20), 10 * np.log10(Pout.mean(0) + 1e-20)
    line = target_line(tune, ref)
    # which bands are content / empty is a property of the music, so it's judged against pink for every target
    # (fixed definitions: a target change can't redefine them)
    dpk, keep = line_dev(lin, np.zeros_like(lin)) if ref == 1 else line_dev(lin, line)
    din, _ = line_dev(lin, line); din = din - din[keep].mean()
    dout = lout - line; dout = dout - dout[keep].mean()
    rin = np.sqrt(np.mean(din[keep] ** 2)); rout = np.sqrt(np.mean(dout[keep] ** 2))
    k = tune[G.FIELDS.index("balanceSlope")] * amount / (1 + tune[G.FIELDS.index("balanceSat")] * amount) if ref == 0 \
        else SPEC[1] * amount
    intended = min(k, 1.0)
    delivery = (1 - rout / max(rin, 1e-6)) / max(intended, 1e-6)
    H = 10 * np.log10((Pout + 1e-20) / (d.Pin + 1e-20)); Hm = H.mean(0)
    empty = dpk < -EMPTY_DB
    # lift of empty bands relative to the music's own average gain (the loudness make-up isn't a boost)
    emptyLift = float(max(0.0, (Hm[empty] - Hm[keep].mean()).max())) if empty.any() else 0.0
    move = float(np.sqrt(np.mean((H[:, keep] - Hm[keep]) ** 2)))
    low = CEN < 150
    lw = H[:, low].mean(1); wobble = float(np.percentile(lw, 90) - np.percentile(lw, 10))
    loud = float(10 * np.log10(np.sum(Pout.mean(0) * W80) / np.sum(d.Pin.mean(0) * W80)))
    # Bias: how much of the correction lifts buried bands vs cuts dominant ones (relative to the average gain)
    g = Hm - Hm[keep].mean()
    lift = max(0.0, float(g[keep & (din < -1)].mean())) if (keep & (din < -1)).any() else 0.0
    cut = max(0.0, float(-g[keep & (din > 1)].mean())) if (keep & (din > 1)).any() else 0.0
    share = lift / max(lift + cut, 1e-9)
    return dict(delivery=delivery, rin=rin, rout=rout, emptyLift=emptyLift, move=move, wobble=wobble, loud=loud, share=share)


POOL = ThreadPoolExecutor(2)


def run(ds, tune, rec, tame, bias, ref):
    outs = list(POOL.map(lambda d: render(d, tune, rec, tame, bias, ref), ds))
    return [metrics(d, o, tune, ref, max(rec, tame)) for d, o in zip(ds, outs)]


def table(ds, tune, ref, amt, bias=0.0, title=""):
    res = run(ds, tune, amt, amt, bias, ref)
    print(f"\n{title}  ({'Ear' if ref == 0 else 'Pink'}, Recover/Tame {amt * 100:.0f} %, Bias {bias * 100:+.0f} %)")
    print(f"{'file':30s} {'dev in->out':>12s} {'delivery':>8s} {'emptyLift':>9s} {'move':>5s} {'wobble':>6s} {'loud':>6s}")
    for d, r in zip(ds, res):
        print(f"{d.name[:30]:30s} {r['rin']:5.1f}->{r['rout']:4.1f}  {r['delivery']:8.2f} {r['emptyLift']:9.1f} {r['move']:5.2f} {r['wobble']:6.2f} {r['loud']:+6.2f}"
              + ("   (held out)" if d.name in HOLD else ""))
    dl = np.array([r["delivery"] for r in res])
    print(f"{'summary':30s} delivery {dl.mean():.2f} +- {dl.std():.2f}, worst empty lift {max(r['emptyLift'] for r in res):.1f} dB, "
          f"max wobble {max(r['wobble'] for r in res):.2f} dB, |loud| max {max(abs(r['loud']) for r in res):.2f} dB")
    return res


def objective(res):
    """Pink: deliver the intended correction on every file, never lift empty regions, stay calm, hold loudness."""
    dl = np.array([r["delivery"] for r in res])
    return float(np.mean((dl - 1.0) ** 2) + 0.5 * np.mean([max(0, r["emptyLift"] - 1.0) ** 2 for r in res])
                 + 0.2 * np.mean([max(0, r["wobble"] - 1.0) ** 2 for r in res]) + 0.5 * np.mean([max(0, abs(r["loud"]) - 0.5) ** 2 for r in res])
                 + 0.1 * np.mean([max(0, r["move"] - 1.0) ** 2 for r in res]))


def main():
    cmd = sys.argv[1] if len(sys.argv) > 1 else "report"
    tune = G.default_tuning()
    if len(sys.argv) > 2 and cmd == "report":
        dd = json.load(open(sys.argv[2])); tune = np.array([dd.get(k, v) for k, v in zip(G.FIELDS, tune)])
    ds = files()
    if cmd == "report":
        for ref in (0, 1):
            for amt in (0.5, 1.0):
                table(ds, tune, ref, amt, title="ROBUSTNESS")
    elif cmd == "bias":
        for ref in (0, 1):
            print(f"\n{'Ear' if ref == 0 else 'Pink'}: share of the correction that is boost vs Bias (Recover/Tame 50 %), per file")
            print(f"{'file':30s} " + " ".join(f"{b:+5.0f}%" for b in (-100, -50, 0, 50, 100)))
            rows = []
            for b in (-1.0, -0.5, 0.0, 0.5, 1.0):
                rows.append([r["share"] for r in run(ds, tune, 0.5, 0.5, b, ref)])
            rows = np.array(rows)
            for i, d in enumerate(ds):
                print(f"{d.name[:30]:30s} " + " ".join(f"{v:6.2f}" for v in rows[:, i]))
            print(f"{'mean':30s} " + " ".join(f"{v:6.2f}" for v in rows.mean(1)))
    elif cmd == "fit-pink":
        train = [d for d in ds if d.name not in HOLD]; test = [d for d in ds if d.name in HOLD]
        keys = ["pinkSlope", "pinkDeadzone", "pinkTauS", "pinkTauCycles", "emptyDb", "emptyFadeDb"]
        lo = np.array([0.3, 0.0, 0.3, 10.0, 10.0, 2.0]); hi = np.array([2.0, 3.0, 6.0, 120.0, 30.0, 18.0])
        idx = [G.FIELDS.index(k) for k in keys]
        def tu(x): t = tune.copy(); t[idx] = lo + np.clip(x, 0, 1) * (hi - lo); return t
        def f(x):
            t = tu(x); return np.mean([objective(run(train, t, a, a, 0.0, 1)) for a in (0.5, 1.0)])
        x0 = (tune[idx] - lo) / (hi - lo)
        print("start objective %.4f" % f(x0))
        r = optimize.minimize(f, x0, method="Powell", options=dict(maxfev=int(os.environ.get("MAXFEV", "250")), xtol=1e-3, ftol=1e-4))
        t = tu(r.x); print("end objective %.4f" % r.fun)
        print({k: round(float(t[i]), 3) for k, i in zip(keys, idx)})
        for a in (0.5, 1.0):
            table(train, t, 1, a, title="TRAIN"); table(test, t, 1, a, title="HELD OUT")
        json.dump({k: float(v) for k, v in zip(G.FIELDS, t)}, open(sys.argv[2], "w"), indent=2)


if __name__ == "__main__":
    main()
