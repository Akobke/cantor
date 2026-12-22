// Independent QA of the Sprint 8 audit fixes (commit 5212a3e). Each test states the wanted behaviour;
// a failing one reproduces an open defect. Set QA_VOCALS to a folder of WAVs to include real voices.

#include <JuceHeader.h>

#include "PluginEditor.h"
#include "PluginProcessor.h"
#include "cantor/AnalysisFile.h"
#include "cantor/Interpolation.h"
#include "Signals.h"
#include "TestHarness.h"

#include <chrono>
#include <cstdlib>
#include <random>
#include <thread>
#if ! JUCE_WINDOWS
 #include <csignal>
 #include <sys/resource.h>
#endif

using namespace cantor;
using Proc = CantorAudioProcessor;

namespace
{
constexpr double sr = 44100.0;
void pump (int ms) { juce::MessageManager::getInstance()->runDispatchLoopUntil (ms); }

juce::File scratch()
{
    static const auto d = juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("cantor_qa_audit2_" + juce::Uuid().toString());
    d.createDirectory();
    return d;
}

juce::File wavOf (const ChannelPair& x, const juce::String& name, double rate = sr)
{
    const auto f = scratch().getChildFile (name);
    CHECK (AudioFiles::writeWav (f, x, rate, 32).isEmpty());
    return f;
}

struct Folder // a takes folder of its own
{
    juce::File before = TakeEngine::takesFolder();
    explicit Folder (const juce::String& name) { TakeEngine::setTakesFolder (scratch().getChildFile (name)); }
    ~Folder() { TakeEngine::setTakesFolder (before); }
};

struct Head : juce::AudioPlayHead
{
    bool playing = false;
    int64_t pos = 0;
    juce::Optional<PositionInfo> getPosition() const override
    {
        PositionInfo i;
        i.setIsPlaying (playing);
        i.setTimeInSamples (pos);
        i.setBpm (120.0);
        return i;
    }
};

void setup (Proc& p, Head& head, double rate = sr, int channels = 2, int block = 512)
{
    juce::AudioProcessor::BusesLayout layout;
    const auto set = channels == 1 ? juce::AudioChannelSet::mono() : juce::AudioChannelSet::stereo();
    layout.inputBuses.add (set);
    layout.outputBuses.add (set);
    CHECK (p.setBusesLayout (layout));
    p.setRateAndBufferSizeDetails (rate, block);
    p.prepareToPlay (rate, block);
    p.setPlayHead (&head);
}

bool settle (Proc& p, int limitMs = 60000)
{
    for (int i = 0, idle = 0; i < limitMs / 10; ++i)
    {
        idle = p.getTake() != nullptr && ! p.isEngineBusy() && p.getStatus().endsWith (" notes") ? idle + 1 : 0;
        if (idle > 8) return true;
        pump (10);
    }
    return false;
}

std::vector<float> voice (double seconds, double hz = 220.0) { return signals::voice (sr, seconds, [=] (double) { return hz; }); }

ChannelPair stereoVoice (double seconds)
{
    ChannelPair s { voice (seconds), {} };
    s.right.assign (s.left.size(), 0.0f);
    for (size_t i = 30; i < s.left.size(); ++i) s.right[i] = 0.6f * s.left[i - 30];
    return s;
}

std::vector<float> play (Proc& p, Head& head, int64_t from, int64_t length, int block = 512, bool hostPlaying = true, int channel = 0, int channels = 2)
{
    std::vector<float> out;
    juce::MidiBuffer midi;
    for (int64_t done = 0; done < length; done += block)
    {
        juce::AudioBuffer<float> b (channels, block);
        b.clear();
        head.playing = hostPlaying;
        head.pos = from + done;
        p.processBlock (b, midi);
        out.insert (out.end(), b.getReadPointer (channel), b.getReadPointer (channel) + block);
    }
    return out;
}

double maxDiff (const std::vector<float>& a, const std::vector<float>& b, size_t from, size_t to)
{
    double m = 0.0;
    for (size_t i = from; i < std::min ({ to, a.size(), b.size() }); ++i) m = std::max (m, (double) std::abs (a[i] - b[i]));
    return m;
}

bool shiftAll (Proc& p, double st)
{
    return p.applyEdit ([=] (NoteList& notes) { for (auto& n : notes) n.pitchShift = st; return true; });
}

std::vector<float> renderOf (const TakeData& t, const NoteList& notes, int channel = 0)
{
    const auto& x = t.channel (channel);
    return render (x.data(), (int64_t) x.size(), t.analysis.track, t.analysis.marks, notes);
}

juce::ValueTree treeOf (Proc& p)
{
    juce::MemoryBlock state;
    p.getStateInformation (state);
    return juce::ValueTree::fromXml (*juce::AudioProcessor::getXmlFromBinary (state.getData(), (int) state.getSize()));
}

void restore (Proc& p, const juce::ValueTree& t)
{
    juce::MemoryBlock state;
    juce::AudioProcessor::copyXmlToBinary (*t.createXml(), state);
    p.setStateInformation (state.getData(), (int) state.getSize());
}

std::vector<juce::File> vocals()
{
    std::vector<juce::File> out;
    if (const auto* dir = std::getenv ("QA_VOCALS"))
        for (const auto& f : juce::File (dir).findChildFiles (juce::File::findFiles, true, "*.wav"))
            if (f.getFileName().containsIgnoreCase ("vocal") && f.getSize() > 300000 && f.getSize() < 8000000 && out.size() < 14) out.push_back (f);
    return out;
}
}

// ---- playback ---------------------------------------------------------------------------------------------------

TEST ("playback stress: audio thread against edits, undo, MIDI preview, restores and re-prepares; then exact")
{
    Folder folder ("stress");
    std::mt19937 rng (7);
    Head head;
    Proc p;
    setup (p, head, sr, 2, 256);
    p.loadAudioFile (wavOf (stereoVoice (4.0), "stress.wav"));
    CHECK (settle (p));
    const auto saved = treeOf (p);
    std::atomic<bool> stop { false }, hold { false }, held { false };
    std::atomic<int> bad { 0 }, blocks { 0 };
    std::thread audio ([&]
    {
        std::mt19937 r (11);
        juce::MidiBuffer midi;
        int64_t pos = -1000;
        for (; ! stop.load();)
        {
            if (hold.load()) { held.store (true); std::this_thread::sleep_for (std::chrono::milliseconds (1)); continue; }
            held.store (false);
            const int sizes[] = { 0, 1, 2, 17, 64, 256, 256, 333, 1024, 5000 };
            const int n = sizes[r() % 10];
            juce::AudioBuffer<float> b (2, n);
            b.clear();
            if (r() % 40 == 0) pos = (int64_t) (r() % 200000) - 5000; // loop or jump
            head.playing = r() % 200 < 150;
            head.pos = pos;
            p.processBlock (b, midi);
            pos += n;
            ++blocks;
            for (int ch = 0; ch < 2; ++ch)
                for (int i = 0; i < n; ++i)
                    if (const float v = b.getSample (ch, i); ! (std::abs (v) < 4.0f)) ++bad;
            if (r() % 8 == 0) std::this_thread::sleep_for (std::chrono::microseconds (300));
        }
    });
    double rate = sr;
    for (int k = 0; k < (cantor_test::sanitized ? 250 : 600); ++k)
    {
        switch (rng() % 12)
        {
            case 0: case 1: case 2: shiftAll (p, (double) (rng() % 25) - 12.0); break;
            case 3: p.undo(); break;
            case 4: p.redo(); break;
            case 5: p.setMidiPreview (true, rng() % 2 == 0); break;
            case 6: p.setMidiPreview (false, false); break;
            case 7: p.setPreviewPlaying (rng() % 2 == 0); break;
            case 8: p.setPreviewPosition ((int64_t) (rng() % 170000)); break;
            case 9: if (rng() % 4 == 0) restore (p, saved); break;
            case 10:
                if (rng() % 4 != 0) break;
                hold = true;
                while (! held.load()) std::this_thread::sleep_for (std::chrono::milliseconds (1));
                if (rng() % 2) p.releaseResources();
                rate = rate == sr ? 48000.0 : sr;
                p.setRateAndBufferSizeDetails (rate, 256);
                p.prepareToPlay (rate, 256);
                held = false;
                hold = false;
                break;
            default: pump ((int) (rng() % 25)); break;
        }
        pump ((int) (rng() % 8));
    }
    stop = true;
    audio.join();
    CHECK_MSG (bad.load() == 0 && blocks.load() > 1000, "%d bad samples in %d blocks", bad.load(), blocks.load());
    p.setPreviewPlaying (false);
    p.setMidiPreview (false, false);
    CHECK_MSG (settle (p), "stuck: take %d busy %d status %s", (int) (p.getTake() != nullptr), (int) p.isEngineBusy(), p.getStatus().toRawUTF8());
    shiftAll (p, 1.25);
    CHECK (settle (p));
    play (p, head, 0, 2048);
    for (int ch = 0; ch < 2; ++ch)
    {
        const auto want = renderOf (*p.getTake(), p.getNotes(), ch);
        const auto got = play (p, head, 0, (int64_t) want.size(), 377, true, ch);
        CHECK_MSG (maxDiff (got, want, 512, want.size() - 512) < 1e-6, "channel %d off by %g afterwards", ch, maxDiff (got, want, 512, want.size() - 512));
    }
}

TEST ("blocks: 1 sample to far over the prepared size give the same audio, also through a fade; mono too")
{
    Folder folder ("blocks");
    for (const int channels : { 2, 1 })
    {
        std::vector<float> reference;
        for (const int block : { 256, 1, 7, 8192, 44100 })
        {
            Head head;
            Proc p;
            setup (p, head, sr, channels, 256);
            p.loadAudioFile (wavOf (stereoVoice (2.0), "blocks.wav"));
            CHECK (settle (p));
            play (p, head, 0, 44100, 44100, true, 0, channels);
            shiftAll (p, 3.0);
            CHECK (settle (p));
            const auto out = play (p, head, 44100, 44100, block, true, 0, channels); // starts with the 8 ms fade
            if (reference.empty()) reference = out;
            CHECK_MSG (maxDiff (out, reference, 0, 44100) < 2e-6, "%d ch, block %d: differs by %g", channels, block, maxDiff (out, reference, 0, 44100));
        }
    }
}

// ---- worker and offline -----------------------------------------------------------------------------------------

TEST ("worker: thousands of posts at every phase of its sleep are all done")
{
    Folder folder ("worker");
    TakeEngine e;
    e.prepare (sr);
    const auto file = wavOf ({ voice (0.3), {} }, "short.wav");
    std::mt19937 rng (3);
    int late = 0;
    double worst = 0.0;
    for (int k = 0; k < 400; ++k)
    {
        const auto t0 = std::chrono::steady_clock::now();
        const auto n = rng() % 5;
        if (n == 0) e.loadFile (file, 0, std::nullopt, false, (uint64_t) k + 1);
        else if (n == 1) e.clear ((uint64_t) k + 1);
        else if (n == 2) e.setSoundSource (rng() % 2 ? SoundSource::whistle : SoundSource::voice);
        else if (n == 3) { e.beginCapture(); std::vector<float> x (3000, 0.1f); e.pushCapture (x.data(), 3000); e.finishCapture (0, (uint64_t) k + 1); }
        else e.requestRender ({}, nullptr);
        if (rng() % 3) std::this_thread::sleep_for (std::chrono::microseconds (rng() % 3000));
        if (rng() % 2 && ! e.waitUntilUpToDate (5000)) ++late;
        worst = std::max (worst, std::chrono::duration<double> (std::chrono::steady_clock::now() - t0).count());
    }
    CHECK_MSG (late == 0 && e.waitUntilUpToDate (5000) && ! e.isBusy(), "%d jobs never done; longest wait %.2f s", late, worst);
}

TEST ("offline: a restore before prepareToPlay is heard from the first block")
{
    Folder folder ("before prepare");
    Head h;
    Proc p;
    setup (p, h);
    p.loadAudioFile (wavOf ({ voice (3.0), {} }, "early.wav"));
    CHECK (settle (p) && shiftAll (p, 4.0) && settle (p));
    const auto saved = treeOf (p);
    const auto want = renderOf (*p.getTake(), p.getNotes());
    for (int k = 0; k < 20; ++k)
    {
        Head h2;
        Proc q;
        restore (q, saved);
        if (k % 2) juce::Thread::sleep (k);
        q.setNonRealtime (true);
        setup (q, h2);
        const auto out = play (q, h2, 512, 44100);
        const std::vector<float> w (want.begin() + 512, want.begin() + 512 + 44100);
        CHECK_MSG (maxDiff (out, w, 0, 44100) < 1e-6, "run %d: off by %g", k, maxDiff (out, w, 0, 44100));
    }
}

TEST ("offline: an edit made just before a bounce at another sample rate is in the bounce")
{
    Folder folder ("bounce rate");
    Head h;
    Proc p;
    setup (p, h);
    const auto one = voice (5.0);
    std::vector<float> x;
    for (int i = 0; i < 24; ++i) x.insert (x.end(), one.begin(), one.end());
    p.loadAudioFile (wavOf ({ x, {} }, "long.wav"));
    CHECK (settle (p));
    int lost = 0;
    const int runs = 6;
    for (int k = 0; k < runs; ++k)
    {
        // A first edit keeps the worker rendering while the second one (mute everything) is made.
        p.applyEdit ([] (NoteList& n) { for (auto& v : n) { v.muted = false; v.pitchShift += 1.0; } return true; });
        for (int i = 0; i < 2000 && p.getStatus() != "Rendering..."; ++i) juce::Thread::sleep (1);
        p.applyEdit ([] (NoteList& n) { for (auto& v : n) v.muted = true; return true; });
        // The host bounces on the message thread, so no timer runs.
        p.setNonRealtime (true);
        const double rate = k % 2 ? sr : 48000.0;
        p.setRateAndBufferSizeDetails (rate, 512);
        p.prepareToPlay (rate, 512);
        const auto out = play (p, h, 44100, 44100);
        lost += signals::rms (out, 0, out.size()) > 0.001;
        p.setNonRealtime (false);
        CHECK (settle (p));
    }
    CHECK_MSG (lost == 0, "%d of %d bounces played the version before the last edit", lost, runs);
}

TEST ("offline: with Hear MIDI on, a bounce right after an edit has the edited notes")
{
    Folder folder ("bounce midi");
    Head h;
    Proc p;
    setup (p, h);
    const auto one = voice (0.5);
    std::vector<float> x;
    for (int i = 0; i < 400; ++i) { x.insert (x.end(), one.begin(), one.end()); x.insert (x.end(), 4410, 0.0f); }
    p.loadAudioFile (wavOf ({ x, {} }, "midi.wav"));
    CHECK (settle (p));
    p.setMidiPreview (true, false);
    CHECK (p.waitForMidiPreview (10000));
    p.applyEdit ([] (NoteList& n) { for (auto& v : n) v.muted = true; return true; });
    p.setNonRealtime (true);
    const auto out = play (p, h, 44100, 22050);
    CHECK_MSG (signals::rms (out, 0, out.size()) < 1e-4, "old preview heard, rms %.3f", signals::rms (out, 0, out.size()));
}

TEST ("Transfer: a sample rate change in the middle of a recording never gives a take of mixed rates")
{
    Folder folder ("rate mid recording");
    Head h;
    Proc p;
    setup (p, h);
    p.setTransferArmed (true);
    juce::MidiBuffer midi;
    auto record = [&] (double rate, int64_t from, int blocks)
    {
        for (int k = 0; k < blocks; ++k)
        {
            juce::AudioBuffer<float> b (2, 512);
            for (int i = 0; i < 512; ++i)
                for (int ch = 0; ch < 2; ++ch) b.setSample (ch, i, 0.5f * (float) std::sin (2 * M_PI * 220.0 * (double) (from + k * 512 + i) / rate));
            h.playing = true;
            h.pos = from + k * 512;
            p.processBlock (b, midi);
            if (k % 16 == 0) pump (1);
        }
    };
    record (sr, 0, 172);
    p.setRateAndBufferSizeDetails (88200.0, 512);
    p.prepareToPlay (88200.0, 512);
    record (88200.0, 172 * 512, 172);
    h.playing = false;
    juce::AudioBuffer<float> b (2, 512);
    b.clear();
    p.processBlock (b, midi);
    CHECK (settle (p));
    for (const auto& n : p.getNotes())
        CHECK_MSG (std::abs (n.originalPitch - 57.0) < 0.5, "a 220 Hz input became a note at %.2f (57 is right)", n.originalPitch);
}

// ---- projects ---------------------------------------------------------------------------------------------------

TEST ("project: the copy inside is used when the recording on disk is damaged, not only when it is missing")
{
    Folder folder ("damaged");
    Head h;
    Proc p;
    setup (p, h);
    p.loadAudioFile (wavOf (stereoVoice (1.5), "damaged.wav"));
    CHECK (settle (p));
    p.setKeepAudioInProject (true);
    const auto saved = treeOf (p);
    p.getTake()->file.replaceWithText ("x");
    Head h2;
    Proc q;
    setup (q, h2);
    restore (q, saved);
    CHECK_MSG (settle (q, 4000), "status '%s'", q.getStatus().toRawUTF8());
}

TEST ("project: an analysis carried inside is used even if it was never on disk")
{
    juce::ValueTree saved;
    std::vector<double> marks;
    {
        const auto blocked = scratch().getChildFile ("blocked");
        blocked.replaceWithText ("in the way");
        Folder folder ("blocked");
        Head h;
        Proc p;
        setup (p, h);
        p.loadAudioFile (wavOf ({ voice (1.5), {} }, "carried.wav"));
        CHECK (settle (p));
        saved = treeOf (p);
        CHECK (saved.hasProperty ("audio") && saved.hasProperty ("analysisData"));
        // Stand in for an older version's different result.
        auto a = p.getTake()->analysis;
        for (auto& f : a.track.frames) f.f0 *= 1.01;
        const auto bytes = saveAnalysis (a, { sr, (int64_t) p.getTake()->audio.size(), SoundSource::voice });
        saved.setProperty ("analysisData", juce::MemoryBlock (bytes.data(), bytes.size()), nullptr);
    }
    Folder folder ("carried elsewhere");
    Head h;
    Proc q;
    setup (q, h);
    restore (q, saved);
    CHECK (settle (q));
    if (q.getTake() == nullptr) return;
    const double f0 = q.getTake()->analysis.track.frames[150].f0;
    CHECK_MSG (std::abs (f0 - 222.2) < 0.3, "analysed again (%.2f Hz): the saved analysis has no id, so it is ignored", f0);
}

TEST ("project: a hostile analysis id cannot write outside the recordings folder")
{
    Folder folder ("hostile");
    const auto victim = scratch().getChildFile ("victim.analysis");
    victim.replaceWithText ("precious");
    Head h;
    Proc p;
    setup (p, h);
    p.loadAudioFile (wavOf ({ voice (1.0), {} }, "hostile.wav"));
    CHECK (settle (p));
    p.setKeepAudioInProject (true);
    auto saved = treeOf (p);
    const auto name = p.getTake()->file.getFileNameWithoutExtension();
    p.getTake()->file.deleteFile();
    for (const auto& id : juce::StringArray { "/../../victim", "x/../../victim", "/../../../" + scratch().getFileName() + "/victim" })
    {
        auto t = saved.createCopy();
        t.setProperty ("analysis", id, nullptr);
        t.setProperty ("takeFile", "/nowhere/" + name + "-" + juce::String (id.hashCode()) + ".wav", nullptr);
        Head h2;
        Proc q;
        setup (q, h2);
        restore (q, t);
        settle (q, 5000);
        CHECK_MSG (victim.loadFileAsString() == "precious", "id '%s' overwrote %s", id.toRawUTF8(), victim.getFullPathName().toRawUTF8());
        victim.replaceWithText ("precious");
    }
}

TEST ("project: damaged embedded audio never makes a huge or non-finite take")
{
    double rate = 0.0;
    EmbeddedTake kept;
    AudioFiles::encodeFlac ({ voice (1.0), {} }, sr, kept);
    auto& flac = kept.audio;
    CHECK (AudioFiles::decodeFlac (kept, rate).size() == 44100);
    // Total samples: the low 36 bits of STREAMINFO bytes 10..17 (after "fLaC" and a 4-byte block header).
    auto* d = static_cast<uint8_t*> (flac.getData());
    const int64_t claimed = 60000000;
    for (int i = 0; i < 4; ++i) d[8 + 14 + i] = (uint8_t) (claimed >> (24 - 8 * i));
    const auto out = AudioFiles::decodeFlac (kept, rate);
    CHECK_MSG (out.size() <= 2 * 44100, "%d kB of data with one damaged field decode to %d MB", (int) flac.getSize() / 1000, (int) (out.size() * 4 / 1000000));

    // Random damage: no crash.
    std::mt19937 rng (5);
    for (int k = 0; k < 300; ++k)
    {
        EmbeddedTake damaged;
        AudioFiles::encodeFlac ({ voice (0.2), {} }, sr, damaged);
        auto& bad = damaged.audio;
        for (int j = 0; j < 4; ++j) static_cast<uint8_t*> (bad.getData())[26 + rng() % (bad.getSize() - 26)] ^= (uint8_t) (1 + rng() % 255);
        if (k % 5 == 0) bad.setSize (rng() % bad.getSize());
        const auto x = AudioFiles::decodeFlac (damaged, rate);
        CHECK (x.size() <= 100000);
    }

    Folder folder ("gain");
    Head h;
    Proc p;
    setup (p, h);
    p.loadAudioFile (wavOf ({ voice (1.0), {} }, "gain.wav"));
    CHECK (settle (p));
    p.setKeepAudioInProject (true);
    auto saved = treeOf (p);
    p.getTake()->file.deleteFile();
    saved.setProperty ("audioGain", 1e30, nullptr);
    Head h2;
    Proc q;
    setup (q, h2);
    restore (q, saved);
    settle (q, 8000);
    const auto heard = play (q, h2, 0, 44032);
    float peak = 0.0f;
    for (const float v : heard) peak = std::max (peak, std::abs (v));
    CHECK_MSG (peak < 100.0f, "a damaged gain reaches the host at a peak of %g", (double) peak);
}

TEST ("project: files saved before this version (no new fields) open with their notes")
{
    Folder folder ("old project");
    Head h;
    Proc p;
    setup (p, h);
    p.loadAudioFile (wavOf ({ voice (2.0), {} }, "old.wav"));
    CHECK (settle (p) && shiftAll (p, 2.0) && settle (p));
    auto saved = treeOf (p);
    for (const char* n : { "keepAudio", "analysis", "audio", "audioGain", "analysisData" }) saved.removeProperty (n, nullptr);
    const auto want = renderOf (*p.getTake(), p.getNotes());
    for (const auto& f : TakeEngine::takesFolder().findChildFiles (juce::File::findFiles, false, "*.analysis")) f.deleteFile();
    Head h2;
    Proc q;
    setup (q, h2);
    restore (q, saved);
    CHECK (settle (q) && q.getNotes() == p.getNotes() && ! q.isAudioKeptInProject());
    const auto got = play (q, h2, 0, (int64_t) want.size());
    CHECK (maxDiff (got, want, 512, want.size() - 512) < 1e-6);
}

TEST ("locate: settings changed while the recording was missing are kept")
{
    Folder folder ("locate");
    Head h;
    Proc p;
    setup (p, h);
    p.loadAudioFile (wavOf ({ voice (1.0), {} }, "locate.wav"));
    CHECK (settle (p));
    const auto saved = treeOf (p);
    const auto moved = scratch().getChildFile ("located.wav");
    CHECK (p.getTake()->file.moveFileTo (moved));
    Head h2;
    Proc q;
    setup (q, h2);
    restore (q, saved);
    for (int i = 0; i < 300 && ! q.isRecordingMissing(); ++i) pump (10);
    q.setMidiBendRange (24);
    q.setKeepAudioInProject (true);
    CHECK (q.locateRecording (moved) && settle (q));
    CHECK_MSG (q.getMidiBendRange() == 24 && q.isAudioKeptInProject(), "bend range %d, keep audio %d", q.getMidiBendRange(), (int) q.isAudioKeptInProject());
}

TEST ("unused files: the saved analysis of a located recording in use is never offered")
{
    Folder folder ("unused");
    const auto outside = wavOf ({ voice (1.0), {} }, "outside.wav");
    Head h;
    Proc p;
    setup (p, h);
    p.loadAudioFile (outside);
    CHECK (settle (p));
    auto saved = treeOf (p);
    p.getTake()->file.deleteFile();
    Head h2;
    Proc q;
    setup (q, h2);
    restore (q, saved);
    for (int i = 0; i < 300 && ! q.isRecordingMissing(); ++i) pump (10);
    CHECK (q.locateRecording (outside) && settle (q));
    const auto now = treeOf (q);
    const auto analysis = TakeEngine::analysisFile (q.getTake()->file, q.getTake()->analysisId);
    CHECK (analysis.existsAsFile());
    analysis.setLastModificationTime (juce::Time::getCurrentTime() - juce::RelativeTime::days (100));
    Head h3;
    Proc r; // the project is opened and saved today
    setup (r, h3);
    restore (r, now);
    CHECK (settle (r));
    treeOf (r);
    CHECK_MSG (! TakeEngine::unusedFiles (90).contains (analysis), "%s is offered for the Trash while its project is open", analysis.getFileName().toRawUTF8());
}

// ---- saving -----------------------------------------------------------------------------------------------------

#if ! JUCE_WINDOWS
TEST ("writeWav: a disk that fills up at any point is reported, and the old file survives")
{
    std::signal (SIGXFSZ, SIG_IGN);
    const auto file = scratch().getChildFile ("full.wav");
    rlimit before {};
    getrlimit (RLIMIT_FSIZE, &before);
    int silent = 0, cases = 0, damaged = 0;
    juce::String example;
    for (const int length : { 1000, 3000, 20000, 65536, 100000 })
    {
        const ChannelPair x { voice (length / sr + 0.01), {} };
        const auto old = ChannelPair { std::vector<float> (500, 0.25f), {} };
        const auto whole = (int64_t) x.size() * 4;
        for (const double part : { 0.0, 0.3, 0.6, 0.9, 0.99, 0.999 })
        {
            CHECK (AudioFiles::writeWav (file, old, sr, 32).isEmpty());
            rlimit l = before;
            l.rlim_cur = (rlim_t) ((double) whole * part);
            setrlimit (RLIMIT_FSIZE, &l);
            const auto error = AudioFiles::writeWav (file, x, sr, 32);
            setrlimit (RLIMIT_FSIZE, &before);
            ++cases;
            double rate = 0.0;
            const auto back = AudioFiles::read (file, rate);
            if (error.isEmpty() && back.left != x.left)
            {
                ++silent;
                example = juce::String (x.size()) + " samples, room for " + juce::String (part * 100, 1) + "%";
            }
            if (error.isNotEmpty() && back.left != old.left) ++damaged;
        }
    }
    CHECK_MSG (silent == 0, "%d of %d failed writes reported as success, and replaced the old file (e.g. %s)", silent, cases, example.toRawUTF8());
    CHECK_MSG (damaged == 0, "%d reported failures destroyed the old file", damaged);
    CHECK (scratch().findChildFiles (juce::File::findFiles, false, ".cantor-*").isEmpty());
}
#endif

TEST ("saving: one recording that can never be written does not hold back the others")
{
    Folder folder ("retry");
    const auto dir = TakeEngine::takesFolder();
    dir.deleteFile();
    dir.replaceWithText ("in the way");
    Head h;
    Proc p;
    setup (p, h);
    p.setKeepAudioInProject (true);
    // First: a project whose embedded recording's name is taken by a folder. Then a new recording.
    p.loadAudioFile (wavOf ({ voice (0.5), {} }, "first.wav"));
    CHECK (settle (p));
    const auto stuck = p.getTake()->file;
    p.loadAudioFile (wavOf ({ voice (0.6), {} }, "second.wav"));
    for (int i = 0; i < 500 && p.getTake()->file == stuck; ++i) pump (10);
    CHECK (settle (p));
    const auto second = p.getTake()->file;
    dir.deleteFile();
    dir.createDirectory();
    stuck.createDirectory();
    for (int i = 0; i < 1300 && ! second.existsAsFile(); ++i) pump (10);
    CHECK_MSG (second.existsAsFile(), "still not saved after 13 s: '%s'", p.getWarning().toRawUTF8());
}

// ---- resynthesis ------------------------------------------------------------------------------------------------

namespace
{
/** Random chains of edits: the partial update must equal a full render, bit for bit. */
void fuzzChanges (const std::vector<float>& x, double rate, const char* name, int rounds, unsigned seed)
{
    const auto a = analyse (x.data(), (int64_t) x.size(), rate);
    if (a.notes.empty()) return;
    std::mt19937 rng (seed);
    auto uniform = [&] (double lo, double hi) { return lo + (hi - lo) * (double) (rng() % 100000) / 100000.0; };
    const auto n = (int64_t) x.size();
    auto notes = a.notes;
    auto audio = render (x.data(), n, a.track, a.marks, notes);
    int wrong = 0;
    double worst = 0.0;
    int64_t where = 0;
    for (int k = 0; k < rounds; ++k)
    {
        auto next = notes;
        auto& note = next[rng() % next.size()];
        switch (rng() % 7)
        {
            case 0: case 1: note.pitchShift = uniform (-12, 12); break;
            case 2: note.muted = ! note.muted; break;
            case 3: note.driftCorrection = uniform (0, 1); note.modulationScale = uniform (0, 2); break;
            case 4: { const auto len = note.end - note.start; note.outStart = note.start; note.outEnd = note.start + (int64_t) ((double) len * uniform (0.5, 1.0)); break; }
            case 5: note = a.notes[(size_t) (&note - next.data())]; break;
            default: if (note.end - note.start > 4000) { note.end -= 1000 + (int64_t) (rng() % 1500); if (note.isRetimed()) { note.outStart = note.start; note.outEnd = note.end; } } break;
        }
        const auto range = renderChanges (x.data(), n, a.track, a.marks, notes, next, audio);
        const auto full = render (x.data(), n, a.track, a.marks, next);
        const auto d = maxDiff (audio, full, 0, full.size());
        if (d > 0.0)
        {
            ++wrong;
            if (d > worst) { worst = d; for (size_t i = 0; i < full.size(); ++i) if (std::abs (audio[i] - full[i]) >= d) { where = (int64_t) i; break; } }
            juce::ignoreUnused (range);
        }
        audio = full;
        notes = next;
    }
    CHECK_MSG (wrong == 0, "%s: %d of %d updates differ, worst %g at %lld", name, wrong, rounds, worst, (long long) where);
}
}

TEST ("renderChanges equals render under random edits")
{
    std::mt19937 rng (9);
    for (unsigned s = 0; s < 6; ++s)
    {
        std::vector<float> x;
        for (int k = 0; k < 10; ++k)
        {
            const auto v = signals::voice (sr, 0.25 + 0.05 * (rng() % 8), [f = 110.0 * std::exp2 ((rng() % 24) / 12.0)] (double t) { return f * (1.0 + 0.01 * std::sin (30 * t)); });
            x.insert (x.end(), v.begin(), v.end());
            const auto gap = signals::noise (sr, 0.02 * (rng() % 10), 0.03f);
            x.insert (x.end(), gap.begin(), gap.end());
        }
        fuzzChanges (x, sr, "synthetic", 60, s);
    }
    for (const auto& f : vocals())
    {
        double rate = 0.0;
        const auto v = AudioFiles::read (f, rate);
        if (! v.empty()) fuzzChanges (v.left, rate, "real voice", 25, 1);
    }
}

TEST ("stretched noise in stereo: both channels get the same grain gains")
{
    // Centred noise plus a quieter independent side: the balance must not wobble with the grains.
    const auto c = signals::noise (sr, 2.0, 0.3f);
    std::vector<float> r (c.size());
    for (size_t i = 0; i < c.size(); ++i) r[i] = -c[i];
    PitchTrack track;
    track.sampleRate = sr;
    track.hop = 221;
    track.frames.resize (c.size() / 221 + 1);
    Note n;
    n.id = 1; n.start = 22050; n.end = 44100; n.outStart = 22050; n.outEnd = 55125;
    const auto a = render (c.data(), (int64_t) c.size(), track, {}, { n }), b = render (r.data(), (int64_t) r.size(), track, {}, { n });
    double worst = 0.0;
    for (size_t i = 0; i < a.size(); ++i) worst = std::max (worst, (double) std::abs (a[i] + b[i]));
    CHECK_MSG (worst < 1e-6, "an inverted side no longer cancels: %g", worst);
}

// ---- editor (commit 6b60ea8) ------------------------------------------------------------------------------------

namespace
{
/** A vocal of many short notes; every fourth is quiet. */
std::vector<float> song (double seconds)
{
    std::vector<float> x;
    for (int k = 0; (double) x.size() < seconds * sr; ++k)
    {
        const auto v = voice (0.35, 220.0 * std::exp2 (((k * 5) % 12) / 12.0));
        for (const float f : v) x.push_back (f * (k % 4 == 3 ? 0.2f : 1.0f));
        x.insert (x.end(), (size_t) (0.1 * sr), 0.0f);
    }
    return x;
}

template <typename T> T* find (juce::Component& c, const std::function<bool (T&)>& ok)
{
    for (auto* child : c.getChildren())
        if (auto* t = dynamic_cast<T*> (child); t != nullptr && ok (*t)) return t;
    return nullptr;
}
juce::TextButton* button (juce::Component& c, const juce::String& text)
{
    return find<juce::TextButton> (c, [&] (juce::TextButton& b) { return b.getButtonText() == text; });
}
NoteEditor* roll (juce::Component& c) { return find<NoteEditor> (c, [] (NoteEditor&) { return true; }); }

int differing (const juce::Image& a, const juce::Image& b, float by)
{
    int n = 0;
    for (int y = 0; y < a.getHeight(); ++y)
        for (int x = 0; x < a.getWidth(); ++x)
            n += std::abs (a.getPixelAt (x, y).getPerceivedBrightness() - b.getPixelAt (x, y).getPerceivedBrightness()) > by;
    return n;
}
}

TEST ("ui2: takes replaced while the playhead moves and the editor is open (run with ASan)")
{
    Folder folder ("ui replace");
    Head h;
    Proc p;
    setup (p, h);
    const auto a = wavOf ({ voice (0.6), {} }, "ui a.wav"), b = wavOf ({ voice (0.7), {} }, "ui b.wav");
    p.loadAudioFile (a);
    CHECK (settle (p));
    std::unique_ptr<juce::AudioProcessorEditor> e (p.createEditor());
    for (int k = 0; k < 40; ++k)
    {
        p.loadAudioFile (k % 2 ? a : b);
        for (int i = 0; i < 25; ++i)
        {
            play (p, h, (k * 25 + i) * 512, 512);
            pump (7);
        }
    }
    CHECK (settle (p));
}

TEST ("ui2: closing the editor with a menu, list or dialog open; two editors at once")
{
    Folder folder ("ui close");
    Head h;
    Proc p;
    setup (p, h);
    p.loadAudioFile (wavOf ({ voice (1.0), {} }, "ui close.wav"));
    CHECK (settle (p));
    const auto old = TakeEngine::takesFolder().getChildFile ("old.wav");
    old.replaceWithText ("old");
    old.setLastModificationTime (juce::Time::getCurrentTime() - juce::RelativeTime::days (100));
    int open = 0;
    for (int k = 0; k < 18; ++k)
    {
        std::unique_ptr<juce::AudioProcessorEditor> e (p.createEditor()), other (k % 3 == 0 ? p.createEditor() : nullptr);
        e->addToDesktop (0);
        e->setVisible (true);
        pump (20);
        switch (k % 6)
        {
            case 0: button (*e, "Settings")->onClick(); break;
            case 1: find<juce::TextButton> (*e, [] (juce::TextButton& b) { return b.getButtonText() == "Correct Pitch" && b.getY() < 60; })->onClick(); break;
            case 2: button (*e, "Export...")->onClick(); break;
            case 3: find<juce::ComboBox> (*e, [] (juce::ComboBox&) { return true; })->showPopup(); break;
            case 4: juce::AlertWindow::showOkCancelBox (juce::MessageBoxIconType::WarningIcon, "t", "text", "OK", "Cancel", e.get(), juce::ModalCallbackFunction::create ([] (int) {})); break;
            default: break;
        }
        pump (40);
        open += juce::ModalComponentManager::getInstance()->getNumModalComponents() > 0; // (macOS closes menus when another app comes to the front)
        e.reset();
        pump (60);
        if (other != nullptr) { shiftAll (p, k); pump (60); other.reset(); }
        for (int i = 0; i < juce::Desktop::getInstance().getNumComponents(); ++i) // redraw what is left with no editor
            if (auto* c = juce::Desktop::getInstance().getComponent (i); ! c->getLocalBounds().isEmpty())
                c->createComponentSnapshot (c->getLocalBounds());
        juce::ModalComponentManager::getInstance()->cancelAllModalComponents();
        pump (40);
    }
    CHECK (old.existsAsFile());
    CHECK_MSG (open >= (JUCE_MAC ? 5 : 1 /* Windows closes menus by itself without a screen */), "only %d editors closed with something open", open);
}

TEST ("ui2: a playhead strip repaint gives the same picture as a full one; muted, selected, shaped, any zoom")
{
    Folder folder ("ui strips");
    Head h;
    Proc p;
    setup (p, h);
    p.loadAudioFile (wavOf ({ song (8.0), {} }, "ui strips.wav"));
    CHECK (settle (p));
    p.applyEdit ([] (NoteList& n) { for (size_t i = 0; i < n.size(); ++i) { n[i].muted = i % 5 == 2; n[i].pitchShift = i % 3; } return true; });
    CHECK (settle (p));
    NoteEditor v (p);
    v.setSize (900, 460);
    v.refresh();
    v.zoomToFit();
    std::mt19937 rng (4);
    for (const double zoom : { 1.0, 0.3, 4.0, 60.0 })
    {
        v.zoomTime (zoom);
        for (const bool all : { false, true })
        {
            if (all) v.keyPressed (juce::KeyPress ('A', juce::ModifierKeys::commandModifier, 0));
            auto image = v.createComponentSnapshot (v.getLocalBounds(), true, 1.0f);
            const auto fresh = image.createCopy();
            int worst = 0;
            for (int k = 0; k < 25; ++k)
            {
                juce::Graphics g (image);
                g.reduceClipRegion (72 + (int) (rng() % 800), 0, 17, 460);
                v.paint (g);
            }
            worst = differing (image, fresh, 0.03f);
            CHECK_MSG (worst < 20, "zoom %.1f, %s: %d pixels differ by over 3 %%, %d by over 10 %%", zoom, all ? "selected" : "plain", worst, differing (image, fresh, 0.1f));
        }
    }
}

TEST ("ui2: Fit shows the whole of a four-minute vocal, and painting it stays fast")
{
    Folder folder ("ui long");
    Head h;
    Proc p;
    setup (p, h);
    p.loadAudioFile (wavOf ({ song (240.0), {} }, "ui long.wav"));
    CHECK (settle (p));
    std::unique_ptr<juce::AudioProcessorEditor> e (p.createEditor());
    auto* r = roll (*e);
    e->setSize (1600, 900);
    button (*e, "Fit")->onClick();
    const auto last = r->noteBounds (p.getNotes().back());
    CHECK_MSG (last.getRight() <= (float) r->getWidth(), "the last of %d notes ends at x = %.0f of %d", (int) p.getNotes().size(), last.getRight(), r->getWidth());
    auto cost = [&] (juce::Rectangle<int> area, int times)
    {
        juce::Image image (juce::Image::ARGB, r->getWidth() * 2, r->getHeight() * 2, true);
        const auto t0 = std::chrono::steady_clock::now();
        for (int i = 0; i < times; ++i)
        {
            juce::Graphics g (image);
            g.addTransform (juce::AffineTransform::scale (2.0f));
            g.reduceClipRegion (area);
            r->paint (g);
        }
        return std::chrono::duration<double, std::milli> (std::chrono::steady_clock::now() - t0).count() / times;
    };
    const double whole = cost (r->getLocalBounds(), 5), strip = cost ({ 700, 0, 17, r->getHeight() }, 100);
    std::printf ("    paint at 2x, %d x %d: whole view %.1f ms, playhead strip %.2f ms\n", r->getWidth(), r->getHeight(), whole, strip);
    CHECK_MSG (strip < 20.0 || /* 0.4 on the development Mac, 6 on a Windows CI machine */ cantor_test::sanitized, "strip %.2f ms", strip);
    CHECK_MSG (whole < 100.0 || // 33 on the development Mac; CI machines are slower
               cantor_test::sanitized, "whole view %.1f ms: dragging a note redraws all of it", whole);
}

TEST ("ui2: extreme zooms, tiny notes and tiny views paint without trouble")
{
    Folder folder ("ui extreme");
    Head h;
    Proc p;
    setup (p, h);
    p.loadAudioFile (wavOf ({ song (4.0), {} }, "ui extreme.wav"));
    CHECK (settle (p));
    p.applyEdit ([] (NoteList& n) { n[0].outStart = n[0].start; n[0].outEnd = n[0].start + 5; return true; });
    settle (p);
    NoteEditor v (p);
    for (const auto& [w, ht] : { std::pair { 900, 460 }, { 80, 45 }, { 73, 41 }, { 3000, 2000 } })
    {
        v.setSize (w, ht);
        for (const double z : { 1e-6, 1e6, 0.01, 1.0 })
        {
            v.zoomTime (z);
            for (const auto x : { 0, 72, w - 1 })
            {
                juce::Image image (juce::Image::ARGB, w, ht, true);
                juce::Graphics g (image);
                g.reduceClipRegion (x, 0, 1, ht);
                v.paint (g);
            }
            v.createComponentSnapshot (v.getLocalBounds());
        }
        v.zoomToFit();
        v.createComponentSnapshot (v.getLocalBounds());
    }
}

TEST ("ui2: Correct Pitch is one undo step, and none when it changes nothing")
{
    Folder folder ("ui correct");
    Head h;
    Proc p;
    setup (p, h);
    p.loadAudioFile (wavOf ({ voice (1.0, 226.0), {} }, "ui correct.wav"));
    CHECK (settle (p));
    std::unique_ptr<juce::AudioProcessorEditor> e (p.createEditor());
    auto* b = find<juce::TextButton> (*e, [] (juce::TextButton& t) { return t.getButtonText() == "Correct Pitch" && t.getY() > 60; });
    b->onClick();
    CHECK (std::abs (p.getNotes()[0].pitch() - 57.0) < 0.01);
    b->onClick(); // nothing left to correct
    CHECK (p.undo() && p.getNotes()[0].pitchShift == 0.0 && ! p.canUndo());
}

TEST ("ui2: a click on a button leaves space, Delete and Cmd+Z with the note view")
{
    Head h;
    Proc p;
    setup (p, h);
    std::unique_ptr<juce::AudioProcessorEditor> e (p.createEditor());
    juce::StringArray takers;
    for (auto* c : e->getChildren())
        if (auto* b = dynamic_cast<juce::Button*> (c); b != nullptr && b->getWantsKeyboardFocus() && b->getMouseClickGrabsKeyboardFocus())
            takers.add (b->getButtonText().isEmpty() ? b->getTitle() : b->getButtonText());
    CHECK_MSG (takers.isEmpty(), "%s take the focus, and the editor itself handles no keys", takers.joinIntoString (", ").toRawUTF8());
}

TEST ("ui2: the level meter does not show a peak from before the editor opened")
{
    Head h;
    Proc p;
    setup (p, h);
    juce::AudioBuffer<float> b (2, 512);
    juce::MidiBuffer m;
    b.clear();
    b.setSample (0, 0, 1.5f);
    p.processBlock (b, m);
    b.clear();
    for (int i = 0; i < 100; ++i) p.processBlock (b, m);
    std::unique_ptr<juce::AudioProcessorEditor> e (p.createEditor());
    CHECK_MSG (p.takeOutputPeak() < 1.0f, "the clip light comes on for something played long ago");
}

TEST ("ui2: text fits at the smallest size")
{
    Folder folder ("ui text");
    Head h;
    Proc p;
    setup (p, h);
    p.loadAudioFile (wavOf ({ voice (1.0, 226.0), {} }, "ui text.wav"));
    CHECK (settle (p));
    std::unique_ptr<juce::AudioProcessorEditor> e (p.createEditor());
    pump (100);
    for (const auto& [w, ht] : { std::pair { 900, 610 }, { 1040, 610 }, { 1200, 652 } })
    {
        e->setSize (w, ht);
        for (int k = 0; k < 2; ++k)
        {
            if (k == 1) { roll (*e)->keyPressed (juce::KeyPress ('A', juce::ModifierKeys::commandModifier, 0)); shiftAll (p, 1.3); pump (100); }
            for (auto* c : e->getChildren())
                if (auto* l = dynamic_cast<juce::Label*> (c))
                {
                    const float width = juce::GlyphArrangement::getStringWidth (l->getFont(), l->getText());
                    CHECK_MSG (width <= (float) l->getWidth() - l->getBorderSize().getLeftAndRight(), "%d x %d: '%s' needs %.0f of %d px", w, ht, l->getText().toRawUTF8(), width, l->getWidth());
                }
        }
        if (const auto* dir = std::getenv ("CANTOR_UI_SNAPSHOTS"))
        {
            const auto file = juce::File (dir).getChildFile ("qa2 " + juce::String (w) + ".png");
            file.deleteFile();
            juce::FileOutputStream out (file);
            juce::PNGImageFormat().writeImageToStream (e->createComponentSnapshot (e->getLocalBounds()), out);
        }
    }
}

int main (int argc, char** argv)
{
    juce::ScopedJuceInitialiser_GUI juce;
    TakeEngine::setTakesFolder (scratch().getChildFile ("Takes"));
    for (auto& c : cantor_test::registry())
    {
        if (argc > 1 && ! std::strstr (c.name, argv[1])) continue;
        const int before = cantor_test::failures();
        std::printf ("[ RUN  ] %s\n", c.name);
        std::fflush (stdout);
        const auto t0 = std::chrono::steady_clock::now();
        c.fn();
        std::printf ("[%s] %s (%.1f s)\n", cantor_test::failures() == before ? " ok " : "FAIL", c.name, std::chrono::duration<double> (std::chrono::steady_clock::now() - t0).count());
        std::fflush (stdout);
    }
    scratch().deleteRecursively();
    std::printf ("%d failed checks\n", cantor_test::failures());
    return cantor_test::failures() == 0 ? 0 : 1;
}
