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

namespace AudioFiles
{
    /** Reads a mono or stereo file as it is; more channels are mixed to mono. Empty when unreadable. */
    ChannelPair read (const juce::File& file, double& sampleRateOut);

    /** Writes a WAV beside its destination and moves it into place, so a failed write never leaves half a
        file or damages an existing one. Returns an error, empty on success. */
    juce::String writeWav (const juce::File& file, const ChannelPair& audio, double sampleRate, int bits);

    /** 24-bit FLAC in memory, for keeping a recording inside the project. Audio above full scale is turned
        down to fit; `gain` undoes that on decoding. */
    juce::MemoryBlock encodeFlac (const ChannelPair& audio, double sampleRate, double& gain);
    ChannelPair decodeFlac (const juce::MemoryBlock& data, double gain, double& sampleRateOut);
}
