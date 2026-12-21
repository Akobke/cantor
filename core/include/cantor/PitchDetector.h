#pragma once

#include "cantor/Types.h"

namespace cantor
{

/** Monophonic f0 estimation (YIN, de Cheveigné & Kawahara 2002) with an FFT-based
    difference function; the pitch path is chosen across frames by a Viterbi search. */
class PitchDetector
{
public:
    struct Params
    {
        double minHz = 60.0;
        double maxHz = 1100.0;
        double hopSeconds = 0.005;
        double voicingThreshold = 0.3;  // sustained aperiodicity above about this => unvoiced
        // Loud frames may be rougher and still count as voice: fast slides into a word and rough
        // attacks measure as aperiodic, while breath is quiet. Frames within loudWithinDb of the
        // take's clear-voice level (90th percentile) use loudVoicingThreshold; the threshold ramps
        // back to voicingThreshold over the next 6 dB down. Takes with too little clear voice to
        // measure a level use voicingThreshold throughout.
        double loudVoicingThreshold = 0.6;
        double loudWithinDb = 10.0;
        double silenceRms = 0.001;      // ~ -60 dBFS
        double minVoicedSeconds = 0.02; // shorter voiced runs are dropped
    };

    PitchDetector() = default;
    explicit PitchDetector (Params p) : params (p) {}

    PitchTrack analyse (const float* samples, int64_t numSamples, double sampleRate) const;

private:
    Params params;
};

} // namespace cantor
