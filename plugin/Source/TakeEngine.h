#pragma once

#include <JuceHeader.h>

#include "AudioFiles.h"
#include "Published.h"
#include "cantor/LivePitch.h"
#include "cantor/Resynth.h"

#include <atomic>
#include <memory>
#include <mutex>
#include <optional>

/** Source audio of one take plus its analysis. Immutable once published. */
struct TakeData : std::enable_shared_from_this<TakeData>
{
    std::vector<float> audio;     // mono, at sampleRate: what the analysis hears (the mix of a stereo take)
    std::vector<float> left, right; // the channels of a stereo take; empty for mono, where `audio` is all there is
    double sampleRate = 44100.0;
    int64_t timelineStart = 0;    // host timeline sample where the take starts
    juce::File file;              // persisted copy of `audio`
    juce::Uuid id;                // kept when the take is converted to another sample rate
    cantor::SoundSource source = cantor::SoundSource::voice; // the range it was analysed with
    uint64_t generation = 0;      // request that produced it (kept on conversion)
    cantor::Analysis analysis;
    uint64_t noteSet = 0;         // changes when notes are detected afresh; conversions keep it, so edits carry over
    juce::String analysisId;      // names the saved copy of `analysis` (empty: not saved)

    bool isStereo() const { return ! right.empty(); }
    const std::vector<float>& channel (int i) const { return ! isStereo() ? audio : i == 0 ? left : right; }
};

/** Rendered audio for playback, read by the audio thread. Immutable once published. */
struct RenderedTake
{
    /** Audio is kept in blocks that successive renders share, so an edit only copies what it changed. */
    static constexpr int64_t blockSize = 1 << 15;
    using Block = std::vector<float>;
    std::vector<std::shared_ptr<const Block>> channels[2]; // [1] is empty for mono
    int64_t length = 0;
    int64_t timelineStart = 0;

    bool isStereo() const { return ! channels[1].empty(); }
    /** Sets a channel from `audio`, sharing every block of `previous` that did not change. Samples outside
        [changedFrom, changedTo) are known to be the same. */
    void setChannel (int channel, const std::vector<float>& audio, const RenderedTake* previous = nullptr,
                     int64_t changedFrom = 0, int64_t changedTo = INT64_MAX);
    /** Copies [from, from + count), which must lie inside the take. */
    void copyTo (float* destination, int channel, int64_t from, int64_t count) const noexcept;
    float sample (int channel, int64_t i) const noexcept
    {
        return (*channels[isStereo() ? channel : 0][(size_t) (i / blockSize)])[(size_t) (i % blockSize)];
    }
};

/** What the recording sounds like so far (BL-344): pitch per frame and provisional notes, from the
    streaming tracker on the worker. Final frames never change; provisional ones follow them. */
struct LiveCapture
{
    uint64_t recording = 0;           // changes with every new recording
    uint64_t version = 0;             // changes with every update
    double sampleRate = 44100.0;
    int hop = 1;
    int64_t samples = 0;              // recorded so far
    std::vector<float> finalFrames;   // MIDI per frame, 0 = unvoiced
    std::vector<float> provisionalFrames;
    std::vector<cantor::LivePitchTracker::Note> notes;
};

/** Owns the worker thread that drains captured audio, analyses takes and renders edits
    (ARCHITECTURE: threading model). The audio thread only touches pushCapture() and
    `playback`'s audio side, which never lock or allocate. */
class TakeEngine : private juce::Thread
{
public:
    TakeEngine();
    ~TakeEngine() override;

    /** Message thread, before playback starts. If the rate changed, the take (audio,
        timeline position and notes) is converted on the worker and re-published. */
    void prepare (double sampleRate);

    // ---- audio thread --------------------------------------------------------
    /** `right` is null for mono. Returns false if the capture FIFO overflowed. */
    bool pushCapture (const float* left, const float* right, int numSamples) noexcept;
    bool pushCapture (const float* mono, int numSamples) noexcept { return pushCapture (mono, nullptr, numSamples); }
    /** The rendered take to play. */
    Published<RenderedTake> playback;
    /** For offline rendering only (it blocks): waits until every load, analysis and edit asked for so far is
        in `playback`. False when that took longer than `timeoutMs`. */
    bool waitUntilUpToDate (int timeoutMs) const;
    uint64_t jobsPosted() const noexcept { return requested.load(); }

    // ---- message thread ------------------------------------------------------
    void beginCapture();
    /** Armed but nothing was recorded (disarmed before the host played): back to the previous status. */
    void cancelCapture();
    /** Brings `view` up to date with the recording in progress (or the last one); copies only what
        is new when `view` already holds this recording. False when nothing changed. Any thread. */
    bool updateLiveCapture (LiveCapture& view) const;
    /** Takes the captured audio as a new take starting at `timelineStart`. */
    void finishCapture (int64_t timelineStart, uint64_t generation);
    /** Reads an audio file on the worker. With `notes` the edit list is restored instead of
        re-segmented (project reload), and the analysis saved as `analysisId` is used again if it is still there.
        `embedded` replaces a missing file. `persist` saves a copy into the takes folder. */
    void loadFile (const juce::File& file, int64_t timelineStart, std::optional<cantor::NoteList> notes, bool persist,
                   uint64_t generation, double notesSampleRate = 0.0, const juce::String& analysisId = {},
                   std::shared_ptr<const EmbeddedTake> embedded = {}, std::optional<cantor::SoundSource> notesSource = {});
    /** Drops the current take, any take still loading and any unread result: audio passes through. */
    void clear (uint64_t generation);
    /** `forTake` is the take the notes belong to; the request is dropped if another take has
        replaced it by the time it is handled. */
    void requestRender (const cantor::NoteList& notes, std::shared_ptr<const TakeData> forTake);

    struct Result
    {
        std::shared_ptr<const TakeData> take;
        cantor::NoteList notes;
        bool ownsFile = false; // the take file is our copy of a loaded file (never a recording)
        bool reanalysed = false; // the same take analysed again for a new sound source: its notes replace the old ones
    };
    /** Voice or whistle (BL-358): the pitch range for analysis and the live view. Changing it analyses the shown
        take again (its notes are detected afresh). */
    void setSoundSource (cantor::SoundSource source);
    cantor::SoundSource getSoundSource() const { return (cantor::SoundSource) soundSource.load(); }
    /** Polled from the message thread: a newly analysed take, if any. */
    std::optional<Result> popResult();
    juce::String getStatus() const;
    /** Working, or about to: a job posted a moment ago counts. */
    bool isBusy() const { return busy.load() || completed.load() != requested.load(); }
    /** Why a recording is not on disk yet (it is tried again every few seconds); empty when all are saved. */
    juce::String getSaveError() const;
    /** Name of the shown take's file when part of it is missing. */
    juce::String getDamagedFile() const;
    double getRate() const { return sampleRate.load(); }
    bool isUnsaved (const juce::File& takeFile) const;

    static juce::File takesFolder();
    /** For tests: keeps their takes out of the user's folder. Call before any engine exists. */
    static void setTakesFolder (const juce::File&);

    /** Recordings (and their analyses) no project has loaded or saved for `days`. */
    static juce::Array<juce::File> unusedFiles (int days);
    /** Notes that a project still uses this recording. */
    static void markUsed (const juce::File& takeFile, const juce::String& analysisId = {});
    static bool isAnalysisId (const juce::String&);
    /** No file when the id is not one of ours. */
    static juce::File analysisFile (const juce::File& takeFile, const juce::String& analysisId);

private:
    /** Recorded audio and the rate it was recorded at, which the host may have changed since. */
    struct Recording : ChannelPair { double rate = 0.0; };

    void run() override;
    void drainCapture();
    void drainLocked (bool feedLiveView); // captureLock held
    void setSource (ChannelPair audio, double sampleRate, int64_t timelineStart, juce::File file,
                    std::optional<cantor::NoteList> notes, bool persist, std::optional<juce::Uuid> convertedFrom = {}, bool recorded = false,
                    const juce::String& savedAnalysis = {}, const EmbeddedTake* embedded = nullptr);
    ChannelPair channelsOf (const TakeData&) const;
    bool hasNewJob() const { return requested.load() != taken; }
    void post(); // jobLock held: a job was added to `pending`
    /** Writes a recording, or keeps it in memory and tries again later. */
    void save (const juce::File& file, const ChannelPair& audio, double sampleRate);
    void saveNew (const Recording& audio); // a recording that is not shown, under a new name
    void retrySaving();
    void setDamagedFile (const juce::String& name);
    void conformToRate (const cantor::NoteList& notes);
    void reanalyse();
    void renderNow (const cantor::NoteList& notes);
    void setStatus (const juce::String& s);

    std::atomic<double> sampleRate { 44100.0 };
    std::atomic<bool> prepared { false }; // loads wait for the real processing rate

    // Capture ring (audio thread writes, worker reads). captureLock guards resizing against
    // draining; both happen off the audio thread.
    std::mutex captureLock;
    juce::AbstractFifo captureFifo { 1 };
    std::vector<float> captureRing, captureRingRight;
    Recording captureBuffer; // captureLock; both channels, also for mono
    std::vector<float> liveMix; // captureLock
    std::atomic<bool> capturing { false };
    std::atomic<uint64_t> captureEpoch { 0 };   // bumped by beginCapture: a new recording
    uint64_t drainedEpoch = 0;                  // captureLock: recording captureBuffer belongs to
    // A recording that ended but was not yet taken when Transfer was armed again (captureLock).
    Recording endedAudio;
    uint64_t endedEpoch = 0;
    std::vector<Recording> orphanedAudio;

    // Live pitch of the recording (worker feeds it while draining).
    std::unique_ptr<cantor::LivePitchTracker> liveTracker; // worker only
    mutable std::mutex liveLock;
    LiveCapture live;      // guarded by liveLock
    uint64_t liveSerial = 0;  // guarded by liveLock
    juce::String statusBeforeCapture; // message thread
    void feedLive (const float* samples, size_t count);

    // Jobs (message thread -> worker).
    struct Job
    {
        bool clear = false;
        uint64_t clearGeneration = 0;
        uint64_t captureGeneration = 0, loadGeneration = 0; // the newer of the two is shown
        std::optional<int64_t> finishCaptureAt;
        uint64_t captureEpoch = 0; // the recording finishCaptureAt refers to
        std::optional<juce::File> loadFile;
        int64_t loadTimelineStart = 0;
        std::optional<cantor::NoteList> loadNotes;
        bool loadPersist = false;
        double loadNotesRate = 0.0;
        std::optional<cantor::SoundSource> loadNotesSource; // the source loadNotes were detected with
        juce::String loadAnalysis;
        std::shared_ptr<const EmbeddedTake> loadEmbedded;
        bool conform = false;
        bool reanalyse = false;
        std::optional<cantor::NoteList> render;
        std::shared_ptr<const TakeData> renderTake;
    };
    std::mutex jobLock;
    Job pending;
    std::atomic<uint64_t> requested { 0 }, completed { 0 }; // jobs posted, and how many of them are done
    uint64_t taken = 0;                                     // worker only: `requested` when it last took the jobs
    std::atomic<bool> stopping { false };                   // cancels an analysis or render: the plug-in is closing

    // Results (worker -> message thread).
    struct Unsaved { juce::File file; ChannelPair audio; double sampleRate; };
    mutable std::mutex unsavedLock;
    std::vector<Unsaved> unsaved;  // unsavedLock
    juce::String saveError;        // unsavedLock
    juce::String damagedFile;      // unsavedLock: the shown take came from a file that is cut off
    uint64_t lastNoteSet = 0;      // worker only
    juce::uint32 lastSaveAttempt = 0; // worker only

    mutable std::mutex resultLock;
    std::optional<Result> result;
    juce::String status;
    std::atomic<bool> busy { false };
    std::atomic<int> soundSource { 0 };
    bool reanalysing = false; // worker thread: setSource is analysing the shown take again
    // Worker thread: the source this job analyses with, read when the job is taken (under jobLock). A switch after
    // that queues a re-analysis, so notes queued for one source never end up on another source's pitch track.
    cantor::SoundSource jobSource = cantor::SoundSource::voice;

    std::shared_ptr<const TakeData> take; // worker only
    uint64_t sourceGeneration = 0;        // worker only: generation of the take being made
    std::shared_ptr<const TakeData> renderedTake; // worker only: take that `rendered` was made from
    cantor::NoteList lastNotes;           // worker only: notes of the latest render

    std::vector<float> rendered[2]; // worker only: the latest render, updated in place

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (TakeEngine)
};
