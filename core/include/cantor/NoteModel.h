#pragma once

#include "cantor/Types.h"

#include <optional>
#include <tuple>
#include <vector>

namespace cantor
{

/** A detected note plus its non-destructive edit parameters. `start`/`end` are where it was
    sung (source samples); `outStart`/`outEnd` are where it sounds after timing edits. */
struct Note
{
    static constexpr int64_t unmoved = INT64_MIN;

    uint32_t id = 0;
    int64_t start = 0;
    int64_t end = 0;               // exclusive
    double originalPitch = 60.0;   // analysed pitch centre (MIDI)

    double pitchShift = 0.0;       // semitones added to the whole note
    double driftCorrection = 0.0;  // 0 = keep slow pitch drift, 1 = flatten to centre
    double modulationScale = 1.0;  // 0 = remove vibrato/fast modulation, 1 = keep, 2 = double
    bool muted = false;
    int64_t outStart = unmoved;    // unmoved: same as start
    int64_t outEnd = unmoved;      // unmoved: same as end

    double pitch() const { return originalPitch + pitchShift; }
    int64_t outputStart() const { return outStart == unmoved ? start : outStart; }
    int64_t outputEnd() const { return outEnd == unmoved ? end : outEnd; }
    bool isRetimed() const { return outputStart() != start || outputEnd() != end; }
    /** Converts every position to another sample rate. */
    void scaleTimes (double ratio);

    /** Exact comparison: used to detect whether an edit changed anything. */
    bool operator== (const Note& o) const
    {
        return std::make_tuple (id, start, end, outputStart(), outputEnd(), originalPitch, pitchShift, driftCorrection, modulationScale, muted)
            == std::make_tuple (o.id, o.start, o.end, o.outputStart(), o.outputEnd(), o.originalPitch, o.pitchShift, o.driftCorrection, o.modulationScale, o.muted);
    }
    bool operator!= (const Note& o) const { return ! (*this == o); }
};

using NoteList = std::vector<Note>;

/** Piecewise-linear map between output time (where notes sound) and source time (where they
    were sung), anchored at every note boundary and at both ends of the take. Inside a note time
    stretches evenly. A gap that got shorter is squeezed; a gap that got longer plays its first
    half after the earlier note and its second half before the later one, at normal speed, with
    silence in between (DECISIONS D-010). */
class TimeMap
{
public:
    TimeMap() = default;
    TimeMap (const NoteList& notes, int64_t length);

    bool isIdentity() const { return identity; }
    double sourceAt (double outputTime) const;
    double outputAt (double sourceTime) const;
    /** Output samples per source sample around `sourceTime` (1 = not stretched). */
    double stretchAt (double sourceTime) const;
    /** Output ranges [begin, end) filled with silence (widened gaps). */
    std::vector<std::pair<double, double>> silentRanges() const;

private:
    struct Anchor { double out, src; };
    std::vector<Anchor> anchors;
    bool identity = true;
};

/** Pitches that correction and snapping may land on. */
struct Scale
{
    enum class Type { chromatic, major, minor, custom };
    Type type = Type::chromatic;
    int root = 0;                  // pitch class, 0 = C (major and minor only)
    uint16_t customMask = 0xfff;   // absolute pitch classes, bit 0 = C (custom only)

    uint16_t mask() const;
    bool contains (int midi) const { return (mask() >> (((midi % 12) + 12) % 12)) & 1; }
    /** Closest allowed semitone; any semitone when the scale is empty. */
    int nearest (double midi) const;
};

/** Pitch centre of a source range: median MIDI of voiced frames in the middle 80 %.
    Returns nullopt when the range has no voiced frames. */
std::optional<double> measurePitchCentre (const PitchTrack& track, int64_t start, int64_t end);

/** Editing operations on a note list sorted by start. All keep the list sorted. */
namespace NoteOps
{
    uint32_t nextId (const NoteList& notes);
    Note* find (NoteList& notes, uint32_t id);

    /** Splits a note at `position`. Both halves keep the edits; centres are re-measured.
        Returns false when the position is too close to an edge. */
    bool split (NoteList& notes, const PitchTrack& track, uint32_t id, int64_t position);

    /** Merges the given notes (must be at least two) into one spanning all of them,
        absorbing any note in between so notes never overlap. The merged note keeps the target pitch of the longest input. */
    bool merge (NoteList& notes, const PitchTrack& track, const std::vector<uint32_t>& ids);

    /** Moves the given notes by `delta` output samples. A neighbour they run into is squeezed;
        moving away opens a gap. `delta` is limited so every note keeps `minLength` and stays
        inside [0, length). Returns the delta applied. */
    int64_t moveTime (NoteList& notes, const std::vector<uint32_t>& ids, int64_t delta, int64_t length, int64_t minLength);

    /** Moves one edge of a note to `position` (output samples), stretching or compressing it. A
        neighbour it runs into is squeezed. Returns false when nothing changed. */
    bool resizeTime (NoteList& notes, uint32_t id, bool endEdge, int64_t position, int64_t length, int64_t minLength);

    /** Drops every timing edit when any note sounds outside [0, length), out of order or
        overlapping (a damaged or hand-edited state). Returns false when it did. */
    bool validateTiming (NoteList& notes, int64_t length);

    /** Shift so the note's centre lands on the nearest pitch of `scale`, scaled by strength 0..1. */
    double centreCorrectionShift (const Note& note, double strength, const Scale& scale = {});
}

/** Snapshot-based undo/redo (DECISIONS D-006). */
class EditHistory
{
public:
    /** Call with the state *before* an edit. Clears the redo stack. */
    void push (const NoteList& before);
    bool canUndo() const { return ! undoStack.empty(); }
    bool canRedo() const { return ! redoStack.empty(); }
    bool undo (NoteList& current);
    bool redo (NoteList& current);
    void clear() { undoStack.clear(); redoStack.clear(); }
    /** Applies `fn` to every stored snapshot (e.g. converting positions to a new rate). */
    template <typename Fn>
    void transform (Fn&& fn)
    {
        for (auto* stack : { &undoStack, &redoStack })
            for (auto& snapshot : *stack)
                fn (snapshot);
    }

private:
    static constexpr size_t maxDepth = 500;
    std::vector<NoteList> undoStack, redoStack;
};

} // namespace cantor
