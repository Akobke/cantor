# Testing

## Strategy
| Layer | What | Where |
|---|---|---|
| Unit / DSP | Pitch accuracy, segmentation, note ops, undo, PSOLA accuracy, formants, transitions, identity | `tests/*Tests.cpp` → `cantor_tests` (ctest) |
| Plugin integration | Processor driven headless with a fake playhead: transfer → analyse → playback → edit → undo → state round trip | `tests/qa_*.cpp` (QA-owned) |
| Real-vocal benchmark | Identity SNR, pitch-shift accuracy, speed on real recordings | `cantor_cli bench <dir>` |
| DAW | Manual checklist below | — |
| Editor interaction | Mouse/key events on the real editor; PNGs with `CANTOR_UI_SNAPSHOTS=<dir>` (and `CANTOR_UI_VOCAL=<file>`) | `tests/EditorUiTests.cpp` |

CI: `.github/workflows/build.yml` builds and tests on macOS (universal) and Windows on every push to `main`; the plugins are attached to each run.

Run: `cmake --build build && ctest --test-dir build -j8 --output-on-failure` (~30 s; the integration
suite is split into sixteen shards, each with a private takes folder: tests never touch the user's takes). AU check: `auval -v aufx Cnt1 Hapy`.

Audit guards (Sprint 8): `tests/QualityTests.cpp` (tone purity, top end, noise, rate conversion, analysis files) and
`qa_audit` (stereo, clicks, offline renders, failed saves, Transfer, projects on other computers, closing, idle cost).
CI also runs pluginval (strictness 8) on both platforms, `auval` on macOS, and weekly or on demand (`sanitizers` input) the
audit suites built with AddressSanitizer + UBSan and with ThreadSanitizer; locally: `cmake -B build-asan "-DCANTOR_SANITIZE=address;undefined"`.

## Synthetic signals (`tests/Signals.h`)
Additive harmonic "voice" following any f0 curve with a fixed vowel-like spectral envelope
(formants ~700/1220/2600 Hz), noise, and measurements (SNR, RMS, max step, cepstral envelope).
Synthetic signals give exact ground truth; they are necessary but not sufficient.

## Real-vocal corpus (BL-017)
Licensed Splice samples on the dev machine, used **in place** (never committed):
`~/Music/Ableton/User Library/Samples/Splice/*vocal*.wav` (~99 files: male/female, dry/wet,
chops, harmonies). Most are "wet" (reverb): reverb tails keep the original pitch and inflate
measured shift error. TODO: add dry, permissively-licensed recordings (breathy, falsetto,
low male, fast runs) to a `test-audio/` folder (git-ignored) and list them here.

`tools/bench.sh <folder> [tests/corpus.txt]` measures many files in parallel (14-file corpus: a few
seconds; all ~96: 30 s). Columns: `jumps` = leaps > 5 st between neighbouring frames; `id-dB` =
unedited render vs source; `grain` = the same with a 0.0002-cent shift, so it exercises PSOLA
(`id-dB` does not: unedited phrases are copied); `±12/±5 c` = median over notes ≥ 100 ms of
|re-detected centre − target| in cents; `hole±` = 10 ms windows lost at ±12 st; `x-rt` = realtime
factor of the whole bench. Vocoders, choirs and chopped stacks are not monophonic and can fail.

## Quality bars
| Metric | Bar | Latest result |
|---|---|---|
| f0 gross error (synthetic 80–800 Hz, 44.1/48/96 k) | < 2 % | 0 % |
| f0 median error (synthetic) | < 5 cents | pass |
| Identity render | ≥ 60 dB synthetic; ≥ 40 dB real | ≥ 152 dB on all 96 (Sprint 1: 10 of 12; breathy 39 dB, speech 37.5 dB) |
| Shift accuracy synthetic ±1…12 st | ±5 cents | pass |
| Shift accuracy real (wet) vocals | ≤ 10 cents median | medians over 96 files: +12 2.9, +5 3.0, −5 4.0, −12 8.4. Over the bar on the corpus: speech (up to 27), rap (up to 23), one wet ad-lib at −12 (30) |
| Formant envelope distance after +5 st | < 0.5 × resampling baseline | pass |
| Max sample step after shift | ≤ 1.5 × source × pitch ratio | pass |

## DAW compatibility checklist (manual, per release)
Hosts: Ableton Live 12 (installed, no ARA), later Reaper, Logic (AU/ARA), Studio One, Cubase.
1. Plugin scans and loads (VST3, AU).
2. Transfer: arm, play a vocal clip, stop → notes appear; playback replaces the clip audio
   inside the take, passes audio through outside it.
3. Drag a note ±n semitones → audible pitch change at the same timeline position.
4. Save, close, reopen project → notes and edits restored, audio identical.
5. Change buffer size during playback → no clicks/dropouts.
6. Loop/jump during transfer → take ends cleanly (documented limitation).

Timing (Sprint 3): `cantor_tests` (TimingTests.cpp) and QA's `qa_timing` (core + plugin + UI, ~12 s). Real-vocal timing checks run only with `CANTOR_QA_VOCALS="a.wav;b.wav"` and write no files.

## CI cost policy (2026-12-21, after the private repo ran out of Actions minutes)
- Before every push to main: `tools/test_local.sh` (full build + all CTest groups on macOS, ~2 min tests).
- Push to main: macOS and Windows build and run every test (public repo: free). Docs-only pushes skip CI.
- Weekly (Monday 06:00 UTC) and on demand (Actions > Build > Run workflow): macOS tests too.
- ccache/sccache keep JUCE compiled between runs; the four QA apps link `cantor_plugin_testable`
  (JUCE + plug-in sources compiled once) instead of compiling them four times.
- Push in batches (end of a story / sprint), not after every small fix.
