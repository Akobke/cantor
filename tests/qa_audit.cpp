// Guards for the audit findings (Sprint 8), at plugin level: what a host hears and what ends up on disk.

#include <JuceHeader.h>

#include "PluginEditor.h"
#include "PluginProcessor.h"
#include "cantor/AnalysisFile.h"
#include "Signals.h"
#include "TestHarness.h"

#include <chrono>
#include <cstdlib>
#include <cstring>
#include <new>
#include <thread>
#if __APPLE__
 #include <sys/resource.h>
#endif

using namespace cantor;

namespace
{
thread_local bool inAudio = false;
std::atomic<int> audioAllocs { 0 };
}

void* operator new (std::size_t n)
{
    if (inAudio) ++audioAllocs;
    if (void* p = std::malloc (n > 0 ? n : 1)) return p;
    throw std::bad_alloc();
}
void* operator new[] (std::size_t n) { return operator new (n); }
void operator delete (void* p) noexcept { if (inAudio) ++audioAllocs; std::free (p); }
void operator delete[] (void* p) noexcept { operator delete (p); }
void operator delete (void* p, std::size_t) noexcept { operator delete (p); }
void operator delete[] (void* p, std::size_t) noexcept { operator delete (p); }

namespace
{
constexpr double sr = 44100.0;
void pump (int ms) { juce::MessageManager::getInstance()->runDispatchLoopUntil (ms); }

juce::File scratch()
{
    static const auto d = juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("cantor_qa_audit_" + juce::Uuid().toString());
    d.createDirectory();
    return d;
}

juce::File wavOf (const ChannelPair& x, const juce::String& name, double rate = sr)
{
    const auto f = scratch().getChildFile (name);
    CHECK (AudioFiles::writeWav (f, x, rate, 32).isEmpty());
    return f;
}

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

using Proc = CantorAudioProcessor;

void setup (Proc& p, Head& head, double rate = sr, int channels = 2)
{
    juce::AudioProcessor::BusesLayout layout;
    const auto set = channels == 1 ? juce::AudioChannelSet::mono() : juce::AudioChannelSet::stereo();
    layout.inputBuses.add (set);
    layout.outputBuses.add (set);
    CHECK (p.setBusesLayout (layout));
    p.setRateAndBufferSizeDetails (rate, 512);
    p.prepareToPlay (rate, 512);
    p.setPlayHead (&head);
}

bool settle (Proc& p)
{
    for (int i = 0, idle = 0; i < 3000; ++i)
    {
        idle = p.getTake() != nullptr && ! p.isEngineBusy() && p.getStatus().endsWith (" notes") ? idle + 1 : 0;
        if (idle > 8) return true;
        pump (10);
    }
    return false;
}

/** Voice with a different level and a delay on the right: truly stereo. */
ChannelPair stereoVoice (double seconds = 2.5, double rate = sr)
{
    ChannelPair s;
    s.left = signals::voice (rate, seconds, [] (double) { return 220.0; });
    s.right.assign (s.left.size(), 0.0f);
    for (size_t i = 30; i < s.left.size(); ++i) s.right[i] = 0.6f * s.left[i - 30];
    return s;
}

/** Plays [from, from + length) with `input` (silence when null), after `each` block. */
ChannelPair play (Proc& p, Head& head, int64_t from, int64_t length, const ChannelPair* input = nullptr,
                  bool hostPlaying = true, const std::function<void (int64_t)>& each = {})
{
    ChannelPair out;
    juce::MidiBuffer midi;
    for (int64_t done = 0; done < length; done += 512)
    {
        juce::AudioBuffer<float> b (2, 512);
        b.clear();
        for (int i = 0; input != nullptr && i < 512; ++i)
            if (const auto t = from + done + i; t >= 0 && t < (int64_t) input->size())
            {
                b.setSample (0, i, input->left[(size_t) t]);
                b.setSample (1, i, input->isStereo() ? input->right[(size_t) t] : input->left[(size_t) t]);
            }
        head.playing = hostPlaying;
        head.pos = from + done;
        inAudio = true;
        p.processBlock (b, midi);
        inAudio = false;
        out.left.insert (out.left.end(), b.getReadPointer (0), b.getReadPointer (0) + 512);
        out.right.insert (out.right.end(), b.getReadPointer (1), b.getReadPointer (1) + 512);
        if (each) each (done);
    }
    return out;
}

float maxDiff (const std::vector<float>& a, const std::vector<float>& b, size_t from, size_t to, size_t offsetB = 0)
{
    float m = 0.0f;
    for (size_t i = from; i < to; ++i) m = std::max (m, std::abs (a[i] - b[i + offsetB]));
    return m;
}

bool shiftAll (Proc& p, double st)
{
    return p.applyEdit ([=] (NoteList& notes) { for (auto& n : notes) n.pitchShift = st; return true; });
}

std::vector<float> renderOf (const TakeData& t, const NoteList& notes, int channel)
{
    const auto& x = t.channel (channel);
    return render (x.data(), (int64_t) x.size(), t.analysis.track, t.analysis.marks, notes);
}

void removeAnalyses()
{
    for (const auto& f : TakeEngine::takesFolder().findChildFiles (juce::File::findFiles, false, "*.analysis")) f.deleteFile();
}
}

TEST ("stereo: a recording keeps both channels, edited, saved, restored and exported")
{
    Head head;
    Proc p;
    setup (p, head);
    const auto x = stereoVoice();
    const auto length = (int64_t) x.size() / 512 * 512;
    p.setTransferArmed (true);
    const auto through = play (p, head, 0, length, &x, true, [] (int64_t at) { if (at % (512 * 20) == 0) pump (1); });
    CHECK (maxDiff (through.left, x.left, 0, (size_t) length) == 0.0f && maxDiff (through.right, x.right, 0, (size_t) length) == 0.0f);
    play (p, head, 0, 512, nullptr, false);
    CHECK (settle (p));
    if (p.getTake() == nullptr) return;
    CHECK (p.getTake()->isStereo());

    // Unedited: what went in comes out, in both channels.
    const auto same = play (p, head, 0, length, &x);
    CHECK (maxDiff (same.left, x.left, 0, (size_t) length) < 1e-6f && maxDiff (same.right, x.right, 0, (size_t) length) < 1e-6f);

    CHECK (shiftAll (p, 3.0) && settle (p));
    const auto wantLeft = renderOf (*p.getTake(), p.getNotes(), 0), wantRight = renderOf (*p.getTake(), p.getNotes(), 1);
    play (p, head, 0, 1024);
    const auto heard = play (p, head, 0, length);
    for (const auto& [got, want] : { std::pair { &heard.left, &wantLeft }, std::pair { &heard.right, &wantRight } })
        CHECK_MSG (maxDiff (*got, *want, 512, (size_t) length - 512) < 1e-6f, "differs from the render by %g", maxDiff (*got, *want, 512, (size_t) length - 512));
    CHECK_MSG (signals::snrDb (heard.left, heard.right) < 10.0, "the channels are the same");

    const auto file = scratch().getChildFile ("stereo out.wav");
    CHECK (Proc::writeRenderedTake (*p.getTake(), p.getNotes(), file).isEmpty());
    double rate = 0.0;
    const auto written = AudioFiles::read (file, rate);
    CHECK (written.isStereo() && maxDiff (written.right, wantRight, 0, wantRight.size()) < 1e-6f);

    juce::MemoryBlock state;
    p.getStateInformation (state);
    Head h2;
    Proc q;
    setup (q, h2);
    q.setStateInformation (state.getData(), (int) state.getSize());
    CHECK (settle (q));
    const auto again = play (q, h2, 0, length);
    CHECK (maxDiff (again.right, wantRight, 512, (size_t) length - 512) < 1e-6f);

    // On a mono track the same take plays its mix.
    Head h3;
    Proc mono;
    setup (mono, h3, sr, 1);
    mono.setStateInformation (state.getData(), (int) state.getSize());
    CHECK (settle (mono));
    juce::AudioBuffer<float> b (1, 512);
    juce::MidiBuffer midi;
    b.clear();
    h3.playing = true;
    h3.pos = 44100;
    mono.processBlock (b, midi);
    float worst = 0.0f;
    for (int i = 0; i < 512; ++i)
        worst = std::max (worst, std::abs (b.getSample (0, i) - 0.5f * (wantLeft[(size_t) (44100 + i)] + wantRight[(size_t) (44100 + i)])));
    CHECK_MSG (worst < 1e-6f, "mono track differs from the mix by %g", worst);
}

TEST ("stereo: identical channels stay a mono take; an inverted side is still detected")
{
    const auto v = signals::voice (sr, 2.0, [] (double) { return 220.0; });
    Head head;
    Proc p;
    setup (p, head);
    p.loadAudioFile (wavOf ({ v, v }, "same.wav"));
    CHECK (settle (p) && ! p.getTake()->isStereo());
    auto inverted = v;
    for (auto& s : inverted) s = -s;
    const auto* before = p.getTake();
    p.loadAudioFile (wavOf ({ v, inverted }, "inverted.wav"));
    for (int i = 0; i < 300 && p.getTake() == before; ++i) pump (10);
    CHECK (settle (p) && p.getTake()->isStereo() && p.getNotes().size() == 1);
}

TEST ("no clicks: edits, undo, Hear MIDI, take edges and preview start/stop while playing")
{
    Head head;
    Proc p;
    setup (p, head);
    const ChannelPair x { signals::voice (sr, 4.0, [] (double) { return 220.0; }), {} };
    p.loadAudioFile (wavOf (x, "clicks.wav"));
    CHECK (settle (p));
    const float normal = 1.6f * std::max (signals::maxStep (x.left, 0, x.size()), 0.03f);
    audioAllocs = 0;

    // The host keeps playing while things change; the take starts and ends mid-note.
    int step = 0;
    const auto out = play (p, head, -2048, (int64_t) x.size() + 8192, nullptr, true, [&] (int64_t at)
    {
        pump (3);
        if (at % (512 * 30) != 0 || at == 0) return;
        switch (step++ % 5)
        {
            case 0: shiftAll (p, 3.0); break;
            case 1: p.undo(); break;
            case 2: p.setMidiPreview (true, false); break;
            case 3: p.setMidiPreview (false, false); break;
            case 4: p.applyEdit ([] (NoteList& n) { n[0].muted = ! n[0].muted; return true; }); break;
        }
    });
    const float worst = signals::maxStep (out.left, 0, out.left.size());
    CHECK_MSG (worst < normal, "largest step %.3f, the vocal's own %.3f (a hard switch gave 0.36)", worst, signals::maxStep (x.left, 0, x.size()));
    CHECK_MSG (signals::rms (out.left, 20000, 40000) > 0.05, "nothing was playing");

    // Preview with the host stopped: start in the middle of a note, jump, stop.
    p.applyEdit ([] (NoteList& n) { n[0].muted = false; return true; });
    settle (p);
    p.setPreviewPosition (50000);
    const auto preview = play (p, head, 0, 512 * 60, nullptr, false, [&] (int64_t at)
    {
        if (at == 512 * 5) p.setPreviewPlaying (true);
        if (at == 512 * 20) p.setPreviewPosition (100123);
        if (at == 512 * 40) p.setPreviewPlaying (false);
    });
    CHECK (signals::rms (preview.left, 512 * 10, 512 * 40) > 0.05 && signals::rms (preview.left, 512 * 45, 512 * 60) == 0.0);
    CHECK_MSG (signals::maxStep (preview.left, 0, preview.left.size()) < normal, "preview: largest step %.3f", signals::maxStep (preview.left, 0, preview.left.size()));
    CHECK_MSG (audioAllocs.load() == 0, "%d allocations on the audio thread", audioAllocs.load());
}

TEST ("rate conversion: an imported file starts on time and high content does not fold down")
{
    std::vector<float> pulse (48000, 0.0f);
    for (int i = -100; i <= 100; ++i) pulse[(size_t) (24000 + i)] = 0.5f * (float) std::pow (std::cos (M_PI * i / 200.0), 2);
    Head head;
    Proc p;
    setup (p, head);
    p.loadAudioFile (wavOf ({ pulse, {} }, "pulse.wav", 48000));
    for (int i = 0; i < 500 && p.getTake() == nullptr; ++i) pump (10);
    CHECK (p.getTake() != nullptr);
    if (p.getTake() == nullptr) return;
    double sum = 0.0, moment = 0.0;
    const auto& a = p.getTake()->audio;
    for (size_t i = 0; i < a.size(); ++i) { sum += a[i]; moment += a[i] * (double) i; }
    CHECK_MSG (std::abs (moment / sum - 22050.0) < 0.05, "off by %.2f samples (was 92)", moment / sum - 22050.0);
}

TEST ("offline render waits for the project and for the last edit")
{
    const ChannelPair x { signals::voice (sr, 8.0, [] (double) { return 220.0; }), {} };
    Head head;
    Proc p;
    setup (p, head);
    p.loadAudioFile (wavOf (x, "offline.wav"));
    CHECK (settle (p));
    p.applyEdit ([] (NoteList& n) { for (auto& v : n) v.muted = true; return true; });
    juce::MemoryBlock state;
    p.getStateInformation (state);
    p.setNonRealtime (true);
    const auto edited = play (p, head, 44100, 44100, &x);
    CHECK_MSG (signals::rms (edited.left, 0, edited.left.size()) == 0.0, "a bounce right after an edit plays the version before it");

    removeAnalyses(); // so the restore has to analyse
    Head h2;
    Proc q;
    setup (q, h2);
    q.setNonRealtime (true);
    q.setStateInformation (state.getData(), (int) state.getSize());
    const auto bounced = play (q, h2, 44100, 44100, &x);
    CHECK_MSG (signals::rms (bounced.left, 0, bounced.left.size()) == 0.0, "a bounce right after loading plays the original vocal");

    // A project whose recording is gone does not hold the bounce up.
    Head h3;
    Proc gone;
    setup (gone, h3);
    p.getTake()->file.deleteFile();
    gone.setNonRealtime (true);
    gone.setStateInformation (state.getData(), (int) state.getSize());
    const auto t0 = std::chrono::steady_clock::now();
    play (gone, h3, 0, 5120, &x);
    CHECK (std::chrono::steady_clock::now() - t0 < std::chrono::seconds (5));
}

TEST ("a recording that cannot be saved: the user is told, the project carries it, and it is saved once possible")
{
    const auto folder = TakeEngine::takesFolder();
    const auto blocked = scratch().getChildFile ("blocked");
    blocked.replaceWithText ("a file where the folder should be");
    TakeEngine::setTakesFolder (blocked);
    {
        Head head;
        Proc p;
        setup (p, head);
        const auto x = stereoVoice();
        p.loadAudioFile (wavOf (x, "unsaved.wav"));
        CHECK (settle (p));
        CHECK_MSG (p.getWarning().contains ("NOT saved"), "warning: '%s'", p.getWarning().toRawUTF8());
        juce::MemoryBlock state;
        p.getStateInformation (state);

        // Reopened where the file does not exist.
        TakeEngine::setTakesFolder (scratch().getChildFile ("Elsewhere"));
        Head h2;
        Proc q;
        setup (q, h2);
        q.setStateInformation (state.getData(), (int) state.getSize());
        CHECK (settle (q) && q.getWarning().isEmpty());
        CHECK (q.getTake() != nullptr && maxDiff (q.getTake()->right, x.right, 0, x.size()) < 1e-6f);

        TakeEngine::setTakesFolder (blocked);
        blocked.deleteFile();
        for (int i = 0; i < 900 && p.getWarning().isNotEmpty(); ++i) pump (10);
        CHECK_MSG (p.getWarning().isEmpty() && p.getTake()->file.existsAsFile(), "not saved after the folder came back: '%s'", p.getWarning().toRawUTF8());
    }
    TakeEngine::setTakesFolder (folder);
}

TEST ("Transfer: arming and disarming while the host plays never misplaces or mixes recordings")
{
    Head head;
    Proc p;
    setup (p, head);
    std::atomic<bool> stop { false };
    std::thread audio ([&]
    {
        juce::MidiBuffer midi;
        juce::AudioBuffer<float> b (2, 64);
        for (int64_t pos = 0; ! stop.load(); pos += 64)
        {
            // The input tells its own position (exact in a float), so any wrong start or gap shows.
            for (int i = 0; i < 64; ++i)
                for (int ch = 0; ch < 2; ++ch) b.setSample (ch, i, (float) ((pos + i) % (1 << 20)) / (float) (1 << 20));
            head.playing = true;
            head.pos = pos;
            p.processBlock (b, midi);
            if (pos % 4096 == 0) std::this_thread::sleep_for (std::chrono::milliseconds (1));
        }
    });
    int takes = 0, wrong = 0;
    const TakeData* seen = nullptr;
    for (int k = 0; k < 120; ++k)
    {
        p.setTransferArmed (true);
        pump (1 + k % 7);
        p.setTransferArmed (false);
        CHECK (! p.isCapturing() && ! p.isTransferArmed());
        pump (k % 3 == 0 ? 60 : 1);
        if (const auto* t = p.getTake(); t != nullptr && t != seen)
        {
            seen = t;
            ++takes;
            for (size_t i = 0; i < t->audio.size(); ++i)
                if (t->audio[i] != (float) ((t->timelineStart + (int64_t) i) % (1 << 20)) / (float) (1 << 20)) { ++wrong; break; }
        }
    }
    stop = true;
    audio.join();
    CHECK_MSG (takes > 10 && wrong == 0, "%d takes, %d misplaced or damaged", takes, wrong);
}

TEST ("a project keeps the analysis it was saved with")
{
    Head head;
    Proc p;
    setup (p, head);
    p.loadAudioFile (wavOf ({ signals::voice (sr, 2.0, [] (double) { return 220.0; }), {} }, "kept.wav"));
    CHECK (settle (p) && p.getTake()->analysisId.isNotEmpty());
    juce::MemoryBlock state;
    p.getStateInformation (state);
    // Stand in for an older version's different result: a saved analysis this version would not produce.
    auto a = p.getTake()->analysis;
    for (auto& f : a.track.frames) f.f0 *= 1.01;
    const auto bytes = saveAnalysis (a, { sr, (int64_t) p.getTake()->audio.size(), SoundSource::voice });
    const auto file = TakeEngine::analysisFile (p.getTake()->file, p.getTake()->analysisId);
    CHECK (file.existsAsFile() && file.replaceWithData (bytes.data(), bytes.size()));
    auto reopen = [&] (double& f0)
    {
        Head h;
        Proc q;
        setup (q, h);
        q.setStateInformation (state.getData(), (int) state.getSize());
        CHECK (settle (q));
        f0 = q.getTake()->analysis.track.frames[200].f0;
    };
    double f0 = 0.0;
    reopen (f0);
    CHECK_MSG (std::abs (f0 - 222.2) < 0.2, "analysed again: %.2f Hz", f0);
    file.replaceWithText ("damaged");
    reopen (f0);
    CHECK_MSG (std::abs (f0 - 220.0) < 0.2, "a damaged file must be analysed again: %.2f Hz", f0);
}

TEST ("project on another computer: kept inside, or located by hand")
{
    const auto folder = TakeEngine::takesFolder();
    Head head;
    Proc p;
    setup (p, head);
    auto x = stereoVoice();
    for (auto& v : x.left) v *= 3.0f; // over full scale: FLAC cannot hold it as it is
    p.loadAudioFile (wavOf (x, "travels.wav"));
    CHECK (settle (p) && shiftAll (p, 2.0) && settle (p));
    juce::MemoryBlock without, with;
    p.getStateInformation (without);
    p.setKeepAudioInProject (true);
    p.getStateInformation (with);
    CHECK_MSG (without.getSize() < 20000 && with.getSize() > 100000, "sizes %d / %d", (int) without.getSize(), (int) with.getSize());
    const auto want = renderOf (*p.getTake(), p.getNotes(), 0);
    const auto recording = p.getTake()->file;
    const auto moved = scratch().getChildFile ("moved here.wav");
    CHECK (recording.moveFileTo (moved));

    TakeEngine::setTakesFolder (scratch().getChildFile ("Other computer"));
    {
        Head h;
        Proc q;
        setup (q, h);
        q.setStateInformation (with.getData(), (int) with.getSize());
        CHECK (settle (q) && q.isAudioKeptInProject() && q.getTake()->file.isAChildOf (TakeEngine::takesFolder()));
        const auto heard = play (q, h, 0, 88064);
        CHECK_MSG (maxDiff (heard.left, want, 512, 88000) < 3e-6f, "differs by %g", maxDiff (heard.left, want, 512, 88000));
        // Saving again before anything was shown keeps the copy.
        Proc early;
        early.setStateInformation (with.getData(), (int) with.getSize());
        juce::MemoryBlock again;
        early.getStateInformation (again);
        CHECK (again.getSize() > 100000);
        q.getTake()->file.deleteFile();
    }
    {
        Head h;
        Proc q;
        setup (q, h);
        q.setStateInformation (without.getData(), (int) without.getSize());
        for (int i = 0; i < 300 && ! q.isRecordingMissing(); ++i) pump (10);
        CHECK_MSG (q.isRecordingMissing() && q.getTake() == nullptr, "status '%s'", q.getStatus().toRawUTF8());
        CHECK (q.locateRecording (moved) && settle (q) && ! q.isRecordingMissing());
        const auto heard = play (q, h, 0, 88064);
        CHECK (q.getNotes().size() == p.getNotes().size() && maxDiff (heard.left, want, 512, 88000) < 3e-6f);
    }
    TakeEngine::setTakesFolder (folder);
}

TEST ("old recordings: only files unused for the period are offered for removal")
{
    const auto folder = TakeEngine::takesFolder();
    TakeEngine::setTakesFolder (scratch().getChildFile ("Cleanup"));
    const auto dir = TakeEngine::takesFolder();
    dir.createDirectory();
    const auto old = juce::Time::getCurrentTime() - juce::RelativeTime::days (100);
    for (const char* n : { "old.wav", "old.abc.analysis", "new.wav", "new.abc.analysis", "alone.abc.analysis" })
        dir.getChildFile (n).replaceWithText (n);
    for (const char* n : { "old.wav", "new.abc.analysis", "alone.abc.analysis" })
        dir.getChildFile (n).setLastModificationTime (old);
    juce::StringArray names;
    for (const auto& f : TakeEngine::unusedFiles (90)) names.add (f.getFileName());
    names.sort (false);
    CHECK_MSG (names.joinIntoString (" ") == "alone.abc.analysis old.abc.analysis old.wav", "%s", names.joinIntoString (" ").toRawUTF8());
    TakeEngine::markUsed (dir.getChildFile ("old.wav"));
    CHECK (TakeEngine::unusedFiles (90).size() == 1);
    TakeEngine::setTakesFolder (folder);
}

TEST ("closing in the middle of an analysis is quick and never loses the recording")
{
    const auto folder = TakeEngine::takesFolder();
    TakeEngine::setTakesFolder (scratch().getChildFile ("Closing"));
    const ChannelPair song { signals::voice (sr, 5.0, [] (double) { return 220.0; }), {} };
    ChannelPair longer;
    while (longer.size() < (size_t) (300 * sr)) longer.left.insert (longer.left.end(), song.left.begin(), song.left.end());
    const auto file = wavOf (longer, "long.wav");
    auto p = std::make_unique<Proc>();
    Head head;
    setup (*p, head);
    p->loadAudioFile (file); // keeps the worker busy for seconds
    pump (300);
    p->setTransferArmed (true);
    play (*p, head, 0, 44100 / 512 * 512, &song);
    play (*p, head, 0, 512, nullptr, false);
    pump (100);
    const auto t0 = std::chrono::steady_clock::now();
    p.reset();
    const auto ms = std::chrono::duration<double, std::milli> (std::chrono::steady_clock::now() - t0).count();
    CHECK_MSG (ms < 2000.0, "closing took %.0f ms", ms);
    bool found = false;
    for (const auto& f : TakeEngine::takesFolder().findChildFiles (juce::File::findFiles, false, "*.wav"))
    {
        double rate = 0.0;
        const auto a = AudioFiles::read (f, rate);
        found = found || (a.size() == 44100 / 512 * 512 && maxDiff (a.left, song.left, 0, a.size()) == 0.0f);
    }
    CHECK_MSG (found, "the recording that had just ended is not on disk");
    TakeEngine::setTakesFolder (folder);
}

TEST ("an edit only replaces the audio it changed")
{
    std::vector<float> a ((size_t) RenderedTake::blockSize * 5 + 100, 0.25f);
    RenderedTake first, second;
    first.setChannel (0, a);
    a[(size_t) RenderedTake::blockSize * 2 + 7] = 0.5f;
    second.setChannel (0, a, &first, RenderedTake::blockSize, RenderedTake::blockSize * 4);
    int shared = 0;
    for (size_t i = 0; i < first.channels[0].size(); ++i) shared += first.channels[0][i] == second.channels[0][i];
    CHECK (first.channels[0].size() == 6 && shared == 5);
    std::vector<float> back (a.size());
    second.copyTo (back.data(), 0, 0, second.length);
    CHECK (back == a);
    std::vector<float> part (70000);
    second.copyTo (part.data(), 0, 12345, 70000);
    CHECK (std::equal (part.begin(), part.end(), a.begin() + 12345));
}

#if __APPLE__
TEST ("idle instances let the computer sleep")
{
    std::vector<std::unique_ptr<TakeEngine>> engines;
    for (int i = 0; i < 20; ++i) engines.push_back (std::make_unique<TakeEngine>());
    juce::Thread::sleep (300);
    rusage a {}, b {};
    getrusage (RUSAGE_SELF, &a);
    juce::Thread::sleep (1000);
    getrusage (RUSAGE_SELF, &b);
    const auto wakes = b.ru_nvcsw + b.ru_nivcsw - a.ru_nvcsw - a.ru_nivcsw;
    CHECK_MSG (wakes < 200, "%ld wake-ups a second for 20 idle workers (polling made about 1300)", (long) wakes);
}
#endif

TEST ("editor: moving the playhead redraws two strips, not the view, and leaves nothing behind")
{
    Head head;
    Proc p;
    setup (p, head);
    p.loadAudioFile (wavOf ({ signals::voice (sr, 4.0, [] (double) { return 220.0; }), {} }, "paint.wav"));
    CHECK (settle (p));
    NoteEditor view (p);
    view.setSize (900, 400);
    view.refresh();
    CHECK (view.isOpaque());
    auto image = view.createComponentSnapshot (view.getLocalBounds());
    // Repaint only the strips a move touches, on the old picture, and compare with a full repaint.
    auto xOf = [] (int64_t pos) { return (int) (72.0f + (float) ((double) pos / sr * 120.0)); };
    int64_t last = 0;
    for (const int64_t pos : { 20000, 21000, 60000, 5000, 100000 })
    {
        p.setPreviewPosition (pos);
        view.updatePlayhead();
        for (const auto at : { last, pos })
        {
            juce::Graphics g (image);
            g.reduceClipRegion (xOf (at) - 8, 0, 17, 400);
            view.paint (g);
        }
        last = pos;
        const auto whole = view.createComponentSnapshot (view.getLocalBounds());
        int different = 0;
        for (int y = 0; y < 400; ++y)
            for (int x = 0; x < 900; ++x) different += std::abs (image.getPixelAt (x, y).getPerceivedBrightness() - whole.getPixelAt (x, y).getPerceivedBrightness()) > 0.05f;
        CHECK_MSG (different == 0, "%d pixels left over at %lld", different, (long long) pos);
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
    }
    scratch().deleteRecursively();
    std::printf ("%d failed checks\n", cantor_test::failures());
    return cantor_test::failures() == 0 ? 0 : 1;
}
