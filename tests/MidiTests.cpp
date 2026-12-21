// Hum-to-MIDI export (BL-340): sung audio -> analysis -> MIDI notes -> Standard MIDI File.
#include "Signals.h"
#include "TestHarness.h"

#include "cantor/MidiExport.h"
#include "cantor/PitchDetector.h"
#include "cantor/Resynth.h"

#include <cmath>
#include <cstring>

using namespace cantor;

namespace
{
    /** What a DAW would read back from the file. */
    struct ParsedMidi
    {
        bool valid = false;
        int format = -1, tracks = 0, division = 0;
        uint32_t usPerQuarter = 0;
        int bendRange = -1;
        struct Played { double start, end; int key, velocity; };
        std::vector<Played> notes;
        std::vector<std::pair<double, double>> bends; // seconds, semitones
    };

    ParsedMidi parse (const std::vector<uint8_t>& f)
    {
        ParsedMidi p;
        auto u32 = [&] (size_t i) { return (uint32_t) f[i] << 24 | (uint32_t) f[i + 1] << 16 | (uint32_t) f[i + 2] << 8 | f[i + 3]; };
        auto u16 = [&] (size_t i) { return (int) (f[i] << 8 | f[i + 1]); };
        if (f.size() < 22 || std::memcmp (f.data(), "MThd", 4) != 0 || u32 (4) != 6 || std::memcmp (f.data() + 14, "MTrk", 4) != 0)
            return p;
        p.format = u16 (8); p.tracks = u16 (10); p.division = u16 (12);
        const size_t end = 22 + u32 (18);
        if (end != f.size())
            return p;
        size_t i = 22;
        uint64_t tick = 0;
        int rpn = -1, rpnLsb = -1;
        std::vector<std::pair<uint64_t, int>> open; // tick, velocity per key (index = key)
        open.assign (128, { 0, -1 });
        std::vector<std::pair<uint64_t, double>> rawBends;
        struct RawNote { uint64_t on, off; int key, vel; };
        std::vector<RawNote> raw;
        bool ended = false;
        while (i < end && ! ended)
        {
            uint32_t d = 0;
            do { d = d << 7 | (f[i] & 0x7f); } while (f[i++] & 0x80);
            tick += d;
            const uint8_t s = f[i++];
            if (s == 0xff)
            {
                const uint8_t type = f[i++], len = f[i++];
                if (type == 0x51) p.usPerQuarter = (uint32_t) f[i] << 16 | (uint32_t) f[i + 1] << 8 | f[i + 2];
                if (type == 0x2f) ended = true;
                i += len;
            }
            else if ((s & 0xf0) == 0x90 && f[i + 1] > 0) { open[f[i]] = { tick, f[i + 1] }; i += 2; }
            else if ((s & 0xf0) == 0x80 || (s & 0xf0) == 0x90)
            {
                if (open[f[i]].second >= 0) raw.push_back ({ open[f[i]].first, tick, f[i], open[f[i]].second });
                open[f[i]].second = -1;
                i += 2;
            }
            else if ((s & 0xf0) == 0xb0)
            {
                if (f[i] == 101) rpn = f[i + 1];
                if (f[i] == 100) rpnLsb = f[i + 1];
                if (f[i] == 6 && rpn == 0 && rpnLsb == 0) p.bendRange = f[i + 1];
                i += 2;
            }
            else if ((s & 0xf0) == 0xe0) { rawBends.push_back ({ tick, (double) ((f[i + 1] << 7 | f[i]) - 8192) / 8191.0 }); i += 2; }
            else return p;
        }
        if (! ended || i != end || p.usPerQuarter == 0 || p.division == 0)
            return p;
        const double secondsPerTick = p.usPerQuarter * 1e-6 / p.division;
        for (auto& r : raw) p.notes.push_back ({ r.on * secondsPerTick, r.off * secondsPerTick, r.key, r.vel });
        for (auto& [t, v] : rawBends) p.bends.push_back ({ t * secondsPerTick, v * std::max (1, p.bendRange) });
        p.valid = true;
        return p;
    }

    /** Three sung notes with gaps: A3 at full level, C4 at -6 dB, G3 at -12 dB (each 0.4 s). */
    std::vector<float> melody (double sr, double sharpCents = 0.0)
    {
        const double hz[] = { 220.0, 261.63, 196.0 }, level[] = { 1.0, 0.5, 0.25 };
        std::vector<float> x ((size_t) (2.0 * sr), 0.0f);
        for (int k = 0; k < 3; ++k)
        {
            const auto v = signals::voice (sr, 0.4, [&] (double) { return hz[k] * std::exp2 (sharpCents / 1200.0); });
            const size_t at = (size_t) ((0.23 + 0.6 * k) * sr);
            for (size_t i = 0; i < v.size(); ++i)
            {
                const double fade = std::min (1.0, (double) std::min (i, v.size() - i) / (0.005 * sr));
                x[at + i] = (float) (0.3 * level[k] * fade * v[i]);
            }
        }
        return x;
    }
}

TEST ("midi: a sung melody becomes keys, times and velocities in a valid file")
{
    const double sr = 44100.0;
    const auto x = melody (sr);
    const auto a = analyse (x.data(), (int64_t) x.size(), sr);
    CHECK_MSG (a.notes.size() == 3, "%zu notes", a.notes.size());
    if (a.notes.size() != 3) return;

    MidiExportOptions o;
    const auto notes = notesToMidi (a.track, a.notes, (int64_t) x.size(), o);
    const auto p = parse (writeMidiFile (notes, o));
    CHECK (p.valid && p.format == 0 && p.tracks == 1 && p.usPerQuarter == 500000 && p.bendRange == 2);
    CHECK_MSG (p.notes.size() == 3, "%zu notes in the file", p.notes.size());
    if (p.notes.size() != 3) return;
    const int keys[] = { 57, 60, 55 };
    for (int k = 0; k < 3; ++k)
    {
        const double start = 0.23 + 0.6 * k, end = start + 0.4;
        CHECK_MSG (p.notes[k].key == keys[k], "note %d key %d", k, p.notes[k].key);
        CHECK_MSG (std::abs (p.notes[k].start - start) < 0.015 && std::abs (p.notes[k].end - end) < 0.03,
                   "note %d at %.3f-%.3f s", k, p.notes[k].start, p.notes[k].end);
    }
    // -6 dB steps: velocity 127, then about 107 and 88.
    CHECK_MSG (p.notes[0].velocity >= 120 && std::abs (p.notes[1].velocity - 107) <= 6 && std::abs (p.notes[2].velocity - 88) <= 6,
               "velocities %d %d %d", p.notes[0].velocity, p.notes[1].velocity, p.notes[2].velocity);
    // Steady notes sung in tune: no bend beyond 10 cents.
    double worst = 0.0;
    for (auto& [t, v] : p.bends) worst = std::max (worst, std::abs (v));
    CHECK_MSG (worst < 0.1, "bend up to %.2f st on steady notes", worst);
}

TEST ("midi: vibrato and slides come out as pitch bend")
{
    const double sr = 44100.0;
    std::vector<float> x ((size_t) (1.6 * sr), 0.0f);
    // 0.15 s slide up from G3 into A3, then 1 s of A3 with +-50 cents vibrato at 5.5 Hz.
    const auto v = signals::voice (sr, 1.15, [] (double t)
    { return t < 0.15 ? 196.0 * std::pow (220.0 / 196.0, t / 0.15) : 220.0 * std::exp2 (0.5 / 12.0 * std::sin (2 * M_PI * 5.5 * (t - 0.15))); });
    for (size_t i = 0; i < v.size(); ++i) x[(size_t) (0.2 * sr) + i] = 0.3f * v[i] * (float) std::min (1.0, (double) std::min (i, v.size() - i) / (0.005 * sr));
    const auto a = analyse (x.data(), (int64_t) x.size(), sr);
    MidiExportOptions o;
    const auto p = parse (writeMidiFile (notesToMidi (a.track, a.notes, (int64_t) x.size(), o), o));
    CHECK (p.valid);
    CHECK_MSG (! p.notes.empty() && p.notes.back().key == 57, "%zu notes, last key %d", p.notes.size(), p.notes.empty() ? -1 : p.notes.back().key);
    // Vibrato over the held part: peaks near +-0.5 st, about 5.5 cycles per second.
    double lo = 1e9, hi = -1e9;
    int crossings = 0;
    double last = 0.0;
    for (auto& [t, b] : p.bends)
        if (t > 0.5 && t < 1.3)
        {
            lo = std::min (lo, b); hi = std::max (hi, b);
            if ((b > 0) != (last > 0)) ++crossings;
            last = b;
        }
    CHECK_MSG (std::abs (hi - 0.5) < 0.12 && std::abs (lo + 0.5) < 0.12, "vibrato bend %.2f to %.2f st", lo, hi);
    CHECK_MSG (crossings >= 7 && crossings <= 11, "%d zero crossings in 0.8 s (5.5 Hz gives ~9)", crossings);
    // The slide: bends at the start of the word go from about -2 st up to 0.
    bool slide = false;
    for (auto& [t, b] : p.bends) slide = slide || (t < 0.3 && b < -1.0);
    CHECK_MSG (slide || p.notes.size() > 1, "slide into the note neither bent nor its own note");
}

TEST ("midi: edits are exported - shift, mute, move in time")
{
    const double sr = 44100.0;
    const auto x = melody (sr);
    auto a = analyse (x.data(), (int64_t) x.size(), sr);
    if (a.notes.size() != 3) { CHECK (false); return; }
    a.notes[1].pitchShift = 2.0;
    a.notes[2].muted = true;
    a.notes[0].outStart = a.notes[0].start + (int64_t) (0.1 * sr);
    a.notes[0].outEnd = a.notes[0].end + (int64_t) (0.1 * sr);
    MidiExportOptions o;
    o.offsetSeconds = 2.0; // take starts 2 s into the song
    const auto p = parse (writeMidiFile (notesToMidi (a.track, a.notes, (int64_t) x.size(), o), o));
    CHECK_MSG (p.valid && p.notes.size() == 2, "%zu notes", p.notes.size());
    if (p.notes.size() != 2) return;
    CHECK_MSG (p.notes[0].key == 57 && std::abs (p.notes[0].start - 2.33) < 0.015, "moved note %d at %.3f", p.notes[0].key, p.notes[0].start);
    CHECK_MSG (p.notes[1].key == 62, "shifted note key %d", p.notes[1].key);
}

TEST ("midi: musical mode snaps keys to the scale and timing to the grid")
{
    const double sr = 44100.0;
    const auto x = melody (sr, 40.0); // 40 cents sharp throughout
    const auto a = analyse (x.data(), (int64_t) x.size(), sr);
    if (a.notes.size() != 3) { CHECK (false); return; }

    MidiExportOptions faithful;
    const auto f = parse (writeMidiFile (notesToMidi (a.track, a.notes, (int64_t) x.size(), faithful), faithful));
    double fb = 0.0;
    for (auto& [t, b] : f.bends) fb = std::max (fb, b);
    CHECK_MSG (f.notes.size() == 3 && f.notes[0].key == 57 && fb > 0.3, "faithful: key %d, bend %.2f", f.notes.empty() ? -1 : f.notes[0].key, fb);

    MidiExportOptions m;
    m.mode = MidiExportOptions::Mode::musical;
    m.scale = { Scale::Type::major, 0 }; // C major: A, C, G stay; a sharp C#-ish pitch would go to D
    const auto notes = notesToMidi (a.track, a.notes, (int64_t) x.size(), m);
    const auto p = parse (writeMidiFile (notes, m));
    CHECK_MSG (p.valid && p.notes.size() == 3, "%zu notes", p.notes.size());
    if (p.notes.size() != 3) return;
    const int keys[] = { 57, 60, 55 };
    for (int k = 0; k < 3; ++k)
    {
        CHECK_MSG (p.notes[k].key == keys[k], "note %d key %d", k, p.notes[k].key);
        const double grid = 0.125; // sixteenths at 120 bpm
        CHECK_MSG (std::abs (p.notes[k].start / grid - std::round (p.notes[k].start / grid)) < 0.01, "note %d starts off grid at %.3f", k, p.notes[k].start);
    }
    double mb = 0.0;
    for (auto& [t, b] : p.bends) mb = std::max (mb, std::abs (b));
    CHECK_MSG (mb < 0.1, "musical mode keeps the 40-cent offset in the bend: %.2f st", mb);

    // A pitch between scale notes goes to the nearest one in the scale.
    auto shifted = a.notes;
    shifted[1].pitchShift = 1.0; // C4 + 40 cents + 1 st = C#4 + 40 cents -> D4 in C major
    const auto q = notesToMidi (a.track, shifted, (int64_t) x.size(), m);
    CHECK_MSG (q.size() == 3 && q[1].key == 62, "key %d", q.size() == 3 ? q[1].key : -1);

    // Half strength moves timing halfway to the grid.
    m.quantiseStrength = 0.5;
    const auto half = notesToMidi (a.track, a.notes, (int64_t) x.size(), m);
    CHECK (half.size() == 3 && std::abs (half[0].start - 0.5 * (notes[0].start + f.notes[0].start)) < 0.003);
}

TEST ("midi: empty and silent takes give a valid empty file")
{
    const std::vector<float> x (44100, 0.0f);
    const auto a = analyse (x.data(), (int64_t) x.size(), 44100.0);
    const auto notes = notesToMidi (a.track, a.notes, (int64_t) x.size());
    const auto p = parse (writeMidiFile (notes));
    CHECK (notes.empty() && p.valid && p.notes.empty());
    CHECK (parse (writeMidiFile ({})).valid);
}

TEST ("midi preview: the synth plays keys, bends and levels, silent between notes, no clicks")
{
    const double sr = 44100.0;
    MidiNote a; a.start = 0.1; a.end = 0.5; a.key = 57; a.velocity = 127;
    MidiNote b; b.start = 0.7; b.end = 1.2; b.key = 60; b.velocity = 64;
    b.bends = { { 0.0, 0.0 }, { 0.25, 0.0 }, { 0.26, 1.0 } }; // up a semitone after 0.26 s
    const double from = 0.05; // sample 0 = file time 0.05 s
    const auto x = renderMidiPreview ({ a, b }, sr, from, (int64_t) (1.4 * sr));
    const auto track = PitchDetector().analyse (x.data(), (int64_t) x.size(), sr);
    auto at = [&] (double t0, double t1) { return signals::medianMidi (track, t0 - from, t1 - from); };
    CHECK_MSG (std::abs (at (0.2, 0.45) - 57.0) < 0.05, "A3 plays at %.2f", at (0.2, 0.45));
    CHECK_MSG (std::abs (at (0.75, 0.93) - 60.0) < 0.05, "C4 plays at %.2f", at (0.75, 0.93));
    CHECK_MSG (std::abs (at (1.0, 1.15) - 61.0) < 0.05, "bent C4 plays at %.2f", at (1.0, 1.15));
    auto rmsAt = [&] (double t0, double t1) { return signals::rms (x, (size_t) ((t0 - from) * sr), (size_t) ((t1 - from) * sr)); };
    CHECK_MSG (rmsAt (0.56, 0.68) < 1e-6 && rmsAt (0.06, 0.095) < 1e-6, "sound between notes: %g", rmsAt (0.56, 0.68));
    const double ratio = rmsAt (0.75, 0.9) / rmsAt (0.2, 0.4);
    CHECK_MSG (std::abs (20 * std::log10 (ratio) + 12.0) < 1.0, "velocity 64 vs 127: %.1f dB (expected about -12)", 20 * std::log10 (ratio));
    float peak = 0.0f; for (float v : x) peak = std::max (peak, std::abs (v));
    CHECK_MSG (signals::maxStep (x, 0, x.size()) < 0.05f && peak < 0.5f, "step %.3f, peak %.2f", signals::maxStep (x, 0, x.size()), peak);
    CHECK (renderMidiPreview ({}, sr, 0.0, 100).size() == 100 && renderMidiPreview ({ a }, sr, 0.0, 0).empty());
}

// Hum-to-Bass (BL-348): octave placement, range folding, no bends, legato, blips dropped.
TEST ("midi: Hum-to-Bass moves the melody down by octaves into the bass range")
{
    const double sr = 44100.0;
    auto hz = [] (double m) { return 440.0 * std::pow (2.0, (m - 69.0) / 12.0); };
    // 57 (0.2-0.7 s), 60 (0.75-1.2 s, 50 ms gap), 76 (1.3-1.8 s, far above the rest)
    const auto x = signals::voice (sr, 2.2, [&] (double t) {
        const double vib = 0.2 * std::sin (2.0 * M_PI * 5.5 * t);
        if (t >= 0.2 && t < 0.7) return hz (57.0 + vib);
        if (t >= 0.75 && t < 1.2) return hz (60.0 + vib);
        if (t >= 1.3 && t < 1.8) return hz (76.0 + vib);
        return 0.0;
    });
    const auto a = analyse (x.data(), (int64_t) x.size(), sr);
    if (a.notes.size() != 3) { CHECK_MSG (false, "%zu notes analysed", a.notes.size()); return; }

    MidiExportOptions sung;
    const auto lead = notesToMidi (a.track, a.notes, (int64_t) x.size(), sung);
    MidiExportOptions o;
    applyInstrument (o, MidiInstrument::bass);
    const auto bass = notesToMidi (a.track, a.notes, (int64_t) x.size(), o);
    CHECK (lead.size() == 3 && bass.size() == 3);
    if (bass.size() != 3 || lead.size() != 3) return;

    // Median 60 -> 36 (two octaves down, nearest E2 = 40); 57 -> 33; 76 -> 52 is in range (E1-G3).
    CHECK_MSG (bass[0].key == 33 && bass[1].key == 36 && bass[2].key == 52, "keys %d %d %d", bass[0].key, bass[1].key, bass[2].key);
    for (size_t i = 0; i < 3; ++i)
    {
        CHECK ((lead[i].key - bass[i].key) % 12 == 0);
        CHECK (bass[i].bends.empty());
        CHECK (bass[i].velocity == lead[i].velocity);
    }
    // The 50 ms gap is closed (legato); the 100 ms gap stays.
    CHECK_MSG (std::abs (bass[0].end - bass[1].start) < 1e-9, "gap 0-1: %.3f s", bass[1].start - bass[0].end);
    CHECK (bass[2].start - bass[1].end > 0.05);
    // The file has no pitch bend at all.
    const auto parsed = parse (writeMidiFile (bass, o));
    CHECK (parsed.valid && parsed.notes.size() == 3 && parsed.bends.empty());

    // A note outside the range folds in; short notes are dropped.
    MidiExportOptions narrow = o;
    narrow.autoOctave = false;
    narrow.minNoteSeconds = 0.47;
    const auto folded = notesToMidi (a.track, a.notes, (int64_t) x.size(), narrow);
    CHECK_MSG (folded.size() == 2, "%zu notes after dropping the short one", folded.size());
    for (const auto& m : folded)
        CHECK_MSG (m.key >= 28 && m.key <= 55, "key %d outside E1-G3", m.key);

    // As sung: the defaults change nothing.
    MidiExportOptions reset = o;
    applyInstrument (reset, MidiInstrument::asSung);
    const auto again = notesToMidi (a.track, a.notes, (int64_t) x.size(), reset);
    CHECK (again.size() == lead.size() && again[0].key == lead[0].key && again[0].bends.size() == lead[0].bends.size() && again[0].end == lead[0].end);
}
