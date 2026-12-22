# Architecture

## Modules
| Module | Location | Responsibility |
|---|---|---|
| Pitch detection | `core/PitchDetector` | f0 (YIN dips as candidates, Viterbi path across frames), voicing confidence, RMS. |
| Note segmentation | `core/NoteSegmenter` | Pitch track → notes (voiced regions split at stable pitch changes). |
| Pitch marks | `core/PitchMarks` | Pitch-synchronous epochs (one per glottal period) used by resynthesis. |
| Note model / edits | `core/NoteModel`, `core/EditHistory` | Notes + per-note edit parameters; snapshot undo/redo. |
| Pitch curve | `core/PitchCurve` | Target f0 per sample = f(original f0, note edits): shift, drift and modulation scaling, transitions. |
| Resynthesis | `core/Resynth` | TD-PSOLA overlap-add driven by target pitch curve and a time map. Formant-preserving by construction. |
| Host integration | `plugin/PluginProcessor` | Capture (transfer), playback of rendered take synced to host timeline, state. |
| Background work | `plugin/TakeEngine` | Analysis + render jobs on a worker thread; publishes immutable rendered buffers. |
| UI | `plugin/NoteEditor` | Piano roll: pitch curve + note blobs, select/drag/split/merge, zoom/scroll, undo. |
| Tools | `tools/cantor_cli` | Offline analyse/render of WAV files for QA. |

`core` has no dependency on JUCE. The plugin layer owns threads, files and the GUI.

## Processing pipeline
```
source audio (mix, fs)   ─► PitchDetector ─► PitchTrack ─► NoteSegmenter ─► Notes
                               │                                         │ user edits
                               └────────► PitchMarks                      ▼
                                               │                     EditModel
                                               ▼                         │
              TimeMap (D-010)     ─► Resynth (TD-PSOLA) ◄── PitchCurve(target f0)
                                               │
                                               ▼
                                         rendered take ─► audio thread playback
```

### Why TD-PSOLA (see DECISIONS D-003)
Monophonic voice + accurate pitch marks makes pitch-synchronous overlap-add the simplest
high-quality method: grains are 2 periods long and centred on epochs, so the spectral
envelope (formants) is preserved under pitch shift, and time stretching is a change of
grain *selection* (time map), not a separate algorithm. Per-note, per-sample pitch
targets are natural. Unvoiced segments (consonants, breaths) are passed through at
the original rate, preserving transients. Formant *shifting* (M6) is grain resampling.

## Threading model
- **Audio thread**: in capture mode copies both input channels into a preallocated ring (no allocation);
  in playback mode reads the published `RenderedTake` at the host's timeline position. A new render, the MIDI
  preview or preview start/stop crossfades from the previous one (8 ms), and the take blends with the input over
  5 ms at its ends. Never locks, allocates or does I/O. Exception: an offline render waits for the worker.
- **Worker thread** (`TakeEngine`): consumes captured chunks into the source buffer, runs
  analysis, renders on edit (debounced). Publishes a new immutable `RenderedTake` through
  `Published<T>`: the audio thread holds what it plays in slots, and the worker frees only what no slot holds.
  A render shares every unchanged 32k-sample block with the one before. The worker sleeps unless recording or
  given a job; analysis and rendering are cancelled when the plug-in closes, so it is never killed.
- **Message thread**: UI and edit model. Edits are applied to the model, then a render job
  is requested with a copy of the note list.

## DAW integration
- Sprint 1: *transfer* workflow for any VST3/AU host: arm Transfer, play the region, the
  plugin records input aligned to host sample position; after stopping it analyses and
  replaces playback with the rendered take at the same timeline positions. Also file
  import (drag-drop/Load) for Standalone and testing.
- Future: ARA2 (`juce_add_plugin(... IS_ARA_EFFECT TRUE)` with JUCE's ARA wrapper). The
  core is designed so an ARA `AudioSource` maps to a source buffer + analysis, and an ARA
  `PlaybackRegion` maps to a time range of a rendered take. Ableton Live (installed here)
  does **not** support ARA, so the transfer workflow remains essential.

## State & persistence
Plugin state = XML (JUCE ValueTree) with format version, note edits and a reference to the
captured audio saved as a WAV in `~/Library/Application Support/Cantor/Takes/<uuid>.wav`.
Analysis is recomputed or cached alongside the WAV.

## Take requests and saved state (Sprint 2)
Every load, recording and restore gets an increasing generation; a take carries it, also through
rate conversions. A restore clears what is shown and anything older still loading. Until the
restored take is shown, saving writes the restored state unchanged (so a slow load, a missing file
or an early save loses nothing). A recording and a load pending together are handled older first.
Writes to the shown take, notes and restored state share one lock with `getStateInformation`.
Gestures belong to the take they began on.

## Hum-to-MIDI (D-012, Sprint 4+)
- `core/MidiExport`: notes → `MidiNote` (key, velocity, bends) → SMF bytes; `renderMidiPreview` synth.
- Plugin: `exportMidi()` / Export / Drag (message thread); Hear MIDI renders the synth on the message
  thread and hands it to the audio thread through `Published<RenderedTake>` (same lock-free scheme
  as the engine's render; the audio thread uses it instead of the vocal while on).
- **Live capture (BL-344):** the audio thread pushes Transfer input into the capture FIFO as before;
  the take worker drains it every 15 ms into the recording and a `cantor::LivePitchTracker` (same YIN
  frames and costs as the offline detector, fixed-lag Viterbi, D-013). `TakeEngine::updateLiveCapture`
  hands the editor only what is new (final frames append; provisional tail and notes are replaced).
  A new recording bumps `captureEpoch`; the worker then drops leftovers of an earlier recording before
  draining. The note editor draws the live view while capturing and until the analysed take arrives.
