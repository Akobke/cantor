# Product Requirements

## Objective
A music producer can replace Melodyne for monophonic vocal editing and get comparable
results. Done means parity, not an MVP. Each requirement below is a backlog epic
(`docs/BACKLOG.md`); nothing is dropped unless the user descopes it.

## Requirement areas → epics
| Area | Epic | Summary |
|---|---|---|
| 2.1 Analysis & note detection | E1 | Accurate f0, note segmentation, onsets/offsets, vibrato/drift detection, breathy/falsetto/low register, reanalysis. |
| 2.2 Note visualisation & editing | E2 | Piano roll, select/multi-select, drag, resize, split, merge, delete, zoom/scroll, snap, context menus, undo/redo. |
| 2.3 Pitch correction | E3 | Manual + automatic correction, pitch centre, drift, modulation, scales (chromatic/major/minor/custom), strength. |
| 2.4 Transitions & expression | E4 | Transition time/shape, portamento, pitch curve drawing, vibrato depth/rate/removal. |
| 2.5 Formants | E5 | Formant-preserving shift (default), formant shift per note. |
| 2.6 Timing & duration | E6 | Move/resize in time, stretch/compress, quantise with strength, grid, transient preservation. |
| 2.7 Audio quality & rendering | E7 | Artifact-free PSOLA, phase continuity, offline render = preview. |
| 2.8 Workflow | E8 | State save/restore, presets, automation, transport sync, transfer, ARA2, long files. |
| 2.9 Advanced | E9 | Polyphony, multitrack, scale detection, chord analysis — after monophonic is excellent. |
| 13.1 Visualisation | E10 | Waveform (mono/stereo) under notes, bars/beats ruler, regions, Note/Waveform/Pitch/Spectrogram views on one model. |
| 13.2 Advanced note editing | E11 (+E2, E4) | Insert, duplicate, copy/paste, separation, inspector, descriptive history, custom shortcuts. |
| 13.3 Vocal-specific | E12 (+E3–E5) | Sibilants, breaths, consonants, attacks/releases, note level/fades/levelling, portamento, correction amounts. |
| 13.4 Algorithms | E13 | Polyphonic, percussive and complex material; algorithm selection; notes inside chords. |
| 13.5 Musical intelligence | E14 | Key/scale/tempo detection, temperaments, chord track, quantisation incl. reference tracks. |
| 13.6 Multitrack | E15 | Several tracks in one editor, cross-track correction, harmony editing (needs ARA2 or shared state). |
| 13.7 Sound design | E16 | Harmonic display, overtone and timbre editing, formant shifting — separate from the vocal engine. |
| 13.8 Hum-to-MIDI Studio | E17 | Signature feature: hum/sing/whistle → editable MIDI, live and offline, three interpretation modes. |
| 13.9 Workflow | E18 (+E8) | Recovery, formats, export, MIDI import/export, interchange. |
| 13.10 Compatibility | E19 | VST3, AU, Standalone, ARA2, AAX feasibility; tested compatibility matrix, nothing claimed untested. |
| 13.11 UX | E20 | Resizable high-DPI UI, themes, tooltips, toolbars, snapping, performance monitor. |
| 14 Differentiation | E21 | Optional, offline-first assistance and creative tools, each with measurable user value. |

Feature-level status: `docs/FEATURE_PARITY.md` (statuses per §15; Verified only after QA).

## MVP (Milestones 1–4) acceptance
1. Loads in Ableton Live 12 as VST3 and runs as Standalone.
2. A real vocal can be transferred (host) or imported (file) and analysed without blocking audio.
3. Notes and the pitch curve are displayed; notes can be selected, moved in pitch, split,
   merged, deleted; undo/redo works.
4. Pitch edits change the actual audio: re-detected pitch of an edited note is within
   ±5 cents of the target, unedited audio is reproduced near-transparently, no clicks.
5. Edits persist when the DAW project is saved and reopened.

## Quality bars (measured in `tests/` and `cantor_cli`)
- f0 gross error rate < 2 % on synthetic voiced material 70–1000 Hz; < 5 % on real vocals.
- Pitch-shift accuracy ±5 cents (median over a note) for shifts within ±12 semitones.
- Unedited passthrough: ≥ 25 dB SNR vs source (PSOLA identity) — ≥ 40 dB met (BL-072); old milestone numbers M1–M4 refer to the MVP only.
- Formant preservation: spectral envelope distance after ±5 st shift below threshold (TESTING.md).
- No discontinuities: max sample-to-sample step of output ≤ that of source × 1.5.

## Roadmap (expanded scope, §13–15)
Ordered so each milestone is usable on its own; later milestones depend on earlier ones.
| Milestone | Goal | Epics | Exit criterion |
|---|---|---|---|
| M5 Monophonic parity | Every everyday vocal edit the reference offers | E2–E8 open items, E11, E12 | Parity rows for §2, 13.2, 13.3 Verified or explicitly Deferred |
| M6 Professional shell | Looks and works like a pro tool in several hosts | E10, E18, E19 (VST3/AU/Standalone), E20 | Waveform + bars/beats, export, resizable UI, compatibility matrix with ≥ 3 hosts tested |
| M7 Hum-to-MIDI v1 | Differentiator: vocal/hum → MIDI, then live capture | E17 (BL-340–348, 350, 352) | Offline export first, then live capture ≤ 30 ms display latency, measured note accuracy |
| M8 Musical intelligence | Key/scale/tempo aware correction, suggestions | E14, E21 (440, 441, 445) | Key detection accuracy on corpus, quantise tests, suggestions opt-in |
| M9 ARA2 + multitrack | Several tracks, no transfer | BL-070, E15 | ARA2 tested in ≥ 2 hosts, multitrack editing in sync |
| M10 Advanced | Polyphonic, percussive, spectral, creative | E13, E16, rest of E17/E21, AAX | Each research spike decides go / no-go |

Innovation rules (§14): AI features are optional; the correction engine works fully offline; a
feature enters a sprint only with a measurable user-value criterion in its story.
