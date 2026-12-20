#include "cantor/PitchDetector.h"
#include "cantor/FFT.h"

#include <algorithm>
#include <complex>

namespace cantor
{

namespace
{
    constexpr double octaveRatio = 0.5;              // a period multiple must halve the aperiodicity to win ...
    constexpr double octaveMinAperiodicity = 0.04;   // ... and is only considered when the first dip is not clean

    /** Replace isolated octave jumps (x2 / x0.5 vs both neighbours) and apply a 3-point
        median within each voiced run to remove single-frame glitches. */
    void cleanUpTrack (PitchTrack& track, int minVoicedFrames)
    {
        auto& f = track.frames;
        const size_t n = f.size();

        // Drop very short voiced runs.
        for (size_t i = 0; i < n;)
        {
            if (f[i].f0 <= 0.0) { ++i; continue; }
            size_t j = i;
            while (j < n && f[j].f0 > 0.0)
                ++j;
            if ((int) (j - i) < minVoicedFrames)
                for (size_t k = i; k < j; ++k)
                    f[k].f0 = 0.0;
            i = j;
        }

        std::vector<double> midi (n, 0.0);
        for (size_t i = 0; i < n; ++i)
            if (f[i].f0 > 0.0)
                midi[i] = hzToMidi (f[i].f0);

        for (size_t i = 1; i + 1 < n; ++i)
        {
            if (f[i - 1].f0 <= 0.0 || f[i].f0 <= 0.0 || f[i + 1].f0 <= 0.0)
                continue;

            const double neighbours = 0.5 * (midi[i - 1] + midi[i + 1]);
            const double dev = midi[i] - neighbours;
            if (std::abs (std::abs (dev) - 12.0) < 1.5)
                midi[i] -= 12.0 * (dev > 0 ? 1.0 : -1.0);
        }

        std::vector<double> out = midi;
        for (size_t i = 1; i + 1 < n; ++i)
        {
            if (f[i - 1].f0 <= 0.0 || f[i].f0 <= 0.0 || f[i + 1].f0 <= 0.0)
                continue;
            double a = midi[i - 1], b = midi[i], c = midi[i + 1];
            out[i] = std::max (std::min (a, b), std::min (std::max (a, b), c));
        }

        for (size_t i = 0; i < n; ++i)
            if (f[i].f0 > 0.0)
                f[i].f0 = midiToHz (out[i]);
    }
}

PitchTrack PitchDetector::analyse (const float* samples, int64_t numSamples, double sampleRate) const
{
    PitchTrack track;
    track.sampleRate = sampleRate;
    track.hop = std::max (1, (int) std::lround (params.hopSeconds * sampleRate));

    const int tauMax = (int) std::ceil (sampleRate / params.minHz);
    const int tauMin = std::max (2, (int) std::floor (sampleRate / params.maxHz));
    const int window = tauMax;           // integration window W
    const int frameLen = window + tauMax + 1;
    const int fftSize = FFT::nextPowerOfTwo (frameLen);
    FFT fft (fftSize);

    const size_t numFrames = numSamples > 0 ? (size_t) (numSamples / track.hop + 1) : 0;
    track.frames.resize (numFrames);

    std::vector<float> frame ((size_t) frameLen);
    std::vector<double> prefix ((size_t) frameLen + 1);
    std::vector<std::complex<float>> a ((size_t) fftSize), b ((size_t) fftSize);
    std::vector<double> d ((size_t) tauMax + 2), cmnd ((size_t) tauMax + 2);

    for (size_t fi = 0; fi < numFrames; ++fi)
    {
        const int64_t centre = (int64_t) fi * track.hop;
        const int64_t start = centre - frameLen / 2;

        for (int i = 0; i < frameLen; ++i)
        {
            const int64_t s = start + i;
            frame[(size_t) i] = (s >= 0 && s < numSamples) ? samples[s] : 0.0f;
        }

        prefix[0] = 0.0;
        for (int i = 0; i < frameLen; ++i)
            prefix[(size_t) i + 1] = prefix[(size_t) i] + (double) frame[(size_t) i] * frame[(size_t) i];

        // RMS over the centred integration window.
        const int rmsStart = (frameLen - window) / 2;
        const double rms = std::sqrt ((prefix[(size_t) (rmsStart + window)] - prefix[(size_t) rmsStart]) / window);

        auto& out = track.frames[fi];
        out.rms = (float) rms;

        if (rms < params.silenceRms)
            continue;

        // Cross-correlation r(tau) = sum_{j<W} x[j] x[j+tau] via FFT.
        std::fill (a.begin(), a.end(), std::complex<float> {});
        std::fill (b.begin(), b.end(), std::complex<float> {});
        for (int i = 0; i < window; ++i)
            a[(size_t) i] = frame[(size_t) i];
        for (int i = 0; i < frameLen; ++i)
            b[(size_t) i] = frame[(size_t) i];
        fft.forward (a.data());
        fft.forward (b.data());
        for (int i = 0; i < fftSize; ++i)
            b[(size_t) i] = std::conj (a[(size_t) i]) * b[(size_t) i];
        fft.inverse (b.data());

        const double e1 = prefix[(size_t) window];
        d[0] = 0.0;
        cmnd[0] = 1.0;
        double running = 0.0;
        for (int tau = 1; tau <= tauMax; ++tau)
        {
            const double e2 = prefix[(size_t) (tau + window)] - prefix[(size_t) tau];
            d[(size_t) tau] = std::max (0.0, e1 + e2 - 2.0 * (double) b[(size_t) tau].real());
            running += d[(size_t) tau];
            cmnd[(size_t) tau] = running > 0.0 ? d[(size_t) tau] * tau / running : 1.0;
        }

        int best = -1;
        for (int tau = tauMin; tau < tauMax; ++tau)
        {
            if (cmnd[(size_t) tau] < params.yinThreshold)
            {
                while (tau + 1 < tauMax && cmnd[(size_t) tau + 1] < cmnd[(size_t) tau])
                    ++tau;
                best = tau;
                break;
            }
        }

        if (best < 0)
        {
            best = tauMin;
            for (int tau = tauMin; tau < tauMax; ++tau)
                if (cmnd[(size_t) tau] < cmnd[(size_t) best])
                    best = tau;
        }

        // A strong formant on the 2nd/3rd harmonic can make a fraction of the true period
        // dip below the threshold. Prefer a multiple of the period that is clearly more periodic.
        for (int mult = 2; mult <= 3; ++mult)
        {
            const int centre = best * mult;
            if (centre + 2 > tauMax)
                break;
            const int span = std::max (1, centre / 20);
            int cand = centre;
            for (int tau = std::max (tauMin, centre - span); tau <= std::min (tauMax - 1, centre + span); ++tau)
                if (cmnd[(size_t) tau] < cmnd[(size_t) cand])
                    cand = tau;
            if (cmnd[(size_t) best] > octaveMinAperiodicity && cmnd[(size_t) cand] < octaveRatio * cmnd[(size_t) best])
            {
                best = cand;
                break;
            }
        }

        const double aperiodicity = cmnd[(size_t) best];
        out.confidence = (float) std::clamp (1.0 - aperiodicity, 0.0, 1.0);

        if (aperiodicity > params.voicingThreshold)
            continue;

        double refined = best;
        if (best > tauMin && best < tauMax - 1)
        {
            const double y0 = cmnd[(size_t) best - 1], y1 = cmnd[(size_t) best], y2 = cmnd[(size_t) best + 1];
            const double denom = y0 - 2.0 * y1 + y2;
            if (std::abs (denom) > 1e-12)
                refined += std::clamp (0.5 * (y0 - y2) / denom, -0.5, 0.5);
        }

        out.f0 = sampleRate / refined;
    }

    cleanUpTrack (track, std::max (1, (int) std::lround (params.minVoicedSeconds / params.hopSeconds)));
    return track;
}

} // namespace cantor
