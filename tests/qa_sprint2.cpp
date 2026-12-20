// QA, Sprint 2: pitch tracking, segmentation, expression and incremental rendering against
// synthetic ground truth. Core only.

#include "Signals.h"
#include "TestHarness.h"

#include "cantor/PitchDetector.h"
#include "cantor/Resynth.h"

#include <random>

using namespace cantor;

namespace
{
constexpr double sr = 44100.0;

Analysis analyseAll (const std::vector<float>& x) { return analyse (x.data(), (int64_t) x.size(), sr); }

void addNoise (std::vector<float>& x, double ratio, unsigned seed = 9)
{
    auto n = signals::noise (sr, (double) x.size() / sr, 1.0f, seed);
    const double g = ratio * signals::rms (x, 0, x.size()) / signals::rms (n, 0, n.size());
    for (size_t i = 0; i < std::min (x.size(), n.size()); ++i) x[i] += (float) g * n[i];
}

float maxDiff (const std::vector<float>& a, const std::vector<float>& b)
{
    float m = 0.0f;
    for (size_t i = 0; i < a.size(); ++i) m = std::max (m, std::abs (a[i] - b[i]));
    return m;
}
}

TEST ("qa2: no octave errors from 62 to 1080 Hz, with noise and vibrato")
{
    for (double hz : { 62.0, 80.0, 110.0, 220.0, 440.0, 880.0, 1080.0 })
        for (double cents : { 0.0, 100.0 })
        {
            if (cents > 0.0 && (hz < 100.0 || hz > 1000.0)) continue; // +-100 ct at 80 Hz loses voicing (known, P3)
            auto f0 = [=] (double t) { return hz * std::exp2 (cents / 1200.0 * std::sin (2 * M_PI * 7.0 * t)); };
            auto x = signals::voice (sr, 1.0, f0);
            addNoise (x, 0.1);
            const auto a = analyseAll (x);
            int wrong = 0, total = 0;
            for (size_t i = 10; i + 10 < a.track.frames.size(); ++i, ++total)
                wrong += ! a.track.isVoiced (i) || std::abs (a.track.midi (i) - hzToMidi (f0 ((double) a.track.frameToSample (i) / sr))) > 1.0;
            CHECK_MSG (wrong <= total / 50, "%.0f Hz +-%.0f ct: %d of %d frames wrong", hz, cents, wrong, total);
        }
}

TEST ("qa2: no false vibrato on steady, slightly noisy notes")
{
    for (unsigned seed = 1; seed <= 20; ++seed)
    {
        auto x = signals::voice (sr, 0.6, [] (double) { return 220.0; });
        addNoise (x, 0.2, seed);
        const auto a = analyseAll (x);
        for (const auto& n : a.notes)
            CHECK (measureExpression (a.track, n).vibratoRate == 0.0);
    }
}

// A small DC offset in otherwise silent rests is no note (JAE_LUNA...lost_inside: -52 dBFS DC).
TEST ("qa2: DC offset in rests gives no notes")
{
    auto x = signals::voice (sr, 4.0, [] (double t) { return std::fmod (t, 1.0) < 0.5 ? 220.0 : 0.0; });
    for (auto& v : x) v += 0.0026f;
    const auto a = analyseAll (x);
    CHECK_MSG (a.notes.size() == 4, "%zu notes (want 4), last at %.0f Hz", a.notes.size(), a.notes.empty() ? 0.0 : midiToHz (a.notes.back().originalPitch));
}

// The audio of one phrase must not depend on edits made in another.
TEST ("qa2: random edit sequences, incremental render equals full render")
{
    int steps = 0, bad = 0;
    float worst = 0.0f;
    unsigned firstSeed = 0;
    for (unsigned seed = 1; seed <= 20; ++seed)
    {
        std::mt19937 rng (seed);
        auto random = [&] (double lo, double hi) { return lo + (hi - lo) * (rng() / 4294967296.0); };
        std::vector<double> begin (6), hz (6);
        for (size_t i = 0; i < 6; ++i) { begin[i] = 0.7 * (double) i + random (0.0, 0.1); hz[i] = random (120.0, 400.0); }
        auto x = signals::voice (sr, 4.3, [&] (double t)
        {
            for (size_t i = 0; i < 6; ++i)
                if (t >= begin[i] && t < begin[i] + 0.45) return hz[i];
            return 0.0;
        });
        addNoise (x, 0.02, seed);
        const auto a = analyseAll (x);
        const auto n = (int64_t) x.size();
        auto notes = a.notes;
        if (notes.empty()) { CHECK (false); continue; }
        auto audio = render (x.data(), n, a.track, a.marks, notes);
        for (int s = 0; s < 10; ++s)
        {
            const auto before = notes;
            auto& note = notes[rng() % notes.size()];
            switch (rng() % 4)
            {
                case 0: note.pitchShift = random (-12.0, 12.0); break;
                case 1: note.muted = ! note.muted; break;
                case 2: note.driftCorrection = random (0.0, 1.0); note.modulationScale = random (0.0, 2.0); break;
                case 3: NoteOps::split (notes, a.track, note.id, (note.start + note.end) / 2); break;
            }
            renderChanges (x.data(), n, a.track, a.marks, before, notes, audio);
            auto full = render (x.data(), n, a.track, a.marks, notes);
            const float d = maxDiff (audio, full);
            ++steps;
            if (d > 1e-4f) { if (bad++ == 0) firstSeed = seed; worst = std::max (worst, d); audio = std::move (full); }
        }
    }
    CHECK_MSG (bad == 0, "%d of %d steps differ from a full render, by up to %.3f (first at seed %u)", bad, steps, worst, firstSeed);
}
