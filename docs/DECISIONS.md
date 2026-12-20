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
