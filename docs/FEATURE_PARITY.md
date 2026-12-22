# Feature parity matrix

One row per requirement (PRD §2, §13–15). **Reference** is the functional benchmark (Melodyne
behaviour as a user sees it, or "—" where Cantor goes beyond it); no proprietary implementation is
copied. Statuses: Not Started · Researching · In Development · Implemented · QA Testing · Verified ·
Deferred · Not Supported. **Verified** only after independent QA. Planned = milestone
(see PRD Roadmap) or sprint. PM reviews this file at every sprint review and lists the gaps there.

Last review: Sprint 3 (2026-12-20).

## Core vocal editing (PRD §2)
| Feature | Reference | Status | Tests | Known limitations | Planned | QA |
|---|---|---|---|---|---|---|
| Pitch detection (f0) | Note-based detection of monophonic audio | Verified | AnalysisTests, corpus benchmark, qa_detection | Octave errors after leaps in reverb (BL-103); rough rap partly missed (BL-102) | M5 | Sprint 2, D-011 |
| Note segmentation, onsets, repeated notes | Blobs per sung note | Verified | AnalysisTests, qa_sprint2 | Tremolo ≥ 10 dB splits a note (BL-101); slide flip (BL-110) | M5 | Sprint 2–3 |
| Breath rejection (no false notes) | Breaths not shown as notes | Verified | qa_detection, AnalysisTests | Loud whisper can make a stray note (BL-110) | M5 | Sprint 3 |
| Rough slides/attacks start their word | Note covers whole sung word | Verified | AnalysisTests, qa_detection | — | — | Sprint 3 (user + QA) |
| Vibrato and drift detection | Per-note modulation/drift readout | Verified | qa_audio_quality | — | — | Sprint 2 |
| Piano roll with notes and pitch curve | Note editor | Verified | EditorUiTests | No waveform layer (BL-200) | — | Sprint 1–2 |
| Select, multi-select, drag pitch, snap | Pitch tool | Verified | EditorUiTests | No marquee (BL-025) | — | Sprint 1 |
| Split, merge, delete (mute) | Note separation tool | Verified | EditorUiTests, TimingTests | — | — | Sprint 1–3 |
| Move and resize notes in time | Time tool | Verified | qa_timing, TimingTests | Opened gaps are silent, not room tone (BL-109) | — | Sprint 3 |
| Undo / redo | Undo history | Verified | EditorUiTests, qa_plugin_integration | Not descriptive (BL-223) | M5 | Sprint 1 |
| Pitch centre correction with strength | Correct Pitch macro | Verified | qa_audio_quality | — | — | Sprint 1 |
| Drift correction | Pitch drift macro | Verified | qa_audio_quality | — | — | Sprint 2 |
| Vibrato (modulation) 0–200 % | Pitch modulation macro | Verified | qa_audio_quality | Rate editing missing (BL-044) | M5 | Sprint 2 |
| Scales and key (chromatic/major/minor/custom) | Scale snapping | Verified | AnalysisTests, EditorUiTests | No temperaments (BL-282) | — | Sprint 1 |
| Note transitions between shifted notes | Pitch transitions | Verified | ResynthTests | Time/shape not editable (BL-042) | M5 | Sprint 1 |
| Formant-preserving pitch shift | Formants follow voice | Verified | ResynthTests | "Fuzz" from −3 st on breathy voice (BL-108) | M5 | Sprint 1 |
| Unedited audio transparent, preview = render | Render quality | Verified | ResynthTests, qa_audio_quality | — | — | Sprint 2 |
| Transfer from host, file import | Transfer / import | Verified | qa_plugin_integration | One take per instance (BL-048) | M5 | Sprint 1–2 |
| Save/restore with the DAW project | Project persistence | Verified | qa_plugin_integration, Live 12 | — | — | Sprint 2–3 |

## 13.1 Visualisation
| Feature | Reference | Status | Tests | Known limitations | Planned | QA |
|---|---|---|---|---|---|---|
| Original waveform display | Waveform under blobs | Not Started | — | — | M6 BL-200 | — |
| Stereo waveforms, mono/stereo layouts | — | Implemented (audio); lanes Not Started | qa_audit | Stereo takes keep both channels | M6 BL-202 | Sprint 8 |
| Waveform opacity / amplitude scale | Display options | Not Started | — | — | M6 BL-201 | — |
| High-resolution waveform rendering | Zoomed waveform | Not Started | — | — | M6 BL-200 | — |
| Zoom and scroll | Zoom/scroll | Verified (notes) | EditorUiTests | Not independent H/V gestures (BL-203) | M6 BL-203 | Sprint 1 |
| Timeline ruler | Time ruler | Implemented (seconds) | EditorUiTests | No bars/beats | M6 BL-204 | — |
| Bar, beat and time display | Bars/beats ruler | Not Started | — | — | M6 BL-204 | — |
| Playhead synced to DAW | Playhead | Verified | qa_plugin_integration, Live 12 | — | — | Sprint 2–3 |
| Loop and selection regions | Region selection | Not Started | — | — | M6 BL-205 | — |
| Notes over waveform, coordinates in sync | Combined view | Not Started | — | — | M6 BL-200 | — |
| Pitch curves with note boundaries | Pitch curve on blobs | Verified | EditorUiTests | — | — | Sprint 1 |
| Independent H/V zoom | Zoom | Not Started | — | — | M6 BL-203 | — |
| Layer visibility, selection highlight, overlays | View options | Not Started | — | Selection is highlighted on notes only | M6 BL-201, 209 | — |
| Note / Waveform / Pitch Analysis / Spectrogram views | Editor modes | Not Started | — | — | M6 BL-206, 207 | — |
| Harmonic and overtone visualisation | Sound editor display | Not Started | — | — | M10 BL-208 | — |

## 13.2 Note editing
| Feature | Reference | Status | Tests | Known limitations | Planned | QA |
|---|---|---|---|---|---|---|
| Freehand pitch curve editing | Pitch drawing tool | Not Started | — | — | M5 BL-043 | — |
| Single and multi-note selection | Selection | Verified | EditorUiTests | No marquee | M5 BL-025 | Sprint 1 |
| Note insertion | — | Not Started | — | — | M5 BL-220 | — |
| Deletion, split, merge | Note tools | Verified | EditorUiTests | Delete = mute | — | Sprint 1 |
| Duplication, copy and paste | Edit menu | Not Started | — | — | M5 BL-221 | — |
| Resize and reposition | Time tool | Verified | qa_timing | — | — | Sprint 3 |
| Transition manipulation | Transition editing | Not Started | — | — | M5 BL-042 | — |
| Adjustable note separation | Separation tool | Not Started | — | — | M5 BL-222 | — |
| Pitch snapping | Snap to scale | Verified | EditorUiTests | — | — | Sprint 1 |
| Custom keyboard shortcuts | Shortcut editor | Not Started | — | Fixed shortcuts only | M6 BL-225 | — |
| Context menus | Right-click menus | Not Started | — | — | M5 BL-025 | — |
| Detailed note inspector | Note info | Implemented (readout) | EditorUiTests | Read-only, one note | M5 BL-224 | — |
| Descriptive undo/redo history | Undo history list | Not Started | — | — | M5 BL-223 | — |

## 13.3 Vocal-specific processing
| Feature | Reference | Status | Tests | Known limitations | Planned | QA |
|---|---|---|---|---|---|---|
| Sibilant detection/editing | Sibilant balance | Not Started | — | — | M5 BL-240, 241 | — |
| Consonants / unvoiced segments | Unvoiced handling | Implemented (untouched playback) | ResynthTests | Not editable | M5 BL-240 | — |
| Breath sounds | Breath handling | Implemented (rejected as notes) | qa_detection | Not editable | M5 BL-241 | — |
| Attacks and releases | Attack/release tools | Not Started | — | — | M5 BL-244 | — |
| Note fades and volume | Amplitude tool | Not Started | — | Mute only | M5 BL-242 | — |
| Note levelling | Levelling macro | Not Started | — | — | M5 BL-243 | — |
| Pitch modulation / vibrato | Modulation tool | Verified | qa_audio_quality | No rate edit | M5 BL-044 | Sprint 2 |
| Pitch drift | Drift tool | Verified | qa_audio_quality | — | — | Sprint 2 |
| Formants | Formant tool | Implemented (preserved) | ResynthTests | No per-note shift | M5 BL-051 | — |
| Portamento / pitch transitions | Transition tool | Implemented (auto ramp) | ResynthTests | Not editable | M5 BL-042, 245 | — |
| Correction amount controls | Macro strength | Verified (pitch, drift, vibrato) | qa_audio_quality | No timing strength | M5 BL-246 | Sprint 2 |

## 13.4 Audio algorithms
| Feature | Reference | Status | Tests | Known limitations | Planned | QA |
|---|---|---|---|---|---|---|
| Monophonic melodic | Melodic algorithm | Verified | all suites | — | — | Sprint 1–3 |
| Polyphonic sustained | Polyphonic algorithm | Not Started | — | — | M10 BL-262 | — |
| Polyphonic decaying | Polyphonic decay | Not Started | — | — | M10 BL-262 | — |
| Percussive | Percussive algorithm | Not Started | — | — | M10 BL-264 | — |
| Complex/mixed, harmonic/inharmonic | Universal algorithm | Not Started | — | — | M10 BL-260 | — |
| Manual and automatic algorithm selection | Algorithm menu | Not Started | — | — | M10 BL-261 | — |
| Notes inside chords | Chord note editing | Not Started | — | — | M10 BL-263 | — |

## 13.5 Musical intelligence
| Feature | Reference | Status | Tests | Known limitations | Planned | QA |
|---|---|---|---|---|---|---|
| Key detection | Key detection | Not Started | — | — | M8 BL-280 | — |
| Scale detection | Scale detection | Not Started | — | — | M8 BL-281 | — |
| Custom scales | Scale editor | Verified | AnalysisTests | — | — | Sprint 1 |
| Custom temperaments, alternative tunings | Tuning systems | Not Started | — | — | M8 BL-282 | — |
| Chord recognition, chord track, progression view | Chord track | Not Started | — | — | M8 BL-283 | — |
| Musical quantisation | Quantise time | Not Started | — | — | M5 BL-062 | — |
| Reference-track quantisation | Align to reference | Not Started | — | — | M8 BL-285 | — |
| Tempo detection, mapping, manipulation | Tempo tools | Not Started | — | — | M8 BL-284, 286 | — |
| Musical note interpretation + user control | Detection options | Not Started | — | — | M8 BL-287 | — |

## 13.6 Multitrack
| Feature | Reference | Status | Tests | Known limitations | Planned | QA |
|---|---|---|---|---|---|---|
| Multiple tracks, simultaneous view and edit | Multitrack editing | Not Started | — | Needs ARA2 or shared state | M9 BL-300, 301 | — |
| Grouping, mute, solo | Track list | Not Started | — | — | M9 BL-301 | — |
| Reference alignment, cross-track quantise | Reference tracks | Not Started | — | — | M9 BL-302 | — |
| Multitrack pitch/timing correction | Multi macros | Not Started | — | — | M9 BL-302 | — |
| Harmony editing, track/global processing | — | Not Started | — | — | M9 BL-303 | — |

## 13.7 Sound design
| Feature | Reference | Status | Tests | Known limitations | Planned | QA |
|---|---|---|---|---|---|---|
| Harmonic visualisation | Sound editor | Not Started | — | — | M10 BL-208 | — |
| Individual overtone manipulation | Overtone editing | Researching | — | Feasibility study first | M10 BL-320, 322 | — |
| Timbre / tone / harmonic balance | Timbre tools | Not Started | — | — | M10 BL-322 | — |
| Formant shifting | Formant tool | Not Started (per note) | — | Preservation only | M5 BL-051, 321 | — |

## 13.8 Hum-to-MIDI Studio (differentiator)
| Feature | Reference | Status | Tests | Known limitations | Planned | QA |
|---|---|---|---|---|---|---|
| Vocal-to-MIDI from analysed audio | Audio-to-MIDI export | Verified | MidiTests, qa_plugin_integration | Single tempo; one channel | Sprint 4 BL-340 | Sprint 4 |
| MIDI drag-and-drop to DAW | Drag MIDI | QA Testing | manual (Live) | Drag not automatable | Sprint 4 BL-341 | pending |
| Pitch bend, velocity, expression data | — | Verified (incl. bend range 2/12/24 st) | MidiTests, qa_plugin_integration | No CC expression yet | Sprint 4 BL-340, Sprint 5 BL-353 | Sprint 4 |
| Faithful / Musical / Creative modes | — | Verified (Faithful, Musical) | MidiTests | Creative not started; grid fixed at 1/16 | Sprint 4 BL-342, M10 BL-351 | Sprint 4 |
| Live mic capture, low latency, live display | — (differentiator) | Verified | LivePitchTests, EditorUiTests, qa_live | Through Transfer (the track input); live notes provisional, final notes from the offline analysis; no MIDI out while singing | Sprint 5 BL-344 | Sprint 5 |
| Sensitivity, monitoring, record/playback, takes | — | Not Started | — | — | M7 BL-345 | — |
| Onset/offset, legato/staccato, vibrato, bends, slides, confidence | — | Implemented (offline analysis) | AnalysisTests | Not streaming | M7 BL-346 | — |
| MIDI preview and instrument audition | — | Verified (built-in synth) | MidiTests, qa_plugin_integration | Simple synth only; no MIDI out to an instrument | Sprint 4 BL-343 | Sprint 4 |
| Edit MIDI before export; tempo preserved | — | Not Started | — | — | M7 BL-347 | — |
| Hum-to-Bass (BL-348); Whistle-to-MIDI (BL-358) | — | Hum-to-Bass: see below; Whistle: Not Started | — | — | M7 BL-348, BL-358 | — |
| Rhythm-to-MIDI | — | Not Started | — | — | M10 BL-349 | — |
| Multi-take MIDI generation | — | Not Started | — | — | M7 BL-350 | — |
| Harmony generation, chord suggestions | — | Not Started | — | — | M10 BL-351, 441 | — |

## 13.9 Workflow
| Feature | Reference | Status | Tests | Known limitations | Planned | QA |
|---|---|---|---|---|---|---|
| Non-destructive editing | Edits as parameters | Verified | qa_plugin_integration | — | — | Sprint 2 |
| Reliable persistence | Saved in project | Verified | qa_plugin_integration | — | — | Sprint 2–3 |
| Autosave, session recovery | Crash recovery | Not Started | — | Host save only | M6 BL-380 | — |
| Undo / redo | Undo | Verified | EditorUiTests | — | — | Sprint 1 |
| Presets, parameter automation | Presets | Not Started | — | — | M6 BL-074 | — |
| Host transport sync, sample-accurate position | Transport sync | Verified (Live 12) | qa_plugin_integration | Other hosts untested | M6 BL-384 | Sprint 2–3 |
| Audio import | Import | Verified (WAV) | qa_plugin_integration | Formats untested beyond WAV | M6 BL-381 | Sprint 2 |
| Audio export, offline render | Render/export | Not Started | — | — | M6 BL-047, 382 | — |
| MIDI import / export | MIDI files | Verified (export) | MidiTests | Import not started | Sprint 4 BL-340, BL-383 | Sprint 4 |
| Project interchange | — | Not Started | — | — | M10 BL-385 | — |

## 13.10 Formats and compatibility
| Feature | Reference | Status | Tests | Known limitations | Planned | QA |
|---|---|---|---|---|---|---|
| VST3 macOS | — | Verified (Live 12) | Live checklist Sprint 3 | One host tested | M6 BL-400 | Sprint 3 |
| VST3 Windows | — | Implemented (CI build) | CI | Never run in a host | M6 BL-402 | — |
| AU | — | Implemented (built) | — | auval/Logic untested; not claimed | M6 BL-401 | — |
| Standalone | — | Implemented | manual check | No device/settings UI | M6 BL-403 | — |
| ARA2 | ARA integration | Not Started | — | Needs ARA SDK + host | M9 BL-070 | — |
| AAX | — | Researching (not before feasibility) | — | Signing and licensing | M10 BL-404 | — |
| Compatibility matrix | — | Not Started | — | — | M6 BL-400 | — |

## 13.11 User experience
| Feature | Reference | Status | Tests | Known limitations | Planned | QA |
|---|---|---|---|---|---|---|
| Resizable UI, high-DPI | Resizable window | Not Started | — | Fixed size | M6 BL-420 | — |
| Customisable workspace and toolbars | — | Not Started | — | — | M6 BL-423 | — |
| Dark and light themes | — | Not Started | — | Dark only | M6 BL-421 | — |
| Keyboard shortcuts | Shortcuts | Implemented (fixed set) | EditorUiTests | Not customisable | M6 BL-225 | — |
| Configurable snapping | Snap options | Implemented (pitch) | EditorUiTests | No time grid | M6 BL-424 | — |
| Tooltips, clear errors | — | Not Started | — | Status line only | M6 BL-422 | — |
| Context-sensitive controls, mouse workflows | Tool behaviour | Verified (drag decides pitch/time/stretch) | EditorUiTests | — | — | Sprint 3 |
| Parameter inspectors | Note info | Implemented (readout) | — | Read-only | M5 BL-224 | — |
| Performance monitoring | — | Not Started | — | — | M6 BL-425 | — |

## 14 Innovation (beyond the reference)
| Feature | Reference | Status | Tests | Known limitations | Planned | QA |
|---|---|---|---|---|---|---|
| Live Hum-to-MIDI Studio | — | Not Started | — | — | M7 E17 | — |
| Correction suggestions (optional, offline) | — | Not Started | — | — | M8 BL-440 | — |
| Automatic harmony generation | — | Not Started | — | — | M8 BL-441 | — |
| Intelligent performance cleanup | — | Not Started | — | — | M10 BL-442 | — |
| Melody-to-instrument workflow | — | Not Started | — | — | M10 BL-443 | — |
| Multi-take comparison and comping | — | Not Started | — | — | M8 BL-445 | — |
| Creative melody interpretation | — | Not Started | — | — | M10 BL-444 | — |

## Gaps (PM review, Sprint 3)
- **Parity with the reference for monophonic vocals (M5):** note insertion, copy/paste, transitions,
  freehand curves, amplitude/fades, sibilants/breath editing, per-note formants, quantise, export.
- **Professional shell (M6):** no waveform, no bars/beats, fixed-size UI, one host tested.
- **Differentiator (M7):** export, preview (Sprint 4) and live pitch while recording (Sprint 5) done;
  next: takes/monitoring (BL-345), Hum-to-Bass/Whistle presets (BL-348), standalone app (BL-352).

| Hum-to-Bass MIDI preset (BL-348) | octave mapping into E1-G3, no bends, legato | Verified (QA S6) |
| Whistle-to-MIDI (BL-358) | Voice/Whistle source, 350-4200 Hz, live view | Verified (QA S6); whistle pitch-shift audio: BL-360 |
| Export rendered audio (BL-047) | Export... > Audio (WAV): identical to playback | Verified (QA S7) |
