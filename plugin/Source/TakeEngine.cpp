#include "TakeEngine.h"

namespace
{
    constexpr double captureRingSeconds = 30.0; // the worker cannot drain while rendering a long take
    constexpr int workerIntervalMs = 15;
    constexpr int renderCoalesceMs = 30;

    std::vector<float> readMono (const juce::File& file, double& sampleRateOut)
    {
        juce::AudioFormatManager formats;
        formats.registerBasicFormats();
        std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (file));
        if (reader == nullptr || reader->lengthInSamples <= 0)
            return {};

        const auto length = (int) std::min<juce::int64> (reader->lengthInSamples, std::numeric_limits<int>::max());
        juce::AudioBuffer<float> buffer ((int) reader->numChannels, length);
        reader->read (&buffer, 0, length, 0, true, true);

        std::vector<float> mono ((size_t) length, 0.0f);
        const float scale = 1.0f / (float) buffer.getNumChannels();
        for (int ch = 0; ch < buffer.getNumChannels(); ++ch)
            juce::FloatVectorOperations::addWithMultiply (mono.data(), buffer.getReadPointer (ch), scale, length);

        sampleRateOut = reader->sampleRate;
        return mono;
    }

    cantor::NoteList scaleNotes (cantor::NoteList notes, double ratio)
    {
        for (auto& n : notes)
            n.scaleTimes (ratio);
        return notes;
    }

    std::vector<float> resample (const std::vector<float>& in, double fromRate, double toRate)
    {
        if (in.empty() || std::abs (fromRate - toRate) < 1e-6)
            return in;

        const double ratio = fromRate / toRate;
        std::vector<float> out ((size_t) std::llround ((double) in.size() / ratio));
        juce::WindowedSincInterpolator interpolator;
        interpolator.process (ratio, in.data(), out.data(), (int) out.size(), (int) in.size(), 0);
        return out;
    }

    bool writeWav (const juce::File& file, const std::vector<float>& audio, double sampleRate)
    {
        file.getParentDirectory().createDirectory();
        file.deleteFile();
        std::unique_ptr<juce::OutputStream> stream (file.createOutputStream());
        if (stream == nullptr)
            return false;

        juce::WavAudioFormat wav;
        std::unique_ptr<juce::AudioFormatWriter> writer (wav.createWriterFor (stream.get(), sampleRate, 1, 32, {}, 0));
        if (writer == nullptr)
            return false;
        stream.release(); // owned by the writer now

        const float* channels[] = { audio.data() };
        return writer->writeFromFloatArrays (channels, 1, (int) audio.size());
    }
}

TakeEngine::TakeEngine() : juce::Thread ("Cantor worker")
{
    startThread (juce::Thread::Priority::low);
}

TakeEngine::~TakeEngine()
{
    stopThread (5000);
    published.store (nullptr);
}

namespace { juce::File takesFolderOverride; }

void TakeEngine::setTakesFolder (const juce::File& folder) { takesFolderOverride = folder; }

juce::File TakeEngine::takesFolder()
{
    if (takesFolderOverride != juce::File())
        return takesFolderOverride;
    return juce::File::getSpecialLocation (juce::File::userApplicationDataDirectory)
        .getChildFile ("Application Support/Cantor/Takes");
}

void TakeEngine::prepare (double newSampleRate)
{
    // The audio thread is stopped during prepareToPlay, so the ring can be resized here.
    const bool changed = std::abs (sampleRate.exchange (newSampleRate) - newSampleRate) > 1e-6 && prepared.load();
    prepared.store (true);
    {
        std::lock_guard<std::mutex> l (captureLock);
        const int size = (int) (captureRingSeconds * newSampleRate);
        if ((int) captureRing.size() != size)
        {
            captureRing.assign ((size_t) size, 0.0f);
            captureFifo.setTotalSize (size);
        }
        captureFifo.reset();
    }

    if (changed)
    {
        std::lock_guard<std::mutex> l (jobLock);
        pending.conform = true;
        notify();
    }
}

bool TakeEngine::pushCapture (const float* mono, int numSamples) noexcept
{
    if (! capturing.load())
        return true;

    // Check first: a partial scoped write would still commit stale ring data.
    if (captureFifo.getFreeSpace() < numSamples)
        return false;

    const auto scope = captureFifo.write (numSamples);

    std::copy (mono, mono + scope.blockSize1, captureRing.data() + scope.startIndex1);
    std::copy (mono + scope.blockSize1, mono + numSamples, captureRing.data() + scope.startIndex2);
    return true;
}

const RenderedTake* TakeEngine::acquire() noexcept
{
    // Re-check after announcing use so the worker never frees a take we are about to read.
    RenderedTake* p;
    do
    {
        p = published.load();
        audioInUse.store (p);
    } while (p != published.load());
    return p;
}

void TakeEngine::beginCapture()
{
    {
        std::lock_guard<std::mutex> l (captureLock);
        // The recording that ended (if the worker has not taken it yet) is set aside whole, so its
        // finish job still finds it: re-arming at once never loses or merges it (BL-354).
        drainLocked (false);
        if (! captureBuffer.empty())
        {
            if (! endedAudio.empty()) // an even older one whose finish was replaced: saved, not shown
                orphanedAudio.push_back (std::move (endedAudio));
            endedAudio = std::move (captureBuffer);
            endedEpoch = drainedEpoch;
            captureBuffer.clear();
        }
        captureFifo.reset();
        const auto epoch = ++captureEpoch; // the worker drops anything left of an earlier recording before draining this one
        // The live view starts empty now, not at the worker's next drain (it may be busy for a while).
        const std::lock_guard<std::mutex> v (liveLock);
        live = {};
        live.recording = epoch;
        live.sampleRate = sampleRate.load();
        live.hop = std::max (1, (int) std::lround (cantor::PitchDetector::Params().hopSeconds * live.sampleRate));
        live.version = ++liveSerial;
    }
    capturing.store (true);
    statusBeforeCapture = getStatus();
    setStatus ("Transfer: recording...");
}

void TakeEngine::cancelCapture()
{
    capturing.store (false);
    if (getStatus() == "Transfer: recording...")
        setStatus (statusBeforeCapture);
}

void TakeEngine::finishCapture (int64_t timelineStart, uint64_t generation)
{
    capturing.store (false);
    std::lock_guard<std::mutex> l (jobLock);
    pending.finishCaptureAt = timelineStart;
    pending.captureGeneration = generation;
    pending.captureEpoch = captureEpoch.load(); // the recording that just ended
    notify();
}

void TakeEngine::loadFile (const juce::File& file, int64_t timelineStart, std::optional<cantor::NoteList> notes, bool persist,
                           uint64_t generation, double notesSampleRate)
{
    std::lock_guard<std::mutex> l (jobLock);
    pending.loadGeneration = generation;
    pending.loadFile = file;
    pending.loadNotesRate = notesSampleRate;
    pending.loadTimelineStart = timelineStart;
    pending.loadNotes = std::move (notes);
    pending.loadPersist = persist;
    notify();
}

void TakeEngine::clear (uint64_t generation)
{
    std::lock_guard<std::mutex> l (jobLock);
    Job next; // a recording that has ended is still taken out of the capture buffer and saved
    next.finishCaptureAt = pending.finishCaptureAt;
    next.captureGeneration = pending.captureGeneration;
    next.captureEpoch = pending.captureEpoch;
    pending = std::move (next);
    pending.clear = true;
    pending.clearGeneration = generation;
    notify();
}

void TakeEngine::requestRender (const cantor::NoteList& notes, std::shared_ptr<const TakeData> forTake)
{
    std::lock_guard<std::mutex> l (jobLock);
    pending.render = notes;
    pending.renderTake = std::move (forTake);
    notify();
}

std::optional<TakeEngine::Result> TakeEngine::popResult()
{
    std::lock_guard<std::mutex> l (resultLock);
    auto r = std::move (result);
    result.reset();
    return r;
}

juce::String TakeEngine::getStatus() const
{
    std::lock_guard<std::mutex> l (resultLock);
    return status;
}

void TakeEngine::setStatus (const juce::String& s)
{
    std::lock_guard<std::mutex> l (resultLock);
    status = s;
}

void TakeEngine::run()
{
    while (! threadShouldExit())
    {
        wait (workerIntervalMs);
        drainCapture();
        collectRetired();

        Job job;
        {
            std::lock_guard<std::mutex> l (jobLock);
            job = std::move (pending);
            pending = {};
            jobSource = getSoundSource();

            // State restored before prepareToPlay: keep the load until the rate is known so
            // the take is converted once, from the saved rate.
            if (job.loadFile && ! prepared.load())
            {
                pending.loadFile = std::move (job.loadFile);
                pending.loadTimelineStart = job.loadTimelineStart;
                pending.loadNotes = std::move (job.loadNotes);
                pending.loadPersist = job.loadPersist;
                pending.loadGeneration = job.loadGeneration;
                pending.loadNotesRate = job.loadNotesRate;
                job.loadFile.reset();
                job.render.reset();
            }
        }

        if (job.clear)
        {
            take.reset();
            renderedTake.reset();
            lastNotes.clear();
            publish (nullptr);
            {
                std::lock_guard<std::mutex> l (resultLock);
                if (result && result->ownsFile)
                    result->take->file.deleteFile();
                result.reset();
            }
            setStatus ({});
        }

        // A recording and a load may both be pending: the older is handled first so the newer is
        // shown, and a recording never stays behind in the capture buffer.
        const auto finishCapture = [&]
        {
            sourceGeneration = job.captureGeneration;
            std::vector<float> audio;
            std::vector<std::vector<float>> orphans;
            {
                std::lock_guard<std::mutex> l (captureLock);
                if (! endedAudio.empty() && endedEpoch < job.captureEpoch)
                {
                    // Set aside, but a later recording's finish replaced its own (the worker was busy):
                    // older than what is shown, so it is saved like an orphan.
                    orphanedAudio.push_back (std::move (endedAudio));
                    endedAudio.clear();
                }
                if (! endedAudio.empty() && endedEpoch == job.captureEpoch)
                {
                    audio = std::move (endedAudio); // set aside when Transfer was armed again
                    endedAudio.clear();
                }
                else if (job.captureEpoch == captureEpoch.load())
                {
                    drainLocked (true);
                    audio = std::move (captureBuffer);
                    captureBuffer.clear();
                }
                orphans = std::move (orphanedAudio);
                orphanedAudio.clear();
            }
            for (const auto& o : orphans) // recordings whose finish was replaced by a later one: kept on disk
                writeWav (takesFolder().getChildFile (juce::Uuid().toString() + ".wav"), o, sampleRate.load());
            if (! audio.empty() && job.captureGeneration < job.clearGeneration)
            {
                // Ended before a restore replaced everything: kept on disk, never shown or played.
                writeWav (takesFolder().getChildFile (juce::Uuid().toString() + ".wav"), audio, sampleRate.load());
            }
            else if (! audio.empty())
            {
                auto file = takesFolder().getChildFile (juce::Uuid().toString() + ".wav");
                setSource (std::move (audio), sampleRate.load(), *job.finishCaptureAt, file, std::nullopt, true, {}, true);
            }
            else
            {
                setStatus ("Transfer: nothing was recorded");
            }
        };
        const auto loadFile = [&]
        {
            sourceGeneration = job.loadGeneration;
            double fileRate = sampleRate;
            setStatus ("Loading " + job.loadFile->getFileName() + "...");
            auto audio = readMono (*job.loadFile, fileRate);
            if (audio.empty())
            {
                setStatus ("Could not read " + job.loadFile->getFileName());
            }
            else
            {
                // Takes are kept at the processing rate so playback needs no conversion. Restored
                // notes and timeline position are in the rate they were saved at.
                const double rate = sampleRate.load();
                if (std::abs (fileRate - rate) > 1e-6)
                    audio = resample (audio, fileRate, rate);

                const double notesRate = job.loadNotesRate > 0.0 ? job.loadNotesRate : rate;
                const double ratio = rate / notesRate;
                if (job.loadNotes)
                {
                    job.loadNotes = scaleNotes (std::move (*job.loadNotes), ratio);
                    cantor::NoteOps::validateTiming (*job.loadNotes, (int64_t) audio.size());
                }

                auto file = job.loadPersist ? takesFolder().getChildFile (juce::Uuid().toString() + ".wav") : *job.loadFile;
                setSource (std::move (audio), rate, (int64_t) std::llround ((double) job.loadTimelineStart * ratio), file,
                           std::move (job.loadNotes), job.loadPersist);
            }
        };
        const bool loadIsNewer = job.loadFile && (! job.finishCaptureAt || job.loadGeneration > job.captureGeneration);
        if (job.finishCaptureAt && loadIsNewer) finishCapture();
        if (job.loadFile) loadFile();
        if (job.finishCaptureAt && ! loadIsNewer) finishCapture();

        if (job.conform && ! job.loadFile && ! job.finishCaptureAt)
            conformToRate();
        // After any load or recording too: a take that is not analysed with the current source (a load that failed,
        // a switch in the same tick as a load) is analysed again. reanalyse() does nothing when it already matches.
        if (job.reanalyse)
            reanalyse();

        if (job.render && take != nullptr && job.renderTake == take)
        {
            // Let rapid edits (dragging) coalesce into one render.
            wait (renderCoalesceMs);
            {
                std::lock_guard<std::mutex> l (jobLock);
                if (pending.render && pending.renderTake == take && ! pending.loadFile && ! pending.finishCaptureAt)
                {
                    job.render = std::move (pending.render);
                    pending.render.reset();
                }
            }
            renderNow (*job.render);
        }
    }
}

void TakeEngine::conformToRate()
{
    const double rate = sampleRate.load();
    if (take == nullptr || std::abs (take->sampleRate - rate) < 1e-6)
        return;

    // Convert from the original file where possible to avoid resampling twice.
    double fileRate = 0.0;
    auto audio = take->file.existsAsFile() ? readMono (take->file, fileRate) : std::vector<float> {};
    audio = audio.empty() ? resample (take->audio, take->sampleRate, rate) : resample (audio, fileRate, rate);

    const double ratio = rate / take->sampleRate;
    sourceGeneration = take->generation;
    // Converted with the current source: if that changed since the take was analysed, its notes are detected afresh.
    const bool newSource = take->source != jobSource;
    reanalysing = newSource;
    setSource (std::move (audio), rate,
               (int64_t) std::llround ((double) take->timelineStart * ratio), take->file,
               newSource ? std::nullopt : std::optional<cantor::NoteList> (scaleNotes (lastNotes, ratio)), false, take->id);
    reanalysing = false;
}

void TakeEngine::setSoundSource (cantor::SoundSource source)
{
    if (soundSource.exchange ((int) source) == (int) source)
        return;
    std::lock_guard<std::mutex> l (jobLock);
    pending.reanalyse = true;
    pending.loadNotes.reset(); // notes saved for the old source belong to its pitch track: detect afresh
    notify();
}

void TakeEngine::reanalyse()
{
    if (take == nullptr || take->source == jobSource) // switched back before it ran: keep the notes
        return;
    auto audio = take->audio;
    sourceGeneration = take->generation;
    reanalysing = true;
    setSource (std::move (audio), take->sampleRate, take->timelineStart, take->file, std::nullopt, false, take->id);
    reanalysing = false;
}

void TakeEngine::drainCapture()
{
    std::lock_guard<std::mutex> l (captureLock);
    drainLocked (true);
}

void TakeEngine::drainLocked (bool feed)
{
    if (const auto epoch = captureEpoch.load(); epoch != drainedEpoch)
    {
        // A new recording: whatever is left belongs to one that was replaced before it was taken.
        drainedEpoch = epoch;
        captureBuffer.clear();
        cantor::LivePitchTracker::Params liveParams;
        liveParams.detector = cantor::PitchDetector::paramsFor (getSoundSource());
        liveTracker = std::make_unique<cantor::LivePitchTracker> (sampleRate.load(), liveParams);
        const std::lock_guard<std::mutex> v (liveLock);
        live = {};
        live.recording = epoch;
        live.sampleRate = liveTracker->getSampleRate();
        live.hop = liveTracker->getHop();
        live.version = ++liveSerial;
    }
    const int ready = captureFifo.getNumReady();
    if (ready <= 0)
        return;

    const auto scope = captureFifo.read (ready);
    const auto before = captureBuffer.size();
    captureBuffer.insert (captureBuffer.end(), captureRing.data() + scope.startIndex1, captureRing.data() + scope.startIndex1 + scope.blockSize1);
    captureBuffer.insert (captureBuffer.end(), captureRing.data() + scope.startIndex2, captureRing.data() + scope.startIndex2 + scope.blockSize2);
    if (feed)
        feedLive (captureBuffer.data() + before, captureBuffer.size() - before);
}

void TakeEngine::feedLive (const float* samples, size_t count)
{
    if (liveTracker == nullptr || count == 0)
        return;
    const auto finalsBefore = liveTracker->finalFrames().size();
    liveTracker->push (samples, (int) count);
    auto provisional = liveTracker->provisionalFrames();
    auto notes = liveTracker->notes();
    const auto& finals = liveTracker->finalFrames();

    const std::lock_guard<std::mutex> l (liveLock);
    live.finalFrames.insert (live.finalFrames.end(), finals.begin() + (ptrdiff_t) finalsBefore, finals.end());
    live.provisionalFrames = std::move (provisional);
    live.notes = std::move (notes);
    live.samples = liveTracker->samplesPushed();
    live.version = ++liveSerial;
}

bool TakeEngine::updateLiveCapture (LiveCapture& view) const
{
    const std::lock_guard<std::mutex> l (liveLock);
    if (view.version == live.version && view.recording == live.recording)
        return false;
    if (view.recording != live.recording || view.finalFrames.size() > live.finalFrames.size())
    {
        view = live;
        return true;
    }
    view.finalFrames.insert (view.finalFrames.end(), live.finalFrames.begin() + (ptrdiff_t) view.finalFrames.size(), live.finalFrames.end());
    view.sampleRate = live.sampleRate;
    view.hop = live.hop;
    view.samples = live.samples;
    view.version = live.version;
    view.provisionalFrames = live.provisionalFrames;
    view.notes = live.notes;
    return true;
}

void TakeEngine::setSource (std::vector<float> audio, double rate, int64_t timelineStart, juce::File file,
                            std::optional<cantor::NoteList> notes, bool persist, std::optional<juce::Uuid> convertedFrom, bool recorded)
{
    busy.store (true);
    setStatus ("Analysing...");

    if (persist && ! writeWav (file, audio, rate))
        DBG ("Cantor: could not save take to " << file.getFullPathName());

    auto data = std::make_shared<TakeData>();
    data->sampleRate = rate;
    data->timelineStart = timelineStart;
    data->file = file;
    if (convertedFrom)
        data->id = *convertedFrom;
    data->generation = sourceGeneration;
    data->source = jobSource;
    data->analysis = cantor::analyse (audio.data(), (int64_t) audio.size(), rate, data->source);
    data->audio = std::move (audio);

    const auto finalNotes = notes ? *notes : data->analysis.notes;
    take = data;

    {
        std::lock_guard<std::mutex> l (resultLock);
        bool ownsFile = persist && ! recorded;
        if (result) // replaced before the processor saw it: nothing else refers to its file
        {
            if (result->take->file == file)
                ownsFile = ownsFile || result->ownsFile;
            else if (result->ownsFile)
                result->take->file.deleteFile();
        }
        // A conversion replacing an unread re-analysis of the same take is still a re-analysis: its notes are new.
        const bool fresh = reanalysing || (result && result->take->id == data->id && result->reanalysed);
        result = Result { data, finalNotes, ownsFile, fresh };
    }

    renderNow (finalNotes);
}

void TakeEngine::renderNow (const cantor::NoteList& notes)
{
    if (take == nullptr)
        return;

    busy.store (true);
    setStatus ("Rendering...");
    auto rendered = std::make_unique<RenderedTake>();
    rendered->timelineStart = take->timelineStart;
    const auto& a = take->analysis;
    if (current != nullptr && renderedTake == take)
    {
        rendered->audio = current->audio;
        cantor::renderChanges (take->audio.data(), (int64_t) take->audio.size(), a.track, a.marks, lastNotes, notes, rendered->audio);
    }
    else
    {
        rendered->audio = cantor::render (take->audio.data(), (int64_t) take->audio.size(), a.track, a.marks, notes);
    }
    lastNotes = notes;
    renderedTake = take;
    publish (std::move (rendered));

    setStatus (juce::String (notes.size()) + " notes");
    busy.store (false);
}

void TakeEngine::publish (std::unique_ptr<RenderedTake> next)
{
    if (current != nullptr)
        retired.push_back (std::move (current));
    current = std::move (next);
    published.store (current.get());
    collectRetired();
}

void TakeEngine::collectRetired()
{
    const auto inUse = audioInUse.load();
    retired.erase (std::remove_if (retired.begin(), retired.end(),
                                   [inUse] (const std::unique_ptr<RenderedTake>& t) { return t.get() != inUse; }),
                   retired.end());
}
