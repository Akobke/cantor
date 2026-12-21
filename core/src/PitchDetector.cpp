#include "cantor/PitchDetector.h"
#include "cantor/FFT.h"

#include <algorithm>
#include <cmath>
#include <complex>

namespace cantor
{

namespace
{
    // Path search costs, in units of aperiodicity per frame (hop ~5 ms).
    constexpr double candidateLimit = 0.8;    // dips shallower than this are never a pitch
    constexpr size_t maxCandidates = 12;
    constexpr double longPeriodCost = 0.04;   // per octave: multiples of the true period dip almost as deep
    constexpr double jumpCost = 0.6;          // per octave between neighbouring frames
    constexpr double voicingChangeCost = 0.08;

    struct Candidate { double midi, cost, aperiodicity; };

    /** Cheapest path through each frame's pitch candidates or "unvoiced", so one misleading
        frame cannot cause an octave jump (Viterbi, as in pYIN and Praat). */
    void choosePath (PitchTrack& track, const std::vector<std::vector<Candidate>>& candidates, const std::vector<double>& unvoicedCost)
    {
        const size_t n = candidates.size();
        std::vector<std::vector<int>> from (n);
        std::vector<double> cost, next; // index 0 = unvoiced, i + 1 = candidate i

        for (size_t t = 0; t < n; ++t)
        {
            const auto& now = candidates[t];
            next.assign (now.size() + 1, 0.0);
            from[t].assign (now.size() + 1, 0);
            for (size_t j = 0; j <= now.size(); ++j)
            {
                const double local = j == 0 ? (now.empty() ? 0.0 : unvoicedCost[t]) : now[j - 1].cost;
                double best = t == 0 ? 0.0 : 1e30;
                for (size_t i = 0; i < cost.size(); ++i)
                {
                    double c = cost[i];
                    if ((i == 0) != (j == 0))
                        c += voicingChangeCost;
                    else if (j > 0)
                        c += jumpCost * std::abs (now[j - 1].midi - candidates[t - 1][i - 1].midi) / 12.0;
                    if (c < best) { best = c; from[t][j] = (int) i; }
                }
                next[j] = best + local;
            }
            cost.swap (next);
        }

        int j = n > 0 ? (int) (std::min_element (cost.begin(), cost.end()) - cost.begin()) : 0;
        for (size_t t = n; t-- > 0;)
        {
            auto& f = track.frames[t];
            if (j > 0)
            {
                const auto& c = candidates[t][(size_t) j - 1];
                f.f0 = midiToHz (c.midi);
                f.confidence = (float) std::clamp (1.0 - c.aperiodicity, 0.0, 1.0);
            }
            j = from[t][(size_t) j];
        }
    }

    constexpr double clearAperiodicity = 0.15; // frames this periodic set the take's voice level
    constexpr size_t minClearFrames = 40;      // ~0.2 s

    /** Drops very short voiced runs and applies a 3-point median within each remaining one. */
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

    /** Per-frame cost of "unvoiced" in the path search: the voicing threshold, higher for loud frames. */
    std::vector<double> unvoicedCosts (const PitchTrack& track, const std::vector<std::vector<Candidate>>& candidates, const PitchDetector::Params& params)
    {
        const size_t n = candidates.size();
        std::vector<double> cost (n, params.voicingThreshold);
        if (params.loudVoicingThreshold <= params.voicingThreshold)
            return cost;

        std::vector<float> clear;
        for (size_t t = 0; t < n; ++t)
            if (std::any_of (candidates[t].begin(), candidates[t].end(), [] (const Candidate& c) { return c.aperiodicity < clearAperiodicity; }))
                clear.push_back (track.frames[t].rms);
        if (clear.size() < minClearFrames)
            return cost;
        const auto p90 = clear.begin() + (ptrdiff_t) (clear.size() * 9 / 10);
        std::nth_element (clear.begin(), p90, clear.end());
        const double reference = std::max (1e-9, (double) *p90);

        // A frame is loud only if its neighbours are too: frames that straddle a hard onset see part
        // of the note in their window, measure loud and rough, and must not start the note early.
        constexpr double rampDb = 6.0;
        constexpr size_t reach = 2; // frames on each side, ~10 ms
        for (size_t t = 0; t < n; ++t)
        {
            float level = track.frames[t].rms;
            for (size_t k = t > reach ? t - reach : 0; k <= t + reach && k < n; ++k)
                level = std::min (level, track.frames[k].rms);
            const double db = 20.0 * std::log10 (std::max (1e-9, (double) level) / reference);
            const double loudness = std::clamp ((db + params.loudWithinDb + rampDb) / rampDb, 0.0, 1.0);
            cost[t] = params.voicingThreshold + (params.loudVoicingThreshold - params.voicingThreshold) * loudness;
        }
        return cost;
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
    std::vector<std::vector<Candidate>> candidates (numFrames);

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

        // A DC offset would pass the silence gate and swamp the tiny differences below.
        double mean = 0.0;
        for (const float v : frame)
            mean += v;
        mean /= frameLen;
        for (float& v : frame)
            v -= (float) mean;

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

        // Every dip of the normalised difference is a possible period.
        auto& found = candidates[fi];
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
            found.push_back ({ hzToMidi (sampleRate / (tau + shift)),
                               aperiodicity + longPeriodCost * std::log2 ((double) tau / shortest), aperiodicity });
        }
        if (found.size() > maxCandidates)
        {
            std::partial_sort (found.begin(), found.begin() + (ptrdiff_t) maxCandidates, found.end(),
                               [] (const Candidate& l, const Candidate& r) { return l.cost < r.cost; });
            found.resize (maxCandidates);
        }
    }

    choosePath (track, candidates, unvoicedCosts (track, candidates, params));
    cleanUpTrack (track, std::max (1, (int) std::lround (params.minVoicedSeconds / params.hopSeconds)));
    return track;
}

} // namespace cantor
