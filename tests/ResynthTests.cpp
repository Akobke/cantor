#include "Signals.h"
#include "TestHarness.h"

#include "cantor/PitchDetector.h"
#include "cantor/Resynth.h"

using namespace cantor;

namespace
{
    constexpr double sr = 44100.0;

    /** 0.1 s silence, 1 s note, 0.1 s silence. */
    std::vector<float> singleNote (double hz, double vibratoSt = 0.0)
    {
        return signals::voice (sr, 1.2, [=] (double t)
        {
            if (t < 0.1 || t > 1.1) return 0.0;
            return hz * std::exp2 (vibratoSt / 12.0 * std::sin (2 * M_PI * 5.5 * t));
        });
    }

    std::vector<float> renderWith (const std::vector<float>& x, const Analysis& a, const NoteList& notes)
    {
        return render (x.data(), (int64_t) x.size(), a.track, a.marks, notes);
    }

    PitchTrack reanalyse (const std::vector<float>& y)
    {
        return PitchDetector().analyse (y.data(), (int64_t) y.size(), sr);
    }
}

TEST ("resynth: unedited render reproduces the source")
{
    // Voice + consonant-like noise burst + voice.
    auto x = singleNote (196.0, 0.4);
    const auto burst = signals::noise (sr, 0.05, 0.2f, 7);
    for (size_t i = 0; i < burst.size(); ++i)
        x[(size_t) (0.5 * sr) + i] += burst[i];

    const auto a = analyse (x.data(), (int64_t) x.size(), sr);
    CHECK (! a.notes.empty());
    CHECK (! a.marks.positions.empty());
    const auto y = renderWith (x, a, a.notes);
    const double snr = signals::snrDb (x, y);
    CHECK_MSG (snr >= 60.0, "identity SNR %.1f dB", snr);
}

// Regression: real vocals have octave jumps where the f0 track and pitch-mark spacing
// disagree; grains must stay locked to marks (was 20 dB identity SNR on real vocals).
TEST ("resynth: identity stays exact across octave jumps and breathy noise")
{
    auto f0 = [] (double t)
    {
        if (t < 0.05 || t > 1.15) return 0.0;
        const double base = t < 0.4 ? 110.0 : (t < 0.8 ? 587.0 : 147.0);
        return base * std::exp2 (0.7 / 12.0 * std::sin (2 * M_PI * 6.0 * t));
    };
    auto x = signals::voice (sr, 1.2, f0);
    const auto breath = signals::noise (sr, 1.2, 0.03f, 3);
    for (size_t i = 0; i < x.size(); ++i)
        x[i] += breath[i];

    const auto a = analyse (x.data(), (int64_t) x.size(), sr);
    const double snr = signals::snrDb (x, renderWith (x, a, a.notes));
    CHECK_MSG (snr >= 60.0, "identity SNR %.1f dB", snr);
}

// BL-041: re-detected pitch within +-5 cents of target, level preserved, no clicks.
TEST ("resynth: pitch shift accuracy +-1..12 semitones")
{
    for (double hz : { 110.0, 220.0, 392.0 })
    {
        const auto x = singleNote (hz);
        const auto a = analyse (x.data(), (int64_t) x.size(), sr);
        CHECK_MSG (a.notes.size() == 1, "%.0f Hz: %zu notes", hz, a.notes.size());
        if (a.notes.size() != 1)
            continue;

        const double srcRms = signals::rms (x, (size_t) (0.2 * sr), (size_t) (1.0 * sr));
        const float srcStep = signals::maxStep (x, 0, x.size());

        for (double shift : { -12.0, -7.0, -3.0, -1.0, 1.0, 3.0, 7.0, 12.0 })
        {
            if (hz * std::exp2 (shift / 12.0) < 65.0) // below the detector's range
                continue;

            auto notes = a.notes;
            notes[0].pitchShift = shift;
            const auto y = renderWith (x, a, notes);
            CHECK (y.size() == x.size());

            const double got = signals::medianMidi (reanalyse (y), 0.25, 0.95);
            const double want = hzToMidi (hz) + shift;
            CHECK_MSG (std::abs (got - want) * 100.0 < 5.0, "%.0f Hz shift %+.0f: got %.3f want %.3f", hz, shift, got, want);

            const double outRms = signals::rms (y, (size_t) (0.2 * sr), (size_t) (1.0 * sr));
            const double levelDb = 20.0 * std::log10 (outRms / srcRms);
            CHECK_MSG (std::abs (levelDb) < 3.0, "%.0f Hz shift %+.0f: level %.2f dB", hz, shift, levelDb);

            // Upward shifts raise the true sample-to-sample slope of the waveform by the pitch
            // ratio; anything far beyond that is a discontinuity.
            const double allowed = 1.5 * std::max (1.0, std::exp2 (shift / 12.0));
            const float step = signals::maxStep (y, 0, y.size());
            CHECK_MSG (step <= allowed * srcStep, "%.0f Hz shift %+.0f: max step %.4f vs source %.4f", hz, shift, step, srcStep);
        }
    }
}

// BL-040s: neighbouring notes with different shifts get a smooth transition.
TEST ("resynth: smooth transition between differently shifted notes")
{
    auto f0 = [] (double t) { return t < 0.1 || t > 1.3 ? 0.0 : (t < 0.7 ? 220.0 : midiToHz (hzToMidi (220.0) + 2.0)); };
    const auto x = signals::voice (sr, 1.4, f0);
    const auto a = analyse (x.data(), (int64_t) x.size(), sr);
    CHECK_MSG (a.notes.size() == 2, "%zu notes", a.notes.size());
    if (a.notes.size() != 2)
        return;

    auto notes = a.notes;
    notes[1].pitchShift = 5.0; // jump becomes 7 semitones
    const auto y = renderWith (x, a, notes);
    const auto track = reanalyse (y);

    double maxJump = 0.0;
    for (size_t i = 1; i < track.frames.size(); ++i)
        if (track.isVoiced (i) && track.isVoiced (i - 1))
            maxJump = std::max (maxJump, std::abs (track.midi (i) - track.midi (i - 1)));
    CHECK_MSG (maxJump < 2.0, "largest frame-to-frame jump %.2f st", maxJump);
    CHECK (std::abs (signals::medianMidi (track, 0.85, 1.25) - (hzToMidi (220.0) + 7.0)) < 0.05);
}

// BL-050: formants stay put under PSOLA shifting, unlike naive resampling.
TEST ("resynth: formant preservation vs resampling baseline")
{
    const double hz = 150.0, shift = 5.0, ratio = std::exp2 (shift / 12.0);
    const auto x = singleNote (hz);
    const auto a = analyse (x.data(), (int64_t) x.size(), sr);
    auto notes = a.notes;
    for (auto& n : notes) n.pitchShift = shift;
    const auto y = renderWith (x, a, notes);

    // Naive pitch shift by resampling (changes speed too; we only compare the spectrum).
    std::vector<float> naive (x.size(), 0.0f);
    for (size_t i = 0; i < naive.size(); ++i)
    {
        const double pos = 0.1 * sr + (double) i * ratio;
        const auto k = (size_t) pos;
        if (k + 1 < x.size())
            naive[i] = (float) (x[k] + (pos - (double) k) * (x[k + 1] - x[k]));
    }

    const int lifter = 60;
    const auto ref = signals::envelopeDb (x, (size_t) (0.2 * sr), (size_t) (1.0 * sr), lifter);
    const auto psola = signals::envelopeDb (y, (size_t) (0.2 * sr), (size_t) (1.0 * sr), lifter);
    const auto base = signals::envelopeDb (naive, 0, (size_t) (0.7 * sr), lifter);

    auto distance = [&] (const std::vector<double>& e)
    {
        // Compare shapes (remove overall level) over 300 Hz - 4 kHz.
        const size_t k0 = (size_t) (300.0 / sr * 2048), k1 = (size_t) (4000.0 / sr * 2048);
        double meanDiff = 0.0;
        for (size_t k = k0; k < k1; ++k) meanDiff += e[k] - ref[k];
        meanDiff /= double (k1 - k0);
        double d = 0.0;
        for (size_t k = k0; k < k1; ++k) d += std::pow (e[k] - ref[k] - meanDiff, 2);
        return std::sqrt (d / double (k1 - k0));
    };

    const double dPsola = distance (psola), dBase = distance (base);
    CHECK_MSG (dPsola < 0.5 * dBase, "envelope distance psola %.2f dB vs resample %.2f dB", dPsola, dBase);
}

TEST ("resynth: muted note is silent, modulation scaling flattens vibrato")
{
    const auto x = singleNote (220.0, 0.6);
    const auto a = analyse (x.data(), (int64_t) x.size(), sr);
    CHECK (a.notes.size() == 1);
    if (a.notes.size() != 1)
        return;

    auto muted = a.notes;
    muted[0].muted = true;
    const auto y = renderWith (x, a, muted);
    CHECK (signals::rms (y, (size_t) (0.2 * sr), (size_t) (1.0 * sr)) < 1e-4);

    auto flat = a.notes;
    flat[0].modulationScale = 0.0;
    const auto z = renderWith (x, a, flat);

    auto spread = [] (const PitchTrack& t)
    {
        std::vector<double> v;
        for (size_t i = 0; i < t.frames.size(); ++i)
        {
            const double s = (double) t.frameToSample (i) / sr;
            if (s > 0.3 && s < 0.9 && t.isVoiced (i)) v.push_back (t.midi (i));
        }
        double mean = 0.0, var = 0.0;
        for (double m : v) mean += m;
        mean /= (double) v.size();
        for (double m : v) var += (m - mean) * (m - mean);
        return std::sqrt (var / (double) v.size());
    };

    const double before = spread (a.track), after = spread (reanalyse (z));
    CHECK_MSG (after < 0.3 * before, "pitch std-dev %.3f -> %.3f st", before, after);
}

// BL-071: re-rendering only what changed must give the same audio as a full render.
TEST ("render: incremental update equals full render")
{
    const double sr = 44100.0;
    auto x = signals::voice (sr, 4.0, [] (double t)
    { const int i = (int) (t / 0.8); return t - i * 0.8 < 0.6 ? 160.0 * std::exp2 ((i * 3 % 7) / 12.0) : 0.0; });
    const auto hiss = signals::noise (sr, 4.0, 0.01f);
    for (size_t i = 0; i < x.size(); ++i) x[i] += hiss[i];
    const auto n = (int64_t) x.size();
    const auto a = analyse (x.data(), n, sr);
    CHECK_MSG (a.notes.size() == 5, "%zu notes", a.notes.size());
    if (a.notes.size() != 5) return;

    auto notes = a.notes;
    auto audio = render (x.data(), n, a.track, a.marks, notes);
    auto step = [&] (const char* what, const std::function<void (NoteList&)>& edit, int64_t maxRange)
    {
        const auto before = notes;
        edit (notes);
        const auto range = renderChanges (x.data(), n, a.track, a.marks, before, notes, audio);
        const auto full = render (x.data(), n, a.track, a.marks, notes);
        CHECK_MSG (signals::snrDb (full, audio) > 100.0, "%s: %.1f dB", what, signals::snrDb (full, audio));
        CHECK_MSG (range.end - range.start <= maxRange, "%s rewrote %.2f s", what, (double) (range.end - range.start) / sr);
    };
    const auto phrase = (int64_t) (1.2 * sr);
    step ("shift", [] (NoteList& l) { l[2].pitchShift = 3.0; }, phrase);
    step ("mute", [] (NoteList& l) { l[4].muted = true; }, phrase);
    step ("flatten", [] (NoteList& l) { l[0].modulationScale = 0.0; l[0].driftCorrection = 1.0; }, phrase);
    step ("unmute", [] (NoteList& l) { l[4].muted = false; }, phrase);
    step ("all down", [] (NoteList& l) { for (auto& m : l) m.pitchShift -= 7.0; }, n);
    step ("split", [&] (NoteList& l) { NoteOps::split (l, a.track, l[1].id, (l[1].start + l[1].end) / 2); }, n);
    step ("back", [&] (NoteList& l) { l = a.notes; }, n);
    step ("early edit", [] (NoteList& l) { l[0].pitchShift = -2.0; }, phrase);
    step ("later edit", [] (NoteList& l) { l[3].pitchShift = 2.0; }, phrase);
    step ("first again", [] (NoteList& l) { l[0].pitchShift = -11.3; }, phrase);
    step ("reset", [&] (NoteList& l) { l = a.notes; }, n);
    step ("nothing", [] (NoteList&) {}, 0);
    CHECK_MSG (signals::snrDb (x, audio) > 100.0, "undoing everything gives %.1f dB", signals::snrDb (x, audio));
}
