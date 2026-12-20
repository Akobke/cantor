#include "cantor/NoteSegmenter.h"

#include <algorithm>

namespace cantor
{

namespace
{
    struct Range { size_t begin, end; }; // frame indices, end exclusive

    std::vector<Range> voicedRegions (const PitchTrack& track, size_t bridgeFrames)
    {
        std::vector<Range> regions;
        const size_t n = track.frames.size();

        for (size_t i = 0; i < n;)
        {
            if (! track.isVoiced (i)) { ++i; continue; }

            size_t j = i;
            while (j < n && track.isVoiced (j))
                ++j;

            if (! regions.empty() && i - regions.back().end <= bridgeFrames)
                regions.back().end = j;
            else
                regions.push_back ({ i, j });
            i = j;
        }
        return regions;
    }

    /** MIDI over the region with unvoiced gaps linearly interpolated. */
    std::vector<double> regionMidi (const PitchTrack& track, Range r)
    {
        const size_t len = r.end - r.begin;
        std::vector<double> midi (len);

        size_t lastVoiced = 0;
        for (size_t k = 0; k < len; ++k)
        {
            if (! track.isVoiced (r.begin + k))
                continue;

            midi[k] = track.midi (r.begin + k);
            if (k > lastVoiced + 1)
                for (size_t g = lastVoiced + 1; g < k; ++g)
                    midi[g] = midi[lastVoiced] + (midi[k] - midi[lastVoiced]) * double (g - lastVoiced) / double (k - lastVoiced);
            lastVoiced = k;
        }
        return midi;
    }

    std::vector<double> boxSmooth (const std::vector<double>& midi, size_t smoothFrames)
    {
        const size_t len = midi.size();
        std::vector<double> out (len);
        const auto half = (ptrdiff_t) smoothFrames / 2;
        for (size_t k = 0; k < len; ++k)
        {
            const auto a = std::max<ptrdiff_t> (0, (ptrdiff_t) k - half);
            const auto b = std::min<ptrdiff_t> ((ptrdiff_t) len - 1, (ptrdiff_t) k + half);
            double sum = 0.0;
            for (auto m = a; m <= b; ++m)
                sum += midi[(size_t) m];
            out[k] = sum / double (b - a + 1);
        }
        return out;
    }

    double median (std::vector<double> v)
    {
        auto mid = v.begin() + (ptrdiff_t) (v.size() / 2);
        std::nth_element (v.begin(), mid, v.end());
        return *mid;
    }
}

NoteList NoteSegmenter::segment (const PitchTrack& track) const
{
    const double frameSeconds = track.hop / track.sampleRate;
    auto toFrames = [&] (double seconds) { return std::max<size_t> (1, (size_t) std::lround (seconds / frameSeconds)); };

    const size_t holdFrames = toFrames (params.splitHoldSeconds);
    const size_t minFrames = toFrames (params.minNoteSeconds);

    NoteList notes;

    for (auto region : voicedRegions (track, toFrames (params.bridgeGapSeconds)))
    {
        const size_t smoothFrames = toFrames (params.smoothingSeconds);
        const auto raw = regionMidi (track, region);
        const auto s = boxSmooth (raw, smoothFrames);
        const size_t len = s.size();

        std::vector<size_t> boundaries { 0 };
        size_t segStart = 0;
        double centre = median ({ s.begin(), s.begin() + (ptrdiff_t) std::min (len, holdFrames) });
        double sum = 0.0;
        size_t count = 0, outCount = 0, firstOut = 0, settleUntil = 0;

        for (size_t k = 0; k < len; ++k)
        {
            // After a split the smoothed curve is still ramping; follow it until it settles.
            if (k < settleUntil)
            {
                centre = s[k];
                continue;
            }

            if (std::abs (s[k] - centre) <= params.splitThreshold)
            {
                outCount = 0;
                sum += s[k];
                ++count;
                if (k - segStart >= holdFrames)
                    centre = sum / (double) count;
                continue;
            }

            if (outCount++ == 0)
                firstOut = k;
            if (outCount < holdFrames)
                continue;

            // Split at the steepest point of the raw curve in the direction of the change; the
            // smoothed curve starts moving up to half a smoothing window before the real step.
            const double direction = s[k] > centre ? 1.0 : -1.0;
            const size_t lo = std::max (segStart + minFrames, firstOut > smoothFrames / 2 ? firstOut - smoothFrames / 2 : 1);
            const size_t hi = std::min (len - 1, firstOut + smoothFrames / 2 + holdFrames);
            size_t split = firstOut;
            double steepest = -1e9;
            for (size_t m = std::max<size_t> (lo, 1); m < hi; ++m)
            {
                const double slope = direction * (raw[m + 1] - raw[m - 1]);
                if (slope > steepest) { steepest = slope; split = m; }
            }

            if (split <= segStart + minFrames / 2 || split >= len)
            {
                outCount = 0;
                continue;
            }

            boundaries.push_back (split);
            segStart = split;
            settleUntil = std::min (len, split + smoothFrames);
            sum = 0.0;
            count = 0;
            outCount = 0;
        }
        boundaries.push_back (len);

        // Absorb segments that are too short into their predecessor.
        std::vector<size_t> kept { boundaries.front() };
        for (size_t b = 1; b < boundaries.size(); ++b)
        {
            const bool last = b + 1 == boundaries.size();
            if (boundaries[b] - kept.back() >= minFrames || (last && kept.size() == 1))
                kept.push_back (boundaries[b]);
            else if (last)
                kept.back() = boundaries[b];
        }
        if (len < minFrames)
            continue;

        for (size_t b = 0; b + 1 < kept.size(); ++b)
        {
            Note note;
            note.id = (uint32_t) notes.size() + 1;
            note.start = std::max<int64_t> (0, track.frameToSample (region.begin + kept[b]) - track.hop / 2);
            note.end = track.frameToSample (region.begin + kept[b + 1]) - track.hop / 2;
            if (auto c = measurePitchCentre (track, note.start, note.end))
            {
                note.originalPitch = *c;
                notes.push_back (note);
            }
        }
    }

    return notes;
}

} // namespace cantor
