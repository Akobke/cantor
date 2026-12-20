#include "cantor/NoteModel.h"

#include <algorithm>

namespace cantor
{

std::optional<double> measurePitchCentre (const PitchTrack& track, int64_t start, int64_t end)
{
    if (end <= start || track.frames.empty())
        return std::nullopt;

    const int64_t margin = (end - start) / 10;
    auto first = (size_t) std::max<int64_t> (0, (start + margin + track.hop - 1) / track.hop);
    auto last = (size_t) std::min<int64_t> ((int64_t) track.frames.size(), (end - margin) / track.hop + 1);

    std::vector<double> values;
    for (size_t i = first; i < last; ++i)
        if (track.isVoiced (i))
            values.push_back (track.midi (i));

    // Fall back to the full range for very short notes.
    if (values.empty())
    {
        first = (size_t) std::max<int64_t> (0, start / track.hop);
        last = (size_t) std::min<int64_t> ((int64_t) track.frames.size(), end / track.hop + 1);
        for (size_t i = first; i < last; ++i)
            if (track.isVoiced (i))
                values.push_back (track.midi (i));
    }

    if (values.empty())
        return std::nullopt;

    auto mid = values.begin() + (ptrdiff_t) (values.size() / 2);
    std::nth_element (values.begin(), mid, values.end());
    return *mid;
}

uint16_t Scale::mask() const
{
    if (type == Type::chromatic) return 0xfff;
    if (type == Type::custom) return customMask & 0xfff;
    const unsigned relative = type == Type::major ? 0b101010110101u : 0b010110101101u; // bit n = n semitones above the root
    const unsigned r = (unsigned) (((root % 12) + 12) % 12);
    return (uint16_t) (((relative << r) | (relative >> (12 - r))) & 0xfff);
}

int Scale::nearest (double midi) const
{
    const int base = (int) std::lround (midi);
    int best = base;
    double bestDistance = 1e9;
    for (int m = base - 12; m <= base + 12; ++m)
        if (contains (m) && std::abs (m - midi) < bestDistance)
        {
            best = m;
            bestDistance = std::abs (m - midi);
        }
    return best;
}

void Note::scaleTimes (double ratio)
{
    auto scale = [ratio] (int64_t s) { return (int64_t) std::llround ((double) s * ratio); };
    if (outStart != unmoved) outStart = scale (outStart);
    if (outEnd != unmoved) outEnd = scale (outEnd);
    start = scale (start);
    end = scale (end);
}

TimeMap::TimeMap (const NoteList& notes, int64_t length)
{
    anchors.push_back ({ 0.0, 0.0 });
    auto add = [this] (Anchor a)
    {
        if (a.out >= anchors.back().out && a.src >= anchors.back().src) // editing keeps them in order
            anchors.push_back (a);
    };
    auto gapTo = [&] (Anchor b)
    {
        const auto a = anchors.back();
        const double sourceGap = b.src - a.src;
        if (b.out - a.out > sourceGap && sourceGap >= 0.0)
        {
            const double half = std::floor (sourceGap / 2.0);
            add ({ a.out + half, a.src + half });                       // tail of the earlier note
            add ({ b.out - (sourceGap - half), b.src - (sourceGap - half) }); // silence up to here
        }
        add (b);
    };
    for (const auto& n : notes)
    {
        identity = identity && ! n.isRetimed();
        gapTo ({ (double) n.outputStart(), (double) n.start });
        add ({ (double) n.outputEnd(), (double) n.end });
    }
    gapTo ({ (double) length, (double) length });
}

std::vector<std::pair<double, double>> TimeMap::silentRanges() const
{
    std::vector<std::pair<double, double>> ranges;
    for (size_t i = 1; i < anchors.size(); ++i)
        if (anchors[i].src == anchors[i - 1].src && anchors[i].out > anchors[i - 1].out)
            ranges.push_back ({ anchors[i - 1].out, anchors[i].out });
    return ranges;
}

double TimeMap::sourceAt (double u) const
{
    if (identity)
        return u;
    // Last anchor at or before u; past the end, time runs on at unit speed.
    auto it = std::upper_bound (anchors.begin(), anchors.end(), u, [] (double v, const Anchor& a) { return v < a.out; });
    if (it == anchors.begin())
        return u;
    const auto& a = *(it - 1);
    if (it == anchors.end())
        return a.src + (u - a.out);
    const auto& b = *it;
    return b.out > a.out ? a.src + (u - a.out) * (b.src - a.src) / (b.out - a.out) : a.src;
}

double TimeMap::outputAt (double t) const
{
    if (identity)
        return t;
    auto it = std::upper_bound (anchors.begin(), anchors.end(), t, [] (double v, const Anchor& a) { return v < a.src; });
    if (it == anchors.begin())
        return t;
    const auto& a = *(it - 1);
    if (it == anchors.end())
        return a.out + (t - a.src);
    const auto& b = *it;
    return b.src > a.src ? a.out + (t - a.src) * (b.out - a.out) / (b.src - a.src) : a.out;
}

double TimeMap::stretchAt (double t) const
{
    if (identity)
        return 1.0;
    auto it = std::upper_bound (anchors.begin(), anchors.end(), t, [] (double v, const Anchor& a) { return v < a.src; });
    if (it == anchors.begin() || it == anchors.end())
        return 1.0;
    const auto& a = *(it - 1);
    const auto& b = *it;
    return b.src > a.src ? (b.out - a.out) / (b.src - a.src) : 1.0;
}

namespace
{
    /** A note sounding exactly where it was sung goes back to "unmoved", so no stale output
        times are carried into later edits (QA P1: a split copied them into both halves). */
    void normaliseTiming (NoteList& notes)
    {
        for (auto& n : notes)
            if (! n.isRetimed())
                n.outStart = n.outEnd = Note::unmoved;
    }
}

namespace NoteOps
{
    uint32_t nextId (const NoteList& notes)
    {
        uint32_t id = 0;
        for (auto& n : notes)
            id = std::max (id, n.id);
        return id + 1;
    }

    Note* find (NoteList& notes, uint32_t id)
    {
        for (auto& n : notes)
            if (n.id == id)
                return &n;
        return nullptr;
    }

    bool split (NoteList& notes, const PitchTrack& track, uint32_t id, int64_t position)
    {
        const auto minLength = (int64_t) (0.02 * track.sampleRate);

        auto it = std::find_if (notes.begin(), notes.end(), [id] (const Note& n) { return n.id == id; });
        if (it == notes.end() || position - it->start < minLength || it->end - position < minLength)
            return false;

        Note left = *it;
        Note right = *it;
        left.end = position;
        right.start = position;
        left.outStart = left.outEnd = right.outStart = right.outEnd = Note::unmoved;
        if (it->isRetimed()) // the output split point divides the note in the same proportion
        {
            const auto cut = it->outputStart() + (int64_t) std::llround ((double) (position - it->start)
                                 * (double) (it->outputEnd() - it->outputStart()) / (double) (it->end - it->start));
            if (cut - it->outputStart() < minLength || it->outputEnd() - cut < minLength)
                return false; // a squeezed note: one half would be too short where it sounds
            left.outStart = it->outputStart();
            right.outEnd = it->outputEnd();
            left.outEnd = right.outStart = cut;
        }
        right.id = nextId (notes);

        // Keep each half's target pitch where it was relative to its own measured centre.
        for (Note* half : { &left, &right })
            if (auto c = measurePitchCentre (track, half->start, half->end))
                half->originalPitch = *c;

        *it = left;
        notes.insert (it + 1, right);
        return true;
    }

    bool merge (NoteList& notes, const PitchTrack& track, const std::vector<uint32_t>& ids)
    {
        if (ids.size() < 2)
            return false;

        auto chosen = [&] (const Note& n) { return std::find (ids.begin(), ids.end(), n.id) != ids.end(); };
        if (std::count_if (notes.begin(), notes.end(), chosen) < 2)
            return false;
        const auto first = std::find_if (notes.begin(), notes.end(), chosen);
        const auto last = std::find_if (notes.rbegin(), notes.rend(), chosen).base();
        const std::vector<Note> parts (first, last);

        const auto longest = *std::max_element (parts.begin(), parts.end(), [] (const Note& a, const Note& b)
                                                { return a.end - a.start < b.end - b.start; });

        Note merged = longest;
        merged.start = parts.front().start;
        merged.end = parts.back().end;
        merged.outStart = merged.outEnd = Note::unmoved;
        if (std::any_of (parts.begin(), parts.end(), [] (const Note& p) { return p.isRetimed(); }))
        {
            merged.outStart = parts.front().outputStart();
            merged.outEnd = parts.back().outputEnd();
        }
        merged.muted = std::all_of (parts.begin(), parts.end(), [] (const Note& n) { return n.muted; });
        if (auto c = measurePitchCentre (track, merged.start, merged.end))
            merged.originalPitch = *c;
        merged.pitchShift = longest.pitch() - merged.originalPitch;

        *first = merged;
        notes.erase (first + 1, last);
        return true;
    }

    // Neighbours are pushed, never pulled (D-010): a note moved or stretched into a neighbour
    // squeezes it (down to minLength); moving away opens a gap and leaves the neighbour as it is.
    int64_t moveTime (NoteList& notes, const std::vector<uint32_t>& ids, int64_t delta, int64_t length, int64_t minLength)
    {
        auto chosen = [&] (const Note& n) { return std::find (ids.begin(), ids.end(), n.id) != ids.end(); };
        int64_t lo = INT64_MIN / 4, hi = INT64_MAX / 4; // allowed range of delta
        bool any = false;
        for (size_t i = 0; i < notes.size(); ++i)
        {
            if (! chosen (notes[i]))
                continue;
            any = true;
            const auto& n = notes[i];
            if (i == 0)
                lo = std::max (lo, -n.outputStart());
            else if (! chosen (notes[i - 1]))
                lo = std::max (lo, notes[i - 1].outputStart() + minLength - n.outputStart());
            if (i + 1 == notes.size())
                hi = std::min (hi, length - n.outputEnd());
            else if (! chosen (notes[i + 1]))
                hi = std::min (hi, notes[i + 1].outputEnd() - minLength - n.outputEnd());
        }
        if (! any || lo > hi)
            return 0;
        // Limited, and never the opposite way to the request (a layout already below the limits).
        const bool later = delta > 0;
        delta = later ? std::min (delta, hi) : std::max (delta, lo);
        if (delta == 0 || (delta > 0) != later || delta < lo || delta > hi)
            return 0;

        const NoteList before = notes;
        for (size_t i = 0; i < notes.size(); ++i)
        {
            auto& n = notes[i];
            const auto& b = before[i];
            if (chosen (b))
            {
                n.outStart = b.outputStart() + delta;
                n.outEnd = b.outputEnd() + delta;
                continue;
            }
            int64_t start = b.outputStart(), end = b.outputEnd();
            if (i > 0 && chosen (before[i - 1]))
                start = std::max (start, before[i - 1].outputEnd() + delta);
            if (i + 1 < notes.size() && chosen (before[i + 1]))
                end = std::min (end, before[i + 1].outputStart() + delta);
            if (start != b.outputStart() || end != b.outputEnd())
                n.outStart = start, n.outEnd = end;
        }
        normaliseTiming (notes);
        return delta;
    }

    bool resizeTime (NoteList& notes, uint32_t id, bool endEdge, int64_t position, int64_t length, int64_t minLength)
    {
        auto it = std::find_if (notes.begin(), notes.end(), [id] (const Note& n) { return n.id == id; });
        if (it == notes.end())
            return false;
        const auto i = (size_t) (it - notes.begin());
        auto& n = *it;
        if (endEdge)
        {
            Note* next = i + 1 < notes.size() ? &notes[i + 1] : nullptr;
            const int64_t hi = next != nullptr ? next->outputEnd() - minLength : length;
            position = std::clamp (position, n.outputStart() + minLength, std::max (n.outputStart() + minLength, hi));
            if (position == n.outputEnd())
                return false;
            if (next != nullptr && position > next->outputStart())
                next->outEnd = next->outputEnd(), next->outStart = position;
            n.outStart = n.outputStart();
            n.outEnd = position;
        }
        else
        {
            Note* prev = i > 0 ? &notes[i - 1] : nullptr;
            const int64_t lo = prev != nullptr ? prev->outputStart() + minLength : 0;
            position = std::clamp (position, std::min (lo, n.outputEnd() - minLength), n.outputEnd() - minLength);
            if (position == n.outputStart())
                return false;
            if (prev != nullptr && position < prev->outputEnd())
                prev->outStart = prev->outputStart(), prev->outEnd = position;
            n.outEnd = n.outputEnd();
            n.outStart = position;
        }
        normaliseTiming (notes);
        return true;
    }

    bool validateTiming (NoteList& notes, int64_t length)
    {
        int64_t previousEnd = 0;
        bool valid = true;
        for (const auto& n : notes)
        {
            if (n.outputStart() < previousEnd || n.outputEnd() <= n.outputStart() || n.outputEnd() > length)
                valid = false;
            previousEnd = std::max (previousEnd, n.outputEnd());
        }
        if (! valid && std::any_of (notes.begin(), notes.end(), [] (const Note& n) { return n.isRetimed(); }))
            for (auto& n : notes)
                n.outStart = n.outEnd = Note::unmoved;
        return valid;
    }

    double centreCorrectionShift (const Note& note, double strength, const Scale& scale)
    {
        const double target = scale.nearest (note.pitch());
        return note.pitchShift + (target - note.pitch()) * std::clamp (strength, 0.0, 1.0);
    }
}

void EditHistory::push (const NoteList& before)
{
    undoStack.push_back (before);
    if (undoStack.size() > maxDepth)
        undoStack.erase (undoStack.begin());
    redoStack.clear();
}

bool EditHistory::undo (NoteList& current)
{
    if (undoStack.empty())
        return false;
    redoStack.push_back (current);
    current = std::move (undoStack.back());
    undoStack.pop_back();
    return true;
}

bool EditHistory::redo (NoteList& current)
{
    if (redoStack.empty())
        return false;
    undoStack.push_back (current);
    current = std::move (redoStack.back());
    redoStack.pop_back();
    return true;
}

} // namespace cantor
