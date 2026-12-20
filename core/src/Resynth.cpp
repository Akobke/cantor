#include "cantor/Resynth.h"
#include "cantor/NoteSegmenter.h"
#include "cantor/PitchDetector.h"

#include <algorithm>

namespace cantor
{

namespace
{
    constexpr double unvoicedGrainSeconds = 0.005; // half-length (and hop) of pass-through grains
    constexpr double muteFadeSeconds = 0.005;
    constexpr double markSearchRange = 0.2;        // +- fraction of a period for correlation tracking
    constexpr double peakSnapRange = 0.08;         // +- fraction of a period for peak snapping
    constexpr double maxPeriodRatio = 2.0;         // mark spacing accepted up to this x expected period
    constexpr double minCrossfadeFraction = 0.5;   // of a period: shorter crossfades would click

    double frameF0 (const PitchTrack& track, int64_t sample)
    {
        const auto i = (size_t) std::clamp<int64_t> ((sample + track.hop / 2) / track.hop, 0, (int64_t) track.frames.size() - 1);
        return track.frames[i].f0;
    }

    bool voicedAt (const PitchTrack& track, int64_t sample)
    {
        return ! track.frames.empty() && frameF0 (track, sample) > 0.0;
    }

    /** Hermite (Catmull-Rom) interpolation; out-of-range samples read as zero. */
    float sampleAt (const float* x, int64_t n, double pos)
    {
        const auto i = (int64_t) std::floor (pos);
        const auto f = (float) (pos - (double) i);
        auto at = [&] (int64_t k) { return k >= 0 && k < n ? x[k] : 0.0f; };

        if (f == 0.0f)
            return at (i);

        const float y0 = at (i - 1), y1 = at (i), y2 = at (i + 1), y3 = at (i + 2);
        const float c1 = 0.5f * (y2 - y0);
        const float c2 = y0 - 2.5f * y1 + 2.0f * y2 - 0.5f * y3;
        const float c3 = 0.5f * (y3 - y0) + 1.5f * (y1 - y2);
        return ((c3 * f + c2) * f + c1) * f + y1;
    }

    double correlation (const float* x, int64_t n, int64_t a, int64_t b, int len)
    {
        double xy = 0.0, xx = 0.0, yy = 0.0;
        for (int j = -len / 2; j < len / 2; ++j)
        {
            const int64_t ia = a + j, ib = b + j;
            if (ia < 0 || ib < 0 || ia >= n || ib >= n)
                continue;
            xy += (double) x[ia] * x[ib];
            xx += (double) x[ia] * x[ia];
            yy += (double) x[ib] * x[ib];
        }
        return xx > 0.0 && yy > 0.0 ? xy / std::sqrt (xx * yy) : 0.0;
    }
}

PitchMarks findPitchMarks (const float* x, int64_t n, const PitchTrack& track)
{
    PitchMarks marks;
    const size_t numFrames = track.frames.size();

    for (size_t i = 0; i < numFrames;)
    {
        if (! track.isVoiced (i)) { ++i; continue; }
        size_t j = i;
        while (j < numFrames && track.isVoiced (j))
            ++j;

        const int64_t regionStart = std::max<int64_t> (0, track.frameToSample (i) - track.hop / 2);
        const int64_t regionEnd = std::min<int64_t> (n, track.frameToSample (j) - track.hop / 2);
        i = j;

        auto periodAt = [&] (int64_t s) { const double f0 = frameF0 (track, s); return f0 > 0.0 ? track.sampleRate / f0 : 0.0; };

        // First mark: the largest-magnitude sample of the first period; its sign sets polarity.
        double period = periodAt (regionStart);
        if (period <= 0.0)
            continue;
        int64_t mark = regionStart;
        for (int64_t s = regionStart; s < std::min<int64_t> (regionEnd, regionStart + (int64_t) period); ++s)
            if (std::abs (x[s]) > std::abs (x[mark]))
                mark = s;
        const float polarity = x[mark] >= 0.0f ? 1.0f : -1.0f;

        while (mark < regionEnd)
        {
            marks.positions.push_back (mark);

            period = periodAt (mark);
            if (period <= 0.0)
                break;

            const auto predicted = mark + (int64_t) std::lround (period);
            if (predicted >= regionEnd)
                break;

            const auto range = std::max<int64_t> (1, (int64_t) (markSearchRange * period));
            int64_t best = predicted;
            double bestCorr = -2.0;
            for (int64_t d = -range; d <= range; ++d)
            {
                const double c = correlation (x, n, mark, predicted + d, (int) period);
                if (c > bestCorr) { bestCorr = c; best = predicted + d; }
            }

            const auto snap = std::max<int64_t> (1, (int64_t) (peakSnapRange * period));
            int64_t peak = best;
            for (int64_t s = std::max<int64_t> (0, best - snap); s <= std::min<int64_t> (n - 1, best + snap); ++s)
                if (polarity * x[s] > polarity * x[peak])
                    peak = s;

            mark = std::max (mark + 1, peak);
        }
    }

    return marks;
}

Analysis analyse (const float* samples, int64_t numSamples, double sampleRate)
{
    Analysis a;
    a.track = PitchDetector().analyse (samples, numSamples, sampleRate);
    a.marks = findPitchMarks (samples, numSamples, a.track);
    a.notes = NoteSegmenter().segment (a.track);
    return a;
}

std::vector<float> render (const float* x, int64_t n, const PitchTrack& track, const PitchMarks& marks,
                           const NoteList& notes, const PitchCurveParams& curveParams)
{
    std::vector<float> out ((size_t) std::max<int64_t> (0, n), 0.0f);
    if (n <= 0 || track.frames.empty())
        return out;

    const auto offsets = computePitchOffsets (track, notes, curveParams);
    const auto& m = marks.positions;

    auto ratioAt = [&] (double t)
    {
        const double f = std::clamp (t / track.hop, 0.0, (double) offsets.size() - 1.0);
        const auto i = (size_t) f;
        const double frac = f - (double) i;
        const double off = i + 1 < offsets.size() ? offsets[i] * (1.0 - frac) + offsets[i + 1] * frac : offsets[i];
        return std::exp2 (off / 12.0);
    };

    // A grain copies source audio around `src` to output around `out`. Voiced grains may
    // reach at most `reach` samples (about one period) from their centre so they never
    // contain a neighbouring pulse; unvoiced grains can stretch as far as needed.
    struct Grain { double out, src, reach, gain; };
    constexpr double unlimited = 1e18;
    std::vector<Grain> grains;

    const double unvoicedHop = std::max (1.0, std::round (unvoicedGrainSeconds * track.sampleRate));

    // Output time u maps to source time t. Identity until the time map lands (BL-060).
    auto sourceTimeAt = [] (double u) { return u; };

    double u = 0.0;
    bool wasVoiced = false, steppedOffMarks = false;
    while (u < (double) n)
    {
        const double t = sourceTimeAt (u);
        const auto ts = (int64_t) std::lround (t);

        // Nearest analysis mark.
        size_t k = (size_t) (std::lower_bound (m.begin(), m.end(), ts) - m.begin());
        if (k == m.size() || (k > 0 && ts - m[k - 1] < m[k] - ts))
            k = k == 0 ? 0 : k - 1;

        const double f0 = frameF0 (track, ts);
        const double expected = f0 > 0.0 ? track.sampleRate / f0 : 0.0;

        if (! m.empty() && expected > 0.0 && std::abs ((double) (m[k] - ts)) <= 0.75 * expected)
        {
            // Mark spacing is the real period; the f0 track only sanity-checks it (it can be
            // off, e.g. a sub-octave frame, on real voices). A much larger spacing is a gap
            // between runs of marks.
            auto inRange = [&] (double d) { return d > 0.0 && d <= maxPeriodRatio * expected; };
            auto spacingAt = [&] (size_t a, size_t b)
            {
                const auto d = (double) (m[b] - m[a]);
                return inRange (d) ? d : expected;
            };

            // Entering a voiced region, or a new run of marks after an irregular gap: lock onto
            // the mark so grain timing does not drift and unedited audio stays exact.
            const bool runStart = k == 0 || ! inRange ((double) (m[k] - m[k - 1]));
            if (! wasVoiced || ((runStart || steppedOffMarks) && (double) m[k] != u))
            {
                // Only ever move forward past the previous grain, and only to a mark close to
                // the current position: jumping to a distant run would skip (silence) the
                // unvoiced audio in between.
                size_t target = k;
                if (! grains.empty() && (double) m[target] <= grains.back().out && target + 1 < m.size())
                    ++target;
                const bool ahead = grains.empty() || (double) m[target] > grains.back().out;
                if (ahead && std::abs ((double) m[target] - u) <= 0.75 * expected)
                {
                    k = target;
                    u = (double) m[k]; // identity map: output == source time
                }
            }
            const double next = k + 1 < m.size() ? spacingAt (k, k + 1) : expected;
            const double prev = k > 0 ? spacingAt (k - 1, k) : expected;
            const double step = std::max (1.0, next / ratioAt (t));
            steppedOffMarks = k + 1 >= m.size() || ! inRange ((double) (m[k + 1] - m[k]));

            grains.push_back ({ u, (double) m[k], std::max (next, prev), 1.0 });
            u += step;
            wasVoiced = true;
            continue;
        }

        grains.push_back ({ u, t, unlimited, 1.0 });
        wasVoiced = false;

        // Enter voiced mode on the next mark if it falls within this hop.
        double nextU = u + unvoicedHop;
        auto up = std::upper_bound (m.begin(), m.end(), ts);
        if (up != m.end() && (double) *up < sourceTimeAt (nextU) && voicedAt (track, *up))
            nextU = (double) *up;
        u = nextU;
    }

    // Each neighbouring pair (a, b) crossfades over the stretch both grains can reach, so the
    // windows sum to exactly one (identity, raised pitch, unvoiced, moderate lowering). When
    // that stretch gets shorter than the minimum fade (pitch lowered towards an octave), each
    // grain keeps a fade of the minimum length at the edge of its reach and the windows start
    // to leave a gap, as in classic TD-PSOLA. The change between the two regimes is continuous.
    struct Fade { double outBegin, outLength, inBegin, inLength; }; // a's fade-out, b's fade-in
    auto crossfade = [&] (const Grain& a, const Grain& b) -> Fade
    {
        const double lo = std::max (a.out, b.out - b.reach);
        const double hi = std::min (b.out, a.out + a.reach);
        const double minimum = minCrossfadeFraction * std::min ({ b.out - a.out, a.reach, b.reach });
        if (hi - lo >= minimum)
            return { lo, hi - lo, lo, hi - lo };
        return { std::max (a.out, hi - minimum), minimum, std::min (b.out - minimum, lo), minimum };
    };

    for (size_t g = 0; g < grains.size(); ++g)
    {
        const auto& gr = grains[g];
        const auto in = g > 0 ? crossfade (grains[g - 1], gr) : Fade { 0, 0, -1.0, 0.0 };
        const auto outFade = g + 1 < grains.size() ? crossfade (gr, grains[g + 1]) : Fade { (double) n, 0.0, 0, 0 };
        const double inEnd = in.inBegin + in.inLength;

        const auto first = (int64_t) std::max (0.0, std::ceil (in.inBegin));
        const auto last = (int64_t) std::min ((double) n - 1, std::floor (outFade.outBegin + outFade.outLength));
        const double srcOffset = gr.src - gr.out;

        for (int64_t o = first; o <= last; ++o)
        {
            const double p = (double) o;
            double w = 1.0;
            if (p < inEnd)
                w = in.inLength > 0.0 ? 0.5 * (1.0 - std::cos (M_PI * (p - in.inBegin) / in.inLength)) : 1.0;
            else if (p > outFade.outBegin)
                w = outFade.outLength > 0.0 ? 0.5 * (1.0 + std::cos (M_PI * (p - outFade.outBegin) / outFade.outLength)) : 1.0;
            if (w <= 0.0)
                continue;
            out[(size_t) o] += (float) (w * gr.gain) * sampleAt (x, n, p + srcOffset);
        }
    }

    // Muted notes.
    const auto fade = std::max<int64_t> (1, (int64_t) (muteFadeSeconds * track.sampleRate));
    for (const auto& note : notes)
    {
        if (! note.muted)
            continue;
        for (int64_t s = std::max<int64_t> (0, note.start - fade); s < std::min<int64_t> (n, note.end + fade); ++s)
        {
            const double in = std::clamp ((double) (s - (note.start - fade)) / fade, 0.0, 1.0);
            const double outFade = std::clamp ((double) (note.end + fade - s) / fade, 0.0, 1.0);
            const double gain = 1.0 - std::min (in, outFade);
            out[(size_t) s] *= (float) gain;
        }
    }

    return out;
}

} // namespace cantor
