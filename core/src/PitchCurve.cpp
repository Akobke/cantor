#include "cantor/PitchCurve.h"

#include <algorithm>

namespace cantor
{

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
                // Hann-weighted average: its first null sits below typical vibrato rates.
                double sum = 0.0, weights = 0.0;
                const auto a = std::max<ptrdiff_t> ((ptrdiff_t) fa, (ptrdiff_t) i - driftHalf);
                const auto b = std::min<ptrdiff_t> ((ptrdiff_t) fb - 1, (ptrdiff_t) i + driftHalf);
                for (auto m = a; m <= b; ++m)
                {
                    if (! track.isVoiced ((size_t) m))
                        continue;
                    const double w = 0.5 * (1.0 + std::cos (M_PI * double (m - (ptrdiff_t) i) / double (driftHalf + 1)));
                    sum += w * track.midi ((size_t) m);
                    weights += w;
                }

                const double slow = sum / weights;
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
