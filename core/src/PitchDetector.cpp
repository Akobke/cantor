#include "cantor/PitchDetector.h"
#include "YinFrame.h"

#include <algorithm>
#include <cmath>
#include <complex>

namespace cantor
{

namespace
{
    using namespace detail;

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
                    const double c = cost[i] + transitionCost (candidates[t - 1], i, now, j);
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
        constexpr size_t reach = 2; // frames on each side, ~10 ms
        for (size_t t = 0; t < n; ++t)
        {
            float level = track.frames[t].rms;
            for (size_t k = t > reach ? t - reach : 0; k <= t + reach && k < n; ++k)
                level = std::min (level, track.frames[k].rms);
            cost[t] = unvoicedCostAt (level, reference, params);
        }
        return cost;
    }
}

PitchTrack PitchDetector::analyse (const float* samples, int64_t numSamples, double sampleRate, CancelFlag cancel) const
{
    PitchTrack track;
    track.sampleRate = sampleRate;
    track.hop = std::max (1, (int) std::lround (params.hopSeconds * sampleRate));

    YinFrame yin (sampleRate, params);
    const int frameLen = yin.frameLength();

    const size_t numFrames = numSamples > 0 ? (size_t) (numSamples / track.hop + 1) : 0;
    track.frames.resize (numFrames);
    std::vector<std::vector<Candidate>> candidates (numFrames);
    std::vector<float> frame ((size_t) frameLen);

    for (size_t fi = 0; fi < numFrames; ++fi)
    {
        if (isCancelled (cancel))
            return {};
        const int64_t start = (int64_t) fi * track.hop - frameLen / 2;
        for (int i = 0; i < frameLen; ++i)
        {
            const int64_t s = start + i;
            frame[(size_t) i] = (s >= 0 && s < numSamples) ? samples[s] : 0.0f;
        }
        track.frames[fi].rms = yin.analyse (frame.data(), candidates[fi]);
    }

    choosePath (track, candidates, unvoicedCosts (track, candidates, params));
    cleanUpTrack (track, std::max (1, (int) std::lround (params.minVoicedSeconds / params.hopSeconds)));
    return track;
}

} // namespace cantor
