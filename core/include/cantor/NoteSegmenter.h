#pragma once

#include "cantor/NoteModel.h"

namespace cantor
{

/** Turns a pitch track into notes: voiced regions (bridging short gaps) are split where
    the vibrato-smoothed pitch moves to a new stable level. */
class NoteSegmenter
{
public:
    struct Params
    {
        double bridgeGapSeconds = 0.03;   // unvoiced gaps shorter than this stay inside a note
        double minNoteSeconds = 0.05;
        double smoothingSeconds = 0.12;   // ~ one vibrato cycle; removes modulation before splitting
        double splitThreshold = 0.7;      // semitones away from the current note centre ...
        double splitHoldSeconds = 0.05;   // ... sustained for this long starts a new note
    };

    NoteSegmenter() = default;
    explicit NoteSegmenter (Params p) : params (p) {}

    NoteList segment (const PitchTrack& track) const;

private:
    Params params;
};

} // namespace cantor
