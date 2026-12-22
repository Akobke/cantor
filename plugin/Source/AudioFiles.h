#pragma once

#include <JuceHeader.h>

#include <vector>

/** Mono or stereo audio: `right` is empty for mono. */
struct ChannelPair
{
    std::vector<float> left, right;

    bool empty() const { return left.empty(); }
    size_t size() const { return left.size(); }
    bool isStereo() const { return ! right.empty(); }
    void clear() { left.clear(); right.clear(); }
    /** Two identical channels are mono. */
    void dropIdenticalRight()
    {
        if (left == right)
            right = {};
    }
};

/** A recording and its analysis as they are kept inside a project. */
struct EmbeddedTake
{
    juce::MemoryBlock audio, analysis; // 24-bit FLAC; cantor::saveAnalysis
    juce::String analysisId;
    juce::int64 length = 0;            // samples: a damaged stream that claims another length is refused
    double gain = 1.0;                 // audio above full scale is turned down to fit; this undoes it
};

namespace AudioFiles
{
    /** Reads a mono or stereo file as it is; more channels are mixed to mono. Empty when unreadable.
        `cutOff` tells that an uncompressed file ends before the audio it announces; the rest is silent. */
    ChannelPair read (const juce::File& file, double& sampleRateOut, bool* cutOff = nullptr);

    /** Writes a WAV beside its destination and moves it into place, so a failed write never leaves half a
        file or damages an existing one. What was
        written is checked before the move. Returns an error, empty on success. */
    juce::String writeWav (const juce::File& file, const ChannelPair& audio, double sampleRate, int bits);

    /** Fills in the audio, length and gain of `out`. */
    void encodeFlac (const ChannelPair& audio, double sampleRate, EmbeddedTake& out);
    /** Empty when the data is damaged. */
    ChannelPair decodeFlac (const EmbeddedTake& in, double& sampleRateOut);
}
