#include "cantor/PitchCurve.h"

#include <algorithm>

namespace cantor
{

namespace
{
    /** Hann-weighted average of the voiced pitch around frame i, within [fa, fb). Its first
        null sits below typical vibrato rates. */
    double slowPitch (const PitchTrack& track, size_t fa, size_t fb, size_t i, ptrdiff_t half)
    {
        double sum = 0.0, weights = 0.0;
        const auto a = std::max<ptrdiff_t> ((ptrdiff_t) fa, (ptrdiff_t) i - half);
        const auto b = std::min<ptrdiff_t> ((ptrdiff_t) fb - 1, (ptrdiff_t) i + half);
        for (auto m = a; m <= b; ++m)
        {
            if (! track.isVoiced ((size_t) m))
                continue;
            const double w = 0.5 * (1.0 + std::cos (M_PI * double (m - (ptrdiff_t) i) / double (half + 1)));
            sum += w * track.midi ((size_t) m);
            weights += w;
        }
        return sum / weights;
    }
}

NoteExpression measureExpression (const PitchTrack& track, const Note& note, const PitchCurveParams& params)
{
    constexpr double edgeSeconds = 0.05;       // scoops and releases are not vibrato
    constexpr double minRate = 3.5, maxRate = 9.0;
    constexpr double minCycles = 2.0, minRegularity = 0.5, minDepthCents = 8.0;

    NoteExpression result;
    const double frameSeconds = track.hop / track.sampleRate;
    const auto edge = (int64_t) (edgeSeconds * track.sampleRate);
    const auto a = (size_t) std::clamp<int64_t> ((note.start + edge) / track.hop + 1, 0, (int64_t) track.frames.size());
    const auto b = (size_t) std::clamp<int64_t> ((note.end - edge) / track.hop, (int64_t) a, (int64_t) track.frames.size());
    const auto half = (ptrdiff_t) std::lround (0.5 * params.driftSmoothingSeconds / frameSeconds);

    std::vector<double> fast;
    double low = 1e9, high = -1e9;
    for (size_t i = a; i < b; ++i)
    {
        if (! track.isVoiced (i)) { fast.push_back (0.0); continue; }
        const double slow = slowPitch (track, a, b, i, half);
        low = std::min (low, slow);
        high = std::max (high, slow);
        fast.push_back (track.midi (i) - slow);
    }
    if (high < low)
        return result;
    result.driftCents = 100.0 * (high - low);

    // Vibrato: the strongest repetition of the fast part at a plausible rate.
    const auto minLag = (size_t) std::ceil (1.0 / (maxRate * frameSeconds));
    const auto maxLag = std::min ((size_t) (1.0 / (minRate * frameSeconds)), (size_t) ((double) fast.size() / minCycles));
    auto regularity = [&] (size_t lag)
    {
        double xy = 0.0, xx = 0.0, yy = 0.0;
        for (size_t i = 0; i + lag < fast.size(); ++i)
        {
            xy += fast[i] * fast[i + lag];
            xx += fast[i] * fast[i];
            yy += fast[i + lag] * fast[i + lag];
        }
        return xx > 0.0 && yy > 0.0 ? xy / std::sqrt (xx * yy) : 0.0;
    };
    size_t bestLag = 0;
    double best = minRegularity;
    for (size_t lag = std::max<size_t> (minLag, 2); lag < maxLag; ++lag)
    {
        const double r = regularity (lag);
        if (r > best && r >= regularity (lag - 1) && r >= regularity (lag + 1)) { best = r; bestLag = lag; }
    }
    if (bestLag == 0)
        return result;

    double power = 0.0;
    for (double v : fast) power += v * v;
    const double depth = 100.0 * std::sqrt (2.0 * power / (double) fast.size());
    if (depth < minDepthCents)
        return result;
    const double y0 = regularity (bestLag - 1), y2 = regularity (bestLag + 1), denom = y0 - 2.0 * best + y2;
    const double lag = (double) bestLag + (denom < -1e-12 ? std::clamp (0.5 * (y0 - y2) / denom, -0.5, 0.5) : 0.0);
    result.vibratoRate = 1.0 / (lag * frameSeconds);
    result.vibratoDepth = depth;
    return result;
}

std::vector<float> computePitchOffsets (const PitchTrack& track, const NoteList& notes, const PitchCurveParams& params)
{
    const size_t n = track.frames.size();
    std::vector<float> offsets (n, 0.0f);
    if (n == 0 || notes.empty())
        return offsets;

    const double frameSeconds = track.hop / track.sampleRate;
    const auto driftHalf = (ptrdiff_t) std::lround (0.5 * params.driftSmoothingSeconds / frameSeconds);

    struct Span { size_t begin, end; };
    std::vector<Span> spans;

    for (const auto& note : notes)
    {
        const auto fa = (size_t) std::clamp<int64_t> ((note.start + track.hop - 1) / track.hop, 0, (int64_t) n);
        const auto fb = (size_t) std::clamp<int64_t> ((note.end + track.hop - 1) / track.hop, (int64_t) fa, (int64_t) n);
        if (fb <= fa)
            continue;
        spans.push_back ({ fa, fb });

        const bool expression = note.driftCorrection != 0.0 || note.modulationScale != 1.0;

        for (size_t i = fa; i < fb; ++i)
        {
            double off = note.pitchShift;

            if (expression && track.isVoiced (i))
            {
                const double slow = slowPitch (track, fa, fb, i, driftHalf);
                const double fast = track.midi (i) - slow;
                off += -note.driftCorrection * (slow - note.originalPitch) + (note.modulationScale - 1.0) * fast;
            }

            offsets[i] = (float) off;
        }
    }

    if (spans.empty())
        return offsets;

    // Hold each note's edge value across gaps (split at the gap midpoint).
    std::fill (offsets.begin(), offsets.begin() + (ptrdiff_t) spans.front().begin, offsets[spans.front().begin]);
    for (size_t s = 0; s + 1 < spans.size(); ++s)
    {
        const size_t a = spans[s].end, b = spans[s + 1].begin;
        const size_t mid = a + (b > a ? (b - a) / 2 : 0);
        for (size_t i = a; i < b; ++i)
            offsets[i] = i < mid ? offsets[a - 1] : offsets[b];
    }
    std::fill (offsets.begin() + (ptrdiff_t) spans.back().end, offsets.end(), offsets[spans.back().end - 1]);

    // Raised-cosine smoothing for transitions.
    const auto half = (ptrdiff_t) std::lround (0.5 * params.transitionSeconds / frameSeconds);
    if (half < 1)
        return offsets;

    std::vector<double> kernel ((size_t) (2 * half + 1));
    double kernelSum = 0.0;
    for (ptrdiff_t k = -half; k <= half; ++k)
        kernelSum += kernel[(size_t) (k + half)] = 0.5 * (1.0 + std::cos (M_PI * (double) k / (double) (half + 1)));

    std::vector<float> smoothed (n);
    for (size_t i = 0; i < n; ++i)
    {
        double acc = 0.0;
        for (ptrdiff_t k = -half; k <= half; ++k)
        {
            const auto j = (size_t) std::clamp<ptrdiff_t> ((ptrdiff_t) i + k, 0, (ptrdiff_t) n - 1);
            acc += kernel[(size_t) (k + half)] * offsets[j];
        }
        smoothed[i] = (float) (acc / kernelSum);
    }
    return smoothed;
}

} // namespace cantor
