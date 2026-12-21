// QA, Sprint 3: missed words (D-011). Loud rough voice gets notes; unclear notes touching a clear
// note are absorbed into it. Core only.
//
//   qa_detection              run the guards (must pass)
//   qa_detection defect       run the defect reproductions (fail until fixed; CTest: qa_detection_defects)
//   qa_detection <substr>     run matching tests

#include "Signals.h"
#include "TestHarness.h"

#include "cantor/NoteSegmenter.h"
#include "cantor/PitchDetector.h"
#include "cantor/Resynth.h"

using namespace cantor;

namespace
{
constexpr double sr = 44100.0;
int64_t at (double seconds, double rate = sr) { return (int64_t) std::llround (seconds * rate); }

Analysis analyseAll (const std::vector<float>& x, double rate = sr) { return analyse (x.data(), (int64_t) x.size(), rate); }

float maxDiff (const std::vector<float>& a, const std::vector<float>& b)
{
    float m = 0.0f;
    for (size_t i = 0; i < std::min (a.size(), b.size()); ++i) m = std::max (m, std::abs (a[i] - b[i]));
    return m;
}

void fadeEdges (std::vector<float>& x, double seconds)
{
    const size_t n = std::min (x.size() / 2, (size_t) (seconds * sr));
    for (size_t i = 0; i < n; ++i) { const float g = (float) i / (float) n; x[i] *= g; x[x.size() - 1 - i] *= g; }
}

void scaleToRms (std::vector<float>& x, double target)
{
    const double r = signals::rms (x, 0, x.size());
    for (auto& v : x) v = (float) (v * target / std::max (r, 1e-12));
}

/** Noise through a two-pole resonator (BL-012 breath) or three vowel resonators (whisper). */
std::vector<float> breathNoise (double seconds, unsigned seed, double resonance)
{
    const auto white = signals::noise (sr, seconds, 0.5f, seed);
    auto reson = [&] (double fc, double bw)
    {
        std::vector<float> o (white.size());
        double y1 = 0.0, y2 = 0.0;
        const double r = std::exp (-M_PI * bw / sr), c = 2.0 * r * std::cos (2 * M_PI * fc / sr);
        for (size_t i = 0; i < white.size(); ++i) { const double y = white[i] * (1 - r) + c * y1 - r * r * y2; y2 = y1; y1 = y; o[i] = (float) y; }
        return o;
    };
    if (resonance > 0.0)
        return reson (resonance, 120.0);
    auto a = reson (700, 110), b = reson (1220, 120), c = reson (2600, 160);
    for (size_t i = 0; i < a.size(); ++i) a[i] += 0.5f * b[i] + 0.25f * c[i];
    return a;
}

/** 1 s held note at 220 Hz with vibrato, peak 0.3, 10 ms fades. */
std::vector<float> heldNote()
{
    auto v = signals::voice (sr, 1.0, [] (double t) { return 220.0 * std::exp2 (0.3 / 12 * std::sin (2 * M_PI * 5.5 * t)); });
    fadeEdges (v, 0.01);
    for (auto& s : v) s *= 0.6f;
    return v;
}

double secondsInNotes (const Analysis& a, double from, double to)
{
    double o = 0.0;
    for (const auto& n : a.notes) o += std::max (0.0, std::min (to, (double) n.end / sr) - std::max (from, (double) n.start / sr));
    return o;
}

// The regression test's scoop: 0.2 s silence, a slide 230 -> 165 Hz with noise at hnr dB, 0.4 s at 165 Hz.
std::vector<float> slideIntoWord (double rate, double slide, double hnr, size_t offset = 0)
{
    const double word = slide + 0.4;
    auto v = signals::voice (rate, word, [=] (double t) { return t < slide ? 230.0 * std::pow (165.0 / 230.0, t / slide) : 165.0; });
    const auto n = signals::noise (rate, word, 0.5f, 11);
    const double g = signals::rms (v, 0, v.size()) / signals::rms (n, 0, n.size()) * std::pow (10.0, -hnr / 20.0);
    std::vector<float> x ((size_t) (rate * (word + 0.4)) + offset, 0.0f);
    const size_t start = (size_t) (0.2 * rate) + offset;
    for (size_t i = 0; i < v.size(); ++i)
    {
        const double fade = std::min (1.0, (double) std::min (i, v.size() - i) / (0.005 * rate));
        x[start + i] = (float) (0.3 * fade * (v[i] + g * (i < slide * rate ? 1.0 : 0.2) * n[i]));
    }
    return x;
}

// 0.2 s silence, `firstHz` for 0.4 s then `secondHz` for 0.15 s with no gap; noise at hnr dB on the second part only.
std::vector<float> clearThenRough (double firstHz, double secondHz, double hnr)
{
    auto v = signals::voice (sr, 1.0, [=] (double t) { return t < 0.2 ? 0.0 : t < 0.6 ? firstHz : t < 0.75 ? secondHz : 0.0; });
    const auto n = signals::noise (sr, 1.0, 0.5f, 3);
    const double g = signals::rms (v, (size_t) at (0.6), (size_t) at (0.75)) / signals::rms (n, 0, n.size()) * std::pow (10.0, -hnr / 20.0);
    std::vector<float> x (v.size());
    for (size_t i = 0; i < x.size(); ++i)
    {
        const bool rough = i >= (size_t) at (0.6) && i < (size_t) at (0.75);
        x[i] = 0.6f * (v[i] + (rough ? (float) g * n[i] : 0.0f));
    }
    return x;
}

const double melody[] = { 60, 64, 67, 62 };
double melodyF0 (double t)
{
    constexpr double lead = 0.2, noteLen = 0.4, glide = 0.03;
    if (t < lead || t >= lead + 4 * noteLen) return 0.0;
    const double local = t - lead;
    const int idx = std::min (3, (int) (local / noteLen));
    const double into = local - idx * noteLen;
    double m = melody[idx];
    if (idx > 0 && into < glide) m = melody[idx - 1] + (melody[idx] - melody[idx - 1]) * (0.5 + 0.5 * into / glide);
    else if (idx < 3 && into > noteLen - glide) m = melody[idx] + (melody[idx + 1] - melody[idx]) * 0.5 * (into - (noteLen - glide)) / glide;
    return midiToHz (m + 0.3 * std::sin (2 * M_PI * 5.5 * t));
}

/** renderChanges (before -> after) on render (before) must equal render (after). */
float incrementalError (const std::vector<float>& x, const Analysis& a, const NoteList& before, const NoteList& after)
{
    auto audio = render (x.data(), (int64_t) x.size(), a.track, a.marks, before);
    renderChanges (x.data(), (int64_t) x.size(), a.track, a.marks, before, after, audio);
    return maxDiff (audio, render (x.data(), (int64_t) x.size(), a.track, a.marks, after));
}
} // namespace

// ---- 1. breath / noise -------------------------------------------------------------------

TEST ("qa-d011: breath, whisper and noise alone give no notes, even loud")
{
    for (double resonance : { 300.0, 590.0, 1000.0, 0.0 })
    for (double level : { 0.01, 0.05, 0.2 })
    for (unsigned seed : { 1u, 2u })
    {
        auto x = breathNoise (1.5, seed, resonance);
        scaleToRms (x, level);
        fadeEdges (x, 0.05);
        const auto a = analyseAll (x);
        CHECK_MSG (a.notes.empty(), "resonance %.0f rms %.2f: %zu notes", resonance, level, a.notes.size());
    }
}

TEST ("qa-d011: loud breath apart from a sung note stays out of notes and is not shifted")
{
    const auto v = heldNote();
    const double vr = signals::rms (v, 0, v.size());
    for (double resonance : { 300.0, 590.0, 1000.0, 0.0 })
    for (double rel : { 0.0, -6.0, -10.0, -16.0 })
    {
        auto b = breathNoise (0.5, 5, resonance);
        scaleToRms (b, vr * std::pow (10.0, rel / 20.0));
        fadeEdges (b, 0.05);
        std::vector<float> x ((size_t) (2.5 * sr), 0.0f);
        for (size_t i = 0; i < b.size(); ++i) x[(size_t) at (0.3) + i] += b[i];
        for (size_t i = 0; i < v.size(); ++i) x[(size_t) at (1.1) + i] += v[i];
        const auto a = analyseAll (x);
        CHECK_MSG (a.notes.size() == 1 && secondsInNotes (a, 0.3, 0.8) == 0.0,
                   "resonance %.0f %+.0f dB: %zu notes, %.3f s of breath in notes", resonance, rel, a.notes.size(), secondsInNotes (a, 0.3, 0.8));
    }
}

TEST ("qa-d011: hiss under a melody does not add or drop notes")
{
    for (double db : { -50.0, -40.0, -30.0, -18.0 })
    {
        auto x = signals::voice (sr, 2.0, melodyF0);
        x.resize ((size_t) (3 * sr), 0.0f);
        const auto n = signals::noise (sr, 3.0, 1.0f, 4);
        const double vr = signals::rms (x, (size_t) at (0.2), (size_t) at (1.8));
        for (size_t i = 0; i < x.size(); ++i) x[i] += (float) (n[i] / std::sqrt (3.0) * vr * std::pow (10.0, db / 20.0));
        const auto a = analyseAll (x);
        CHECK_MSG (a.notes.size() == 4, "hiss %+.0f dB: %zu notes", db, a.notes.size());
        for (size_t i = 0; i < std::min<size_t> (4, a.notes.size()); ++i)
            CHECK_MSG (std::abs (a.notes[i].originalPitch - melody[i]) < 0.15, "hiss %+.0f dB note %zu at %.2f", db, i, a.notes[i].originalPitch);
    }
}

TEST ("qa-d011: a moderately wet reverb tail adds no notes")
{
    for (double rt : { 0.6, 1.5 })
    {
        auto dry = signals::voice (sr, 2.0, melodyF0);
        dry.resize ((size_t) ((2.0 + rt) * sr), 0.0f);
        auto ir = signals::noise (sr, rt, 1.0f, 9);
        for (size_t i = 0; i < ir.size(); ++i) ir[i] *= (float) std::exp (-6.9 * (double) i / (rt * sr));
        int N = 1;
        while ((size_t) N < dry.size() + ir.size()) N <<= 1;
        FFT fft (N);
        std::vector<std::complex<float>> A ((size_t) N), B ((size_t) N);
        for (size_t i = 0; i < dry.size(); ++i) A[i] = dry[i];
        for (size_t i = 0; i < ir.size(); ++i) B[i] = ir[i];
        fft.forward (A.data()); fft.forward (B.data());
        for (size_t i = 0; i < (size_t) N; ++i) A[i] *= B[i];
        fft.inverse (A.data());
        std::vector<float> wet (dry.size());
        for (size_t i = 0; i < wet.size(); ++i) wet[i] = A[i].real();
        const double g = signals::rms (dry, 0, dry.size()) / signals::rms (wet, 0, wet.size());
        std::vector<float> x (dry.size());
        for (size_t i = 0; i < x.size(); ++i) x[i] = (float) (0.7 * dry[i] + 0.3 * g * wet[i]);
        const auto a = analyseAll (x);
        CHECK_MSG (a.notes.size() == 4, "rt %.1f: %zu notes", rt, a.notes.size());
    }
}

// ---- 2. determinism, rate and alignment ----------------------------------------------------

TEST ("qa-d011: analysis is deterministic")
{
    const auto x = slideIntoWord (sr, 0.09, 6.0);
    const auto a = analyseAll (x), b = analyseAll (x);
    CHECK (a.notes == b.notes);
    bool same = a.track.frames.size() == b.track.frames.size();
    for (size_t i = 0; same && i < a.track.frames.size(); ++i) same = a.track.frames[i].f0 == b.track.frames[i].f0;
    CHECK (same);
}

TEST ("qa-d011: melody at 44.1 / 48 / 96 kHz with sample offsets")
{
    for (double rate : { 44100.0, 48000.0, 96000.0 })
    {
        const auto base = signals::voice (rate, 2.0, melodyF0);
        int bad = 0;
        for (int off = 0; off < 60; ++off)
        {
            std::vector<float> x (base.size() + (size_t) off, 0.0f);
            std::copy (base.begin(), base.end(), x.begin() + off);
            const auto a = analyseAll (x, rate);
            bool ok = a.notes.size() == 4;
            for (size_t i = 0; ok && i < 4; ++i)
                ok = std::abs (a.notes[i].originalPitch - melody[i]) < 0.15
                  && std::abs ((double) (a.notes[i].start - off) / rate - (0.2 + 0.4 * (double) i)) < 0.03;
            bad += ! ok;
        }
        // 48 kHz: 2/60 stray notes, same before and after D-011 (pre-existing).
        CHECK_MSG (bad <= (rate == 48000.0 ? 2 : 0), "%.0f Hz: %d/60 offsets wrong", rate, bad);
    }
}

TEST ("qa-d011: a rough slide starts its word at every rate and alignment")
{
    for (double rate : { 44100.0, 48000.0, 96000.0 })
    for (double slide : { 0.06, 0.12 })
    for (double hnr : { 100.0, 6.0 })
    for (size_t off : { 0, 37, 101, 173 })
    {
        const auto x = slideIntoWord (rate, slide, hnr, off);
        const auto a = analyseAll (x, rate);
        CHECK_MSG (! a.notes.empty() && (double) ((int64_t) a.notes.front().start - (int64_t) off) / rate <= 0.215
                   && std::abs (a.notes.back().originalPitch - hzToMidi (165.0)) < 0.15,
                   "%.0f Hz slide %.2f hnr %.0f offset %zu: %zu notes", rate, slide, hnr, off, a.notes.size());
    }
}

// ---- 3. notes that absorbed an unclear neighbour ------------------------------------------

TEST ("qa-d011: a note that absorbed its slide: centre, shift, split, merge, move, stretch, incremental render")
{
    const auto x = slideIntoWord (sr, 0.12, 6.0);
    const auto a = analyseAll (x);
    if (a.notes.size() != 1) { CHECK_MSG (false, "%zu notes", a.notes.size()); return; }
    const Note word = a.notes[0];
    CHECK_MSG (word.start <= at (0.215), "starts %.3f", (double) word.start / sr);
    CHECK_MSG (std::abs (word.originalPitch - hzToMidi (165.0)) < 0.1, "centre %.2f", word.originalPitch);
    const auto n = (int64_t) x.size();

    // Shift: the held part lands on the target; correction aims at the held pitch.
    {
        auto notes = a.notes;
        notes[0].pitchShift = 3.0;
        const auto y = render (x.data(), n, a.track, a.marks, notes);
        const auto t = PitchDetector().analyse (y.data(), n, sr);
        CHECK_MSG (std::abs (signals::medianMidi (t, 0.4, 0.7) - (hzToMidi (165.0) + 3.0)) < 0.15, "held part at %.2f", signals::medianMidi (t, 0.4, 0.7));
        CHECK (incrementalError (x, a, a.notes, notes) == 0.0f);
        CHECK_MSG (std::abs (NoteOps::centreCorrectionShift (a.notes[0], 1.0) - (std::round (word.originalPitch) - word.originalPitch)) < 1e-9, "correction");
    }
    // Split at the end of the slide: the halves are re-measured, the held half keeps the word's pitch.
    {
        auto notes = a.notes;
        CHECK (NoteOps::split (notes, a.track, word.id, at (0.32)));
        CHECK (notes.size() == 2);
        if (notes.size() == 2)
        {
            CHECK_MSG (std::abs (notes[1].originalPitch - hzToMidi (165.0)) < 0.1, "held half %.2f", notes[1].originalPitch);
            CHECK_MSG (notes[0].originalPitch > hzToMidi (165.0) + 0.5, "slide half %.2f", notes[0].originalPitch);
            auto shifted = notes;
            shifted[0].pitchShift = -2.0;
            shifted[1].pitchShift = 2.0;
            CHECK (incrementalError (x, a, a.notes, shifted) == 0.0f);
            CHECK (NoteOps::merge (shifted, a.track, { shifted[0].id, shifted[1].id }));
            CHECK (shifted.size() == 1 && shifted[0].start == word.start && shifted[0].end == word.end);
            CHECK (incrementalError (x, a, notes, shifted) == 0.0f);
        }
    }
    // Move and stretch.
    {
        auto notes = a.notes;
        const auto minLength = at (0.02);
        CHECK (NoteOps::moveTime (notes, { word.id }, at (0.1), n, minLength) == at (0.1));
        CHECK (incrementalError (x, a, a.notes, notes) == 0.0f);
        auto stretched = a.notes;
        CHECK (NoteOps::resizeTime (stretched, word.id, true, word.end + at (0.1), n, minLength));
        CHECK (incrementalError (x, a, a.notes, stretched) == 0.0f);
        stretched[0].pitchShift = -4.0;
        stretched[0].driftCorrection = 1.0;
        CHECK (incrementalError (x, a, notes, stretched) == 0.0f);
    }
}

// ---- 4. edge cases ---------------------------------------------------------------------------

TEST ("qa-d011: edge inputs: short, silent, clicks, clipped, low, high, DC")
{
    auto check = [] (const char* name, const std::vector<float>& x, size_t lo, size_t hi)
    {
        const auto a = analyseAll (x);
        auto notes = a.notes;
        for (auto& q : notes) q.pitchShift = 3.0;
        const auto y = render (x.data(), (int64_t) x.size(), a.track, a.marks, notes);
        bool finite = y.size() == x.size();
        for (float v : y) finite = finite && std::isfinite (v);
        CHECK_MSG (finite && a.notes.size() >= lo && a.notes.size() <= hi, "%s: %zu notes, finite %d", name, a.notes.size(), (int) finite);
    };
    for (double secs : { 0.0, 1.0 / sr, 100.0 / sr, 0.02, 0.1 })
        check ("short noise", signals::noise (sr, secs, 0.5f), 0, 0);
    check ("short voice 0.1 s", signals::voice (sr, 0.1, [] (double) { return 220.0; }), 1, 1);
    check ("silence", std::vector<float> ((size_t) (2 * sr), 0.0f), 0, 0);
    {
        std::vector<float> x ((size_t) (2 * sr), 0.0f);
        x[(size_t) sr] = 1.0f;
        check ("one-sample click", x, 0, 0);
        for (int i = 0; i < 44; ++i) x[(size_t) sr + (size_t) i] = (i % 2 ? -1.0f : 1.0f) * (1.0f - (float) i / 44.0f);
        check ("1 ms click", x, 0, 0);
    }
    {
        auto x = signals::voice (sr, 2.0, melodyF0);
        for (int k = 0; k < 5; ++k) for (int i = 0; i < 30; ++i) x[(size_t) at (0.1 + 0.37 * k) + (size_t) i] += (i % 2 ? -0.9f : 0.9f);
        check ("melody with clicks", x, 4, 4);
    }
    {
        auto x = signals::voice (sr, 2.0, melodyF0);
        for (auto& s : x) s = std::clamp (s * 10.0f, -1.0f, 1.0f);
        check ("clipped melody", x, 4, 4);
    }
    for (double hz : { 80.0, 900.0 })
    {
        auto x = signals::voice (sr, 1.5, [=] (double t) { return t > 0.2 && t < 1.3 ? hz : 0.0; });
        const auto n = signals::noise (sr, 1.5, 0.05f, 3);
        for (size_t i = (size_t) at (0.2); i < (size_t) at (1.3); ++i) x[i] += n[i];
        check (hz < 100 ? "80 Hz rough" : "900 Hz rough", x, 1, 1);
    }
    check ("DC only", std::vector<float> ((size_t) (2 * sr), 0.5f), 0, 0);
    {
        std::vector<float> x ((size_t) (2 * sr), 0.0f);
        std::fill (x.begin() + (ptrdiff_t) at (0.5), x.end(), 0.5f);
        check ("DC step", x, 0, 0);
    }
}

// ---- defect reproductions (fail until fixed) -------------------------------------------------

// P1: an unclear part at a clearly different pitch that touches a clear note is absorbed, so one
// note spans two pitches ~2.5 octaves apart; flattening drift then drags that part down ~26 st.
// Before D-011 the part was left unvoiced and played back untouched.
TEST ("defect qa-d011: an unclear part far from the note's pitch is not absorbed")
{
    const auto x = clearThenRough (110.0, 600.0, 3.0);
    const auto a = analyseAll (x);
    for (const auto& note : a.notes)
    {
        const auto core = measurePitchCentre (a.track, note.start, note.end);
        const double part = signals::medianMidi (a.track, 0.63, 0.72);
        const bool spans = (double) note.start / sr < 0.62 && (double) note.end / sr > 0.70 && part > 0.0;
        CHECK_MSG (! spans || std::abs (part - note.originalPitch) < 7.0,
                   "note %.3f-%.3f at %.2f contains 0.63-0.72 s at %.2f (centre of whole range %.2f)",
                   (double) note.start / sr, (double) note.end / sr, note.originalPitch, part, core ? *core : 0.0);
    }
    auto notes = a.notes;
    for (auto& q : notes) q.driftCorrection = 1.0;
    const auto y = render (x.data(), (int64_t) x.size(), a.track, a.marks, notes);
    PitchDetector::Params wide;
    wide.minHz = 40.0;
    wide.maxHz = 2300.0;
    const double in = signals::medianMidi (PitchDetector (wide).analyse (x.data(), (int64_t) x.size(), sr), 0.63, 0.72);
    const double out = signals::medianMidi (PitchDetector (wide).analyse (y.data(), (int64_t) y.size(), sr), 0.63, 0.72);
    CHECK_MSG (std::abs (out - in) < 1.0, "drift correction moved the 600 Hz part from %.2f to %.2f", in, out);
}

// P2: loud breath (within ~10 dB of the voice) directly before or after a sung note is absorbed
// into it whole (~0.4 s) and resynthesised with the note's shift (output differs from the source by
// about +2 dB, i.e. completely). Before D-011 at most ~0.12 s of it reached the note.
// (Separate, pre-existing: voiced breath fragments outside any note take the neighbouring note's
// shift, -5..-7 dB change, old and new alike; not checked here.)
TEST ("defect qa-d011: loud breath touching a note is not absorbed or shifted")
{
    const auto v = heldNote();
    const double vr = signals::rms (v, 0, v.size());
    for (double resonance : { 1000.0, 0.0 })
    for (double rel : { -6.0, -10.0 })
    for (bool before : { true, false })
    {
        auto b = breathNoise (0.5, 2, resonance);
        scaleToRms (b, vr * std::pow (10.0, rel / 20.0));
        fadeEdges (b, 0.05);
        std::vector<float> x ((size_t) (2.5 * sr), 0.0f);
        const double v0 = before ? 0.8 : 0.3, b0 = before ? 0.32 : 1.28;
        for (size_t i = 0; i < v.size(); ++i) x[(size_t) at (v0) + i] += v[i];
        for (size_t i = 0; i < b.size(); ++i) x[(size_t) at (b0) + i] += b[i];
        const auto a = analyseAll (x);
        const double from = before ? b0 : b0 + 0.06, to = before ? b0 + 0.44 : b0 + 0.5;
        auto notes = a.notes;
        for (auto& q : notes) q.pitchShift = -5.0;
        const auto y = render (x.data(), (int64_t) x.size(), a.track, a.marks, notes);
        double s = 0.0, e = 0.0;
        for (size_t i = (size_t) at (from); i < (size_t) at (to); ++i) { s += (double) x[i] * x[i]; e += (double) (x[i] - y[i]) * (x[i] - y[i]); }
        CHECK_MSG (secondsInNotes (a, from, to) < 0.15,
                   "%s %+.0f dB %s: %.3f s of breath in notes, breath changed by %.1f dB at -5 st",
                   resonance > 0 ? "resonant" : "whisper", rel, before ? "before" : "after", secondsInNotes (a, from, to), 10.0 * std::log10 (std::max (e, 1e-30) / s));
    }
}

int main (int argc, char** argv)
{
    const char* filter = argc > 1 ? argv[1] : nullptr;
    int run = 0;
    for (auto& c : cantor_test::registry())
    {
        const bool defect = std::strncmp (c.name, "defect", 6) == 0;
        if (filter ? ! std::strstr (c.name, filter) : defect)
            continue;
        const int before = cantor_test::failures();
        c.fn();
        std::printf ("%s %s\n", cantor_test::failures() == before ? "[ OK ]" : "[FAIL]", c.name);
        std::fflush (stdout);
        ++run;
    }
    std::printf ("%d tests, %d failed checks\n", run, cantor_test::failures());
    return cantor_test::failures() == 0 && run > 0 ? 0 : 1;
}
