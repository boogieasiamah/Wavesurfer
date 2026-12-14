# WaveSurfer — progress

## v1.4.1 (2026-12-13): Load Ref checked end to end and fixed; brand is now Hamilton Research Labs
- Brand: Quantum Research Audio -> Hamilton Research Labs (DAW manufacturer name, footer, installers, README, release
  notes). Bundle ID, manufacturer code (Qrau) and the Windows AppId stay, so saved sessions open and installers upgrade.
- User presets now live in .../Hamilton Research Labs/WaveSurfer; 1.4.0 presets are copied over once (old folder kept).
New test WaveSurferRefTrackTest (in-process, CI on macOS + Windows; REF_SONG_DIR=<wavs> adds a real-song table).
- Bug: MP3 references failed on Windows ("Can't read this file type"): JUCE's MP3 decoder was off
  (JUCE_USE_MP3AUDIOFORMAT=0; macOS read MP3 through CoreAudio). Now on. MP3/M4A fixtures in Tests/data.
- Bug: a finished analysis whose result was still queued could re-install the reference after Clear (or after a newer
  load). Each load/clear now has a generation number; late results are dropped.
- Bug: after a failed load, the error text stayed after the next good load, and the display hid the reference that was
  still active. A failed load now keeps the previous reference, shows its name, and says "Still using <name>".
- Ref Track empty-region rule now matches Pink (judged against the music, fade 6 dB; lesson 42). Bass stem matched to a
  pop master: lift of its empty top 3.1 -> 2.7 dB (a spill from the legitimate 2-8 kHz lift); mixes unchanged.
- Measured: WAV/AIFF/FLAC/OGG at 44.1-96 kHz, 32-bit float, mono and 6-channel files give the same target within
  0.2-0.4 dB, MP3 1.25 dB (to 12 kHz). Session restore at another rate 0.02 dB. 4-minute file analysed in 0.7 s.
  Bad files (3 s, 16 kHz, silent, garbage, missing, text) fail with a message and keep the active reference.
- Matching on real songs (12 inputs x 3 references, Recover/Tame 100 %): balance error vs the reference drops from
  1.8-7.2 dB to 0.9-2.5 dB on every mix; a song as its own reference gets at most 1.3-1.8 dB of EQ (30 s excerpt vs
  whole-song average). A bass stem can't become a mix (10-13 -> 7-9 dB), as intended.

## v1.4.0 (2026-12-13): Pink target, presets; Pink, Bias and empty-region protection tuned on 12 dry files
### Pink mode target (chosen by ear by the user from A/B/C renders: "keep all 3")
- Commercial-average target: -2 dB/oct vs pink around 1 kHz [published, Pestana et al.: number-one singles fall ~5 dB/oct
  100 Hz-4 kHz], -2 dB/oct extra above 4 kHz [estimate], low cut below 60 Hz at 12 dB/oct [published corner, estimate slope].
- Tolerance band: deadzone +3 dB toward 25 Hz and 16 kHz, where masters vary most (iZotope-style ranges) [estimate].
- Percussion-aware target: onset flux (dB per 10 ms, ~4 s average) maps 0.8 -> 1.6 onto -2 -> +2 dB of bass/air
  ("smile" below 250 Hz / above 2.5 kHz) [Elowsson & Friberg direction; thresholds fitted to the 12 dry files: Jazz 0.83,
  PopRock 0.94, RnB 1.04, drum bus 1.73, electronic drums 2.38].
- Empty protection judges emptiness against pink (the music), not the target: with the darker target a bass stem's empty
  top looked like content and got +6.5 dB. Now 0.0 dB on all 12 files. Scoring (robustness.py) uses the same fixed rule.
- Finished masters already sit near the target (Jazz/RnB 3.0-3.1 dB rms vs 5.5-6.5 vs pink), so Pink barely touches them;
  bright mixes lose 2-3 dB of air. Bass stem loudness at Pink 100 %: -3.1 -> -1.8 dB.
- Ear unchanged: Gullfoss 0.42 / 0.82 / 2.47 / 2.78 dB. DSP 94/94 (T15: pure pink stays flat with the target off; pink
  noise goes toward the target with a low cut; T21 Pink Bias checked against pure pink).
### Presets
- PresetManager (Source/PresetManager.*): 29 factory presets in 8 categories (Init, Mix Bus, Mastering, Vocals, Drums,
  Bass, Instruments, Creative) [starting points by ear]. User presets are XML (.wspreset), one folder per category:
  macOS ~/Library/Audio/Presets/Quantum Research Audio/WaveSurfer, Windows %APPDATA%/Quantum Research Audio/WaveSurfer/Presets
  (renamed to Hamilton Research Labs in 1.4.1).
- Presets store every parameter except Bypass, Delta and Boost (listening level). The current preset name is saved with
  the session; "*" marks changes since it was loaded.
- GUI: preset strip under the header (prev / name menu / next / Save / Save As; delete and folder in the menu). Display
  320 -> 284 px tall; window size unchanged.
- Factory presets are also host programs (setCurrentProgram from any thread applies on the message thread; re-selecting
  the current program is ignored so a host can't overwrite a restored session).
- Tests: WaveSurferPresetTest 740/740 (in-process), HostTest H7 (programs via a real VST3 host, restore + re-select),
  editor stress steps presets under load, plugin stress 548/548. Zero warnings with JUCE's warning flags.
- Not screenshot-checked: the popup menu and the Save/Delete dialogs (JUCE AlertWindow needs a display).
### Earlier in 1.4 (robustness)
Data: 12 dry files from the user (7 mixes, 2 drum buses, 2 drum stems, 1 bass stem; 44.1/48/96 kHz). No reference
renders, so these are robustness fits with fixed scoring rules (Tools/fit/robustness.py), not fits to Gullfoss.
Held out: Jazz, PopRock, electronic drums, bass stem. Ear's Gullfoss-fitted values unchanged (match within 0.05 dB).
- Pink strength 0.7 -> 1.3: delivers 0.94 / 0.82 of its 70 % spec at 50 / 100 % (was ~0.57); held out 0.81-0.89 at 50 %.
  Pink time constant 1.5 -> 3 s (same delivery, less wobble).
- Empty regions: fade 12 -> 6 dB. Ear lifted a bass stem's empty top by 2.8 dB (relative to the music); now 0.7 dB.
- Loudness match uses power-averaged levels (0.4 s): dB-domain levels under-read spiky hats/kicks (lesson 18).
  Pink 100 %: loudness error 1.53 -> 0.93 dB rms; electronic drums +3.8 -> +0.5 dB. Bass stem at Pink 100 %: -3.1 dB.
- Bias redesigned: thresholds shifted a near-uniform lift/cut that the loudness match cancelled (curve moved 0.2-1.1 dB
  over the whole Bias range). Now +-100 % scales Recover x1.75/x0.25 and Tame the other way ([design], untrained:
  no Gullfoss Bias renders): curve moves 0.7-3.0 dB rms. Ref Track keeps the old Bias.
- Gullfoss match (Ear): 0.42 / 0.82 / 2.47 / 2.78 dB (unchanged). Tests: DSP 93/93 (T21 Bias + empty top), ASan clean.
- Note: Pink at 100 % on sub-heavy material now cuts the sub hard; perceived loudness holds, LUFS reads lower.

## v1.3.0 (2026-12-13): Recover/Tame trained on Gullfoss renders
Data: the Gullfoss demo renders the user supplied. Usable pairs: acoustic guitar dry / 15-15 / 30-30 (MP3, aligned),
orchestral dry (bypassed part of the switch file, MP3, 1058-sample offset) / 100-100 / 200-200 (WAV, 0.5-14 s).
The Jam Band file and the Bias render have no dry pair. Training on guitar 30/30 + orch 100/100, held out 15/15 + 200/200.
- Tools/fit: `wavesurfer::Tuning` (all character constants), libwsfit (renders through the engine), gullfoss_fit.py
  (Gullfoss's moving EQ = out/in in 1/3-octave bands, 0.25 s; Powell fit). Self-test: hidden tuning 1.52 -> 0.34 dB.
- Finding: Gullfoss's long-term curve ~ k x (pink - input) + small tilt, R2 0.96-0.98; k = 0.05 / 0.11 / 0.31 / 0.50
  at 15 / 30 / 100 / 200 %. Training only the old masking-law constants: 15-25 % better, most constants pinned.
- Ear mode now = tonal pull toward pink (-0.95 dB/oct tilt), k = 0.47 x Recover/Tame, 0.5 s, 0.5 dB deadzone, 15 dB
  limit, audibility gate at 100 dB ref; masking law weight 0 (every weight > 0 matched Gullfoss worse).
- Curve error vs Gullfoss (dB rms): guitar 15/15 0.71 -> 0.42, 30/30 1.38 -> 0.82, orch 100/100 3.84 -> 2.45,
  orch 200/200 5.71 -> 2.73. Long-term curves within 0.4-1.7 dB. No more +3 to +5 dB boost at 45 Hz.
- Not matched: Gullfoss's curve moves ~2.4 dB on the orchestral passage, ours ~0.5-0.9 dB; part of that is MP3 codec
  noise in the dry reference. Bias untrained (no dry pair). Pink and Ref Track unchanged.
- CPU 0.8 % @48 kHz (was 1.0 %; masking law skipped). Tests: DSP 87/87 (T20 added), ASan/UBSan clean.

## v1.2.0 (2026-11-13): no more low-mid build-up, Ref Track matching, GUI CPU fixed
Measured with Tests/LowEndProbe (noise shapes, synthetic song, vocal over room boom), Tests/SpikeProbe and
`WaveSurferSnapshot --paint-bench`.
- **Muddy low-mid shift fixed.** Loudness make-up was K-weighted (BS.1770 counts 50 Hz almost like 1 kHz): when Tame
  cut the kick, the make-up lifted 150-400 Hz by 1.2 dB. Make-up now follows equal loudness at 80 phon:
  150-400 Hz +0.2 dB (new regression test T18 fails the old engine at +1.23 dB). LUFS may read up to ~1 dB lower
  when a lot of sub is cut; perceived loudness holds within 0.1 dB (T11, independent 1/6-octave meter).
- **Bells now deliver the curve.** The 16 bells were fitted by pairing + one overlap factor and delivered only ~half
  the gain above 5 kHz and in the lows. Least-squares fit (precomputed 16x32 matrix): error vs requested curve
  roughly halved (tilt 2.5 -> 1.2 dB, shelves 5.2 -> 2.6 dB at band centres). Same CPU.
- Adaptive gains below 400 Hz move no faster than ~60 cycles of the band (follow the bass line, not each kick):
  low-end gain swing on a kick+bass song 5.0 -> 2.1 dB p-p. Amount/Boost/limits keep their 40 ms response.
- **Ref Track mode** (Ear | Pink | Ref): load a song (WAV/AIFF/FLAC/MP3/Ogg; M4A on Mac); a separate engine analyses its
  long-term band balance on a worker thread with the same filter bank and pink calibration; Track mode steers toward
  it (slope 1.0, 0.5 dB deadzone). Saved in the session (name + curve), re-mapped on sample-rate change. Balance error
  vs a reference 5.1 -> 1.8 dB at Recover/Tame 100% (T19). Right-click LOAD REF to clear.
- Output safety clamp at +24 dBFS (QRA rule 1.5) - exposed once the lows were delivered in full (+24.2 dBFS case).
- **GUI CPU spike fixed.** The display redrew gradients, glow strokes on 240 points and the window background 30x/s:
  6.5 ms/frame (20 % of a core) at 1x, 25 ms (77 %) on Retina. Now cached static layers, buffered background,
  cached knob bodies (the blurred shadow), cheaper glow, and no repaint when nothing moved: 0.56 ms / 2.3 ms
  (2 % / 7 %); full-window redraw 57 -> 5 ms. Pixel diff vs before: 0.07 % of pixels, max 42/255 at glow edges.
  The audio engine itself is flat: worst block <= 1.6x median at fixed block sizes.
- Tests: DSP 81/81 (ASan/UBSan clean), QRA stress 548/548, host 14/14, Ref Track round trip (in-process), zero warnings.
- Comparison pack + Tests/compare_renders.py ready for Gullfoss / Smooth Operator renders (none published).

## v1.1.1 (2026-11-11): rebuilt on the Flux 512 setup — macOS 10.13+ and Windows
- JUCE 9 master -> **JUCE 8.0.10** (FetchContent), the release Flux 512 runs on the same High Sierra Mac.
- New Windows build: VST3 + Standalone x64, static MSVC runtime, Inno Setup installer.
- Added the QRA generic extreme-parameter test from Flux 512 (548/548 pass locally; heaviest case 4% of real time).
- CI now also checks every required import of the Intel binary against the macOS 10.13 SDK.
  First run flagged kIOMainPortDefault and os_workgroup_join/leave/max_parallel_threads (macOS 11/12 only).
  They are dead symbol-table entries left after LTO: no bind or lazy-bind fixup refers to them, so dyld never
  resolves them. Flux 512 v0.2.3 (works on 10.13) has the same four. The check now counts only bound symbols.
- Local (Linux, JUCE 8): DSP 73/73, QRA stress 548/548, host 14/14, zero warnings. Awaiting test on the 10.13 Mac.

## Issue (2026-11-11): v1.0/v1.1 crashed in REAPER on macOS 10.13 (VST3 and AU)
- Not reproducible on macOS 15: REAPER 7.83 loads both formats, opens windows, renders, no crash (CI job `reaper`).
- Ruled out: missing system symbols (all 590 imports exist in the 10.13 SDK), AVX/SSE4.2 code (SSE4.1 only),
  Metal path (off by default), HarfBuzz/CoreText version branches (compile-time, classic path on 10.13).
- Waiting on the macOS crash report from the High Sierra machine.

## v1.1 (2026-11-10)
Researched how Gullfoss' Recover/Tame behave (manual + reviews) and closed the gaps.
- Recover/Tame 0–200% (old values load unchanged; 30–50% is the gentle zone).
- Reference switch: **Ear (ISO 226)** or **Pink Noise** (long-term balance, power-averaged, analytically calibrated,
  doesn't fill intentionally empty regions like a high-passed sub).
- Bias now moves the Recover/Tame split (matters even with only Recover). Brighten does nothing alone, tilts the
  split by frequency, and drives a Darker/Brighter meter. Recover/Tame activity meter added.
- Boost = listening level on the ISO 226 contours (±50 dB, global); old output gain moved to new **Output**.
- Loudness match on by default, predictive and K-weighted (within 0.4 dB in tests).
- Optional 20 ms lookahead, latency reported to the host; bypass and Amount 0 are bit-exact with it on.
- Tests: 73/73 DSP checks (ASan/UBSan clean), host test 14/14, editor stress 5/5, zero warnings.
- Bugs the new tests caught: dB-averaging bias (pink read 3–5 dB low in the lows), lookahead bypass off by float
  rounding, loudness prediction overshoot (1.3–1.7 dB), Brighten too weak (0.09 Bark range, now −0.20…+0.52 Bark).
- CPU unchanged: ~0.6% of one core at 48 kHz with everything on.

## v1.0 (2026-11-10)
Built from the SpectralUnmasker header: kept its structure, fixed its bugs, added the missing pieces, renamed it WaveSurfer.

### Fixes to the original code
- Kalman: Q is now solved from a time constant, so the time constant is identical at every rate.
  The old 0.16 ms (44.1k) vs 0.11 ms (96k) became a frequency-dependent 15–250 ms, run at control rate on dB levels.
- SmoothedValues: snap to the live value on the first block (no fade-in from 0).
- Low > High limits are swapped instead of producing nonsense.
- `fs` is set in prepare. Parameter pointers are cached.
- NaN/inf input → 0, input clamp at +60 dBFS, denormal input → 0, filter-state health check with auto-reset.
- ScopedNoDenormals in processBlock.
- Clipper and fastTanh kept unchanged (verified correct: C1 knee, monotonic, ceiling 1.0).

### Added
- Gains-to-audio stage: 16-bell TPT cascade with overlap compensation; coefficients updated at control rate.
- ISO 226 (70 phon) weighting, Terhardt threshold gating (no noise-floor lifting), two-pass Bark spreading.
- Gain match, Delta, click-free Bypass (host-linked), Safety Clip toggle, mono support, 0.1 s tail.
- Lock-free GUI snapshot (atomics); meters accumulate peaks until the GUI reads them.
- UI: 1060x664 canvas, scalable with a locked aspect ratio, embedded Inter font.

### QC results (Linux x86-64 cloud VM, JUCE 9.0 @ d60b7a7)
- Stress test: 42/42 pass. Sanitizer (ASan+UBSan) clean.
- Bugs found and fixed by the tests: 1e30 hit rang for seconds (14 dB off after 2 s);
  Tame too weak on a narrow resonance; denormal input 39x slower.
- Host test on the built VST3: 12/12 pass (state error 3e-8, mono OK, editor lifecycle OK).
- Editor stress: 5/5 real windows under audio + automation load.
- CPU (stereo, block 512, all bells active, single core): 0.61% @44.1k, 0.63% @48k, 1.04% @96k, 1.87% @192k.
  Worst block ≤ 1.04x average (no spikes).
- Bit-exact null at default settings and at Amount 0. Output is bit-identical for block sizes 1…8192.

### macOS CI (GitHub Actions, macos-15, 2026-11-10)
- Universal (arm64 + x86_64) VST3/AU/Standalone built against JUCE d60b7a7, x86_64 slice min macOS 10.13.
- Same stress test 42/42, VST3 host test 12/12, `auval -strict`: AU VALIDATION SUCCEEDED.
- Release v1.0.0 published by CI: WaveSurfer-1.0.0-macOS.pkg + .zip (ad-hoc signed, not notarised).

### Not yet verified
- Runtime on a real High Sierra machine and in DAWs (Logic, Ableton, Reaper...).
- Real-mix listening and tuning of the gain-law constants (RECOVER_SLOPE, TAME_SLOPE, TAME_DEADZONE).
- Side-only (L = −R) material: detection uses Mid, so pure side content is left untouched (by design, for now).
