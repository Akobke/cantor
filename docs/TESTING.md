# Testing

## Strategy
| Layer | What | Where |
|---|---|---|
| Unit / DSP | Pitch accuracy, segmentation, note ops, undo, PSOLA accuracy, formants, transitions, identity | `tests/*Tests.cpp` → `cantor_tests` (ctest) |
| Plugin integration | Processor driven headless with a fake playhead: transfer → analyse → playback → edit → undo → state round trip | `tests/qa_*.cpp` (QA-owned) |
| Real-vocal benchmark | Identity SNR, pitch-shift accuracy, speed on real recordings | `cantor_cli bench <dir>` |
| DAW | Manual checklist below | — |

Run: `cmake --build build && ctest --test-dir build --output-on-failure`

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

`cantor_cli bench` columns: `id-SNR` = unedited render vs source (dB); `+3st err` / `-5st err`
= median over notes ≥100 ms of |re-detected centre − target| in cents; `x-rt` = realtime
factor of the whole bench (analysis + 3 renders + 2 re-analyses).

## Quality bars
| Metric | Bar | Sprint 1 result |
|---|---|---|
| f0 gross error (synthetic 80–800 Hz, 44.1/48/96 k) | < 2 % | 0 % |
| f0 median error (synthetic) | < 5 cents | pass |
| Identity render | ≥ 60 dB synthetic; ≥ 40 dB real | ~152 dB (bit-exact) on 6 real vocals |
| Shift accuracy synthetic ±1…12 st | ±5 cents | pass |
| Shift accuracy real (wet) vocals | ≤ 10 cents median | 1.9–8.6 cents |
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
