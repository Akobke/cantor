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

ChannelPair AudioFiles::read (const juce::File& file, double& sampleRateOut, bool* cutOff)
{
    if (cutOff != nullptr)
        *cutOff = false;
    juce::AudioFormatManager formats;
    formats.registerBasicFormats();
    std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (file));
    if (reader == nullptr || reader->lengthInSamples <= 0 || reader->numChannels == 0)
        return {};
    sampleRateOut = reader->sampleRate;
    auto audio = readAll (*reader);

    // A half-copied WAV or AIFF still announces its full length, and the reader makes something up for the rest.
    const auto name = reader->getFormatName();
    const auto frame = (juce::int64) reader->numChannels * reader->bitsPerSample / 8;
    if ((name.containsIgnoreCase ("wav") || name.containsIgnoreCase ("aiff")) && frame > 0
        && file.getSize() < reader->lengthInSamples * frame)
    {
        const auto there = (size_t) std::max<juce::int64> (0, (file.getSize() - 128) / frame); // 128: room for the headers
        for (auto* channel : { &audio.left, &audio.right })
            if (channel->size() > there)
                std::fill (channel->begin() + (ptrdiff_t) there, channel->end(), 0.0f);
        if (cutOff != nullptr)
            *cutOff = true;
    }
    return audio;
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
        const auto& output = *stream.release(); // owned by the writer now
        if (! writeAll (*writer, audio) || ! writer->flush() || output.getStatus().failed())
        {
            writer.reset();
            temp.deleteFile();
            return "the disk refused the write (full?)";
        }
    }
    // The last buffer is written on closing, where nobody reports an error: a full disk shows in the size.
    if (temp.getSize() < (juce::int64) audio.size() * (audio.isStereo() ? 2 : 1) * bits / 8 + 44)
    {
        temp.deleteFile();
        return "the disk refused the write (full?)";
    }
    if (! temp.replaceFileIn (file)) // a rename: the old file is there until the new one is
    {
        temp.deleteFile();
        return "cannot replace " + file.getFileName() + " (open in another program?)";
    }
    return {};
}

void AudioFiles::encodeFlac (const ChannelPair& audio, double sampleRate, EmbeddedTake& out)
{
    float peak = 0.0f;
    for (const auto* channel : { &audio.left, &audio.right })
        for (const float v : *channel)
            peak = std::max (peak, std::abs (v));
    out.gain = peak > 0.999f ? (double) peak / 0.999 : 1.0;
    out.length = (juce::int64) audio.size();
    out.audio.reset();
    auto scaled = audio;
    if (out.gain > 1.0)
        for (auto* channel : { &scaled.left, &scaled.right })
            juce::FloatVectorOperations::multiply (channel->data(), (float) (1.0 / out.gain), (int) channel->size());

    juce::FlacAudioFormat flac;
    auto stream = std::make_unique<juce::MemoryOutputStream> (out.audio, false);
    std::unique_ptr<juce::AudioFormatWriter> writer (flac.createWriterFor (stream.get(), sampleRate, audio.isStereo() ? 2u : 1u, 24, {}, 5));
    if (writer == nullptr)
        return;
    stream.release();
    const bool ok = writeAll (*writer, scaled);
    writer.reset(); // finishes the stream
    if (! ok)
        out.audio.reset();
}

ChannelPair AudioFiles::decodeFlac (const EmbeddedTake& in, double& sampleRateOut)
{
    // Everything here comes from a project file, so nothing in it is trusted. Even silence takes FLAC a byte
    // for every few hundred samples.
    if (in.audio.isEmpty() || in.length <= 0 || in.length / 1000 > (juce::int64) in.audio.getSize())
        return {};
    juce::FlacAudioFormat flac;
    std::unique_ptr<juce::AudioFormatReader> reader (flac.createReaderFor (new juce::MemoryInputStream (in.audio, false), true));
    if (reader == nullptr || reader->lengthInSamples != in.length || reader->numChannels < 1 || reader->numChannels > 2
        || ! (reader->sampleRate >= 1000.0 && reader->sampleRate <= 1.0e6))
        return {};
    sampleRateOut = reader->sampleRate;
    auto out = readAll (*reader);
    const double gain = in.gain >= 1.0 && in.gain <= 1000.0 ? in.gain : 1.0; // also refuses NaN
    if (gain > 1.0)
        for (auto* channel : { &out.left, &out.right })
            juce::FloatVectorOperations::multiply (channel->data(), (float) gain, (int) channel->size());
    return out;
}
