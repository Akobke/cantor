#pragma once

#include "cantor/NoteModel.h"

namespace cantor
{

/** Turns a pitch track into notes: voiced regions (bridging short gaps) are split where
    the vibrato-smoothed pitch moves to a new stable level, and where the level dips between
    two repeated notes of the same pitch. */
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
        double dipDb = 10.0;              // level dip that separates repeated notes ...
        double dipFloorDb = 24.0;         // ... unless a side never gets within this of the phrase peak (reverb tails)
        double dipMinNoteSeconds = 0.08;  // each side of a dip must last this long
        // Confidence a note must reach in its clearest 10 % of frames. Breath resonates in the
        // vocal tract above ~250 Hz; lower pitches can only be the voice, which may be rough.
        double clearPitch = 0.9;
        double clearPitchLow = 0.8;
        double lowPitchHz = 250.0;
        // Breathy singing is unclear but smooth, while the pitch of breath jitters: a longer note
        // also counts when 80 % of its frame-to-frame steps stay this close to the average step
        // around them (the average follows glides and vibrato).
        double smoothStepCents = 13.0;
        double smoothMinSeconds = 0.1;
        // An unclear part joined to a clear note is added to it when it is a slide into or out of the
        // note: at most this long, meeting the note's pitch at the join, centred near it, and smooth
        // (80 % of its frame-to-frame bends stay under slideBendCents; breath jitters).
        double slideMaxSeconds = 0.15;
        double slideJoinSemitones = 2.0;
        double slideRangeSemitones = 7.0;
        double slideBendCents = 100.0;
    };

    NoteSegmenter() = default;
    explicit NoteSegmenter (Params p) : params (p) {}

    NoteList segment (const PitchTrack& track) const;

    /** Removes notes whose pitch is neither clear nor smooth (breath, whisper, noise) and marks their
        frames unvoiced, so they are played back untouched. Such a part that directly joins a clear
        note (a rough slide into or out of a word) is added to that note instead. */
    void rejectUnclear (PitchTrack& track, NoteList& notes) const;

private:
    Params params;
};

} // namespace cantor
