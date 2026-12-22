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

## D-011 Missed words: loud rough voice counts, rough slides join their word
Fast slides into a word and rough attacks measure as aperiodic, so YIN's single voicing threshold
(0.3) left them unvoiced, or a short voiced part was rejected as unclear (D-008) — the user heard
the first half of "dark" and all of "they" go unedited. Breath, which the threshold protects
against, is quiet. So:
- The path search's cost of "unvoiced" rises from 0.3 to 0.6 for frames within 10 dB of the take's
  clear-voice level (90th percentile of frames with aperiodicity < 0.15), ramping back over 6 dB.
  A frame counts as loud only if its neighbours ±10 ms are too, so frames straddling a hard onset
  do not start a note early. Pitch candidates are kept up to aperiodicity 0.8 (was 0.6).
- A note rejected as unclear that directly joins a clear note is added to it instead of dropped,
  only if it is a slide: at most 150 ms, within 2 st of the note at the join, centred within 7 st,
  and 80 % of frame-to-frame bends under 100 cents. (QA: without this, parts 20+ st away were
  absorbed and dragged by drift correction, and loud breath was absorbed and shifted.)
Corpus (14 files + 2 user vocals): voice-like audio without a note 17.9 % → 10.9 %; user's vocal
110 → 10 blocks of 1183; breath-in FX still 1 note. Cost: consonant audio inside notes 21 % → 31 %
(notes reach a little further into consonants; unvoiced frames there are copied, not shifted).

## D-012 Hum-to-MIDI export: one channel, keys + pitch bend, song-position timing
`core/MidiExport` turns the edited notes into a format-0 Standard MIDI File (960 ppq, host tempo and
time signature, RPN bend range 2 st). Unmuted notes in output time (after timing edits) at their
edited pitch. Velocity from each note's peak level, 0 dB → 127, −30 dB → 30, relative to the
loudest note. Faithful: key = nearest semitone, pitch bend (every 10 ms, changes ≥ 1 cent) carries
cents, drift, vibrato and slides. Musical: key = nearest in Key/Scale, start/end quantised to 1/16 at
the host tempo (strength 1), bend keeps only expression around the note centre; notes squeezed by
quantising end where the next begins. Time 0 = song start (take's timeline position), so a clip
placed at the song start lines up with the vocal. Single tempo; tempo maps are BL-284.

## D-013 Live pitch while recording: same detector, fixed-lag path, provisional notes (Sprint 5)
The live view (BL-344) uses the offline YIN stage unchanged (`core/src/YinFrame.h`, shared; the
analysis hash of 15 clips is identical after the move) and the same path costs, searched with a
fixed-lag Viterbi: a frame is shown provisionally 2 hops + half a frame after its centre (26.7 ms at
44.1 kHz) and fixed 60 ms + 25 ms (short-run/median clean-up) later; fixed frames never change.
The loudness gate uses the clear-voice level heard so far, not the whole take's. Live notes use the
segmenter's split rules and clarity test (trailing 120 ms mean instead of a centred one; no level-dip
splits) and are drawn as outlines: when recording stops, the offline analysis replaces them, so the
take, editing and MIDI export never depend on live results. Corpus (15 clips, random blocks): final
frames within 0.1 st of offline on 98.2–100 % of voiced frames; note counts within −10 / +4 of offline
except dip-split repeats; 120–190x realtime. Runs on the take worker, never the audio thread.

## D-014 Sound source sets the detector range (2026-12-21)
Whistles (F5-C8) sit above the voice detector's 1100 Hz ceiling, and widening the voice range invites octave errors
on sung takes. So the range is chosen per project: Voice (60-1100 Hz, unchanged and bit-identical) or Whistle
(350-4200 Hz). Changing it re-analyses the shown take and replaces its notes (they belong to the old pitch track),
clearing undo. The MIDI export keeps the whistled pitch (as sung); Hum-to-Bass works on whistles as on voice.

## D-015 Audit fixes (Sprint 8, 2026-12-22)
- **Pitch marks are fractions of a sample** (1/1024 grid, so sums of spacings stay exact and unedited grains still copy).
  Rounding them jittered every period: shifted steady tones had a noise floor 12-52 dB down, now 64-86 dB. Peak snapping
  became a 5 % pull per period, which stops drift without jitter. Grains are read with one 32-tap windowed sinc each.
- **Stretched unvoiced audio** keeps its level: crossfade gain follows how alike the two grains are. Consonants are still
  stretched with their note, not kept at their original length.
- **Stereo**: analysis and marks come from the mix (or the louder channel when the two cancel), and every channel is
  rendered with the same marks, so the image is kept. Identical channels stay mono.
- **Own rate converter** (`cantor::resample`): zero delay, band-limited. JUCE's interpolator was 100 input samples late and aliased.
- **Saved analyses**: `<take>.<id>.analysis` in the recordings folder; the project stores the id. Later detector changes do
  not alter existing projects at the rate they were saved at. A project opened at another rate is analysed again.
- **Recordings stay outside the project by default** (small project files); "Keep the recording inside this project" embeds
  FLAC + analysis. A recording that could not be written to disk is always embedded. Nothing is deleted automatically: the
  user can move recordings unused for 90 days to the Trash.
