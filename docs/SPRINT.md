# Sprint 2 — Trustworthy analysis and a verified editor

**Objective:** notes and pitch curves that can be trusted on real vocals, an editor proven to
work by interaction tests, and key/scale-aware correction. Branch `sprint-2`.

| ID | Story | Result |
|---|---|---|
| BL-077, 020–023 | Editor seen on screen and exercised | Standalone seen on screen with a real vocal. Every mouse/key action covered by `tests/EditorUiTests.cpp`. Not yet opened in a DAW window |
| BL-012 | Octave errors, breath notes | Viterbi pitch path; unclear notes rejected. Trade-off: less coverage on rap/speech |
| BL-013 | Repeated same-pitch notes | Split at ≥ 8 dB level dips |
| BL-030, 031, 026 | Correction and dragging follow key/scale (chromatic, major, minor, custom) | Saved with the project |
| BL-014 | Vibrato rate/depth and drift per note | Shown when one note is selected |
| BL-072, 078 | Exact unedited phrases; no holes at −12 st | Unedited phrases are copied from the source |
| BL-071 | Re-render only changed phrases | Tested equal to a full render |

Defects found by looking at and testing the editor, all fixed: status text had no room; strength
slider unlabelled; notes jammed against the top when the window is reopened on an existing take;
ruler click did not move the playhead; Play did nothing after reaching the end; merging
non-neighbouring notes left overlaps; gestures without a change created empty undo steps;
constant idle repainting; a click could not narrow a multi-selection.

<!-- QA -->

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
