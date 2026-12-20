# Sprint 1 — Working vertical slice

**Objective:** a plugin that takes a real vocal (transfer or file), shows it as notes, lets
you move a note's pitch, and plays back audio whose pitch actually changed — with tests
proving it.

## Team & process
- **PM** (main session): backlog, sprint scope, acceptance.
- **Developer** (main session): implementation in `core/`, `plugin/`, `tools/`.
- **QA** (independent subagent with no shared write ownership of `core/`/`plugin/`):
  runs tests, writes extra tests in `tests/qa_*`, checks real vocals via `cantor_cli`,
  reports defects P0–P3 here. Developer fixes; QA re-verifies.

## Stories
| ID | Acceptance criteria | Owner | Status |
|---|---|---|---|
| BL-001 | `cmake` + `ninja` build core, tests, CLI, VST3/AU/Standalone with no warnings-as-errors failures | Dev | in progress |
| BL-002 | `ctest` runs all tests; synthetic generators for sine/saw/vibrato/glide/notes | Dev | in progress |
| BL-003 | Plugin passes audio through when no take; state has `version` | Dev | in progress |
| BL-010 | Gross error < 2 % on synthetic saw 80–800 Hz at 44.1/48/96 kHz; median error < 5 cents | Dev | in progress |
| BL-011 | Synthetic 4-note melody → 4 notes, onsets within 15 ms, centre within 10 cents | Dev | in progress |
| BL-041 | Shift ±1…±12 st: re-detected pitch within ±5 cents; duration unchanged; identity SNR ≥ 25 dB; no clicks | Dev | in progress |
| BL-040s | Adjacent notes shifted differently get a smooth (non-stepped) transition | Dev | in progress |
| BL-050 | ±5 st shift keeps spectral envelope (formant) distance below unshifted-resample baseline | Dev | in progress |
| BL-070r | Render on worker; audio thread reads published take; no locks/allocations in `processBlock` | Dev | in progress |
| BL-040 | Transfer button records host input at timeline position; stop → analyse → playback | Dev | in progress |
| BL-045 | Standalone/plugin: Load WAV/AIFF → analysed and displayed | Dev | in progress |
| BL-020–023 | Piano roll draws notes + curve; select, multi-select, drag pitch, split, merge, delete, undo/redo | Dev | in progress |
| BL-046 | Save/reopen restores take + edits | Dev | in progress |
| BL-017 | Real-vocal corpus documented; CLI benchmark runs on it | QA | in progress |

## Definition of Done
Acceptance criteria met · tests pass · QA verified · docs updated · PM accepted.

## Progress / QA results / blockers
_(updated during sprint)_
