// Sound quality guards from the audit (Sprint 8): purity of shifted notes, top end, stretched noise,
// sample-rate conversion, saved analyses and cancelling.

#include "Signals.h"
#include "TestHarness.h"
#include "cantor/AnalysisFile.h"
#include "cantor/Interpolation.h"
#include "cantor/MidiExport.h"

using namespace cantor;

namespace
{
/** Power spectrum of 65536 samples from `at` (Blackman-Harris). */
std::vector<double> spectrum (const std::vector<float>& x, size_t at)
{
    constexpr int n = 65536;
    FFT fft (n);
    std::vector<std::complex<float>> b (n);
    for (int i = 0; i < n; ++i)
    {
        const double p = 2 * M_PI * i / n;
        b[(size_t) i] = x[at + (size_t) i] * (float) (0.35875 - 0.48829 * std::cos (p) + 0.14128 * std::cos (2 * p) - 0.01168 * std::cos (3 * p));
    }
    fft.forward (b.data());
    std::vector<double> out (n / 2);
    for (size_t i = 0; i < out.size(); ++i) out[i] = std::norm (b[i]);
    return out;
}

/** Level of the harmonics of a steady tone near f0 over everything else, dB. */
double purityDb (const std::vector<float>& x, double sr, double f0)
{
    const auto p = spectrum (x, 22050);
    const double bin = 65536.0 / sr;
    double best = 0.0, exact = f0;
    for (double f = f0 * 0.995; f < f0 * 1.005; f += f0 * 2e-5)
    {
        double sum = 0.0;
        for (int h = 1; h * f < 8000.0; ++h) sum += p[(size_t) std::lround (h * f * bin)];
        if (sum > best) { best = sum; exact = f; }
    }
    double in = 0.0, all = 0.0;
    std::vector<char> harmonic (p.size(), 0);
    for (int h = 1; h * exact < sr / 2 - 50; ++h)
        for (int k = -6; k <= 6; ++k)
            harmonic[(size_t) std::clamp<int64_t> (std::lround (h * exact * bin) + k, 0, (int64_t) p.size() - 1)] = 1;
    for (auto i = (size_t) (40 * bin); i < p.size(); ++i)
    {
        all += p[i];
        if (harmonic[i]) in += p[i];
    }
    return 10.0 * std::log10 (in / (all - in + 1e-20));
}

std::vector<float> shifted (const std::vector<float>& x, double sr, double semitones, SoundSource source)
{
    const auto a = analyse (x.data(), (int64_t) x.size(), sr, source);
    auto notes = a.notes;
    CHECK (! notes.empty());
    for (auto& n : notes) n.pitchShift = semitones;
    return render (x.data(), (int64_t) x.size(), a.track, a.marks, notes);
}

double levelDb (const std::vector<float>& x, double sr, double lo, double hi)
{
    const auto p = spectrum (x, 22050);
    double sum = 0.0;
    for (auto i = (size_t) (lo * 65536 / sr); i < (size_t) (hi * 65536 / sr); ++i) sum += p[i];
    return 10.0 * std::log10 (sum + 1e-20);
}

std::vector<float> tone (double sr, double seconds, double hz, double level = 0.5)
{
    std::vector<float> x ((size_t) (sr * seconds));
    for (size_t i = 0; i < x.size(); ++i) x[i] = (float) (level * std::sin (2 * M_PI * hz * (double) i / sr));
    return x;
}
}

TEST ("quality: shifted steady notes stay pure (sub-sample pitch marks)")
{
    for (const double hz : { 130.0, 220.3, 440.7, 783.1, 1046.5 })
    {
        const auto x = signals::voice (44100, 2.5, [=] (double) { return hz; });
        for (const double st : { -4.0, -1.0, 0.3, 4.0 })
        {
            const double db = purityDb (shifted (x, 44100, st, SoundSource::voice), 44100, hz * std::exp2 (st / 12));
            CHECK_MSG (db > 70.0, "voice %.1f Hz %+.1f st: %.1f dB (whole-sample marks gave 23-52)", hz, st, db);
        }
    }
    for (const double hz : { 1046.5, 2093.0, 3136.0 })
    {
        const auto x = tone (44100, 2.5, hz);
        for (const double st : { -2.0, 0.5, 2.0 })
        {
            const double db = purityDb (shifted (x, 44100, st, SoundSource::whistle), 44100, hz * std::exp2 (st / 12));
            CHECK_MSG (db > 55.0, "whistle %.1f Hz %+.1f st: %.1f dB (whole-sample marks gave 12-44)", hz, st, db);
        }
    }
}

TEST ("quality: a shifted bright note keeps its top end")
{
    std::vector<float> x (110250);
    for (size_t i = 0; i < x.size(); ++i)
    {
        double v = 0.0;
        for (int h = 1; h * 220.3 < 18000; ++h) v += std::sin (h * 2 * M_PI * 220.3 * (double) i / 44100) / h;
        x[i] = (float) (0.25 * v);
    }
    const auto y = shifted (x, 44100, 1.0, SoundSource::voice);
    for (const double f : { 8000.0, 11000.0, 14000.0 })
    {
        const double change = levelDb (y, 44100, f, f + 3000) - levelDb (x, 44100, f, f + 3000);
        CHECK_MSG (std::abs (change) < 0.8, "%.0f-%.0f Hz changed by %+.2f dB (cubic interpolation lost 1-2)", f, f + 3000, change);
    }
}

TEST ("quality: stretched noise keeps its level and does not flutter")
{
    const double sr = 44100;
    const auto x = signals::noise (sr, 2.0, 0.3f);
    PitchTrack track;
    track.sampleRate = sr;
    track.hop = 221;
    track.frames.resize (x.size() / 221 + 1);
    for (const double k : { 0.6, 1.5, 2.0 })
    {
        Note n;
        n.id = 1; n.start = 22050; n.end = 44100;
        n.outStart = 22050; n.outEnd = 22050 + (int64_t) (22050 * k);
        const auto y = render (x.data(), (int64_t) x.size(), track, {}, { n });
        const double level = 20 * std::log10 (signals::rms (y, 23000, 34000) / signals::rms (x, 23000, 34000));
        // Power at each position within the 5 ms grain grid.
        double low = 1e9, high = 0.0;
        for (size_t z = 0; z < 10; ++z)
        {
            double e = 0.0;
            for (size_t g = 105; g < 155; ++g)
                for (size_t j = 0; j < 22; ++j) { const float v = y[g * 221 + z * 22 + j]; e += (double) v * v; }
            low = std::min (low, e); high = std::max (high, e);
        }
        const double ripple = 10 * std::log10 (high / low);
        CHECK_MSG (std::abs (level) < 0.5 && ripple < 1.6, "x%.1f: level %+.2f dB (was -2), ripple %.1f dB (was 2.9)", k, level, ripple);
    }
}

TEST ("resample: no delay, flat, nothing aliases, exact length")
{
    for (const auto& [from, to] : { std::pair { 48000.0, 44100.0 }, { 44100.0, 48000.0 }, { 96000.0, 44100.0 }, { 44100.0, 96000.0 }, { 44100.0, 88200.0 }, { 44100.0, 47999.5 } })
    {
        for (const double hz : { 100.0, 1000.0, 10000.0, 18000.0 })
        {
            const auto y = resample (tone (from, 1.0, hz), from, to);
            CHECK (y.size() == (size_t) std::llround (std::floor (from) * to / from));
            const auto want = tone (to, 1.0, hz);
            const std::vector<float> a (want.begin() + 4000, want.end() - 4000), b (y.begin() + 4000, y.begin() + (ptrdiff_t) want.size() - 4000);
            CHECK_MSG (signals::snrDb (a, b) > 75.0, "%.0f -> %.1f, %.0f Hz: %.1f dB from the ideal tone", from, to, hz, signals::snrDb (a, b));
        }
    }
    for (const double hz : { 23000.0, 30000.0, 40000.0 })
    {
        const auto y = resample (tone (96000, 1.0, hz), 96000, 44100);
        const double db = 20 * std::log10 (signals::rms (y, 4000, 40000) / (0.5 / std::sqrt (2.0)) + 1e-12);
        CHECK_MSG (db < -80.0, "%.0f Hz at 96 kHz leaves %.1f dB at 44.1 kHz", hz, db);
    }
    CHECK (resample ({}, 48000, 44100).empty());
    CHECK (resample ({ 1.0f }, 48000, 48000) == std::vector<float> { 1.0f });
    CHECK (resample ({ 1.0f, 0.5f }, 44100, 48000).size() == 2);
}

TEST ("analysis file: bit-exact round trip; damaged, cut or foreign data is refused")
{
    const auto x = signals::voice (44100, 1.5, [] (double t) { return t < 0.7 ? 220.0 : 247.0; });
    const auto a = analyse (x.data(), (int64_t) x.size(), 44100);
    const AnalysisKey key { 44100, (int64_t) x.size(), SoundSource::voice };
    const auto bytes = saveAnalysis (a, key);
    const auto b = loadAnalysis (bytes.data(), bytes.size(), key);
    CHECK (b.has_value());
    if (! b) return;
    auto notes = a.notes;
    notes[0].pitchShift = 2.0;
    CHECK (b->notes == a.notes && b->marks.positions == a.marks.positions);
    CHECK (render (x.data(), (int64_t) x.size(), a.track, a.marks, notes) == render (x.data(), (int64_t) x.size(), b->track, b->marks, notes));
    CHECK (analysisId (bytes) == analysisId (saveAnalysis (*b, key)));

    CHECK (! loadAnalysis (bytes.data(), bytes.size(), { 48000, key.numSamples, key.source }));
    CHECK (! loadAnalysis (bytes.data(), bytes.size(), { 44100, key.numSamples + 1, key.source }));
    CHECK (! loadAnalysis (bytes.data(), bytes.size(), { 44100, key.numSamples, SoundSource::whistle }));
    CHECK (! loadAnalysis (nullptr, 0, key));
    for (size_t cut = 0; cut < bytes.size(); cut += 97)
        CHECK (! loadAnalysis (bytes.data(), cut, key));
    for (size_t at = 0; at < bytes.size(); at += 131)
    {
        auto bad = bytes;
        bad[at] ^= 0x10;
        CHECK (! loadAnalysis (bad.data(), bad.size(), key));
    }
}

TEST ("cancel: analysis, render and MIDI preview stop at once")
{
    const auto x = signals::voice (44100, 20.0, [] (double) { return 220.0; });
    const std::atomic<bool> stop { true };
    const auto a = analyse (x.data(), (int64_t) x.size(), 44100, SoundSource::voice, &stop);
    CHECK (a.track.frames.empty() && a.notes.empty());
    const auto preview = renderMidiPreview ({ { 0.0, 10.0, 60, 100, {} } }, 44100, 0.0, 441000, &stop);
    CHECK (signals::rms (preview, 0, preview.size()) == 0.0);
}
