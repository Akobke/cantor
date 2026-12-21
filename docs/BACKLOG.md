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
| BL-024 | Note resize/move in time UI | P1 | M | done (with BL-061, QA qa_timing) | 060 |
| BL-025 | Context menus, marquee selection, keyboard shortcuts | P2 | M | todo | 021 |
| BL-026 | Snap modes (chromatic / scale / off) | P1 | S | done | 031 |

## E3 Pitch correction
| ID | Story | Pri | Size | Status | Deps |
|---|---|---|---|---|---|
| BL-030 | Pitch centre correction per note (to nearest semitone, strength %) | P0 | M | done | 041 |
| BL-031 | Scales: chromatic, major, minor, custom; key selection | P1 | M | done | 030 |
| BL-032 | Drift correction (strength %) | P1 | M | done (QA qa_audio_quality) | 014 |
| BL-033 | Modulation (vibrato) scaling 0–200 % | P1 | M | done (QA qa_audio_quality) | 014 |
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
| BL-047 | Export rendered WAV (Export... > Audio (WAV)...: render identical to playback, 24-bit, 32f if it would clip, atomic write) | P1 | S | done (Sprint 7) | 041 |
| BL-362 | Export Audio timeline position: BWF bext TimeReference, or an option to pad from song start like the MIDI export | P3 | S | todo | 047 |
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
| BL-102 | Rough speech/rap loses syllables (spoken 7.0 → 3.2 s, Party_At 8.1 → 5.1 s covered). Partly fixed by D-011 (spoken 17 → 24 %, Party At 27 → 37 % voiced) | P2 | M | todo | 012 |
| BL-103 | Octave-low after a leap in reverb; wide slow vibrato splits; ±100 cents at 80 Hz loses voicing | P2 | M | todo | 012 |
| BL-104 | Isolated 10 ms silent windows at −12 st in 14 of 96 files | P3 | S | todo | 078 |
| BL-106 | One integration test failed once with 16 shards on 8 cores; message lost, never reproduced. Make fixed time windows in tests depend on engine state | P3 | S | todo | 002 |
| BL-105 | Load button file dialog has no automated test; rate change during Transfer untested | P3 | S | todo | 077 |
| BL-110 | Detection leftovers (D-011 QA): a 50 ms scoop 2.8 st above its word can end in no note (join limit at a steep boundary); a loud whisper 10 dB below the voice can become a stray note; a rough slide flips between 1 and 2 notes with sample alignment | P3 | S | todo | D-011 |
| BL-111 | Voiced breath fragments outside any note take the neighbouring note's shift; melody clipped ×10 gives one note an octave high (pre-existing) | P3 | S | todo | D-011 |

## E9 Advanced (after monophonic parity)
BL-090 licensing review (JUCE) → BL-470. Superseded by the epics below: BL-091 scale detection → BL-281,
BL-092 multitrack → E15, BL-093 polyphonic detection → BL-262, BL-094 chord analysis → BL-283,
BL-095 restoration tools → BL-250.

---
# Expanded scope (PRD §13–15)
Long-term scope, tracked here, **not** in immediate implementation. Order of work is by milestone
(see `docs/PRD.md` Roadmap): M5 monophonic parity → M6 professional shell → M7 Hum-to-MIDI v1 →
M8 musical intelligence → M9 ARA2 + multitrack → M10 polyphonic, spectral, AI. Every story needs a
measurable acceptance test before it enters a sprint. Feature-level status lives in
`docs/FEATURE_PARITY.md`.

## E10 Visualisation (§13.1) — M6
| ID | Story | Pri | Size | Status | Deps |
|---|---|---|---|---|---|
| BL-200 | Waveform layer under the notes: multi-resolution peak cache, shared time axis with the note editor | P1 | M | todo | 020 |
| BL-201 | Waveform opacity, amplitude scale, layer visibility (waveform / notes / pitch curve) | P2 | S | todo | 200 |
| BL-202 | Stereo: keep channels, show L/R lanes or mono sum; analysis on the sum (pitch editing stays mono) | P2 | M | todo | 200 |
| BL-203 | Independent horizontal/vertical zoom with keyboard + trackpad; zoom to selection | P1 | S | todo | 020 |
| BL-204 | Ruler with bars/beats from host tempo and time signature, alongside seconds | P1 | M | todo | 062 |
| BL-205 | Loop and selection regions (time range), synced to host loop where the host exposes it | P2 | M | todo | 204 |
| BL-206 | View modes on one model: Note, Waveform, Pitch Analysis (raw f0 + confidence) | P2 | M | todo | 200 |
| BL-207 | Spectrogram view (STFT, log-frequency, cached off the audio thread) | P2 | M | todo | 206 |
| BL-208 | Harmonic/overtone overlay on the spectrogram (from f0 track) | P3 | M | todo | 207 |
| BL-209 | Selection highlighting and multiple editing overlays (e.g. formant, level lanes) | P2 | M | todo | 206 |

## E11 Advanced note editing (§13.2) — M5
| ID | Story | Pri | Size | Status | Deps |
|---|---|---|---|---|---|
| BL-220 | Note insertion (draw a note over unvoiced/unnoted audio, pitch from analysis or drawn) | P2 | M | todo | 022 |
| BL-221 | Duplicate, copy and paste notes (pitch/expression parameters; time paste needs E6) | P2 | M | todo | 061 |
| BL-222 | Note separation editing: move the boundary between touching notes | P1 | S | todo | 061 |
| BL-223 | Descriptive undo history ("Shift 3 notes +2 st") with a history list | P2 | S | todo | 023 |
| BL-224 | Note inspector: start, length, pitch, cents, drift, vibrato rate/depth, level, formant; editable fields | P1 | M | todo | 014 |
| BL-225 | Custom keyboard shortcut map (persisted per user) | P3 | S | todo | 025 |
| (BL-025, 042, 043 cover context menus/marquee/shortcuts, transitions and freehand curves) | | | | | |

## E12 Vocal-specific processing (§13.3) — M5
| ID | Story | Pri | Size | Status | Deps |
|---|---|---|---|---|---|
| BL-240 | Classify unvoiced regions: sibilant, plosive/consonant, breath, silence (extends BL-015) | P1 | M | todo | 015 |
| BL-241 | Sibilant and breath level editing (per region gain, de-ess style, never pitch-shifted) | P1 | M | todo | 240 |
| BL-242 | Note level (gain) and fades in/out per note, click-free | P1 | M | todo | 041 |
| BL-243 | Note levelling: compress note-to-note loudness with a strength control | P2 | S | todo | 242 |
| BL-244 | Attack/release detection and editing (attack length, release tail) | P2 | M | todo | 013 |
| BL-245 | Portamento/transition detection and control (keep/straighten, with BL-042) | P2 | M | todo | 042 |
| BL-246 | Correction amount for every macro (pitch, drift, vibrato, timing) with "preserve natural" defaults | P1 | S | todo | 034 |
| BL-250 | Performance cleanup: remove clicks, mouth noises, unwanted breaths (with E21 suggestions) | P3 | L | todo | 240 |

## E13 Audio algorithms (§13.4) — M10
| ID | Story | Pri | Size | Status | Deps |
|---|---|---|---|---|---|
| BL-260 | Research: algorithm families (melodic, polyphonic sustained/decaying, percussive, complex), state of the art, licensing | P3 | M | todo | — |
| BL-261 | Material classifier + manual algorithm selection; monophonic remains default for vocals | P3 | M | todo | 260 |
| BL-262 | Polyphonic note detection (multi-f0) on sustained material | P3 | L | todo | 260 |
| BL-263 | Per-note editing inside chords (source separation by harmonic masks) | P3 | L | todo | 262 |
| BL-264 | Percussive/inharmonic mode: timing and level editing without pitch | P3 | M | todo | 261 |

## E14 Musical intelligence (§13.5) — M8
| ID | Story | Pri | Size | Status | Deps |
|---|---|---|---|---|---|
| BL-280 | Key detection from the take's notes (pitch-class profile), user can override | P1 | M | todo | 031 |
| BL-281 | Scale detection incl. modes; suggests scale for snapping | P2 | S | todo | 280 |
| BL-282 | Custom temperaments and alternative tunings (cents tables, A4 reference, Scala .scl import) | P2 | M | todo | 031 |
| BL-283 | Chord recognition from a reference (MIDI or audio) and a chord track view | P3 | L | todo | 280 |
| BL-284 | Tempo detection/mapping from host; quantise to tempo map (extends BL-062) | P1 | M | todo | 062 |
| BL-285 | Reference-track quantisation (align timing to another track or MIDI) | P2 | L | todo | 284,300 |
| BL-286 | Tempo manipulation of the take (global stretch) | P3 | M | todo | 060 |
| BL-287 | Controls over automatic interpretation (which notes, how strong, preview before apply) | P1 | S | todo | 280 |

## E15 Multitrack (§13.6) — M9
| ID | Story | Pri | Size | Status | Deps |
|---|---|---|---|---|---|
| BL-300 | Multiple tracks in one editor: via ARA2 (BL-070) or instance-to-instance sharing; design spike first | P2 | L | todo | 070 |
| BL-301 | Show and edit notes of several tracks together, colour per track; group, mute, solo | P2 | L | todo | 300 |
| BL-302 | Multitrack pitch and timing correction, cross-track quantisation, reference alignment | P3 | L | todo | 301,285 |
| BL-303 | Harmony editing: lock harmonies to a lead (timing), track-level and global processing | P3 | L | todo | 302 |

## E16 Sound design (§13.7) — M10
| ID | Story | Pri | Size | Status | Deps |
|---|---|---|---|---|---|
| BL-320 | Research: harmonic-plus-noise model for per-overtone editing (feasibility, quality bar) | P3 | M | todo | 207 |
| BL-321 | Per-note formant shift (BL-051) exposed as a timbre tool, plus global tone/formant controls | P2 | M | todo | 051 |
| BL-322 | Harmonic balance (odd/even, tilt) and individual overtone gain where feasible | P3 | L | todo | 320 |

## E17 Hum-to-MIDI Studio (§13.8, signature feature) — M7
| ID | Story | Pri | Size | Status | Deps |
|---|---|---|---|---|---|
| BL-340 | Vocal-to-MIDI export from the analysed take: notes, velocity from level, pitch bend from the curve; Standard MIDI File | P1 | M | done | 011 |
| BL-341 | MIDI drag-and-drop from the editor into the DAW (temp .mid file) | P1 | S | review (needs a manual drag check in Live) | 340 |
| BL-342 | Interpretation modes: Faithful (raw), Musical (key + tempo quantise with strength); Creative later | P1 | M | done | 340,280,284 |
| BL-343 | MIDI preview: built-in simple synth audition; option to send MIDI out to an instrument | P2 | M | done | 340 |
| BL-344 | Live capture: mic/track input, low-latency (≤ 30 ms) f0 + streaming segmentation, live pitch display | P1 | L | done | 010 |
| BL-345 | Input sensitivity, monitoring, record/playback of takes; multiple takes per session | P1 | M | todo | 344,048 |
| BL-346 | Melody interpretation: onset/offset, legato/staccato, vibrato, bends, slides, confidence; reject or fix false notes | P1 | M | todo | 344 |
| BL-347 | Edit MIDI before export (reuses note editor), tempo/time-signature preserved | P2 | M | todo | 340 |
| BL-348 | Hum-to-Bass preset (octave mapping into E1-G3, no bends, blips dropped, legato) | P2 | S | done (Sprint 6) | 346 |
| BL-358 | Whistle-to-MIDI: "Voice / Whistle" source (350-4200 Hz for whistles), take analysed again on change, live view too, saved with project | P2 | S | done (Sprint 6) | 348 |
| BL-360 | Whistle resynthesis: shifts of -7 st or more sound at the old pitch/octave (TD-PSOLA grains stop overlapping on a near-sine; envelope = the tone); 3-7 st add buzz. Resample without formant preservation or longer grains for whistles (qa_whistle_defects) | P2 | M | todo | 358 |
| BL-361 | Whistle voicing: breath within ~7 dB of the tone drops whole notes (confidence ~0.85 but marked unvoiced); tune the whistle voicing thresholds | P3 | S | todo | 358 |
| BL-359 | Whistle: optional octave-down MIDI preset (whistles sound C6-C7; many leads want C4-C5) | P3 | S | todo | 358 |
| BL-349 | Rhythm-to-MIDI (beatbox/taps → drum notes) | P3 | M | todo | 264 |
| BL-350 | Multi-take MIDI: compare takes, pick or merge best notes (with BL-445) | P2 | M | todo | 345 |
| BL-351 | Creative mode: melodic variations, harmonies, chord suggestions from the melody | P3 | L | todo | 342,283 |
| BL-352 | Standalone Hum-to-MIDI app mode (mic input, export) | P2 | M | todo | 344 |
| BL-353 | Bend range choice for MIDI export (2 / 12 / 24 st): with 2 st, 0.4–5.7 % of bends on the corpus clip at scoops/slides wider than 2 st (QA design note) | P2 | S | done | 340 |
| BL-354 | Re-arm Transfer within ~33 ms of the host stopping loses the earlier recording (FIFO reset at arm before the worker drained it); the new recording is kept whole since Sprint 5. Keep both by draining the ended recording up to the arm boundary (QA S5, repro `qa_live defect`) | P3 | M | done | 344 |
| BL-355 | Sample-rate change during a Transfer recording keeps only part of it, labelled at the new rate, and the live view stays at the old rate (hosts normally stop first; QA S5) | P3 | S | todo | 344 |
| BL-356 | Live view: octave jumps inside a speech note draw solid far from the note box (box at the median); draw frames > 6 st from the note faint (QA S5, cosmetic) | P3 | S | todo | 344 |
| BL-357 | Closing/removing the plug-in within seconds of a Transfer stop while the worker is busy: ~TakeEngine stops the thread without running the pending finish, so that recording is not written to disk (QA S5, pre-existing) | P3 | S | todo | 344 |

## E18 Professional workflow (§13.9) — M6
| ID | Story | Pri | Size | Status | Deps |
|---|---|---|---|---|---|
| BL-380 | Session recovery: autosave edit state next to the take; recover after a crash | P2 | M | todo | 046 |
| BL-381 | Audio formats: import WAV/AIFF/FLAC/MP3 (decode), export WAV/AIFF 16/24/32f | P1 | S | todo | 047 |
| BL-382 | High-quality offline render/export identical to playback (extends BL-047) | P1 | S | todo | 047 |
| BL-383 | MIDI import as pitch targets (snap notes to a MIDI melody) | P2 | M | todo | 340 |
| BL-384 | Sample-accurate host positioning audit across hosts (with BL-073) | P1 | S | todo | 073 |
| BL-385 | Project interchange: export/import edits as a document (JSON) for other instances | P3 | M | todo | 046 |
| (BL-074 presets/automation, BL-047 export, BL-048 multiple takes cover the rest) | | | | | |

## E19 Formats and compatibility (§13.10) — M6/M9
| ID | Story | Pri | Size | Status | Deps |
|---|---|---|---|---|---|
| BL-400 | Compatibility matrix doc: format × host × OS, tested/untested; nothing claimed untested (with BL-073) | P1 | S | todo | 073 |
| BL-401 | AU validation (auval) and test in Logic | P1 | S | todo | 400 |
| BL-402 | Windows VST3 tested in a host (Live, Reaper) — CI builds only so far | P1 | S | todo | 400 |
| BL-403 | Standalone app: audio device setup, file import/export, Hum-to-MIDI | P2 | M | todo | 352 |
| BL-404 | AAX feasibility (PACE signing, Avid developer agreement, cost) | P3 | S | todo | 090 |

## E20 User experience (§13.11) — M6
| ID | Story | Pri | Size | Status | Deps |
|---|---|---|---|---|---|
| BL-420 | Resizable editor with saved size; high-DPI vector drawing | P1 | S | todo | 020 |
| BL-421 | Dark and light themes | P3 | S | todo | 420 |
| BL-422 | Tooltips on every control; clear error messages (load, render, transfer failures) | P1 | S | todo | — |
| BL-423 | Toolbar with tools (select, pitch, time, draw), customisable layout | P2 | M | todo | 025 |
| BL-424 | Configurable snapping (pitch, time grid, strength) | P2 | S | todo | 062 |
| BL-425 | Performance monitor (render queue, CPU, analysis progress) | P3 | S | todo | 070r |

## E21 Differentiation and AI (§14) — M7–M10
Rules: optional, offline core keeps working without it, measurable user value per story.
| ID | Story | Pri | Size | Status | Deps |
|---|---|---|---|---|---|
| BL-440 | Correction suggestions: flag off-pitch, unsteady or late notes with one-click fixes (local, no cloud) | P2 | M | todo | 280,284 |
| BL-441 | Automatic harmony generation (diatonic 3rds/6ths in key, rendered from the lead) | P2 | L | todo | 280,321 |
| BL-442 | Intelligent performance cleanup (breaths, clicks, noise between phrases) | P3 | M | todo | 250 |
| BL-443 | Melody-to-instrument workflow (hum → MIDI → instrument → arrangement) | P3 | M | todo | 343 |
| BL-444 | Creative melody interpretation (see BL-351) | P3 | L | todo | 351 |
| BL-445 | Multi-take comparison: align takes, score pitch/timing, comp the best | P2 | L | todo | 048 |
| BL-470 | Licensing review: JUCE licence, third-party code/models, commercial distribution | P1 | S | todo | — |
