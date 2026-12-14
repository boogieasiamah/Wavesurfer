# WaveSurfer — project guide

Perceptual spectral unmasking EQ (Gullfoss-style). JUCE 8.0.10 (same as Flux 512), C++17, CMake.
Targets: macOS 10.13+ universal (VST3/AU/Standalone) and Windows x64 (VST3/Standalone). The QRA rules in the
Flux 512 repo's CLAUDE.md apply here too.
Brand: Hamilton Research Labs (HRL), formerly Quantum Research Audio (QRA) - the shared "QRA rules" and test names
keep their names. Free/research release. Keep BUNDLE_ID, manufacturer code Qrau and the Windows AppId: hosts and
installers identify the plugin by them.

## Architecture (keep it this way)
- `Source/dsp/WaveSurferDSP.h` is JUCE-free and header-only, so it can be stress-tested without JUCE.
- Audio rate: 32 TPT band-passes on Mid (analysis only, never summed) + 16 TPT bells per channel.
- Control rate (~1.5 kHz, N = fs/1500 samples): Kalman (dB), ISO 226 weighting, two-pass
  spreading (O(N)), gain law, bell coefficients, gain match.
- Audio is processed in chunks aligned to control blocks, so output is bit-identical at any host block size.
- Three references: Ear (tonal pull toward pink with a -0.95 dB/oct tilt, 0.5 s, k = 0.47 x Recover/Tame, [fitted] to
  Gullfoss renders; the band-local ISO 226 + Bark masking law is still in the code but weighted 0), Pink (long-term balance vs pink, slow, power-averaged) and
  Ref Track (same law as Pink, target = a loaded song analysed by a separate engine instance; curve saved in state).
- Zero latency by default; optional 20 ms lookahead (delay line always runs; latency reported via AsyncUpdater).
  Dry is taken after the delay, so delta and bypass stay aligned.
- Loudness match is predictive: band power x equal loudness at 80 phon x exact bell response at band centres.
- Bells are fitted to the 32-band curve by least squares (matrix precomputed in prepare), not by pairing.
- Presets: `Source/PresetManager.*` (factory list in code, user XML files per category folder), `Source/ui/PresetBar.h`.
  Presets never store Bypass, Delta or Boost. Factory presets double as host programs.

## Quality protocol (run before every release)
1. `WaveSurferStressTest` (93 checks): all 256 parameter corners x 6 signals x modes, NaN/inf/1e30 injection,
   22.05k–384k x block sizes 1–8192, automation torture, nulls, denormals, 60 s long run, CPU.
2. `WaveSurferHostTest` on the built VST3: random extreme automation, state round trip, mono, editor lifecycle,
   lookahead latency reported to the host.
3. `WaveSurferSnapshot --editor-stress`: real windows opened/closed under audio + automation load.
4. Sanitizer build of the stress test: `g++ -std=c++17 -O1 -g -fsanitize=address,undefined -ISource Tests/StressTest.cpp`.
5. Zero warnings under `juce_recommended_warning_flags`.
6. CI also runs REAPER 7.83 on macOS 15: loads VST3 + AU, extreme parameters, opens windows, renders.
8. `WaveSurferPluginStress`: the QRA generic extreme-parameter test from Flux 512 (548 cases), on macOS and Windows.
11. `WaveSurferPresetTest`: factory/user presets, modified marker, session round trip, host programs (in-process).
12. `WaveSurferRefTrackTest`: Load Ref end to end (formats incl. MP3/M4A, rates, bad files, session, clear, matching).

7. GitHub has no macOS 10.13 runner: check imports against the 10.13 SDK exports, and test on the real High Sierra Mac.

10. Robustness on dry material: `Tools/fit/robustness.py report` (dry files in $DRY_DIR): delivery, empty lift,
    wobble, loudness. Keep the scoring rules fixed (CONTENT_DB, EMPTY_DB, spec) so a fit can't move them.
9. Character changes: re-run `Tools/fit/gullfoss_fit.py report` (needs the Gullfoss renders in $GF_DIR, not in the repo)
   and don't ship a tuning that is worse on the held-out pairs or that pins constants at their bounds.

## Lessons learned (apply to future plugins)
1. A scalar Kalman with fixed Q/R is just a one-pole. Set Q from a time constant: K = 1 − e^(−1/(τ·rate)), Q = K²R/(1−K).
   Scaling Q by 1/fs is wrong (K ∝ √Q), so τ drifts by √(rate ratio).
2. Envelopes must be slower than the band's period (τ ≥ ~4/fc). Otherwise the gains follow the waveform and distort.
3. Clamp garbage input in the engine (here ±1000 = +60 dBFS). A single 1e30 sample made resonant filters ring for seconds.
4. Flush denormal inputs inside the engine (DAZ). Without FTZ, denormal input cost 39x CPU; don't rely only on the host's ScopedNoDenormals.
5. For a bit-exact null at Amount 0, keep DC blockers and clippers out of the audio path, snap smoothed gains to exact 0,
   and skip filters whose gain is exactly 0 dB.
6. juce::SmoothedValue::reset() doesn't set the current value. Snap current = target on the first block after prepare.
7. Shared or cloud machines produce fake CPU spikes. Measure per-block time as the minimum over several repeats.
8. Narrow resonances get diluted by band smoothing and bell pairing. For cuts, weight toward the deeper band of the pair,
   and de-weight the leaky ±1 neighbours when measuring prominence.
9. JUCE CMake doesn't generate JuceHeader.h unless asked. Include modules directly (`<juce_audio_utils/juce_audio_utils.h>`).
10. Headless Linux JUCE builds need JUCE_USE_XRANDR/XINERAMA/XRENDER/XCURSOR/XINPUT=0 and JUCE_ALSA/JACK=0.
11. VST3 hosts deliver parameter changes on the next process() call. Tests must process a block before reading state.
12. Bus layouts can only change while the plugin is inactive (releaseResources first).
13. Use the exact digital bell response for the GUI curve: w = tan(πf/fs)/tan(πfc/fs), H = (1−w²+jkA²w)/(1−w²+jkw).
    Verified against the simulated filter to 0.004 dB.
14. Xcode 27 drops deployment targets below macOS 12. Keep an older Xcode for High Sierra builds.
15. pkgbuild --analyze doesn't always write BundleIsRelocatable. Delete then Add it (bool false), or the installer
    may "relocate" a plugin into some other copy on the user's disk.
16. In packaging scripts, make output paths absolute before any `cd`. A relative zip path silently went to a temp dir.
17. Let CI publish releases (GITHUB_TOKEN inside Actions); keep the version in CMakeLists.txt as the single source.
18. Never average noisy band levels in dB: E[log] < log E, so low bands (few cycles per window) read 3-5 dB low.
    Smooth in power first, then convert. Calibrate each band's pink-noise reading analytically.
19. "x + 1*(dry - x)" is not exactly dry in float. Select the dry/wet endpoint directly when a crossfade sits at 0 or 1.
20. Predicting loudness from the *target* curve overshot by 1.3-1.7 dB. Use the filters' exact response at the band centres.
21. A linear tilt cancels out of any "band vs neighbours" measure. To make a tilt control audible, tilt the decision
    thresholds per frequency as well as the input.
22. Name the new behaviour, not the old knob: when a parameter changes meaning (Boost), add a new one (Output) for the old job.
23. "Passes on macOS 15" says nothing about High Sierra. Check the x86_64 slice's imports against the 10.13 SDK .tbd
    exports, keep it free of AVX/SSE4.2 (Apple's default x86_64 CPU is Penryn: SSE4.1), and test on the real machine.
24. REAPER on a fresh CI machine stops at "You have not selected an audio device" - click No via osascript.
25. Use the JUCE release that is proven on the oldest target machine (8.0.10, as Flux 512), not JUCE master.
    WaveSurfer 1.0/1.1 on JUCE 9 master passed every CI check but crashed in REAPER on the user's macOS 10.13 Mac.
26. JUCE 8 vs 9 API: AudioPluginFormatManager::addFormat takes a raw pointer in 8; createEditorAndMakeActive is 9-only
    (use createEditorIfNeeded). JUCE 8's juceaide needs X11 extension headers on Linux even with JUCE_USE_X*=0:
    use stub headers via CPATH.
27. Check imports from the dyld bind/lazy-bind tables, not `nm -u`. After LTO, Apple's linker leaves undefined
    symbol-table entries that no fixup uses (JUCE 8: kIOMainPortDefault, os_workgroup_*); dyld never looks them up.
    Validate the checker on a known-good binary (Flux 512 on 10.13) and on an empty SDK (must fail).
28. Don't match loudness with K-weighting inside a tonal processor. BS.1770 counts 50 Hz almost like 1 kHz, so cutting
    the kick made the broadband make-up lift 150-400 Hz (+1.2 dB, "muddy"). Match equal loudness at mixing level.
29. Verify what the filters deliver, not what the law asks for. Pairing 32 bands onto 16 bells with one overlap factor
    delivered half the gain above 5 kHz (bilinear cramping) and in the lows. Least-squares fit the bells.
30. When a fix makes the EQ deliver more low end, re-measure the low-end gain swing: full delivery turned a 2.5 dB
    kick-rate wobble into 5 dB. Slow the adaptive part in the bass (>= ~60 cycles), never the user's knobs (Amount).
31. "CPU spikes at 1.5 %" usually isn't the DSP. Profile per block (min of repeats) AND time a GUI frame. A 30 fps
    display with gradients and 9 px rounded-join strokes cost 77 % of a core on Retina. Cache static layers, buffer
    the background, cache blurred shadows, skip frames when nothing moved.
32. JUCE: setBufferedToImage on a non-opaque child's parent, or every child repaint re-runs the parent's gradients.
    `Component` already has a member called `flags` - don't name a local that (-Wshadow).
33. A hosted VST3's getStateInformation is the host wrapper's XML, not the plugin's own state. Test plugin-private
    state (e.g. a reference curve) in-process.
34. Measure the reference before modelling it. Gullfoss's long-term curve is ~k x the input's deviation from pink
    (R2 0.96-0.98 on its demo renders). The band-local masking law we built from the manual made the match worse at
    every weight; training its constants alone only pinned them at their bounds.
35. When a fit pins most constants at bounds, the structure is wrong, not the numbers. Add the missing term, refit,
    and map the structural choices (speed, mix weight) on a grid instead of trusting one optimiser run.
36. Hold out pairs (here 15/15 and 200/200) and prefer the safer value when it costs ~0.1 dB (40 ms smoothing,
    audibility gate on, 15 dB limit) - the fitted extremes were not needed.
37. Lossy references inflate measured movement: an MP3 dry against a WAV render adds codec noise to the curve.
    Don't chase the residual movement it creates.
38. Score against fixed definitions. A fit that may change the thing it's scored by cheats: Pink "improved" by lowering
    its own strength (delivery was relative to it) and by redefining which bands count as empty.
39. A bad metric can look like a dead control. "Boost share" was exactly 0.50 because boosts and cuts always balance
    after removing the mean; measure what moves relative to the music instead.
40. Under a loudness match, a uniform threshold shift is mostly cancelled. Bias did almost nothing for that reason;
    scaling the Recover and Tame sides changes the curve's shape, which survives the match.
41. Measure stems, not only mixes. Only the bass stem showed the empty-region lift and the loudness-match error.
42. Judge "empty" against the music, not against the target. A darker Pink target made a bass stem's empty top look
    like content (it was only -18 dB vs the target) and it got +6.5 dB.
43. A good target leaves finished masters nearly alone: Jazz/RnB masters sat 3 dB rms from the commercial target vs
    6.5 dB from pink. Check that before trusting a target.
44. Host programs: hosts call setCurrentProgram(current) after restoring a session, and VST3 may call it from the audio
    thread. Ignore re-selecting the current program; apply other changes on the message thread (AsyncUpdater).
45. Presets must not store monitoring or listening-level controls (Bypass, Delta, Boost), or a preset change surprises
    the user.
46. JUCE AlertWindow crashes when there is no display (getParentMonitorArea). Don't open dialogs in headless tools.
47. JUCE's MP3 reader is off by default (JUCE_USE_MP3AUDIOFORMAT=0). macOS still reads MP3 through CoreAudio, so
    "MP3 works" on the Mac says nothing about Windows. Test every advertised format on every platform.
48. Background jobs that post results with callAsync need a generation number: cancel + join doesn't stop a result
    that was already queued, so a Clear could be undone by a late message.
