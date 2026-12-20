#pragma once

#include "cantor/Types.h"

namespace cantor
{

/** Monophonic f0 estimation (YIN, de Cheveigné & Kawahara 2002) with an FFT-based
    difference function, parabolic interpolation and light post-processing. */
class PitchDetector
{
public:
    struct Params
    {
        double minHz = 60.0;
        double maxHz = 1100.0;
        double hopSeconds = 0.005;
        double yinThreshold = 0.15;     // first dip below this is taken as the period
        double voicingThreshold = 0.3;  // aperiodicity above this => unvoiced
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
