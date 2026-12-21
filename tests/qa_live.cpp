// QA, Sprint 5: live pitch while Transfer records (BL-344) and MIDI bend range (BL-353).
// Core LivePitchTracker measured directly; plugin capture, live view and bend range driven through
// CantorAudioProcessor / the editor with a fake play head.
//
//   qa_live                    run the guards (must pass)
//   qa_live defect             run the defect reproductions (fail until fixed; CTest: qa_live_defects, disabled)
//   qa_live <substr>           run matching tests
//   qa_live --compare <wav>... live vs offline on audio files (manual; never commit the audio)

#include <JuceHeader.h>

#include "NoteEditor.h"
#include "PluginEditor.h"
#include "PluginProcessor.h"
#include "cantor/LivePitch.h"
#include "cantor/MidiExport.h"
#include "cantor/Resynth.h"

#include "Signals.h"
#include "TestHarness.h"

#include <atomic>
#include <chrono>
#include <cstring>
#include <new>
#include <thread>
#if defined(__APPLE__)
 #include <malloc/malloc.h>
#endif
#ifndef M_PI
 #define M_PI 3.14159265358979323846
#endif

using namespace cantor;

// ---- allocation probe for the audio thread ---------------------------------------------
namespace
{
thread_local bool inAudio = false;
std::atomic<int> audioAllocs { 0 };
}
void* operator new (std::size_t n)
{
    if (inAudio) audioAllocs.fetch_add (1);
    if (void* p = std::malloc (n ? n : 1)) return p;
    throw std::bad_alloc();
}
void* operator new[] (std::size_t n) { return operator new (n); }
void operator delete (void* p) noexcept { std::free (p); }
void operator delete[] (void* p) noexcept { std::free (p); }
void operator delete (void* p, std::size_t) noexcept { std::free (p); }
void operator delete[] (void* p, std::size_t) noexcept { std::free (p); }

namespace
{
double hzOf (double midi) { return 440.0 * std::exp2 ((midi - 69.0) / 12.0); }
double midiOf (double hz) { return 69.0 + 12.0 * std::log2 (hz / 440.0); }
double ms (std::chrono::steady_clock::time_point t0) { return std::chrono::duration<double, std::milli> (std::chrono::steady_clock::now() - t0).count(); }

/** Sung voice: `f0(t)` in Hz (<= 0 silent), level 0.3, 5 ms fades at voiced edges. */
std::vector<float> voiceOf (double sr, double seconds, const std::function<double (double)>& f0)
{
    auto v = signals::voice (sr, seconds, f0);
    for (auto& s : v) s *= 0.6f;
    return v;
}

/** The value of frame `k` as currently shown: final, provisional, or nullopt when not out yet. */
std::optional<float> frameNow (const LivePitchTracker& t, int64_t k)
{
    const auto& f = t.finalFrames();
    if (k < (int64_t) f.size()) return f[(size_t) k];
    const auto p = t.provisionalFrames();
    const auto i = k - (int64_t) f.size();
    if (i < (int64_t) p.size()) return p[(size_t) i];
    return std::nullopt;
}

struct StepLatency { double firstProvisional = -1, firstFinal = -1, frameProvisional = -1, frameFinal = -1; bool revised = false, wrongFinal = false; };

/** 220 Hz, then 330 Hz from `step` s. Measures (in seconds after the step / after the frame centre):
    when any frame first shows the new pitch provisionally and finally, and when the frame centred
    30 ms after the step gets its first and its final value. Checks final frames are never revised. */
StepLatency measureStep (double sr, int block, double step = 1.0)
{
    const auto x = voiceOf (sr, step + 0.8, [step] (double t) { return t < 0.1 ? 0.0 : (t < step ? 220.0 : 330.0); });
    LivePitchTracker t (sr);
    const int hop = t.getHop();
    const double target = midiOf (330.0);
    const int64_t stepSample = (int64_t) (step * sr);
    const int64_t probe = (int64_t) std::ceil ((step + 0.03) * sr / hop);
    StepLatency r;
    std::vector<float> seenFinals;
    for (size_t i = 0; i < x.size(); i += (size_t) block)
    {
        const int n = (int) std::min<size_t> ((size_t) block, x.size() - i);
        t.push (x.data() + i, n);
        const double now = (double) (i + (size_t) n) / sr;
        const auto& f = t.finalFrames();
        if (! std::equal (seenFinals.begin(), seenFinals.end(), f.begin())) r.revised = true;
        seenFinals.assign (f.begin(), f.end());
        // any frame at/after the step showing the new pitch
        const auto p = t.provisionalFrames();
        if (r.firstProvisional < 0)
            for (size_t k = 0; k < p.size(); ++k)
                if ((int64_t) (f.size() + k) * hop >= stepSample && std::abs (p[k] - target) < 0.3) { r.firstProvisional = now - step; break; }
        if (r.firstFinal < 0)
            for (size_t k = (size_t) std::max<int64_t> (0, stepSample / hop); k < f.size(); ++k)
                if (std::abs (f[k] - target) < 0.3) { r.firstFinal = now - step; if (r.firstProvisional < 0) r.firstProvisional = r.firstFinal; break; }
        const double centre = (double) (probe * hop) / sr;
        if (r.frameProvisional < 0 && frameNow (t, probe)) r.frameProvisional = now - centre;
        if (r.frameFinal < 0 && probe < (int64_t) f.size()) { r.frameFinal = now - centre; r.wrongFinal = std::abs (f[(size_t) probe] - target) > 0.3; }
    }
    return r;
}

std::vector<float> stream (const std::vector<float>& x, double sr, const std::vector<int>& blocks, std::vector<LivePitchTracker::Note>* notes = nullptr)
{
    LivePitchTracker t (sr);
    size_t b = 0;
    for (size_t i = 0; i < x.size();)
    {
        const int n = (int) std::min<size_t> ((size_t) blocks[b++ % blocks.size()], x.size() - i);
        t.push (x.data() + i, n);
        i += (size_t) n;
    }
    if (notes) *notes = t.notes();
    return t.finalFrames();
}

/** A sung phrase: notes with vibrato, slides, rests and a breath, ~`seconds` long. */
std::vector<float> phrase (double sr, double seconds, unsigned seed = 1)
{
    std::mt19937 rng (seed);
    std::uniform_int_distribution<int> key (52, 72);
    struct Seg { double a, b, m0, m1; };
    std::vector<Seg> segs;
    for (double t = 0.2; t < seconds - 0.6;)
    {
        const double len = 0.25 + 0.1 * (rng() % 6), m = key (rng);
        segs.push_back ({ t, t + len, m, (rng() % 4 == 0) ? m + 2 : m });
        t += len + ((rng() % 3 == 0) ? 0.15 : 0.0);
    }
    auto x = voiceOf (sr, seconds, [&] (double t)
    {
        for (auto& s : segs)
            if (t >= s.a && t < s.b)
            {
                const double u = (t - s.a) / (s.b - s.a);
                return hzOf (s.m0 + (s.m1 - s.m0) * std::min (1.0, u * 3) + 0.25 * std::sin (2 * M_PI * 5.5 * t));
            }
        return 0.0;
    });
    const auto noise = signals::noise (sr, seconds, 0.003f, seed);
    for (size_t i = 0; i < x.size(); ++i) x[i] += noise[i];
    return x;
}

struct Agreement { double both = 0, close = 0, offOnly = 0, liveOnly = 0; size_t liveNotes = 0, offNotes = 0; };
Agreement agree (const std::vector<float>& x, double sr, const std::vector<int>& blocks)
{
    const auto an = analyse (x.data(), (int64_t) x.size(), sr);
    std::vector<LivePitchTracker::Note> ln;
    const auto fin = stream (x, sr, blocks, &ln);
    size_t both = 0, close = 0, off = 0, liv = 0;
    const size_t n = std::min (fin.size(), an.track.frames.size());
    for (size_t i = 0; i < n; ++i)
    {
        const bool v0 = an.track.isVoiced (i), v1 = fin[i] > 0.0f;
        if (v0 && v1) { ++both; close += std::abs (an.track.midi (i) - fin[i]) < 0.1; }
        else if (v0) ++off;
        else if (v1) ++liv;
    }
    const double voiced = (double) std::max<size_t> (1, both + off);
    return { 100.0 * both / voiced, 100.0 * close / std::max<size_t> (1, both), 100.0 * off / voiced, 100.0 * liv / voiced, ln.size(), an.notes.size() };
}
} // namespace

// =========================================================================================
// Core: LivePitchTracker
// =========================================================================================
TEST ("latency: pitch step 220 -> 330 Hz at 44.1/48/96 kHz, host block sizes 32..4096")
{
    for (double sr : { 44100.0, 48000.0, 96000.0 })
    {
        LivePitchTracker t (sr);
        std::printf ("    %.0f Hz: hop %d, claimed provisional %.1f ms, final %.1f ms\n", sr, t.getHop(), 1000 * t.provisionalLatencySeconds(), 1000 * t.finalLatencySeconds());
        double worstP = 0, worstF = 0, worstFrameP = 0, worstFrameF = 0;
        for (int block : { 32, 64, 128, 256, 441, 512, 1024, 2048, 4096 })
        {
            const auto r = measureStep (sr, block);
            const double blockS = block / sr;
            std::printf ("      block %4d: new pitch shown +%5.1f ms (final +%5.1f ms); frame 30 ms after the step: first value +%5.1f ms, final +%5.1f ms after its centre%s%s\n",
                         block, 1000 * r.firstProvisional, 1000 * r.firstFinal, 1000 * r.frameProvisional, 1000 * r.frameFinal, r.revised ? "  REVISED FINALS" : "", r.wrongFinal ? "  WRONG FINAL" : "");
            CHECK_MSG (! r.revised && ! r.wrongFinal && r.firstProvisional >= 0 && r.firstFinal >= 0, "%.0f Hz block %d: revised %d wrong %d", sr, block, (int) r.revised, (int) r.wrongFinal);
            // A frame can only appear when its window is complete and the block that completes it arrives.
            CHECK_MSG (r.frameProvisional <= t.provisionalLatencySeconds() + blockS + 1e-9, "%.0f Hz block %d: first value %.1f ms > claim + block", sr, block, 1000 * r.frameProvisional);
            CHECK_MSG (r.frameFinal <= t.finalLatencySeconds() + blockS + 1e-9, "%.0f Hz block %d: final %.1f ms > claim + block", sr, block, 1000 * r.frameFinal);
            if (block <= 512)
            {
                worstP = std::max (worstP, r.firstProvisional); worstF = std::max (worstF, r.firstFinal);
                worstFrameP = std::max (worstFrameP, r.frameProvisional); worstFrameF = std::max (worstFrameF, r.frameFinal);
            }
        }
        CHECK_MSG (worstFrameP < 0.04 && worstFrameF < 0.15 && worstP < 0.08 && worstF < 0.2, "%.0f Hz (blocks <= 512): frame %.1f / %.1f ms, step shown %.1f / %.1f ms",
                   sr, 1000 * worstFrameP, 1000 * worstFrameF, 1000 * worstP, 1000 * worstF);
    }
}

TEST ("block independence: finals and notes bit-identical for 1, 32, 4096 and random blocks at 44.1/48/96 kHz")
{
    for (double sr : { 44100.0, 48000.0, 96000.0 })
    {
        const auto x = phrase (sr, 6.0, 7);
        std::vector<LivePitchTracker::Note> n0, n1;
        std::vector<int> random;
        std::mt19937 rng (3);
        for (int k = 0; k < 997; ++k) random.push_back (1 + (int) (rng() % 5000));
        const auto ref = stream (x, sr, { 4096 }, &n0);
        for (const auto& blocks : std::vector<std::vector<int>> { { 1 }, { 32 }, { 441 }, random, { (int) x.size() } })
        {
            const auto f = stream (x, sr, blocks, &n1);
            bool sameNotes = n0.size() == n1.size();
            for (size_t k = 0; sameNotes && k < n0.size(); ++k)
                sameNotes = n0[k].startFrame == n1[k].startFrame && n0[k].endFrame == n1[k].endFrame && n0[k].midi == n1[k].midi && n0[k].open == n1[k].open;
            CHECK_MSG (f == ref && sameNotes, "%.0f Hz blocks[0]=%d: %zu vs %zu finals, notes same %d", sr, blocks[0], f.size(), ref.size(), (int) sameNotes);
        }
    }
}

TEST ("agreement with offline on synthetic phrases (noise, vibrato, slides) at 44.1/48/96 kHz")
{
    for (double sr : { 44100.0, 48000.0, 96000.0 })
        for (unsigned seed : { 1u, 2u, 3u })
        {
            const auto a = agree (phrase (sr, 8.0, seed), sr, { 256, 1024, 33 });
            std::printf ("    %.0f Hz seed %u: voiced both %.1f%%, offline-only %.1f%%, live-only %.1f%%, within 0.1 st %.1f%%, notes %zu live / %zu offline\n",
                         sr, seed, a.both, a.offOnly, a.liveOnly, a.close, a.liveNotes, a.offNotes);
            CHECK_MSG (a.both > 95 && a.close > 97 && a.liveOnly < 5, "%.0f Hz seed %u", sr, seed);
        }
}

TEST ("notes: open note shown while singing, closed after; nothing for silence / noise; reset")
{
    const double sr = 44100.0;
    const auto x = voiceOf (sr, 2.0, [] (double t) { return t > 0.2 && t < 1.2 ? 261.63 : 0.0; });
    LivePitchTracker t (sr);
    t.push (x.data(), (int) (0.8 * sr));
    auto n = t.notes();
    CHECK_MSG (! n.empty() && n.back().open && std::abs (n.back().midi - 60.0) < 0.2, "while singing: %zu notes, open %d", n.size(), n.empty() ? 0 : (int) n.back().open);
    t.push (x.data() + (size_t) (0.8 * sr), (int) (x.size() - (size_t) (0.8 * sr)));
    n = t.notes();
    CHECK_MSG (n.size() == 1 && ! n[0].open && std::abs (n[0].startFrame * t.getHop() / sr - 0.2) < 0.03 && std::abs (n[0].endFrame * t.getHop() / sr - 1.2) < 0.05,
               "after: %zu notes", n.size());
    LivePitchTracker s (sr);
    const std::vector<float> zero ((size_t) sr * 2, 0.0f);
    s.push (zero.data(), (int) zero.size());
    const auto noise = signals::noise (sr, 2.0, 0.1f);
    s.push (noise.data(), (int) noise.size());
    CHECK_MSG (s.notes().empty(), "%zu notes in silence + noise", s.notes().size());
    t.reset();
    CHECK (t.finalFrames().empty() && t.notes().empty() && t.samplesPushed() == 0);
    t.push (x.data(), (int) x.size());
    CHECK (t.notes().size() == 1);
    // degenerate input: denormals, NaN-free huge values, empty pushes
    LivePitchTracker d (sr);
    d.push (nullptr, 0);
    std::vector<float> weird ((size_t) sr, 1e-38f);
    d.push (weird.data(), (int) weird.size());
    std::fill (weird.begin(), weird.end(), 8.0f);
    d.push (weird.data(), (int) weird.size());
    bool finite = true;
    for (float v : d.finalFrames()) finite = finite && std::isfinite (v);
    CHECK (finite);
}

TEST ("speed and state: 10 min stream, realtime factor, bounded working state")
{
    const double sr = 44100.0;
    const auto x = phrase (sr, 60.0, 5);
    LivePitchTracker t (sr);
    const auto t0 = std::chrono::steady_clock::now();
    for (int rep = 0; rep < 10; ++rep)
        for (size_t i = 0; i < x.size(); i += 661) t.push (x.data() + i, (int) std::min<size_t> (661, x.size() - i));
    const double took = ms (t0);
    std::printf ("    10 min in %.0f ms: %.0fx realtime; %zu final frames, %zu provisional, %zu notes\n", took, 600000.0 / took, t.finalFrames().size(),
                 t.provisionalFrames().size(), t.notes().size());
    // Live use needs > 1x; 10x leaves room for a loaded CI runner (CI measured 50x, a desktop 110-190x).
    CHECK_MSG (600000.0 / took > 10.0 && t.provisionalFrames().size() < 50, "%.0fx realtime, %zu provisional", 600000.0 / took, t.provisionalFrames().size());
}

// =========================================================================================
// Plugin: capture, live view, editor
// =========================================================================================
namespace
{
struct Head : juce::AudioPlayHead
{
    bool playing = false;
    int64_t pos = 0;
    juce::Optional<PositionInfo> getPosition() const override
    {
        PositionInfo info;
        info.setIsPlaying (playing);
        info.setTimeInSamples (pos);
        info.setBpm (120.0);
        return info;
    }
};

void pump (int msec) { juce::MessageManager::getInstance()->runDispatchLoopUntil (msec); }

juce::File scratch()
{
    static const auto d = juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("cantor_qa_live_" + juce::Uuid().toString());
    d.createDirectory();
    return d;
}

juce::File wavOf (const std::vector<float>& x, double sr, const juce::String& name)
{
    auto file = scratch().getChildFile (name);
    file.deleteFile();
    juce::WavAudioFormat wav;
    std::unique_ptr<juce::AudioFormatWriter> w (wav.createWriterFor (file.createOutputStream().release(), sr, 1, 24, {}, 0));
    const float* ch[] = { x.data() };
    w->writeFromFloatArrays (ch, 1, (int) x.size());
    return file;
}

void setup (CantorAudioProcessor& p, Head& head, double sr, int block = 512)
{
    juce::AudioProcessor::BusesLayout layout;
    layout.inputBuses.add (juce::AudioChannelSet::mono());
    layout.outputBuses.add (juce::AudioChannelSet::mono());
    p.setBusesLayout (layout);
    p.setRateAndBufferSizeDetails (sr, block);
    p.prepareToPlay (sr, block);
    p.setPlayHead (&head);
}

void settle (CantorAudioProcessor& p, double rate)
{
    for (int i = 0, idle = 0; i < 1500 && idle < 15; ++i)
    {
        idle = p.getTake() != nullptr && p.getTake()->sampleRate == rate && p.getStatus().endsWith (" notes") ? idle + 1 : 0;
        pump (20);
    }
}

/** One host block of `src` at timeline `pos` (relative to `t0`). */
void blockAt (CantorAudioProcessor& p, Head& head, const std::vector<float>& src, int64_t t0, int64_t pos, int n, bool playing)
{
    juce::AudioBuffer<float> buf (1, n);
    for (int i = 0; i < n; ++i) { const auto k = pos + i - t0; buf.setSample (0, i, k >= 0 && k < (int64_t) src.size() ? src[(size_t) k] : 0.0f); }
    head.playing = playing;
    head.pos = pos;
    juce::MidiBuffer midi;
    inAudio = true;
    p.processBlock (buf, midi);
    inAudio = false;
}

/** Records `src` from timeline `t0`; `realtimeFactor` > 0 paces blocks (pumping the message loop), 0 = as fast as possible. */
void record (CantorAudioProcessor& p, Head& head, const std::vector<float>& src, int64_t t0, int block = 512, double realtimeFactor = 0.0,
             const std::function<void (int64_t)>& during = {}, bool stop = true)
{
    p.setTransferArmed (true);
    blockAt (p, head, src, t0, t0 - block, block, false);
    const double sr = p.getSampleRate();
    const auto start = std::chrono::steady_clock::now();
    for (int64_t pos = t0; pos < t0 + (int64_t) src.size(); pos += block)
    {
        blockAt (p, head, src, t0, pos, block, true);
        if (during) during (pos - t0);
        if (realtimeFactor > 0.0)
        {
            const double due = (double) (pos - t0 + block) / sr / realtimeFactor * 1000.0;
            const double now = ms (start);
            if (due > now) pump ((int) std::max (1.0, due - now));
        }
    }
    if (stop) blockAt (p, head, src, t0, t0 + (int64_t) src.size() + block, block, false);
}

bool waitTake (CantorAudioProcessor& p, const std::function<bool (const TakeData&)>& is, int timeoutMs = 20000)
{
    for (int w = 0; w < timeoutMs; w += 20)
    {
        if (p.getTake() != nullptr && is (*p.getTake()) && ! p.getNotes().empty()) return true;
        pump (20);
    }
    return false;
}

struct EditorRig
{
    std::unique_ptr<juce::AudioProcessorEditor> ed;
    NoteEditor* roll = nullptr;
    juce::ComboBox* bend = nullptr;
    explicit EditorRig (CantorAudioProcessor& p)
    {
        ed.reset (p.createEditor());
        ed->setSize (1200, 700);
        ed->setVisible (true);
        for (auto* c : ed->getChildren())
        {
            if (auto* r = dynamic_cast<NoteEditor*> (c)) roll = r;
            if (auto* b = dynamic_cast<juce::ComboBox*> (c); b && b->getItemText (0) == "Bend 2 st") bend = b;
        }
    }
};
} // namespace

TEST ("capture: no audio-thread allocation while recording with the live tracker; live view follows; analysed take replaces it")
{
    const double sr = 44100.0;
    const auto x = voiceOf (sr, 4.0, [] (double t) { return t < 0.2 || t > 3.8 ? 0.0 : (t < 2.0 ? hzOf (64) : hzOf (67)); });
    Head head;
    CantorAudioProcessor p;
    setup (p, head, sr, 256);
    EditorRig rig (p);
    audioAllocs = 0;
    double worstLag = 0;
    bool sawE = false, sawG = false;
    record (p, head, x, 0, 256, 4.0, [&] (int64_t at)
    {
        if (at % (int64_t) (0.25 * sr) >= 256) return;
        LiveCapture v;
        p.updateLiveCapture (v);
        worstLag = std::max (worstLag, (double) (at - v.samples) / sr);
        const auto r = rig.roll->liveReadout();
        sawE = sawE || r.startsWith ("E4");
        sawG = sawG || r.startsWith ("G4");
    });
    std::printf ("    recording at 4x realtime: live view up to %.0f ms behind the captured audio; readout E4 %d, G4 %d\n", 1000 * worstLag, (int) sawE, (int) sawG);
    CHECK_MSG (audioAllocs.load() == 0, "%d allocations on the audio thread while recording", audioAllocs.load());
    CHECK (sawE && sawG && rig.roll->isShowingLive());
    pump (50);
    CHECK_MSG (rig.roll->isShowingLive(), "live view gone right after stop (before the analysed take arrived)");
    CHECK (waitTake (p, [&] (const TakeData& t) { return t.audio.size() >= x.size(); }));
    // The editor switches at its next timer tick; a loaded CI runner can be slow to deliver it.
    for (int waited = 0; waited < 3000 && rig.roll->isShowingLive(); waited += 20) pump (20);
    CHECK_MSG (! rig.roll->isShowingLive(), "live view still shown 3 s after the analysed take arrived");
    CHECK (p.getNotes().size() == 2);
    p.releaseResources();
}

static void reArm (int gapMs, int reps, bool checkA = true)
{
    const double sr = 44100.0;
    const auto a = voiceOf (sr, 1.5, [] (double t) { return t < 0.1 || t > 1.4 ? 0.0 : hzOf (60); });
    const auto b = voiceOf (sr, 2.0, [] (double t) { return t < 0.1 || t > 1.9 ? 0.0 : hzOf (67); });
    int merged = 0, lostB = 0, staleLive = 0;
    for (int rep = 0; rep < reps; ++rep)
    {
        Head head;
        CantorAudioProcessor p;
        setup (p, head, sr);
        const auto takes0 = TakeEngine::takesFolder().getNumberOfChildFiles (juce::File::findFiles, "*.wav");
        record (p, head, a, 0);
        if (gapMs > 0) pump (gapMs + rep); else if (rep % 2) pump (rep); // within one 33 ms timer tick, or after it
        LiveCapture v;
        record (p, head, b, (int64_t) (5 * sr), 512, 0.0, [&] (int64_t at)
        {
            if (at == (int64_t) (1.0 * sr) / 512 * 512)
            {
                for (int i = 0; i < 60 && ! (v.samples >= (int64_t) (0.9 * sr) && v.samples <= (int64_t) (1.05 * sr)); ++i) { pump (5); p.updateLiveCapture (v); } // B's own live data (A is 1.5 s)
                for (size_t k = 0; k < v.finalFrames.size(); ++k)
                    if (std::abs (v.finalFrames[k] - 60.0f) < 0.3f) { ++staleLive; break; }
            }
        });
        const bool gotB = waitTake (p, [&] (const TakeData& t) { return t.timelineStart == (int64_t) (5 * sr); });
        lostB += ! gotB;
        if (gotB)
        {
            const auto& t = *p.getTake();
            const auto expect = (b.size() + 511) / 512 * 512;
            bool bad = t.audio.size() != expect;
            for (auto& n : p.getNotes()) bad = bad || std::abs (n.originalPitch - 67.0) > 0.5;
            if (bad) std::printf ("    rep %d: take %zu samples (expected %zu), %zu notes, first %.2f\n", rep, t.audio.size(), expect, p.getNotes().size(), p.getNotes()[0].originalPitch);
            merged += bad;
            for (int i = 0; i < 25; ++i) pump (20);
            const auto takes1 = TakeEngine::takesFolder().getNumberOfChildFiles (juce::File::findFiles, "*.wav");
            if (checkA && takes1 < takes0 + 2) { std::printf ("    rep %d: %d take files before A, %d after B: recording A not saved\n", rep, takes0, takes1); ++lostB; }
        }
        p.releaseResources();
    }
    std::printf ("    %d re-arms %d ms after stop: %d B truncated/merged, %d lost, %d live views showed the previous recording\n", reps, gapMs, merged, lostB, staleLive);
    CHECK (merged == 0 && lostB == 0 && staleLive == 0);
}

TEST ("capture: stop and re-arm after a timer tick - two takes, no merge, live view restarts")
{
    reArm (150, 3);
}

TEST ("fixed (QA S5): re-arm within one timer tick of a stop - the new recording B stays whole")
{
    reArm (0, 4, false);
}

TEST ("fixed (a1aa3b3): re-arm within one timer tick of a stop, worker idle - recording A is saved")
{
    reArm (0, 4);
}

// Recordings back to back while the worker is busy rendering: every one must end up on disk at its
// own length, the last one shown whole (or the restored take after a restore), and no earlier
// (set-aside or orphaned) recording is ever shown. `count` recordings, `gapMs` between stop and re-arm.
static void busyReArm (int count, int gapMs, int reps, bool restoreAfter = false)
{
    const double sr = 44100.0;
    static const auto longTake = phrase (sr, 120.0, 9);
    static const auto longFile = wavOf (longTake, sr, "busy.wav");
    int lost = 0, wrongShown = 0, earlierShown = 0, notBusy = 0;
    for (int rep = 0; rep < reps; ++rep)
    {
        Head head;
        CantorAudioProcessor p;
        setup (p, head, sr);
        p.loadAudioFile (longFile);
        settle (p, sr);
        juce::MemoryBlock state;
        p.getStateInformation (state);
        const auto before = TakeEngine::takesFolder().findChildFiles (juce::File::findFiles, false, "*.wav");
        for (int k = 0; k < 6; ++k) p.applyEdit ([k] (NoteList& n) { for (auto& q : n) q.pitchShift = k + 1.0; return true; }); // renders queued: the worker stays busy
        pump (30);
        std::vector<size_t> expect;
        std::vector<int64_t> starts;
        const TakeData* shownBefore = p.getTake();
        for (int r = 0; r < count; ++r)
        {
            const double secs = 1.0 + 0.25 * r;
            const auto x = voiceOf (sr, secs, [r] (double t) { return t < 0.1 ? 0.0 : hzOf (60 + 2 * r); });
            starts.push_back ((int64_t) ((10 + 10 * r) * sr));
            record (p, head, x, starts.back());
            expect.push_back ((x.size() + 511) / 512 * 512);
            if (r + 1 < count) { if (gapMs > 0) pump (gapMs); else if (rep % 2) pump (rep); }
        }
        notBusy += p.getTake() != shownBefore; // the worker finished its renders before the last recording ended
        if (restoreAfter) { pump (40); p.setStateInformation (state.getData(), (int) state.getSize()); }

        std::vector<int64_t> lengths;
        bool shown = false, earlier = false, lastSeen = false;
        auto onDisk = [&]
        {
            lengths.clear();
            for (auto& f : TakeEngine::takesFolder().findChildFiles (juce::File::findFiles, false, "*.wav"))
            {
                if (before.contains (f)) continue;
                juce::AudioFormatManager fm;
                fm.registerBasicFormats();
                if (std::unique_ptr<juce::AudioFormatReader> rd (fm.createReaderFor (f)); rd) lengths.push_back (rd->lengthInSamples);
            }
            for (auto e : expect)
                if (std::find (lengths.begin(), lengths.end(), (int64_t) e) == lengths.end()) return false;
            return true;
        };
        for (int w = 0; w < 30000; w += 20)
        {
            pump (20);
            if (const auto* t = p.getTake())
            {
                // An earlier recording may be shown if the worker took it in time, but never after the
                // last one (or the restore): a set-aside or orphaned recording is saved, not shown.
                for (int r = 0; r + 1 < count; ++r) earlier = earlier || (lastSeen && t->timelineStart == starts[(size_t) r]);
                shown = restoreAfter ? (t->timelineStart != starts.back() && t->audio.size() == longTake.size())
                                     : (t->timelineStart == starts.back() && t->audio.size() == expect.back() && ! p.getNotes().empty());
                lastSeen = lastSeen || shown;
            }
            if (shown && w % 200 == 0 && onDisk()) { pump (200); break; } // a little longer: nothing else may replace it
        }
        if (const auto* t = p.getTake())
            shown = shown && (restoreAfter ? t->audio.size() == longTake.size() : t->timelineStart == starts.back());
        wrongShown += ! shown;
        earlierShown += earlier;
        const bool all = onDisk();
        juce::String have;
        for (auto l : lengths) have << (double) l / sr << " ";
        if (! all || ! shown || earlier)
            std::printf ("    rep %d: on disk (s): %s; expected all of %d; shown ok %d; an earlier recording shown after it %d; status '%s'\n", rep, have.toRawUTF8(), count, (int) shown, (int) earlier, p.getStatus().toRawUTF8());
        lost += ! all;
        p.releaseResources();
    }
    std::printf ("    %d x %d recordings %d ms apart, worker busy rendering: %d reps lost a recording, %d wrong take shown, %d showed an earlier recording after the last, %d reps where a render finished before the last stop\n",
                 reps, count, gapMs, lost, wrongShown, earlierShown, notBusy);
    CHECK (lost == 0 && wrongShown == 0 && earlierShown == 0);
    // notBusy is informational: a render can finish (and replace the shown take) while others are still
    // queued, so it over-counts. Sensitivity checked against a1aa3b3, where every call loses a recording.
}

// BL-354 under load (fixed in c8edbbb): A's finish job replaced by B's while the worker renders.
TEST ("capture: busy worker - A then B re-armed at once / after 150 ms: both saved, B shown") { busyReArm (2, 0, 2); busyReArm (2, 150, 1); }
TEST ("capture: busy worker - A, B, C re-armed at once: A and B saved (orphans), never shown; C shown") { busyReArm (3, 0, 2); }
TEST ("capture: busy worker - A, B re-armed, then a restore: both saved, the restore wins") { busyReArm (2, 0, 1, true); }

TEST ("capture: recording while a long render runs - live view keeps up after, take complete")
{
    const double sr = 44100.0;
    const auto longTake = phrase (sr, 240.0, 9);
    Head head;
    CantorAudioProcessor p;
    setup (p, head, sr);
    p.loadAudioFile (wavOf (longTake, sr, "long.wav"));
    settle (p, sr);
    if (p.getTake() == nullptr) { CHECK (false); return; }
    for (int k = 0; k < 3; ++k) p.applyEdit ([k] (NoteList& n) { for (auto& q : n) q.pitchShift = k + 1.0; return true; }); // renders queued
    const auto x = voiceOf (sr, 6.0, [] (double t) { return t < 0.2 || t > 5.8 ? 0.0 : hzOf (62); });
    double worstLag = 0;
    record (p, head, x, (int64_t) (300 * sr), 512, 2.0, [&] (int64_t at)
    {
        if (at % (int64_t) (0.5 * sr) >= 512) return;
        LiveCapture v;
        p.updateLiveCapture (v);
        worstLag = std::max (worstLag, (double) (at - v.samples) / sr);
    });
    std::printf ("    live view up to %.2f s behind while the worker renders a 4 min take\n", worstLag);
    CHECK (waitTake (p, [&] (const TakeData& t) { return t.timelineStart == (int64_t) (300 * sr); }, 60000));
    CHECK_MSG (p.getTake() && p.getTake()->audio.size() >= x.size() && p.getNotes().size() == 1, "recorded take incomplete");
    p.releaseResources();
}

TEST ("capture: long recording (6 min at 20x) - worker keeps up, updateLiveCapture cost on the message thread, memory")
{
    const double sr = 44100.0;
    const auto x = phrase (sr, 360.0, 11);
    Head head;
    CantorAudioProcessor p;
    setup (p, head, sr);
#if defined(__APPLE__)
    const auto heap0 = mstats().bytes_used;
#endif
    LiveCapture view;
    double worstUpdate = 0, totalUpdate = 0, worstLag = 0;
    int updates = 0;
    audioAllocs = 0;
    const auto t0 = std::chrono::steady_clock::now();
    record (p, head, x, 0, 1024, 20.0, [&] (int64_t at)
    {
        if (at % (int64_t) (33e-3 * 20 * sr) >= 1024) return; // every 33 ms of wall time
        const auto u0 = std::chrono::steady_clock::now();
        p.updateLiveCapture (view);
        const double u = ms (u0);
        worstUpdate = std::max (worstUpdate, u); totalUpdate += u; ++updates;
        worstLag = std::max (worstLag, (double) (at - view.samples) / sr);
    }, false);
    const double wall = ms (t0);
#if defined(__APPLE__)
    const double heapMB = ((double) mstats().bytes_used - (double) heap0) / 1e6;
#else
    const double heapMB = 0;
#endif
    std::printf ("    6 min recorded in %.1f s: live view at most %.2f s behind; updateLiveCapture %d calls, worst %.2f ms, mean %.3f ms; %zu final frames, %zu notes; heap +%.0f MB (capture %.0f MB)\n",
                 wall / 1000, worstLag, updates, worstUpdate, totalUpdate / std::max (1, updates), view.finalFrames.size(), view.notes.size(), heapMB, x.size() * 4 / 1e6);
    // at 20x realtime, 1 s of audio behind is 50 ms of wall time
    // A loaded CI runner can fall ~0.3 s of wall time behind at 20x; a second means it cannot keep up.
    CHECK_MSG (worstLag / 20.0 < 1.0 && worstUpdate < 5.0 && audioAllocs.load() == 0, "lag %.2f s of audio (%.0f ms wall), update %.2f ms, %d allocs", worstLag, worstLag / 20 * 1000, worstUpdate, audioAllocs.load());
    {
        // the editor's live view of the 6 min recording: paint cost at 30 Hz
        EditorRig rig (p);
        pump (100);
        // Median of 5: the first paint includes warm-up, and CI runners jitter.
        std::vector<double> paints;
        for (int k = 0; k < 5; ++k)
        {
            const auto p0 = std::chrono::steady_clock::now();
            auto img = rig.roll->createComponentSnapshot (rig.roll->getLocalBounds());
            paints.push_back (ms (p0));
        }
        std::sort (paints.begin(), paints.end());
        const double worstPaint = paints[2];
        blockAt (p, head, x, 0, (int64_t) x.size() + 1024, 1024, false);
        CHECK (waitTake (p, [&] (const TakeData& t) { return t.audio.size() >= x.size(); }, 60000));
        pump (200);
        double worstTake = 0;
        for (int k = 0; k < 5; ++k)
        {
            const auto p0 = std::chrono::steady_clock::now();
            auto img = rig.roll->createComponentSnapshot (rig.roll->getLocalBounds());
            worstTake = std::max (worstTake, ms (p0));
        }
        std::printf ("    paint of a 6 min recording (%dx%d): live view median %.1f ms, analysed take view worst %.1f ms\n", rig.roll->getWidth(), rig.roll->getHeight(), worstPaint, worstTake);
        CHECK_MSG (worstPaint < 50.0, "live paint %.1f ms vs take view %.1f ms", worstPaint, worstTake); // includes first-paint warm-up
    }
    p.releaseResources();
}

TEST ("capture: live view paint cost vs recording length")
{
    const double sr = 44100.0;
    double first = 0, last = 0;
    for (double secs : { 20.0, 20.0, 60.0, 180.0 })
    {
        const auto x = phrase (sr, secs, 12);
        Head head;
        CantorAudioProcessor p;
        setup (p, head, sr);
        EditorRig rig (p);
        record (p, head, x, 0, 2048, 30.0, {}, false);
        pump (150);
        // Median of 5: the first paint includes warm-up, and CI runners jitter.
        std::vector<double> paints;
        for (int k = 0; k < 5; ++k)
        {
            const auto p0 = std::chrono::steady_clock::now();
            auto img = rig.roll->createComponentSnapshot (rig.roll->getLocalBounds());
            paints.push_back (ms (p0));
        }
        std::sort (paints.begin(), paints.end());
        const double worst = paints[2];
        std::printf ("    %3.0f s recording: live view paint %.1f ms (showing live %d)\n", secs, worst, (int) rig.roll->isShowingLive());
        if (secs == 60.0) first = worst;
        if (secs == 180.0) last = worst;
        blockAt (p, head, x, 0, (int64_t) x.size() + 2048, 2048, false);
        p.releaseResources();
    }
    CHECK_MSG (last < 2.5 * first + 3.0, "paint grows with the recording: %.1f ms at 60 s, %.1f ms at 180 s", first, last);
}

TEST ("capture: editor closed and reopened mid-recording shows the whole recording; rate change and restore during recording")
{
    const double sr = 44100.0;
    const auto x = voiceOf (sr, 4.0, [] (double t) { return t < 0.2 || t > 3.8 ? 0.0 : (t < 2.0 ? hzOf (64) : hzOf (67)); });
    {
        Head head;
        CantorAudioProcessor p;
        setup (p, head, sr);
        auto rig = std::make_unique<EditorRig> (p);
        size_t framesAtReopen = 0;
        LiveCapture direct;
        record (p, head, x, 0, 512, 8.0, [&] (int64_t at)
        {
            if (at == (int64_t) (1.0 * sr) / 512 * 512) rig.reset();
            if (at == (int64_t) (3.0 * sr) / 512 * 512)
            {
                rig = std::make_unique<EditorRig> (p);
                pump (60);
                p.updateLiveCapture (direct);
                framesAtReopen = direct.finalFrames.size();
            }
        }, false);
        pump (60);
        CHECK_MSG (rig->roll->isShowingLive() && framesAtReopen > (size_t) (2.5 * sr / 256), "reopened editor: live %d, %zu frames", (int) rig->roll->isShowingLive(), framesAtReopen);
        // The input ends in silence (from 3.8 s), so the readout may be blank by now; the reopened view
        // must hold the sung G4 as its last pitch.
        LiveCapture shown;
        p.updateLiveCapture (shown);
        float lastVoiced = 0.0f;
        for (auto it = shown.finalFrames.rbegin(); it != shown.finalFrames.rend() && lastVoiced <= 0.0f; ++it) lastVoiced = *it;
        const auto readout = rig->roll->liveReadout();
        CHECK_MSG (std::abs (lastVoiced - 67.0f) < 0.3f && (readout.isEmpty() || readout.startsWith ("G4")), "after reopen: last pitch %.2f, readout '%s'", lastVoiced, readout.toRawUTF8());
        blockAt (p, head, x, 0, (int64_t) x.size() + 512, 512, false);
        CHECK (waitTake (p, [&] (const TakeData& t) { return t.audio.size() >= x.size(); }));
        p.releaseResources();
    }
    {
        // rate change in the middle of a recording (host changes the rate: prepareToPlay)
        Head head;
        CantorAudioProcessor p;
        setup (p, head, sr);
        EditorRig rig (p);
        record (p, head, x, 0, 512, 8.0, [&] (int64_t at)
        {
            if (at == (int64_t) (2.0 * sr) / 512 * 512) { p.releaseResources(); p.setRateAndBufferSizeDetails (48000.0, 512); p.prepareToPlay (48000.0, 512); }
        });
        for (int i = 0; i < 150; ++i) pump (20);
        LiveCapture v;
        p.updateLiveCapture (v);
        std::printf ("    rate change mid-recording: take %s (%.2f s at %.0f Hz), live view %.0f Hz %zu frames, editor live %d, status '%s'\n",
                     p.getTake() ? "yes" : "no", p.getTake() ? p.getTake()->audio.size() / p.getTake()->sampleRate : 0.0, p.getTake() ? p.getTake()->sampleRate : 0.0,
                     v.sampleRate, v.finalFrames.size(), (int) rig.roll->isShowingLive(), p.getStatus().toRawUTF8());
        CHECK_MSG (! rig.roll->isShowingLive(), "live view stuck after a rate change mid-recording");
        p.releaseResources();
    }
    {
        // the host restores a project in the middle of a recording
        const auto other = wavOf (voiceOf (sr, 2.0, [] (double t) { return t > 0.2 && t < 1.8 ? hzOf (57) : 0.0; }), sr, "restore.wav");
        juce::MemoryBlock state;
        {
            Head h; CantorAudioProcessor q; setup (q, h, sr);
            q.loadAudioFile (other); settle (q, sr); q.setMidiBendRange (12); q.getStateInformation (state); q.releaseResources();
        }
        Head head;
        CantorAudioProcessor p;
        setup (p, head, sr);
        EditorRig rig (p);
        record (p, head, x, 0, 512, 8.0, [&] (int64_t at)
        {
            if (at == (int64_t) (2.0 * sr) / 512 * 512) p.setStateInformation (state.getData(), (int) state.getSize());
        });
        for (int i = 0; i < 150; ++i) pump (20);
        std::printf ("    restore mid-recording: shown take %s, %zu notes (first %.1f), editor live %d, bend range %d, status '%s'\n",
                     p.getTake() ? (p.getTake()->audio.size() >= x.size() ? "the recording" : "the restored one") : "none", p.getNotes().size(),
                     p.getNotes().empty() ? 0.0 : p.getNotes()[0].originalPitch, (int) rig.roll->isShowingLive(), p.getMidiBendRange(), p.getStatus().toRawUTF8());
        CHECK_MSG (! rig.roll->isShowingLive() && p.getTake() != nullptr && p.getMidiBendRange() == 12 && rig.bend->getSelectedId() == 2,
                   "after restore mid-recording: live %d, take %d, range %d, box %d", (int) rig.roll->isShowingLive(), (int) (p.getTake() != nullptr), p.getMidiBendRange(), rig.bend->getSelectedId());
        p.releaseResources();
    }
}

TEST ("capture: nothing recorded / silence - the live view goes back; editing blocked while live")
{
    const double sr = 44100.0;
    for (int kind = 0; kind < 3; ++kind)
    {
        Head head;
        CantorAudioProcessor p;
        setup (p, head, sr);
        const auto f = wavOf (voiceOf (sr, 2.0, [] (double t) { return t > 0.2 && t < 1.8 ? hzOf (57) : 0.0; }), sr, "prev.wav");
        p.loadAudioFile (f);
        settle (p, sr);
        const auto* before = p.getTake();
        EditorRig rig (p);
        pump (50);
        const std::vector<float> silence ((size_t) (kind == 2 ? sr : 512), 0.0f);
        if (kind == 0) { p.setTransferArmed (true); pump (40); p.setTransferArmed (false); } // armed, host never played
        else record (p, head, silence, (int64_t) (10 * sr), 512, 8.0);
        const auto t0 = std::chrono::steady_clock::now();
        double goneAt = -1;
        for (int i = 0; i < 200 && goneAt < 0; ++i) { pump (20); if (! rig.roll->isShowingLive()) goneAt = ms (t0); }
        std::printf ("    %s: live view back after %.0f ms; shown take %s; status '%s'\n", kind == 0 ? "armed, never played" : kind == 1 ? "one block" : "1 s of silence",
                     goneAt, p.getTake() == before ? "unchanged" : "the recording", p.getStatus().toRawUTF8());
        CHECK_MSG (goneAt >= 0 && goneAt < 2500, "live view still shown after %.0f ms", goneAt);
        if (kind == 0) // QA S5: arm then disarm without playback restores the status from before arming
            CHECK_MSG (p.getStatus().endsWith (" notes"), "status after arm/disarm is '%s'", p.getStatus().toRawUTF8());
        p.releaseResources();
    }
    // editing is blocked while the live view shows: keys on the roll do nothing to the notes
    Head head;
    CantorAudioProcessor p;
    setup (p, head, sr);
    p.loadAudioFile (wavOf (voiceOf (sr, 2.0, [] (double t) { return t > 0.2 && t < 1.8 ? hzOf (57) : 0.0; }), sr, "edit.wav"));
    settle (p, sr);
    EditorRig rig (p);
    const auto notes = p.getNotes();
    const auto x = voiceOf (sr, 2.0, [] (double t) { return t > 0.2 && t < 1.8 ? hzOf (62) : 0.0; });
    record (p, head, x, (int64_t) (5 * sr), 512, 8.0, [&] (int64_t at)
    {
        if (at != (int64_t) (1.0 * sr) / 512 * 512) return;
        pump (40);
        for (auto key : { juce::KeyPress (juce::KeyPress::upKey), juce::KeyPress (juce::KeyPress::deleteKey), juce::KeyPress ('m'), juce::KeyPress ('a', juce::ModifierKeys::commandModifier, 0) })
            rig.roll->keyPressed (key);
        const auto c = rig.roll->getLocalBounds().getCentre().toFloat();
        const auto now = juce::Time::getCurrentTime();
        juce::MouseEvent down (juce::Desktop::getInstance().getMainMouseSource(), c, juce::ModifierKeys::leftButtonModifier, 1.0f, 0, 0, 0, 0, rig.roll, rig.roll, now, c, now, 1, false);
        rig.roll->mouseDown (down);
        rig.roll->mouseDrag (down.withNewPosition (c.translated (0, -40)));
        rig.roll->mouseUp (down.withNewPosition (c.translated (0, -40)));
    }, false);
    CHECK_MSG (p.getNotes() == notes, "notes changed by keys/mouse while recording");
    blockAt (p, head, x, (int64_t) (5 * sr), (int64_t) (5 * sr) + (int64_t) x.size() + 512, 512, false);
    p.releaseResources();
}

// =========================================================================================
// BL-353: MIDI bend range 2 / 12 / 24 st
// =========================================================================================
namespace
{
struct Parsed { int bendRange = -1; std::vector<int> bends; std::vector<int> keys; };
Parsed parseMidi (const std::vector<uint8_t>& bytes)
{
    Parsed r;
    juce::MidiFile m;
    juce::MemoryInputStream in (bytes.data(), bytes.size(), false);
    if (! m.readFrom (in)) return r;
    int r101 = -1, r100 = -1;
    for (auto* e : *m.getTrack (0))
    {
        const auto& msg = e->message;
        if (msg.isController())
        {
            if (msg.getControllerNumber() == 101) r101 = msg.getControllerValue();
            if (msg.getControllerNumber() == 100) r100 = msg.getControllerValue();
            if (msg.getControllerNumber() == 6 && r101 == 0 && r100 == 0) r.bendRange = msg.getControllerValue();
        }
        if (msg.isPitchWheel()) r.bends.push_back (msg.getPitchWheelValue());
        if (msg.isNoteOn()) r.keys.push_back (msg.getNoteNumber());
    }
    return r;
}
}

TEST ("bend range: export RPN and encoding at 2/12/24, snapping, wide scoop kept, state round trip, old projects, editor box, preview re-render")
{
    const double sr = 44100.0;
    // one note: 0.25 s scoop from 7 st below up to A3, then held
    const auto x = voiceOf (sr, 2.0, [] (double t) { return t < 0.2 || t > 1.6 ? 0.0 : hzOf (t < 0.45 ? 50.0 + 7.0 * (t - 0.2) / 0.25 : 57.0); });
    const auto f = wavOf (x, sr, "scoop.wav");
    Head head;
    CantorAudioProcessor p;
    setup (p, head, sr);
    p.loadAudioFile (f);
    settle (p, sr);
    if (p.getTake() == nullptr || p.getNotes().empty()) { CHECK (false); return; }
    std::printf ("    analysed: %zu notes", p.getNotes().size());
    for (auto& n : p.getNotes()) std::printf (" %.2f", n.originalPitch);
    std::printf ("\n");
    if (p.getNotes().size() > 1) // the scoop is its own note: merge it into the held one, as a user would
    {
        std::vector<uint32_t> ids;
        for (auto& n : p.getNotes()) ids.push_back (n.id);
        CHECK (p.applyEdit ([&] (NoteList& n) { return NoteOps::merge (n, p.getTake()->analysis.track, ids); }));
    }
    CHECK (p.getMidiBendRange() == 2);
    for (auto [set, want] : std::vector<std::pair<int, int>> { { 7, 2 }, { 13, 12 }, { 100, 24 }, { -5, 2 }, { 12, 12 }, { 24, 24 }, { 2, 2 }, { 0, 2 } })
    {
        p.setMidiBendRange (set);
        CHECK_MSG (p.getMidiBendRange() == want, "set %d -> %d, want %d", set, p.getMidiBendRange(), want);
    }
    for (int range : { 2, 12, 24 })
    {
        p.setMidiBendRange (range);
        const auto m = parseMidi (p.exportMidi (false));
        int lo = 16383;
        for (int b : m.bends) lo = std::min (lo, b);
        const double deepest = (lo - 8192) / 8191.0 * range;
        std::printf ("    range %2d: RPN %d, deepest bend %.2f st (scoop starts 7 st below), %zu bends\n", range, m.bendRange, deepest, m.bends.size());
        CHECK_MSG (m.bendRange == range, "RPN %d for range %d", m.bendRange, range);
        CHECK_MSG (range == 2 ? deepest <= -1.99 : std::abs (deepest + 7.0) < 0.6, "range %d: deepest %.2f", range, deepest);
    }
    // state round trip and old projects
    p.setMidiBendRange (24);
    juce::MemoryBlock mb;
    p.getStateInformation (mb);
    auto xml = juce::AudioProcessor::getXmlFromBinary (mb.getData(), (int) mb.getSize());
    CHECK (xml && xml->getIntAttribute ("midiBendRange") == 24);
    {
        Head h; CantorAudioProcessor q; setup (q, h, sr);
        EditorRig rig (q);
        q.setStateInformation (mb.getData(), (int) mb.getSize());
        pump (100);
        CHECK_MSG (q.getMidiBendRange() == 24 && rig.bend && rig.bend->getSelectedId() == 3, "restored range %d, box %d", q.getMidiBendRange(), rig.bend ? rig.bend->getSelectedId() : -1);
        xml->removeAttribute ("midiBendRange");
        juce::MemoryBlock old;
        juce::AudioProcessor::copyXmlToBinary (*xml, old);
        q.setStateInformation (old.getData(), (int) old.getSize());
        pump (100);
        CHECK_MSG (q.getMidiBendRange() == 2 && rig.bend->getSelectedId() == 1, "old project: range %d, box %d", q.getMidiBendRange(), rig.bend->getSelectedId());
        xml->setAttribute ("midiBendRange", "garbage");
        juce::MemoryBlock bad;
        juce::AudioProcessor::copyXmlToBinary (*xml, bad);
        q.setStateInformation (bad.getData(), (int) bad.getSize());
        CHECK_MSG (q.getMidiBendRange() == 2, "garbage -> %d", q.getMidiBendRange());
        // editor box drives the processor
        rig.bend->setSelectedId (2, juce::sendNotificationSync);
        CHECK (q.getMidiBendRange() == 12);
        q.releaseResources();
    }
    // Hear MIDI re-renders on a range change: the scoop is deeper at 12 st
    auto playOut = [&]
    {
        std::vector<float> out (x.size());
        juce::MidiBuffer midi;
        for (size_t i = 0; i + 512 <= out.size(); i += 512)
        {
            juce::AudioBuffer<float> buf (1, 512);
            buf.clear();
            head.playing = true; head.pos = (int64_t) i;
            p.processBlock (buf, midi);
            std::copy (buf.getReadPointer (0), buf.getReadPointer (0) + 512, out.begin() + (ptrdiff_t) i);
        }
        return out;
    };
    p.setMidiBendRange (2);
    p.setMidiPreview (true, false);
    p.waitForMidiPreview (5000);
    const auto two = playOut();
    p.setMidiBendRange (12);
    for (int i = 0; i < 5; ++i) pump (40); // the processor timer notices the change
    p.waitForMidiPreview (5000);
    const auto twelve = playOut();
    const auto pitchAt = [&] (const std::vector<float>& y, double a, double b)
    { const auto tr = PitchDetector().analyse (y.data(), (int64_t) y.size(), sr); return signals::medianMidi (tr, a, b); };
    const double p2 = pitchAt (two, 0.22, 0.27), p12 = pitchAt (twelve, 0.22, 0.27), held = pitchAt (twelve, 0.8, 1.2);
    std::printf ("    Hear MIDI at the start of the scoop: %.2f (range 2) vs %.2f (range 12), held %.2f\n", p2, p12, held);
    CHECK_MSG (p2 > 54.5 && p12 < 52.0 && std::abs (held - 57.0) < 0.1, "preview scoop %.2f / %.2f, held %.2f", p2, p12, held);
    p.setMidiPreview (false, false);
    p.releaseResources();
}

TEST ("fixed (QA S5): re-arming after a long recording never shows the previous recording's live pitch")
{
    const double sr = 44100.0;
    const auto a = phrase (sr, 90.0, 4);
    const auto b = voiceOf (sr, 3.0, [] (double t) { return t < 0.1 || t > 2.9 ? 0.0 : hzOf (79); }); // G5, above the whole phrase
    Head head;
    CantorAudioProcessor p;
    setup (p, head, sr);
    EditorRig rig (p);
    record (p, head, a, 0, 2048);
    pump (60); // the timer hands recording A to the worker, which starts analysing it
    double staleFor = 0;
    int staleViews = 0;
    const auto t0 = std::chrono::steady_clock::now();
    record (p, head, b, (int64_t) (100 * sr), 512, 1.0, [&] (int64_t at)
    {
        if (at % 4096 >= 512) return;
        LiveCapture v;
        p.updateLiveCapture (v); // what a freshly opened view of the recording in progress shows
        bool fromA = v.samples > at + 4096;
        for (float m : v.finalFrames) fromA = fromA || (m > 0.0f && m < 75.0f);
        if (fromA) { ++staleViews; staleFor = ms (t0); }
    });
    std::printf ("    the live view showed recording A's pitch %d times, until %.0f ms into recording B\n", staleViews, staleFor);
    CHECK_MSG (staleViews == 0, "previous recording shown as live for %.0f ms", staleFor);
    p.releaseResources();
}

// =========================================================================================
// Defect reproductions (run with "defect"; registered disabled in CTest)
// =========================================================================================

int main (int argc, char** argv)
{
    juce::ScopedJuceInitialiser_GUI juce;
    TakeEngine::setTakesFolder (scratch().getChildFile ("Takes"));
    if (argc > 2 && std::strcmp (argv[1], "--paintbench") == 0)
    {
        // qa_live --paintbench <seconds>: median of 31 live-view paints of a recording in progress that long (manual)
        const double sr = 44100.0, secs = std::atof (argv[2]);
        const auto x = phrase (sr, secs, 12);
        Head head;
        CantorAudioProcessor p;
        setup (p, head, sr);
        EditorRig rig (p);
        record (p, head, x, 0, 2048, 30.0, {}, false);
        pump (300);
        std::vector<double> t;
        for (int k = 0; k < 31; ++k)
        {
            const auto p0 = std::chrono::steady_clock::now();
            auto img = rig.roll->createComponentSnapshot (rig.roll->getLocalBounds());
            t.push_back (ms (p0));
        }
        std::sort (t.begin(), t.end());
        std::printf ("%.0f s: median %.2f ms, min %.2f ms (live %d)\n", secs, t[15], t[0], (int) rig.roll->isShowingLive());
        blockAt (p, head, x, 0, (int64_t) x.size() + 4096, 4096, false);
        p.releaseResources();
        scratch().deleteRecursively();
        return 0;
    }
    if (argc > 2 && std::strcmp (argv[1], "--paintdump") == 0)
    {
        // qa_live --paintdump <out folder>: a recording in progress (sung phrase + breath noise), live view
        // painted at several scroll/zoom positions; raw ARGB per view, for comparing two builds pixel by pixel.
        const double sr = 44100.0;
        auto x = phrase (sr, 120.0, 5);
        const auto n = signals::noise (sr, 120.0, 0.05f, 3);
        for (size_t k = 0; k < x.size(); ++k)
            if (std::fmod ((double) k / sr, 7.0) > 5.5) x[k] += n[k]; // breath-like noise in every 7 s
        const juce::File out (argv[2]);
        out.createDirectory();
        Head head;
        CantorAudioProcessor p;
        setup (p, head, sr);
        record (p, head, x, 0, 2048, 30.0, {}, false);
        for (int i = 0; i < 400; ++i)
        {
            pump (20);
            LiveCapture v;
            p.updateLiveCapture (v);
            if (v.samples >= (int64_t) x.size()) { pump (200); break; }
        }
        EditorRig rig (p); // opened now, so its view follows nothing that depends on timing
        pump (300);
        auto* roll = rig.roll;
        auto wheel = [&] (float dx, float dy, juce::ModifierKeys mods, float atX)
        {
            auto src = juce::Desktop::getInstance().getMainMouseSource();
            const juce::Point<float> pos (atX, 200.0f);
            const juce::MouseEvent e (src, pos, mods, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, roll, roll, juce::Time::getCurrentTime(), pos, juce::Time::getCurrentTime(), 0, false);
            juce::MouseWheelDetails w { dx, dy, false, false, false };
            roll->mouseWheelMove (e, w);
        };
        int shot = 0;
        auto dump = [&] (const char* what)
        {
            auto img = roll->createComponentSnapshot (roll->getLocalBounds(), true, 1.0f).convertedToFormat (juce::Image::ARGB);
            juce::Image::BitmapData d (img, juce::Image::BitmapData::readOnly);
            juce::FileOutputStream os (out.getChildFile (juce::String (++shot) + ".raw"));
            os.setPosition (0); os.truncate();
            for (int y = 0; y < img.getHeight(); ++y) os.write (d.getLinePointer (y), (size_t) img.getWidth() * 4);
            juce::FileOutputStream ps (out.getChildFile (juce::String (shot) + ".png"));
            ps.setPosition (0); ps.truncate();
            juce::PNGImageFormat().writeImageToStream (img, ps);
            std::printf ("%d %s live=%d\n", shot, what, (int) roll->isShowingLive());
        };
        const auto cmd = juce::ModifierKeys (juce::ModifierKeys::commandModifier);
        const auto shift = juce::ModifierKeys (juce::ModifierKeys::shiftModifier);
        wheel (0.0f, 1000.0f, shift, 300.0f); // to the start (clamped): the view no longer depends on timing
        wheel (0.0f, -(120.0f - 8.0f) * 120.0f / 400.0f - 1.0f / 400.0f * 120.0f, shift, 300.0f); // end in view: provisional tail
        dump ("end in view (provisional tail)");
        for (float back : { 0.37f, 1.13f, 2.9f, 7.71f })
        {
            wheel (0.0f, back, shift, 300.0f);
            dump ("scrolled back");
        }
        for (int k = 0; k < 3; ++k) { wheel (0.0f, -0.5f, cmd, 400.0f); dump ("zoomed out"); }
        for (int k = 0; k < 6; ++k) { wheel (0.0f, -1.0f, cmd, 400.0f); }
        dump ("zoomed out fully");
        for (int k = 0; k < 8; ++k) { wheel (0.0f, 1.0f, cmd, 700.0f); }
        dump ("zoomed in fully");
        for (float back : { 0.013f, 0.021f, 0.034f, 0.055f, -0.2f })
        {
            wheel (0.0f, back, shift, 300.0f);
            dump ("zoomed in, scrolled (left edge across notes)");
        }
        std::fflush (stdout);
        blockAt (p, head, x, 0, (int64_t) x.size() + 512, 512, false);
        p.releaseResources();
        scratch().deleteRecursively();
        return 0;
    }
    if (argc > 3 && std::strcmp (argv[1], "--snap") == 0)
    {
        // qa_live --snap <wav> <out folder>: streams the file through Transfer at 4x and saves the live view (manual visual check)
        juce::AudioFormatManager fm;
        fm.registerBasicFormats();
        std::unique_ptr<juce::AudioFormatReader> r (fm.createReaderFor (juce::File (argv[2])));
        if (! r) return 1;
        juce::AudioBuffer<float> b ((int) r->numChannels, (int) r->lengthInSamples);
        r->read (&b, 0, (int) r->lengthInSamples, 0, true, true);
        std::vector<float> x ((size_t) b.getNumSamples());
        for (int c = 0; c < b.getNumChannels(); ++c)
            for (int k = 0; k < b.getNumSamples(); ++k) x[(size_t) k] += b.getSample (c, k) / (float) b.getNumChannels();
        const juce::File out (argv[3]);
        out.createDirectory();
        Head head;
        CantorAudioProcessor p;
        setup (p, head, r->sampleRate);
        EditorRig rig (p);
        int shot = 0;
        const auto every = (int64_t) (r->sampleRate * 4.0) / 512 * 512;
        record (p, head, x, 0, 512, 4.0, [&] (int64_t at)
        {
            if (at == 0 || at % every != 0) return;
            pump (80);
            auto img = rig.roll->createComponentSnapshot (rig.roll->getLocalBounds());
            juce::FileOutputStream os (out.getChildFile (juce::File (argv[2]).getFileNameWithoutExtension().substring (0, 20) + "_" + juce::String (++shot) + ".png"));
            os.setPosition (0); os.truncate();
            juce::PNGImageFormat().writeImageToStream (img, os);
        });
        p.releaseResources();
        scratch().deleteRecursively();
        return 0;
    }
    if (argc > 2 && std::strcmp (argv[1], "--compare") == 0)
    {
        juce::AudioFormatManager fm;
        fm.registerBasicFormats();
        for (int i = 2; i < argc; ++i)
        {
            std::unique_ptr<juce::AudioFormatReader> r (fm.createReaderFor (juce::File (argv[i])));
            if (! r) { std::printf ("unreadable %s\n", argv[i]); continue; }
            juce::AudioBuffer<float> b ((int) r->numChannels, (int) r->lengthInSamples);
            r->read (&b, 0, (int) r->lengthInSamples, 0, true, true);
            std::vector<float> x ((size_t) b.getNumSamples());
            for (int c = 0; c < b.getNumChannels(); ++c)
                for (int k = 0; k < b.getNumSamples(); ++k) x[(size_t) k] += b.getSample (c, k) / (float) b.getNumChannels();
            for (const auto& blocks : std::vector<std::vector<int>> { { 32 }, { 4096 }, { 1, 2047, 300, 64 } })
            {
                const auto a = agree (x, r->sampleRate, blocks);
                std::printf ("%-48.48s blk %4d  voiced both %5.1f%% off-only %4.1f%% live-only %4.1f%%  within 0.1 st %5.1f%%  notes %3zu/%3zu\n",
                             juce::File (argv[i]).getFileName().toRawUTF8(), blocks[0], a.both, a.offOnly, a.liveOnly, a.close, a.liveNotes, a.offNotes);
            }
        }
        scratch().deleteRecursively();
        return 0;
    }
    // qa_live --shard k/n: every n-th test (from k) of the non-defect tests, for parallel CTest runs.
    int shard = 0, shards = 1;
    const bool sharded = argc > 2 && std::strcmp (argv[1], "--shard") == 0 && std::sscanf (argv[2], "%d/%d", &shard, &shards) == 2 && shards > 0;
    const char* filter = argc > 1 && ! sharded ? argv[1] : nullptr;
    int run = 0, index = -1;
    for (auto& c : cantor_test::registry())
    {
        const bool defect = std::strncmp (c.name, "defect", 6) == 0;
        if (filter ? ! std::strstr (c.name, filter) : defect)
            continue;
        if (sharded && ++index % shards != shard)
            continue;
        const int before = cantor_test::failures();
        const auto t0 = std::chrono::steady_clock::now();
        c.fn();
        std::printf ("%s %s (%.1f s)\n", cantor_test::failures() == before ? "[ OK ]" : "[FAIL]", c.name, ms (t0) / 1000.0);
        std::fflush (stdout);
        ++run;
    }
    scratch().deleteRecursively();
    std::printf ("%d tests, %d failed checks\n", run, cantor_test::failures());
    return cantor_test::failures() == 0 && run > 0 ? 0 : 1;
}
