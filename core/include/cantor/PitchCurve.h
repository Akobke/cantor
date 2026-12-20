#pragma once

#include "cantor/NoteModel.h"

namespace cantor
{

struct PitchCurveParams
{
    double transitionSeconds = 0.04;     // crossfade of the pitch offset between notes
    double driftSmoothingSeconds = 0.4;  // Hann length splitting a note's curve into drift (slow)
                                         // and modulation (fast); first null at 5 Hz
};

/** Per-frame pitch offset in semitones (edited pitch - original pitch) derived from the
    note edits: pitch shift, drift correction and modulation scaling. Offsets are held
    across gaps and crossfaded at note boundaries so transitions stay smooth. */
std::vector<float> computePitchOffsets (const PitchTrack& track, const NoteList& notes,
                                        const PitchCurveParams& params = {});

/** What the singer does around a note's centre. */
struct NoteExpression
{
    double vibratoRate = 0.0;   // Hz, 0 = no vibrato found
    double vibratoDepth = 0.0;  // cents, centre to peak
    double driftCents = 0.0;    // range of the slow pitch movement
};

NoteExpression measureExpression (const PitchTrack& track, const Note& note, const PitchCurveParams& params = {});

} // namespace cantor
