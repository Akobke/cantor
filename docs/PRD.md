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
- Unedited passthrough: ≥ 25 dB SNR vs source (PSOLA identity) — target ≥ 40 dB by M7.
- Formant preservation: spectral envelope distance after ±5 st shift below threshold (TESTING.md).
- No discontinuities: max sample-to-sample step of output ≤ that of source × 1.5.
