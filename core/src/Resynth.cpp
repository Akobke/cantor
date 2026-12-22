#include "cantor/Resynth.h"
#include "cantor/Interpolation.h"
#include "cantor/NoteSegmenter.h"
#include "cantor/PitchDetector.h"

#include <algorithm>
#include <array>

namespace cantor
{

namespace
{
    constexpr double unvoicedGrainSeconds = 0.005; // half-length (and hop) of pass-through grains
    constexpr double muteFadeSeconds = 0.005;
    constexpr double markSearchRange = 0.2;        // +- fraction of a period for correlation tracking
    constexpr double peakRange = 0.08;             // +- fraction of a period searched for the waveform peak
    constexpr double peakPull = 0.05;              // of the distance to that peak, per period: stops drift without jitter
    constexpr double markGrid = 1024.0;            // marks per sample, see PitchMarks
    constexpr double maxPeriodRatio = 2.0;         // mark spacing accepted up to this x expected period
    constexpr double minCrossfadeFraction = 0.5;   // of a period: shorter crossfades would click

    double frameF0 (const PitchTrack& track, int64_t sample)
    {
        const auto i = (size_t) std::clamp<int64_t> ((sample + track.hop / 2) / track.hop, 0, (int64_t) track.frames.size() - 1);
        return track.frames[i].f0;
    }

    /** Vertex of the parabola through three equally spaced values, relative to the middle one (-0.5..0.5). */
    double vertex (double y0, double y1, double y2)
    {
        const double d = y0 - 2.0 * y1 + y2;
        return std::abs (d) > 1e-12 ? std::clamp (0.5 * (y0 - y2) / d, -0.5, 0.5) : 0.0;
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

PitchMarks findPitchMarks (const float* x, int64_t n, const PitchTrack& track, CancelFlag cancel)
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

        // Position of the sample peak near `at`, to a fraction of a sample.
        auto peakNear = [&] (int64_t at, int64_t reach)
        {
            int64_t peak = std::clamp<int64_t> (at, 0, n - 1);
            for (int64_t s = std::max<int64_t> (0, at - reach); s <= std::min<int64_t> (n - 1, at + reach); ++s)
                if (polarity * x[s] > polarity * x[peak])
                    peak = s;
            return (double) peak + (peak > 0 && peak + 1 < n ? vertex (x[peak - 1], x[peak], x[peak + 1]) : 0.0);
        };

        double exact = peakNear (mark, 0); // `mark` is this to the nearest sample
        while (mark < regionEnd)
        {
            if (isCancelled (cancel))
                return {};
            const double onGrid = std::round (exact * markGrid) / markGrid;
            if (marks.positions.empty() || onGrid > marks.positions.back())
                marks.positions.push_back (onGrid);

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

            // The period to a fraction of a sample. It is added to the exact position, so rounding never builds up.
            const double spacing = (double) (best - mark)
                                 + vertex (correlation (x, n, mark, best - 1, (int) period), bestCorr,
                                           correlation (x, n, mark, best + 1, (int) period));
            exact += spacing;
            const double peak = peakNear ((int64_t) std::llround (exact), std::max<int64_t> (1, (int64_t) (peakRange * period)));
            exact += peakPull * (peak - exact);
            const auto rounded = (int64_t) std::llround (exact);
            if (rounded <= mark)
                break;
            mark = rounded;
        }
    }

    return marks;
}

Analysis analyse (const float* samples, int64_t numSamples, double sampleRate, SoundSource source, CancelFlag cancel)
{
    Analysis a;
    a.track = PitchDetector (PitchDetector::paramsFor (source)).analyse (samples, numSamples, sampleRate, cancel);
    if (isCancelled (cancel))
        return a;
    const NoteSegmenter segmenter;
    a.notes = segmenter.segment (a.track);
    segmenter.rejectUnclear (a.track, a.notes);
    a.marks = findPitchMarks (samples, numSamples, a.track, cancel);
    return a;
}

namespace
{
/** Reads `count` source samples from `position` on (silence outside the source). A grain sits at one
    fraction of a sample throughout, so it needs a single filter; whole-sample positions are copied. */
void readSource (const float* x, int64_t n, double position, size_t count, std::vector<float>& out)
{
    auto start = (int64_t) std::floor (position);
    double fraction = position - (double) start;
    if (fraction > 1.0 - 1e-7) { ++start; fraction = 0.0; }
    out.assign (count, 0.0f);
    auto add = [&] (int64_t offset, float gain) // out[i] += gain * x[start + offset + i]
    {
        const auto s = start + offset;
        const auto a = std::clamp<int64_t> (-s, 0, (int64_t) count), b = std::clamp<int64_t> (n - s, a, (int64_t) count);
        const float* from = x + s;
        float* to = out.data();
        for (auto i = a; i < b; ++i)
            to[i] += gain * from[i];
    };
    if (fraction < 1e-7)
        return add (0, 1.0f);
    float c[FractionalDelay::taps];
    FractionalDelay::coefficients (fraction, c);
    for (int j = 0; j < FractionalDelay::taps; ++j)
        add (j - (FractionalDelay::half - 1), c[j]);
}

/** Renders output samples [from, to). The range must start and end in unvoiced audio (or at
    the ends of the source). */
void renderRange (const float* x, int64_t n, const PitchTrack& track, const PitchMarks& marks, const NoteList& notes,
                  const std::vector<float>& offsets, int64_t from, int64_t to, std::vector<float>& out, CancelFlag cancel)
{
    std::fill (out.begin() + from, out.begin() + to, 0.0f);
    const auto& m = marks.positions;
    const TimeMap map (notes, n);

    // A voiced stretch without any pitch change is copied like unvoiced audio. It begins and
    // ends at silence or noise, so no pitch-synchronous alignment is needed at its edges.
    std::vector<char> resynthesise (track.frames.size(), 0);
    for (size_t i = 0; i < track.frames.size();)
    {
        size_t j = i;
        bool edited = false;
        for (; j < track.frames.size() && track.isVoiced (j); ++j)
            edited |= std::abs (offsets[j]) > 1e-6f
                    || std::abs (map.stretchAt ((double) track.frameToSample (j)) - 1.0) > 1e-9;
        std::fill (resynthesise.begin() + (ptrdiff_t) i, resynthesise.begin() + (ptrdiff_t) j, (char) edited);
        i = j + 1;
    }
    auto voicedF0 = [&] (int64_t sample)
    {
        const auto i = (size_t) std::clamp<int64_t> ((sample + track.hop / 2) / track.hop, 0, (int64_t) track.frames.size() - 1);
        return resynthesise[i] ? track.frames[i].f0 : 0.0;
    };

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
    struct Grain { double out, src, reach; bool voiced; };
    constexpr double unlimited = 1e18;
    std::vector<Grain> grains;

    const double unvoicedHop = std::max (1.0, std::round (unvoicedGrainSeconds * track.sampleRate));

    // Output time u maps to source time t (D-010).
    auto sourceTimeAt = [&] (double u) { return map.sourceAt (u); };
    auto outputTimeOf = [&] (double mark) { return map.outputAt (mark); };

    // Start on the unvoiced grid and run until a grain lies past the range, so a partial render
    // blends its first and last samples exactly as a full render does: under a time map,
    // neighbouring unvoiced grains read from different source offsets.
    double u = std::floor ((double) from / unvoicedHop) * unvoicedHop;
    bool wasVoiced = false, steppedOffMarks = false;
    while (grains.empty() || grains.back().out < (double) to)
    {
        const double t = sourceTimeAt (u);
        const auto ts = (int64_t) std::lround (t);

        // Nearest analysis mark.
        size_t k = (size_t) (std::lower_bound (m.begin(), m.end(), t) - m.begin());
        if (k == m.size() || (k > 0 && t - m[k - 1] < m[k] - t))
            k = k == 0 ? 0 : k - 1;

        const double f0 = voicedF0 (ts);
        const double expected = f0 > 0.0 ? track.sampleRate / f0 : 0.0;

        if (! m.empty() && expected > 0.0 && std::abs (m[k] - t) <= 0.75 * expected)
        {
            // Mark spacing is the real period; the f0 track only sanity-checks it (it can be
            // off, e.g. a sub-octave frame, on real voices). A much larger spacing is a gap
            // between runs of marks.
            auto inRange = [&] (double d) { return d > 0.0 && d <= maxPeriodRatio * expected; };
            auto spacingAt = [&] (size_t a, size_t b)
            {
                const double d = m[b] - m[a];
                return inRange (d) ? d : expected;
            };

            // Entering a voiced region, or a new run of marks after an irregular gap: lock onto
            // the mark so grain timing does not drift and unedited audio stays exact.
            const bool runStart = k == 0 || ! inRange (m[k] - m[k - 1]);
            if (! wasVoiced || ((runStart || steppedOffMarks) && outputTimeOf (m[k]) != u))
            {
                // Only ever move forward past the previous grain, and only to a mark close to
                // the current position: jumping to a distant run would skip (silence) the
                // unvoiced audio in between.
                size_t target = k;
                if (! grains.empty() && outputTimeOf (m[target]) <= grains.back().out && target + 1 < m.size())
                    ++target;
                const bool ahead = grains.empty() || outputTimeOf (m[target]) > grains.back().out;
                if (ahead && std::abs (outputTimeOf (m[target]) - u) <= 0.75 * expected)
                {
                    k = target;
                    u = outputTimeOf (m[k]); // unedited timing: exactly the source position
                }
            }
            const double next = k + 1 < m.size() ? spacingAt (k, k + 1) : expected;
            const double prev = k > 0 ? spacingAt (k - 1, k) : expected;
            double step = std::max (1.0, next / ratioAt (t));
            if (voicedF0 ((int64_t) std::lround (sourceTimeAt (u + step))) <= 0.0)
                step = std::min (step, next); // leave the phrase promptly, whatever the edit
            steppedOffMarks = k + 1 >= m.size() || ! inRange (m[k + 1] - m[k]);

            grains.push_back ({ u, m[k], std::max (next, prev), true });
            u += step;
            wasVoiced = true;
            continue;
        }

        // Whole-sample offsets: unvoiced audio needs no alignment, so it is never interpolated.
        grains.push_back ({ u, u + std::round (t - u), unlimited, false });
        wasVoiced = false;

        // Enter voiced mode on the next mark if it falls within this hop.
        // Unvoiced grains sit on a fixed grid, so a phrase never depends on edits before it.
        double nextU = (std::floor (u / unvoicedHop) + 1.0) * unvoicedHop;
        auto up = std::upper_bound (m.begin(), m.end(), t);
        if (up != m.end() && *up < sourceTimeAt (nextU) && voicedF0 ((int64_t) std::llround (*up)) > 0.0)
            nextU = std::max (u + 1.0, outputTimeOf (*up));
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

    // Voiced grains are in phase, so windows that sum to one keep the level. Stretched noise is not:
    // its grains come from different places and their powers add, which would dip in the middle of every
    // crossfade (a flutter at the grain rate). The gain below makes up for that, from how alike they are.
    auto likeness = [&] (const Grain& a, const Grain& b)
    {
        const auto offsetA = (int64_t) std::llround (a.src - a.out), offsetB = (int64_t) std::llround (b.src - b.out);
        if (a.voiced || b.voiced || offsetA == offsetB)
            return 1.0;
        double xy = 0.0, xx = 0.0, yy = 0.0;
        for (auto o = (int64_t) std::ceil (a.out); o < (int64_t) b.out; ++o)
        {
            const auto i = o + offsetA, j = o + offsetB;
            if (i < 0 || j < 0 || i >= n || j >= n)
                continue;
            xy += (double) x[i] * x[j];
            xx += (double) x[i] * x[i];
            yy += (double) x[j] * x[j];
        }
        return xx > 0.0 && yy > 0.0 ? std::clamp (xy / std::sqrt (xx * yy), 0.0, 1.0) : 1.0;
    };
    auto makeUp = [] (double w, double alike)
    {
        return alike >= 1.0 ? 1.0 : 1.0 / std::sqrt (w * w + (1.0 - w) * (1.0 - w) + 2.0 * alike * w * (1.0 - w));
    };

    std::vector<float> read;
    double alikeIn = 1.0;
    for (size_t g = 0; g < grains.size(); ++g)
    {
        if (isCancelled (cancel))
            return;
        const auto& gr = grains[g];
        const auto in = g > 0 ? crossfade (grains[g - 1], gr) : Fade { 0, 0, (double) from, 0.0 };
        const auto outFade = g + 1 < grains.size() ? crossfade (gr, grains[g + 1]) : Fade { (double) to, 0.0, 0, 0 };
        const double alikeOut = g + 1 < grains.size() ? likeness (gr, grains[g + 1]) : 1.0;
        const double inEnd = in.inBegin + in.inLength;

        const auto first = std::max (from, (int64_t) std::ceil (in.inBegin));
        const auto last = std::min (to - 1, (int64_t) std::floor (outFade.outBegin + outFade.outLength));
        if (first <= last)
        {
            readSource (x, n, (double) first + (gr.src - gr.out), (size_t) (last - first + 1), read);
            for (int64_t o = first; o <= last; ++o)
            {
                const double p = (double) o;
                double w = 1.0;
                if (p < inEnd)
                {
                    w = in.inLength > 0.0 ? 0.5 * (1.0 - std::cos (M_PI * (p - in.inBegin) / in.inLength)) : 1.0;
                    w *= makeUp (w, alikeIn);
                }
                else if (p > outFade.outBegin)
                {
                    w = outFade.outLength > 0.0 ? 0.5 * (1.0 + std::cos (M_PI * (p - outFade.outBegin) / outFade.outLength)) : 1.0;
                    w *= makeUp (w, alikeOut);
                }
                if (w > 0.0)
                    out[(size_t) o] += (float) w * read[(size_t) (o - first)];
            }
        }
        alikeIn = alikeOut;
    }

    // Muted notes and widened gaps.
    const auto fade = std::max<int64_t> (1, (int64_t) (muteFadeSeconds * track.sampleRate));
    for (const auto& [begin, end] : map.silentRanges())
    {
        const auto start = (int64_t) std::llround (begin), stop = (int64_t) std::llround (end);
        for (int64_t s = std::max (from, start - fade); s < std::min (to, stop + fade); ++s)
        {
            const double in = std::clamp ((double) (s - (start - fade)) / fade, 0.0, 1.0);
            const double outFade = std::clamp ((double) (stop + fade - s) / fade, 0.0, 1.0);
            out[(size_t) s] *= (float) (1.0 - std::min (in, outFade));
        }
    }
    for (const auto& note : notes)
    {
        if (! note.muted)
            continue;
        const auto start = note.outputStart(), end = note.outputEnd();
        for (int64_t s = std::max (from, start - fade); s < std::min (to, end + fade); ++s)
        {
            const double in = std::clamp ((double) (s - (start - fade)) / fade, 0.0, 1.0);
            const double outFade = std::clamp ((double) (end + fade - s) / fade, 0.0, 1.0);
            const double gain = 1.0 - std::min (in, outFade);
            out[(size_t) s] *= (float) gain;
        }
    }
}
} // namespace

std::vector<float> render (const float* x, int64_t n, const PitchTrack& track, const PitchMarks& marks,
                           const NoteList& notes, const PitchCurveParams& curveParams, CancelFlag cancel)
{
    std::vector<float> out ((size_t) std::max<int64_t> (0, n), 0.0f);
    if (n > 0 && ! track.frames.empty())
        renderRange (x, n, track, marks, notes, computePitchOffsets (track, notes, curveParams), 0, n, out, cancel);
    return out;
}

SampleRange renderChanges (const float* x, int64_t n, const PitchTrack& track, const PitchMarks& marks,
                           const NoteList& before, const NoteList& after, std::vector<float>& audio,
                           const PitchCurveParams& curveParams, CancelFlag cancel)
{
    if (n <= 0 || track.frames.empty() || (int64_t) audio.size() != n)
        return { 0, 0 };

    const auto offsets = computePitchOffsets (track, after, curveParams);

    // A timing change moves audio around the whole take; rendering is fast enough to redo it all.
    auto timing = [] (const NoteList& list)
    {
        std::vector<std::array<int64_t, 4>> t;
        for (const auto& note : list)
            if (note.isRetimed())
                t.push_back ({ note.start, note.end, note.outputStart(), note.outputEnd() });
        return t;
    };
    const auto afterTiming = timing (after);
    if (timing (before) != afterTiming)
    {
        renderRange (x, n, track, marks, after, offsets, 0, n, audio, cancel);
        return { 0, n };
    }
    const TimeMap map (after, n);
    const auto oldOffsets = computePitchOffsets (track, before, curveParams);
    const auto numFrames = (int64_t) track.frames.size();

    // Changed frames: different pitch offsets, or under a note whose mute state or extent changed.
    int64_t first = numFrames, last = -1;
    auto include = [&] (int64_t a, int64_t b) { first = std::min (first, a); last = std::max (last, b); };
    for (int64_t i = 0; i < numFrames; ++i)
        if (offsets[(size_t) i] != oldOffsets[(size_t) i])
            include (i, i);
    auto includeMutes = [&] (const NoteList& list, const NoteList& other)
    {
        for (const auto& note : list)
            if (note.muted && std::none_of (other.begin(), other.end(), [&] (const Note& o)
                                            { return o.muted && o.start == note.start && o.end == note.end; }))
                // Frames are in source time.
                include (note.start / track.hop - 2, note.end / track.hop + 2);
    };
    includeMutes (before, after);
    includeMutes (after, before);
    if (last < first)
        return { 0, 0 };

    // Widen to the middle of an unvoiced gap on each side that is long enough for the last
    // pitch-synchronous grain to have faded out.
    const auto gap = (int64_t) std::ceil (0.06 * track.sampleRate / track.hop);
    auto unvoicedRun = [&] (int64_t i, int64_t direction)
    {
        int64_t run = 0;
        while (i >= 0 && i < numFrames)
        {
            run = track.isVoiced ((size_t) i) ? 0 : run + 1;
            if (run >= gap)
                return i - direction * (gap / 2);
            i += direction;
        }
        return i;
    };
    SampleRange range;
    if (map.isIdentity())
    {
        const int64_t a = unvoicedRun (std::clamp<int64_t> (first, 0, numFrames - 1), -1);
        const int64_t b = unvoicedRun (std::clamp<int64_t> (last, 0, numFrames - 1), 1);
        range = { a <= 0 ? 0 : std::clamp<int64_t> (a * track.hop, 0, n), b >= numFrames ? n : std::clamp<int64_t> (b * track.hop, 0, n) };
    }
    else
    {
        // Under a time map a gap can be squeezed to nothing or widened with silence, so the gap
        // must be long enough where it sounds (output time), and the range ends in its middle there.
        const double need = 0.06 * track.sampleRate;
        auto edge = [&] (int64_t i, int64_t direction) -> int64_t
        {
            int64_t runStart = -1;
            for (; i >= 0 && i < numFrames; i += direction)
            {
                if (track.isVoiced ((size_t) i)) { runStart = -1; continue; }
                if (runStart < 0)
                    runStart = i;
                const double p = map.outputAt ((double) track.frameToSample ((size_t) runStart));
                const double q = map.outputAt ((double) track.frameToSample ((size_t) i));
                if (std::abs (q - p) >= need)
                    return std::clamp<int64_t> ((int64_t) std::llround ((p + q) / 2.0), 0, n);
            }
            return direction < 0 ? 0 : n;
        };
        range = { edge (std::clamp<int64_t> (first, 0, numFrames - 1), -1), edge (std::clamp<int64_t> (last, 0, numFrames - 1), 1) };
    }
    renderRange (x, n, track, marks, after, offsets, range.start, range.end, audio, cancel);
    return range;
}

} // namespace cantor
