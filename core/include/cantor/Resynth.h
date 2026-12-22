#pragma once

#include "cantor/PitchCurve.h"
#include "cantor/PitchDetector.h"

namespace cantor
{

/** Pitch-synchronous epochs for every voiced region, tracked period-to-period by cross-correlation to
    a fraction of a sample, and held near the waveform peak by a slow pull. */
PitchMarks findPitchMarks (const float* samples, int64_t numSamples, const PitchTrack& track, CancelFlag cancel = nullptr);

/** Everything analysis produces for one take of source audio. */
struct Analysis
{
    PitchTrack track;
    PitchMarks marks;
    NoteList notes;
};

Analysis analyse (const float* samples, int64_t numSamples, double sampleRate, SoundSource source = SoundSource::voice,
                  CancelFlag cancel = nullptr);

/** TD-PSOLA resynthesis (DECISIONS D-003). Voiced grains (2 periods, centred on pitch
    marks) are re-spaced to the edited pitch, which preserves formants. Unvoiced audio is
    copied through unchanged. Muted notes are silenced with short fades.
    The output has the same length and timing as the source. */
std::vector<float> render (const float* samples, int64_t numSamples, const PitchTrack& track,
                           const PitchMarks& marks, const NoteList& notes,
                           const PitchCurveParams& curveParams = {}, CancelFlag cancel = nullptr);

struct SampleRange { int64_t start, end; };

/** Updates `audio`, which must hold render() of `before`, to render() of `after`, recomputing
    only the phrases that changed. Returns the range that was rewritten. */
SampleRange renderChanges (const float* samples, int64_t numSamples, const PitchTrack& track, const PitchMarks& marks,
                           const NoteList& before, const NoteList& after, std::vector<float>& audio,
                           const PitchCurveParams& curveParams = {}, CancelFlag cancel = nullptr);

} // namespace cantor
