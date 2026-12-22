#pragma once

#include <JuceHeader.h>

#include "Published.h"
#include "TakeEngine.h"
#include "cantor/MidiExport.h"

/** Host integration: transfer (capture) of host input, playback of the rendered take at
    the host timeline position, preview transport for standalone use, and state. The note
    list and edit history live here (message thread) so they survive closing the editor. */
class CantorAudioProcessor : public juce::AudioProcessor,
                             public juce::ChangeBroadcaster,
                             private juce::Timer
{
public:
    CantorAudioProcessor();
    ~CantorAudioProcessor() override;

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override { stopVoices(); }
    bool isBusesLayoutSupported (const BusesLayout& layouts) const override;
    void processBlock (juce::AudioBuffer<float>&, juce::MidiBuffer&) override;

    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }

    const juce::String getName() const override { return JucePlugin_Name; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    bool isMidiEffect() const override { return false; }
    double getTailLengthSeconds() const override { return 0.0; }

    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override { return {}; }
    void changeProgramName (int, const juce::String&) override {}

    void getStateInformation (juce::MemoryBlock& destData) override;
    void setStateInformation (const void* data, int sizeInBytes) override;

    // ---- message-thread API for the editor -----------------------------------
    const TakeData* getTake() const { return take.get(); }
    /** Bumped whenever the shown take changes (load, transfer, rate change, restore, new sound source). */
    uint64_t getTakeSerial() const { return takeSerial.load(); }
    const cantor::NoteList& getNotes() const { return notes; }

    /** Applies an undoable edit. Returns false (and records nothing) if `edit` returns false. */
    bool applyEdit (const std::function<bool (cantor::NoteList&)>& edit);
    /** For continuous gestures: one undo step from here, recorded at the first actual change. */
    void beginGesture();
    void updateDuringGesture (const cantor::NoteList& newNotes);
    bool undo();
    bool redo();
    bool canUndo() const { return history.canUndo(); }
    bool canRedo() const { return history.canRedo(); }

    /** Key and scale used by pitch correction and snapping. Saved with the project. */
    cantor::Scale getScale() const;
    void setScale (const cantor::Scale&);

    void setTransferArmed (bool armed);
    bool isTransferArmed() const { return transfer.load() != Transfer::idle; }
    bool isCapturing() const { return transfer.load() == Transfer::recording; }
    /** The live pitch of the recording in progress (BL-344); see TakeEngine::updateLiveCapture. */
    bool updateLiveCapture (LiveCapture& view) const { return engine.updateLiveCapture (view); }
    /** A recording, load or render is being processed on the worker. */
    bool isEngineBusy() const { return engine.isBusy(); }
    void loadAudioFile (const juce::File& file);

    void setPreviewPlaying (bool shouldPlay);
    bool isPreviewPlaying() const { return previewPlaying.load(); }
    /** Timeline sample to start preview from (and shown as the playhead when stopped). */
    void setPreviewPosition (int64_t timelineSample) { previewPosition.store (timelineSample); playhead.store (timelineSample); }
    int64_t getPlayheadPosition() const { return playhead.load(); }

    /** Highest output sample since the last call (1 = full scale), for the level meter. */
    float takeOutputPeak() { return outputPeak.exchange (0.0f); }
    juce::String getStatus() const;
    /** Something the user must know about (a recording that is not on disk); shown before anything else. */
    juce::String getWarning() const;

    /** Keeps a copy of the recording inside the project, so it opens on another computer. Off by default: it
        makes the project file as large as the (losslessly compressed) recording. Saved with the project. */
    void setKeepAudioInProject (bool keep);
    bool isAudioKeptInProject() const { return keepAudio.load(); }
    /** The project's recording was not found: `file` is it. False when nothing is missing. */
    bool isRecordingMissing() const;
    bool locateRecording (const juce::File& file);

    /** Hum-to-MIDI (BL-340): the take's edited notes as a Standard MIDI File, at the host tempo, with
        notes placed at their song position (time 0 = song start). Empty without a take. */
    std::vector<uint8_t> exportMidi (bool musical) const;

    /** Export Audio (BL-047): renders the shown take with its notes exactly as playback does and writes a WAV
        of the take (stereo if it is) (24-bit; 32-bit float if the render peaks above full scale, so nothing clips). Runs on a
        background thread; `done` is called on the message thread with an empty string or an error. The file is
        written beside its destination first and moved into place, so a failed export never leaves half a file. */
    void exportAudio (const juce::File& file, std::function<void (const juce::String& error)> done);
    bool isExportingAudio() const { return audioExports.load() > 0; }
    /** The export itself, on the calling thread (also used by tests). */
    static juce::String writeRenderedTake (const TakeData& take, const cantor::NoteList& notes, const juce::File& file);
    double getHostBpm() const { return hostBpm.load(); }

    /** MIDI preview (BL-343): playback plays the exported notes on a simple synth instead of the vocal. */
    void setMidiPreview (bool on, bool musical);
    bool isMidiPreview() const { return midiPreviewOn.load(); }
    bool isMidiPreviewMusical() const { return midiPreviewMusical; }
    /** Pitch-bend range written to exported MIDI (RPN 0) and used by the preview: 2, 12 or 24 st (BL-353). Saved with the project. */
    void setMidiBendRange (int semitones);
    int getMidiBendRange() const { return midiBendRange.load(); }
    /** What the exported/previewed MIDI plays (BL-348): as sung, or Hum-to-Bass. Saved with the project. */
    void setMidiInstrument (cantor::MidiInstrument i) { midiInstrument.store ((int) i); }
    /** Voice or whistle (BL-358): the pitch range the take is analysed with. Changing it analyses the shown take
        again, replacing its notes. Saved with the project. */
    void setSoundSource (cantor::SoundSource s) { engine.setSoundSource (s); }
    cantor::SoundSource getSoundSource() const { return engine.getSoundSource(); }
    cantor::MidiInstrument getMidiInstrument() const { return (cantor::MidiInstrument) midiInstrument.load(); }
    /** Message thread (the processor's timer calls it while on): queues a re-render on the preview
        thread when the take, notes, mode, tempo or scale changed. waitForMidiPreview: tests only. */
    void updateMidiPreview();
    bool waitForMidiPreview (int timeoutMs);
    double getProcessingSampleRate() const { return getSampleRate() > 0 ? getSampleRate() : 44100.0; }

    static constexpr int stateVersion = 1;

private:
    void timerCallback() override;
    /** Hands a recording that has ended to the engine; true if there was one. Any thread. */
    bool flushEndedCapture();
    /** Makes "take the ended recording + number it" and "number a load/restore" atomic with respect
        to each other (recursive: the load/restore holds it while flushing). */
    juce::CriticalSection orderLock;
    void notesChanged();
    void restoreState (const juce::ValueTree& state);
    void writeSettings (juce::ValueTree& state) const;
    /** The take as it is kept inside the project; encoded once per take. */
    std::shared_ptr<const EmbeddedTake> embeddedCopy (const TakeData& t);

    TakeEngine engine;
    /** The synth render of one take's notes; played only while it belongs to the current take. */
    struct MidiPreviewBuffer : RenderedTake { uint64_t takeSerial = 0; };
    struct MidiPreviewKey
    {
        std::shared_ptr<const TakeData> take; // held, so a new take can never reuse the address
        uint64_t takeSerial = 0;
        cantor::NoteList notes;
        bool musical = false;
        double bpm = 0.0;
        uint32_t scale = 0;
        int bendRange = 2;
        int instrument = 0;
        bool operator== (const MidiPreviewKey& o) const
        {
            return take == o.take && takeSerial == o.takeSerial && notes == o.notes && musical == o.musical && bpm == o.bpm && scale == o.scale
                && bendRange == o.bendRange && instrument == o.instrument;
        }
    };
    Published<MidiPreviewBuffer> midiPreview; // published only by the preview thread; declared first so it outlives the thread
    class MidiPreviewThread;
    std::unique_ptr<MidiPreviewThread> midiPreviewThread;
    std::atomic<bool> midiPreviewOn { false };
    std::atomic<int> midiBendRange { 2 };
    std::atomic<int> midiInstrument { 0 };
    std::atomic<uint64_t> takeSerial { 0 };   // bumped whenever `take` changes (load, transfer, rate change, restore)
    bool midiPreviewMusical = false;
    MidiPreviewKey midiPreviewKey;

    // Message thread.
    std::shared_ptr<const TakeData> take;
    cantor::NoteList notes;
    juce::ThreadPool exportPool { 1 };
    std::atomic<int> audioExports { 0 };
    cantor::EditHistory history;
    juce::String lastStatus;
    std::optional<cantor::NoteList> gestureStart;
    std::optional<juce::Uuid> gestureTake; // take the current gesture started on; its changes are refused on any other

    // Every load, recording and restore is numbered. Takes from before the latest restore are
    // never shown or saved. A restored state whose take has not been shown (slow load, missing
    // file, early save) is saved again as it was. Hosts may call the state functions from any thread.
    std::atomic<uint64_t> lastGeneration { 0 }, restoreGeneration { 0 };
    juce::CriticalSection stateLock; // guards `restored`, and writes to `take` and `notes` (saving may run on any thread)
    juce::ValueTree restored;
    std::atomic<bool> keepAudio { false };
    juce::CriticalSection embedLock; // guards the two below
    std::shared_ptr<const EmbeddedTake> embedded;
    std::weak_ptr<const TakeData> embeddedFrom;

    std::atomic<uint32_t> packedScale { 0xfff << 8 }; // type | root << 4 | custom mask << 8; hosts may restore state off the message thread

    // Audio <-> message thread flags.
    // Armed / recording is one value, so neither thread ever sees half of a change. While `inTransfer` is set the
    // audio thread is working on a recording; the message thread waits for it (a block at most) before it
    // finishes that recording or starts another.
    enum class Transfer { idle, armed, recording };
    std::atomic<Transfer> transfer { Transfer::idle };
    std::atomic<bool> inTransfer { false }, captureEnded { false }, captureOverflow { false };
    void waitForAudioThread() const;
    std::atomic<int64_t> captureStart { 0 };
    std::atomic<bool> previewPlaying { false };
    std::atomic<double> hostBpm { 120.0 };
    std::atomic<int> hostNumerator { 4 }, hostDenominator { 4 };
    std::atomic<int64_t> previewPosition { 0 }, playhead { 0 };

    std::atomic<float> outputPeak { 0.0f };

    // Audio thread only.
    int64_t expectedCapturePosition = 0;
    uint64_t offlineWaits = 0; // offline waits that timed out: not repeated for every block

    /** What is being played. A change crossfades from one voice to the next, so it never clicks. */
    struct Voice
    {
        const RenderedTake* audio = nullptr; // null: the input
        bool playing = false, preview = false;
        int64_t position = 0;                // timeline position of the next block
    };
    Voice voice, fadingVoice;
    int fadeDone = 0, fadeLength = 0; // samples; fading while fadeDone < fadeLength
    int edgeLength = 1;               // samples faded between the input and the take at the take's ends
    juce::AudioBuffer<float> fadeScratch;
    void chooseVoice (bool playing, bool preview, bool useInput, int64_t position) noexcept;
    void playVoices (juce::AudioBuffer<float>& buffer) noexcept;
    void addVoice (const Voice& v, float* const* channels, int numChannels, int numSamples) const noexcept;
    void stopVoices() noexcept;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (CantorAudioProcessor)
};
