# Cantor — note-based vocal editor (working title)

## Mission
A professional, note-based monophonic vocal editor (VST3/AU/Standalone, later ARA2) whose
goal is functional parity with Melodyne's vocal workflow: analyse a recording into notes,
edit pitch/expression/timing/formants per note, and render artifact-free audio.
Melodyne is a functional benchmark only — no proprietary code, assets or implementation.

## Current status
Sprint 1 closed (see `docs/SPRINT.md`): working vertical slice — transfer/import, analysis, note editing, formant-preserving PSOLA pitch shifting, persistence. UI not yet visually verified. Sprint 2 proposed.

## Stack
- C++17, CMake ≥ 3.22, Ninja, Apple clang (CLT only — no full Xcode installed).
- JUCE 8.0.4 via FetchContent (same as the author's FreeQ/MAW projects). Plugin layer only.
- `core/` (`cantor_core`) is pure C++ with no dependencies — all DSP, analysis, note model,
  edit history. Unit-testable headless and reusable by a future ARA2 document controller.
- Tests: dependency-free runner in `tests/`, registered with CTest.

## Layout
```
core/include/cantor  public headers (DSP + model)
core/src             implementations
plugin/Source        JUCE processor, editor, transfer/capture, background workers
tests                unit + audio-quality tests (ctest)
tools                cantor_cli: offline analyse/render for QA on real recordings
docs                 PRD, architecture, backlog, sprint, decisions, testing
```

## Build
```
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
```
To reuse an existing JUCE checkout: `-DFETCHCONTENT_SOURCE_DIR_JUCE=/path/to/JUCE`.

## Conventions
- Namespace `cantor`. Time in samples (`int64_t`) at the source sample rate; pitch in
  MIDI note numbers (double, fractional = cents/100).
- No allocation, locks or I/O on the audio thread. Heavy work (analysis, render) runs on
  background threads and is published to the audio thread by atomic pointer swap.
- Edits are non-destructive: the source audio is never modified; rendering is a pure
  function of (source, analysis, edit model).
- Team roles (PM / Developer / QA) and process: `docs/SPRINT.md`.
