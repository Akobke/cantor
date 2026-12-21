#include "PluginProcessor.h"
#include "PluginEditor.h"

#include <cstring>

namespace
{
    constexpr int timerHz = 20;

    uint64_t bitsOf (double d) { uint64_t u; std::memcpy (&u, &d, sizeof u); return u; }
    double doubleFromBits (uint64_t u) { double d; std::memcpy (&d, &u, sizeof d); return d; }

    juce::ValueTree notesToTree (const cantor::NoteList& notes)
    {
        juce::ValueTree tree ("Notes");
        for (const auto& n : notes)
        {
            juce::ValueTree t ("Note");
            t.setProperty ("id", (int) n.id, nullptr);
            t.setProperty ("start", (juce::int64) n.start, nullptr);
            t.setProperty ("end", (juce::int64) n.end, nullptr);
            t.setProperty ("originalPitch", n.originalPitch, nullptr);
            t.setProperty ("originalPitchBits", juce::String::toHexString ((juce::int64) bitsOf (n.originalPitch)), nullptr);
            t.setProperty ("pitchShift", n.pitchShift, nullptr);
            t.setProperty ("driftCorrection", n.driftCorrection, nullptr);
            t.setProperty ("modulationScale", n.modulationScale, nullptr);
            t.setProperty ("muted", n.muted, nullptr);
            if (n.isRetimed())
            {
                t.setProperty ("outStart", (juce::int64) n.outputStart(), nullptr);
                t.setProperty ("outEnd", (juce::int64) n.outputEnd(), nullptr);
            }
            tree.appendChild (t, nullptr);
        }
        return tree;
    }

    cantor::NoteList notesFromTree (const juce::ValueTree& tree)
    {
        cantor::NoteList notes;
        for (const auto& t : tree)
        {
            cantor::Note n;
            n.id = (uint32_t) (int) t["id"];
            n.start = (juce::int64) t["start"];
            n.end = (juce::int64) t["end"];
            n.originalPitch = t["originalPitch"];
            if (t.hasProperty ("originalPitchBits")) // exact; the decimal text drops the last bit
                n.originalPitch = doubleFromBits ((uint64_t) t["originalPitchBits"].toString().getHexValue64());
            n.pitchShift = t["pitchShift"];
            n.driftCorrection = t["driftCorrection"];
            n.modulationScale = t.getProperty ("modulationScale", 1.0);
            n.muted = t["muted"];
            if (t.hasProperty ("outStart") && t.hasProperty ("outEnd")
                && (juce::int64) t["outEnd"] > (juce::int64) t["outStart"])
            {
                n.outStart = (juce::int64) t["outStart"];
                n.outEnd = (juce::int64) t["outEnd"];
            }
            if (n.end > n.start)
                notes.push_back (n);
        }
        std::sort (notes.begin(), notes.end(), [] (const auto& a, const auto& b) { return a.start < b.start; });
        return notes;
    }
}

CantorAudioProcessor::CantorAudioProcessor()
    : AudioProcessor (BusesProperties()
                          .withInput ("Input", juce::AudioChannelSet::stereo(), true)
                          .withOutput ("Output", juce::AudioChannelSet::stereo(), true))
{
    startTimerHz (timerHz);
}

CantorAudioProcessor::~CantorAudioProcessor()
{
    stopTimer();
    // Let every export the user started finish (queued ones too): never lose one or leave a half-written file.
    for (const auto deadline = juce::Time::getMillisecondCounter() + 120000;
         exportPool.getNumJobs() > 0 && juce::Time::getMillisecondCounter() < deadline;)
        juce::Thread::sleep (5);
    exportPool.removeAllJobs (true, 1000);
}

juce::String CantorAudioProcessor::writeRenderedTake (const TakeData& t, const cantor::NoteList& notes, const juce::File& file)
{
    const auto& a = t.analysis;
    const auto audio = cantor::render (t.audio.data(), (int64_t) t.audio.size(), a.track, a.marks, notes);
    float peak = 0.0f;
    for (const float v : audio)
        peak = std::max (peak, std::abs (v));
    const int bits = peak > 1.0f ? 32 : 24;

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
        std::unique_ptr<juce::AudioFormatWriter> writer (wav.createWriterFor (stream.get(), t.sampleRate, 1, bits, {}, 0));
        if (writer == nullptr)
            return "cannot write a WAV at " + juce::String (t.sampleRate) + " Hz";
        stream.release(); // owned by the writer now
        bool ok = true;
        for (size_t at = 0; ok && at < audio.size(); at += 65536)
        {
            const float* chunk[] = { audio.data() + at };
            ok = writer->writeFromFloatArrays (chunk, 1, (int) std::min<size_t> (65536, audio.size() - at));
        }
        if (! ok || ! writer->flush())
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

void CantorAudioProcessor::exportAudio (const juce::File& file, std::function<void (const juce::String&)> done)
{
    auto shown = take;
    if (shown == nullptr)
    {
        if (done) done ("no take to export");
        return;
    }
    ++audioExports;
    exportPool.addJob ([this, shown, n = notes, file, done = std::move (done)]
    {
        auto error = writeRenderedTake (*shown, n, file);
        --audioExports;
        juce::MessageManager::callAsync ([done, error] { if (done) done (error); });
    });
}

bool CantorAudioProcessor::isBusesLayoutSupported (const BusesLayout& layouts) const
{
    const auto out = layouts.getMainOutputChannelSet();
    if (out != juce::AudioChannelSet::mono() && out != juce::AudioChannelSet::stereo())
        return false;
    return layouts.getMainInputChannelSet() == out;
}

void CantorAudioProcessor::prepareToPlay (double sampleRate, int samplesPerBlock)
{
    engine.prepare (sampleRate);
    monoScratch.setSize (1, samplesPerBlock, false, false, true);
}

void CantorAudioProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&)
{
    juce::ScopedNoDenormals noDenormals;
    const int numSamples = buffer.getNumSamples();
    const int numChannels = buffer.getNumChannels();
    const int numInputs = getTotalNumInputChannels();

    for (int ch = numInputs; ch < numChannels; ++ch)
        buffer.clear (ch, 0, numSamples);

    bool hostPlaying = false;
    int64_t hostPosition = 0;
    if (auto* ph = getPlayHead())
    {
        if (auto pos = ph->getPosition())
        {
            hostPlaying = pos->getIsPlaying();
            hostPosition = pos->getTimeInSamples().orFallback (0);
            if (auto bpm = pos->getBpm(); bpm && *bpm > 1.0)
                hostBpm.store (*bpm);
            if (auto sig = pos->getTimeSignature(); sig && sig->numerator > 0 && sig->denominator > 0)
            {
                hostNumerator.store (sig->numerator);
                hostDenominator.store (sig->denominator);
            }
        }
    }

    // ---- transfer -----------------------------------------------------------
    if (transferArmed.load())
    {
        if (hostPlaying)
        {
            if (! capturing.load())
            {
                capturing.store (true);
                captureStart.store (hostPosition);
                expectedCapturePosition = hostPosition;
            }

            if (hostPosition != expectedCapturePosition)
            {
                // Jump or loop: the take must be contiguous, so end it here.
                transferArmed.store (false);
                capturing.store (false);
                captureEnded.store (true);
            }
            else if (numInputs > 0)
            {
                // Hosts may send blocks larger than announced: capture in scratch-sized chunks.
                auto* mono = monoScratch.getWritePointer (0);
                const int chunkSize = std::max (1, monoScratch.getNumSamples());
                for (int start = 0; start < numSamples; start += chunkSize)
                {
                    const int n = std::min (chunkSize, numSamples - start);
                    juce::FloatVectorOperations::copy (mono, buffer.getReadPointer (0, start), n);
                    for (int ch = 1; ch < numInputs; ++ch)
                        juce::FloatVectorOperations::add (mono, buffer.getReadPointer (ch, start), n);
                    if (numInputs > 1)
                        juce::FloatVectorOperations::multiply (mono, 1.0f / (float) numInputs, n);

                    if (! engine.pushCapture (mono, n))
                    {
                        // Lost audio would shift everything after it on the timeline: end the take.
                        captureOverflow.store (true);
                        transferArmed.store (false);
                        capturing.store (false);
                        captureEnded.store (true);
                        break;
                    }
                }
                expectedCapturePosition += numSamples;
            }
        }
        else if (capturing.load())
        {
            transferArmed.store (false);
            capturing.store (false);
            captureEnded.store (true);
        }

        playhead.store (hostPosition);
        return; // pass input through while recording
    }

    // ---- playback -----------------------------------------------------------
    const bool preview = ! hostPlaying && previewPlaying.load();
    int64_t position = hostPosition;
    if (preview)
        position = previewPosition.load();

    if (hostPlaying || preview)
        playhead.store (position);

    // The preview is used only once it belongs to the current take (a rate change or new take
    // plays the vocal until the preview thread has caught up).
    const MidiPreviewBuffer* midiRendered = midiPreviewOn.load() ? midiPreview.acquire() : nullptr;
    if (midiRendered != nullptr && midiRendered->takeSerial != takeSerial.load())
    {
        midiPreview.release();
        midiRendered = nullptr;
    }
    const RenderedTake* rendered = midiRendered != nullptr ? midiRendered : engine.acquire();
    if (rendered != nullptr && (hostPlaying || preview))
    {
        const auto& audio = rendered->audio;
        const int64_t offset = position - rendered->timelineStart;

        for (int i = 0; i < numSamples; ++i)
        {
            const int64_t idx = offset + i;
            const bool inTake = idx >= 0 && idx < (int64_t) audio.size();
            if (! inTake && ! preview)
                continue; // outside the take the host's audio passes through

            const float s = inTake ? audio[(size_t) idx] : 0.0f;
            for (int ch = 0; ch < numChannels; ++ch)
                buffer.setSample (ch, i, s);
        }

        if (preview && offset + numSamples >= (int64_t) audio.size())
            previewPlaying.store (false);
    }
    else if (preview)
    {
        buffer.clear();
    }
    if (midiRendered != nullptr)
        midiPreview.release();
    else
        engine.release();

    if (preview)
        previewPosition.store (position + numSamples);
}

void CantorAudioProcessor::timerCallback()
{
    if (flushEndedCapture())
        sendChangeMessage();

    if (take != nullptr && take->generation < restoreGeneration.load())
    {
        const juce::ScopedLock l (stateLock);
        take.reset();
        ++takeSerial; // a preview of the dropped take must not play while its render finishes
        notes.clear();
        gestureStart.reset();
        history.clear();
        sendChangeMessage();
    }

    auto result = engine.popResult();
    if (result && result->take->generation < restoreGeneration.load())
    {
        if (result->ownsFile) // never shown, so nothing refers to it
            result->take->file.deleteFile();
        result.reset();
    }
    if (result)
    {
        const juce::ScopedLock l (stateLock); // a save sees the restored state or the new take, never neither
        restored = {};
        if (take != nullptr && take->id == result->take->id && result->reanalysed)
        {
            // Analysed again for a new sound source: the notes are detected afresh (the old ones
            // belong to the old pitch track).
            take = result->take;
            ++takeSerial;
            notes = std::move (result->notes);
            gestureStart.reset();
            history.clear();
        }
        else if (take != nullptr && take->id == result->take->id)
        {
            // The same take at a new sample rate: convert the notes as they are now, including
            // edits made while the conversion was running.
            auto convert = [ratio = result->take->sampleRate / take->sampleRate] (cantor::NoteList& list)
            {
                for (auto& n : list)
                    n.scaleTimes (ratio);
            };
            history.transform (convert);
            convert (notes);
            if (gestureStart)
                convert (*gestureStart);
            take = result->take;
            ++takeSerial;
            if (notes != result->notes)
                engine.requestRender (notes, take);
        }
        else
        {
            take = result->take;
            ++takeSerial;
            notes = std::move (result->notes);
            gestureStart.reset();
            history.clear();
        }
        sendChangeMessage();
    }

    if (midiPreviewOn.load())
        updateMidiPreview(); // also with the editor closed: new take, rate change, restore

    if (getStatus() != lastStatus)
    {
        lastStatus = getStatus();
        sendChangeMessage();
    }
}

juce::String CantorAudioProcessor::getStatus() const
{
    if (capturing.load())
        return "Transfer: recording...";
    if (transferArmed.load())
        return "Transfer armed: start host playback";
    auto s = engine.getStatus();
    if (captureOverflow.load())
        s << " (capture overflow: audio was lost)";
    return s;
}

void CantorAudioProcessor::notesChanged()
{
    engine.requestRender (notes, take);
    sendChangeMessage();
}

bool CantorAudioProcessor::applyEdit (const std::function<bool (cantor::NoteList&)>& edit)
{
    auto edited = notes;
    if (! edit (edited) || edited == notes)
        return false;
    gestureStart.reset();
    history.push (notes);
    {
        const juce::ScopedLock l (stateLock);
        notes = std::move (edited);
    }
    notesChanged();
    return true;
}

void CantorAudioProcessor::beginGesture()
{
    gestureStart = notes;
    gestureTake = take != nullptr ? std::optional<juce::Uuid> (take->id) : std::nullopt;
}

void CantorAudioProcessor::updateDuringGesture (const cantor::NoteList& newNotes)
{
    if (newNotes == notes || take == nullptr || (gestureTake && *gestureTake != take->id))
        return; // the take changed during the gesture (restore, load): the gesture is over
    if (gestureStart)
        history.push (*gestureStart);
    gestureStart.reset();
    {
        const juce::ScopedLock l (stateLock);
        notes = newNotes;
    }
    notesChanged();
}

bool CantorAudioProcessor::undo()
{
    gestureStart.reset();
    {
        const juce::ScopedLock l (stateLock);
        if (! history.undo (notes))
            return false;
    }
    notesChanged();
    return true;
}

bool CantorAudioProcessor::redo()
{
    gestureStart.reset();
    {
        const juce::ScopedLock l (stateLock);
        if (! history.redo (notes))
            return false;
    }
    notesChanged();
    return true;
}

cantor::Scale CantorAudioProcessor::getScale() const
{
    const auto p = packedScale.load();
    return { (cantor::Scale::Type) (p & 3), (int) ((p >> 4) & 15), (uint16_t) ((p >> 8) & 0xfff) };
}

void CantorAudioProcessor::setScale (const cantor::Scale& s)
{
    packedScale.store ((uint32_t) s.type | (uint32_t) (juce::jlimit (0, 11, s.root) << 4) | (uint32_t) ((s.customMask & 0xfff) << 8));
    sendChangeMessage();
}

void CantorAudioProcessor::setTransferArmed (bool armed)
{
    if (armed == transferArmed.load())
        return;

    if (armed)
    {
        flushEndedCapture(); // a recording that ended moments ago must not end the new one at the next tick
        captureOverflow.store (false);
        previewPlaying.store (false);
        engine.beginCapture();
    }
    else if (capturing.load())
    {
        capturing.store (false);
        captureEnded.store (true);
    }
    else
    {
        engine.cancelCapture();
    }
    transferArmed.store (armed);
    sendChangeMessage();
}

bool CantorAudioProcessor::flushEndedCapture()
{
    // A recording gets its place in the order when it ends, not at the next timer tick: a load or
    // restore that follows it must be newer, or the late recording would replace it.
    const juce::ScopedLock l (orderLock);
    if (! captureEnded.exchange (false))
        return false;
    engine.finishCapture (captureStart.load(), ++lastGeneration);
    return true;
}

void CantorAudioProcessor::loadAudioFile (const juce::File& file)
{
    const juce::ScopedLock l (orderLock); // a recording ending meanwhile is ordered before the load
    flushEndedCapture();
    engine.loadFile (file, 0, std::nullopt, true, ++lastGeneration);
}

void CantorAudioProcessor::setPreviewPlaying (bool shouldPlay)
{
    // Starting outside the take (e.g. after playing to its end) starts from the beginning.
    if (shouldPlay && take != nullptr)
    {
        const auto offset = previewPosition.load() - take->timelineStart;
        if (offset < 0 || offset >= (int64_t) take->audio.size())
            setPreviewPosition (take->timelineStart);
    }
    previewPlaying.store (shouldPlay);
    sendChangeMessage();
}

void CantorAudioProcessor::getStateInformation (juce::MemoryBlock& destData)
{
    juce::ValueTree state ("CantorState");
    state.setProperty ("version", stateVersion, nullptr);
    const auto scale = getScale();
    state.setProperty ("scaleType", (int) scale.type, nullptr);
    state.setProperty ("scaleRoot", scale.root, nullptr);
    state.setProperty ("scaleCustom", (int) scale.customMask, nullptr);
    state.setProperty ("midiBendRange", midiBendRange.load(), nullptr);
    state.setProperty ("soundSource", getSoundSource() == cantor::SoundSource::whistle ? "whistle" : "voice", nullptr);
    state.setProperty ("midiInstrument", getMidiInstrument() == cantor::MidiInstrument::bass ? "bass" : "asSung", nullptr);
    const juce::ScopedLock l (stateLock);
    if (restored.isValid())
    {
        for (const char* name : { "takeFile", "timelineStart", "sampleRate" })
            state.setProperty (name, restored[name], nullptr);
        state.appendChild (restored.getChildWithName ("Notes").createCopy(), nullptr);
    }
    else if (take != nullptr && take->generation >= restoreGeneration.load())
    {
        state.setProperty ("takeFile", take->file.getFullPathName(), nullptr);
        state.setProperty ("timelineStart", (juce::int64) take->timelineStart, nullptr);
        state.setProperty ("sampleRate", take->sampleRate, nullptr);
        state.appendChild (notesToTree (notes), nullptr);
    }

    if (auto xml = state.createXml())
        copyXmlToBinary (*xml, destData);
}

void CantorAudioProcessor::setStateInformation (const void* data, int sizeInBytes)
{
    auto xml = getXmlFromBinary (data, sizeInBytes);
    if (xml == nullptr)
        return;

    const auto state = juce::ValueTree::fromXml (*xml);
    if (! state.hasType ("CantorState") || (int) state["version"] > stateVersion)
        return;

    setScale ({ (cantor::Scale::Type) juce::jlimit (0, 3, (int) state["scaleType"]), (int) state["scaleRoot"],
                (uint16_t) (int) state.getProperty ("scaleCustom", 0xfff) });
    setMidiBendRange ((int) state.getProperty ("midiBendRange", 2));
    setSoundSource (state.getProperty ("soundSource", "voice").toString() == "whistle" ? cantor::SoundSource::whistle : cantor::SoundSource::voice);
    setMidiInstrument (state.getProperty ("midiInstrument", "asSung").toString() == "bass" ? cantor::MidiInstrument::bass : cantor::MidiInstrument::asSung);

    // The restored state replaces whatever was shown or loading, also when it has no take.
    const auto path = state["takeFile"].toString();
    const juce::ScopedLock orderScope (orderLock); // see flushEndedCapture
    flushEndedCapture();
    const uint64_t generation = ++lastGeneration;
    {
        const juce::ScopedLock l (stateLock);
        restored = path.isNotEmpty() ? state.createCopy() : juce::ValueTree();
        restoreGeneration.store (generation);
    }
    engine.clear (generation);
    if (path.isEmpty())
        return;
    const juce::File file (path); // if it is missing, the engine's status says so

    engine.loadFile (file, (juce::int64) state["timelineStart"], notesFromTree (state.getChildWithName ("Notes")), false,
                     generation, (double) state.getProperty ("sampleRate", 0.0));
}

juce::AudioProcessorEditor* CantorAudioProcessor::createEditor()
{
    return new CantorAudioProcessorEditor (*this);
}

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return new CantorAudioProcessor();
}

void CantorAudioProcessor::setMidiBendRange (int semitones)
{
    midiBendRange.store (semitones >= 24 ? 24 : semitones >= 12 ? 12 : 2);
}

std::vector<uint8_t> CantorAudioProcessor::exportMidi (bool musical) const
{
    const auto* t = getTake();
    if (t == nullptr)
        return {};
    cantor::MidiExportOptions o;
    o.mode = musical ? cantor::MidiExportOptions::Mode::musical : cantor::MidiExportOptions::Mode::faithful;
    o.bpm = hostBpm.load();
    o.numerator = hostNumerator.load();
    o.denominator = hostDenominator.load();
    o.offsetSeconds = (double) t->timelineStart / t->sampleRate;
    o.scale = getScale();
    o.bendRangeSemitones = midiBendRange.load();
    cantor::applyInstrument (o, getMidiInstrument());
    return cantor::writeMidiFile (cantor::notesToMidi (t->analysis.track, notes, (int64_t) t->audio.size(), o), o);
}

/** Renders the MIDI preview off the message thread; only the latest request is rendered. */
class CantorAudioProcessor::MidiPreviewThread : private juce::Thread
{
public:
    explicit MidiPreviewThread (Published<MidiPreviewBuffer>& target) : juce::Thread ("Cantor MIDI preview"), out (target) { startThread(); }
    ~MidiPreviewThread() override { stopThread (4000); }

    struct Request
    {
        std::shared_ptr<const TakeData> take;
        uint64_t takeSerial = 0;
        cantor::NoteList notes;
        cantor::MidiExportOptions options;
    };

    void request (Request r)
    {
        {
            const std::lock_guard<std::mutex> l (lock);
            pending = std::move (r);
            ++requested;
        }
        notify();
    }
    bool idle() const { return done.load() == requested.load(); }

private:
    void run() override
    {
        while (! threadShouldExit())
        {
            std::optional<Request> job;
            uint64_t number = 0;
            {
                const std::lock_guard<std::mutex> l (lock);
                job.swap (pending);
                number = requested.load();
            }
            if (! job)
            {
                wait (-1);
                continue;
            }
            std::unique_ptr<MidiPreviewBuffer> next;
            if (const auto& t = job->take; t != nullptr)
            {
                const auto midi = cantor::notesToMidi (t->analysis.track, job->notes, (int64_t) t->audio.size(), job->options);
                // As long as the take, or longer when a quantised note ends after it.
                auto length = (int64_t) t->audio.size();
                for (const auto& n : midi)
                    length = std::max (length, (int64_t) std::ceil ((n.end + 0.03 - job->options.offsetSeconds) * t->sampleRate) + 1);
                next = std::make_unique<MidiPreviewBuffer>();
                next->timelineStart = t->timelineStart;
                next->takeSerial = job->takeSerial;
                next->audio = cantor::renderMidiPreview (midi, t->sampleRate, job->options.offsetSeconds, length);
            }
            out.publish (std::move (next));
            done.store (number);
        }
    }

    Published<MidiPreviewBuffer>& out;
    std::mutex lock;
    std::optional<Request> pending;
    std::atomic<uint64_t> requested { 0 }, done { 0 };
};

void CantorAudioProcessor::setMidiPreview (bool on, bool musical)
{
    midiPreviewMusical = musical;
    midiPreviewOn.store (on);
    if (on)
        updateMidiPreview();
}

void CantorAudioProcessor::updateMidiPreview()
{
    MidiPreviewKey key { take, takeSerial.load(), notes, midiPreviewMusical, hostBpm.load(), packedScale.load(), midiBendRange.load(), midiInstrument.load() };
    if (key == midiPreviewKey)
        return;
    midiPreviewKey = key;
    if (midiPreviewThread == nullptr)
        midiPreviewThread = std::make_unique<MidiPreviewThread> (midiPreview);
    MidiPreviewThread::Request r { take, key.takeSerial, notes, {} };
    r.options.mode = midiPreviewMusical ? cantor::MidiExportOptions::Mode::musical : cantor::MidiExportOptions::Mode::faithful;
    r.options.bpm = hostBpm.load();
    r.options.scale = getScale();
    r.options.bendRangeSemitones = key.bendRange;
    cantor::applyInstrument (r.options, (cantor::MidiInstrument) key.instrument);
    if (take != nullptr)
        r.options.offsetSeconds = (double) take->timelineStart / take->sampleRate;
    midiPreviewThread->request (std::move (r));
}

bool CantorAudioProcessor::waitForMidiPreview (int timeoutMs)
{
    for (int waited = 0; waited < timeoutMs; waited += 5)
    {
        if (midiPreviewThread == nullptr || midiPreviewThread->idle())
            return true;
        juce::Thread::sleep (5);
    }
    return false;
}
