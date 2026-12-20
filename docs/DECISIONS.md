# Decisions

## D-001 JUCE 8 + CMake + Ninja
Matches the author's existing plugins (FreeQ, MAW), gives VST3/AU/Standalone from one
target and has an ARA2 wrapper for later. Alternative: raw VST3 SDK (more work, no GUI).
JUCE licence (AGPLv3 / commercial) must be resolved before commercial release — tracked
as BL-090.

## D-002 Pure-C++ core, JUCE only in the plugin layer
DSP/model must be testable headless, fast to build, and shareable by a future ARA
document controller and the offline CLI. Cost: a small amount of glue in the plugin.

## D-003 TD-PSOLA resynthesis (pitch-synchronous OLA) for monophonic voice
Alternatives: phase vocoder (smears transients, needs separate formant correction,
"phasey" on voice), WORLD/vocoder resynthesis (good formant control but buzzy without
care; BSD licence acceptable — reconsidered for formant shift in M6), Rubber Band
(GPL/commercial; not per-note/per-sample controllable), Signalsmith Stretch (MIT; good
general stretcher, polyphonic-oriented). PSOLA preserves formants naturally, handles
per-sample pitch targets and time maps, and is cheap. Its risk is pitch-mark quality —
mitigated by YIN-guided epoch picking and tests that re-detect pitch after shifting.

## D-004 YIN pitch detection first
Established, simple, accurate for monophonic voice. pYIN-style HMM smoothing is the
planned upgrade (BL-012) to reduce octave errors on breathy/noisy material.

## D-005 Transfer workflow before ARA2
Ableton Live (the author's DAW) has no ARA support, and a transfer workflow works in every
host. The core is ARA-ready (D-002). ARA2 is Milestone 7 (BL-070).

## D-006 Snapshot undo
Edit history stores full copies of the note list (notes are small: a 4-minute vocal is
~500 notes × <100 bytes). Simpler and more robust than inverse commands.

## D-007 Viterbi path over YIN dips (replaces frame-wise picking, updates D-004)
Every dip of the normalised difference is a candidate; the path trades aperiodicity against
octave jumps and voicing changes. Simpler than full pYIN (no threshold distribution) and
removed all octave jumps on the corpus. The long-period cost only ranks candidates within a
frame: applied to voicing as well, it made low voices unvoiced.

## D-008 Notes need a clear pitch
A note whose clearest 10 % of frames stays below 0.9 confidence (0.8 under 250 Hz) is breath or
noise: it is removed and its audio passes through. The limit is lower for low notes because
breath resonates in the vocal tract above ~250 Hz. Softer notes of ≥ 100 ms are kept too when their
pitch is smooth: 80 % of frame-to-frame steps within 13 cents of the average step over ±4 frames
(the average follows glides and vibrato; breath jitters around it). Cost: some rough speech/rap syllables get no note.

## D-009 Unedited phrases are copied, edits re-render one phrase
A voiced stretch without pitch change is copied from the source. Changes are re-rendered between
unvoiced gaps (≥ 60 ms), where pitch-synchronous grains have no history to carry over.

## D-010 Timing edits: per-note output times and a piecewise-linear time map
A note keeps where it was sung (`start`/`end`, source samples) and gains where it sounds
(`outStart`/`outEnd`, unset = unmoved). The time map is anchored at every note boundary and at
both ends of the take, so the take keeps its length. Inside a note time stretches evenly. The
gaps between notes (breaths, consonants, silence) absorb moves. Neighbours are pushed, never
pulled: moving or stretching into a neighbour squeezes it; moving away opens a gap and leaves it
alone. A gap that shrinks is squeezed; a gap that grows is not stretched (that held the end of
the earlier word, user report): its first half plays after the earlier note and its second half
before the later one, at normal speed, with silence (5 ms fades) in between. Every note keeps
≥ 20 ms.
Rendering stays TD-PSOLA. Grains are placed in output time and read from the mapped source
time, so voiced audio keeps its pitch period (no pitch change from stretching) and unvoiced
audio is copied in 5 ms grains. A stretched voiced stretch is re-synthesised; a moved but
unstretched note copies as before. Any timing change re-renders the whole take (≈ 2000×
realtime, so a 3-minute take takes < 0.1 s); pitch edits under unchanged timing stay
incremental (D-009).
Rejected: moving audio as a block with crossfades (clicks at every edge, and no stretch);
a phase vocoder (smears transients and formants, and the core is pitch-synchronous anyway).
