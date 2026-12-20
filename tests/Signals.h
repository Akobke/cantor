#pragma once

// Synthetic test signals and measurements shared by tests.

#include "cantor/FFT.h"
#include "cantor/Types.h"

#include <algorithm>
#include <functional>
#include <random>
#include <vector>

namespace signals
{
using Curve = std::function<double (double /*seconds*/)>;

/** Default spectral envelope: three vowel-like formants (~/a/) on a -6 dB/oct tilt. */
inline double vowelEnvelope (double hz)
{
    auto peak = [hz] (double fc, double bw, double gain) { const double d = (hz - fc) / bw; return gain / (1.0 + d * d); };
    return (peak (700, 110, 1.0) + peak (1220, 120, 0.5) + peak (2600, 160, 0.25)) * 300.0 / std::max (hz, 100.0);
}

/** Additive harmonic voice following an f0 curve (Hz; <= 0 means silence) with a fixed
    spectral envelope. Harmonics up to 8 kHz. Peak-normalised to 0.5. */
inline std::vector<float> voice (double sr, double seconds, const Curve& f0, const Curve& envelope = vowelEnvelope)
{
    const auto n = (size_t) (sr * seconds);
    std::vector<float> out (n, 0.0f);
    double phase = 0.0;
    for (size_t i = 0; i < n; ++i)
    {
        const double f = f0 ((double) i / sr);
        if (f <= 0.0) { phase = 0.0; continue; }
        phase += 2.0 * M_PI * f / sr;
        double s = 0.0;
        for (int h = 1; h * f < std::min (8000.0, 0.45 * sr); ++h)
            s += envelope (h * f) * std::sin (h * phase);
        out[i] = (float) s;
    }
    float peak = 0.0f;
    for (float v : out) peak = std::max (peak, std::abs (v));
    if (peak > 0.0f)
        for (float& v : out) v *= 0.5f / peak;
    return out;
}

inline std::vector<float> noise (double sr, double seconds, float level, unsigned seed = 1)
{
    std::mt19937 rng (seed);
    std::uniform_real_distribution<float> d (-level, level);
    std::vector<float> out ((size_t) (sr * seconds));
    for (auto& v : out) v = d (rng);
    return out;
}

inline double snrDb (const std::vector<float>& ref, const std::vector<float>& test)
{
    double s = 0.0, e = 0.0;
    for (size_t i = 0; i < std::min (ref.size(), test.size()); ++i)
    {
        s += (double) ref[i] * ref[i];
        e += ((double) ref[i] - test[i]) * ((double) ref[i] - test[i]);
    }
    return e == 0.0 ? 300.0 : 10.0 * std::log10 (s / e);
}

inline double rms (const std::vector<float>& x, size_t a, size_t b)
{
    double s = 0.0;
    for (size_t i = a; i < b; ++i) s += (double) x[i] * x[i];
    return std::sqrt (s / std::max<size_t> (1, b - a));
}

inline float maxStep (const std::vector<float>& x, size_t a, size_t b)
{
    float m = 0.0f;
    for (size_t i = a + 1; i < b; ++i) m = std::max (m, std::abs (x[i] - x[i - 1]));
    return m;
}

/** Median of the voiced frames' MIDI pitch within [t0, t1) seconds. */
inline double medianMidi (const cantor::PitchTrack& track, double t0, double t1)
{
    std::vector<double> v;
    for (size_t i = 0; i < track.frames.size(); ++i)
    {
        const double t = (double) track.frameToSample (i) / track.sampleRate;
        if (t >= t0 && t < t1 && track.isVoiced (i))
            v.push_back (track.midi (i));
    }
    if (v.empty()) return 0.0;
    std::nth_element (v.begin(), v.begin() + (ptrdiff_t) v.size() / 2, v.end());
    return v[v.size() / 2];
}

/** Cepstrally smoothed log-magnitude envelope (dB) averaged over [a, b). */
inline std::vector<double> envelopeDb (const std::vector<float>& x, size_t a, size_t b, int lifter)
{
    const int N = 2048;
    cantor::FFT fft (N);
    std::vector<double> logMag (N / 2 + 1, 0.0);
    int frames = 0;
    std::vector<std::complex<float>> buf (N);
    for (size_t s = a; s + N <= b; s += N / 4, ++frames)
    {
        for (int i = 0; i < N; ++i)
            buf[(size_t) i] = x[s + (size_t) i] * (float) (0.5 - 0.5 * std::cos (2 * M_PI * i / N));
        fft.forward (buf.data());
        for (int k = 0; k <= N / 2; ++k)
            logMag[(size_t) k] += std::log (std::abs (buf[(size_t) k]) + 1e-9);
    }
    for (auto& v : logMag) v /= std::max (1, frames);

    // Real cepstrum, lifter, back to spectrum.
    for (int k = 0; k < N; ++k)
        buf[(size_t) k] = (float) logMag[(size_t) (k <= N / 2 ? k : N - k)];
    fft.inverse (buf.data());
    for (int q = lifter; q <= N - lifter; ++q)
        buf[(size_t) q] = 0.0f;
    fft.forward (buf.data());

    std::vector<double> env (N / 2 + 1);
    for (int k = 0; k <= N / 2; ++k)
        env[(size_t) k] = 20.0 / std::log (10.0) * buf[(size_t) k].real();
    return env;
}
} // namespace signals
