#include "dsp/WaveSurferDSP.h"
#include <cstdio>
#include <vector>
int main(int argc, char** argv) {
    FILE* f = std::fopen(argv[1], "rb"); std::vector<float> il; float v;
    while (std::fread(&v, 4, 1, f) == 1) il.push_back(v); std::fclose(f);
    const int n = (int) il.size() / 2; std::vector<float> L(n), R(n);
    for (int i = 0; i < n; ++i) { L[i] = il[2 * i]; R[i] = il[2 * i + 1]; }
    const float amt = (float) std::atof(argv[2]);
    wavesurfer::WaveSurferEngine e; e.prepare(44100, 1024); wavesurfer::Params p; p.recover = amt; p.tame = amt; e.setParameters(p);
    double gsum[32] = {0}, rsum[32] = {0}, lv[32] = {0}; int cnt = 0;
    for (int i = 0; i < n; i += 1024) { float* ch[2] = {L.data() + i, R.data() + i}; e.process(ch, 2, std::min(1024, n - i));
        if (i > 44100) { for (int b = 0; b < 32; ++b) { gsum[b] += e.getBandGainDb(b); rsum[b] += e.responseDb(e.getBandFreq(b)); lv[b] += e.getSnapshot().bandLevelDb[(size_t) b].load(); } ++cnt; } }
    std::printf(" band     Hz   level   gainCmd  applied\n");
    for (int b = 0; b < 32; ++b) std::printf("  %2d %7.0f  %6.1f  %+6.2f  %+6.2f\n", b, e.getBandFreq(b), lv[b] / cnt, gsum[b] / cnt, rsum[b] / cnt);
}
