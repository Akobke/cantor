#pragma once

#include "cantor/PitchDetector.h"

#include <deque>
#include <memory>
#include <vector>

namespace cantor
{

/** Streaming pitch tracking for live capture (BL-344): the same YIN candidates and path costs as
    PitchDetector, with a fixed-lag Viterbi so a pitch can be shown while the singer is still singing.

    Every frame first appears as *provisional* (the best path so far, may still change) about
    2 hops + half a frame after its centre (~27 ms at 44.1 kHz, minHz 60), and becomes *final*
    `lagSeconds` later. Final frames never change. Notes are segmented from the final frames and
    are provisional too: the offline analysis of the whole take replaces them when recording stops.
    Not real-time safe (allocates): run it on a worker thread, never on the audio thread. */
class LivePitchTracker
{
public:
    struct Params
    {
        PitchDetector::Params detector;
        double lagSeconds = 0.06;        // fixed-lag Viterbi look-ahead before a frame is final
        // As NoteSegmenter's defaults, so live notes look like the final ones.
        double minNoteSeconds = 0.05;    // shorter notes are dropped
        double gapSeconds = 0.03;        // unvoiced gaps at least this long end a note
        double splitSemitones = 0.7;     // a held move this far from the note's median starts a new note
        double splitHoldSeconds = 0.05;
        double smoothingSeconds = 0.12;  // trailing mean over ~ one vibrato cycle before the split test
        double clearPitch = 0.9;         // a note's 90th-percentile confidence must reach this ...
        double clearPitchLow = 0.8;      // ... or this below lowPitchHz (unclear sounds: breath, speech noise)
        double lowPitchHz = 250.0;
    };

    struct Note
    {
        int64_t startFrame = 0, endFrame = 0; // [start, end) in frames
        double midi = 0.0;                     // median of the note's frames
        bool open = false;                     // still being sung
    };

    explicit LivePitchTracker (double sampleRate);
    LivePitchTracker (double sampleRate, Params);
    ~LivePitchTracker();

    /** Feeds the next input samples (any block size; results do not depend on it). */
    void push (const float* samples, int numSamples);
    /** Forgets everything: the next sample pushed is sample 0. */
    void reset();

    double getSampleRate() const { return rate; }
    int getHop() const { return hop; }
    int64_t samplesPushed() const { return pushed; }

    /** Final pitch per frame in MIDI (0 = unvoiced); frame i is centred on sample i * hop. Never revised. */
    const std::vector<float>& finalFrames() const { return finals; }
    /** Provisional pitch of the frames after the final ones, newest last (0 = unvoiced). */
    std::vector<float> provisionalFrames() const;
    /** Notes so far: closed notes, then the open one if any. */
    std::vector<Note> notes() const;

    /** Seconds from a sample entering push() to its frame's first (provisional) pitch, and to final. */
    double provisionalLatencySeconds() const;
    double finalLatencySeconds() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
    Params params;
    double rate;
    int hop;
    int64_t pushed = 0;
    std::vector<float> finals;

    void segment (float midi, float confidence);
    bool isClear (const std::vector<float>& values, const std::vector<float>& confidence) const;
    std::vector<Note> closed;
    Note open;
    bool noteOpen = false;
    std::vector<float> noteValues, noteConfidence;
    int unvoicedRun = 0, deviatingRun = 0;
};

} // namespace cantor
