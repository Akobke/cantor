# Backlog

Status: `todo` · `sprint` · `review` (built, awaiting QA) · `done` (QA-verified + PM-accepted) · `blocked`.
Priority: P0 (MVP critical) … P3. Size: S/M/L.

## E0 Foundation
| ID | Story | Pri | Size | Status | Deps |
|---|---|---|---|---|---|
| BL-001 | CMake project: core lib, JUCE plugin (VST3/AU/Standalone), tests, CLI | P0 | M | done | — |
| BL-002 | Test runner + synthetic signal generators + CTest | P0 | S | done | 001 |
| BL-003 | Plugin passthrough + state versioning | P0 | S | done | 001 |

## E1 Analysis
| ID | Story | Pri | Size | Status | Deps |
|---|---|---|---|---|---|
| BL-010 | YIN f0 detector with confidence + RMS | P0 | M | done | 002 |
| BL-011 | Note segmentation (voiced regions, split at stable pitch change) | P0 | M | done | 010 |
| BL-012 | pYIN/HMM smoothing to kill octave errors; breath/fricatives detected as notes (QA D7: 28 false notes on breathy file, octave errors on speech) | P0 | M | done | 010 |
| BL-013 | Onset detection from energy/spectral flux for repeated same-pitch notes | P1 | M | done | 011 |
| BL-014 | Vibrato & drift detection per note (rate, depth, drift curve) | P1 | M | done | 011 |
| BL-015 | Sibilant/breath classification (unvoiced region types) | P2 | M | todo | 010 |
| BL-016 | Analysis caching next to take WAV | P2 | S | todo | 040 |
| BL-017 | Real-vocal test corpus + accuracy benchmark | P0 | M | sprint | 010 |

## E2 Note editing UI
| ID | Story | Pri | Size | Status | Deps |
|---|---|---|---|---|---|
| BL-020 | Piano roll: notes + pitch curve + keyboard, zoom/scroll | P0 | M | done | 011 |
| BL-021 | Select / multi-select / drag pitch (semitone snap, Alt = fine) | P0 | M | done | 020 |
| BL-022 | Split, merge, delete (mute) notes | P0 | M | done | 021 |
| BL-023 | Undo/redo (snapshot) | P0 | S | done | 021 |
| BL-024 | Note resize/move in time UI | P1 | M | todo | 060 |
| BL-025 | Context menus, marquee selection, keyboard shortcuts | P2 | M | todo | 021 |
| BL-026 | Snap modes (chromatic / scale / off) | P1 | S | done | 031 |

## E3 Pitch correction
| ID | Story | Pri | Size | Status | Deps |
|---|---|---|---|---|---|
| BL-030 | Pitch centre correction per note (to nearest semitone, strength %) | P0 | M | done | 041 |
| BL-031 | Scales: chromatic, major, minor, custom; key selection | P1 | M | done | 030 |
| BL-032 | Drift correction (strength %) | P1 | M | todo | 014 |
| BL-033 | Modulation (vibrato) scaling 0–200 % | P1 | M | todo | 014 |
| BL-034 | Automatic correction macro over selection | P1 | S | todo | 030,032 |

## E4 Transitions & expression
| ID | Story | Pri | Size | Status | Deps |
|---|---|---|---|---|---|
| BL-040s | Note-boundary pitch transitions (smooth ramp between shifted notes) | P0 | S | done | 041 |
| BL-042 | Transition time/shape editing | P1 | M | todo | 040s |
| BL-043 | Freehand pitch-curve drawing | P2 | L | todo | 041 |
| BL-044 | Vibrato rate editing | P2 | M | todo | 033 |

## E5 Formants
| ID | Story | Pri | Size | Status | Deps |
|---|---|---|---|---|---|
| BL-050 | Formant-preserving shift (PSOLA default) + test | P0 | S | done | 041 |
| BL-051 | Per-note formant shift (grain resampling) | P1 | M | todo | 050 |

## E6 Timing
| ID | Story | Pri | Size | Status | Deps |
|---|---|---|---|---|---|
| BL-060 | TimeMap in resynth (stretch/compress per note) | P1 | L | done | 041 |
| BL-061 | Note move in time with neighbour stretching | P1 | L | done | 060 |
| BL-062 | Quantise to grid with strength, host tempo | P1 | M | todo | 061 |

## E7 Audio engine
| ID | Story | Pri | Size | Status | Deps |
|---|---|---|---|---|---|
| BL-041 | Pitch marks + TD-PSOLA resynthesis with per-sample target f0 | P0 | L | done | 010 |
| BL-070r | Background render worker + lock-free publish + playback at host position | P0 | M | done | 041 |
| BL-071 | Incremental (dirty-range) re-render for long files | P1 | M | done | 070r |
| BL-072 | Passthrough SNR ≥ 40 dB; grain window/mark refinement | P1 | M | done | 041 |

## E8 Workflow / host
| ID | Story | Pri | Size | Status | Deps |
|---|---|---|---|---|---|
| BL-040 | Transfer (capture host input aligned to timeline) | P0 | M | done | 003 |
| BL-045 | File import (drag-drop / Load) | P0 | S | done | 041 |
| BL-046 | Persist take WAV + edits in plugin state | P0 | M | done | 040 |
| BL-047 | Export rendered WAV | P1 | S | todo | 041 |
| BL-048 | Multiple takes per instance (append transfers) | P1 | M | todo | 040 |
| BL-070 | ARA2 integration (JUCE ARA wrapper) — needs ARA SDK, ARA-capable DAW for testing | P1 | L | todo | 070r |
| BL-073 | DAW compatibility matrix (Live, Reaper, Logic, Studio One, Cubase) | P1 | M | todo | 046 |
| BL-075 | Cancellable analysis/render so plugin removal never force-kills the worker (QA D9) | P2 | S | todo | 070r |
| BL-076 | Lossless double precision for note state; host without timeInSamples (QA D10) | P3 | S | todo | 046 |
| BL-078 | Deep pitch-down (≤ −12 st) leaves short silent windows on speech | P2 | M | done | 041 |
| BL-079 | Edit made during a rate conversion may be overwritten by converted notes (QA, by review) | P3 | S | done | 046 |
| BL-077 | Visual/manual UI verification of piano roll in Standalone (Live 12 → BL-073) | P0 | S | done | 020 |
| BL-074 | Presets / automatable global params (e.g. dry/wet, correction macros) | P2 | M | todo | 030 |
| BL-100 | Suspected clicks in OS_VV6_105 at −7 st (1.44, 10.58, 15.15 s); listen first | P1 | S | done | 072 |
| BL-108 | "Fuzz" on downward shifts: user hears it from −3 st (ladder test). Caused by breath noise inside sung notes (clean synthetic voice is fine); 5 fixes tried without success, see SPRINT.md Sprint 3. Parked by the user: large downward shifts are rare for them | P2 | M | todo | 041 |
| BL-109 | Opened timing gaps are digital silence: on wet or noisy vocals the noise floor/reverb drops out with a 5 ms fade. Fill with the gap's own room tone (QA P3) | P3 | S | todo | 061 |
| BL-101 | Tremolo ≥ 10 dB splits one note; repeats more than 24 dB down are missed | P2 | M | todo | 013 |
| BL-102 | Rough speech/rap loses syllables (spoken 7.0 → 3.2 s, Party_At 8.1 → 5.1 s covered) | P2 | M | todo | 012 |
| BL-103 | Octave-low after a leap in reverb; wide slow vibrato splits; ±100 cents at 80 Hz loses voicing | P2 | M | todo | 012 |
| BL-104 | Isolated 10 ms silent windows at −12 st in 14 of 96 files | P3 | S | todo | 078 |
| BL-106 | One integration test failed once with 16 shards on 8 cores; message lost, never reproduced. Make fixed time windows in tests depend on engine state | P3 | S | todo | 002 |
| BL-105 | Load button file dialog has no automated test; rate change during Transfer untested | P3 | S | todo | 077 |
| BL-110 | Detection leftovers (D-011 QA): a 50 ms scoop 2.8 st above its word can end in no note (join limit at a steep boundary); a loud whisper 10 dB below the voice can become a stray note; a rough slide flips between 1 and 2 notes with sample alignment | P3 | S | todo | D-011 |
| BL-111 | Voiced breath fragments outside any note take the neighbouring note's shift; melody clipped ×10 gives one note an octave high (pre-existing) | P3 | S | todo | D-011 |

## E9 Advanced (after monophonic parity)
BL-090 licensing review (JUCE), BL-091 scale detection, BL-092 multitrack, BL-093 polyphonic detection, BL-094 chord analysis, BL-095 restoration tools.
