#pragma once

#include <JuceHeader.h>

#include "cantor/LivePitch.h"
#include "cantor/Resynth.h"

#include <atomic>
#include <memory>
#include <mutex>
#include <optional>

/** Source audio of one take plus its analysis. Immutable once published. */
struct TakeData
{
    std::vector<float> audio;     // mono, at sampleRate
    double sampleRate = 44100.0;
    int64_t timelineStart = 0;    // host timeline sample where the take starts
    juce::File file;              // persisted copy of `audio`
    juce::Uuid id;                // kept when the take is converted to another sample rate
    cantor::SoundSource source = cantor::SoundSource::voice; // the range it was analysed with
    uint64_t generation = 0;      // request that produced it (kept on conversion)
    cantor::Analysis analysis;
};

/** Rendered audio for playback, read by the audio thread. Immutable once published. */
struct RenderedTake
{
    std::vector<float> audio;
    int64_t timelineStart = 0;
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
    acquire()/release(), which never lock or allocate. */
class TakeEngine : private juce::Thread
{
public:
    TakeEngine();
    ~TakeEngine() override;

    /** Message thread, before playback starts. If the rate changed, the take (audio,
        timeline position and notes) is converted on the worker and re-published. */
    void prepare (double sampleRate);

    // ---- audio thread --------------------------------------------------------
    /** Returns false if the capture FIFO overflowed. */
    bool pushCapture (const float* mono, int numSamples) noexcept;
    const RenderedTake* acquire() noexcept;
    void release() noexcept { audioInUse.store (nullptr); }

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
        re-segmented (project reload). `persist` saves a copy into the takes folder. */
    void loadFile (const juce::File& file, int64_t timelineStart, std::optional<cantor::NoteList> notes, bool persist,
                   uint64_t generation, double notesSampleRate = 0.0);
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
    bool isBusy() const { return busy.load(); }

    static juce::File takesFolder();
    /** For tests: keeps their takes out of the user's folder. Call before any engine exists. */
    static void setTakesFolder (const juce::File&);

private:
    void run() override;
    void drainCapture();
    void drainLocked (bool feedLiveView); // captureLock held
    void setSource (std::vector<float> audio, double sampleRate, int64_t timelineStart, juce::File file,
                    std::optional<cantor::NoteList> notes, bool persist, std::optional<juce::Uuid> convertedFrom = {}, bool recorded = false);
    void conformToRate();
    void reanalyse();
    void renderNow (const cantor::NoteList& notes);
    void publish (std::unique_ptr<RenderedTake> take);
    void collectRetired();
    void setStatus (const juce::String& s);

    std::atomic<double> sampleRate { 44100.0 };
    std::atomic<bool> prepared { false }; // loads wait for the real processing rate

    // Capture ring (audio thread writes, worker reads). captureLock guards resizing against
    // draining; both happen off the audio thread.
    std::mutex captureLock;
    juce::AbstractFifo captureFifo { 1 };
    std::vector<float> captureRing;
    std::vector<float> captureBuffer; // captureLock
    std::atomic<bool> capturing { false };
    std::atomic<uint64_t> captureEpoch { 0 };   // bumped by beginCapture: a new recording
    uint64_t drainedEpoch = 0;                  // captureLock: recording captureBuffer belongs to
    // A recording that ended but was not yet taken when Transfer was armed again (captureLock).
    std::vector<float> endedAudio;
    uint64_t endedEpoch = 0;
    std::vector<std::vector<float>> orphanedAudio;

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
        bool conform = false;
        bool reanalyse = false;
        std::optional<cantor::NoteList> render;
        std::shared_ptr<const TakeData> renderTake;
    };
    std::mutex jobLock;
    Job pending;

    // Results (worker -> message thread).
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
    std::shared_ptr<const TakeData> renderedTake; // worker only: take that `current` was rendered from
    cantor::NoteList lastNotes;           // worker only: notes of the latest render

    // Publication of rendered audio to the audio thread.
    std::atomic<RenderedTake*> published { nullptr };
    std::atomic<RenderedTake*> audioInUse { nullptr };
    std::unique_ptr<RenderedTake> current;
    std::vector<std::unique_ptr<RenderedTake>> retired;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (TakeEngine)
};
