# Sprint 3 — In the DAW, by ear

**Objective:** Cantor proven inside Ableton Live 12 with real vocals, and output the user has
listened to and accepted; then timing edits. Branch `sprint-3`.

| ID | Story | Acceptance |
|---|---|---|
| BL-073 | Live 12 session: scan, insert on a vocal track, Transfer, edit, save, reopen | Every step of the DAW checklist in `docs/TESTING.md` done in Live and recorded here, with what failed | **Done: all six steps pass.**
| BL-100 | Suspected clicks at −7 st, then whatever the listening check finds | User listens to unedited, ±small and ±large shifts on 3 vocals; every audible problem logged and fixed or backlogged |
| BL-107 | CI on macOS and Windows | Done before the sprint: `.github/workflows/build.yml` |
| BL-060, 061 | Move notes in time (drag sideways) and stretch them (drag an edge); timing saved, undoable, converted on rate change | Moved note sounds at its new time with the same audio and pitch; stretched notes keep pitch (< 10 cents) and level (< 1.5 dB) with no clicks; the rest of the take is exact; incremental render = full; user listens on a real vocal; QA verifies | **Done.** QA (3 rounds): pitch 0.4–2.3 ct moved, 2.7–6.6 ct median at 2x/0.5x on 5 real vocals; level ≤ 0.51 dB; click ratio ≤ 1.47; incremental = full (bit-identical, 3,000 random edits); 1 P1 + 2 P2 + 2 P3 found and fixed, P3 silence → BL-109. User listened: sounds right. `tests/qa_timing.cpp` (24 tests) |

### Live 12 session (2026-12-20, Ableton Live 12 Standard, 44.1 kHz)
| Checklist step | Result |
|---|---|
| 1. Scans and loads | VST3 and AU listed under HappyAccidents; VST3 loads on an audio track |
| 2. Transfer | 16 s dry vocal → 38 notes; take ended at Live's loop wrap as designed; playhead follows transport |
| 3. Drag a note | E4 → F#4 in the plug-in window; user listened: **clean** |
| 4. Save / reopen | Saved state read from the `.als`: take file, 38 notes, both edits exact. Reopened: user confirmed both edits shown |
| 5. Buffer size change | Changed during playback (512 ↔ 128): user heard no clicks or dropouts |
| 6. Loop/jump during Transfer | loop wrap ended the take cleanly (step 2) |

BL-100 by ear: no clicks at the three spots (sample steps no larger than the original's). User hears
"fuzz" at −7 st → BL-108.

Timing by ear (user, "wasting my time" vocal): move earlier, stretch 1.5x, squeeze 0.7x sent.
User: moving close words apart left the first word sounding → neighbours no longer pulled,
widened gaps filled with silence (D-010); regression test added. Re-listened: **sounds right**.

Tooling note: Live ignores background clicks in its browser and save dialog; the user placed the
clip and saved the set.

---

# Sprint 2 (closed) — Trustworthy analysis and a verified editor

**Objective:** notes and pitch curves that can be trusted on real vocals, an editor proven to
work by interaction tests, and key/scale-aware correction. Branch `sprint-2`.

| ID | Story | Result |
|---|---|---|
| BL-077, 020–023 | Editor seen on screen and exercised | Standalone seen on screen with a real vocal. Mouse/key actions covered by `tests/EditorUiTests.cpp`, except the Load button's file dialog (QA broke 17 actions on purpose: 17 caught). **Not yet opened in a DAW window** → BL-073 |
| BL-012 | Octave errors, breath notes | Viterbi pitch path; unclear notes rejected. Trade-off: less coverage on rap/speech |
| BL-013 | Repeated same-pitch notes | Split at ≥ 10 dB level dips |
| BL-030, 031, 026 | Correction and dragging follow key/scale (chromatic, major, minor, custom) | Saved with the project |
| BL-014 | Vibrato rate/depth and drift per note | Shown when one note is selected |
| BL-072, 078 | Exact unedited phrases; no holes at −12 st | Unedited phrases are copied from the source |
| BL-071 | Re-render only changed phrases | Equal to a full render in 16,160 random edits (QA) |

Defects found by looking at and testing the editor, all fixed: status text had no room; strength
slider unlabelled; notes jammed against the top when the window is reopened on an existing take;
ruler click did not move the playhead; Play did nothing after reaching the end; merging
non-neighbouring notes left overlaps; gestures without a change created empty undo steps;
constant idle repainting; a click could not narrow a multi-selection.

### QA defect log
| Defect | Severity | Result |
|---|---|---|
| S1 edit applied to a newly loaded take | P1 | fixed, verified |
| S2 soft/breathy notes dropped, also with wide vibrato | P1 → P2 | fixed, verified: 95–100 % covered at 8 and 6 dB HNR, except ±100 cents at 660 Hz with 6 dB (33–66 %). Cost: slightly more false notes on narrow, high resonant noise |
| S3 phrase sounded different depending on edits elsewhere | P2 | fixed, verified |
| S4 over-splitting in reverb tails and tremolo | P2 | fixed, verified; tremolo ≥ 10 dB still splits → BL-101 |
| S5 false notes with DC offset | P2 | fixed, verified |
| N1 edit lost around a sample-rate change | P3 | fixed, verified (also closes BL-079) |
| N2 edit before a failed load shown but not heard | P3 | fixed, verified |
| N3 takes never shown left their files behind | P3 | fixed, verified: no file in use ever deleted |
| N4 saving before a restored take has loaded, or while its file is missing, lost the take and its edits (older code) | P1 | fixed, verified |
| D1–D4 from the N4 fix: the wrong state saved after two quick restores, a missing take restored over a shown one, a failed load, or an empty state | P2–P3 | fixed, verified: every load, recording and restore is numbered; a restore replaces what is shown; saving is consistent from any thread |
| D5 a recording ended just before a load or restore merged into the next recording | P2 | fixed, verified (every order of recording, load and restore) |
| D6, D7 a drag or slider gesture spanning a restore changed the restored take | P3 | fixed, verified: a gesture ends when its take is replaced |

Final state: ctest 19/19 in 7 QA runs plus mine. One unexplained failure once, with 16 shards on
8 cores, never reproduced → BL-106.

### Retrospective
- Worked: QA attacking fixes rather than confirming them found the worst bug (N4) while checking a
  different one. Breaking the editor on purpose showed which UI tests proved nothing.
- Problems: several claims were stated more strongly than measured and had to be corrected. Tests
  shared the user's Takes folder and recognised files by size, so parallel shards deleted each
  other's files; each test process now has a private folder. Fixed sleeps failed under load.
- QA rounds kept finding defects in the previous round's fixes (N4 → D1–D4 → D5). State handling
  was redesigned once around numbered requests, after which QA found nothing new.
- Debt: no cancellation (BL-075), no DAW session yet, nobody has listened to the output.

### Proposed Sprint 3 — In the DAW, then timing
1. BL-073: load, transfer, edit, save and reopen in Ableton Live 12; listening check with the user.
2. BL-100: the three suspected clicks, then whatever listening turns up.
3. Timing: move and stretch notes in the editor and render.

---

# Sprint 1 (closed) — Working vertical slice (review)

**Objective:** a plugin that takes a real vocal (transfer or file), shows it as notes, lets
you move a note's pitch, and plays back audio whose pitch actually changed — with tests
proving it.

### Team & process
- **PM** + **Developer**: main session. **QA**: independent subagent (owns `tests/qa_*`),
  verified twice after fixes. QA reports go here; defects → Developer → QA re-verify.

### Story results
| ID | Result | Notes |
|---|---|---|
| BL-001 build | Done | core, tests, CLI, VST3/AU/Standalone; installed to ~/Library/Audio/Plug-Ins |
| BL-002 tests | Done | `cantor_tests` (13), `qa_plugin_integration`, `qa_audio_quality`; all via ctest |
| BL-003 passthrough/state version | Done | bit-exact passthrough with no take |
| BL-010 YIN | Done (synthetic) | real-vocal false notes on breath → BL-012 (P0, next sprint) |
| BL-011 segmentation | Done | |
| BL-041 PSOLA | Done | ±12 st within 5 cents synthetic. Real vocals (QA, 12 files): 10 at ~152 dB identity and 1–12 cents; spoken word 37.5 dB and 53 cents at −5 st; breathy 39 dB and unusable pitch (>1600 cents). *Corrected in Sprint 2: the original entry left out the last two files* |
| BL-040s transitions | Done | |
| BL-050 formant-preserving shift | Done | |
| BL-070r worker + lock-free publish | Done | 0 allocations in processBlock (QA probe) |
| BL-040 transfer | Done | contiguous only; loop/jump/overflow end the take |
| BL-045 file import | Done (logic) | display not visually verified |
| BL-046 persistence | Done | incl. restore-before-prepare and host rate changes |
| BL-020–023 editor UI | **Not accepted** | logic verified headless; piano roll never visually verified → BL-077 |
| BL-017 corpus | Partial | Splice corpus in place; dry/breathy corpus TODO |

### QA defect log
D1 P0 consonant dropouts on ≥+5 st → fixed, verified (0 dropouts on 12 vocals).
D2/D3 P1 sample-rate conversion → fixed (2 rounds). D4 overflow, D5 races, D6 oversized
blocks, D8 stale render → fixed. D7 breath false notes → BL-012. D9 → BL-075. D10 → BL-076.
Open P2: −12 st leaves short silent windows on speech (BL-078).

### Retrospective
- Worked: pure-C++ core with synthetic ground-truth tests caught DSP bugs early; real-vocal
  bench caught what synthetic tests could not (grain locking, 20 → 152 dB identity).
- Problems: bench only probed +3/−5 st, so QA found D1 by hand → bench should sweep ±12.
  Rate handling was under-specified in the architecture.
- Debt: full-take re-render per edit (BL-071); no cancellation (BL-075); UI unverified.

### BL-108 fuzz on large downward shifts (parked → backlog)
Measured: harmonic-to-noise in sung notes, against the same synthetic voice generated at the
target pitch. Clean voice: Cantor −7 st within ~1.5 dB of natural. Voice + light breath noise
(0.02): Cantor −7 st 11.6 dB worse, undertone (half-harmonics) 14 dB louder → the fuzz needs
noise in the source. Real vocals −7 st: HNR 24.0 → 11.3 dB (tropics), 27.4 → 20.5 dB (wasting).
Tried in a scratch copy, none helped (all equal or worse): tapered grains; blending the two
nearest source periods; splitting pitched/noise parts by period averaging (marks or f0 track);
smoothed output period; smoothed pulse positions. Found on the way: pulse positions scatter
±3.2 samples (≈ 2 % of a period) even on a clean steady synthetic voice.
User: fuzz audible from −3 st. Parked by the user (large downward shifts rare); next: words not
detected as notes.

### Missed words (user report, in progress)
Diagnosis over the 14-file corpus plus "tropics": loud stretches with no note are mostly
consonants in sung vocals (5,000–22,000 zero crossings/s, correctly no note). Speech and rap lose
real words: spoken word 19 % of loud audio in notes, "Party At" rap 44 %; their gaps are voice-like
(≈ 1,000–1,500 crossings/s) and mostly never get a pitch (YIN voicing threshold 0.3), a few are
rejected as unclear (D-008). Voicing threshold 0.3 → 0.5: voice-like audio without a note 18 % → 6 %,
but consonant audio inside notes 27 % → 37 % and the breath-in FX gets 8 notes instead of 1. The
clear-pitch thresholds make no difference. Needs a better rule than one threshold; waiting on the
user's audio with the words that go missing.
User's vocal (not committed): "dark" lost its scoop, "they" was a 50 ms stub. Fixed by D-011;
regression test "analysis: a rough slide into a word belongs to the word" (fails on the old code:
notes start 60–120 ms late). Frame-alignment sweep of the QA melody: stray notes 5/60 → 2/60.
QA (D-011): P1 far-pitch parts absorbed and P2 loud breath absorbed → fixed by slide-only absorption
(cdea9b2); QA re-verified, recommends acceptance; ctest 22/22. User: "Words show up". **Done.**
Leftovers BL-110/111 (P3).

### Expanded scope (PRD §13–15) — PM, backlog only
Added epics E10–E21 (BL-200 … BL-470) with dependencies and priorities, milestone roadmap M5–M10 in
PRD, and `docs/FEATURE_PARITY.md`. No implementation. Stale statuses fixed: BL-024, 032, 033 done
(QA suites already cover them). E9 items folded into the new epics.

# Sprint 4 — M7 Hum-to-MIDI (user chose M7 first)
Goal: the analysed vocal becomes editable MIDI in the DAW. Order: offline export (BL-340, 341,
342 Faithful/Musical) → live capture (BL-344–346) in the next sprints.

| Story | Status | Evidence |
|---|---|---|
| BL-340 Vocal-to-MIDI export (keys, velocity, bend, SMF) | review | MidiTests (5), integration "MIDI export at host tempo and song position", JUCE reads back the user's vocal: 120 notes, 3173 bends |
| BL-341 Drag MIDI into the DAW | review | Needs the user's check in Live (drag cannot be automated) |
| BL-342 Faithful / Musical modes (Musical uses Key/Scale + host tempo) | review | MidiTests musical: scale snap, grid, half strength, bend excludes offset |
| BL-343 Hear MIDI: built-in synth plays the export instead of the vocal | review | MidiTests "midi preview", integration "Hear MIDI plays the notes on the synth, then the vocal again"; lock-free slot (Published.h), no audio-thread allocation |
QA on BL-340–342 (aa89122): accept; 4 × P3 fixed (tempo < 3.58 bpm overflowed the tempo event → clamped
10–999 bpm in the file, times unchanged; CLI rejects bpm ≤ 0 / bad grid / strength; all-muted export says
"No notes to export"; first Export dialog opens in Music, not the disk root). QA suite qa_midi (23) +
qa_midi_defects (2) now in CTest. Bend range option → BL-353.
QA on BL-343 (9b74b4b): accept with 3 × P2 → fixed: the processor's own timer keeps the preview current
(editor closed: rate change, new take, restore); rendering moved to a preview thread (latest request
wins), synth 2× faster; a preview is played only while it belongs to the current take (vocal until it
is ready). P3 fixed: preview length follows the notes (no 1 s of silence/Play after the take); key
holds the take, so a reused address cannot hide a new take. Edit cost on a 5 min take: 390 → < 1 ms.
Windows CI (main 860165d) failed qa5 once: a restore 20 ms after Transfer ended showed the old
recording. Cause: a recording got its order number at the next processor timer tick, so a load or
restore inside that window counted as older. Fix: `flushEndedCapture()` before a load/restore takes its
number. Deterministic test "restore or load right after a recording ends wins over the recording"
fails on the old code (both cases) and passes now. Severity P2 (user-visible: stop Transfer, load at once).
QA on 45af837 + 121c709: accept both. P3 fixed: a dropped take bumps takeSerial (its in-flight preview
no longer plays ~60 ms after a restore); ended-recording flush and load/restore numbering share
`orderLock` (theoretical race). QA suite qa_midi 39 tests + defects guard; ctest 24/24.
**BL-340, 342, 343 done (QA-verified). BL-341 drag: needs the user's check in Live.**

# Sprint 5 — M7 live Hum-to-MIDI (started 2026-12-21; user: "don't wait to start the next sprint")

| ID | Story | Acceptance | Status |
|---|---|---|---|
| BL-344 | Live pitch while Transfer records: pitch line, provisional notes, current note readout | Pitch shown ≤ 30 ms after the voice (algorithm), agrees with the offline analysis, independent of block size; nothing new on the audio thread; editing off while recording; the analysed take replaces the live view without the old take flashing back; QA verifies | review |
| BL-353 | Bend range 2 / 12 / 24 st for MIDI export and preview | RPN 0 carries the range; bends scale with it; saved with the project; older projects load as 2 st | review |

Dev notes: `cantor_cli live <files>` compares live with offline per clip; `cantor_cli hash <files>`
hashes the full analysis (refactor guard). Tests: LivePitchTests (6), "ui: live pitch while Transfer
records" (with snapshots), "integration: MIDI bend range". ctest 24/24.

QA on 1455140: accept (no P0–P2); qa_live (13 tests) + qa_live_defects added. Fixed P3s: the live view
is reset when Transfer is armed (no flash of the previous recording's line); pitch outside every
live note is drawn faint (breath / speech noise the analysis will drop; corpus "live-only voiced"
was 79 % on speech, 99 % on a breath swell); disarming without playing restores the previous status;
re-arming right after a stop no longer cuts the new recording short. Backlogged: BL-354, BL-355.
QA re-verify of 51ed3e6: accept; all four fixes confirmed, ctest 25/25. **BL-344 and BL-353 done.**
Cosmetic speech octave jumps → BL-356. User check in Live pending (live view, bend range).
CI on 7210e0c/8406394 exposed that BL-354 is not only a sub-33 ms edge: on a loaded runner the worker
had not taken a finished recording 150 ms later, and re-arming dropped it. Fixed: arming sets the
ended recording aside (`endedAudio`, tagged with its recording epoch) instead of dropping the pending
finish and resetting the FIFO over it; the finish job takes it by epoch; a recording whose finish was
replaced by a later one is saved to disk (not shown). QA's repro now passes (A kept 4/4 at 0 ms) and
`qa_live_defects` is enabled. Two qa_live checks corrected (readout after the input went silent;
20x worker lag bound 1 s wall instead of 0.3 s). ctest 26/26.
QA on a1aa3b3: idle-worker re-arm fixed; under load (worker rendering) A was still never saved, because
B's finish replaced A's job while A sat set aside (P2). Fixed: a finish job first saves any older
set-aside recording to disk (as an orphan), then takes its own. QA's busy-worker repros (2 and 3
re-arms at 0 ms, 150 ms, restore after) all pass with 0 lost; `qa_live_defects` enabled. ctest 26/26.
QA on c8edbbb: accept, BL-354 closed (busy-worker guards fail on a1aa3b3, pass now). qa_live sharded
(qa_live_0/1, ~55 s each instead of ~235 s for live + defects). New P3 → BL-357.


## Sprint 6 (2026-12-21) — Hum-to-Bass (BL-348), cheaper CI

Goal: the MIDI export can play a bass part from a hummed line; CI costs a fraction of what it did.

- CI cost (done): the four plug-in QA apps link one shared JUCE + plug-in library (`cantor_plugin_testable`)
  instead of compiling JUCE four times; ccache/sccache; Ninja on Windows; macOS runs only the plug-in build on push
  (full macOS suite runs locally before every push via `tools/test_local.sh`, and weekly/on demand in CI);
  docs-only pushes skip CI. GitHub Actions is currently refusing jobs for billing (spending limit / payment).
- BL-348 Hum-to-Bass: "As sung / Hum-to-Bass" toolbar menu (saved with the project) used by Export, Drag and Hear MIDI;
  `cantor_cli midi --bass`. Moves the whole line by octaves so the median key is nearest E2, folds any outlier
  into E1-G3, drops notes under 60 ms, closes gaps under 80 ms, sends no pitch bend (the Bend menu greys out).
  Whistle-to-MIDI split out as BL-358 (needs a higher analysis range).
- QA S6 round 1 (accept, 1 P2 + 2 P3): Musical-mode blips survived quantise; dropping a blip left a rest the singer
  never made; octave chosen by median alone could fold the melody upside down. All fixed: blips judged on sung
  length before quantise, legato follows sung gaps across dropped blips, octave by fewest folds then nearest E2.
  QA's qa_bass (17 tests) and qa_bass_defects (3 guards) in CTest.
- QA S6 round 2 (accept, 1 P3): Faithful and Musical could land an octave apart when quantise merged a note away.
  Fixed: the octave is chosen from the sung notes before quantise (Fm hook: both -12 now).
- BL-348 accepted (PM). CI is blocked by GitHub billing; all 28 CTest groups pass locally on macOS.
- BL-358 Whistle-to-MIDI: "Voice / Whistle" toolbar menu (saved with the project). Whistle analyses 350-4200 Hz
  (voice: 60-1100 Hz), for the take and the live view. Changing it analyses the shown take again in place (same
  take id and file) and detects its notes afresh; undo history is cleared (old notes belong to the old pitch track).
- QA S6 (BL-358, accept; 1 P2 + P3s): 90-run detection matrix (F5-C8, 6 styles, 3 rates) all right, 0 octave errors.
  Fixed: a switch in the same tick as a restore/load/failed load or before a rate conversion is applied
  (each take records the source it was analysed with; reanalyse runs after any load/recording and only on a mismatch;
  a pending load's saved notes are dropped on a switch; a conversion replacing an unread re-analysis stays one);
  a quick switch back no longer loses edits. Open: BL-360 (whistle pitch-shift resynthesis, P2), BL-361 (breathy
  whistles, P3). QA's qa_whistle (28 tests) in CTest; qa_whistle_defects (2 open) disabled.
- Toolbar: Voice/Whistle on row 1 beside Load; both rows fit at 900 px.
- CI: repo made public by the user; Actions runs again: macOS + Windows green on 977efc5, full tests on every push.
- BL-358 accepted (PM).

## Sprint 7 (2026-12-21) — Export Audio (BL-047)

Goal: the edited vocal can be saved as an audio file without bouncing in the DAW.
- "Export MIDI..." became "Export..." with a menu: Audio (WAV)... / MIDI... (no room for another button at 900 px).
- The audio export renders the shown notes with the same render as playback on a background thread, writes a
  mono WAV of the take at its sample rate (24-bit; 32-bit float when the render peaks above full scale), via a
  temp file moved into place. Status: "Exporting audio..." then "Audio saved: <name>" or "Audio not saved: <why>".
- QA S7 (BL-047, accept; 1 P2 + P3s): export equals playback to 1 LSB at offset 0 across edits, rates, whistle,
  Transfer takes; snapshot semantics, queues, destinations, 32f, 5-min takes all pass. Fixed: export results now stay
  in the status line for 6 s (the 30 Hz status refresh overwrote them); the processor waits for queued exports on
  close too; short temp names (long valid names work); "Song v1.2" saves as "Song v1.2.wav" (MIDI too); a folder at the
  destination says so. Open: BL-362 (timeline position in the WAV). qa_export (23 tests, QA) in CTest.
- BL-047 accepted (PM).

## Sprint 8 (2026-12-22) - Audit fixes
Goal: every finding of the code and sound audit fixed and guarded by a test. See D-015.
- Sound: stereo kept; no clicks on edits, Hear MIDI, preview or take edges; imports on time and alias-free; pure shifted
  notes; top end kept; no flutter in stretched noise; offline renders wait for the edits.
- Safety: failed saves are shown, retried and embedded in the project; Transfer is one state; closing cancels work and
  writes pending recordings (BL-075, BL-357).
- Projects: analyses saved (BL-016); recordings can travel inside the project or be located; old ones can be cleaned up.
- Cost: idle workers sleep; the playhead redraws two strips; edits share unchanged audio.
- Practice: Release by default, sanitizer builds, pluginval and auval in CI.
- Not part of it: BL-360 (whistles shifted down 7 st or more sound at the wrong pitch) is still open.

## Sprint 9 (2026-12-22) - New look
Goal: the editor looks like the user's reference picture (docs/images/editor.png shows the result).
- `Theme` draws every control: header (Transfer, Load, Play, Undo/Redo, Merge, Mute, Correct Pitch menu, Voice, settings, export),
  sidebar (key, scale, correction, sliders, MIDI, view, zoom) and status bar (notes, times, Drag MIDI, level meter, Hear MIDI).
- Notes glow and are shaped by the voice's loudness (Waveform switch, remembered); piano strip, time lines, playhead handle.
- New: Correct Pitch menu (set strengths, back to the sung pitch), zoom buttons and Fit, output level meter with clip light.
- Moved: Export is the waveform icon, Hear MIDI the headphones, the Recording options are behind the gear.
- Smallest window is now 900 x 610.
- Found on the way: the worker ran at low priority, so on a computer with every core busy a long recording was cut short
  (live view 328 s behind at 20x). Now normal priority: 1.5 s behind under the same load.
- QA of sprints 8 and 9 (reject, then fixed; 1 P1, 7 P2, 9 P3): a freed take read by the playhead when a take was replaced;
  an edit lost when a bounce changed the sample rate; a project file could write outside the recordings folder; a disk that
  filled up at the last moment was reported as saved; the embedded copy was ignored beside a damaged file; Fit stopped at
  90 s; full repaints were slow (whole 4-minute song: 325 ms, now 29); buttons took the keyboard from the notes. All fixed,
  with QA's 27 probes kept as `qa_audit2`. Left as it is: an offline render's wait for an analysis cannot be cancelled.
- QA round 2 (reject, 2 P2 + 5 P3, all fixed): a rate change ends a running recording (it used to mix rates in one take, also
  before Sprint 8); a cut-off WAV is noticed, replaced by the copy in the project or reported; edits survive a rate change
  that goes there and back, and never land on freshly detected notes; no extra files when a damaged project is reopened;
  notes of the other sound source are dropped while a recording is missing; keys typed in a value box stay there.
  Probes kept as `qa_audit3`.
- QA round 3: accept. One P3, fixed: switching the source while a recording is missing no longer discards the saved edits.
- After the merge, CI on Windows caught a rare race: switching the source at the very moment a project is restored could keep notes saved for the other source. Reproduced here by forcing the timing, then fixed: the switch and its request are one step, and saved notes carry the source they belong to.
- CI on macOS once ended 1 of 40 random edit / rate-change rounds with other audio than the notes shown. 960 rounds under full
  load here did not repeat it. Hardened one ordering that could cause it (an old edit converted in one step instead of two,
  a sample off): after a conversion the notes shown are always sent to the worker. The cause of the CI failure is not proven.
