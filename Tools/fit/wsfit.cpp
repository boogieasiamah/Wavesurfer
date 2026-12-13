// libwsfit: render audio through the real WaveSurfer engine with any Tuning (for Tools/fit/gullfoss_fit.py).
// Build: g++ -std=c++17 -O3 -march=native -shared -fPIC -I../../Source wsfit.cpp -o libwsfit.so
#include "dsp/WaveSurferDSP.h"
#include <algorithm>
#include <memory>
#include <vector>

extern "C" {

// Tuning fields in this order (see wavesurfer::Tuning); n < 41 leaves the rest at defaults.
int ws_tuning_count() { return 41; }

void ws_default_tuning(double* t) {
    const wavesurfer::Tuning d;
    const double v[41] = { d.recoverSlope, d.tameSlope, d.tameDeadzone, d.maxGainDb, d.spreadUpDb, d.spreadDownDb,
                           d.envCycles, d.envMaxS, d.gainSmoothS, d.lowGainCycles, d.splRefDb, d.bandSide, d.promOuterW, d.earPhon,
                           d.balanceSlope, d.balanceSat, d.balanceTiltDbOct, d.balanceTauS, d.balanceDeadzone, d.earMix,
                           d.balanceAudRefDb, d.earMaxGainDb, d.biasDb, d.pinkSlope, d.pinkDeadzone, d.pinkTauS,
                           d.pinkTauCycles, d.emptyDb, d.emptyFadeDb, d.loudPowS, d.biasSplit, d.pinkTiltDbOct, d.pinkHfKneeHz, d.pinkHfExtraDbOct,
                           d.pinkLowCutHz, d.pinkLowCutDbOct, d.pinkTolExtraDb, d.percSmileDb, d.percLo, d.percHi, 0.0 };
    std::copy(v, v + 41, t);
}

int ws_render(const float* inL, const float* inR, int n, double fs,
              float recover, float tame, float bias, float brighten, int reference,
              const double* t, int nt, float* outL, float* outR) {
    wavesurfer::Tuning u;
    double v[41]; ws_default_tuning(v);
    for (int i = 0; i < std::min(nt, 41); ++i) v[i] = t[i];
    u.recoverSlope = (float) v[0]; u.tameSlope = (float) v[1]; u.tameDeadzone = (float) v[2]; u.maxGainDb = (float) v[3];
    u.spreadUpDb = v[4]; u.spreadDownDb = v[5]; u.envCycles = v[6]; u.envMaxS = v[7]; u.gainSmoothS = v[8];
    u.lowGainCycles = v[9]; u.splRefDb = (float) v[10]; u.bandSide = (float) v[11]; u.promOuterW = (float) v[12]; u.earPhon = v[13];
    u.balanceSlope = (float) v[14]; u.balanceSat = (float) v[15]; u.balanceTiltDbOct = (float) v[16]; u.balanceTauS = v[17];
    u.balanceDeadzone = (float) v[18]; u.earMix = (float) v[19]; u.balanceAudRefDb = (float) v[20]; u.earMaxGainDb = (float) v[21];
    u.biasDb = (float) v[22]; u.pinkSlope = (float) v[23]; u.pinkDeadzone = (float) v[24]; u.pinkTauS = v[25];
    u.pinkTauCycles = v[26]; u.emptyDb = (float) v[27]; u.emptyFadeDb = (float) v[28]; u.loudPowS = v[29]; u.biasSplit = (float) v[30];
    u.pinkTiltDbOct = (float) v[31]; u.pinkHfKneeHz = (float) v[32]; u.pinkHfExtraDbOct = (float) v[33]; u.pinkLowCutHz = (float) v[34];
    u.pinkLowCutDbOct = (float) v[35]; u.pinkTolExtraDb = (float) v[36]; u.percSmileDb = (float) v[37]; u.percLo = (float) v[38];
    u.percHi = (float) v[39];
    auto e = std::make_unique<wavesurfer::WaveSurferEngine>();
    e->setTuning(u);
    e->prepare(fs, 1024);
    wavesurfer::Params p; p.recover = recover; p.tame = tame; p.bias = bias; p.brighten = brighten;
    p.reference = (wavesurfer::Reference) reference; p.gainMatch = true;
    e->setParameters(p);
    std::copy(inL, inL + n, outL); std::copy(inR, inR + n, outR);
    for (int i = 0; i < n; i += 1024) {
        float* ch[2] = { outL + i, outR + i };
        e->process(ch, 2, std::min(1024, n - i));
    }
    return 0;
}

double ws_perc_flux(const float* inL, const float* inR, int n, double fs) {
    wavesurfer::Tuning u; u.percSmileDb = 1.0f;
    auto e = std::make_unique<wavesurfer::WaveSurferEngine>(); e->setTuning(u); e->prepare(fs, 1024);
    wavesurfer::Params p; p.recover = 0.5f; p.tame = 0.5f; p.reference = wavesurfer::Reference::Pink; e->setParameters(p);
    std::vector<float> L(inL, inL + n), R(inR, inR + n); double acc = 0; int cnt = 0;
    for (int i = 0; i < n; i += 1024) { float* ch[2] = { L.data() + i, R.data() + i }; e->process(ch, 2, std::min(1024, n - i));
        if (i > n / 3) { acc += e->getSnapshot().percFlux.load(); ++cnt; } }
    return cnt ? acc / cnt : 0.0;
}
}
