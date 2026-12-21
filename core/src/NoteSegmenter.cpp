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

namespace
{
    /** Frames (relative to `r.begin`) where the level dips by `dipDb` below the peaks on both
        sides, which must be within `floorDb` of the region's peak, at least `minFrames` from the region's ends and from each other. */
    std::vector<size_t> levelDips (const PitchTrack& track, Range r, double dipDb, double floorDb, size_t minFrames)
    {
        const size_t len = r.end - r.begin;
        auto db = [&] (size_t k) { return 20.0 * std::log10 (std::max (1e-6f, track.frames[r.begin + k].rms)); };

        double regionPeak = -200.0;
        for (size_t k = 0; k < len; ++k)
            regionPeak = std::max (regionPeak, db (k));
        const double floor = regionPeak - floorDb;

        std::vector<size_t> dips;
        size_t start = 0, low = 0;
        double peak = -200.0, lowest = 0.0;
        bool falling = false;
        for (size_t k = 0; k < len; ++k)
        {
            const double level = db (k);
            if (! falling && level > peak) peak = level;
            if (! falling && peak > floor && level < peak - dipDb) { falling = true; lowest = level; low = k; }
            if (! falling)
                continue;
            if (level < lowest) { lowest = level; low = k; }
            if (level > lowest + dipDb && level > floor)
            {
                if (low - start >= minFrames && len - low >= minFrames)
                {
                    dips.push_back (low);
                    start = low;
                }
                falling = false;
                peak = level;
            }
        }
        return dips;
    }
}

void NoteSegmenter::rejectUnclear (PitchTrack& track, NoteList& notes) const
{
    auto unclear = [&] (const Note& note)
    {
        const auto a = (size_t) std::max<int64_t> (0, (note.start + track.hop - 1) / track.hop);
        const auto b = std::min (track.frames.size(), (size_t) ((note.end + track.hop - 1) / track.hop));
        std::vector<float> confidence;
        std::vector<double> steps;
        for (size_t i = a; i < b; ++i)
        {
            if (! track.isVoiced (i))
                continue;
            confidence.push_back (track.frames[i].confidence);
            constexpr size_t reach = 4; // frames on each side
            if (i < a + reach + 1 || i + reach >= b)
                continue;
            bool voiced = true;
            for (size_t k = i - reach - 1; k <= i + reach; ++k)
                voiced = voiced && track.isVoiced (k);
            if (voiced)
                steps.push_back (100.0 * std::abs (track.midi (i) - track.midi (i - 1)
                                                   - (track.midi (i + reach) - track.midi (i - reach - 1)) / (2.0 * reach + 1.0)));
        }
        if (confidence.empty())
            return true;
        auto p90 = confidence.begin() + (ptrdiff_t) (confidence.size() * 9 / 10);
        std::nth_element (confidence.begin(), p90, confidence.end());
        if (*p90 >= (midiToHz (note.originalPitch) < params.lowPitchHz ? params.clearPitchLow : params.clearPitch))
            return false;
        if ((double) (note.end - note.start) >= params.smoothMinSeconds * track.sampleRate && ! steps.empty())
        {
            auto p80 = steps.begin() + (ptrdiff_t) (steps.size() * 8 / 10);
            std::nth_element (steps.begin(), p80, steps.end());
            if (*p80 < params.smoothStepCents)
                return false;
        }
        return true;
    };

    // A slide is short, meets the note's pitch where they join, and moves smoothly; breath jitters,
    // and an unrelated sound sits at another pitch.
    auto slidesInto = [&] (const Note& part, const Note& note, bool before)
    {
        if ((double) (part.end - part.start) > params.slideMaxSeconds * track.sampleRate)
            return false;
        std::vector<double> midi;
        const auto a = (size_t) std::max<int64_t> (0, (part.start + track.hop - 1) / track.hop);
        const auto b = std::min (track.frames.size(), (size_t) ((part.end + track.hop - 1) / track.hop));
        for (size_t i = a; i < b; ++i)
            if (track.isVoiced (i))
                midi.push_back (track.midi (i));
        if (midi.size() < 3)
            return false;
        // Pitch at the join: the part's voiced frames nearest the note, against the note's own.
        const size_t edge = std::min<size_t> (4, midi.size());
        std::vector<double> partEdge (before ? midi.end() - (ptrdiff_t) edge : midi.begin(), before ? midi.end() : midi.begin() + (ptrdiff_t) edge);
        std::vector<double> noteEdge;
        const auto na = (size_t) std::max<int64_t> (0, (note.start + track.hop - 1) / track.hop);
        const auto nb = std::min (track.frames.size(), (size_t) ((note.end + track.hop - 1) / track.hop));
        if (before) { for (size_t i = na; i < nb && noteEdge.size() < 4; ++i) if (track.isVoiced (i)) noteEdge.push_back (track.midi (i)); }
        else { for (size_t i = nb; i-- > na && noteEdge.size() < 4;) if (track.isVoiced (i)) noteEdge.push_back (track.midi (i)); }
        if (noteEdge.empty())
            return false;
        const double join = std::abs (median (partEdge) - median (noteEdge));
        const double centre = std::abs (median (midi) - note.originalPitch);
        std::vector<double> bends;
        for (size_t i = 2; i < midi.size(); ++i)
            bends.push_back (100.0 * std::abs (midi[i] - 2.0 * midi[i - 1] + midi[i - 2]));
        auto p80 = bends.begin() + (ptrdiff_t) (bends.size() * 8 / 10);
        std::nth_element (bends.begin(), p80, bends.end());
        return join <= params.slideJoinSemitones && centre <= params.slideRangeSemitones && *p80 <= params.slideBendCents;
    };

    std::vector<char> rejected (notes.size());
    for (size_t i = 0; i < notes.size(); ++i)
        rejected[i] = unclear (notes[i]);

    NoteList kept;
    for (size_t i = 0; i < notes.size(); ++i)
    {
        if (! rejected[i])
        {
            kept.push_back (notes[i]);
            continue;
        }
        // A rough part joined to a clear note is a slide into or out of that word: it joins it.
        if (i + 1 < notes.size() && ! rejected[i + 1] && notes[i + 1].start == notes[i].end && slidesInto (notes[i], notes[i + 1], true))
        {
            notes[i + 1].start = notes[i].start;
            continue;
        }
        if (i > 0 && ! rejected[i - 1] && kept.back().end == notes[i].start && slidesInto (notes[i], kept.back(), false))
        {
            kept.back().end = notes[i].end;
            continue;
        }
        const auto a = std::max<int64_t> (0, (notes[i].start + track.hop - 1) / track.hop);
        const auto b = std::min<int64_t> ((int64_t) track.frames.size(), (notes[i].end + track.hop - 1) / track.hop);
        for (int64_t f = a; f < b; ++f)
            track.frames[(size_t) f].f0 = 0.0;
    }
    notes = std::move (kept);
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
        // Repeated notes: add level dips that are not already close to a pitch split.
        const size_t dipFrames = toFrames (params.dipMinNoteSeconds);
        for (const size_t dip : levelDips (track, region, params.dipDb, params.dipFloorDb, dipFrames))
            if (std::none_of (boundaries.begin(), boundaries.end(), [&] (size_t b) { return (b > dip ? b - dip : dip - b) < dipFrames; }))
                boundaries.push_back (dip);
        std::sort (boundaries.begin(), boundaries.end());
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
