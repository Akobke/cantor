#include "TakeEngine.h"
#include "cantor/AnalysisFile.h"
#include "cantor/Interpolation.h"

namespace
{
    constexpr double captureRingSeconds = 30.0; // the worker cannot drain while rendering a long take
    constexpr int captureIntervalMs = 15;  // while recording; otherwise the worker sleeps until it has a job
    constexpr int releaseIntervalMs = 250; // replaced audio the audio thread still holds
    constexpr int saveRetryMs = 5000;
    constexpr int renderCoalesceMs = 30;

    cantor::NoteList scaleNotes (cantor::NoteList notes, double ratio)
    {
        for (auto& n : notes)
            n.scaleTimes (ratio);
        return notes;
    }

    ChannelPair resampled (const ChannelPair& in, double fromRate, double toRate)
    {
        return { cantor::resample (in.left, fromRate, toRate), cantor::resample (in.right, fromRate, toRate) };
    }

    /** What pitch detection hears of a stereo take: the mix, or the louder channel when the two largely
        cancel each other (a phase-inverted side would leave nothing to detect). */
    std::vector<float> analysisMix (const ChannelPair& a)
    {
        std::vector<float> mix (a.size());
        double left = 0.0, right = 0.0, sum = 0.0;
        for (size_t i = 0; i < mix.size(); ++i)
        {
            mix[i] = 0.5f * (a.left[i] + a.right[i]);
            left += (double) a.left[i] * a.left[i];
            right += (double) a.right[i] * a.right[i];
            sum += (double) mix[i] * mix[i];
        }
        return sum < 0.05 * std::max (left, right) ? (left >= right ? a.left : a.right) : mix;
    }
}

void RenderedTake::setChannel (int channel, const std::vector<float>& audio, const RenderedTake* previous, int64_t changedFrom, int64_t changedTo)
{
    length = (int64_t) audio.size();
    auto& blocks = channels[channel];
    blocks.clear();
    const auto* old = previous != nullptr && previous->length == length && ! previous->channels[channel].empty() ? &previous->channels[channel] : nullptr;
    for (int64_t at = 0; at < length; at += blockSize)
    {
        const auto end = std::min (length, at + blockSize);
        if (old != nullptr)
        {
            const auto& block = (*old)[blocks.size()];
            if (end <= changedFrom || at >= changedTo || std::equal (block->begin(), block->end(), audio.begin() + at))
            {
                blocks.push_back (block);
                continue;
            }
        }
        blocks.push_back (std::make_shared<Block> (audio.begin() + at, audio.begin() + end));
    }
}

void RenderedTake::copyTo (float* destination, int channel, int64_t from, int64_t count) const noexcept
{
    const auto& blocks = channels[isStereo() ? channel : 0];
    while (count > 0)
    {
        const auto offset = from % blockSize, n = std::min (count, blockSize - offset);
        juce::FloatVectorOperations::copy (destination, blocks[(size_t) (from / blockSize)]->data() + offset, (int) n);
        destination += n;
        from += n;
        count -= n;
    }
}

TakeEngine::TakeEngine() : juce::Thread ("Cantor worker")
{
    // Not low: on a busy computer that starves, a recording overflows its buffer and is cut short, and the user
    // waits for the analysis. Audio threads run far above this.
    startThread (juce::Thread::Priority::normal);
}

TakeEngine::~TakeEngine()
{
    // An analysis or render stops within milliseconds, so the thread always ends by itself: killing it
    // could leave a lock held or a file half written.
    stopping.store (true);
    stopThread (-1);

    // Recordings the worker had not taken yet still go to disk.
    capturing.store (false);
    {
        std::lock_guard<std::mutex> l (captureLock);
        drainLocked (false);
        orphanedAudio.push_back (std::move (endedAudio));
        orphanedAudio.push_back (std::move (captureBuffer));
    }
    for (const auto& audio : orphanedAudio)
        saveNew (audio);
    retrySaving();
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
    bool changed = false;
    {
        std::lock_guard<std::mutex> l (captureLock);
        drainLocked (true); // what is in the ring was recorded at the old rate
        changed = std::abs (sampleRate.exchange (newSampleRate) - newSampleRate) > 1e-6 && prepared.load();
        prepared.store (true);
        const int size = (int) (captureRingSeconds * newSampleRate);
        if ((int) captureRing.size() != size)
        {
            captureRing.assign ((size_t) size, 0.0f);
            captureRingRight.assign ((size_t) size, 0.0f);
            captureFifo.setTotalSize (size);
        }
        captureFifo.reset();
    }

    std::lock_guard<std::mutex> l (jobLock);
    if (changed)
        pending.conform = true;
    if (changed || pending.loadFile) // a load may have been waiting for the rate
        post();
}

void TakeEngine::post()
{
    ++requested;
    notify();
}

bool TakeEngine::waitUntilUpToDate (int timeoutMs) const
{
    const auto target = requested.load();
    for (const auto start = juce::Time::getMillisecondCounter(); completed.load() < target; juce::Thread::sleep (1))
        if (juce::Time::getMillisecondCounter() - start > (juce::uint32) timeoutMs)
            return false;
    return true;
}

bool TakeEngine::pushCapture (const float* left, const float* right, int numSamples) noexcept
{
    if (! capturing.load())
        return true;

    // Check first: a partial scoped write would still commit stale ring data.
    if (captureFifo.getFreeSpace() < numSamples)
        return false;

    const auto scope = captureFifo.write (numSamples);

    for (const auto& [from, ring] : { std::pair { left, &captureRing }, std::pair { right != nullptr ? right : left, &captureRingRight } })
    {
        std::copy (from, from + scope.blockSize1, ring->data() + scope.startIndex1);
        std::copy (from + scope.blockSize1, from + numSamples, ring->data() + scope.startIndex2);
    }
    return true;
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
    notify(); // the worker drains the ring from now on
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
    post();
}

void TakeEngine::loadFile (const juce::File& file, int64_t timelineStart, std::optional<cantor::NoteList> notes, bool persist,
                           uint64_t generation, double notesSampleRate, const juce::String& analysisId, std::shared_ptr<const EmbeddedTake> embedded,
                           std::optional<cantor::SoundSource> notesSource)
{
    std::lock_guard<std::mutex> l (jobLock);
    pending.loadGeneration = generation;
    pending.loadFile = file;
    pending.loadNotesRate = notesSampleRate;
    pending.loadNotesSource = notesSource;
    pending.loadTimelineStart = timelineStart;
    pending.loadNotes = std::move (notes);
    pending.loadPersist = persist;
    pending.loadAnalysis = analysisId;
    pending.loadEmbedded = std::move (embedded);
    post();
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
    post();
}

void TakeEngine::requestRender (const cantor::NoteList& notes, std::shared_ptr<const TakeData> forTake)
{
    std::lock_guard<std::mutex> l (jobLock);
    pending.render = notes;
    pending.renderTake = std::move (forTake);
    post();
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
        // Sleeps until a job is posted, unless there is something to look after.
        const bool holding = playback.collect();
        const bool saving = getSaveError().isNotEmpty();
        if (! hasNewJob())
            wait (capturing.load() ? captureIntervalMs : holding ? releaseIntervalMs : saving ? 1000 : -1);
        if (threadShouldExit())
            break;
        drainCapture();
        if (saving && juce::Time::getMillisecondCounter() - lastSaveAttempt > (juce::uint32) saveRetryMs)
            retrySaving();

        Job job;
        {
            std::lock_guard<std::mutex> l (jobLock);
            job = std::move (pending);
            pending = {};
            taken = requested.load();
            jobSource = getSoundSource();
            if (job.loadNotesSource && *job.loadNotesSource != jobSource)
                job.loadNotes.reset(); // switched while the project was being restored: detect afresh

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
                pending.loadNotesSource = job.loadNotesSource;
                pending.loadAnalysis = job.loadAnalysis;
                pending.loadEmbedded = std::move (job.loadEmbedded);
                job.loadFile.reset();
                job.render.reset();
            }
        }

        if (job.clear)
        {
            take.reset();
            renderedTake.reset();
            lastNotes.clear();
            playback.publish (nullptr);
            setDamagedFile ({});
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
            Recording audio;
            std::vector<Recording> orphans;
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
                saveNew (o);
            if (! audio.empty() && job.captureGeneration < job.clearGeneration)
            {
                // Ended before a restore replaced everything: kept on disk, never shown or played.
                saveNew (audio);
            }
            else if (! audio.empty())
            {
                setDamagedFile ({});
                audio.dropIdenticalRight();
                auto file = takesFolder().getChildFile (juce::Uuid().toString() + ".wav");
                const double rate = sampleRate.load();
                auto start = *job.finishCaptureAt;
                ChannelPair channels = std::move (audio);
                if (std::abs (audio.rate - rate) > 1e-6) // the host changed its rate, which ended the recording
                {
                    channels = resampled (channels, audio.rate, rate);
                    start = (int64_t) std::llround ((double) start * rate / audio.rate);
                }
                setSource (std::move (channels), rate, start, file, std::nullopt, true, {}, true);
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
            if (! job.loadFile->existsAsFile()) // same recording, different user folder
                if (const auto here = takesFolder().getChildFile (job.loadFile->getFileName()); here.existsAsFile())
                    job.loadFile = here;
            bool cutOff = false;
            auto audio = AudioFiles::read (*job.loadFile, fileRate, &cutOff);
            if ((audio.empty() || cutOff) && job.loadEmbedded != nullptr)
            {
                // The project came from elsewhere, or its file is damaged: put the recording it carries into this
                // computer's folder (beside a damaged file, never over it).
                double keptRate = 0.0;
                if (auto kept = AudioFiles::decodeFlac (*job.loadEmbedded, keptRate); ! kept.empty())
                {
                    auto here = takesFolder().getChildFile (job.loadFile->getFileName());
                    if (here.exists())
                    {
                        // Named after what is in it, so opening the project again finds it instead of adding another.
                        const auto* bytes = static_cast<const uint8_t*> (job.loadEmbedded->audio.getData());
                        here = takesFolder().getChildFile (juce::String (cantor::analysisId ({ bytes, bytes + job.loadEmbedded->audio.getSize() })) + ".wav");
                    }
                    double thereRate = 0.0;
                    bool thereCutOff = false;
                    if (const auto there = AudioFiles::read (here, thereRate, &thereCutOff); thereCutOff || there.size() != kept.size())
                        save (here, kept, keptRate);
                    job.loadFile = here;
                    audio = std::move (kept);
                    fileRate = keptRate;
                    cutOff = false;
                }
            }
            setDamagedFile (cutOff ? job.loadFile->getFileName() : juce::String());
            if (! audio.empty())
                markUsed (*job.loadFile, job.loadAnalysis);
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
                    audio = resampled (audio, fileRate, rate);

                const double notesRate = job.loadNotesRate > 0.0 ? job.loadNotesRate : rate;
                const double ratio = rate / notesRate;
                if (job.loadNotes)
                {
                    job.loadNotes = scaleNotes (std::move (*job.loadNotes), ratio);
                    cantor::NoteOps::validateTiming (*job.loadNotes, (int64_t) audio.size());
                }

                auto file = job.loadPersist ? takesFolder().getChildFile (juce::Uuid().toString() + ".wav") : *job.loadFile;
                setSource (std::move (audio), rate, (int64_t) std::llround ((double) job.loadTimelineStart * ratio), file,
                           std::move (job.loadNotes), job.loadPersist, {}, false, job.loadAnalysis, job.loadEmbedded.get());
            }
        };
        const bool loadIsNewer = job.loadFile && (! job.finishCaptureAt || job.loadGeneration > job.captureGeneration);
        if (job.finishCaptureAt && loadIsNewer) finishCapture();
        if (job.loadFile) loadFile();
        if (job.finishCaptureAt && ! loadIsNewer) finishCapture();

        if (job.conform && ! job.loadFile && ! job.finishCaptureAt)
            conformToRate (job.render && job.renderTake == take ? *job.render : lastNotes); // with an edit made just before
        // After any load or recording too: a take that is not analysed with the current source (a load that failed,
        // a switch in the same tick as a load) is analysed again. reanalyse() does nothing when it already matches.
        if (job.reanalyse)
            reanalyse();

        // An edit made on the same take before it was converted to this rate.
        // (Not if its notes were detected afresh since: the edit was to notes that are gone.)
        if (job.render && take != nullptr && job.renderTake != nullptr && job.renderTake != take && job.renderTake->id == take->id
            && job.renderTake->noteSet == take->noteSet)
        {
            job.render = scaleNotes (std::move (*job.render), take->sampleRate / job.renderTake->sampleRate);
            job.renderTake = take;
        }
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

        // (A load put back above waits for prepare(), so it is not done.)
        std::lock_guard<std::mutex> l (jobLock);
        if (! pending.loadFile || prepared.load())
            completed.store (taken);
    }
}

void TakeEngine::conformToRate (const cantor::NoteList& notes)
{
    const double rate = sampleRate.load();
    if (take == nullptr || std::abs (take->sampleRate - rate) < 1e-6)
        return;

    // Convert from the original file where possible to avoid resampling twice.
    double fileRate = 0.0;
    auto audio = take->file.existsAsFile() ? AudioFiles::read (take->file, fileRate) : ChannelPair {};
    audio = audio.empty() ? resampled (channelsOf (*take), take->sampleRate, rate) : resampled (audio, fileRate, rate);

    const double ratio = rate / take->sampleRate;
    sourceGeneration = take->generation;
    // Converted with the current source: if that changed since the take was analysed, its notes are detected afresh.
    const bool newSource = take->source != jobSource;
    reanalysing = newSource;
    setSource (std::move (audio), rate,
               (int64_t) std::llround ((double) take->timelineStart * ratio), take->file,
               newSource ? std::nullopt : std::optional<cantor::NoteList> (scaleNotes (notes, ratio)), false, take->id);
    reanalysing = false;
}

void TakeEngine::setSoundSource (cantor::SoundSource source)
{
    // Under the lock: the worker must never take a job with the new source but without the request that goes with it.
    std::lock_guard<std::mutex> l (jobLock);
    if (soundSource.exchange ((int) source) == (int) source)
        return;
    pending.reanalyse = true;
    pending.loadNotes.reset(); // notes saved for the old source belong to its pitch track: detect afresh
    post();
}

void TakeEngine::reanalyse()
{
    if (take == nullptr || take->source == jobSource) // switched back before it ran: keep the notes
        return;
    auto audio = channelsOf (*take);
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
    const double rate = sampleRate.load();
    if (const auto epoch = captureEpoch.load(); epoch != drainedEpoch
                                               || (captureBuffer.empty() && liveTracker != nullptr && std::abs (liveTracker->getSampleRate() - rate) > 1e-6))
    {
        // A new recording: whatever is left belongs to one that was replaced before it was taken.
        drainedEpoch = epoch;
        captureBuffer.clear();
        cantor::LivePitchTracker::Params liveParams;
        liveParams.detector = cantor::PitchDetector::paramsFor (getSoundSource());
        liveTracker = std::make_unique<cantor::LivePitchTracker> (rate, liveParams);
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
    if (before == 0)
        captureBuffer.rate = rate; // stays right to the end: a rate change ends the recording
    for (const auto& [ring, to] : { std::pair { &captureRing, &captureBuffer.left }, std::pair { &captureRingRight, &captureBuffer.right } })
    {
        to->insert (to->end(), ring->data() + scope.startIndex1, ring->data() + scope.startIndex1 + scope.blockSize1);
        to->insert (to->end(), ring->data() + scope.startIndex2, ring->data() + scope.startIndex2 + scope.blockSize2);
    }
    if (feed)
    {
        liveMix.resize (captureBuffer.size() - before);
        for (size_t i = 0; i < liveMix.size(); ++i)
            liveMix[i] = 0.5f * (captureBuffer.left[before + i] + captureBuffer.right[before + i]);
        feedLive (liveMix.data(), liveMix.size());
    }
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

ChannelPair TakeEngine::channelsOf (const TakeData& t) const
{
    return t.isStereo() ? ChannelPair { t.left, t.right } : ChannelPair { t.audio, {} };
}

void TakeEngine::setSource (ChannelPair audio, double rate, int64_t timelineStart, juce::File file,
                            std::optional<cantor::NoteList> notes, bool persist, std::optional<juce::Uuid> convertedFrom, bool recorded,
                            const juce::String& savedAnalysis, const EmbeddedTake* embedded)
{
    busy.store (true);
    setStatus ("Analysing...");

    if (persist)
        save (file, audio, rate);

    auto data = std::make_shared<TakeData>();
    data->sampleRate = rate;
    data->timelineStart = timelineStart;
    data->file = file;
    if (convertedFrom)
        data->id = *convertedFrom;
    data->generation = sourceGeneration;
    data->noteSet = convertedFrom && notes && take != nullptr ? take->noteSet : ++lastNoteSet;
    data->source = jobSource;
    if (audio.isStereo())
    {
        data->audio = analysisMix (audio);
        data->left = std::move (audio.left);
        data->right = std::move (audio.right);
    }
    else
    {
        data->audio = std::move (audio.left);
    }

    // Saved notes belong to the analysis they were made on: use that one again, so the project sounds as it
    // did even if detection has changed since.
    const cantor::AnalysisKey key { rate, (int64_t) data->audio.size(), data->source };
    std::optional<cantor::Analysis> saved;
    if (notes && isAnalysisId (savedAnalysis))
    {
        juce::MemoryBlock bytes;
        if (analysisFile (file, savedAnalysis).loadFileAsData (bytes))
            saved = cantor::loadAnalysis (bytes.getData(), bytes.getSize(), key);
    }
    if (saved)
    {
        data->analysis = std::move (*saved);
        data->analysisId = savedAnalysis;
    }
    else
    {
        if (notes && embedded != nullptr)
            saved = cantor::loadAnalysis (embedded->analysis.getData(), embedded->analysis.getSize(), key);
        data->analysis = saved ? std::move (*saved)
                               : cantor::analyse (data->audio.data(), (int64_t) data->audio.size(), rate, data->source, &stopping);
        if (stopping.load())
            return; // unfinished: the plug-in is closing (a recording is on disk already)
        const auto bytes = cantor::saveAnalysis (data->analysis, key);
        const juce::String id (cantor::analysisId (bytes));
        const auto target = analysisFile (file, id);
        if (target.getParentDirectory().createDirectory() && target.replaceWithData (bytes.data(), bytes.size())) // also over a damaged one
            data->analysisId = id;
    }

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
    auto next = std::make_unique<RenderedTake>();
    next->timelineStart = take->timelineStart;
    const auto& a = take->analysis;
    const bool update = playback.published() != nullptr && renderedTake == take;
    for (int ch = 0; ch < (take->isStereo() ? 2 : 1); ++ch)
    {
        const auto& source = take->channel (ch);
        if (update)
        {
            const auto range = cantor::renderChanges (source.data(), (int64_t) source.size(), a.track, a.marks, lastNotes, notes, rendered[ch], {}, &stopping);
            next->setChannel (ch, rendered[ch], playback.published(), range.start, range.end);
        }
        else
        {
            rendered[ch] = cantor::render (source.data(), (int64_t) source.size(), a.track, a.marks, notes, {}, &stopping);
            next->setChannel (ch, rendered[ch]);
        }
    }
    if (stopping.load())
        return;
    lastNotes = notes;
    renderedTake = take;
    playback.publish (std::move (next));

    setStatus (juce::String (notes.size()) + " notes");
    busy.store (false);
}

// ---- files on disk -------------------------------------------------------------

void TakeEngine::save (const juce::File& file, const ChannelPair& audio, double rate)
{
    const auto error = AudioFiles::writeWav (file, audio, rate, 32);
    if (error.isEmpty())
        return;
    lastSaveAttempt = juce::Time::getMillisecondCounter();
    std::lock_guard<std::mutex> l (unsavedLock);
    unsaved.push_back ({ file, audio, rate });
    saveError = error;
}

void TakeEngine::saveNew (const Recording& audio)
{
    if (audio.empty())
        return;
    ChannelPair copy = audio;
    copy.dropIdenticalRight();
    save (takesFolder().getChildFile (juce::Uuid().toString() + ".wav"), copy, audio.rate);
}

void TakeEngine::retrySaving()
{
    lastSaveAttempt = juce::Time::getMillisecondCounter();
    std::vector<Unsaved> waiting;
    {
        std::lock_guard<std::mutex> l (unsavedLock);
        waiting = unsaved; // kept listed meanwhile: isUnsaved() stays right
    }
    for (const auto& u : waiting)
    {
        const auto error = AudioFiles::writeWav (u.file, u.audio, u.sampleRate, 32);
        std::lock_guard<std::mutex> l (unsavedLock);
        if (error.isNotEmpty())
            saveError = error; // the others are still tried
        else
            unsaved.erase (std::find_if (unsaved.begin(), unsaved.end(), [&] (const Unsaved& o) { return o.file == u.file; }));
    }
}

juce::String TakeEngine::getSaveError() const
{
    std::lock_guard<std::mutex> l (unsavedLock);
    return unsaved.empty() ? juce::String() : saveError;
}

juce::String TakeEngine::getDamagedFile() const
{
    std::lock_guard<std::mutex> l (unsavedLock);
    return damagedFile;
}

void TakeEngine::setDamagedFile (const juce::String& name)
{
    std::lock_guard<std::mutex> l (unsavedLock);
    damagedFile = name;
}

bool TakeEngine::isUnsaved (const juce::File& file) const
{
    std::lock_guard<std::mutex> l (unsavedLock);
    return std::any_of (unsaved.begin(), unsaved.end(), [&] (const Unsaved& u) { return u.file == file; });
}

bool TakeEngine::isAnalysisId (const juce::String& id)
{
    return id.length() == 16 && id.containsOnly ("0123456789abcdef"); // it comes from project files and names a file
}

juce::File TakeEngine::analysisFile (const juce::File& takeFile, const juce::String& id)
{
    return isAnalysisId (id) ? takesFolder().getChildFile (takeFile.getFileNameWithoutExtension() + "." + id + ".analysis") : juce::File();
}

void TakeEngine::markUsed (const juce::File& takeFile, const juce::String& analysisId)
{
    // Only our own copies: a user's file keeps its date.
    const auto now = juce::Time::getCurrentTime();
    for (const auto& f : { takeFile, analysisFile (takeFile, analysisId) })
        if (f.isAChildOf (takesFolder()) && f.existsAsFile() && (now - f.getLastModificationTime()).inHours() > 12.0)
            f.setLastModificationTime (now);
}

juce::Array<juce::File> TakeEngine::unusedFiles (int days)
{
    const auto limit = juce::Time::getCurrentTime() - juce::RelativeTime::days (days);
    juce::Array<juce::File> found;
    juce::StringArray used;
    for (const auto& f : takesFolder().findChildFiles (juce::File::findFiles, false, "*.wav"))
        if (f.getLastModificationTime() < limit)
            found.add (f);
        else
            used.add (f.getFileNameWithoutExtension());
    // An analysis goes with its recording (one made from a file elsewhere, by its own date).
    for (const auto& f : takesFolder().findChildFiles (juce::File::findFiles, false, "*.analysis"))
    {
        const auto stem = f.getFileNameWithoutExtension().upToLastOccurrenceOf (".", false, false);
        const auto recording = f.getSiblingFile (stem + ".wav");
        if (recording.existsAsFile() ? ! used.contains (stem) : f.getLastModificationTime() < limit)
            found.add (f);
    }
    return found;
}
