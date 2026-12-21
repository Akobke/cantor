// Whistle-to-MIDI (BL-358): the whistle source finds whistled tunes the voice range cannot.
#include "TestHarness.h"
#include "Signals.h"

#include "cantor/MidiExport.h"
#include "cantor/LivePitch.h"
#include "cantor/Resynth.h"

#include <cmath>
#include <array>
#include <random>

using namespace cantor;

namespace
{
/** A whistle: nearly a sine (weak 2nd harmonic), breath noise, soft attack. Each note (start, length, midi). */
std::vector<float> whistle (double sr, double seconds, const std::vector<std::array<double, 3>>& notes, double vibrato = 0.15)
{
    std::vector<float> x ((size_t) (seconds * sr), 0.0f);
    std::mt19937 rng (358);
    std::normal_distribution<float> n (0.0f, 1.0f);
    double phase = 0.0;
    for (size_t i = 0; i < x.size(); ++i)
    {
        const double t = (double) i / sr;
        double midi = -1.0, env = 0.0;
        for (const auto& note : notes)
            if (t >= note[0] && t < note[0] + note[1])
            {
                midi = note[2] + vibrato * std::sin (2.0 * M_PI * 5.0 * t);
                const double a = std::min ({ 1.0, (t - note[0]) / 0.02, (note[0] + note[1] - t) / 0.02 });
                env = a;
            }
        if (midi > 0.0)
            phase += 2.0 * M_PI * 440.0 * std::pow (2.0, (midi - 69.0) / 12.0) / sr;
        x[i] = (float) (env * (0.3 * std::sin (phase) + 0.02 * std::sin (2.0 * phase))) + 0.004f * n (rng) * (float) (0.3 + env);
    }
    return x;
}
} // namespace

TEST ("whistle: a whistled tune (C6-G6) is found with the whistle source, not with the voice range")
{
    const double sr = 44100.0;
    const std::vector<std::array<double, 3>> tune { { { 0.2, 0.4, 84 } }, { { 0.7, 0.3, 86 } }, { { 1.1, 0.3, 88 } }, { { 1.5, 0.6, 91 } }, { { 2.2, 0.4, 84 } } };
    const auto x = whistle (sr, 2.8, tune);
    const auto voice = analyse (x.data(), (int64_t) x.size(), sr);
    const auto w = analyse (x.data(), (int64_t) x.size(), sr, SoundSource::whistle);
    std::printf ("    voice range: %zu notes; whistle: %zu notes:", voice.notes.size(), w.notes.size());
    for (const auto& n : w.notes) std::printf (" %.2f", n.pitch());
    std::printf ("\n");
    CHECK_MSG (w.notes.size() == tune.size(), "%zu whistle notes, want %zu", w.notes.size(), tune.size());
    if (w.notes.size() == tune.size())
        for (size_t i = 0; i < tune.size(); ++i)
        {
            CHECK_MSG (std::abs (w.notes[i].pitch() - tune[i][2]) < 0.3, "note %zu: %.2f, want %.0f", i, w.notes[i].pitch(), tune[i][2]);
            CHECK_MSG (std::abs ((double) w.notes[i].start / sr - tune[i][0]) < 0.04, "note %zu starts at %.3f s", i, (double) w.notes[i].start / sr);
        }
    // The voice range cannot hold these notes (all above 1100 Hz): whatever it reports is not the tune.
    size_t right = 0;
    for (const auto& n : voice.notes)
        for (const auto& t : tune)
            right += std::abs (n.pitch() - t[2]) < 0.5;
    CHECK_MSG (right < tune.size(), "the voice range found the whole tune (%zu notes right)", right);
}

TEST ("whistle: low and high whistles (F5 to C8) and breath-only noise")
{
    const double sr = 48000.0;
    for (double key : { 77.0, 84.0, 96.0, 105.0 })
    {
        const auto x = whistle (sr, 1.0, { { { 0.2, 0.6, key } } });
        const auto w = analyse (x.data(), (int64_t) x.size(), sr, SoundSource::whistle);
        CHECK_MSG (w.notes.size() == 1 && std::abs (w.notes[0].pitch() - key) < 0.3, "key %.0f: %zu notes, first %.2f", key, w.notes.size(),
                   w.notes.empty() ? 0.0 : w.notes[0].pitch());
    }
    const auto breath = signals::noise (sr, 1.0, 0.05f);
    CHECK (analyse (breath.data(), (int64_t) breath.size(), sr, SoundSource::whistle).notes.empty());
}

TEST ("whistle: a voice take still analyses the same with the default source")
{
    const double sr = 44100.0;
    const auto x = signals::voice (sr, 1.5, [] (double) { return 220.0; });
    const auto a = analyse (x.data(), (int64_t) x.size(), sr);
    const auto b = analyse (x.data(), (int64_t) x.size(), sr, SoundSource::voice);
    CHECK (a.notes.size() == b.notes.size() && a.track.frames.size() == b.track.frames.size());
    for (size_t i = 0; i < std::min (a.track.frames.size(), b.track.frames.size()); ++i)
        if (a.track.frames[i].f0 != b.track.frames[i].f0) { CHECK (false); break; }
}

TEST ("whistle: the live view follows a whistle with the whistle range")
{
    const double sr = 44100.0;
    const auto x = whistle (sr, 2.0, { { { 0.2, 0.6, 84 } }, { { 1.0, 0.6, 91 } } });
    LivePitchTracker::Params p;
    p.detector = PitchDetector::paramsFor (SoundSource::whistle);
    LivePitchTracker live (sr, p);
    for (size_t i = 0; i < x.size(); i += 256)
        live.push (x.data() + i, (int) std::min<size_t> (256, x.size() - i));
    const auto notes = live.notes();
    CHECK_MSG (notes.size() == 2 && std::abs (notes[0].midi - 84) < 0.3 && std::abs (notes[1].midi - 91) < 0.3, "%zu live notes, first %.2f",
               notes.size(), notes.empty() ? 0.0 : notes[0].midi);
    CHECK (live.provisionalLatencySeconds() < 0.03);
}
