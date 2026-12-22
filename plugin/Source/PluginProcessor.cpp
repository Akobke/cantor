#include "PluginProcessor.h"
#include "PluginEditor.h"
#include "cantor/AnalysisFile.h"

#include <cstring>

namespace
{
    /** The sound source a saved state's notes were detected with: they fit no other. While a recording is
        missing the source may be switched, and the notes are kept in case it is switched back. */
    juce::var notesSourceOf (const juce::ValueTree& state)
    {
        return state.getProperty ("notesSource", state.getProperty ("soundSource", "voice"));
    }

    constexpr int timerHz = 20;
    constexpr double fadeSeconds = 0.008;      // between two renders of a take, or playing and not
    constexpr double edgeSeconds = 0.005;      // between the input and the take where the take starts and ends
    constexpr int offlineWaitMs = 120000;      // longest an offline render waits for an analysis

    /** The file name in a path written on any system. */
    juce::String fileNameOf (const juce::String& path)
    {
        return juce::File::createLegalFileName (path.fromLastOccurrenceOf ("/", false, false).fromLastOccurrenceOf ("\\", false, false));
    }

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
    // The jobs refer to this object, so there is no giving up on them.
    while (exportPool.getNumJobs() > 0)
        juce::Thread::sleep (5);
}

juce::String CantorAudioProcessor::writeRenderedTake (const TakeData& t, const cantor::NoteList& notes, const juce::File& file)
{
    const auto& a = t.analysis;
    ChannelPair audio;
    audio.left = cantor::render (t.channel (0).data(), (int64_t) t.channel (0).size(), a.track, a.marks, notes);
    if (t.isStereo())
        audio.right = cantor::render (t.right.data(), (int64_t) t.right.size(), a.track, a.marks, notes);
    float peak = 0.0f;
    for (const auto* channel : { &audio.left, &audio.right })
        for (const float v : *channel)
            peak = std::max (peak, std::abs (v));
    return AudioFiles::writeWav (file, audio, t.sampleRate, peak > 1.0f ? 32 : 24);
}

void CantorAudioProcessor::exportAudio (const juce::File& file, std::function<void (const juce::String&)> done)
{
    auto exported = take;
    if (exported == nullptr)
    {
        if (done) done ("no take to export");
        return;
    }
    ++audioExports;
    exportPool.addJob ([this, exported, n = notes, file, done = std::move (done)]
    {
        auto error = writeRenderedTake (*exported, n, file);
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
    stopVoices();
    // A recording has one sample rate: a change ends it here, with everything up to now.
    if (std::abs (engine.getRate() - sampleRate) > 1e-6)
    {
        auto expected = Transfer::recording;
        if (transfer.compare_exchange_strong (expected, Transfer::idle))
        {
            captureEnded.store (true);
            flushEndedCapture(); // before the new rate: its position is in samples of the old one
        }
    }
    engine.prepare (sampleRate);
    fadeScratch.setSize (2, std::max (64, samplesPerBlock), false, false, true);
    fadeLength = fadeDone = std::max (1, (int) (fadeSeconds * sampleRate));
    edgeLength = std::max (1, (int) (edgeSeconds * sampleRate));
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
    inTransfer.store (true); // before reading `transfer`: see waitForAudioThread
    auto state = transfer.load();
    const bool transferring = state != Transfer::idle;
    if (transferring)
    {
        // Ends the recording, unless the message thread just did.
        auto end = [&]
        {
            auto expected = Transfer::recording;
            if (transfer.compare_exchange_strong (expected, Transfer::idle))
                captureEnded.store (true);
        };

        if (hostPlaying)
        {
            if (state == Transfer::armed)
            {
                captureStart.store (hostPosition);
                expectedCapturePosition = hostPosition;
                if (transfer.compare_exchange_strong (state, Transfer::recording))
                    state = Transfer::recording;
            }

            if (state == Transfer::recording)
            {
                if (hostPosition != expectedCapturePosition)
                {
                    end(); // jump or loop: the take must be contiguous, so it ends here
                }
                else if (numInputs > 0)
                {
                    if (engine.pushCapture (buffer.getReadPointer (0), numInputs > 1 ? buffer.getReadPointer (1) : nullptr, numSamples))
                    {
                        expectedCapturePosition += numSamples;
                    }
                    else
                    {
                        // Lost audio would shift everything after it on the timeline: end the take.
                        captureOverflow.store (true);
                        end();
                    }
                }
            }
        }
        else if (state == Transfer::recording)
        {
            end();
        }
        playhead.store (hostPosition);
    }
    inTransfer.store (false);

    // ---- playback -----------------------------------------------------------
    // An offline render must have the finished edits, not whatever is ready so far: it can wait for them.
    if (isNonRealtime() && hostPlaying && ! transferring)
        if (const auto job = engine.jobsPosted(); job != offlineWaits && ! engine.waitUntilUpToDate (offlineWaitMs))
            offlineWaits = job;

    const bool preview = ! transferring && ! hostPlaying && previewPlaying.load();
    const int64_t position = preview ? previewPosition.load() : hostPosition;
    if (hostPlaying || preview)
        playhead.store (position);

    chooseVoice (hostPlaying || preview, preview, transferring, position); // while recording the input passes through
    playVoices (buffer);

    if (const float peak = buffer.getMagnitude (0, numSamples); peak > outputPeak.load (std::memory_order_relaxed))
        outputPeak.store (peak, std::memory_order_relaxed);

    if (preview)
    {
        if (voice.audio != nullptr && voice.position >= voice.audio->timelineStart + voice.audio->length)
            previewPlaying.store (false);
        // Unless the user moved it meanwhile.
        auto expected = position;
        previewPosition.compare_exchange_strong (expected, position + numSamples);
    }
}

void CantorAudioProcessor::stopVoices() noexcept
{
    engine.playback.releaseAll();
    midiPreview.releaseAll();
    voice = fadingVoice = {};
    fadeDone = fadeLength;
}

/** Decides what this block plays, and starts a fade when that differs from what was playing. */
void CantorAudioProcessor::chooseVoice (bool playing, bool preview, bool useInput, int64_t position) noexcept
{
    using Rendered = Published<RenderedTake>;
    using Midi = Published<MidiPreviewBuffer>;
    const bool continues = playing == voice.playing && (! playing || (preview == voice.preview && position == voice.position));
    if (fadeDone < fadeLength && continues)
        return; // one change at a time: a newer render waits until this fade is over

    Voice next { nullptr, playing, preview, position };
    if (playing && ! useInput)
    {
        // The MIDI preview is used only once it belongs to the current take (a rate change or new take
        // plays the vocal until the preview thread has caught up).
        if (midiPreviewOn.load())
        {
            const auto* midi = midiPreview.holdLatest (Midi::probe);
            if (midi != nullptr && midi->takeSerial == takeSerial.load())
                next.audio = midi;
            else
                midiPreview.release (Midi::probe);
        }
        if (next.audio == nullptr)
            next.audio = engine.playback.holdLatest (Rendered::probe);
    }

    if (continues && next.audio == voice.audio)
    {
        engine.playback.release (Rendered::probe);
        midiPreview.release (Midi::probe);
        return;
    }

    // The host's own starts, stops and jumps are immediate, as on every other track.
    const bool hostBefore = voice.playing && ! voice.preview, hostNow = playing && ! preview;
    const bool fade = hostBefore || hostNow ? continues : true;
    if (fade)
    {
        engine.playback.move (Rendered::current, Rendered::outgoing);
        midiPreview.move (Midi::current, Midi::outgoing);
        fadingVoice = voice;
        fadeDone = 0;
    }
    else
    {
        engine.playback.release (Rendered::outgoing);
        midiPreview.release (Midi::outgoing);
        fadingVoice = {};
        fadeDone = fadeLength;
    }
    engine.playback.move (Rendered::probe, Rendered::current);
    midiPreview.move (Midi::probe, Midi::current);
    voice = next;
}

/** `buffer` holds the input on entry. */
void CantorAudioProcessor::playVoices (juce::AudioBuffer<float>& buffer) noexcept
{
    const int numSamples = buffer.getNumSamples(), numChannels = std::min (2, buffer.getNumChannels());
    const int chunk = fadeScratch.getNumSamples();
    float* out[2] = {};
    for (int done = 0; done < numSamples && numChannels > 0;)
    {
        for (int ch = 0; ch < numChannels; ++ch)
            out[ch] = buffer.getWritePointer (ch, done);
        const bool fading = fadeDone < fadeLength && chunk > 0;
        const int n = fading ? std::min ({ numSamples - done, chunk, fadeLength - fadeDone }) : numSamples - done;
        if (fading)
        {
            float* const* old = fadeScratch.getArrayOfWritePointers();
            for (int ch = 0; ch < numChannels; ++ch)
                juce::FloatVectorOperations::copy (old[ch], out[ch], n);
            addVoice (fadingVoice, old, numChannels, n);
            fadingVoice.position += n;
            addVoice (voice, out, numChannels, n);
            for (int ch = 0; ch < numChannels; ++ch)
                for (int i = 0; i < n; ++i)
                    out[ch][i] = old[ch][i] + (out[ch][i] - old[ch][i]) * (float) (fadeDone + i + 1) / (float) fadeLength;
            fadeDone += n;
            if (fadeDone >= fadeLength)
            {
                engine.playback.release (Published<RenderedTake>::outgoing);
                midiPreview.release (Published<MidiPreviewBuffer>::outgoing);
                fadingVoice = {};
            }
        }
        else
        {
            addVoice (voice, out, numChannels, n);
        }
        voice.position += n;
        done += n;
    }
}

/** Puts a voice's next samples over the input in `channels`. Outside the take the host's audio passes
    through; the preview, which has no host audio of its own, is silent there. */
void CantorAudioProcessor::addVoice (const Voice& v, float* const* channels, int numChannels, int numSamples) const noexcept
{
    if (! v.playing || (v.audio == nullptr && ! v.preview))
        return;
    if (v.preview)
        for (int ch = 0; ch < numChannels; ++ch)
            juce::FloatVectorOperations::clear (channels[ch], numSamples);
    if (v.audio == nullptr)
        return;

    const auto& a = *v.audio;
    const int64_t offset = v.position - a.timelineStart; // take sample at channels[..][0]
    const auto begin = std::clamp<int64_t> (-offset, 0, numSamples), end = std::clamp<int64_t> (a.length - offset, begin, numSamples);
    const auto edge = std::min<int64_t> (edgeLength, a.length / 2);
    // [begin, bodyBegin) and [bodyEnd, end) blend with what is there already.
    const auto bodyBegin = std::clamp<int64_t> (edge - offset, begin, end), bodyEnd = std::clamp<int64_t> (a.length - edge - offset, bodyBegin, end);
    const bool toMono = numChannels == 1 && a.isStereo();
    for (int ch = 0; ch < numChannels; ++ch)
    {
        auto* out = channels[ch];
        auto at = [&] (int64_t i) { return toMono ? 0.5f * (a.sample (0, i) + a.sample (1, i)) : a.sample (ch, i); };
        auto blend = [&] (int64_t from, int64_t to)
        {
            for (auto i = from; i < to; ++i)
            {
                const auto t = offset + i;
                const auto gain = (float) (std::min (t, a.length - 1 - t) + 1) / (float) (edge + 1);
                out[i] += gain * (at (t) - out[i]);
            }
        };
        blend (begin, bodyBegin);
        if (toMono)
            for (auto i = bodyBegin; i < bodyEnd; ++i)
                out[i] = at (offset + i);
        else if (bodyEnd > bodyBegin)
            a.copyTo (out + bodyBegin, ch, offset + bodyBegin, bodyEnd - bodyBegin);
        blend (bodyEnd, end);
    }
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
            // Always, also when they look the same: an edit from before the conversion may still be on its way to
            // the worker, and the last word must be the notes shown. Costs nothing when nothing changed.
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
    if (isCapturing())
        return "Transfer: recording...";
    if (isTransferArmed())
        return "Transfer armed: start host playback";
    auto s = engine.getStatus();
    if (captureOverflow.load())
        s << " (capture overflow: audio was lost)";
    return s;
}

juce::String CantorAudioProcessor::getWarning() const
{
    const auto error = engine.getSaveError();
    if (error.isNotEmpty())
        return "Recording NOT saved: " + error + ". Trying again...";
    const auto damaged = engine.getDamagedFile();
    return damaged.isEmpty() ? juce::String() : "Part of the recording is missing: " + damaged + " is cut off";
}

void CantorAudioProcessor::notesChanged()
{
    engine.requestRender (notes, take);
    if (midiPreviewOn.load())
        updateMidiPreview();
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

void CantorAudioProcessor::waitForAudioThread() const
{
    // The audio thread sets `inTransfer` before it reads `transfer`, which has just been changed here: once the
    // flag is clear, whatever it does next sees the change. The limit is for a host that stalls mid-block.
    for (int i = 0; inTransfer.load() && i < 200; ++i)
        juce::Thread::sleep (1);
}

void CantorAudioProcessor::setTransferArmed (bool armed)
{
    if (armed == isTransferArmed())
        return;

    if (armed)
    {
        waitForAudioThread();
        flushEndedCapture(); // a recording that ended moments ago must not end the new one at the next tick
        captureOverflow.store (false);
        previewPlaying.store (false);
        engine.beginCapture();
        transfer.store (Transfer::armed);
    }
    else
    {
        const auto before = transfer.exchange (Transfer::idle);
        waitForAudioThread();
        if (before == Transfer::recording)
            captureEnded.store (true);
        else if (before == Transfer::armed)
            engine.cancelCapture();
    }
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

void CantorAudioProcessor::writeSettings (juce::ValueTree& state) const
{
    const auto scale = getScale();
    state.setProperty ("scaleType", (int) scale.type, nullptr);
    state.setProperty ("scaleRoot", scale.root, nullptr);
    state.setProperty ("scaleCustom", (int) scale.customMask, nullptr);
    state.setProperty ("midiBendRange", midiBendRange.load(), nullptr);
    state.setProperty ("soundSource", getSoundSource() == cantor::SoundSource::whistle ? "whistle" : "voice", nullptr);
    state.setProperty ("midiInstrument", getMidiInstrument() == cantor::MidiInstrument::bass ? "bass" : "asSung", nullptr);
    state.setProperty ("keepAudio", keepAudio.load(), nullptr);
}

void CantorAudioProcessor::getStateInformation (juce::MemoryBlock& destData)
{
    juce::ValueTree state ("CantorState");
    state.setProperty ("version", stateVersion, nullptr);
    writeSettings (state);

    // Encoding the recording takes a while: before the lock.
    std::shared_ptr<const TakeData> shown;
    {
        const juce::ScopedLock l (stateLock);
        if (! restored.isValid())
            shown = take;
    }
    std::shared_ptr<const EmbeddedTake> copy;
    if (shown != nullptr && (keepAudio.load() || engine.isUnsaved (shown->file))) // not on disk: the project is the only safe place
        copy = embeddedCopy (*shown);

    const juce::ScopedLock l (stateLock);
    if (restored.isValid())
    {
        for (const char* name : { "takeFile", "timelineStart", "sampleRate", "analysis", "audio", "audioGain", "audioLength", "analysisData" })
            if (restored.hasProperty (name))
                state.setProperty (name, restored[name], nullptr);
        if (const auto saved = restored.getChildWithName ("Notes"); saved.isValid())
        {
            state.appendChild (saved.createCopy(), nullptr);
            state.setProperty ("notesSource", notesSourceOf (restored), nullptr);
        }
    }
    else if (take != nullptr && take->generation >= restoreGeneration.load())
    {
        state.setProperty ("takeFile", take->file.getFullPathName(), nullptr);
        state.setProperty ("timelineStart", (juce::int64) take->timelineStart, nullptr);
        state.setProperty ("sampleRate", take->sampleRate, nullptr);
        if (take->analysisId.isNotEmpty())
            state.setProperty ("analysis", take->analysisId, nullptr);
        if (copy != nullptr && shown == take && ! copy->audio.isEmpty())
        {
            state.setProperty ("audio", copy->audio, nullptr);
            state.setProperty ("audioGain", copy->gain, nullptr);
            state.setProperty ("audioLength", copy->length, nullptr);
            state.setProperty ("analysis", copy->analysisId, nullptr);
            state.setProperty ("analysisData", copy->analysis, nullptr);
        }
        TakeEngine::markUsed (take->file, take->analysisId);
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
    restoreState (state);
}

bool CantorAudioProcessor::isRecordingMissing() const
{
    const juce::ScopedLock l (stateLock);
    return restored.isValid() && ! engine.isBusy() && getStatus().startsWith ("Could not read");
}

bool CantorAudioProcessor::locateRecording (const juce::File& file)
{
    juce::ValueTree state;
    {
        const juce::ScopedLock l (stateLock);
        if (! restored.isValid())
            return false;
        state = restored.createCopy();
    }
    state.setProperty ("notesSource", notesSourceOf (state), nullptr);
    writeSettings (state); // as they are now: they may have been changed since the project was opened
    state.setProperty ("takeFile", file.getFullPathName(), nullptr);
    restoreState (state);
    return true;
}

void CantorAudioProcessor::setKeepAudioInProject (bool keep)
{
    if (keepAudio.exchange (keep) != keep)
        updateHostDisplay (ChangeDetails().withNonParameterStateChanged (true));
}

std::shared_ptr<const EmbeddedTake> CantorAudioProcessor::embeddedCopy (const TakeData& t)
{
    const juce::ScopedLock l (embedLock);
    if (embedded == nullptr || embeddedFrom.lock().get() != &t)
    {
        auto e = std::make_shared<EmbeddedTake>();
        AudioFiles::encodeFlac (t.isStereo() ? ChannelPair { t.left, t.right } : ChannelPair { t.audio, {} }, t.sampleRate, *e);
        const auto bytes = cantor::saveAnalysis (t.analysis, { t.sampleRate, (int64_t) t.audio.size(), t.source });
        e->analysis = juce::MemoryBlock (bytes.data(), bytes.size());
        e->analysisId = juce::String (cantor::analysisId (bytes));
        embedded = e;
        embeddedFrom = t.shared_from_this();
    }
    return embedded;
}

void CantorAudioProcessor::restoreState (const juce::ValueTree& state)
{
    setScale ({ (cantor::Scale::Type) juce::jlimit (0, 3, (int) state["scaleType"]), (int) state["scaleRoot"],
                (uint16_t) (int) state.getProperty ("scaleCustom", 0xfff) });
    setMidiBendRange ((int) state.getProperty ("midiBendRange", 2));
    setSoundSource (state.getProperty ("soundSource", "voice").toString() == "whistle" ? cantor::SoundSource::whistle : cantor::SoundSource::voice);
    setMidiInstrument (state.getProperty ("midiInstrument", "asSung").toString() == "bass" ? cantor::MidiInstrument::bass : cantor::MidiInstrument::asSung);

    keepAudio.store (state.getProperty ("keepAudio", false));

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
    // A path from another system is no path here: look for the recording in our own folder. If it is missing
    // there too, the engine's status says so.
    const auto file = juce::File::isAbsolutePath (path) ? juce::File (path) : TakeEngine::takesFolder().getChildFile (fileNameOf (path));
    std::shared_ptr<EmbeddedTake> copy;
    if (const auto* audio = state["audio"].getBinaryData(); audio != nullptr)
    {
        copy = std::make_shared<EmbeddedTake>();
        copy->audio = *audio;
        copy->gain = state.getProperty ("audioGain", 1.0);
        copy->length = (juce::int64) state["audioLength"];
        if (const auto* analysis = state["analysisData"].getBinaryData(); analysis != nullptr)
            copy->analysis = *analysis;
    }

    // Without notes, or with another source's, they are detected.
    const auto savedNotes = notesSourceOf (state) == state.getProperty ("soundSource", "voice") ? state.getChildWithName ("Notes") : juce::ValueTree();
    engine.loadFile (file, (juce::int64) state["timelineStart"], savedNotes.isValid() ? std::optional (notesFromTree (savedNotes)) : std::nullopt, false,
                     generation, (double) state.getProperty ("sampleRate", 0.0), state["analysis"].toString(), copy,
                     state.getProperty ("soundSource", "voice").toString() == "whistle" ? cantor::SoundSource::whistle : cantor::SoundSource::voice);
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
    ~MidiPreviewThread() override { stopping.store (true); stopThread (-1); }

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
            const bool held = out.collect();
            if (! job)
            {
                wait (held ? 250 : -1); // a replaced render is freed once the audio thread has faded it out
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
                next->setChannel (0, cantor::renderMidiPreview (midi, t->sampleRate, job->options.offsetSeconds, length, &stopping));
            }
            out.publish (std::move (next));
            done.store (number);
        }
    }

    Published<MidiPreviewBuffer>& out;
    std::atomic<bool> stopping { false };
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
