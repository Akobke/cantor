#include <climits>
#include "cantor/MidiExport.h"
#include "cantor/PitchCurve.h"

#include <algorithm>
#include <cmath>

namespace cantor
{

namespace
{
    double noteLevel (const PitchTrack& track, const Note& note)
    {
        const auto a = (size_t) std::max<int64_t> (0, note.start / track.hop);
        const auto b = std::min (track.frames.size(), (size_t) (note.end / track.hop + 1));
        float level = 0.0f;
        for (size_t i = a; i < b; ++i)
            level = std::max (level, track.frames[i].rms);
        return level;
    }

    void quantise (std::vector<MidiNote>& out, const MidiExportOptions& o)
    {
        const double grid = o.gridBeats * 60.0 / o.bpm;
        if (grid <= 0.0 || o.quantiseStrength <= 0.0)
            return;
        auto snap = [&] (double t) { return t + o.quantiseStrength * (std::round (t / grid) * grid - t); };
        for (auto& n : out)
        {
            const double start = snap (n.start);
            double end = snap (n.end);
            if (end <= start + 0.01)
                end = start + std::max (0.01, o.quantiseStrength * grid + (1.0 - o.quantiseStrength) * (n.end - n.start));
            n.start = start;
            n.end = end;
        }
        // Monophonic: a note ends where the next starts; a note squeezed to nothing is dropped.
        std::vector<MidiNote> kept;
        for (auto& n : out)
        {
            while (! kept.empty() && kept.back().end > n.start)
            {
                kept.back().end = n.start;
                if (kept.back().end - kept.back().start < 0.01)
                    kept.pop_back();
                else
                    break;
            }
            kept.push_back (std::move (n));
        }
        out = std::move (kept);
    }

    void writeVarLen (std::vector<uint8_t>& b, uint32_t v)
    {
        uint8_t bytes[5];
        int n = 0;
        do { bytes[n++] = (uint8_t) (v & 0x7f); v >>= 7; } while (v > 0);
        while (n-- > 0)
            b.push_back ((uint8_t) (bytes[n] | (n > 0 ? 0x80 : 0)));
    }

    void write32 (std::vector<uint8_t>& b, uint32_t v)
    {
        for (int s = 24; s >= 0; s -= 8) b.push_back ((uint8_t) (v >> s));
    }

    void write16 (std::vector<uint8_t>& b, uint32_t v)
    {
        b.push_back ((uint8_t) (v >> 8));
        b.push_back ((uint8_t) v);
    }
}

/** Legato: a gap shorter than `gap` is closed by extending the earlier note (never overlaps). */
static void closeGaps (std::vector<MidiNote>& out, double gap)
{
    for (size_t i = 0; i + 1 < out.size(); ++i)
    {
        const double g = out[i + 1].start - out[i].end;
        if (g > 0.0 && g < gap)
            out[i].end = out[i + 1].start;
    }
}

/** Instrument shaping on the sung timing, before quantise (BL-348): legato on the sung gaps, then blips dropped.
    A dropped blip that was joined to the note before it hands its time to that note, so dropping it leaves no rest
    the singer did not make. Notes are sorted by start. */
static void shapeTiming (std::vector<MidiNote>& out, const MidiExportOptions& o)
{
    std::vector<bool> keep (out.size(), true);
    for (size_t i = 0; i < out.size(); ++i)
        keep[i] = out[i].end - out[i].start >= o.minNoteSeconds; // on the sung length, before legato lengthens it
    if (o.legatoGapSeconds > 0.0)
        closeGaps (out, o.legatoGapSeconds);
    std::vector<MidiNote> kept;
    for (size_t i = 0; i < out.size(); ++i)
    {
        if (keep[i])
            kept.push_back (std::move (out[i]));
        else if (o.legatoGapSeconds > 0.0 && ! kept.empty() && out[i].start - kept.back().end < 1e-9)
            kept.back().end = std::max (kept.back().end, out[i].end); // joined to the note before: hand it the time
    }
    out = std::move (kept);
    if (o.legatoGapSeconds > 0.0)
        closeGaps (out, o.legatoGapSeconds); // the gap after a dropped blip, as sung
}

/** Instrument shaping of the keys (BL-348): whole-octave placement, then folding into the range.
    The octave is the one needing the fewest folds (keeps the melody's shape), then the median nearest the target. */
static int chooseShift (const std::vector<MidiNote>& out, const MidiExportOptions& o)
{
    const bool fold = o.highestKey - o.lowestKey >= 11;
    int shift = o.transposeSemitones;
    if (out.empty())
        return shift;
    if (o.autoOctave)
    {
        std::vector<int> keys;
        for (const auto& m : out)
            keys.push_back (m.key + o.transposeSemitones);
        std::nth_element (keys.begin(), keys.begin() + (ptrdiff_t) (keys.size() / 2), keys.end());
        const int median = keys[keys.size() / 2];
        int best = 0, bestFolds = INT_MAX, bestDistance = INT_MAX;
        for (int octaves = -10; octaves <= 10; ++octaves)
        {
            const int s = 12 * octaves;
            const int distance = std::abs (median + s - o.targetCentreKey);
            if (distance > 18) // only the octaves around the target
                continue;
            int folds = 0;
            if (fold)
                for (const auto& m : out)
                {
                    const int k = m.key + o.transposeSemitones + s;
                    folds += k < o.lowestKey || k > o.highestKey;
                }
            if (folds < bestFolds || (folds == bestFolds && distance < bestDistance))
            {
                best = s;
                bestFolds = folds;
                bestDistance = distance;
            }
        }
        shift += best;
    }
    return shift;
}

/** Moves every key by `shift`, then folds any outside the range by octaves. */
static void applyShift (std::vector<MidiNote>& out, const MidiExportOptions& o, int shift)
{
    const bool fold = o.highestKey - o.lowestKey >= 11;
    for (auto& m : out)
    {
        int key = m.key + shift;
        while (fold && key < o.lowestKey) key += 12;
        while (fold && key > o.highestKey) key -= 12;
        m.key = std::clamp (key, 0, 127);
    }
}

std::vector<MidiNote> notesToMidi (const PitchTrack& track, const NoteList& notes, int64_t numSamples, const MidiExportOptions& o)
{
    std::vector<MidiNote> out;
    if (track.frames.empty() || notes.empty())
        return out;

    const double sr = track.sampleRate;
    const TimeMap map (notes, numSamples);
    const auto offsets = computePitchOffsets (track, notes);
    const bool musical = o.mode == MidiExportOptions::Mode::musical;

    double loudest = 0.0;
    for (const auto& n : notes)
        if (! n.muted)
            loudest = std::max (loudest, noteLevel (track, n));

    for (const auto& n : notes)
    {
        if (n.muted)
            continue;
        MidiNote m;
        m.start = (double) n.outputStart() / sr + o.offsetSeconds;
        m.end = (double) n.outputEnd() / sr + o.offsetSeconds;
        const double centre = n.pitch();
        m.key = std::clamp (musical ? o.scale.nearest (centre) : (int) std::lround (centre), 0, 127);

        // Level relative to the loudest note: 0 dB -> 127, -30 dB -> 30.
        const double db = 20.0 * std::log10 (std::max (1e-9, noteLevel (track, n)) / std::max (1e-9, loudest));
        m.velocity = std::clamp ((int) std::lround (127.0 + db * 97.0 / 30.0), 1, 127);

        if (o.pitchBend)
        {
            const double reference = musical ? centre : (double) m.key;
            const auto a = (size_t) std::max<int64_t> (0, (n.start + track.hop - 1) / track.hop);
            const auto b = std::min (track.frames.size(), (size_t) ((n.end + track.hop - 1) / track.hop));
            const double range = o.bendRangeSemitones;
            double lastTime = -1e9, lastValue = 1e9;
            for (size_t i = a; i < b; ++i)
            {
                if (! track.isVoiced (i))
                    continue;
                const double t = map.outputAt ((double) track.frameToSample (i)) / sr + o.offsetSeconds - m.start;
                if (t < 0.0 || t - lastTime < o.bendIntervalSeconds)
                    continue;
                const double value = std::clamp (track.midi (i) + (i < offsets.size() ? offsets[i] : 0.0f) - reference, -range, range);
                lastTime = t;
                if (std::abs (value - lastValue) < 0.01)
                    continue;
                m.bends.push_back ({ t, value });
                lastValue = value;
            }
        }
        out.push_back (std::move (m));
    }

    std::sort (out.begin(), out.end(), [] (const MidiNote& l, const MidiNote& r) { return l.start < r.start; });
    shapeTiming (out, o);
    const int shift = chooseShift (out, o); // from the sung notes, so Faithful and Musical pick the same octave
    if (musical)
        quantise (out, o);
    applyShift (out, o, shift);
    return out;
}

void applyInstrument (MidiExportOptions& o, MidiInstrument instrument)
{
    const MidiExportOptions defaults;
    o.transposeSemitones = defaults.transposeSemitones;
    o.autoOctave = defaults.autoOctave;
    o.targetCentreKey = defaults.targetCentreKey;
    o.lowestKey = defaults.lowestKey;
    o.highestKey = defaults.highestKey;
    o.minNoteSeconds = defaults.minNoteSeconds;
    o.legatoGapSeconds = defaults.legatoGapSeconds;
    o.pitchBend = defaults.pitchBend;
    if (instrument == MidiInstrument::bass)
    {
        o.autoOctave = true;
        o.targetCentreKey = 40;  // E2
        o.lowestKey = 28;        // E1, a 4-string bass
        o.highestKey = 55;       // G3
        o.pitchBend = false;     // bass parts play notes; hummed slides would smear them
        o.minNoteSeconds = 0.06;
        o.legatoGapSeconds = 0.08;
    }
}

std::vector<uint8_t> writeMidiFile (const std::vector<MidiNote>& notes, const MidiExportOptions& o)
{
    struct Event { uint32_t tick; int order; std::vector<uint8_t> bytes; };
    std::vector<Event> events;
    // The tempo meta event holds at most 2^24 - 1 us per quarter (3.58 bpm); times stay right in
    // seconds whatever tempo the file says, so clamp the tempo written, not the notes.
    const double bpm = std::isfinite (o.bpm) ? std::clamp (o.bpm, 10.0, 999.0) : 120.0;
    const double ticksPerSecond = bpm / 60.0 * o.ticksPerQuarter;
    auto tick = [&] (double seconds) { return (uint32_t) std::max (0.0, std::round (seconds * ticksPerSecond)); };
    const uint8_t ch = (uint8_t) std::clamp (o.channel, 0, 15);
    const int bendRange = std::clamp (o.bendRangeSemitones, 1, 24);
    const double range = bendRange;
    auto bend = [&] (double semitones)
    {
        const int v = std::clamp ((int) std::lround (8192.0 + semitones / range * 8191.0), 0, 16383);
        return std::vector<uint8_t> { (uint8_t) (0xe0 | ch), (uint8_t) (v & 0x7f), (uint8_t) (v >> 7) };
    };

    const auto usPerQuarter = (uint32_t) std::lround (60'000'000.0 / bpm);
    events.push_back ({ 0, 0, { 0xff, 0x51, 0x03, (uint8_t) (usPerQuarter >> 16), (uint8_t) (usPerQuarter >> 8), (uint8_t) usPerQuarter } });
    int log2Denominator = 0;
    while ((1 << log2Denominator) < o.denominator && log2Denominator < 7) ++log2Denominator;
    events.push_back ({ 0, 0, { 0xff, 0x58, 0x04, (uint8_t) o.numerator, (uint8_t) log2Denominator, 24, 8 } });
    if (o.pitchBend)
        for (const auto& b : std::vector<std::vector<uint8_t>> {
                 { (uint8_t) (0xb0 | ch), 101, 0 }, { (uint8_t) (0xb0 | ch), 100, 0 },
                 { (uint8_t) (0xb0 | ch), 6, (uint8_t) bendRange }, { (uint8_t) (0xb0 | ch), 38, 0 },
                 { (uint8_t) (0xb0 | ch), 101, 127 }, { (uint8_t) (0xb0 | ch), 100, 127 } })
            events.push_back ({ 0, 1, b });

    // At one tick: note-off, then bends, then note-on, so a new note never starts with the old bend.
    // A note starts at its first bend value.
    for (const auto& n : notes)
    {
        const uint32_t on = tick (n.start), off = std::max (on + 1, tick (n.end));
        if (o.pitchBend)
        {
            events.push_back ({ on, 3, bend (n.bends.empty() ? 0.0 : n.bends.front().second) });
            for (const auto& [t, v] : n.bends)
                if (t > 0.0 && n.start + t < n.end)
                    events.push_back ({ tick (n.start + t), 3, bend (v) });
        }
        events.push_back ({ on, 4, { (uint8_t) (0x90 | ch), (uint8_t) n.key, (uint8_t) n.velocity } });
        events.push_back ({ off, 2, { (uint8_t) (0x80 | ch), (uint8_t) n.key, 0x40 } });
    }
    if (o.pitchBend && ! notes.empty())
        events.push_back ({ std::max (tick (notes.back().start) + 1, tick (notes.back().end)), 5, bend (0.0) });

    std::stable_sort (events.begin(), events.end(), [] (const Event& l, const Event& r) { return l.tick != r.tick ? l.tick < r.tick : l.order < r.order; });

    std::vector<uint8_t> track;
    uint32_t now = 0;
    for (const auto& e : events)
    {
        writeVarLen (track, e.tick - now);
        now = e.tick;
        track.insert (track.end(), e.bytes.begin(), e.bytes.end());
    }
    writeVarLen (track, 0);
    track.insert (track.end(), { 0xff, 0x2f, 0x00 });

    std::vector<uint8_t> file { 'M', 'T', 'h', 'd' };
    write32 (file, 6);
    write16 (file, 0);
    write16 (file, 1);
    write16 (file, (uint32_t) o.ticksPerQuarter);
    file.insert (file.end(), { 'M', 'T', 'r', 'k' });
    write32 (file, (uint32_t) track.size());
    file.insert (file.end(), track.begin(), track.end());
    return file;
}

} // namespace cantor
