#include "AudioFiles.h"

namespace
{
    bool writeAll (juce::AudioFormatWriter& writer, const ChannelPair& audio)
    {
        for (size_t at = 0; at < audio.size(); at += 65536)
        {
            const float* chunk[] = { audio.left.data() + at, audio.isStereo() ? audio.right.data() + at : nullptr };
            if (! writer.writeFromFloatArrays (chunk, audio.isStereo() ? 2 : 1, (int) std::min<size_t> (65536, audio.size() - at)))
                return false;
        }
        return true;
    }

    ChannelPair readAll (juce::AudioFormatReader& reader)
    {
        const auto length = (int) std::min<juce::int64> (reader.lengthInSamples, std::numeric_limits<int>::max());
        juce::AudioBuffer<float> buffer ((int) reader.numChannels, length);
        if (! reader.read (&buffer, 0, length, 0, true, true))
            return {};
        ChannelPair out;
        const int channels = buffer.getNumChannels();
        if (channels <= 2)
        {
            out.left.assign (buffer.getReadPointer (0), buffer.getReadPointer (0) + length);
            if (channels == 2)
                out.right.assign (buffer.getReadPointer (1), buffer.getReadPointer (1) + length);
            out.dropIdenticalRight();
            return out;
        }
        out.left.assign ((size_t) length, 0.0f);
        for (int ch = 0; ch < channels; ++ch)
            juce::FloatVectorOperations::addWithMultiply (out.left.data(), buffer.getReadPointer (ch), 1.0f / (float) channels, length);
        return out;
    }
}

ChannelPair AudioFiles::read (const juce::File& file, double& sampleRateOut)
{
    juce::AudioFormatManager formats;
    formats.registerBasicFormats();
    std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (file));
    if (reader == nullptr || reader->lengthInSamples <= 0 || reader->numChannels == 0)
        return {};
    sampleRateOut = reader->sampleRate;
    return readAll (*reader);
}

juce::String AudioFiles::writeWav (const juce::File& file, const ChannelPair& audio, double sampleRate, int bits)
{
    if (file.isDirectory())
        return "a folder named " + file.getFileName() + " is in the way";
    if (! file.getParentDirectory().createDirectory())
        return "cannot create " + file.getParentDirectory().getFullPathName();
    // Short, so a long (valid) destination name never makes the temp name too long.
    const auto temp = file.getSiblingFile (".cantor-" + juce::Uuid().toString().substring (0, 12) + ".tmp");
    {
        juce::WavAudioFormat wav;
        auto stream = temp.createOutputStream();
        if (stream == nullptr)
            return "cannot write to " + file.getParentDirectory().getFullPathName();
        std::unique_ptr<juce::AudioFormatWriter> writer (wav.createWriterFor (stream.get(), sampleRate, audio.isStereo() ? 2u : 1u, bits, {}, 0));
        if (writer == nullptr)
        {
            stream.reset();
            temp.deleteFile();
            return "cannot write a WAV at " + juce::String (sampleRate) + " Hz";
        }
        stream.release(); // owned by the writer now
        if (! writeAll (*writer, audio) || ! writer->flush())
        {
            writer.reset();
            temp.deleteFile();
            return "the disk refused the write (full?)";
        }
    }
    if (! temp.moveFileTo (file))
    {
        temp.deleteFile();
        return "cannot replace " + file.getFileName() + " (open in another program?)";
    }
    return {};
}

juce::MemoryBlock AudioFiles::encodeFlac (const ChannelPair& audio, double sampleRate, double& gain)
{
    float peak = 0.0f;
    for (const auto* channel : { &audio.left, &audio.right })
        for (const float v : *channel)
            peak = std::max (peak, std::abs (v));
    gain = peak > 0.999f ? (double) peak / 0.999 : 1.0;
    auto scaled = audio;
    if (gain != 1.0)
        for (auto* channel : { &scaled.left, &scaled.right })
            juce::FloatVectorOperations::multiply (channel->data(), (float) (1.0 / gain), (int) channel->size());

    juce::MemoryBlock data;
    juce::FlacAudioFormat flac;
    auto stream = std::make_unique<juce::MemoryOutputStream> (data, false);
    std::unique_ptr<juce::AudioFormatWriter> writer (flac.createWriterFor (stream.get(), sampleRate, audio.isStereo() ? 2u : 1u, 24, {}, 5));
    if (writer == nullptr)
        return {};
    stream.release();
    const bool ok = writeAll (*writer, scaled);
    writer.reset(); // finishes the stream
    return ok ? data : juce::MemoryBlock();
}

ChannelPair AudioFiles::decodeFlac (const juce::MemoryBlock& data, double gain, double& sampleRateOut)
{
    if (data.isEmpty())
        return {};
    juce::FlacAudioFormat flac;
    std::unique_ptr<juce::AudioFormatReader> reader (flac.createReaderFor (new juce::MemoryInputStream (data, false), true));
    if (reader == nullptr || reader->lengthInSamples <= 0 || reader->numChannels == 0)
        return {};
    sampleRateOut = reader->sampleRate;
    auto out = readAll (*reader);
    if (gain != 1.0)
        for (auto* channel : { &out.left, &out.right })
            juce::FloatVectorOperations::multiply (channel->data(), (float) gain, (int) channel->size());
    return out;
}
