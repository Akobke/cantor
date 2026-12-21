#pragma once

// Internal to cantor_core: the per-frame YIN stage and path-search costs shared by the offline
// PitchDetector and the streaming LivePitchTracker, so both find exactly the same candidates.

#include "cantor/FFT.h"
#include "cantor/PitchDetector.h"

#include <algorithm>
#include <cmath>
#include <complex>
#include <vector>

namespace cantor::detail
{

// Path search costs, in units of aperiodicity per frame (hop ~5 ms).
constexpr double candidateLimit = 0.8;    // dips shallower than this are never a pitch
constexpr size_t maxCandidates = 12;
constexpr double longPeriodCost = 0.04;   // per octave: multiples of the true period dip almost as deep
constexpr double jumpCost = 0.6;          // per octave between neighbouring frames
constexpr double voicingChangeCost = 0.08;
constexpr double clearAperiodicity = 0.15; // frames this periodic set the take's voice level
constexpr size_t minClearFrames = 40;      // ~0.2 s

struct Candidate { double midi, cost, aperiodicity; };

/** Cost of moving from state i of one frame to state j of the next (0 = unvoiced, k + 1 = candidate k). */
inline double transitionCost (const std::vector<Candidate>& prev, size_t i, const std::vector<Candidate>& now, size_t j)
{
    if ((i == 0) != (j == 0))
        return voicingChangeCost;
    if (j > 0)
        return jumpCost * std::abs (now[j - 1].midi - prev[i - 1].midi) / 12.0;
    return 0.0;
}

/** The unvoiced cost of a frame whose level (neighbour minimum) is `level`, given the clear-voice reference. */
inline double unvoicedCostAt (double level, double reference, const PitchDetector::Params& params)
{
    constexpr double rampDb = 6.0;
    const double db = 20.0 * std::log10 (std::max (1e-9, level) / reference);
    const double loudness = std::clamp ((db + params.loudWithinDb + rampDb) / rampDb, 0.0, 1.0);
    return params.voicingThreshold + (params.loudVoicingThreshold - params.voicingThreshold) * loudness;
}

/** YIN on one frame: RMS and the pitch candidates (every dip of the normalised difference). */
class YinFrame
{
public:
    YinFrame (double sampleRate, const PitchDetector::Params& p)
        : params (p), rate (sampleRate),
          tauMax ((int) std::ceil (sampleRate / p.minHz)),
          tauMin (std::max (2, (int) std::floor (sampleRate / p.maxHz))),
          window (tauMax), length (window + tauMax + 1),
          fftSize (FFT::nextPowerOfTwo (length)), fft (fftSize),
          frame ((size_t) length), prefix ((size_t) length + 1), a ((size_t) fftSize), b ((size_t) fftSize),
          d ((size_t) tauMax + 2), cmnd ((size_t) tauMax + 2)
    {
    }

    /** Samples per frame; frame i is centred on sample i * hop and starts length / 2 before it. */
    int frameLength() const { return length; }

    /** `input` holds frameLength() samples. Returns the frame's RMS; fills `found`. */
    float analyse (const float* input, std::vector<Candidate>& found)
    {
        std::copy (input, input + length, frame.begin());
        found.clear();

        // A DC offset would pass the silence gate and swamp the tiny differences below.
        double mean = 0.0;
        for (const float v : frame)
            mean += v;
        mean /= length;
        for (float& v : frame)
            v -= (float) mean;

        prefix[0] = 0.0;
        for (int i = 0; i < length; ++i)
            prefix[(size_t) i + 1] = prefix[(size_t) i] + (double) frame[(size_t) i] * frame[(size_t) i];

        // RMS over the centred integration window.
        const int rmsStart = (length - window) / 2;
        const double rms = std::sqrt ((prefix[(size_t) (rmsStart + window)] - prefix[(size_t) rmsStart]) / window);
        if (rms < params.silenceRms)
            return (float) rms;

        // Cross-correlation r(tau) = sum_{j<W} x[j] x[j+tau] via FFT.
        std::fill (a.begin(), a.end(), std::complex<float> {});
        std::fill (b.begin(), b.end(), std::complex<float> {});
        for (int i = 0; i < window; ++i)
            a[(size_t) i] = frame[(size_t) i];
        for (int i = 0; i < length; ++i)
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

        int shortest = tauMin;
        for (int tau = tauMin; tau < tauMax; ++tau)
        {
            const double y0 = cmnd[(size_t) tau - 1], y1 = cmnd[(size_t) tau], y2 = cmnd[(size_t) tau + 1];
            if (y1 > candidateLimit || y1 > y0 || y1 >= y2)
                continue;
            if (found.empty())
                shortest = tau; // the cost ranks this frame's candidates; it must not make low voices unvoiced
            const double denom = y0 - 2.0 * y1 + y2;
            const double shift = denom > 1e-12 ? std::clamp (0.5 * (y0 - y2) / denom, -0.5, 0.5) : 0.0;
            const double aperiodicity = std::max (0.0, y1 - 0.25 * (y0 - y2) * shift);
            found.push_back ({ hzToMidi (rate / (tau + shift)),
                               aperiodicity + longPeriodCost * std::log2 ((double) tau / shortest), aperiodicity });
        }
        if (found.size() > maxCandidates)
        {
            std::partial_sort (found.begin(), found.begin() + (ptrdiff_t) maxCandidates, found.end(),
                               [] (const Candidate& l, const Candidate& r) { return l.cost < r.cost; });
            found.resize (maxCandidates);
        }
        return (float) rms;
    }

private:
    PitchDetector::Params params;
    double rate;
    int tauMax, tauMin, window, length, fftSize;
    FFT fft;
    std::vector<float> frame;
    std::vector<double> prefix;
    std::vector<std::complex<float>> a, b;
    std::vector<double> d, cmnd;
};

} // namespace cantor::detail
