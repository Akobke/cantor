// QA: Whistle-to-MIDI (BL-358, D-014). Detection on realistic synthetic whistles (core), cross-source
// behaviour, and the plugin: re-analysis on a source switch and its races with renders, Transfer,
// restores and loads; live view; project state and the editor's Voice / Whistle box; MIDI export,
// Hum-to-Bass and Hear MIDI on whistled takes; resynthesis of whistled notes.
//
//   qa_whistle              run the guards (must pass)
//   qa_whistle defect       run the defect reproductions (fail until fixed; CTest: qa_whistle_defects, disabled)
//   qa_whistle <substr>     run matching tests

#include <JuceHeader.h>

#include "PluginEditor.h"
#include "PluginProcessor.h"
#include "TakeEngine.h"
#include "cantor/LivePitch.h"
#include "cantor/MidiExport.h"
#include "cantor/Resynth.h"

#include "Signals.h"
#include "TestHarness.h"

#include <array>
#include <chrono>
#include <cstring>
#include <random>

using namespace cantor;

namespace
{
// =========================================================================================
// Synthetic whistles
// =========================================================================================
struct W { double start, dur, midi; };

struct Style
{
    const char* name = "clean";
    double vibDepth = 0.0, vibRate = 5.5; // semitones (peak), Hz
    double glide = 0.0;                   // contiguous notes slide over this many seconds
    double attack = 0.02, release = 0.03; // seconds
    double level = 0.3;                   // tone peak
    double h2 = 0.03;                     // 2nd harmonic relative to the tone
    double hiss = 0.0;                    // band noise around f0 (RMS relative to the tone's RMS)
    double air = 0.0;                     // broadband breath noise (RMS relative to the tone's RMS), louder before and during the note
    double floor = 0.0003;                // background noise (absolute RMS)
    double preAir = 0.0;                  // seconds of breath before each detached note (soft onsets)
    double drift = 0.0;                   // slow pitch wander, semitones (peak)
    unsigned seed = 358;
};

std::vector<float> whistle (double sr, double seconds, const std::vector<W>& notes, const Style& s)
{
    const size_t n = (size_t) (seconds * sr);
    std::vector<float> tone (n, 0.0f), band (n, 0.0f), air (n, 0.0f);
    std::mt19937 rng (s.seed);
    std::normal_distribution<double> g (0.0, 1.0);
    double phase = 0.0, y1 = 0.0, y2 = 0.0;
    std::vector<double> airEnv (n, 0.0), f0s (n, 0.0);
    for (size_t i = 0; i < n; ++i)
    {
        const double t = (double) i / sr;
        int cur = -1;
        for (int k = 0; k < (int) notes.size(); ++k)
            if (t >= notes[(size_t) k].start && t < notes[(size_t) k].start + notes[(size_t) k].dur) cur = k;
        // breath before detached notes
        for (int k = 0; k < (int) notes.size(); ++k)
        {
            const auto& w = notes[(size_t) k];
            const bool prevContig = k > 0 && std::abs (notes[(size_t) k - 1].start + notes[(size_t) k - 1].dur - w.start) < 1e-9;
            if (! prevContig && s.preAir > 0.0 && t >= w.start - s.preAir && t < w.start)
                airEnv[i] = std::max (airEnv[i], (t - (w.start - s.preAir)) / s.preAir);
        }
        if (cur < 0) continue;
        const auto& w = notes[(size_t) cur];
        const bool prevContig = cur > 0 && std::abs (notes[(size_t) cur - 1].start + notes[(size_t) cur - 1].dur - w.start) < 1e-9;
        const bool nextContig = cur + 1 < (int) notes.size() && std::abs (w.start + w.dur - notes[(size_t) cur + 1].start) < 1e-9;
        double midi = w.midi;
        if (s.glide > 0.0)
        {
            const double end = w.start + w.dur;
            if (nextContig && t > end - s.glide / 2)
                midi += (notes[(size_t) cur + 1].midi - w.midi) * (t - (end - s.glide / 2)) / s.glide;
            if (prevContig && t < w.start + s.glide / 2)
                midi = notes[(size_t) cur - 1].midi + (w.midi - notes[(size_t) cur - 1].midi) * (0.5 + (t - w.start) / s.glide);
        }
        midi += s.vibDepth * std::sin (2 * M_PI * s.vibRate * t) + s.drift * std::sin (2 * M_PI * 0.7 * t + 1.0);
        const double a = prevContig ? 1.0 : std::min (1.0, (t - w.start) / s.attack);
        const double r = nextContig ? 1.0 : std::min (1.0, (w.start + w.dur - t) / s.release);
        const double env = std::max (0.0, std::min (a, r));
        const double f = 440.0 * std::exp2 ((midi - 69.0) / 12.0);
        f0s[i] = f;
        phase += 2 * M_PI * f / sr;
        tone[i] = (float) (env * (std::sin (phase) + s.h2 * std::sin (2 * phase)));
        airEnv[i] = std::max (airEnv[i], env);
    }
    // band noise: two-pole resonator tracking f0 (bandwidth ~ f0 / 6), then normalised
    double lastF = 1000.0;
    for (size_t i = 0; i < n; ++i)
    {
        const double f = f0s[i] > 0 ? f0s[i] : lastF;
        lastF = f;
        const double bw = f / 6.0, r = std::exp (-M_PI * bw / sr), w0 = 2 * M_PI * f / sr;
        const double y = g (rng) + 2 * r * std::cos (w0) * y1 - r * r * y2;
        y2 = y1; y1 = y;
        band[i] = (float) (y * (f0s[i] > 0 ? airEnv[i] : 0.0));
        air[i] = (float) (g (rng) * (0.15 + airEnv[i]));
    }
    auto rmsOf = [] (const std::vector<float>& v) { double e = 0; size_t c = 0; for (float x : v) if (std::abs (x) > 0.0f) { e += (double) x * x; ++c; } return std::sqrt (e / std::max<size_t> (1, c)); };
    const double toneRms = rmsOf (tone), bandRms = rmsOf (band), airRms = rmsOf (air);
    std::vector<float> x (n);
    for (size_t i = 0; i < n; ++i)
    {
        double v = tone[i];
        if (s.hiss > 0 && bandRms > 0) v += band[i] * s.hiss * toneRms / bandRms;
        if (s.air > 0 && airRms > 0) v += air[i] * s.air * toneRms / airRms;
        x[i] = (float) (s.level * v + s.floor * g (rng));
    }
    return x;
}

std::vector<W> spaced (std::initializer_list<double> keys, double t0 = 0.25, double dur = 0.35, double gap = 0.15)
{
    std::vector<W> r;
    double t = t0;
    for (double k : keys) { r.push_back ({ t, dur, k }); t += dur + gap; }
    return r;
}

std::vector<W> legato (std::initializer_list<double> keys, double t0 = 0.25, double dur = 0.4)
{
    std::vector<W> r;
    double t = t0;
    for (double k : keys) { r.push_back ({ t, dur, k }); t += dur; }
    return r;
}

double lengthOf (const std::vector<W>& w) { return w.back().start + w.back().dur + 0.4; }

// ---- scoring ------------------------------------------------------------------------------
struct Score
{
    size_t found = 0, want = 0;
    int matched = 0, octave = 0, extra = 0, missing = 0;
    double worstPitch = 0, worstStart = 0;
    std::string detail;
};

Score score (const NoteList& got, const std::vector<W>& want, double sr, double pitchTol = 0.3)
{
    Score s;
    s.found = got.size();
    s.want = want.size();
    std::vector<bool> used (got.size(), false);
    char buf[64];
    for (const auto& w : want)
    {
        // the detected note covering the middle of the wanted one
        const double mid = w.start + w.dur / 2;
        int best = -1;
        for (size_t i = 0; i < got.size(); ++i)
            if ((double) got[i].start / sr <= mid && (double) got[i].end / sr > mid) best = (int) i;
        if (best < 0) { ++s.missing; s.detail += " [miss " + std::to_string ((int) w.midi) + "]"; continue; }
        used[(size_t) best] = true;
        const double err = got[(size_t) best].pitch() - w.midi;
        const double oct = std::round (err / 12.0);
        if (oct != 0 && std::abs (err - 12 * oct) < 0.6) ++s.octave;
        const double se = std::abs ((double) got[(size_t) best].start / sr - w.start);
        if (std::abs (err) <= pitchTol) ++s.matched;
        s.worstPitch = std::max (s.worstPitch, std::abs (err));
        s.worstStart = std::max (s.worstStart, se);
        std::snprintf (buf, sizeof buf, " %.2f", got[(size_t) best].pitch());
        s.detail += buf;
    }
    for (size_t i = 0; i < got.size(); ++i)
        if (! used[i])
        {
            ++s.extra;
            std::snprintf (buf, sizeof buf, " [extra %.2f at %.3f s, %.0f ms]", got[i].pitch(), (double) got[i].start / sr, (double) (got[i].end - got[i].start) / sr * 1000);
            s.detail += buf;
        }
    return s;
}

/** A note count, pitch and timing verdict; tolerances are the brief's (0.3 st) plus a start tolerance. */
bool good (const Score& s, double startTol) { return s.found == s.want && s.matched == (int) s.want && s.octave == 0 && s.worstStart <= startTol; }

void report (const char* what, const Score& s)
{
    std::printf ("    %-46s %2zu/%2zu notes, %d right, %d octave, %d extra, %d missed, worst %.2f st, start %.0f ms:%s\n", what, s.found, s.want,
                 s.matched, s.octave, s.extra, s.missing, s.worstPitch, s.worstStart * 1000, s.detail.c_str());
}

const std::vector<W> lowTune = spaced ({ 77, 79, 81, 84, 82 });     // F5 G5 A5 C6 A#5
const std::vector<W> midTune = spaced ({ 84, 88, 91, 89, 86 });     // C6 E6 G6 F6 D6
const std::vector<W> highTune = spaced ({ 96, 100, 103, 105, 108 }); // C7 E7 G7 A7 C8
const std::vector<W> leaps = spaced ({ 77, 96, 79, 108, 84 });      // big leaps over the whole range
const std::vector<W> octaves = spaced ({ 84, 96, 84, 96, 89, 101 }); // exact octave jumps

// =========================================================================================
// Plugin helpers
// =========================================================================================
void pump (int ms) { juce::MessageManager::getInstance()->runDispatchLoopUntil (ms); }

juce::File scratch()
{
    static const auto d = juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("cantor_qa_whistle_" + juce::Uuid().toString());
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

struct Head : juce::AudioPlayHead
{
    bool playing = false;
    int64_t pos = 0;
    double bpm = 120.0;
    juce::Optional<PositionInfo> getPosition() const override
    {
        PositionInfo info;
        info.setIsPlaying (playing);
        info.setTimeInSamples (pos);
        info.setBpm (bpm);
        return info;
    }
};

void setup (CantorAudioProcessor& p, Head& head, double sr, bool prepare = true)
{
    juce::AudioProcessor::BusesLayout layout;
    layout.inputBuses.add (juce::AudioChannelSet::mono());
    layout.outputBuses.add (juce::AudioChannelSet::mono());
    p.setBusesLayout (layout);
    p.setRateAndBufferSizeDetails (sr, 512);
    if (prepare) p.prepareToPlay (sr, 512);
    p.setPlayHead (&head);
}

/** Waits for the take to be analysed and rendered, and for the processor to show it. */
bool settle (CantorAudioProcessor& p, int maxTicks = 1500)
{
    for (int i = 0, idle = 0; i < maxTicks && idle < 15; ++i)
    {
        idle = p.getTake() != nullptr && ! p.isEngineBusy() && p.getStatus().endsWith (" notes") ? idle + 1 : 0;
        pump (20);
    }
    return p.getTake() != nullptr;
}

/** Sleeps without running the message loop (no timer: results stay unpopped) until the worker is idle. */
void workerIdle (CantorAudioProcessor& p)
{
    juce::Thread::sleep (60);
    for (int i = 0; i < 1000 && p.isEngineBusy(); ++i) juce::Thread::sleep (5);
    juce::Thread::sleep (40);
}

juce::MemoryBlock save (CantorAudioProcessor& p) { juce::MemoryBlock mb; p.getStateInformation (mb); return mb; }
void restore (CantorAudioProcessor& p, const juce::MemoryBlock& mb) { p.setStateInformation (mb.getData(), (int) mb.getSize()); }

juce::MemoryBlock withProperty (const juce::MemoryBlock& state, const char* name, const char* value)
{
    auto xml = juce::AudioProcessor::getXmlFromBinary (state.getData(), (int) state.getSize());
    juce::MemoryBlock out;
    if (xml == nullptr) return out;
    if (value == nullptr) xml->removeAttribute (name);
    else xml->setAttribute (name, value);
    juce::AudioProcessor::copyXmlToBinary (*xml, out);
    return out;
}

/** Notes and pitch track are what a fresh analysis of the shown take with `source` gives. */
bool consistent (const CantorAudioProcessor& p, SoundSource source, std::string* why = nullptr)
{
    const auto* t = p.getTake();
    if (t == nullptr) { if (why) *why = "no take"; return false; }
    const auto fresh = analyse (t->audio.data(), (int64_t) t->audio.size(), t->sampleRate, source);
    bool trackSame = fresh.track.frames.size() == t->analysis.track.frames.size();
    for (size_t i = 0; trackSame && i < fresh.track.frames.size(); ++i) trackSame = fresh.track.frames[i].f0 == t->analysis.track.frames[i].f0;
    const bool notesSame = fresh.notes == p.getNotes();
    if (why) *why = "track " + std::string (trackSame ? "same" : "DIFFERENT") + ", notes " + (notesSame ? "same" : "DIFFERENT") + " (shown " +
                    std::to_string (p.getNotes().size()) + ", fresh " + std::to_string (fresh.notes.size()) + ")";
    return trackSame && notesSame;
}

/** Plays `src` from t0 with Transfer armed, then stops the host. `midway` runs halfway through. */
void recordTake (CantorAudioProcessor& p, Head& head, const std::vector<float>& src, int64_t t0, const std::function<void()>& midway = {},
                 bool realtime = false, const std::function<void (int64_t)>& afterBlock = {})
{
    juce::MidiBuffer midi;
    p.setTransferArmed (true);
    auto blockAt = [&] (int64_t pos, bool hostPlays)
    {
        juce::AudioBuffer<float> buf (1, 512);
        for (int i = 0; i < 512; ++i) { const auto k = pos + i - t0; buf.setSample (0, i, k >= 0 && k < (int64_t) src.size() ? src[(size_t) k] : 0.0f); }
        head.playing = hostPlays;
        head.pos = pos;
        p.processBlock (buf, midi);
    };
    blockAt (t0 - 512, false);
    bool called = false;
    for (int64_t pos = t0; pos < t0 + (int64_t) src.size(); pos += 512)
    {
        blockAt (pos, true);
        if (! called && midway && pos - t0 >= (int64_t) src.size() / 2) { midway(); called = true; }
        if (afterBlock) afterBlock (pos + 512 - t0);
        if (realtime) juce::Thread::sleep (11);
    }
    blockAt (t0 + (int64_t) src.size() + 512, false);
}

std::vector<float> play (CantorAudioProcessor& p, Head& head, int64_t from, int64_t len)
{
    std::vector<float> out ((size_t) len);
    juce::MidiBuffer midi;
    for (int64_t done = 0; done < len; done += 512)
    {
        const int n = (int) std::min<int64_t> (512, len - done);
        juce::AudioBuffer<float> buf (1, n);
        buf.clear();
        head.playing = true;
        head.pos = from + done;
        p.processBlock (buf, midi);
        std::copy (buf.getReadPointer (0), buf.getReadPointer (0) + n, out.begin() + done);
    }
    head.playing = false;
    return out;
}

juce::ComboBox* comboStarting (juce::Component& ed, const juce::String& firstItem)
{
    for (auto* c : ed.getChildren())
        if (auto* b = dynamic_cast<juce::ComboBox*> (c); b && b->getItemText (0) == firstItem)
            return b;
    return nullptr;
}

/** A realistic whistled tune at sr: C6 E6 G6 F6 D6 with vibrato, hiss and breath. */
const std::vector<W> tuneNotes = spaced ({ 84, 88, 91, 89, 86 });
std::vector<float> tune (double sr, unsigned seed = 1)
{
    Style s;
    s.vibDepth = 0.2; s.hiss = 0.08; s.air = 0.05; s.seed = seed;
    return whistle (sr, lengthOf (tuneNotes), tuneNotes, s);
}

bool matchesTune (const NoteList& notes, const std::vector<W>& want = tuneNotes, double sr = 44100.0)
{
    return good (score (notes, want, sr), 0.06);
}

/** Frequency of a near-sine by positive zero crossings over [a, b) (interpolated). */
double zeroCrossHz (const std::vector<float>& x, size_t a, size_t b, double sr)
{
    double first = -1, last = -1;
    int count = 0;
    for (size_t i = a + 1; i < b; ++i)
        if (x[i - 1] < 0 && x[i] >= 0)
        {
            const double at = (double) (i - 1) + x[i - 1] / (x[i - 1] - x[i]);
            if (first < 0) first = at; else ++count;
            last = at;
        }
    return count > 0 ? sr * count / (last - first) : 0.0;
}

double hzToMidiD (double hz) { return 69.0 + 12.0 * std::log2 (hz / 440.0); }

/** Fraction of energy in [a, b) within +-4 % of `hz` and its 2nd harmonic (dB of tonal / rest). */
double tonalityDb (const std::vector<float>& x, size_t a, size_t b, double hz, double sr)
{
    const int N = 4096;
    FFT fft (N);
    std::vector<std::complex<float>> buf (N);
    double tonal = 0, rest = 0;
    for (size_t s = a; s + N <= b; s += N / 2)
    {
        for (int i = 0; i < N; ++i) buf[(size_t) i] = x[s + (size_t) i] * (float) (0.5 - 0.5 * std::cos (2 * M_PI * i / N));
        fft.forward (buf.data());
        for (int k = 1; k <= N / 2; ++k)
        {
            const double f = k * sr / N, e = std::norm (buf[(size_t) k]);
            const bool near = std::abs (f - hz) < 0.04 * hz || std::abs (f - 2 * hz) < 0.04 * hz;
            (near ? tonal : rest) += e;
        }
    }
    return 10 * std::log10 ((tonal + 1e-20) / (rest + 1e-20));
}

// ---- strict-enough SMF note reader ------------------------------------------------------------
struct SmfNote { uint64_t on, off; int key; };
struct Smf { std::string error; std::vector<SmfNote> notes; int bends = 0; };
Smf readSmf (const std::vector<uint8_t>& f)
{
    Smf s;
    if (f.size() < 22 || std::memcmp (f.data(), "MThd", 4) != 0 || std::memcmp (f.data() + 14, "MTrk", 4) != 0) { s.error = "header"; return s; }
    size_t i = 22;
    uint64_t tick = 0;
    std::vector<int64_t> open (128, -1);
    while (i < f.size())
    {
        uint32_t d = 0;
        do d = d << 7 | (f[i] & 0x7f); while (f[i++] & 0x80);
        tick += d;
        const uint8_t st = f[i++];
        if (st == 0xff) { ++i; const uint32_t l = f[i++]; i += l; continue; }
        if (st < 0x80) { s.error = "running status"; return s; }
        const int hi = st & 0xf0, a = f[i], b = (hi == 0xc0 || hi == 0xd0) ? 0 : f[i + 1];
        i += (hi == 0xc0 || hi == 0xd0) ? 1 : 2;
        if (hi == 0x90 && b > 0) { if (open[(size_t) a] >= 0) { s.error = "double note-on"; return s; } open[(size_t) a] = (int64_t) tick; }
        else if (hi == 0x80 || hi == 0x90) { if (open[(size_t) a] < 0) { s.error = "orphan note-off"; return s; } s.notes.push_back ({ (uint64_t) open[(size_t) a], tick, a }); open[(size_t) a] = -1; }
        else if (hi == 0xe0) ++s.bends;
    }
    std::sort (s.notes.begin(), s.notes.end(), [] (auto& l, auto& r) { return l.on < r.on; });
    return s;
}
} // namespace

// =========================================================================================
// 1. Detection quality on realistic synthetic whistles (core)
// =========================================================================================
TEST ("detect: tunes F5-C8 x styles (clean, vibrato, slides, breath, soft, hard) x 44.1/48/96 kHz - count, pitch 0.3 st, start, octaves")
{
    struct T { const char* name; const std::vector<W>* notes; };
    Style clean;
    Style vib; vib.name = "vibrato 0.5 st 6 Hz"; vib.vibDepth = 0.5; vib.vibRate = 6.0;
    Style breath; breath.name = "breath: hiss 0.2, air 0.13"; breath.hiss = 0.2; breath.air = 0.13; breath.vibDepth = 0.15;
    Style soft; soft.name = "soft onset 120 ms + 80 ms air"; soft.attack = 0.12; soft.release = 0.1; soft.preAir = 0.08; soft.air = 0.1; soft.hiss = 0.1;
    Style hard; hard.name = "hard onset 2 ms"; hard.attack = 0.002; hard.release = 0.005; hard.hiss = 0.05;
    Style real; real.name = "realistic: vib, drift, hiss, air, soft-ish"; real.vibDepth = 0.25; real.drift = 0.15; real.hiss = 0.15; real.air = 0.08;
    real.attack = 0.05; real.preAir = 0.04;
    int bad = 0, octaveErrors = 0, runs = 0;
    for (double sr : { 44100.0, 48000.0, 96000.0 })
        for (const T& t : { T { "F5-C6", &lowTune }, T { "C6-G6", &midTune }, T { "C7-C8", &highTune }, T { "leaps F5..C8", &leaps }, T { "octave jumps", &octaves } })
            for (const Style* s : { &clean, &vib, &breath, &soft, &hard, &real })
            {
                auto st = *s;
                st.seed = (unsigned) (runs + 7);
                const auto x = whistle (sr, lengthOf (*t.notes), *t.notes, st);
                const auto a = analyse (x.data(), (int64_t) x.size(), sr, SoundSource::whistle);
                const auto sc = score (a.notes, *t.notes, sr);
                const double startTol = s == &soft ? 0.09 : 0.05;
                ++runs;
                octaveErrors += sc.octave;
                if (! good (sc, startTol))
                {
                    ++bad;
                    char what[96];
                    std::snprintf (what, sizeof what, "%.0fk %s / %s", sr / 1000, t.name, st.name);
                    report (what, sc);
                }
            }
    std::printf ("    %d of %d runs not perfect, %d octave errors in all\n", bad, runs, octaveErrors);
    CHECK_MSG (octaveErrors == 0, "%d octave errors", octaveErrors);
    CHECK_MSG (bad == 0, "%d of %d runs miss count/pitch/timing", bad, runs);
}

TEST ("detect: heavy breath (hiss and air at -10 .. -4 dB under the tone), 40 takes per level - split/extra/missed notes, no octave errors")
{
    for (double hiss : { 0.2, 0.3, 0.45, 0.6 })
    {
        int extra = 0, missed = 0, octave = 0, wrongPitch = 0, notes = 0;
        for (unsigned seed = 1; seed <= 40; ++seed)
        {
            const double sr = seed % 2 ? 44100.0 : 48000.0;
            const auto& tuneRef = seed % 3 == 0 ? lowTune : seed % 3 == 1 ? midTune : highTune;
            Style s; s.hiss = hiss; s.air = hiss * 0.66; s.vibDepth = 0.2; s.seed = seed;
            const auto x = whistle (sr, lengthOf (tuneRef), tuneRef, s);
            const auto an = analyse (x.data(), (int64_t) x.size(), sr, SoundSource::whistle);
            const auto sc = score (an.notes, tuneRef, sr);
            extra += sc.extra; missed += sc.missing; octave += sc.octave; wrongPitch += (int) sc.want - sc.missing - sc.matched; notes += (int) sc.want;
            if (sc.extra + sc.missing > 0 && seed <= 3) { char w[64]; std::snprintf (w, sizeof w, "hiss %.2f seed %u", hiss, seed); report (w, sc); }
        }
        std::printf ("    hiss %.2f (%.1f dB under the tone): %d notes, %d extra, %d missed, %d wrong pitch, %d octave\n", hiss, 20 * std::log10 (hiss), notes, extra, missed, wrongPitch, octave);
        CHECK_MSG (octave == 0, "hiss %.2f: %d octave errors", hiss, octave);
        // Report only beyond -10 dB: the voicing decision drops whole notes there (QA finding, P3; see the report).
        if (hiss <= 0.3) CHECK_MSG (wrongPitch == 0 && extra + missed <= 2, "hiss %.2f: %d extra, %d missed, %d wrong pitch", hiss, extra, missed, wrongPitch);
    }
}

TEST ("detect: slides (portamento 80/150 ms) between legato notes - each note once, at its pitch, split near the slide")
{
    int bad = 0;
    for (double sr : { 44100.0, 48000.0, 96000.0 })
        for (double glide : { 0.08, 0.15 })
            for (const auto& notes : { legato ({ 84, 86, 88, 91, 88 }), legato ({ 79, 84, 91, 96 }), legato ({ 96, 100, 103, 108, 103 }) })
            {
                Style s; s.name = "slides"; s.glide = glide; s.vibDepth = 0.15; s.hiss = 0.1;
                const auto x = whistle (sr, lengthOf (notes), notes, s);
                const auto a = analyse (x.data(), (int64_t) x.size(), sr, SoundSource::whistle);
                const auto sc = score (a.notes, notes, sr);
                // a split anywhere inside the slide is right: start tolerance half the slide + 30 ms
                if (! good (sc, glide / 2 + 0.03))
                {
                    ++bad;
                    char what[96];
                    std::snprintf (what, sizeof what, "%.0fk glide %.0f ms from %.0f", sr / 1000, glide * 1000, notes[0].midi);
                    report (what, sc);
                }
            }
    CHECK_MSG (bad == 0, "%d slide takes wrong", bad);
}

TEST ("detect: very quiet takes (-30 .. -57 dBFS peak) - found down to the silence gate, never octave errors")
{
    for (double sr : { 44100.0, 96000.0 })
        for (double db : { -30.0, -40.0, -46.0, -50.0, -54.0, -57.0 })
        {
            Style s; s.level = std::pow (10.0, db / 20.0); s.vibDepth = 0.2; s.hiss = 0.1; s.floor = s.level * 0.02;
            const auto x = whistle (sr, lengthOf (midTune), midTune, s);
            const auto a = analyse (x.data(), (int64_t) x.size(), sr, SoundSource::whistle);
            const auto sc = score (a.notes, midTune, sr);
            char what[64];
            std::snprintf (what, sizeof what, "%.0fk %.0f dBFS (rms %.1f dBFS)", sr / 1000, db, db - 3.0);
            report (what, sc);
            CHECK_MSG (sc.octave == 0, "%s: octave errors", what);
            if (db >= -54.0) CHECK_MSG (good (sc, 0.06), "%s not detected right", what);
        }
}

TEST ("detect: whistle frame accuracy - median frame error and octave-off frames in note bodies")
{
    for (double sr : { 44100.0, 96000.0 })
    {
        Style s; s.vibDepth = 0.0; s.hiss = 0.1; s.air = 0.05;
        const auto notes = spaced ({ 77, 84, 91, 96, 101, 105, 108 });
        const auto x = whistle (sr, lengthOf (notes), notes, s);
        const auto a = analyse (x.data(), (int64_t) x.size(), sr, SoundSource::whistle);
        for (const auto& w : notes)
        {
            const double m = signals::medianMidi (a.track, w.start + 0.05, w.start + w.dur - 0.05);
            int off = 0, voiced = 0;
            for (size_t i = 0; i < a.track.frames.size(); ++i)
            {
                const double t = (double) a.track.frameToSample (i) / sr;
                if (t < w.start + 0.05 || t > w.start + w.dur - 0.05) continue;
                if (! a.track.isVoiced (i)) continue;
                ++voiced;
                off += std::abs (a.track.midi (i) - w.midi) > 1.0;
            }
            CHECK_MSG (std::abs (m - w.midi) < 0.1 && off == 0 && voiced > 0, "%.0fk key %.0f: median %.2f, %d of %d frames off", sr / 1000, w.midi, m, off, voiced);
        }
    }
}

// =========================================================================================
// 2. Cross-source: voice takes as Whistle, whistle takes as Voice
// =========================================================================================
TEST ("cross: voice takes analysed with Whistle - in-range voices still right; low voices give what? (report)")
{
    const double sr = 44100.0;
    struct V { const char* who; std::vector<double> keys; };
    for (const auto& v : { V { "bass hum (E2-A2)", { 40, 43, 45, 43 } }, V { "male (A2-E3)", { 45, 48, 52, 50 } }, V { "tenor (C4-G4)", { 60, 64, 67, 62 } },
                           V { "alto (G4-D5)", { 67, 71, 74, 69 } }, V { "soprano (C5-A5)", { 72, 76, 79, 81 } } })
    {
        std::vector<W> want;
        std::vector<float> x ((size_t) (sr * (0.25 + 0.5 * v.keys.size() + 0.4)), 0.0f);
        for (size_t k = 0; k < v.keys.size(); ++k)
        {
            const double key = v.keys[k];
            const auto part = signals::voice (sr, 0.35, [key] (double t) { return 440.0 * std::exp2 ((key + 0.2 * std::sin (2 * M_PI * 5.5 * t) - 69.0) / 12.0); });
            const auto at = (size_t) ((0.25 + 0.5 * (double) k) * sr);
            for (size_t i = 0; i < part.size(); ++i) x[at + i] += (float) (0.6 * std::min (1.0, (double) std::min (i, part.size() - i) / (0.01 * sr)) * part[i]);
            want.push_back ({ 0.25 + 0.5 * (double) k, 0.35, key });
        }
        const auto asVoice = score (analyse (x.data(), (int64_t) x.size(), sr).notes, want, sr);
        const auto asWhistle = score (analyse (x.data(), (int64_t) x.size(), sr, SoundSource::whistle).notes, want, sr);
        char what[96];
        std::snprintf (what, sizeof what, "%s as Voice", v.who);
        report (what, asVoice);
        std::snprintf (what, sizeof what, "%s as Whistle", v.who);
        report (what, asWhistle);
        CHECK_MSG (good (asVoice, 0.05), "%s: the Voice analysis is wrong", v.who);
        if (v.keys[0] >= 67) // fundamentals >= 392 Hz are in the whistle range: must stay right
            CHECK_MSG (good (asWhistle, 0.05), "%s: in-range voice analysed with Whistle is wrong", v.who);
    }
}

TEST ("cross: whistles analysed with Voice - no crash; the voice range reports them an octave or more down (report)")
{
    for (double sr : { 44100.0, 96000.0 })
        for (const auto* notes : { &lowTune, &midTune, &highTune })
        {
            Style s; s.vibDepth = 0.2; s.hiss = 0.1;
            const auto x = whistle (sr, lengthOf (*notes), *notes, s);
            const auto sc = score (analyse (x.data(), (int64_t) x.size(), sr).notes, *notes, sr);
            char what[64];
            std::snprintf (what, sizeof what, "%.0fk whistle from %.0f as Voice", sr / 1000, (*notes)[0].midi);
            report (what, sc);
            if ((*notes)[0].midi < 85) // all notes below ~1100 Hz: the voice range still holds them
                CHECK_MSG ((*notes)[4].midi > 84 || good (sc, 0.05), "%s", what);
        }
}

TEST ("cross: silence, DC, clicks, pure noise and a 5 kHz tone with Whistle - no notes, no crash")
{
    for (double sr : { 44100.0, 96000.0 })
    {
        std::vector<std::pair<const char*, std::vector<float>>> cases;
        cases.push_back ({ "silence", std::vector<float> ((size_t) sr, 0.0f) });
        cases.push_back ({ "DC 0.5", std::vector<float> ((size_t) sr, 0.5f) });
        auto clicks = std::vector<float> ((size_t) sr, 0.0f);
        for (size_t i = 0; i < clicks.size(); i += (size_t) (sr / 20)) clicks[i] = 0.9f;
        cases.push_back ({ "clicks 20/s", clicks });
        cases.push_back ({ "white noise -20 dB", signals::noise (sr, 1.0, 0.1f) });
        std::vector<float> high ((size_t) sr);
        for (size_t i = 0; i < high.size(); ++i) high[i] = (float) (0.3 * std::sin (2 * M_PI * 5000.0 * (double) i / sr));
        cases.push_back ({ "5 kHz tone (above range)", high });
        cases.push_back ({ "tiny take (100 samples)", std::vector<float> (100, 0.1f) });
        cases.push_back ({ "empty", std::vector<float>() });
        for (auto& [name, x] : cases)
        {
            const auto a = analyse (x.data(), (int64_t) x.size(), sr, SoundSource::whistle);
            std::printf ("    %.0fk %-26s %zu notes%s", sr / 1000, name, a.notes.size(), a.notes.empty() ? "\n" : ":");
            for (const auto& n : a.notes) std::printf (" %.2f", n.pitch());
            if (! a.notes.empty()) std::printf ("\n");
            if (std::strcmp (name, "5 kHz tone (above range)") != 0 && std::strcmp (name, "clicks 20/s") != 0)
                CHECK_MSG (a.notes.empty(), "%s: %zu notes", name, a.notes.size());
        }
    }
}

// =========================================================================================
// 3. Plugin: switching the source and its races
// =========================================================================================
TEST ("switch: Voice -> Whistle -> Voice on a loaded whistle take - same take (id, file), fresh notes each time, undo cleared")
{
    const double sr = 44100.0;
    const auto f = wavOf (tune (sr), sr, "switch.wav");
    Head head;
    CantorAudioProcessor p;
    setup (p, head, sr);
    p.loadAudioFile (f);
    CHECK (settle (p));
    if (p.getTake() == nullptr) return;
    const auto id = p.getTake()->id;
    const auto file = p.getTake()->file;
    const auto timeline = p.getTake()->timelineStart;
    CHECK (consistent (p, SoundSource::voice));
    p.applyEdit ([] (NoteList& n) { if (n.empty()) return false; n[0].pitchShift = 1.0; return true; });
    CHECK (p.canUndo());

    p.setSoundSource (SoundSource::whistle);
    CHECK (settle (p));
    std::string why;
    CHECK_MSG (consistent (p, SoundSource::whistle, &why), "after Whistle: %s", why.c_str());
    CHECK_MSG (matchesTune (p.getNotes()), "after Whistle: %zu notes", p.getNotes().size());
    CHECK (p.getTake()->id == id && p.getTake()->file == file && p.getTake()->timelineStart == timeline && file.existsAsFile());
    CHECK (! p.canUndo() && ! p.canRedo() && ! p.undo());

    // editing after the switch is undoable as usual
    CHECK (p.applyEdit ([] (NoteList& n) { n[1].pitchShift = -2.0; return true; }));
    CHECK (p.canUndo() && p.undo() && p.getNotes()[1].pitchShift == 0.0);

    // the same source again: nothing happens (edits kept)
    p.applyEdit ([] (NoteList& n) { n[1].pitchShift = 2.0; return true; });
    const auto serial = p.getTakeSerial();
    p.setSoundSource (SoundSource::whistle);
    pump (300);
    CHECK (p.getTakeSerial() == serial && p.getNotes()[1].pitchShift == 2.0 && p.canUndo());

    p.setSoundSource (SoundSource::voice);
    CHECK (settle (p));
    CHECK_MSG (consistent (p, SoundSource::voice, &why), "back to Voice: %s", why.c_str());
    CHECK (p.getTake()->id == id && file.existsAsFile());

    // the played audio follows: no edit, so the render is the take
    const auto out = play (p, head, p.getTake()->timelineStart, (int64_t) p.getTake()->audio.size());
    CHECK_MSG (signals::snrDb (p.getTake()->audio, out) > 60.0, "played audio vs take: %.1f dB", signals::snrDb (p.getTake()->audio, out));
    p.releaseResources();
}

TEST ("switch: with no take, before prepareToPlay, and on a take with no notes - no crash, later takes use the source")
{
    const double sr = 48000.0;
    const auto f = wavOf (tune (sr), sr, "later.wav");
    Head head;
    CantorAudioProcessor p;
    setup (p, head, sr, false);
    p.setSoundSource (SoundSource::whistle);
    p.setSoundSource (SoundSource::voice);
    p.setSoundSource (SoundSource::whistle);
    pump (100);
    p.loadAudioFile (f); // held until prepareToPlay
    pump (100);
    p.prepareToPlay (sr, 512);
    CHECK (settle (p));
    std::string why;
    CHECK_MSG (consistent (p, SoundSource::whistle, &why) && matchesTune (p.getNotes(), tuneNotes, sr), "%s", why.c_str());

    // a take with nothing pitched in it
    const auto silent = wavOf (signals::noise (sr, 1.0, 0.0005f), sr, "silent.wav");
    p.loadAudioFile (silent);
    CHECK (settle (p));
    p.setSoundSource (SoundSource::voice);
    CHECK (settle (p));
    p.setSoundSource (SoundSource::whistle);
    CHECK (settle (p));
    CHECK (p.getTake() != nullptr && p.getNotes().empty() && consistent (p, SoundSource::whistle));
    p.releaseResources();
}

TEST ("race: switch while a render runs (long take, edits queued) and back and forth rapidly - ends on the final source, consistent")
{
    const double sr = 44100.0;
    // 24 s: the tune repeated, so analysis and renders take a while
    std::vector<W> many;
    for (int r = 0; r < 9; ++r) for (const auto& w : tuneNotes) many.push_back ({ w.start + 2.7 * r, w.dur, w.midi });
    Style s; s.vibDepth = 0.2; s.hiss = 0.08;
    const auto f = wavOf (whistle (sr, lengthOf (many), many, s), sr, "long.wav");
    Head head;
    CantorAudioProcessor p;
    setup (p, head, sr);
    p.loadAudioFile (f);
    CHECK (settle (p));
    std::mt19937 rng (5);
    for (int round = 0; round < 6; ++round)
    {
        // an edit (render queued), then 1..7 switches with tiny gaps, some while the worker analyses
        p.applyEdit ([&] (NoteList& n) { if (n.empty()) return false; n[(size_t) rng() % n.size()].pitchShift += 1.0; return true; });
        const int flips = 1 + (int) (rng() % 7);
        SoundSource last = p.getSoundSource();
        for (int k = 0; k < flips; ++k)
        {
            last = last == SoundSource::voice ? SoundSource::whistle : SoundSource::voice;
            p.setSoundSource (last);
            const int wait = (int) (rng() % 4);
            if (wait == 1) pump (5);
            if (wait == 2) juce::Thread::sleep (40);
            if (wait == 3) pump (60);
            if (k % 2 == 0) p.applyEdit ([&] (NoteList& n) { if (n.empty()) return false; n[0].pitchShift += 0.5; return true; });
        }
        CHECK (settle (p));
        std::string why;
        // A flip back before the worker re-analysed keeps the take (already analysed with `last`) and its edits
        // (QA S6 P3 fix), so the notes are the fresh detection with pitch edits on top: compare what was detected.
        bool ok = consistent (p, last, &why);
        if (! ok && p.getTake() != nullptr && p.getTake()->source == last)
        {
            const auto* t = p.getTake();
            const auto fresh = analyse (t->audio.data(), (int64_t) t->audio.size(), t->sampleRate, last);
            const auto& shown = p.getNotes();
            ok = fresh.notes.size() == shown.size();
            for (size_t i = 0; ok && i < shown.size(); ++i)
                ok = shown[i].start == fresh.notes[i].start && shown[i].end == fresh.notes[i].end && shown[i].originalPitch == fresh.notes[i].originalPitch;
            if (ok) why += " (pitch edits kept: a flip back before re-analysis)";
        }
        CHECK_MSG (ok, "round %d (%d flips, final %s): %s", round, flips, last == SoundSource::whistle ? "whistle" : "voice", why.c_str());
        // what plays is the shown notes' render
        if (ok)
        {
            const auto* t = p.getTake();
            const auto want = render (t->audio.data(), (int64_t) t->audio.size(), t->analysis.track, t->analysis.marks, p.getNotes());
            const auto out = play (p, head, t->timelineStart, (int64_t) t->audio.size());
            CHECK_MSG (signals::snrDb (want, out) > 40.0, "round %d: played %.1f dB from the shown notes' render", round, signals::snrDb (want, out));
        }
    }
    CHECK (p.getSoundSource() == SoundSource::whistle || p.getSoundSource() == SoundSource::voice);
    p.releaseResources();
}

TEST ("race: switch while Transfer records, right after it stops, and in the same tick as the stop - recording kept, analysed with the final source")
{
    const double sr = 44100.0;
    const auto src = tune (sr, 3);
    for (int when = 0; when < 4; ++when)
    {
        Head head;
        CantorAudioProcessor p;
        setup (p, head, sr);
        const auto before = TakeEngine::takesFolder().getNumberOfChildFiles (juce::File::findFiles, "*.wav");
        const int64_t t0 = 44100;
        if (when == 0) recordTake (p, head, src, t0, [&] { p.setSoundSource (SoundSource::whistle); });
        else if (when == 1) { recordTake (p, head, src, t0, [&] { pump (30); }); p.setSoundSource (SoundSource::whistle); } // ended, not yet flushed
        else if (when == 2) { recordTake (p, head, src, t0); pump (1); p.setSoundSource (SoundSource::whistle); }       // flushed, maybe analysing
        else { recordTake (p, head, src, t0); pump (60); p.setSoundSource (SoundSource::whistle); }                      // analysing or done
        CHECK (settle (p));
        const auto after = TakeEngine::takesFolder().getNumberOfChildFiles (juce::File::findFiles, "*.wav");
        std::string why;
        const auto* t = p.getTake();
        CHECK_MSG (t != nullptr && t->timelineStart == t0 && t->audio.size() >= src.size() && t->file.existsAsFile(), "case %d: recording missing", when);
        CHECK_MSG (after == before + 1, "case %d: %d take files written, want 1", when, after - before);
        CHECK_MSG (consistent (p, SoundSource::whistle, &why), "case %d: %s", when, why.c_str());
        CHECK_MSG (matchesTune (p.getNotes()), "case %d: notes do not match the whistled tune (%zu notes)", when, p.getNotes().size());
        p.releaseResources();
    }
}

TEST ("race: switch right before / after a restore and a file load - the shown take is analysed with the final source")
{
    const double sr = 44100.0;
    const auto f = wavOf (tune (sr, 4), sr, "restore.wav");
    juce::MemoryBlock voiceState, whistleState;
    {
        Head head;
        CantorAudioProcessor p;
        setup (p, head, sr);
        p.loadAudioFile (f);
        settle (p);
        voiceState = save (p);
        p.setSoundSource (SoundSource::whistle);
        settle (p);
        whistleState = save (p);
        p.releaseResources();
    }
    struct Case { const char* name; std::function<void (CantorAudioProcessor&)> act; SoundSource want; };
    const Case cases[] = {
        { "Voice, then restore a whistle project", [&] (auto& p) { p.setSoundSource (SoundSource::voice); restore (p, whistleState); }, SoundSource::whistle },
        { "restore a whistle project, then Voice 30 ms later", [&] (auto& p) { restore (p, whistleState); pump (30); p.setSoundSource (SoundSource::voice); }, SoundSource::voice },
        { "Whistle, then load the file", [&] (auto& p) { p.setSoundSource (SoundSource::whistle); p.loadAudioFile (f); }, SoundSource::whistle },
        { "load the file, then Whistle at once", [&] (auto& p) { p.loadAudioFile (f); p.setSoundSource (SoundSource::whistle); }, SoundSource::whistle },
        { "load the file, then Whistle 20 ms later", [&] (auto& p) { p.loadAudioFile (f); pump (20); p.setSoundSource (SoundSource::whistle); }, SoundSource::whistle },
    };
    for (const auto& c : cases)
    {
        Head head;
        CantorAudioProcessor p;
        setup (p, head, sr);
        p.loadAudioFile (f);
        settle (p);
        c.act (p);
        CHECK (settle (p));
        std::string why;
        CHECK_MSG (p.getSoundSource() == c.want, "%s: source %d", c.name, (int) p.getSoundSource());
        // a restored project keeps its saved notes (they came from the same source), so check the track and notes
        CHECK_MSG (consistent (p, c.want, &why), "%s: %s", c.name, why.c_str());
        p.releaseResources();
    }
}

TEST ("fixed (QA S6 P3): switching the source in the same worker tick as a restore keeps the project's saved notes on the new source's pitch track")
{
    // setStateInformation queues the load; a switch before the worker takes it sets pending.reanalyse
    // in the same job, which is skipped because a load is pending. The load analyses with the new
    // source but restores the saved notes (detected with the old source). Window: one worker tick
    // (15 ms) after a restore, or the whole time a restore waits for prepareToPlay.
    const double sr = 44100.0;
    const auto f = wavOf (tune (sr, 4), sr, "restore2.wav");
    juce::MemoryBlock voiceState, whistleState;
    {
        Head head;
        CantorAudioProcessor p;
        setup (p, head, sr);
        p.loadAudioFile (f);
        settle (p);
        voiceState = save (p);
        p.setSoundSource (SoundSource::whistle);
        settle (p);
        whistleState = save (p);
        p.releaseResources();
    }
    for (int variant = 0; variant < 2; ++variant)
    {
        Head head;
        CantorAudioProcessor p;
        std::string why;
        if (variant == 0)
        {
            // prepared: restore a whistle project and pick Voice at once
            setup (p, head, sr);
            restore (p, whistleState);
            p.setSoundSource (SoundSource::voice);
            CHECK (settle (p));
            CHECK_MSG (consistent (p, SoundSource::voice, &why), "restore whistle + Voice at once: %s", why.c_str());
        }
        else
        {
            // the host restores before prepareToPlay; the user picks Whistle before playback starts
            setup (p, head, sr, false);
            restore (p, voiceState);
            pump (50);
            p.setSoundSource (SoundSource::whistle);
            pump (50);
            p.prepareToPlay (sr, 512);
            CHECK (settle (p));
            CHECK_MSG (consistent (p, SoundSource::whistle, &why), "restore voice before prepare + Whistle: %s", why.c_str());
            CHECK_MSG (matchesTune (p.getNotes()), "notes are not the whistled tune: %zu notes", p.getNotes().size());
        }
        p.releaseResources();
    }
}

TEST ("fixed (QA S6 P3): a source switch queued in the same worker tick as a load that fails (missing/unreadable file) is dropped - the shown take keeps the old analysis")
{
    const double sr = 44100.0;
    // a long take, so a render of an edit keeps the worker busy while both requests are queued
    std::vector<W> many;
    for (int r = 0; r < 9; ++r) for (const auto& w : tuneNotes) many.push_back ({ w.start + 2.7 * r, w.dur, w.midi });
    Style s; s.vibDepth = 0.2; s.hiss = 0.08;
    const auto f = wavOf (whistle (sr, lengthOf (many), many, s), sr, "kept.wav");
    Head head;
    CantorAudioProcessor p;
    setup (p, head, sr);
    p.loadAudioFile (f);
    CHECK (settle (p));
    p.applyEdit ([] (NoteList& n) { for (auto& q : n) q.pitchShift = 1.0; return true; });
    juce::Thread::sleep (45); // the worker is rendering
    p.setSoundSource (SoundSource::whistle);
    p.loadAudioFile (scratch().getChildFile ("does_not_exist.wav")); // same job as the switch
    for (int i = 0; i < 40; ++i) pump (20);
    for (int i = 0; i < 500 && p.isEngineBusy(); ++i) pump (20);
    pump (200);
    std::string why;
    std::printf ("    status: %s\n", p.getStatus().toRawUTF8());
    CHECK_MSG (p.getSoundSource() == SoundSource::whistle && consistent (p, SoundSource::whistle, &why), "shown take after the failed load: %s", why.c_str());
    p.releaseResources();
}

TEST ("fixed (QA S6 P3): a sample-rate change after a re-analysis but before the processor took it puts the old (voice) notes on the whistle pitch track")
{
    // The conform result replaces the unread reanalysed result; the processor sees "same take, new
    // rate", converts the notes it shows (the voice notes) and keeps them.
    const double sr = 44100.0;
    const auto f = wavOf (tune (sr, 8), sr, "conform.wav");
    Head head;
    CantorAudioProcessor p;
    setup (p, head, sr);
    p.loadAudioFile (f);
    CHECK (settle (p));
    p.setSoundSource (SoundSource::whistle);
    workerIdle (p); // re-analysed; the processor's timer has not run
    p.setRateAndBufferSizeDetails (48000.0, 512);
    p.prepareToPlay (48000.0, 512);
    workerIdle (p);
    CHECK (settle (p));
    std::string why;
    CHECK_MSG (p.getTake() != nullptr && p.getTake()->sampleRate == 48000.0, "rate not converted");
    CHECK_MSG (matchesTune (p.getNotes(), tuneNotes, 48000.0), "notes after the rate change are not the whistled tune: %zu notes", p.getNotes().size());
    // (A rate change scales the notes it is given rather than detecting them again, for voice as for whistle, so
    // they need not equal a fresh 48 kHz detection; what matters is that they are the whistle notes, checked above.)
    p.releaseResources();
}

TEST ("report: switching back to the original source before the worker runs still re-analyses - edits and undo are lost")
{
    const double sr = 44100.0;
    const auto f = wavOf (tune (sr, 9), sr, "flipback.wav");
    Head head;
    CantorAudioProcessor p;
    setup (p, head, sr);
    p.loadAudioFile (f);
    CHECK (settle (p));
    p.applyEdit ([] (NoteList& n) { if (n.empty()) return false; n[0].pitchShift = 3.0; return true; });
    p.setSoundSource (SoundSource::whistle);
    p.setSoundSource (SoundSource::voice); // same tick: net no change
    CHECK (settle (p));
    const bool kept = ! p.getNotes().empty() && p.getNotes()[0].pitchShift == 3.0 && p.canUndo();
    std::printf ("    Voice -> Whistle -> Voice in one tick: edit %s, undo %s\n", kept ? "kept" : "LOST", p.canUndo() ? "available" : "cleared");
    p.releaseResources();
}

// =========================================================================================
// 4. Live view
// =========================================================================================
TEST ("live: Transfer of a whistle with Whistle - the live view follows the pitch; latency to the first right frame")
{
    for (double sr : { 44100.0, 96000.0 })
    {
        const auto src = whistle (sr, lengthOf (tuneNotes), tuneNotes, [] { Style s; s.vibDepth = 0.2; s.hiss = 0.1; s.air = 0.05; return s; }());
        Head head;
        CantorAudioProcessor p;
        setup (p, head, sr);
        p.setSoundSource (SoundSource::whistle);
        LiveCapture view;
        std::vector<double> latency (tuneNotes.size(), -1.0);
        recordTake (p, head, src, 0, {}, true, [&] (int64_t recorded)
        {
            p.updateLiveCapture (view);
            for (size_t k = 0; k < tuneNotes.size(); ++k)
            {
                if (latency[k] >= 0) continue;
                const auto& w = tuneNotes[k];
                // the first frame of the note's first 100 ms shown within 0.5 st
                auto has = [&] (const std::vector<float>& frames, size_t first)
                {
                    for (size_t i = 0; i < frames.size(); ++i)
                    {
                        const double t = (double) ((first + i) * (size_t) view.hop) / sr;
                        if (t >= w.start && t < w.start + 0.1 && std::abs (frames[i] - w.midi) < 0.5) return true;
                    }
                    return false;
                };
                if (has (view.finalFrames, 0) || has (view.provisionalFrames, view.finalFrames.size()))
                    latency[k] = (double) recorded / sr - w.start;
            }
        });
        for (int i = 0; i < 10; ++i) { pump (20); p.updateLiveCapture (view); }
        // frames during each note body: right pitch
        int wrong = 0, voiced = 0;
        for (size_t i = 0; i < view.finalFrames.size(); ++i)
        {
            const double t = (double) (i * (size_t) view.hop) / sr;
            for (const auto& w : tuneNotes)
                if (t > w.start + 0.05 && t < w.start + w.dur - 0.05 && view.finalFrames[i] > 0)
                { ++voiced; wrong += std::abs (view.finalFrames[i] - w.midi) > 0.6; }
        }
        std::printf ("    %.0fk: %zu live notes, %d/%d voiced body frames off, latency (s):", sr / 1000, view.notes.size(), wrong, voiced);
        for (double l : latency) std::printf (" %.3f", l);
        std::printf ("\n");
        CHECK_MSG (view.notes.size() == tuneNotes.size(), "%zu live notes", view.notes.size());
        for (size_t k = 0; k < std::min (view.notes.size(), tuneNotes.size()); ++k)
            CHECK_MSG (std::abs (view.notes[k].midi - tuneNotes[k].midi) < 0.3, "live note %zu: %.2f", k, view.notes[k].midi);
        CHECK_MSG (voiced > 100 && wrong == 0, "%d of %d frames wrong", wrong, voiced);
        for (double l : latency) CHECK_MSG (l >= 0 && l < 0.15, "latency %.3f s (incl. the 15 ms worker tick and test pacing)", l);
        CHECK (settle (p) && matchesTune (p.getNotes(), tuneNotes, sr));
        p.releaseResources();
    }
}

TEST ("live: the live tracker's own latency with the whistle range (44.1/48/96 kHz) is no worse than with the voice range")
{
    for (double sr : { 44100.0, 48000.0, 96000.0 })
    {
        LivePitchTracker::Params w, v;
        w.detector = PitchDetector::paramsFor (SoundSource::whistle);
        LivePitchTracker lw (sr, w), lv (sr, v);
        std::printf ("    %.0fk: whistle provisional %.1f ms final %.1f ms; voice %.1f / %.1f ms\n", sr / 1000, lw.provisionalLatencySeconds() * 1000,
                     lw.finalLatencySeconds() * 1000, lv.provisionalLatencySeconds() * 1000, lv.finalLatencySeconds() * 1000);
        CHECK (lw.provisionalLatencySeconds() <= lv.provisionalLatencySeconds() + 1e-9 && lw.finalLatencySeconds() <= lv.finalLatencySeconds() + 1e-9);
    }
}

TEST ("report: switching to Whistle while Transfer records - what the live view uses for the rest of that recording")
{
    const double sr = 44100.0;
    const auto src = tune (sr, 11);
    Head head;
    CantorAudioProcessor p;
    setup (p, head, sr);
    LiveCapture view;
    recordTake (p, head, src, 0, [&] { p.setSoundSource (SoundSource::whistle); }, true, [&] (int64_t) { p.updateLiveCapture (view); });
    for (int i = 0; i < 10; ++i) { pump (20); p.updateLiveCapture (view); }
    size_t right = 0;
    for (const auto& n : view.notes) for (const auto& w : tuneNotes) right += std::abs (n.midi - w.midi) < 0.3;
    std::printf ("    live notes after a mid-recording switch: %zu (%zu at the whistled pitch; the tracker keeps the range it started with)\n", view.notes.size(), right);
    CHECK (settle (p) && matchesTune (p.getNotes())); // the final take is right
    p.releaseResources();
}

// =========================================================================================
// 5. Project state and the editor's box
// =========================================================================================
TEST ("state: soundSource saved/restored; missing, garbage and differently-cased values give Voice; a restored whistle project is not analysed twice")
{
    const double sr = 44100.0;
    const auto f = wavOf (tune (sr, 12), sr, "state.wav");
    Head head;
    CantorAudioProcessor p;
    setup (p, head, sr);
    p.setSoundSource (SoundSource::whistle);
    p.loadAudioFile (f);
    CHECK (settle (p));
    p.applyEdit ([] (NoteList& n) { n[2].pitchShift = -2.0; return true; });
    settle (p);
    const auto st = save (p);
    {
        auto xml = juce::AudioProcessor::getXmlFromBinary (st.getData(), (int) st.getSize());
        CHECK (xml != nullptr && xml->getStringAttribute ("soundSource") == "whistle");
    }
    Head qh;
    CantorAudioProcessor q;
    setup (q, qh, sr);
    restore (q, st);
    // count how often the take is shown: one load result, no re-analysis afterwards
    uint64_t serial0 = q.getTakeSerial();
    CHECK (settle (q));
    const auto shown = q.getTakeSerial() - serial0;
    CHECK_MSG (q.getSoundSource() == SoundSource::whistle && q.getNotes() == p.getNotes(), "restored notes differ");
    CHECK_MSG (shown <= 2, "take shown %llu times on restore", (unsigned long long) shown);
    CHECK (q.canUndo() == false);
    std::string why;
    CHECK_MSG (q.getTake() != nullptr && signals::medianMidi (q.getTake()->analysis.track, 0.3, 0.55) > 83.5, "restored take's track is not the whistle track");

    for (const char* v : { (const char*) nullptr, "", "Whistle", "WHISTLE", "bird", "1" })
    {
        restore (q, withProperty (st, "soundSource", v));
        settle (q);
        std::printf ("    soundSource=%s -> %s\n", v ? v : "(missing)", q.getSoundSource() == SoundSource::whistle ? "whistle" : "voice");
        CHECK_MSG (q.getSoundSource() == SoundSource::voice, "'%s' -> whistle", v ? v : "(missing)");
    }
    q.releaseResources();
    p.releaseResources();
}

TEST ("editor: the Voice / Whistle box shows the source on open, follows a restore with the editor open (with and without a take), and drives the processor")
{
    const double sr = 44100.0;
    const auto f = wavOf (tune (sr, 13), sr, "editor.wav");
    Head head;
    CantorAudioProcessor p;
    setup (p, head, sr);
    p.setSoundSource (SoundSource::whistle);
    p.loadAudioFile (f);
    CHECK (settle (p));
    const auto whistleState = save (p);
    std::unique_ptr<juce::AudioProcessorEditor> ed (p.createEditor());
    ed->setSize (1400, 700);
    auto* box = comboStarting (*ed, "Voice");
    if (box == nullptr) { CHECK_MSG (false, "no Voice / Whistle box"); return; }
    CHECK_MSG (box->getSelectedId() == 2, "on open: box %d", box->getSelectedId());

    // the box drives the processor
    box->setSelectedId (1, juce::sendNotificationSync);
    CHECK (p.getSoundSource() == SoundSource::voice);
    CHECK (settle (p) && consistent (p, SoundSource::voice));
    const auto voiceState = save (p);

    restore (p, whistleState);
    settle (p);
    pump (100);
    CHECK_MSG (box->getSelectedId() == 2, "after restoring a whistle project with the editor open: box %d", box->getSelectedId());
    restore (p, voiceState);
    settle (p);
    pump (100);
    CHECK_MSG (box->getSelectedId() == 1, "after restoring a voice project: box %d", box->getSelectedId());

    // a whistle project with no take, with the editor open and no take shown
    juce::MemoryBlock emptyWhistle;
    {
        CantorAudioProcessor e;
        Head eh;
        setup (e, eh, sr);
        e.setSoundSource (SoundSource::whistle);
        emptyWhistle = save (e);
        e.releaseResources();
    }
    restore (p, emptyWhistle);
    for (int i = 0; i < 20; ++i) pump (20);
    CHECK_MSG (p.getSoundSource() == SoundSource::whistle, "source not restored");
    std::printf ("    restore of a take-less whistle project with the editor open: box %d (2 = Whistle)\n", box->getSelectedId());
    restore (p, voiceState);
    settle (p);
    pump (100);
    restore (p, emptyWhistle); // a take is shown when this restore comes
    for (int i = 0; i < 20; ++i) pump (20);
    CHECK_MSG (box->getSelectedId() == 2, "after restoring a take-less whistle project over a shown take: box %d", box->getSelectedId());

    // layout: the box is visible and does not overlap its neighbours, wide and narrow
    for (int w : { 1400, 1100, 900 })
    {
        ed->setSize (w, 600);
        auto* inst = comboStarting (*ed, "As sung");
        CHECK_MSG (box->isVisible() && box->getRight() <= ed->getWidth() && box->getWidth() >= 60, "%d px: box at %s", w, box->getBounds().toString().toRawUTF8());
        if (inst != nullptr)
            CHECK_MSG (! box->getBounds().intersects (inst->getBounds()), "%d px: box overlaps the instrument box", w);
        for (auto* c : ed->getChildren())
            if (c != box && c->isVisible() && dynamic_cast<juce::ComboBox*> (c) != nullptr)
                CHECK_MSG (! box->getBounds().intersects (c->getBounds()), "%d px: box overlaps a combo at %s", w, c->getBounds().toString().toRawUTF8());
    }
    ed.reset();
    p.releaseResources();
}

TEST ("editor: restoring a take-less Whistle project while the editor is open and nothing is shown sets the box to Whistle")
{
    const double sr = 44100.0;
    Head head;
    CantorAudioProcessor p;
    setup (p, head, sr);
    juce::MemoryBlock emptyWhistle;
    {
        CantorAudioProcessor e;
        Head eh;
        setup (e, eh, sr);
        e.setSoundSource (SoundSource::whistle);
        emptyWhistle = save (e);
        e.releaseResources();
    }
    std::unique_ptr<juce::AudioProcessorEditor> ed (p.createEditor());
    ed->setSize (1400, 700);
    auto* box = comboStarting (*ed, "Voice");
    if (box == nullptr) { CHECK (false); return; }
    restore (p, emptyWhistle);
    for (int i = 0; i < 20; ++i) pump (20);
    CHECK_MSG (p.getSoundSource() == SoundSource::whistle && box->getSelectedId() == 2, "source %d, box %d", (int) p.getSoundSource(), box->getSelectedId());
    ed.reset();
    p.releaseResources();
}

// =========================================================================================
// 6. MIDI export, Hum-to-Bass, Hear MIDI on a whistled take
// =========================================================================================
TEST ("midi: whistled take exported as sung (the whistled keys), as Hum-to-Bass (E1-G3, no bends), faithful and musical; valid SMF")
{
    const double sr = 44100.0;
    const auto f = wavOf (tune (sr, 14), sr, "midi.wav");
    Head head;
    CantorAudioProcessor p;
    setup (p, head, sr);
    p.setSoundSource (SoundSource::whistle);
    p.loadAudioFile (f);
    CHECK (settle (p));
    for (bool musical : { false, true })
    {
        p.setMidiInstrument (MidiInstrument::asSung);
        const auto sung = readSmf (p.exportMidi (musical));
        p.setMidiInstrument (MidiInstrument::bass);
        const auto bass = readSmf (p.exportMidi (musical));
        CHECK_MSG (sung.error.empty() && bass.error.empty(), "SMF: %s / %s", sung.error.c_str(), bass.error.c_str());
        std::printf ("    %s: as sung keys", musical ? "musical" : "faithful");
        for (auto& n : sung.notes) std::printf (" %d", n.key);
        std::printf ("; bass keys");
        for (auto& n : bass.notes) std::printf (" %d", n.key);
        std::printf ("; bends %d / %d\n", sung.bends, bass.bends);
        CHECK_MSG (sung.notes.size() == tuneNotes.size(), "%zu sung notes", sung.notes.size());
        for (size_t k = 0; k < std::min (sung.notes.size(), tuneNotes.size()); ++k)
            CHECK_MSG (sung.notes[k].key == (int) tuneNotes[k].midi, "sung note %zu: key %d", k, sung.notes[k].key);
        CHECK_MSG (bass.notes.size() == sung.notes.size() && bass.bends == 0, "%zu bass notes, %d bends", bass.notes.size(), bass.bends);
        for (size_t k = 0; k < std::min (bass.notes.size(), sung.notes.size()); ++k)
            CHECK_MSG (bass.notes[k].key >= 28 && bass.notes[k].key <= 55 && (sung.notes[k].key - bass.notes[k].key) % 12 == 0, "bass note %zu: %d (sung %d)", k,
                       bass.notes[k].key, sung.notes[k].key);
    }
    // the highest whistles (C8 = key 108) export as key 108; bends within the RPN range
    p.setMidiInstrument (MidiInstrument::asSung);
    p.releaseResources();
}

TEST ("midi: Hear MIDI follows a source switch (re-rendered for the new notes, never the old take's synth)")
{
    const double sr = 44100.0;
    const auto f = wavOf (tune (sr, 15), sr, "hear.wav");
    Head head;
    CantorAudioProcessor p;
    setup (p, head, sr);
    p.loadAudioFile (f);
    CHECK (settle (p));
    p.setMidiPreview (true, false);
    CHECK (p.waitForMidiPreview (5000));
    p.setSoundSource (SoundSource::whistle);
    CHECK (settle (p));
    for (int i = 0; i < 20; ++i) pump (20); // the timer re-renders the preview
    CHECK (p.waitForMidiPreview (5000));
    pump (50);
    const auto* t = p.getTake();
    MidiExportOptions o;
    o.bpm = 120.0;
    o.offsetSeconds = (double) t->timelineStart / t->sampleRate;
    o.scale = p.getScale();
    o.bendRangeSemitones = p.getMidiBendRange();
    const auto want = renderMidiPreview (notesToMidi (t->analysis.track, p.getNotes(), (int64_t) t->audio.size(), o), t->sampleRate,
                                         o.offsetSeconds, (int64_t) t->audio.size() + (int64_t) t->sampleRate);
    const auto out = play (p, head, t->timelineStart, (int64_t) t->audio.size());
    float diff = 0;
    for (size_t i = 0; i < out.size(); ++i) diff = std::max (diff, std::abs (out[i] - want[i]));
    CHECK_MSG (diff < 1e-4f, "Hear MIDI after the switch differs from the new notes' synth by %.4f", diff);
    p.setMidiPreview (false, false);
    p.releaseResources();
}

// =========================================================================================
// 7. Resynthesis of whistled takes
// =========================================================================================
namespace
{
/** Energy (dB, relative) within +-1.5 % of `hz` over [a, b). */
double lineDb (const std::vector<float>& x, size_t a, size_t b, double hz, double sr)
{
    const int N = 8192;
    FFT fft (N);
    std::vector<std::complex<float>> buf (N);
    double e = 0;
    for (size_t s = a; s + N <= b; s += N / 2)
    {
        for (int i = 0; i < N; ++i) buf[(size_t) i] = x[s + (size_t) i] * (float) (0.5 - 0.5 * std::cos (2 * M_PI * i / N));
        fft.forward (buf.data());
        for (int k = 1; k <= N / 2; ++k)
            if (std::abs (k * sr / N - hz) < 0.015 * hz) e += std::norm (buf[(size_t) k]);
    }
    return 10 * std::log10 (e + 1e-20);
}

struct Shifted { double yin, zc, targetOverOriginalDb, tonalOut, tonalIn, levelDb; bool finite; };

/** Loads a whistle with notes `keys` (0.5 s each) through the plugin, shifts note k by shifts[k], plays it, measures each note. */
std::vector<Shifted> shiftThroughPlugin (double sr, const std::vector<double>& keys, const std::vector<double>& shifts, bool voiceTake = false)
{
    std::vector<Shifted> r;
    std::vector<W> notes;
    for (size_t k = 0; k < keys.size(); ++k) notes.push_back ({ 0.25 + 0.7 * (double) k, 0.5, keys[k] });
    std::vector<float> x;
    if (voiceTake)
    {
        x.assign ((size_t) (lengthOf (notes) * sr), 0.0f);
        for (const auto& w : notes)
        {
            const auto part = signals::voice (sr, w.dur, [&] (double) { return 440.0 * std::exp2 ((w.midi - 69.0) / 12.0); });
            const auto at = (size_t) (w.start * sr);
            for (size_t i = 0; i < part.size(); ++i) x[at + i] = (float) (0.6 * std::min (1.0, (double) std::min (i, part.size() - i) / (0.01 * sr)) * part[i]);
        }
    }
    else
    {
        Style s; s.hiss = 0.05; s.air = 0.02;
        x = whistle (sr, lengthOf (notes), notes, s);
    }
    const auto f = wavOf (x, sr, "shift.wav");
    Head head;
    CantorAudioProcessor p;
    setup (p, head, sr);
    p.setSoundSource (voiceTake ? SoundSource::voice : SoundSource::whistle);
    p.loadAudioFile (f);
    settle (p);
    if (p.getNotes().size() != keys.size()) { std::printf ("    %zu notes, want %zu\n", p.getNotes().size(), keys.size()); p.releaseResources(); return r; }
    p.applyEdit ([&] (NoteList& n) { for (size_t k = 0; k < n.size(); ++k) n[k].pitchShift = shifts[k]; return true; });
    settle (p);
    const auto* t = p.getTake();
    const auto out = play (p, head, t->timelineStart, (int64_t) t->audio.size());
    PitchDetector::Params wide;
    wide.minHz = 150.0;
    wide.maxHz = 6000.0;
    const auto track = PitchDetector (wide).analyse (out.data(), (int64_t) out.size(), sr);
    for (size_t k = 0; k < keys.size(); ++k)
    {
        Shifted m {};
        const double target = keys[k] + shifts[k];
        const auto a = (size_t) ((notes[k].start + 0.08) * sr), b = (size_t) ((notes[k].start + notes[k].dur - 0.08) * sr);
        const double fT = 440.0 * std::exp2 ((target - 69) / 12.0), fO = 440.0 * std::exp2 ((keys[k] - 69) / 12.0);
        m.yin = signals::medianMidi (track, notes[k].start + 0.08, notes[k].start + notes[k].dur - 0.08);
        m.zc = hzToMidiD (zeroCrossHz (out, a, b, sr));
        // the target fundamental over the strongest competitor: the original pitch or the target's octave
        m.targetOverOriginalDb = shifts[k] == 0 ? 99.0 : lineDb (out, a, b, fT, sr) - std::max (lineDb (out, a, b, fO, sr), lineDb (out, a, b, 2 * fT, sr));
        m.tonalOut = tonalityDb (out, a, b, fT, sr);
        m.tonalIn = tonalityDb (t->audio, a, b, fO, sr);
        m.levelDb = 20 * std::log10 (signals::rms (out, a, b) / signals::rms (t->audio, a, b));
        m.finite = true;
        for (size_t i = a; i < b; ++i) m.finite = m.finite && std::isfinite (out[i]);
        std::printf ("    %.0fk %s %.0f %+3.0f st: yin %.2f, zc %.2f (want %.0f); target line %+.1f dB over the original/octave line; tonal %.1f dB (input %.1f); level %+.1f dB\n",
                     sr / 1000, voiceTake ? "voice" : "whistle", keys[k], shifts[k], m.yin, m.zc, target, m.targetOverOriginalDb, m.tonalOut, m.tonalIn, m.levelDb);
        r.push_back (m);
    }
    p.releaseResources();
    return r;
}
} // namespace

TEST ("render: whistle notes F5..C8 shifted by -3..+3 st (44.1/96 kHz) measure at the target pitch; finite, level kept")
{
    for (double sr : { 44100.0, 96000.0 })
    {
        const std::vector<double> keys { 77, 84, 91, 96, 103, 108 }, shifts { 3, -2, 1, -3, 2, 1 };
        const auto r = shiftThroughPlugin (sr, keys, shifts);
        CHECK_MSG (r.size() == keys.size(), "%.0fk: notes not found", sr / 1000);
        for (size_t k = 0; k < r.size(); ++k)
        {
            const double target = keys[k] + shifts[k];
            CHECK_MSG (r[k].finite && std::abs (r[k].levelDb) < 3.0, "%.0fk key %.0f: finite %d level %+.1f dB", sr / 1000, keys[k], (int) r[k].finite, r[k].levelDb);
            CHECK_MSG (std::abs (r[k].yin - target) < 0.3 && std::abs (r[k].zc - target) < 0.3, "%.0fk key %.0f %+.0f st: yin %.2f zc %.2f", sr / 1000, keys[k], shifts[k], r[k].yin, r[k].zc);
        }
    }
}

TEST ("defect (P2): whistle notes shifted down 7 st or more are heard at the wrong pitch: the target fundamental is no louder than the original pitch or the octave above it")
{
    // TD-PSOLA keeps the spectral envelope (D-003). For a near-sine whistle the envelope is the tone
    // itself: once 2-period grains are spaced further apart than they are long (shifts of an octave
    // down or more) they no longer overlap and the output is the old tone gated at the new period.
    // The periodicity (YIN) is at the target, but the strongest line stays at the original frequency.
    for (double sr : { 44100.0, 96000.0 })
    {
        const std::vector<double> keys { 84, 96, 103, 91, 98, 100 }, shifts { -12, -12, -14, -9, -7, -8 };
        const auto r = shiftThroughPlugin (sr, keys, shifts);
        CHECK_MSG (r.size() == keys.size(), "notes not found");
        for (size_t k = 0; k < r.size(); ++k)
            CHECK_MSG (r[k].targetOverOriginalDb > 10.0, "%.0fk key %.0f %+.0f st: target line %+.1f dB over the original pitch's or the target octave's (zero crossings at %.2f, want %.0f)",
                       sr / 1000, keys[k], shifts[k], r[k].targetOverOriginalDb, r[k].zc, keys[k] + shifts[k]);
    }
}

TEST ("defect (P3): whistle notes shifted by 3..7 st lose 12-17 dB of tonal purity (buzz/roughness added around the tone)")
{
    for (double sr : { 44100.0, 96000.0 })
    {
        const std::vector<double> keys { 96, 77, 89, 84 }, shifts { -5, 7, 5, -3 };
        const auto r = shiftThroughPlugin (sr, keys, shifts);
        CHECK_MSG (r.size() == keys.size(), "notes not found");
        for (size_t k = 0; k < r.size(); ++k)
            CHECK_MSG (r[k].tonalOut > r[k].tonalIn - 6.0, "%.0fk key %.0f %+.0f st: tonality %.1f dB (input %.1f)", sr / 1000, keys[k], shifts[k], r[k].tonalOut, r[k].tonalIn);
    }
}

TEST ("render: an unedited whistled take renders to itself; editing one note leaves the others bit-exact (44.1/96 kHz)")
{
    for (double sr : { 44100.0, 96000.0 })
    {
        const auto notes = spaced ({ 84, 96, 108 }, 0.25, 0.5, 0.2);
        Style s; s.vibDepth = 0.3; s.hiss = 0.1;
        const auto x = whistle (sr, lengthOf (notes), notes, s);
        const auto a = analyse (x.data(), (int64_t) x.size(), sr, SoundSource::whistle);
        if (a.notes.size() != 3) { CHECK_MSG (false, "%zu notes", a.notes.size()); continue; }
        const auto same = render (x.data(), (int64_t) x.size(), a.track, a.marks, a.notes);
        CHECK_MSG (signals::snrDb (x, same) > 60.0, "%.0fk unedited: %.1f dB", sr / 1000, signals::snrDb (x, same));
        auto edited = a.notes;
        edited[1].pitchShift = 2.0;
        const auto out = render (x.data(), (int64_t) x.size(), a.track, a.marks, edited);
        // outside note 1 (with 30 ms margin) bit-exact
        size_t differ = 0;
        const auto lo = (size_t) std::max<int64_t> (0, edited[1].start - (int64_t) (0.03 * sr)), hi = (size_t) (edited[1].end + (int64_t) (0.03 * sr));
        for (size_t i = 0; i < x.size(); ++i) if ((i < lo || i >= hi) && out[i] != same[i]) ++differ;
        CHECK_MSG (differ == 0, "%.0fk: %zu samples changed outside the edited note", sr / 1000, differ);
    }
}

TEST ("render: drift/modulation tools and Correct-style shifts on whistle notes (vibrato 0.5 st) - no NaN, pitch centre right")
{
    const double sr = 48000.0;
    const auto notes = spaced ({ 86, 98, 105 }, 0.25, 0.6, 0.2);
    Style s; s.vibDepth = 0.5; s.vibRate = 6.0; s.hiss = 0.05;
    const auto x = whistle (sr, lengthOf (notes), notes, s);
    const auto a = analyse (x.data(), (int64_t) x.size(), sr, SoundSource::whistle);
    if (a.notes.size() != 3) { CHECK_MSG (false, "%zu notes", a.notes.size()); return; }
    for (double mod : { 0.0, 2.0 })
    {
        auto e = a.notes;
        for (auto& n : e) { n.modulationScale = mod; n.driftCorrection = 1.0; n.pitchShift = 0.4; }
        const auto out = render (x.data(), (int64_t) x.size(), a.track, a.marks, e);
        bool finite = true;
        for (float v : out) finite = finite && std::isfinite (v);
        CHECK (finite);
        const auto back = analyse (out.data(), (int64_t) out.size(), sr, SoundSource::whistle);
        for (size_t k = 0; k < 3; ++k)
        {
            // mean over exactly two vibrato cycles (a median over a part cycle is biased)
            double sum = 0; int cnt = 0;
            for (size_t i = 0; i < back.track.frames.size(); ++i)
            {
                const double t = (double) back.track.frameToSample (i) / sr;
                if (t >= notes[k].start + 0.1 && t < notes[k].start + 0.1 + 2.0 / 6.0 && back.track.isVoiced (i)) { sum += back.track.midi (i); ++cnt; }
            }
            const double m = cnt ? sum / cnt : 0.0;
            // vibrato depth after: spread of frame pitch
            double lo = 200, hi = 0;
            for (size_t i = 0; i < back.track.frames.size(); ++i)
            {
                const double t = (double) back.track.frameToSample (i) / sr;
                if (t > notes[k].start + 0.1 && t < notes[k].start + notes[k].dur - 0.1 && back.track.isVoiced (i))
                { lo = std::min (lo, back.track.midi (i)); hi = std::max (hi, back.track.midi (i)); }
            }
            std::printf ("    modulation x%.0f key %.0f: centre %.2f (want %.1f), spread %.2f st (input 1.0)\n", mod, notes[k].midi, m, notes[k].midi + 0.4, hi - lo);
            CHECK_MSG (std::abs (m - (notes[k].midi + 0.4)) < 0.3, "mod %.0f key %.0f: centre %.2f", mod, notes[k].midi, m);
            if (mod == 0.0) CHECK_MSG (hi - lo < 0.5, "mod 0 key %.0f: vibrato spread %.2f st", notes[k].midi, hi - lo);
            else CHECK_MSG (hi - lo > 1.4, "mod 2 key %.0f: vibrato spread %.2f st", notes[k].midi, hi - lo);
        }
    }
}

int main (int argc, char** argv)
{
    juce::ScopedJuceInitialiser_GUI juce;
    TakeEngine::setTakesFolder (scratch().getChildFile ("Takes"));
    const char* filter = argc > 1 ? argv[1] : nullptr;
    int run = 0;
    for (auto& c : cantor_test::registry())
    {
        const bool defect = std::strncmp (c.name, "defect", 6) == 0;
        if (filter ? ! std::strstr (c.name, filter) : defect)
            continue;
        const int before = cantor_test::failures();
        const auto t0 = std::chrono::steady_clock::now();
        c.fn();
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds> (std::chrono::steady_clock::now() - t0).count();
        std::printf ("%s %s (%lld ms)\n", cantor_test::failures() == before ? "[ OK ]" : "[FAIL]", c.name, (long long) ms);
        std::fflush (stdout);
        ++run;
    }
    scratch().deleteRecursively();
    std::printf ("%d tests, %d failed checks\n", run, cantor_test::failures());
    return cantor_test::failures() == 0 && run > 0 ? 0 : 1;
}
