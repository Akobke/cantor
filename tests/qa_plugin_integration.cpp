// QA: headless integration test of CantorAudioProcessor (transfer -> analyse -> render ->
// playback, edit/undo/redo, state round trip) driven by a fake AudioPlayHead.
// Built as a JUCE console app from the plugin sources (see CMakeLists.txt, qa section).
//
//   qa_plugin_integration            run everything
//   qa_plugin_integration <substr>   run matching tests
//   qa_plugin_integration --shard <i> <n>   run every n-th test from i (ctest runs all shards)

#include <JuceHeader.h>

#include "PluginProcessor.h"
#include "cantor/PitchDetector.h"

#include "Signals.h"
#include "TestHarness.h"

#include <atomic>
#include <cstdlib>
#include <new>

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

    juce::Optional<PositionInfo> getPosition() const override
    {
        PositionInfo info;
        info.setIsPlaying (playing);
        info.setTimeInSamples (pos);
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

/** Pumps the message loop and replays the take region until playback equals `expected`. */
bool waitForPlayback (Proc& p, FakeHead& head, juce::int64 t0, const std::vector<float>& expected, int timeoutMs = 15000)
{
    const Input silence = [] (int, juce::int64) { return 0.0f; };
    for (int waited = 0; waited < timeoutMs; waited += 30)
    {
        pump (30);
        const auto out = run (p, head, t0, (juce::int64) expected.size(), silence, makeGen ("2048"));
        bool ok = true;
        for (const auto& ch : out)
            ok = ok && maxDiff (ch, expected) < 1e-6f;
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
            inside = std::max (inside, maxDiff (out[(size_t) ch], identity, (size_t) pre, 0, (size_t) len));
        }
        CHECK_MSG (outside == 0.0f, "%s: pass-through outside take differs by %g", tag.toRawUTF8(), outside);
        CHECK_MSG (inside < 1e-6f, "%s: in-take playback differs from render by %g", tag.toRawUTF8(), inside);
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
            CHECK_MSG (signals::snrDb (edited, out[0]) > 30.0, "%s: restore-before-prepare output vs original edited render SNR %.1f dB",
                       tag.toRawUTF8(), signals::snrDb (edited, out[0]));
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
    pump (500);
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

int main (int argc, char** argv)
{
    juce::ScopedJuceInitialiser_GUI juce;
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
    for (auto& f : createdTakes)
        f.deleteFile();
    std::printf ("%d tests, %d failed checks\n", run, cantor_test::failures());
    return cantor_test::failures() == 0 && run > 0 ? 0 : 1;
}
