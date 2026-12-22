// QA: headless integration test of CantorAudioProcessor (transfer -> analyse -> render ->
// playback, edit/undo/redo, state round trip) driven by a fake AudioPlayHead.
// Built as a JUCE console app from the plugin sources (see CMakeLists.txt, qa section).
//
//   qa_plugin_integration            run everything
//   qa_plugin_integration <substr>   run matching tests
//   qa_plugin_integration --shard <i> <n>   run every n-th test from i (ctest runs all shards)

#include <JuceHeader.h>

#include "PluginEditor.h"
#include "PluginProcessor.h"
#include "cantor/PitchDetector.h"

#include "Signals.h"
#include "TestHarness.h"

#include <atomic>
#include <cstdlib>
#include <new>
#include <thread>

// ---- allocation probe for the audio thread ---------------------------------------------
namespace
{
    thread_local bool inAudioCallback = false;
    std::atomic<int> audioThreadAllocations { 0 };
}

void* operator new (std::size_t n)
{
    if (inAudioCallback)
        audioThreadAllocations.fetch_add (1);
    if (void* p = std::malloc (n ? n : 1))
        return p;
    throw std::bad_alloc();
}
void* operator new[] (std::size_t n) { return operator new (n); }
void operator delete (void* p) noexcept { std::free (p); }
void operator delete[] (void* p) noexcept { std::free (p); }
void operator delete (void* p, std::size_t) noexcept { std::free (p); }
void operator delete[] (void* p, std::size_t) noexcept { std::free (p); }

namespace
{
using Proc = CantorAudioProcessor;

struct FakeHead : juce::AudioPlayHead
{
    bool playing = false;
    juce::int64 pos = 0;
    double bpm = 0.0; // 0: the host reports no tempo
    int numerator = 4, denominator = 4;

    juce::Optional<PositionInfo> getPosition() const override
    {
        PositionInfo info;
        info.setIsPlaying (playing);
        info.setTimeInSamples (pos);
        if (bpm > 0.0)
        {
            info.setBpm (bpm);
            info.setTimeSignature (juce::AudioPlayHead::TimeSignature { numerator, denominator });
        }
        return info;
    }
};

struct BlockGen
{
    std::vector<int> sizes;
    size_t i = 0;
    int next() { return sizes[i++ % sizes.size()]; }
};

BlockGen makeGen (const juce::String& kind)
{
    if (kind == "32") return { { 32 } };
    if (kind == "2048") return { { 2048 } };
    return { { 32, 2048, 37, 511, 1024, 64, 1999, 256, 33, 700, 128, 1500 } };
}

void pump (int ms) { juce::MessageManager::getInstance()->runDispatchLoopUntil (ms); }

std::vector<juce::File> createdTakes;

void rememberTake (const Proc& p)
{
    if (auto* t = p.getTake())
        if (t->file.isAChildOf (TakeEngine::takesFolder()))
            createdTakes.push_back (t->file);
}

void setup (Proc& p, FakeHead& head, double sr, int channels, int maxBlock)
{
    juce::AudioProcessor::BusesLayout layout;
    const auto set = channels == 1 ? juce::AudioChannelSet::mono() : juce::AudioChannelSet::stereo();
    layout.inputBuses.add (set);
    layout.outputBuses.add (set);
    CHECK (p.setBusesLayout (layout));
    p.setRateAndBufferSizeDetails (sr, maxBlock);
    p.prepareToPlay (sr, maxBlock);
    p.setPlayHead (&head);
}

/** Input function: channel, timeline sample -> sample value. */
using Input = std::function<float (int, juce::int64)>;

/** Runs the processor over [start, start+len) and returns every output channel. */
std::vector<std::vector<float>> run (Proc& p, FakeHead& head, juce::int64 start, juce::int64 len, const Input& in,
                                     BlockGen gen, bool playing = true)
{
    const int numCh = p.getTotalNumOutputChannels();
    std::vector<std::vector<float>> out ((size_t) numCh, std::vector<float> ((size_t) len));
    juce::MidiBuffer midi;
    juce::int64 done = 0;
    while (done < len)
    {
        const int n = (int) std::min<juce::int64> (gen.next(), len - done);
        juce::AudioBuffer<float> buf (numCh, n);
        for (int ch = 0; ch < numCh; ++ch)
            for (int i = 0; i < n; ++i)
                buf.setSample (ch, i, in (ch, start + done + i));
        head.playing = playing;
        head.pos = start + done;
        inAudioCallback = true;
        p.processBlock (buf, midi);
        inAudioCallback = false;
        for (int ch = 0; ch < numCh; ++ch)
            std::copy (buf.getReadPointer (ch), buf.getReadPointer (ch) + n, out[(size_t) ch].begin() + done);
        done += n;
    }
    return out;
}

float maxDiff (const std::vector<float>& a, const std::vector<float>& b, size_t offA = 0, size_t offB = 0, size_t n = SIZE_MAX)
{
    n = std::min ({ n, a.size() - offA, b.size() - offB });
    float m = 0.0f;
    for (size_t i = 0; i < n; ++i)
        m = std::max (m, std::abs (a[offA + i] - b[offB + i]));
    return m;
}

std::vector<float> expectedRender (const TakeData& t, const cantor::NoteList& notes)
{
    return cantor::render (t.audio.data(), (int64_t) t.audio.size(), t.analysis.track, t.analysis.marks, notes);
}

/** The mix of the output channels: a stereo take keeps its channels, and their mix is the render of its mix. */
std::vector<float> mixOf (const std::vector<std::vector<float>>& channels)
{
    std::vector<float> mix (channels[0].size());
    for (size_t i = 0; i < mix.size(); ++i)
    {
        double sum = 0.0;
        for (const auto& ch : channels) sum += ch[i];
        mix[i] = (float) (sum / (double) channels.size());
    }
    return mix;
}

/** Playback blends with the input over the first and last 5 ms of a take; everything between is the render. */
size_t edgeOf (Proc& p) { return (size_t) (0.005 * p.getSampleRate()) + 1; }
float bodyDiff (Proc& p, const std::vector<float>& played, const std::vector<float>& expected, size_t offset = 0)
{
    const auto edge = edgeOf (p);
    return maxDiff (played, expected, offset + edge, edge, expected.size() - 2 * edge);
}

/** Pumps the message loop and replays the take region until playback equals `expected`. */
bool waitForPlayback (Proc& p, FakeHead& head, juce::int64 t0, const std::vector<float>& expected, int timeoutMs = 15000)
{
    const Input silence = [] (int, juce::int64) { return 0.0f; };
    for (int waited = 0; waited < timeoutMs; waited += 30)
    {
        pump (30);
        const auto out = run (p, head, t0, (juce::int64) expected.size(), silence, makeGen ("2048"));
        bool ok = bodyDiff (p, mixOf (out), expected) < 2e-6f;
        if (p.getTake() != nullptr && ! p.getTake()->isStereo())
            for (const auto& ch : out)
                ok = ok && bodyDiff (p, ch, expected) < 1e-6f;
        if (ok)
            return true;
    }
    return false;
}

bool waitForTake (Proc& p, int timeoutMs = 15000)
{
    for (int waited = 0; waited < timeoutMs && p.getTake() == nullptr; waited += 20)
        pump (20);
    return p.getTake() != nullptr;
}

/** Three-note synthetic vocal with leading/trailing silence. */
std::vector<float> melody (double sr)
{
    return signals::voice (sr, 2.0, [] (double t)
    {
        if (t < 0.15 || t > 1.85) return 0.0;
        const double vib = std::exp2 (0.3 / 12.0 * std::sin (2 * M_PI * 5.5 * t));
        return (t < 0.65 ? 220.0 : (t < 1.25 ? 261.63 : 196.0)) * vib;
    });
}

/** Transfers `src` at timeline position t0 and waits for the take. Returns false on failure. */
bool transfer (Proc& p, FakeHead& head, const std::vector<float>& src, juce::int64 t0, const juce::String& gen)
{
    const auto len = (juce::int64) src.size();
    const int numCh = p.getTotalNumInputChannels();
    // Stereo: L/R differ but average to the source.
    const Input in = [&] (int ch, juce::int64 t)
    {
        const auto i = t - t0;
        const float x = i >= 0 && i < len ? src[(size_t) i] : 0.0f;
        const float d = numCh > 1 ? 0.05f * (float) std::sin (0.001 * (double) t) : 0.0f;
        return ch == 0 ? x + d : x - d;
    };

    p.setTransferArmed (true);
    run (p, head, t0 - 1000, 1000, in, makeGen (gen), false); // armed, host stopped
    CHECK (! p.isCapturing());

    const auto out = run (p, head, t0, len, in, makeGen (gen), true);
    // Input passes through unchanged while recording.
    float through = 0.0f;
    for (int ch = 0; ch < numCh; ++ch)
        for (juce::int64 i = 0; i < len; i += 7)
            through = std::max (through, std::abs (out[(size_t) ch][(size_t) i] - in (ch, t0 + i)));
    CHECK_MSG (through == 0.0f, "pass-through during transfer differs by %g", through);

    run (p, head, t0 + len, 256, in, makeGen (gen), false); // host stops
    return waitForTake (p);
}

double hzToMidiQA (double hz) { return cantor::hzToMidi (hz); }

double centreOf (const std::vector<float>& audio, double sr, const cantor::Note& n)
{
    const auto track = cantor::PitchDetector().analyse (audio.data(), (int64_t) audio.size(), sr);
    return cantor::measurePitchCentre (track, n.start, n.end).value_or (-100.0);
}

// ---------------------------------------------------------------------------------------
void fullWorkflow (double sr, int channels, const juce::String& genKind)
{
    const juce::String tag = juce::String (sr, 0) + "Hz/" + juce::String (channels) + "ch/blocks " + genKind;
    const int maxBlock = 2048;
    FakeHead head;
    Proc p;
    setup (p, head, sr, channels, maxBlock);
    audioThreadAllocations = 0;

    // BL-003: no take -> pass-through.
    {
        const Input noise = [] (int ch, juce::int64 t) { return (float) std::sin (0.37 * (double) t + ch); };
        const auto out = run (p, head, 0, 5000, noise, makeGen (genKind));
        float d = 0.0f;
        for (int ch = 0; ch < channels; ++ch)
            for (int i = 0; i < 5000; ++i)
                d = std::max (d, std::abs (out[(size_t) ch][(size_t) i] - noise (ch, i)));
        CHECK_MSG (d == 0.0f, "%s: no-take pass-through differs by %g", tag.toRawUTF8(), d);
    }

    const auto src = melody (sr);
    const auto len = (juce::int64) src.size();
    const juce::int64 t0 = (juce::int64) (1.37 * sr) + 123;

    if (! transfer (p, head, src, t0, genKind))
    {
        CHECK_MSG (false, "%s: no take after transfer (status '%s')", tag.toRawUTF8(), p.getStatus().toRawUTF8());
        return;
    }
    rememberTake (p);
    const auto& take = *p.getTake();
    CHECK_MSG (take.timelineStart == t0, "%s: timelineStart %lld want %lld", tag.toRawUTF8(), (long long) take.timelineStart, (long long) t0);
    CHECK_MSG ((juce::int64) take.audio.size() == len, "%s: take length %zu want %lld", tag.toRawUTF8(), take.audio.size(), (long long) len);
    CHECK (take.sampleRate == sr);
    CHECK_MSG (maxDiff (take.audio, src) < 1e-6f, "%s: captured audio differs from input by %g", tag.toRawUTF8(), maxDiff (take.audio, src));
    CHECK_MSG (p.getNotes().size() == 3, "%s: %zu notes (want 3)", tag.toRawUTF8(), p.getNotes().size());

    // Playback of the unedited render.
    const auto identity = expectedRender (take, p.getNotes());
    CHECK_MSG (signals::snrDb (src, identity) > 60.0, "%s: identity SNR %.1f", tag.toRawUTF8(), signals::snrDb (src, identity));
    CHECK_MSG (waitForPlayback (p, head, t0, identity), "%s: playback never matched identity render", tag.toRawUTF8());

    // Offset + pass-through outside the take, across block boundaries.
    {
        const juce::int64 pre = (juce::int64) (0.3 * sr) + 17;
        const Input marker = [] (int ch, juce::int64 t) { return 0.25f + 0.001f * (float) ((t + ch) % 97); };
        const auto out = run (p, head, t0 - pre, pre + len + pre, marker, makeGen (genKind));
        float outside = 0.0f, inside = 0.0f;
        for (int ch = 0; ch < channels; ++ch)
        {
            for (juce::int64 i = 0; i < pre; ++i)
            {
                outside = std::max (outside, std::abs (out[(size_t) ch][(size_t) i] - marker (ch, t0 - pre + i)));
                outside = std::max (outside, std::abs (out[(size_t) ch][(size_t) (pre + len + i)] - marker (ch, t0 + len + i)));
            }
        }
        inside = bodyDiff (p, mixOf (out), identity, (size_t) pre);
        CHECK_MSG (outside == 0.0f, "%s: pass-through outside take differs by %g", tag.toRawUTF8(), outside);
        CHECK_MSG (inside < 2e-6f, "%s: in-take playback differs from render by %g", tag.toRawUTF8(), inside);
    }

    // Edit: +3 st on the middle note.
    const auto before = p.getNotes();
    const auto target = before.size() >= 2 ? before[1] : before.front();
    CHECK (p.applyEdit ([&] (cantor::NoteList& notes)
    {
        auto* n = cantor::NoteOps::find (notes, target.id);
        if (n == nullptr) return false;
        n->pitchShift += 3.0;
        return true;
    }));
    const auto edited = expectedRender (take, p.getNotes());
    CHECK_MSG (waitForPlayback (p, head, t0, edited), "%s: playback never matched edited render", tag.toRawUTF8());
    {
        const auto out = run (p, head, t0, len, [] (int, juce::int64) { return 0.0f; }, makeGen (genKind));
        const double got = centreOf (out[0], sr, target);
        const double want = target.originalPitch + 3.0;
        CHECK_MSG (std::abs (got - want) * 100.0 < 5.0, "%s: edited note re-detected %.3f want %.3f", tag.toRawUTF8(), got, want);
        CHECK_MSG (signals::snrDb (identity, out[0]) < 10.0, "%s: edit did not change output", tag.toRawUTF8());
    }

    // Undo / redo.
    CHECK (p.undo());
    CHECK (p.getNotes() == before);
    CHECK_MSG (waitForPlayback (p, head, t0, identity), "%s: undo did not restore playback", tag.toRawUTF8());
    CHECK (p.redo());
    CHECK_MSG (waitForPlayback (p, head, t0, edited), "%s: redo did not restore edit", tag.toRawUTF8());

    CHECK_MSG (audioThreadAllocations.load() == 0, "%s: %d allocations inside processBlock", tag.toRawUTF8(), audioThreadAllocations.load());

    // State round trip (host calls prepareToPlay first).
    juce::MemoryBlock state;
    p.getStateInformation (state);
    {
        FakeHead h2;
        Proc q;
        setup (q, h2, sr, channels, maxBlock);
        q.setStateInformation (state.getData(), (int) state.getSize());
        CHECK_MSG (waitForTake (q), "%s: restored processor has no take", tag.toRawUTF8());
        // Exact equality fails by 1 ulp on originalPitch (double -> XML text); see report P3.
        bool same = q.getNotes().size() == p.getNotes().size();
        for (size_t i = 0; same && i < q.getNotes().size(); ++i)
        {
            auto a = p.getNotes()[i], b = q.getNotes()[i];
            same = std::abs (a.originalPitch - b.originalPitch) < 1e-9;
            a.originalPitch = b.originalPitch;
            same = same && a == b;
        }
        CHECK_MSG (same, "%s: restored notes differ", tag.toRawUTF8());
        CHECK_MSG (waitForPlayback (q, h2, t0, edited), "%s: restored playback differs", tag.toRawUTF8());
    }

    // State restored before prepareToPlay (what many hosts do on project load).
    if (channels == 2 && genKind == "var")
    {
        FakeHead h3;
        Proc r;
        r.setStateInformation (state.getData(), (int) state.getSize());
        pump (300);
        setup (r, h3, sr, channels, maxBlock);
        CHECK_MSG (waitForTake (r), "%s: restore-before-prepare has no take", tag.toRawUTF8());
        // The take loaded at the default rate is converted asynchronously after prepareToPlay.
        for (int waited = 0; waited < 15000 && r.getTake() != nullptr && std::abs (r.getTake()->sampleRate - sr) > 1e-6; waited += 20)
            pump (20);
        if (auto* t = r.getTake())
        {
            CHECK_MSG (t->sampleRate == sr && (juce::int64) t->audio.size() == len,
                       "%s: restore-before-prepare take is %.0f Hz / %zu samples, host runs %.0f Hz / %lld samples",
                       tag.toRawUTF8(), t->sampleRate, t->audio.size(), sr, (long long) len);
            CHECK_MSG (t->timelineStart == t0, "%s: restore-before-prepare timelineStart %lld want %lld", tag.toRawUTF8(), (long long) t->timelineStart, (long long) t0);
            bool close = r.getNotes().size() == p.getNotes().size();
            for (size_t i = 0; close && i < r.getNotes().size(); ++i)
                close = std::llabs (r.getNotes()[i].start - p.getNotes()[i].start) <= 1 && std::llabs (r.getNotes()[i].end - p.getNotes()[i].end) <= 1
                     && r.getNotes()[i].pitchShift == p.getNotes()[i].pitchShift;
            CHECK_MSG (close, "%s: restore-before-prepare notes/edits differ", tag.toRawUTF8());
            CHECK_MSG (waitForPlayback (r, h3, t0, expectedRender (*t, r.getNotes())), "%s: restore-before-prepare playback differs", tag.toRawUTF8());
            const auto out = run (r, h3, t0, len, [] (int, juce::int64) { return 0.0f; }, makeGen ("var"));
            CHECK_MSG (signals::snrDb (edited, mixOf (out)) > 30.0, "%s: restore-before-prepare output vs original edited render SNR %.1f dB",
                       tag.toRawUTF8(), signals::snrDb (edited, mixOf (out)));
        }
    }
}

} // namespace

// Transfer/playback/edit/undo/state across layouts and block sizes; one test per rate so
// they can run in separate processes.
static void fullWorkflowAt (double sr)
{
    for (int ch : { 1, 2 })
        for (const char* g : { "32", "2048", "var" })
            fullWorkflow (sr, ch, g);
}
TEST ("integration: full workflow at 44.1 kHz") { fullWorkflowAt (44100.0); }
TEST ("integration: full workflow at 48 kHz") { fullWorkflowAt (48000.0); }
TEST ("integration: full workflow at 96 kHz") { fullWorkflowAt (96000.0); }

TEST ("integration: state has version with no take")
{
    Proc p;
    juce::MemoryBlock mb;
    p.getStateInformation (mb);
    auto xml = juce::AudioProcessor::getXmlFromBinary (mb.getData(), (int) mb.getSize());
    CHECK (xml != nullptr && xml->getIntAttribute ("version", -1) == Proc::stateVersion);
}

TEST ("edge: host loop/jump during transfer ends the take contiguously")
{
    const double sr = 44100.0;
    FakeHead head;
    Proc p;
    setup (p, head, sr, 1, 512);
    const auto src = melody (sr);
    const Input in = [&] (int, juce::int64 t) { return t >= 0 && t < (juce::int64) src.size() ? src[(size_t) t] : 0.0f; };
    p.setTransferArmed (true);
    const BlockGen small { { 32, 512, 100, 333 } };
    run (p, head, 0, 44100, in, small);
    run (p, head, 0, 4096, in, small); // loop back to 0
    CHECK (! p.isTransferArmed());
    CHECK (waitForTake (p));
    rememberTake (p);
    if (auto* t = p.getTake())
    {
        CHECK_MSG (t->audio.size() == 44100, "take %zu samples, want 44100", t->audio.size());
        CHECK (t->timelineStart == 0);
    }
}

TEST ("edge: block larger than prepared size during transfer")
{
    FakeHead head;
    Proc p;
    setup (p, head, 44100.0, 1, 256);
    const auto src = melody (44100.0);
    const Input in = [&] (int, juce::int64 t) { return t >= 0 && t < (juce::int64) src.size() ? src[(size_t) t] : 0.0f; };
    p.setTransferArmed (true);
    run (p, head, 0, 44100, in, BlockGen { { 256, 256, 512, 256 } });
    run (p, head, 44100, 256, in, makeGen ("32"), false);
    CHECK (waitForTake (p));
    rememberTake (p);
    if (auto* t = p.getTake())
        CHECK_MSG (t->audio.size() == 44100, "one oversized block: take has %zu of 44100 samples", t->audio.size());
}

TEST ("edge: capture FIFO overflow keeps take aligned or reports it")
{
    // Faster-than-real-time feed of 40 s (ring holds 30 s) simulates a stalled worker.
    const int total = 40 * 44100;
    FakeHead head;
    Proc p;
    setup (p, head, 44100.0, 1, 2048);
    const juce::int64 t0 = 5000;
    const Input in = [] (int, juce::int64 t) { return 0.3f * (float) std::sin (2 * M_PI * 220.0 * (double) t / 44100.0) + 1e-6f * (float) (t % 1000); };
    p.setTransferArmed (true);
    run (p, head, t0, total, in, makeGen ("2048"));
    run (p, head, t0 + total, 256, in, makeGen ("32"), false);
    const bool gotTake = waitForTake (p, 60000);
    rememberTake (p);
    const auto status = p.getStatus();
    CHECK (gotTake);
    if (gotTake && p.getTake()->audio.size() != (size_t) total)
    {
        const auto& t = *p.getTake();
        CHECK_MSG (status.contains ("overflow"), "audio lost but status '%s'", status.toRawUTF8());
        CHECK (! p.isTransferArmed());
        // What was kept must be a contiguous prefix at the right timeline position.
        float d = 0.0f;
        size_t firstBad = SIZE_MAX;
        for (size_t i = 0; i < t.audio.size(); ++i)
        {
            const float e = std::abs (t.audio[i] - in (0, t.timelineStart + (juce::int64) i));
            if (e >= 1e-6f && firstBad == SIZE_MAX) firstBad = i;
            d = std::max (d, e);
        }
        if (firstBad != SIZE_MAX)
            std::printf ("      first mismatch at sample %zu (%.3f s); take %zu samples\n", firstBad, (double) firstBad / 44100.0, t.audio.size());
        CHECK_MSG (t.timelineStart == t0 && d < 1e-6f, "overflow take misaligned: start %lld, max diff %g over %zu samples",
                   (long long) t.timelineStart, d, t.audio.size());
    }
}

TEST ("edge: silence-only and very short takes")
{
    for (juce::int64 len : { (juce::int64) 44100, (juce::int64) 10 })
    {
        FakeHead head;
        Proc p;
        setup (p, head, 44100.0, 1, 512);
        p.setTransferArmed (true);
        run (p, head, 1000, len, [] (int, juce::int64) { return 0.0f; }, makeGen ("var"));
        run (p, head, 1000 + len, 64, [] (int, juce::int64) { return 0.0f; }, makeGen ("32"), false);
        CHECK_MSG (waitForTake (p), "len %lld: no take", (long long) len);
        rememberTake (p);
        if (p.getTake() != nullptr)
        {
            CHECK (p.getNotes().empty());
            const auto out = run (p, head, 0, 3000, [] (int, juce::int64) { return 0.5f; }, makeGen ("var"));
            CHECK (out[0][0] == 0.5f); // before the take: pass-through
        }
    }
}

TEST ("edge: empty / unreadable file")
{
    auto dir = juce::File::createTempFile ("cantor_qa");
    dir.createDirectory();
    auto empty = dir.getChildFile ("empty.wav");
    {
        juce::WavAudioFormat wav;
        std::unique_ptr<juce::AudioFormatWriter> w (wav.createWriterFor (empty.createOutputStream().release(), 44100.0, 1, 16, {}, 0));
    }
    FakeHead head;
    Proc p;
    setup (p, head, 44100.0, 2, 512);
    p.loadAudioFile (empty);
    pump (500);
    CHECK (p.getTake() == nullptr);
    CHECK_MSG (p.getStatus().contains ("Could not read"), "status '%s'", p.getStatus().toRawUTF8());
    p.loadAudioFile (dir.getChildFile ("missing.wav"));
    pump (300);
    CHECK (p.getTake() == nullptr);
    dir.deleteRecursively();
}

TEST ("BL-045: load a 48 kHz stereo WAV into a 44.1 kHz processor")
{
    auto dir = juce::File::createTempFile ("cantor_qa_load");
    dir.createDirectory();
    auto file = dir.getChildFile ("melody48k.wav");
    const auto src = melody (48000.0);
    {
        juce::WavAudioFormat wav;
        std::unique_ptr<juce::AudioFormatWriter> w (wav.createWriterFor (file.createOutputStream().release(), 48000.0, 2, 24, {}, 0));
        const float* chans[] = { src.data(), src.data() };
        w->writeFromFloatArrays (chans, 2, (int) src.size());
    }
    FakeHead head;
    Proc p;
    setup (p, head, 44100.0, 2, 512);
    p.loadAudioFile (file);
    CHECK (waitForTake (p));
    rememberTake (p);
    if (auto* t = p.getTake())
    {
        CHECK (t->sampleRate == 44100.0);
        CHECK_MSG (std::abs ((double) t->audio.size() - 2.0 * 44100.0) < 2.0, "loaded length %zu", t->audio.size());
        CHECK_MSG (p.getNotes().size() == 3, "%zu notes", p.getNotes().size());
        if (p.getNotes().size() == 3)
            CHECK_MSG (std::abs (p.getNotes()[1].originalPitch - hzToMidiQA (261.63)) < 0.1, "pitch %.3f", p.getNotes()[1].originalPitch);
        CHECK (waitForPlayback (p, head, 0, expectedRender (*t, p.getNotes())));
    }
    dir.deleteRecursively();
}

TEST ("edge: sample-rate change after a take is recorded")
{
    FakeHead head;
    Proc p;
    setup (p, head, 44100.0, 1, 512);
    const auto src = melody (44100.0);
    CHECK (transfer (p, head, src, 0, "var"));
    rememberTake (p);
    const auto notes44 = p.getNotes();
    CHECK (p.applyEdit ([] (cantor::NoteList& n) { n[1].pitchShift = 2.0; return true; }));
    pump (300);
    p.setRateAndBufferSizeDetails (48000.0, 512);
    p.prepareToPlay (48000.0, 512);
    for (int waited = 0; waited < 15000 && p.getTake() != nullptr && p.getTake()->sampleRate != 48000.0; waited += 20)
        pump (20);
    if (auto* t = p.getTake())
    {
        CHECK_MSG (t->sampleRate == 48000.0, "after host rate change to 48 kHz the take is still %.0f Hz and plays %.2f%% off-speed",
                   t->sampleRate, 100.0 * (48000.0 / t->sampleRate - 1.0));
        CHECK_MSG (std::abs ((double) t->audio.size() - (double) src.size() * 48000.0 / 44100.0) < 2.0, "converted length %zu", t->audio.size());
        CHECK (t->timelineStart == 0);
        const auto& n = p.getNotes();
        CHECK_MSG (n.size() == notes44.size() && n.size() == 3, "%zu notes after conversion", n.size());
        if (n.size() == 3)
        {
            CHECK_MSG (n[1].pitchShift == 2.0, "edit lost on rate change (shift %g)", n[1].pitchShift);
            CHECK_MSG (std::abs ((double) n[1].start - (double) notes44[1].start * 48000.0 / 44100.0) <= 1.0, "note start not scaled");
        }
        CHECK_MSG (p.canUndo(), "undo history lost on host rate change");
        CHECK (waitForPlayback (p, head, 0, expectedRender (*t, p.getNotes())));
        const auto out = run (p, head, 0, (juce::int64) t->audio.size(), [] (int, juce::int64) { return 0.0f; }, makeGen ("var"));
        if (n.size() == 3)
        {
            const double got = centreOf (out[0], 48000.0, n[1]);
            CHECK_MSG (std::abs (got - (n[1].originalPitch + 2.0)) < 0.05, "after conversion edited note at %.3f want %.3f", got, n[1].originalPitch + 2.0);
        }

        // Undo after the conversion: the pre-edit snapshot must come back in 48 kHz positions.
        const auto edited48 = p.getNotes();
        CHECK (p.undo());
        const auto& u = p.getNotes();
        CHECK_MSG (u.size() == notes44.size(), "%zu notes after undo", u.size());
        bool positioned = u.size() == notes44.size();
        for (size_t i = 0; positioned && i < u.size(); ++i)
            positioned = std::llabs (u[i].start - std::llround ((double) notes44[i].start * 48000.0 / 44100.0)) <= 1
                      && std::llabs (u[i].end - std::llround ((double) notes44[i].end * 48000.0 / 44100.0)) <= 1
                      && u[i].pitchShift == notes44[i].pitchShift;
        CHECK_MSG (positioned, "undo after rate change restored notes at wrong positions or with wrong edits");
        CHECK_MSG (waitForPlayback (p, head, 0, expectedRender (*t, u)), "undo after rate change: playback differs from render");
        const auto outU = run (p, head, 0, (juce::int64) t->audio.size(), [] (int, juce::int64) { return 0.0f; }, makeGen ("var"));
        CHECK_MSG (signals::snrDb (t->audio, outU[0]) > 60.0, "undo after rate change: output vs converted source SNR %.1f dB", signals::snrDb (t->audio, outU[0]));
        if (u.size() == 3)
        {
            const double gotU = centreOf (outU[0], 48000.0, u[1]);
            CHECK_MSG (std::abs (gotU - u[1].originalPitch) < 0.05, "after undo note at %.3f want %.3f", gotU, u[1].originalPitch);
        }
        CHECK (p.redo());
        CHECK (p.getNotes() == edited48);
        CHECK_MSG (waitForPlayback (p, head, 0, expectedRender (*t, edited48)), "redo after rate change: playback differs");
    }
}

TEST ("qa2: scale survives a state round trip; Sprint 1 states load as chromatic")
{
    Proc p;
    for (int type = 0; type < 4; ++type)
        for (int root : { 0, 7, 11 })
        {
            p.setScale ({ (cantor::Scale::Type) type, root, (uint16_t) 0xa51 });
            juce::MemoryBlock mb;
            p.getStateInformation (mb);
            Proc q;
            q.setStateInformation (mb.getData(), (int) mb.getSize());
            const auto s = q.getScale();
            CHECK_MSG ((int) s.type == type && s.root == root && s.customMask == 0xa51, "scale %d/%d came back as %d/%d/%03x", type, root, (int) s.type, s.root, s.customMask);
        }

    juce::XmlElement old ("CantorState"); // as written by Sprint 1
    old.setAttribute ("version", 1);
    juce::MemoryBlock mb;
    juce::AudioProcessor::copyXmlToBinary (old, mb);
    p.setStateInformation (mb.getData(), (int) mb.getSize());
    CHECK (p.getScale().type == cantor::Scale::Type::chromatic && p.getScale().mask() == 0xfff);
}

TEST ("qa2: a gesture records one undo step, and none when nothing changes")
{
    FakeHead head;
    Proc p;
    setup (p, head, 44100.0, 1, 512);
    CHECK (transfer (p, head, melody (44100.0), 0, "2048"));
    rememberTake (p);
    const auto original = p.getNotes();
    if (original.empty()) return;
    p.beginGesture();
    p.updateDuringGesture (original);
    CHECK (! p.canUndo());
    for (double shift : { 1.0, 2.0, 3.0 })
    {
        auto n = original;
        n[0].pitchShift = shift;
        p.updateDuringGesture (n);
    }
    CHECK (p.undo() && p.getNotes() == original && ! p.canUndo() && p.canRedo());
    p.beginGesture(); // an idle click must not drop the redo step either
    p.updateDuringGesture (original);
    CHECK (p.redo() && p.getNotes()[0].pitchShift == 3.0);
}

// An edit made while the next take is still being analysed belongs to the old take.
TEST ("qa2: edit during analysis of a new take must not be rendered onto it")
{
    auto file = juce::File::createTempFile (".wav");
    std::vector<float> x;
    const auto m = melody (44100.0);
    while (x.size() < (size_t) (120 * 44100)) x.insert (x.end(), m.begin(), m.end());
    {
        juce::WavAudioFormat wav;
        std::unique_ptr<juce::AudioFormatWriter> w (wav.createWriterFor (file.createOutputStream().release(), 44100.0, 1, 24, {}, 0));
        const float* ch[] = { x.data() };
        w->writeFromFloatArrays (ch, 1, (int) x.size());
    }
    FakeHead head;
    Proc p;
    setup (p, head, 44100.0, 1, 2048);
    CHECK (transfer (p, head, m, 0, "2048"));
    rememberTake (p);
    const auto* first = p.getTake();
    p.loadAudioFile (file);
    for (int i = 0; i < 400 && ! p.getStatus().startsWith ("Analysing"); ++i) pump (5);
    CHECK_MSG (p.getStatus().startsWith ("Analysing") && p.getTake() == first, "could not hit the analysis window");
    p.applyEdit ([] (cantor::NoteList& n) { for (auto& k : n) k.pitchShift = 7.0; return true; });
    for (int i = 0; i < 1000 && p.getTake() == first; ++i) pump (20);
    rememberTake (p);
    CHECK (p.getTake() != first);
    pump (800); // let a stale render, if any, be published
    CHECK_MSG (waitForPlayback (p, head, 0, expectedRender (*p.getTake(), p.getNotes()), 3000), "new take plays with the previous take's edits");
    file.deleteFile();
}

namespace
{
/** Writes `seconds` of repeated melody, transposed by `semitones`, to a temporary WAV. */
juce::File melodyFile (double seconds, double semitones)
{
    const auto m = signals::voice (44100.0, 2.0, [=] (double t)
    { return t < 0.15 || t > 1.85 ? 0.0 : (t < 0.65 ? 220.0 : (t < 1.25 ? 261.63 : 196.0)) * std::exp2 (semitones / 12.0); });
    std::vector<float> x;
    while (x.size() < (size_t) (seconds * 44100.0)) x.insert (x.end(), m.begin(), m.end());
    auto file = juce::File::createTempFile (".wav");
    juce::WavAudioFormat wav;
    std::unique_ptr<juce::AudioFormatWriter> w (wav.createWriterFor (file.createOutputStream().release(), 44100.0, 1, 24, {}, 0));
    const float* ch[] = { x.data() };
    w->writeFromFloatArrays (ch, 1, (int) x.size());
    return file;
}

bool shiftAll (cantor::NoteList& notes, double st)
{
    for (auto& n : notes) n.pitchShift = st;
    return ! notes.empty();
}

/** What is heard must be the render of the notes that are shown. */
bool heardMatchesShown (Proc& p, FakeHead& head)
{
    // Wait until the engine has had nothing to do for a while: under load, a queued take can need longer.
    pump (500);
    for (int i = 0, idle = 0; i < 500 && idle < 15; ++i)
    {
        idle = p.getStatus().endsWith (" notes") ? idle + 1 : 0;
        pump (20);
    }
    return p.getTake() != nullptr && waitForPlayback (p, head, p.getTake()->timelineStart, expectedRender (*p.getTake(), p.getNotes()), 3000);
}
}

TEST ("qa2: rapid load / edit / load sequences stay consistent")
{
    const auto a = melodyFile (20.0, 0.0), b = melodyFile (14.0, 4.0);
    const auto before = TakeEngine::takesFolder().findChildFiles (juce::File::findFiles, false, "*.wav");
    FakeHead head;
    Proc p;
    setup (p, head, 44100.0, 1, 2048);
    p.loadAudioFile (b);
    CHECK (waitForTake (p));
    std::mt19937 rng (5);
    for (int round = 0; round < 6; ++round)
    {
        for (int i = 0; i < 6; ++i)
        {
            if (rng() % 2) p.loadAudioFile (rng() % 2 ? a : b);
            else           p.applyEdit ([&] (cantor::NoteList& n) { return shiftAll (n, (double) (rng() % 9) - 4.0); });
            pump ((int) (rng() % 120));
            rememberTake (p);
        }
        CHECK_MSG (heardMatchesShown (p, head), "round %d: playback differs from the notes shown", round);
        rememberTake (p);
    }
    // Takes replaced before they were ever shown leave their files behind: remove the ones made
    // here, recognised by their exact length (other test shards write to the same folder).
    for (const auto& f : TakeEngine::takesFolder().findChildFiles (juce::File::findFiles, false, "*.wav"))
        if (! before.contains (f) && (std::abs (f.getSize() - 4 * 20 * 44100) < 200 || std::abs (f.getSize() - 4 * 14 * 44100) < 200))
            createdTakes.push_back (f);
    a.deleteFile();
    b.deleteFile();
}

/** Edits `delay` ms before a sample-rate change. */
static void editBeforeRateChange (std::initializer_list<int> delays)
{
    const auto file = melodyFile (40.0, 0.0);
    for (int delay : delays)
    {
        FakeHead head;
        Proc p;
        setup (p, head, 44100.0, 1, 2048);
        p.loadAudioFile (file);
        CHECK (waitForTake (p));
        rememberTake (p);
        pump (500);
        CHECK (p.applyEdit ([] (cantor::NoteList& n) { return shiftAll (n, 3.0); }));
        if (delay > 0) pump (delay);
        p.setRateAndBufferSizeDetails (48000.0, 2048);
        p.prepareToPlay (48000.0, 2048);
        for (int i = 0; i < 500 && p.getTake()->sampleRate != 48000.0; ++i) pump (20);
        CHECK_MSG (heardMatchesShown (p, head), "%d ms: playback differs from the notes shown", delay);
        CHECK_MSG (! p.getNotes().empty() && p.getNotes()[0].pitchShift == 3.0, "edit made %d ms before the rate change was lost", delay);
    }
    file.deleteFile();
}
TEST ("qa2: edits 0 and 5 ms before a sample-rate change are kept and consistent") { editBeforeRateChange ({ 0, 5 }); }
TEST ("qa2: edits 60 and 150 ms before a sample-rate change are kept and consistent") { editBeforeRateChange ({ 60, 150 }); }

TEST ("qa2: an edit during a sample-rate conversion is kept and consistent")
{
    const auto file = melodyFile (40.0, 0.0);
    {
        FakeHead head;
        Proc p;
        setup (p, head, 44100.0, 1, 2048);
        p.loadAudioFile (file);
        CHECK (waitForTake (p));
        rememberTake (p);
        pump (500);
        p.setRateAndBufferSizeDetails (48000.0, 2048);
        p.prepareToPlay (48000.0, 2048);
        for (int i = 0; i < 400 && ! p.getStatus().startsWith ("Analysing"); ++i) pump (2);
        const bool inWindow = p.getTake()->sampleRate == 44100.0;
        CHECK (p.applyEdit ([] (cantor::NoteList& n) { return shiftAll (n, 3.0); }));
        for (int i = 0; i < 500 && p.getTake()->sampleRate != 48000.0; ++i) pump (20);
        CHECK (heardMatchesShown (p, head));
        CHECK_MSG (! inWindow || p.getNotes()[0].pitchShift == 3.0, "edit made during the conversion was lost");
    }
    file.deleteFile();
}

TEST ("qa2: a failed load does not discard an edit's render")
{
    const auto file = melodyFile (4.0, 0.0);
    FakeHead head;
    Proc p;
    setup (p, head, 44100.0, 1, 2048);
    p.loadAudioFile (file);
    CHECK (waitForTake (p));
    rememberTake (p);
    pump (300);
    CHECK (p.applyEdit ([] (cantor::NoteList& n) { return shiftAll (n, 3.0); }));
    p.loadAudioFile (file.getSiblingFile ("cantor_qa_missing.wav"));
    CHECK_MSG (heardMatchesShown (p, head), "the edit is shown but not heard");
    file.deleteFile();
}

namespace
{
void setRate (Proc& p, double rate)
{
    p.setRateAndBufferSizeDetails (rate, 2048);
    p.prepareToPlay (rate, 2048);
}

/** Pumps until the shown take is at `rate` and the worker has settled. */
void settle (Proc& p, double rate)
{
    // At the target rate and idle for 300 ms: after 44.1 -> 48 -> 44.1 kHz the take is at the target
    // rate before the first conversion has even arrived.
    for (int i = 0, idle = 0; i < 1000 && idle < 15; ++i)
    {
        const bool done = p.getTake() != nullptr && p.getTake()->sampleRate == rate && p.getStatus().endsWith (" notes");
        idle = done ? idle + 1 : 0;
        pump (20);
    }
}

/** Largest distance (samples) between `notes` and `reference` scaled by `ratio`; -1 if not comparable. */
double noteError (const cantor::NoteList& notes, const cantor::NoteList& reference, double ratio)
{
    if (notes.size() != reference.size() || notes.empty()) return -1.0;
    double worst = 0.0;
    for (size_t i = 0; i < notes.size(); ++i)
        worst = std::max ({ worst, std::abs ((double) notes[i].start - (double) reference[i].start * ratio), std::abs ((double) notes[i].end - (double) reference[i].end * ratio) });
    return worst;
}

juce::File stateFile (const juce::MemoryBlock& mb)
{
    const auto xml = juce::AudioProcessor::getXmlFromBinary (mb.getData(), (int) mb.getSize());
    return xml != nullptr && xml->hasAttribute ("takeFile") ? juce::File (xml->getStringAttribute ("takeFile")) : juce::File();
}
}

static void twoQuickRateChanges (std::initializer_list<int> gaps)
{
    const auto file = melodyFile (10.0, 0.0);
    for (int gap : gaps)
        for (bool back : { false, true })
        {
            FakeHead head;
            Proc p;
            setup (p, head, 44100.0, 1, 2048);
            p.loadAudioFile (file);
            CHECK (waitForTake (p));
            rememberTake (p);
            pump (300);
            const auto original = p.getNotes();
            CHECK (p.applyEdit ([] (cantor::NoteList& n) { return shiftAll (n, 2.0); }));
            setRate (p, 48000.0);
            if (gap > 0) pump (gap);
            CHECK (p.applyEdit ([] (cantor::NoteList& n) { return shiftAll (n, 3.0); }));
            const double rate = back ? 44100.0 : 96000.0;
            setRate (p, rate);
            pump (60);
            settle (p, rate);
            const double ratio = rate / 44100.0;
            CHECK_MSG (p.getTake()->sampleRate == rate, "gap %d back %d: ended at %.0f Hz", gap, back, p.getTake()->sampleRate);
            CHECK_MSG (heardMatchesShown (p, head), "gap %d back %d: playback differs", gap, back);
            const double err = noteError (p.getNotes(), original, ratio);
            CHECK_MSG (err >= 0.0 && err <= 2.0 && p.getNotes()[0].pitchShift == 3.0, "gap %d back %d: note error %.1f", gap, back, err);
            for (double want : { 2.0, 0.0 })
            {
                CHECK (p.undo());
                CHECK_MSG (p.getNotes()[0].pitchShift == want && noteError (p.getNotes(), original, ratio) <= 2.0, "gap %d back %d: undo to %.0f", gap, back, want);
            }
            CHECK (heardMatchesShown (p, head));
            CHECK (p.redo() && p.redo() && p.getNotes()[0].pitchShift == 3.0);
            CHECK (heardMatchesShown (p, head));
        }
    file.deleteFile();
}
TEST ("qa3: two rate changes 0 and 15 ms apart, undo and redo after conversion") { twoQuickRateChanges ({ 0, 15 }); }
TEST ("qa3: two rate changes 60 and 200 ms apart, undo and redo after conversion") { twoQuickRateChanges ({ 60, 200 }); }

TEST ("qa3: a load immediately followed by a rate change")
{
    const auto a = melodyFile (6.0, 0.0), b = melodyFile (10.0, 4.0);
    for (int gap : { 0, 10, 40, 80, 150 })
    {
        FakeHead head;
        Proc p;
        setup (p, head, 44100.0, 1, 2048);
        p.loadAudioFile (a);
        CHECK (waitForTake (p));
        rememberTake (p);
        pump (300);
        p.applyEdit ([] (cantor::NoteList& n) { return shiftAll (n, 5.0); });
        p.loadAudioFile (b);
        if (gap > 0) pump (gap);
        setRate (p, 48000.0);
        for (int i = 0; i < 300 && (p.getTake()->sampleRate != 48000.0 || p.getTake()->audio.size() < 400000); ++i) pump (20);
        rememberTake (p);
        CHECK_MSG (p.getTake()->sampleRate == 48000.0 && std::abs ((double) p.getTake()->audio.size() - 480000.0) < 10.0, "gap %d: %zu samples at %.0f", gap, p.getTake()->audio.size(), p.getTake()->sampleRate);
        CHECK_MSG (heardMatchesShown (p, head), "gap %d: playback differs", gap);
        const double err = noteError (p.getNotes(), p.getTake()->analysis.notes, 1.0);
        CHECK_MSG (! p.getNotes().empty() && p.getNotes()[0].pitchShift == 0.0 && ! p.canUndo() && err >= 0.0 && err < 1500.0, "gap %d: notes do not fit the new take (error %.0f)", gap, err);
        CHECK (p.getTake()->file.existsAsFile());
    }
    a.deleteFile();
    b.deleteFile();
}

TEST ("qa3: a rate change in the middle of dragging a note")
{
    const auto file = melodyFile (4.0, 0.0);
    FakeHead head;
    Proc p;
    setup (p, head, 44100.0, 1, 2048);
    p.loadAudioFile (file);
    CHECK (waitForTake (p));
    rememberTake (p);
    const auto original = p.getNotes();
    std::unique_ptr<juce::AudioProcessorEditor> editor (p.createEditor());
    editor->setVisible (true);
    NoteEditor* roll = nullptr;
    for (auto* c : editor->getChildren())
        if (auto* r = dynamic_cast<NoteEditor*> (c)) roll = r;
    pump (300);
    if (roll == nullptr || original.size() < 2) { CHECK (false); return; }
    const auto down = roll->noteBounds (p.getNotes()[1]).getCentre();
    const auto event = [&] (float dy)
    {
        const auto now = juce::Time::getCurrentTime();
        return juce::MouseEvent (juce::Desktop::getInstance().getMainMouseSource(), down.translated (0.0f, dy), juce::ModifierKeys::leftButtonModifier,
                                 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, roll, roll, now, down, now, 1, dy != 0.0f);
    };
    roll->mouseDown (event (0.0f));
    roll->mouseDrag (event (-40.0f));
    pump (100);
    CHECK (p.getNotes()[1].pitchShift > 0.0);
    setRate (p, 48000.0);
    settle (p, 48000.0);
    roll->mouseDrag (event (-60.0f));
    roll->mouseUp (event (-60.0f));
    pump (100);
    const double ratio = 48000.0 / 44100.0;
    const double err = noteError (p.getNotes(), original, ratio);
    CHECK_MSG (err >= 0.0 && err <= 2.0, "after the drag, notes are off by up to %.0f samples", err);
    CHECK (heardMatchesShown (p, head));
    while (p.canUndo()) p.undo();
    CHECK_MSG (noteError (p.getNotes(), original, ratio) <= 2.0 && p.getNotes()[1].pitchShift == 0.0, "undo does not restore the notes: error %.0f", noteError (p.getNotes(), original, ratio));
    editor.reset();
    file.deleteFile();
}

TEST ("qa3: rate changes during a slider-style gesture")
{
    const auto file = melodyFile (4.0, 0.0);
    for (bool startedEditing : { false, true })
    {
        FakeHead head;
        Proc p;
        setup (p, head, 44100.0, 1, 2048);
        p.loadAudioFile (file);
        CHECK (waitForTake (p));
        rememberTake (p);
        pump (300);
        const auto original = p.getNotes();
        const auto step = [&] (double v) { auto n = p.getNotes(); for (auto& k : n) k.modulationScale = v; p.updateDuringGesture (n); };
        p.beginGesture();
        if (startedEditing) step (0.8);
        setRate (p, 48000.0);
        settle (p, 48000.0);
        step (0.5);
        step (0.2);
        CHECK (heardMatchesShown (p, head));
        CHECK (p.undo() && ! p.canUndo());
        CHECK_MSG (noteError (p.getNotes(), original, 48000.0 / 44100.0) <= 2.0 && p.getNotes()[0].modulationScale == 1.0, "undo after gesture, editing %d", startedEditing);
    }
    file.deleteFile();
}

TEST ("qa3: timeline position and notes survive sample-rate round trips")
{
    const auto file = melodyFile (4.0, 0.0);
    FakeHead head;
    Proc p;
    setup (p, head, 96000.0, 1, 2048);
    CHECK (transfer (p, head, melody (96000.0), 1000001, "2048"));
    rememberTake (p);
    const auto original = p.getNotes();
    for (int i = 0; i < 3; ++i)
    {
        setRate (p, 44100.0);
        settle (p, 44100.0);
        setRate (p, 96000.0);
        settle (p, 96000.0);
        const double err = noteError (p.getNotes(), original, 1.0);
        CHECK_MSG (std::abs ((double) (p.getTake()->timelineStart - 1000001)) <= 2.0 && err >= 0.0 && err <= 2.0,
                   "trip %d: take moved %lld, notes %.0f samples", i + 1, (long long) (p.getTake()->timelineStart - 1000001), err);
    }
    CHECK (heardMatchesShown (p, head));
    file.deleteFile();
}

// Files that belong to the user or that any saved project refers to must never be deleted.
// `seconds`: length of the two source files. Must differ between tests, see the clean-up below.
static void filesInUseSurvive (int secondsA, int secondsB, bool randomOperations, unsigned seed)
{
    const auto a = melodyFile (secondsA, 0.0), b = melodyFile (secondsB, 4.0);
    const auto restored = TakeEngine::takesFolder().getChildFile (juce::Uuid().toString() + ".wav"); // as left by an earlier session
    CHECK (a.copyFileTo (restored));
    createdTakes.push_back (restored);
    const auto inTakes = TakeEngine::takesFolder().getChildFile (juce::Uuid().toString() + ".wav"); // user loads a file that lives in the takes folder
    CHECK (b.copyFileTo (inTakes));
    createdTakes.push_back (inTakes);
    const double secondsOfB = 2.0 * std::ceil (secondsB / 2.0); // melodyFile repeats a 2 s phrase
    const auto folderBefore = TakeEngine::takesFolder().findChildFiles (juce::File::findFiles, false, "*.wav");

    juce::MemoryBlock savedProject;
    {
        FakeHead head;
        Proc p;
        setup (p, head, 44100.0, 1, 2048);
        p.loadAudioFile (a);
        CHECK (waitForTake (p));
        rememberTake (p);
        p.applyEdit ([] (cantor::NoteList& n) { return shiftAll (n, 2.0); });
        p.getStateInformation (savedProject);
    }
    const auto savedFile = stateFile (savedProject);
    juce::MemoryBlock external;
    {
        auto xml = juce::AudioProcessor::getXmlFromBinary (savedProject.getData(), (int) savedProject.getSize());
        xml->setAttribute ("takeFile", restored.getFullPathName());
        juce::AudioProcessor::copyXmlToBinary (*xml, external);
    }
    std::vector<juce::File> keep { a, b, restored, inTakes, savedFile };
    std::vector<juce::MemoryBlock> states { savedProject, external };

    // Fixed sequences first: a restore followed at once by a load or a rate change.
    for (int kind = 0; kind < 3 && ! randomOperations; ++kind)
        for (int gap : { 0, 30, 120 })
            for (bool blocked : { false, true }) // blocked: the message thread cannot pick up results
            {
                FakeHead head;
                Proc p;
                setup (p, head, 44100.0, 1, 2048);
                const auto wait = [&] (int ms) { if (blocked) juce::Thread::sleep (ms); else pump (ms); };
                p.setStateInformation (external.getData(), (int) external.getSize());
                if (gap > 0) wait (gap);
                if (kind != 0) setRate (p, 48000.0);
                if (gap > 0) wait (gap);
                if (kind != 1) p.loadAudioFile (b);
                wait (400);
                settle (p, kind == 0 ? 44100.0 : 48000.0);
                rememberTake (p);
                for (const auto& f : keep)
                    CHECK_MSG (f.existsAsFile(), "kind %d gap %d blocked %d: deleted %s", kind, gap, blocked, f.getFileName().toRawUTF8());
                CHECK_MSG (p.getTake() != nullptr && p.getTake()->file.existsAsFile(), "kind %d gap %d blocked %d: no take shown, or it has no file", kind, gap, blocked);
            }

    std::mt19937 rng (seed);
    int ops = 0, restoredStates = 0;
    const auto start = juce::Time::getMillisecondCounter();
    while (randomOperations && juce::Time::getMillisecondCounter() - start < 7000)
    {
        FakeHead head;
        Proc p;
        double rate = 44100.0;
        setup (p, head, rate, 1, 2048);
        for (int i = 0; i < 14; ++i, ++ops)
        {
            switch (rng() % 7)
            {
                case 0: p.loadAudioFile (a); break;
                case 1: p.loadAudioFile (rng() % 2 ? b : inTakes); break;
                case 2: case 3: { const auto& s = states[rng() % states.size()]; p.setStateInformation (s.getData(), (int) s.getSize()); ++restoredStates; break; }
                case 4: setRate (p, rate = rate == 44100.0 ? 48000.0 : 44100.0); break;
                case 5: p.applyEdit ([&] (cantor::NoteList& n) { return shiftAll (n, (double) (rng() % 5)); }); break;
                default: p.undo(); break;
            }
            const int ms = (int) (rng() % 150);
            if (rng() % 2) juce::Thread::sleep (ms); else if (ms > 0) pump (ms);
            juce::MemoryBlock mb;
            p.getStateInformation (mb);
            if (const auto f = stateFile (mb); f != juce::File())
            {
                if (std::find (keep.begin(), keep.end(), f) == keep.end()) { keep.push_back (f); createdTakes.push_back (f); }
                if (states.size() < 12) states.push_back (mb);
            }
            for (const auto& f : keep)
                if (! f.existsAsFile()) { CHECK_MSG (false, "op %d: a file in use was deleted: %s", ops, f.getFileName().toRawUTF8()); return; }
        }
        p.loadAudioFile (b);
        pump (200);
        CHECK_MSG (heardMatchesShown (p, head), "after %d operations playback differs from the notes shown", ops);
        CHECK_MSG (std::abs ((double) p.getTake()->audio.size() / rate - secondsOfB) < 0.01, "after %d operations the last loaded take is not the one shown", ops);
        rememberTake (p);
    }
    // Takes shown only briefly between two checks keep their file. Remove them: this test's files
    // are recognised by lengths no other test uses (shards share the folder).
    for (const auto& f : TakeEngine::takesFolder().findChildFiles (juce::File::findFiles, false, "*.wav"))
        for (int length : { secondsA * 44100, secondsA * 48000, secondsB * 44100, secondsB * 48000 })
            if (! folderBefore.contains (f) && std::abs (f.getSize() - 4 * length) < 200)
                createdTakes.push_back (f);
    std::printf ("    %d operations, %d restores, %zu files watched\n", ops, restoredStates, keep.size());
    a.deleteFile();
    b.deleteFile();
}
TEST ("qa3: a restore followed by a load or rate change deletes no file in use") { filesInUseSurvive (23, 29, false, 0); }
TEST ("qa3: random operations delete no file in use (1)") { filesInUseSurvive (7, 19, true, 11); }
TEST ("qa3: random operations delete no file in use (2)") { filesInUseSurvive (9, 22, true, 12); }
TEST ("qa3: random operations delete no file in use (3)") { filesInUseSurvive (11, 26, true, 13); }

TEST ("qa3: only takes never shown lose their file")
{
    const auto a = melodyFile (18.0, 0.0), b = melodyFile (16.0, 4.0);
    const auto count = [] (int seconds)
    {
        int n = 0;
        for (const auto& f : TakeEngine::takesFolder().findChildFiles (juce::File::findFiles, false, "*.wav"))
            n += std::abs (f.getSize() - 4 * seconds * 44100) < 200 || std::abs (f.getSize() - 4 * seconds * 48000) < 200;
        return n;
    };
    // Waits for the engine to start and finish a job without running the message thread.
    const auto finishJob = [] (Proc& p)
    {
        const auto idle = [&] { return p.getStatus().endsWith (" notes"); };
        for (int i = 0; i < 5000 && idle(); ++i) juce::Thread::sleep (1);
        for (int i = 0; i < 15000 && ! idle(); ++i) juce::Thread::sleep (1);
    };
    for (bool convert : { false, true })
    {
        const int beforeA = count (18), beforeB = count (16);
        FakeHead head;
        Proc p;
        setup (p, head, 44100.0, 1, 2048);
        p.loadAudioFile (a);
        finishJob (p); // the message thread is busy: the take is never picked up
        CHECK_MSG (count (18) == beforeA + 1 && p.getTake() == nullptr, "take was not analysed in time");
        if (convert) { setRate (p, 48000.0); finishJob (p); }
        p.loadAudioFile (b);
        finishJob (p);
        CHECK (waitForTake (p));
        rememberTake (p);
        CHECK_MSG (count (18) == beforeA && count (16) == beforeB + 1, "convert %d: %d old and %d new files", convert, count (18) - beforeA, count (16) - beforeB);
    }
    CHECK (a.existsAsFile() && b.existsAsFile());
    a.deleteFile();
    b.deleteFile();
}

TEST ("qa3: saving while a restored take is loading keeps the take")
{
    const auto file = melodyFile (10.0, 0.0);
    juce::MemoryBlock saved;
    {
        FakeHead head;
        Proc p;
        setup (p, head, 44100.0, 1, 2048);
        p.loadAudioFile (file);
        CHECK (waitForTake (p));
        rememberTake (p);
        p.getStateInformation (saved);
    }
    {
        FakeHead head;
        Proc q;
        setup (q, head, 44100.0, 1, 2048);
        q.setStateInformation (saved.getData(), (int) saved.getSize());
        juce::MemoryBlock again;
        q.getStateInformation (again);
        CHECK_MSG (stateFile (again) == stateFile (saved), "saved right after the restore: the state has no take");
    }
    {
        Proc q; // a host need not prepare the plugin before saving
        q.setStateInformation (saved.getData(), (int) saved.getSize());
        pump (1500);
        juce::MemoryBlock again;
        q.getStateInformation (again);
        CHECK_MSG (stateFile (again) == stateFile (saved), "restored, never prepared, saved 1.5 s later: the state has no take");
    }
    {
        auto xml = juce::AudioProcessor::getXmlFromBinary (saved.getData(), (int) saved.getSize());
        const auto missing = file.getSiblingFile ("cantor_qa_missing.wav");
        xml->setAttribute ("takeFile", missing.getFullPathName());
        juce::MemoryBlock moved, again;
        juce::AudioProcessor::copyXmlToBinary (*xml, moved);
        Proc q;
        q.setStateInformation (moved.getData(), (int) moved.getSize());
        pump (200);
        q.getStateInformation (again);
        CHECK_MSG (stateFile (again) == missing, "take file temporarily missing: saving drops the reference and the edits");
        const auto noteCount = [] (const juce::MemoryBlock& mb)
        {
            const auto x = juce::AudioProcessor::getXmlFromBinary (mb.getData(), (int) mb.getSize());
            const auto* n = x->getChildByName ("Notes");
            return n != nullptr ? n->getNumChildElements() : 0;
        };
        CHECK_MSG (noteCount (moved) > 0 && noteCount (again) == noteCount (moved), "%d of %d notes kept", noteCount (again), noteCount (moved));

        // Loading something else replaces the missing take for good.
        FakeHead head;
        setup (q, head, 44100.0, 1, 2048);
        q.loadAudioFile (file);
        CHECK (waitForTake (q));
        q.getStateInformation (again);
        CHECK_MSG (stateFile (again) == q.getTake()->file, "a newly loaded take is not the one saved");
    }
    file.deleteFile();
}

namespace
{
/** A saved project: `seconds` of melody with every note shifted by `st`. Its take file is ours to keep. */
juce::MemoryBlock projectWith (const juce::File& take, double st, double rate = 44100.0, juce::int64 timelineStart = 0)
{
    FakeHead head;
    Proc p;
    setup (p, head, 44100.0, 1, 2048);
    p.loadAudioFile (take);
    CHECK (waitForTake (p));
    CHECK (p.applyEdit ([st] (cantor::NoteList& n) { return shiftAll (n, st); }));
    juce::MemoryBlock mb;
    if (rate != 44100.0) { setRate (p, rate); settle (p, rate); }
    p.getStateInformation (mb);
    auto xml = juce::AudioProcessor::getXmlFromBinary (mb.getData(), (int) mb.getSize());
    xml->setAttribute ("timelineStart", juce::String (timelineStart));
    juce::AudioProcessor::copyXmlToBinary (*xml, mb);
    return mb;
}

juce::MemoryBlock withFile (const juce::MemoryBlock& mb, const juce::File& f)
{
    auto xml = juce::AudioProcessor::getXmlFromBinary (mb.getData(), (int) mb.getSize());
    xml->setAttribute ("takeFile", f.getFullPathName());
    juce::MemoryBlock out;
    juce::AudioProcessor::copyXmlToBinary (*xml, out);
    return out;
}

void restore (Proc& p, const juce::MemoryBlock& mb) { p.setStateInformation (mb.getData(), (int) mb.getSize()); }
juce::MemoryBlock save (Proc& p) { juce::MemoryBlock mb; p.getStateInformation (mb); return mb; }

/** The take reference and notes as text: equal when nothing was lost or changed. */
juce::String takePart (const juce::MemoryBlock& mb)
{
    const auto xml = juce::AudioProcessor::getXmlFromBinary (mb.getData(), (int) mb.getSize());
    const auto* notes = xml->getChildByName ("Notes");
    return xml->getStringAttribute ("takeFile") + "|" + juce::String (xml->getDoubleAttribute ("timelineStart"), 0) + "|"
         + juce::String (xml->getDoubleAttribute ("sampleRate"), 0) + "|" + (notes != nullptr ? notes->toString() : juce::String ("none"));
}
bool sameTake (const juce::MemoryBlock& a, const juce::MemoryBlock& b) { return takePart (a) == takePart (b); }
const juce::File missingFile() { return juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("cantor_qa_missing.wav"); }
}

static void restoreTwice (bool sameFile)
{
    const auto file = melodyFile (30.0, 0.0), other = melodyFile (24.0, 3.0);
    const auto one = projectWith (file, 1.0), two = withFile (projectWith (file, 2.0), stateFile (one)), three = projectWith (other, 3.0);
    for (const auto* second : { sameFile ? &two : &three })
        for (int gap : { 0, 40, 120 })
        {
            FakeHead head;
            Proc p;
            setup (p, head, 44100.0, 1, 2048);
            restore (p, one);
            if (gap > 0) pump (gap);
            restore (p, *second);
            int wrong = 0, saves = 0;
            for (int i = 0; i < 100; ++i, ++saves) { pump (15); wrong += ! sameTake (save (p), *second); }
            CHECK_MSG (wrong == 0, "%s file, gap %d: %d of %d saves do not hold the second state", second == &two ? "same" : "other", gap, wrong, saves);
            CHECK_MSG (sameTake (save (p), *second) && heardMatchesShown (p, head), "gap %d: second state not in effect at the end", gap);
        }
    file.deleteFile();
    other.deleteFile();
}
TEST ("qa4: restoring twice with the same file keeps the second state at every moment") { restoreTwice (true); }
TEST ("qa4: restoring twice with another file keeps the second state at every moment") { restoreTwice (false); }

static void restoreThenFail (bool missingTake)
{
    const auto file = melodyFile (10.0, 0.0), broken = juce::File::createTempFile (".wav");
    broken.replaceWithText ("not audio");
    const auto good = projectWith (file, 2.0), lost = withFile (good, missingFile());
    for (const auto* state : { missingTake ? &lost : &good })
        for (int how = 0; how < 3; ++how)
            for (int gap : { 0, 30, 800 })
            {
                FakeHead head;
                Proc p;
                setup (p, head, 44100.0, 1, 2048);
                restore (p, *state);
                if (gap > 0) pump (gap);
                if (how < 2) p.loadAudioFile (how == 0 ? missingFile() : broken);
                else
                {
                    p.setTransferArmed (true); // the host never plays
                    pump (60);
                    p.setTransferArmed (false);
                }
                CHECK_MSG (sameTake (save (p), *state), "%s, how %d, gap %d: lost at once", state == &good ? "good" : "missing", how, gap);
                pump (900);
                CHECK_MSG (sameTake (save (p), *state), "%s, how %d, gap %d: lost later", state == &good ? "good" : "missing", how, gap);
            }
    file.deleteFile();
    broken.deleteFile();
}
TEST ("qa4: restore, then a failed load or an empty transfer, then save") { restoreThenFail (false); }
TEST ("qa4: restore a missing take, then a failed load or an empty transfer, then save") { restoreThenFail (true); }

TEST ("qa4: saved before loading at one rate, restored at another")
{
    const auto file = melodyFile (10.0, 0.0);
    const auto state = projectWith (file, 2.0, 44100.0, 44100 * 5);
    juce::MemoryBlock second;
    {
        FakeHead head;
        Proc p;
        setup (p, head, 96000.0, 1, 2048);
        restore (p, state);
        second = save (p);
        CHECK (sameTake (second, state));
    }
    FakeHead head;
    Proc p;
    setup (p, head, 48000.0, 1, 2048);
    restore (p, second);
    settle (p, 48000.0);
    const auto* t = p.getTake();
    if (t == nullptr) { CHECK (false); return; }
    CHECK_MSG (t->timelineStart == 48000 * 5 && p.getNotes().size() == t->analysis.notes.size() && p.getNotes()[0].pitchShift == 2.0, "take at %lld", (long long) t->timelineStart);
    CHECK_MSG (noteError (p.getNotes(), t->analysis.notes, 1.0) < 1500.0, "notes off by %.0f", noteError (p.getNotes(), t->analysis.notes, 1.0));
    CHECK (heardMatchesShown (p, head));
    file.deleteFile();
}

TEST ("qa4: settings changed while the take is missing are saved with it")
{
    const auto file = melodyFile (6.0, 0.0);
    const auto lost = withFile (projectWith (file, 2.0), missingFile());
    Proc p;
    restore (p, lost);
    p.setScale ({ cantor::Scale::Type::major, 7, 0xa51 });
    const auto again = save (p);
    CHECK (sameTake (again, lost));
    Proc q;
    restore (q, again);
    CHECK (q.getScale().type == cantor::Scale::Type::major && q.getScale().root == 7 && q.getScale().customMask == 0xa51);
    CHECK (sameTake (save (q), lost));
    file.deleteFile();
}

TEST ("qa4: what is shown and edited is what is saved after a missing take was restored over it")
{
    const auto file = melodyFile (6.0, 0.0);
    const auto lost = withFile (projectWith (file, 2.0), missingFile());
    FakeHead head;
    Proc p;
    setup (p, head, 44100.0, 1, 2048);
    p.loadAudioFile (file);
    CHECK (waitForTake (p));
    restore (p, lost);
    pump (300);
    // The restore replaces the shown take, so there is nothing left to edit (the fix for D2).
    CHECK_MSG (p.getTake() == nullptr && ! p.applyEdit ([] (cantor::NoteList& n) { return shiftAll (n, 4.0); }), "the old take is still shown and editable");
    pump (300);
    const auto saved = save (p);
    CHECK (sameTake (saved, lost));
    CHECK_MSG (p.getTake() == nullptr || stateFile (saved) == p.getTake()->file, "the editor shows and edits one take, the project saves another");
    file.deleteFile();
}

TEST ("qa4: a missing restored take survives a failed load and a rate change")
{
    const auto file = melodyFile (6.0, 0.0);
    const auto lost = withFile (projectWith (file, 2.0), missingFile());
    FakeHead head;
    Proc p;
    setup (p, head, 44100.0, 1, 2048);
    p.loadAudioFile (file);
    CHECK (waitForTake (p));
    restore (p, lost);
    pump (200);
    p.loadAudioFile (missingFile());
    pump (200);
    CHECK (sameTake (save (p), lost));
    setRate (p, 48000.0);
    settle (p, 48000.0);
    CHECK_MSG (sameTake (save (p), lost), "the failed load marked it as replaced, the rate change dropped it");
    file.deleteFile();
}

TEST ("qa4: a state without a take restored over a take")
{
    const auto file = melodyFile (6.0, 0.0);
    Proc blank;
    const auto empty = save (blank);
    for (bool loading : { false, true })
    {
        FakeHead head;
        Proc p;
        setup (p, head, 44100.0, 1, 2048);
        restore (p, projectWith (file, 2.0));
        if (! loading) pump (800);
        restore (p, empty);
        pump (800);
        CHECK_MSG (stateFile (save (p)) == juce::File(), "restored the empty state %s, the old take is still there", loading ? "during a load" : "over a shown take");
    }
    file.deleteFile();
}

TEST ("qa4: saving on another thread while takes are swapped")
{
    const auto file = melodyFile (4.0, 0.0);
    const auto state = projectWith (file, 2.0);
    int bad = 0, saves = 0;
    for (int i = 0; i < 60; ++i)
    {
        FakeHead head;
        Proc p;
        setup (p, head, 44100.0, 1, 2048);
        restore (p, state);
        std::atomic<bool> stop { false };
        std::atomic<int> threadBad { 0 }, threadSaves { 0 };
        std::thread saver ([&] { while (! stop) { threadBad += ! sameTake (save (p), state); ++threadSaves; } });
        for (int k = 0; k < 100 && p.getTake() == nullptr; ++k) pump (5);
        pump (20);
        stop = true;
        saver.join();
        bad += threadBad;
        saves += threadSaves;
    }
    CHECK_MSG (bad == 0, "%d of %d states were incomplete", bad, saves);
    file.deleteFile();
}

namespace
{
std::vector<float> tone (double hz, double seconds)
{
    return signals::voice (44100.0, seconds, [hz, seconds] (double t) { return t < 0.1 || t > seconds - 0.1 ? 0.0 : hz; });
}

/** Plays `src` from t0 with transfer armed and stops the host; does not wait for the take. */
void record (Proc& p, FakeHead& head, const std::vector<float>& src, juce::int64 t0)
{
    const Input in = [&] (int, juce::int64 t) { const auto i = t - t0; return i >= 0 && i < (juce::int64) src.size() ? src[(size_t) i] : 0.0f; };
    p.setTransferArmed (true);
    run (p, head, t0 - 512, 512, in, makeGen ("2048"), false);
    run (p, head, t0, (juce::int64) src.size(), in, makeGen ("2048"), true);
    run (p, head, t0 + (juce::int64) src.size(), 256, in, makeGen ("2048"), false);
}
}

TEST ("qa5: a load or restore right after a recording ends does not merge it into the next recording")
{
    const auto file = melodyFile (2.0, 0.0);
    const auto state = projectWith (file, 2.0);
    const auto x = tone (220.0, 1.0), y = tone (330.0, 1.5);
    int merged = 0, runs = 0, recordingLost = 0;
    for (int action = 0; action < 2; ++action)
        for (int d = 0; d <= 60; d += 4, ++runs)
        {
            FakeHead head;
            Proc p;
            setup (p, head, 44100.0, 1, 2048);
            record (p, head, x, 0);
            if (d > 0) pump (d);
            if (action == 0) p.loadAudioFile (file); else restore (p, state);
            settle (p, 44100.0);
            bool sawRecording = false;
            for (int i = 0; i < 20; ++i) { pump (20); sawRecording = sawRecording || (p.getTake() != nullptr && p.getTake()->audio.size() == x.size()); }
            recordingLost += ! sawRecording && p.getTake() != nullptr && p.getTake()->audio.size() != x.size() && action == 0 && d < 60;
            record (p, head, y, 500000);
            int waitedMs = 0; // generous: a loaded CI runner can take seconds to analyse
            for (; waitedMs < 20000 && (p.getTake() == nullptr || p.getTake()->timelineStart != 500000); waitedMs += 20) pump (20);
            rememberTake (p);
            const auto* t = p.getTake();
            const bool ok = t != nullptr && t->timelineStart == 500000 && t->audio.size() == y.size() && maxDiff (t->audio, y) < 1e-6f;
            if (! ok)
            {
                ++merged;
                std::printf ("    %s after %d ms: next take %zu samples (want %zu) at %lld after waiting %d ms; status \"%s\"\n", action == 0 ? "load" : "restore", d,
                             t != nullptr ? t->audio.size() : 0, y.size(), t != nullptr ? (long long) t->timelineStart : -1LL, waitedMs, p.getStatus().toRawUTF8());
            }
        }
    std::printf ("    %d runs; loads that made the just-finished recording vanish: %d\n", runs, recordingLost);
    CHECK_MSG (merged == 0, "%d of %d next recordings contain audio from the one before", merged, runs);
    file.deleteFile();
}

TEST ("qa5: a restore while recording")
{
    const auto file = melodyFile (2.0, 0.0);
    const auto state = projectWith (file, 2.0);
    const auto x = tone (220.0, 1.0);
    FakeHead head;
    Proc p;
    setup (p, head, 44100.0, 1, 2048);
    const Input in = [&] (int, juce::int64 t) { return t >= 0 && t < (juce::int64) x.size() ? x[(size_t) t] : 0.0f; };
    p.setTransferArmed (true);
    run (p, head, -512, 512, in, makeGen ("2048"), false);
    run (p, head, 0, 20000, in, makeGen ("2048"), true);
    restore (p, state);
    run (p, head, 20000, (juce::int64) x.size() - 20000, in, makeGen ("2048"), true);
    run (p, head, (juce::int64) x.size(), 256, in, makeGen ("2048"), false);
    settle (p, 44100.0);
    pump (500);
    rememberTake (p);
    const auto* t = p.getTake();
    std::printf ("    after the restore and the recording: %s shown, save holds %s\n",
                 t == nullptr ? "nothing" : (t->audio.size() == x.size() ? "the recording" : "the restored take"),
                 stateFile (save (p)) == stateFile (state) ? "the restored state" : "something else");
    CHECK_MSG (t != nullptr && (t->audio.size() == x.size() ? stateFile (save (p)) == t->file : sameTake (save (p), state)), "shown and saved differ");
    file.deleteFile();
}

TEST ("qa5: restore during a gesture, drag, undo")
{
    const auto file = melodyFile (4.0, 0.0), other = melodyFile (6.0, 3.0);
    const auto state = projectWith (other, 1.0);
    FakeHead head;
    Proc p;
    setup (p, head, 44100.0, 1, 2048);
    p.loadAudioFile (file);
    CHECK (waitForTake (p));
    rememberTake (p);
    CHECK (p.applyEdit ([] (cantor::NoteList& n) { return shiftAll (n, 4.0); }));
    std::unique_ptr<juce::AudioProcessorEditor> editor (p.createEditor());
    editor->setVisible (true);
    NoteEditor* roll = nullptr;
    for (auto* c : editor->getChildren())
        if (auto* r = dynamic_cast<NoteEditor*> (c)) roll = r;
    pump (200);
    if (roll == nullptr || p.getNotes().size() < 2) { CHECK (false); return; }
    const auto down = roll->noteBounds (p.getNotes()[1]).getCentre();
    const auto event = [&] (float dy)
    {
        const auto now = juce::Time::getCurrentTime();
        return juce::MouseEvent (juce::Desktop::getInstance().getMainMouseSource(), down.translated (0.0f, dy), juce::ModifierKeys::leftButtonModifier,
                                 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, roll, roll, now, down, now, 1, dy != 0.0f);
    };
    roll->mouseDown (event (0.0f));
    roll->mouseDrag (event (-40.0f));
    const auto stale = p.getNotes();
    restore (p, state);
    roll->mouseDrag (event (-50.0f)); // before the timer has run
    pump (60);
    roll->mouseDrag (event (-60.0f)); // nothing shown
    for (int i = 0; i < 300 && p.getTake() == nullptr; ++i) pump (20);
    rememberTake (p);
    roll->mouseDrag (event (-80.0f)); // restored take shown
    pump (300);
    CHECK_MSG (sameTake (save (p), state), "a drag begun before the restore changed the restored state");
    roll->mouseUp (event (-80.0f));
    // A slider gesture begun before the restore and continued after it.
    p.beginGesture();
    restore (p, state);
    for (int i = 0; i < 300 && p.getTake() == nullptr; ++i) pump (20);
    pump (200);
    auto n = p.getNotes();
    if (! n.empty()) n[0].modulationScale = 0.5;
    p.updateDuringGesture (n);
    // The gesture belongs to the take it began on: its changes are refused after the restore.
    CHECK_MSG (! p.undo() && sameTake (save (p), state), "a slider gesture begun before the restore changed the restored take");
    // Not reachable from the editor: notes of the old take handed in after the restore.
    p.updateDuringGesture (stale);
    pump (300);
    CHECK_MSG (sameTake (save (p), state), "notes of the old take accepted onto the restored take (no UI path known)");
    CHECK_MSG (! p.canUndo() && ! p.undo(), "undo reaches back before the restore");
    CHECK (heardMatchesShown (p, head));
    editor.reset();
    file.deleteFile();
    other.deleteFile();
}

TEST ("qa5: restore during a rate conversion")
{
    const auto file = melodyFile (30.0, 0.0), other = melodyFile (6.0, 3.0);
    const auto state = projectWith (other, 1.0);
    for (int gap : { 0, 20, 100, 400 })
    {
        FakeHead head;
        Proc p;
        setup (p, head, 44100.0, 1, 2048);
        p.loadAudioFile (file);
        CHECK (waitForTake (p));
        rememberTake (p);
        CHECK (p.applyEdit ([] (cantor::NoteList& n) { return shiftAll (n, 4.0); }));
        setRate (p, 48000.0);
        if (gap > 0) pump (gap);
        restore (p, state);
        for (int i = 0; i < 400 && (p.getTake() == nullptr || p.getTake()->sampleRate != 48000.0); ++i) pump (20);
        pump (1500);
        rememberTake (p);
        const auto* t = p.getTake();
        const bool isOther = t != nullptr && std::abs ((double) t->audio.size() - 6.0 * 48000.0) < 10.0;
        CHECK_MSG (isOther && t->sampleRate == 48000.0 && p.getNotes()[0].pitchShift == 1.0 && noteError (p.getNotes(), t->analysis.notes, 1.0) < 1500.0,
                   "gap %d: shown is not the restored take at 48 kHz", gap);
        CHECK_MSG (t != nullptr && stateFile (save (p)) == t->file && heardMatchesShown (p, head), "gap %d: saved or heard differ from shown", gap);
    }
    file.deleteFile();
    other.deleteFile();
}

TEST ("qa5: engine: a load or clear queued right after a recording ends")
{
    const auto file = melodyFile (2.0, 0.0);
    const auto x = tone (220.0, 1.0), y = tone (330.0, 1.5);
    for (int action = 0; action < 3; ++action)
    {
        TakeEngine e;
        e.prepare (44100.0);
        const auto waitResult = [&] { std::optional<TakeEngine::Result> r; for (int i = 0; i < 500 && ! r; ++i) { juce::Thread::sleep (10); r = e.popResult(); } return r; };
        e.beginCapture();
        CHECK (e.pushCapture (x.data(), (int) x.size()));
        juce::Thread::sleep (100); // the worker drains the capture
        e.finishCapture (0, 1);
        if (action == 0) e.loadFile (file, 0, std::nullopt, false, 2);
        if (action == 1) e.clear (2);
        auto r = waitResult();
        if (action == 0 && r && r->take->audio.size() == x.size())
        {
            const auto loaded = waitResult(); // the load is newer, so it follows the recording
            CHECK_MSG (loaded && loaded->take->audio.size() == (size_t) (2.0 * 44100.0), "the load queued after the recording was lost");
        }
        const char* names[] = { "load", "clear", "nothing" };
        std::printf ("    %s queued after the recording ended: result %s\n", names[action],
                     ! r ? "none" : (r->take->audio.size() == x.size() ? "the recording" : "the loaded file"));
        e.beginCapture();
        CHECK (e.pushCapture (y.data(), (int) y.size()));
        juce::Thread::sleep (100);
        e.finishCapture (500000, 3);
        r = waitResult();
        CHECK_MSG (r && r->take->audio.size() == y.size(), "%s: next recording has %zu samples, want %zu", names[action], r ? r->take->audio.size() : 0, y.size());
        if (r) r->take->file.deleteFile();
    }
    file.deleteFile();
}

TEST ("qa6: engine: every order of recording, load and restore")
{
    const auto file = melodyFile (2.0, 0.0);
    const auto x = tone (220.0, 1.0), y = tone (330.0, 1.5);
    const auto wavs = [] (size_t samples)
    {
        int n = 0;
        for (const auto& f : TakeEngine::takesFolder().findChildFiles (juce::File::findFiles, false, "*.wav"))
            n += std::abs ((double) f.getSize() - 4.0 * (double) samples) < 200.0;
        return n;
    };
    // 0: load then recording ends, 1: recording ends then restore, 2: recording, load, 3: recording, restore, load
    const char* names[] = { "load, then recording ends", "recording ends, restore", "recording ends, load", "recording ends, restore, load" };
    for (int order = 0; order < 4; ++order)
    {
        TakeEngine e;
        e.prepare (44100.0);
        std::vector<size_t> seen;
        const auto collect = [&] (int ms) { for (int i = 0; i < ms / 10; ++i) { juce::Thread::sleep (10); if (auto r = e.popResult()) seen.push_back (r->take->audio.size()); } };
        const int before = wavs (x.size());
        e.beginCapture();
        CHECK (e.pushCapture (x.data(), (int) x.size()));
        juce::Thread::sleep (100);
        if (order == 0) { e.loadFile (file, 0, std::nullopt, false, 1); e.finishCapture (0, 2); }
        else
        {
            e.finishCapture (0, 1);
            if (order == 1 || order == 3) e.clear (2);
            if (order >= 2) e.loadFile (file, 0, std::nullopt, false, 3);
        }
        collect (2500);
        juce::String got;
        for (auto n : seen) got << (n == x.size() ? "rec " : (n == 88200 ? "load " : juce::String ((int) n) + " "));
        std::printf ("    %-32s -> results: %s| recording files +%d\n", names[order], got.toRawUTF8(), wavs (x.size()) - before);
        const size_t want = order == 0 ? x.size() : (order == 1 ? 0 : 88200);
        CHECK_MSG (want == 0 ? seen.empty() : (! seen.empty() && seen.back() == want), "%s: wrong take last", names[order]);
        CHECK_MSG (order == 0 || order == 2 || std::count (seen.begin(), seen.end(), x.size()) == 0, "%s: a recording from before the restore was shown", names[order]);
        CHECK_MSG (wavs (x.size()) - before == 1, "%s: the recording was not kept on disk exactly once", names[order]);
        e.beginCapture();
        CHECK (e.pushCapture (y.data(), (int) y.size()));
        juce::Thread::sleep (100);
        e.finishCapture (500000, 9);
        seen.clear();
        collect (2500);
        CHECK_MSG (seen.size() == 1 && seen[0] == y.size(), "%s: next recording wrong (%zu results)", names[order], seen.size());
    }
    file.deleteFile();
}

TEST ("qa6: a gesture begun with nothing shown, continued after a take appears")
{
    const auto file = melodyFile (4.0, 0.0);
    FakeHead head;
    Proc p;
    setup (p, head, 44100.0, 1, 2048);
    p.beginGesture();
    p.loadAudioFile (file);
    CHECK (waitForTake (p));
    rememberTake (p);
    auto n = p.getNotes();
    n[0].modulationScale = 0.5;
    p.updateDuringGesture (n);
    const bool undone = p.undo();
    CHECK_MSG (! undone || ! p.getNotes().empty(), "undo leaves the take with no notes at all");
    file.deleteFile();
}

int main (int argc, char** argv)
{
    juce::ScopedJuceInitialiser_GUI juce;
    // A private folder: never the user's takes, nor those of shards running at the same time.
    const auto takes = juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("cantor_test_" + juce::Uuid().toString());
    TakeEngine::setTakesFolder (takes);
    takes.createDirectory();
    const bool sharded = argc == 4 && std::strcmp (argv[1], "--shard") == 0;
    const int shard = sharded ? std::atoi (argv[2]) : 0, shards = sharded ? std::atoi (argv[3]) : 1;
    const char* filter = argc > 1 && ! sharded ? argv[1] : nullptr;
    int run = 0, index = 0;
    for (auto& c : cantor_test::registry())
    {
        if (index++ % shards != shard || (filter && ! std::strstr (c.name, filter)))
            continue;
        const int before = cantor_test::failures();
        c.fn();
        std::printf ("%s %s\n", cantor_test::failures() == before ? "[ OK ]" : "[FAIL]", c.name);
        std::fflush (stdout);
        ++run;
    }
    takes.deleteRecursively();
    std::printf ("%d tests, %d failed checks\n", run, cantor_test::failures());
    return cantor_test::failures() == 0 && run > 0 ? 0 : 1;
}

// Hum-to-MIDI (BL-340): the plugin's export, read back with JUCE's MIDI reader.
TEST ("integration: MIDI export at host tempo and song position")
{
    const auto file = melodyFile (4.0, 0.0);
    const auto state = projectWith (file, 1.0, 44100.0, 44100 * 2); // take starts 2 s into the song, notes up 1 st
    FakeHead head;
    head.bpm = 90.0;
    head.numerator = 3;
    Proc p;
    setup (p, head, 44100.0, 1, 512);
    restore (p, state);
    settle (p, 44100.0);
    const auto* t = p.getTake();
    if (t == nullptr || p.getNotes().empty()) { CHECK (false); return; }
    run (p, head, 0, 2048, [] (int, juce::int64) { return 0.0f; }, { { 512 } }, false); // the host reports its tempo

    auto notes = p.getNotes();
    for (bool musical : { false, true })
    {
        const auto bytes = p.exportMidi (musical);
        juce::MidiFile midi;
        juce::MemoryInputStream stream (bytes.data(), bytes.size(), false);
        CHECK_MSG (midi.readFrom (stream), "musical %d: JUCE cannot read the file", (int) musical);
        juce::MidiMessageSequence tempo;
        midi.findAllTempoEvents (tempo);
        juce::MidiMessageSequence sig;
        midi.findAllTimeSigEvents (sig);
        int num = 0, den = 0;
        if (sig.getNumEvents() > 0) sig.getEventPointer (0)->message.getTimeSignatureInfo (num, den);
        CHECK_MSG (tempo.getNumEvents() == 1 && std::abs (60.0 / tempo.getEventPointer (0)->message.getTempoSecondsPerQuarterNote() - 90.0) < 0.01 && num == 3 && den == 4,
                   "musical %d: tempo/time signature wrong (%d/%d)", (int) musical, num, den);
        midi.convertTimestampTicksToSeconds();
        std::vector<double> ons;
        for (auto* e : *midi.getTrack (0))
            if (e->message.isNoteOn()) ons.push_back (e->message.getTimeStamp());
        CHECK_MSG (ons.size() == notes.size(), "musical %d: %zu notes in the file, %zu shown", (int) musical, ons.size(), notes.size());
        if (! musical && ! ons.empty())
            CHECK_MSG (std::abs (ons[0] - (2.0 + (double) notes[0].start / t->sampleRate)) < 0.002, "first note at %.3f s", ons[0]);
        if (musical)
            for (double on : ons)
                CHECK_MSG (std::abs (on / (60.0 / 90.0 / 4.0) - std::round (on / (60.0 / 90.0 / 4.0))) < 0.01, "musical note off the 1/16 grid at %.3f s", on);
    }

    // A muted note is left out.
    CHECK (p.applyEdit ([] (cantor::NoteList& n) { n[0].muted = true; return true; }));
    juce::MidiFile midi;
    const auto bytes = p.exportMidi (false);
    juce::MemoryInputStream stream (bytes.data(), bytes.size(), false);
    CHECK (midi.readFrom (stream));
    int ons = 0;
    for (auto* e : *midi.getTrack (0)) ons += e->message.isNoteOn();
    CHECK_MSG (ons == (int) notes.size() - 1, "%d notes after muting one of %zu", ons, notes.size());
    file.deleteFile();
}

// MIDI preview (BL-343): with Hear MIDI on, playback is the synth at the notes' pitches; off, the vocal again.
TEST ("integration: Hear MIDI plays the notes on the synth, then the vocal again")
{
    const auto file = melodyFile (4.0, 0.0);
    const auto state = projectWith (file, 1.0, 44100.0, 44100 * 2);
    FakeHead head;
    head.bpm = 120.0;
    Proc p;
    setup (p, head, 44100.0, 1, 512);
    restore (p, state);
    settle (p, 44100.0);
    const auto* t = p.getTake();
    if (t == nullptr || p.getNotes().size() < 3) { CHECK (false); return; }
    const auto notes = p.getNotes();
    auto pitchOf = [&] (const std::vector<float>& out, const cantor::Note& n)
    {
        const auto track = cantor::PitchDetector().analyse (out.data(), (int64_t) out.size(), 44100.0);
        return signals::medianMidi (track, (double) n.start / 44100.0 + 0.05, (double) n.end / 44100.0 - 0.05);
    };
    const juce::int64 from = t->timelineStart, len = 44100 * 2;
    auto silence = [] (int, juce::int64) { return 0.0f; };

    p.setMidiPreview (true, false);
    p.waitForMidiPreview (5000); // rendered on the preview thread
    const auto synth = run (p, head, from, len, silence, { { 512 } })[0];
    p.setMidiPreview (false, false);
    const auto vocal = run (p, head, from, len, silence, { { 512 } })[0];
    for (size_t k = 0; k < 3; ++k)
    {
        const double expected = std::round (notes[k].pitch());
        CHECK_MSG (std::abs (pitchOf (synth, notes[k]) - expected) < 0.1, "note %zu: synth at %.2f, expected %.0f", k, pitchOf (synth, notes[k]), expected);
        CHECK_MSG (std::abs (pitchOf (vocal, notes[k]) - notes[k].pitch()) < 0.1, "note %zu: vocal at %.2f after Hear MIDI off", k, pitchOf (vocal, notes[k]));
    }
    // The synth sounds different from the vocal render (it is not the vocal playing).
    CHECK (maxDiff (synth, vocal) > 0.05f);
    // Edits reach the preview: shift every note up 2 st.
    p.setMidiPreview (true, false);
    p.waitForMidiPreview (5000); // rendered on the preview thread
    CHECK (p.applyEdit ([] (cantor::NoteList& n) { return shiftAll (n, 3.0); }));
    p.updateMidiPreview();
    p.waitForMidiPreview (5000); // rendered on the preview thread
    const auto shifted = run (p, head, from, len, silence, { { 512 } })[0];
    CHECK_MSG (std::abs (pitchOf (shifted, notes[0]) - (std::round (notes[0].originalPitch) + 3.0)) < 0.1, "after the edit the synth plays %.2f", pitchOf (shifted, notes[0]));
    p.setMidiPreview (false, false);
    file.deleteFile();
}

// A recording that ended just before a restore or load (before the processor's timer ran) is
// older than them: the restored/loaded take is shown, not the recording (Windows CI race, Sprint 4).
TEST ("integration: restore or load right after a recording ends wins over the recording")
{
    const auto file = melodyFile (2.0, 0.0);
    const auto state = projectWith (file, 2.0);
    const auto x = tone (330.0, 1.0);
    for (int action = 0; action < 2; ++action)
    {
        FakeHead head;
        Proc p;
        setup (p, head, 44100.0, 1, 2048);
        record (p, head, x, 0); // ends here, no message-loop pass yet
        if (action == 0) restore (p, state); else p.loadAudioFile (file);
        settle (p, 44100.0);
        for (int i = 0; i < 25; ++i) pump (20);
        const auto* t = p.getTake();
        CHECK_MSG (t != nullptr && t->audio.size() != x.size() && ! p.getNotes().empty() && std::abs (p.getNotes()[0].originalPitch - 57.0) < 0.5,
                   "%s right after recording: shown take has %zu samples (recording %zu)", action == 0 ? "restore" : "load", t ? t->audio.size() : 0, x.size());
        rememberTake (p);
    }
    file.deleteFile();
}

// Bend range choice (BL-353): written as RPN 0 and used to scale the bends; saved with the project.
TEST ("integration: MIDI bend range 2 / 12 / 24 st in the file and the project")
{
    const auto file = melodyFile (3.0, 0.0);
    const auto state = projectWith (file, 1.0);
    FakeHead head;
    Proc p;
    setup (p, head, 44100.0, 1, 512);
    restore (p, state);
    settle (p, 44100.0);
    if (p.getTake() == nullptr) { CHECK (false); return; }

    struct Read { int range = -1; std::vector<int> bends; };
    auto read = [] (const std::vector<uint8_t>& bytes)
    {
        Read r;
        juce::MemoryInputStream in (bytes.data(), bytes.size(), false);
        juce::MidiFile mf;
        if (! mf.readFrom (in)) return r;
        const auto* track = mf.getTrack (0);
        bool rpnZero = false;
        for (const auto* e : *track)
        {
            const auto& m = e->message;
            if (m.isController() && m.getControllerNumber() == 101) rpnZero = m.getControllerValue() == 0;
            if (m.isController() && m.getControllerNumber() == 6 && rpnZero) r.range = m.getControllerValue();
            if (m.isPitchWheel()) r.bends.push_back (m.getPitchWheelValue() - 8192);
        }
        return r;
    };

    CHECK (p.getMidiBendRange() == 2);
    const auto two = read (p.exportMidi (false));
    p.setMidiBendRange (12);
    const auto twelve = read (p.exportMidi (false));
    p.setMidiBendRange (24);
    const auto twentyFour = read (p.exportMidi (false));
    CHECK_MSG (two.range == 2 && twelve.range == 12 && twentyFour.range == 24, "RPN ranges %d %d %d", two.range, twelve.range, twentyFour.range);
    // Same bend points, scaled by the range; bends past 2 st clip at 2 st but not at 12 st.
    CHECK (! two.bends.empty() && two.bends.size() == twelve.bends.size() && two.bends.size() == twentyFour.bends.size());
    int worst = 0, clippedAt2 = 0, clippedAt12 = 0;
    for (size_t i = 0; i < std::min (two.bends.size(), twelve.bends.size()); ++i)
    {
        const bool clipped = std::abs (two.bends[i]) >= 8191;
        clippedAt2 += clipped;
        clippedAt12 += std::abs (twelve.bends[i]) >= 8191;
        if (! clipped)
            worst = std::max (worst, std::abs (two.bends[i] - twelve.bends[i] * 6));
        else
            CHECK_MSG (std::abs (twelve.bends[i]) * 6 > 8191, "a clipped 2 st bend is not wider at 12 st");
    }
    CHECK_MSG (worst <= 6, "bend values do not scale with the range (worst %d)", worst);
    CHECK_MSG (clippedAt12 == 0, "%d bends clip at 12 st (%d at 2 st)", clippedAt12, clippedAt2);
    std::printf ("    %zu bend events; %d clip at 2 st, %d at 12 st\n", two.bends.size(), clippedAt2, clippedAt12);

    // Odd values snap to a supported range; the choice is saved and restored with the project.
    p.setMidiBendRange (5);
    CHECK (p.getMidiBendRange() == 2);
    p.setMidiBendRange (12);
    const auto saved = save (p);
    Proc q;
    FakeHead qhead;
    setup (q, qhead, 44100.0, 1, 512);
    restore (q, saved);
    settle (q, 44100.0);
    CHECK (q.getMidiBendRange() == 12);
    restore (q, state); // an older project without the setting: 2 st
    CHECK (q.getMidiBendRange() == 2);
    rememberTake (p);
    file.deleteFile();
}

TEST ("integration: Hum-to-Bass export is octaves lower, has no bends, and is saved with the project (BL-348)")
{
    const auto file = melodyFile (3.0, 0.0);
    const auto state = projectWith (file, 1.0);
    FakeHead head;
    Proc p;
    setup (p, head, 44100.0, 1, 512);
    restore (p, state);
    settle (p, 44100.0);
    if (p.getTake() == nullptr) { CHECK (false); return; }

    auto notesOf = [] (const std::vector<uint8_t>& bytes, int& bends)
    {
        std::vector<int> keys;
        bends = 0;
        juce::MemoryInputStream in (bytes.data(), bytes.size(), false);
        juce::MidiFile mf;
        if (! mf.readFrom (in)) return keys;
        for (const auto* e : *mf.getTrack (0))
        {
            if (e->message.isNoteOn()) keys.push_back (e->message.getNoteNumber());
            if (e->message.isPitchWheel()) ++bends;
        }
        return keys;
    };

    CHECK (p.getMidiInstrument() == cantor::MidiInstrument::asSung);
    int sungBends = 0, bassBends = 0;
    const auto sung = notesOf (p.exportMidi (false), sungBends);
    p.setMidiInstrument (cantor::MidiInstrument::bass);
    const auto bass = notesOf (p.exportMidi (false), bassBends);
    CHECK_MSG (! sung.empty() && bass.size() <= sung.size() && ! bass.empty(), "%zu sung, %zu bass notes", sung.size(), bass.size());
    CHECK_MSG (sungBends > 0 && bassBends == 0, "bends: %d sung, %d bass", sungBends, bassBends);
    for (int k : bass)
        CHECK_MSG (k >= 28 && k <= 55, "bass key %d outside E1-G3", k);
    if (bass.size() == sung.size())
        for (size_t i = 0; i < bass.size(); ++i)
            CHECK_MSG ((sung[i] - bass[i]) % 12 == 0 && sung[i] > bass[i], "note %zu: %d -> %d is not octaves down", i, sung[i], bass[i]);
    std::printf ("    sung keys %d..%d, bass keys %d..%d\n", sung.empty() ? 0 : *std::min_element (sung.begin(), sung.end()),
                 sung.empty() ? 0 : *std::max_element (sung.begin(), sung.end()), bass.empty() ? 0 : *std::min_element (bass.begin(), bass.end()),
                 bass.empty() ? 0 : *std::max_element (bass.begin(), bass.end()));

    // Saved and restored; older projects read as "as sung".
    const auto saved = save (p);
    Proc q;
    FakeHead qhead;
    setup (q, qhead, 44100.0, 1, 512);
    restore (q, saved);
    settle (q, 44100.0);
    CHECK (q.getMidiInstrument() == cantor::MidiInstrument::bass);
    restore (q, state);
    CHECK (q.getMidiInstrument() == cantor::MidiInstrument::asSung);
    p.setMidiInstrument (cantor::MidiInstrument::asSung);
    rememberTake (p);
    file.deleteFile();
}

TEST ("integration: Whistle source analyses the take again, is saved with the project, and loads whistled takes right (BL-358)")
{
    // A whistled tune C6 D6 E6 G6 (above the voice range): nearly a sine, a little breath.
    std::vector<float> x ((size_t) (2.4 * 44100.0), 0.0f);
    const double keys[] = { 84, 86, 88, 91 };
    double phase = 0.0;
    juce::Random breath (358);
    for (size_t i = 0; i < x.size(); ++i)
    {
        const double t = (double) i / 44100.0;
        const int k = (int) ((t - 0.2) / 0.5);
        const double local = t - 0.2 - 0.5 * k;
        if (t < 0.2 || k > 3 || local > 0.4) { x[i] = 0.002f * (breath.nextFloat() * 2.0f - 1.0f); continue; }
        phase += 2.0 * M_PI * 440.0 * std::exp2 ((keys[k] - 69.0) / 12.0) / 44100.0;
        x[i] = (float) (0.3 * std::min ({ 1.0, local / 0.02, (0.4 - local) / 0.02 }) * std::sin (phase));
    }
    auto file = juce::File::createTempFile (".wav");
    {
        juce::WavAudioFormat wav;
        std::unique_ptr<juce::AudioFormatWriter> w (wav.createWriterFor (file.createOutputStream().release(), 44100.0, 1, 24, {}, 0));
        const float* ch[] = { x.data() };
        w->writeFromFloatArrays (ch, 1, (int) x.size());
    }
    auto matches = [&] (const cantor::NoteList& notes)
    {
        if (notes.size() != 4) return false;
        for (size_t i = 0; i < 4; ++i)
            if (std::abs (notes[i].pitch() - keys[i]) > 0.3) return false;
        return true;
    };

    FakeHead head;
    Proc p;
    setup (p, head, 44100.0, 1, 512);
    p.loadAudioFile (file);
    CHECK (waitForTake (p));
    settle (p, 44100.0);
    if (p.getTake() == nullptr) { CHECK (false); return; }
    CHECK (p.getSoundSource() == cantor::SoundSource::voice);
    const auto voiceId = p.getTake()->id;
    const auto voiceFile = p.getTake()->file;
    const auto voiceSerial = p.getTakeSerial();
    CHECK_MSG (! matches (p.getNotes()), "the voice range found the whistled tune");

    p.setSoundSource (cantor::SoundSource::whistle);
    for (int i = 0; i < 300 && p.getTakeSerial() == voiceSerial; ++i) pump (20);
    settle (p, 44100.0);
    CHECK_MSG (p.getTakeSerial() != voiceSerial && p.getTake() != nullptr, "the take was not analysed again");
    if (const auto t = p.getTake())
        CHECK_MSG (t->id == voiceId && t->file == voiceFile, "the take is not the same take: id %d file %d",
                   (int) (t->id == voiceId), (int) (t->file == voiceFile));
    else
        CHECK_MSG (false, "no take after switching to Whistle");
    CHECK_MSG (matches (p.getNotes()), "%zu notes after switching to Whistle", p.getNotes().size());
    CHECK (! p.undo()); // the old notes belong to the old pitch track

    // Saved and restored with the project, notes and all; the restored take is analysed with the whistle range.
    auto edited = p.getNotes();
    const auto saved = save (p);
    Proc q;
    FakeHead qhead;
    setup (q, qhead, 44100.0, 1, 512);
    restore (q, saved);
    settle (q, 44100.0);
    CHECK (q.getSoundSource() == cantor::SoundSource::whistle);
    CHECK (q.getTake() != nullptr && matches (q.getNotes()) && q.getNotes().size() == edited.size());
    if (q.getTake() != nullptr)
    {
        size_t voiced = 0;
        for (size_t i = 0; i < q.getTake()->analysis.track.frames.size(); ++i) voiced += q.getTake()->analysis.track.isVoiced (i) && q.getTake()->analysis.track.midi (i) > 80.0;
        CHECK_MSG (voiced > 200, "restored take's pitch track has %zu frames above G#5", voiced);
    }
    const auto sung = melodyFile (2.0, 0.0);
    auto older = projectWith (sung, 1.0); // a project from before the setting existed is a voice project
    {
        auto xml = juce::AudioProcessor::getXmlFromBinary (older.getData(), (int) older.getSize());
        CHECK (xml != nullptr && ! xml->hasAttribute ("soundSource") == false);
        if (xml != nullptr) { xml->removeAttribute ("soundSource"); juce::AudioProcessor::copyXmlToBinary (*xml, older); }
    }
    restore (q, older);
    settle (q, 44100.0);
    CHECK (q.getSoundSource() == cantor::SoundSource::voice);
    CHECK (q.getTake() != nullptr && q.getNotes().size() == 3);
    rememberTake (p);
    file.deleteFile();
    sung.deleteFile();
}

TEST ("integration: Export Audio writes the edited take exactly as playback renders it (BL-047)")
{
    const auto file = melodyFile (3.0, 0.0);
    FakeHead head;
    Proc p;
    setup (p, head, 44100.0, 1, 512);
    p.loadAudioFile (file);
    CHECK (waitForTake (p));
    settle (p, 44100.0);
    CHECK (p.applyEdit ([] (cantor::NoteList& n) { if (n.size() < 2) return false; n[0].pitchShift = 2.0; n[1].muted = true; return true; }));
    CHECK (heardMatchesShown (p, head));

    auto readWav = [] (const juce::File& f, int& bits, double& rate)
    {
        std::vector<float> x;
        juce::WavAudioFormat wav;
        auto in = f.createInputStream();
        if (in == nullptr) return x; // missing file (a failed export): JUCE's reader would dereference a null stream
        std::unique_ptr<juce::AudioFormatReader> r (wav.createReaderFor (in.release(), true));
        if (r == nullptr) return x;
        bits = (int) r->bitsPerSample;
        rate = r->sampleRate;
        juce::AudioBuffer<float> b ((int) r->numChannels, (int) r->lengthInSamples);
        r->read (&b, 0, (int) r->lengthInSamples, 0, true, true);
        x.assign (b.getReadPointer (0), b.getReadPointer (0) + b.getNumSamples());
        return x;
    };

    const auto out = juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("cantor export test").getChildFile ("vocal.wav");
    out.deleteFile();
    juce::String error = "pending";
    p.exportAudio (out, [&] (const juce::String& e) { error = e; });
    CHECK (p.isExportingAudio() || error != "pending");
    for (int i = 0; i < 500 && error == "pending"; ++i) pump (20);
    CHECK_MSG (error.isEmpty(), "export: %s", error.toRawUTF8());
    CHECK (! p.isExportingAudio());

    int bits = 0;
    double rate = 0.0;
    const auto x = readWav (out, bits, rate);
    const auto* t = p.getTake();
    if (t == nullptr) { CHECK (false); return; }
    const auto want = cantor::render (t->audio.data(), (int64_t) t->audio.size(), t->analysis.track, t->analysis.marks, p.getNotes());
    CHECK_MSG (x.size() == want.size() && bits == 24 && rate == 44100.0, "%zu samples (want %zu), %d bit, %.0f Hz", x.size(), want.size(), bits, rate);
    float worst = 0.0f;
    for (size_t i = 0; i < std::min (x.size(), want.size()); ++i) worst = std::max (worst, std::abs (x[i] - want[i]));
    CHECK_MSG (worst < 1.5f / 8388608.0f, "export differs from the render by %g", (double) worst);
    // The edits are in it: not the unedited take.
    float diff = 0.0f;
    for (size_t i = 0; i < std::min (x.size(), t->audio.size()); ++i) diff = std::max (diff, std::abs (x[i] - t->audio[i]));
    CHECK (diff > 0.05f);

    // Overwrite works and leaves no temp files; an unwritable destination reports an error and writes nothing.
    error = "pending";
    p.exportAudio (out, [&] (const juce::String& e) { error = e; });
    for (int i = 0; i < 500 && error == "pending"; ++i) pump (20);
    CHECK (error.isEmpty() && out.getParentDirectory().getNumberOfChildFiles (juce::File::findFiles) == 1);
    const auto bad = out.getParentDirectory().getChildFile ("not a folder.txt");
    bad.replaceWithText ("x");
    error = "pending";
    p.exportAudio (bad.getChildFile ("vocal.wav"), [&] (const juce::String& e) { error = e; });
    for (int i = 0; i < 500 && error == "pending"; ++i) pump (20);
    CHECK_MSG (error.isNotEmpty() && error != "pending", "no error for an unwritable destination");

    // A take louder than full scale after editing is written as 32-bit float, not clipped.
    auto loud = *t;
    for (auto& v : loud.audio) v *= 3.0f;
    const auto loudFile = out.getSiblingFile ("loud.wav");
    CHECK (CantorAudioProcessor::writeRenderedTake (loud, p.getNotes(), loudFile).isEmpty());
    const auto y = readWav (loudFile, bits, rate);
    float peak = 0.0f;
    for (float v : y) peak = std::max (peak, std::abs (v));
    CHECK_MSG (bits == 32 && peak > 1.5f, "loud export: %d bit, peak %.2f", bits, (double) peak);

    out.getParentDirectory().deleteRecursively();
    rememberTake (p);
    file.deleteFile();
}
