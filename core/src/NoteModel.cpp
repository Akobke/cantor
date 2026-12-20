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
        merged.muted = std::all_of (parts.begin(), parts.end(), [] (const Note& n) { return n.muted; });
        if (auto c = measurePitchCentre (track, merged.start, merged.end))
            merged.originalPitch = *c;
        merged.pitchShift = longest.pitch() - merged.originalPitch;

        *first = merged;
        notes.erase (first + 1, last);
        return true;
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
