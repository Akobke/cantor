#pragma once

#include <cmath>
#include <cstdint>
#include <vector>

namespace cantor
{

inline double hzToMidi (double hz)    { return 69.0 + 12.0 * std::log2 (hz / 440.0); }
inline double midiToHz (double midi)  { return 440.0 * std::exp2 ((midi - 69.0) / 12.0); }

/** One analysis frame. f0 == 0 means unvoiced. */
struct PitchFrame
{
    double f0 = 0.0;
    float confidence = 0.0f; // 0..1, 1 - YIN aperiodicity
    float rms = 0.0f;
};

/** Frame i is centred on sample i * hop of the source. */
struct PitchTrack
{
    double sampleRate = 44100.0;
    int hop = 256;
    std::vector<PitchFrame> frames;

    bool isVoiced (size_t i) const          { return i < frames.size() && frames[i].f0 > 0.0; }
    int64_t frameToSample (size_t i) const  { return (int64_t) i * hop; }
    double sampleToFrame (double s) const   { return s / hop; }

    /** MIDI pitch of a voiced frame (undefined for unvoiced frames). */
    double midi (size_t i) const            { return hzToMidi (frames[i].f0); }
};

/** Pitch-synchronous analysis epochs. One per period in voiced regions. */
struct PitchMarks
{
    std::vector<int64_t> positions; // sorted source sample positions
};

} // namespace cantor
