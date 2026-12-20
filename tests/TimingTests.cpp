// BL-060 / BL-061: timing edits (move and stretch notes in time).
#include "Signals.h"
#include "TestHarness.h"

#include "cantor/PitchDetector.h"
#include "cantor/Resynth.h"

#include <algorithm>

using namespace cantor;

namespace
{
    constexpr double sr = 44100.0;
    int64_t at (double seconds) { return (int64_t) std::llround (seconds * sr); }

    /** Notes 0.1-0.6 s at 160 Hz, 0.8-1.3 s at 200 Hz, 1.5-2.0 s at 240 Hz, light hiss. */
    std::vector<float> threeNotes()
    {
        auto x = signals::voice (sr, 2.2, [] (double t)
        {
            if (t >= 0.1 && t < 0.6) return 160.0;
            if (t >= 0.8 && t < 1.3) return 200.0;
            if (t >= 1.5 && t < 2.0) return 240.0;
            return 0.0;
        });
        const auto hiss = signals::noise (sr, 2.2, 0.003f, 5);
        for (size_t i = 0; i < x.size(); ++i)
            x[i] += hiss[i];
        return x;
    }

    std::vector<float> slice (const std::vector<float>& x, double from, double to)
    {
        return { x.begin() + at (from), x.begin() + at (to) };
    }

    double rms (const std::vector<float>& x, double from, double to)
    {
        double sum = 0.0;
        for (auto i = at (from); i < at (to); ++i)
            sum += (double) x[(size_t) i] * x[(size_t) i];
        return std::sqrt (sum / (double) (at (to) - at (from)));
    }

    /** Median re-detected pitch (Hz) and voiced fraction over an output range. */
    std::pair<double, double> pitchOver (const std::vector<float>& y, double from, double to)
    {
        const auto track = PitchDetector().analyse (y.data(), (int64_t) y.size(), sr);
        std::vector<double> f;
        int frames = 0;
        for (size_t i = 0; i < track.frames.size(); ++i)
        {
            const double t = (double) track.frameToSample (i) / sr;
            if (t < from || t >= to)
                continue;
            ++frames;
            if (track.isVoiced (i))
                f.push_back (track.frames[i].f0);
        }
        if (f.empty())
            return { 0.0, 0.0 };
        std::nth_element (f.begin(), f.begin() + (ptrdiff_t) f.size() / 2, f.end());
        return { f[f.size() / 2], (double) f.size() / frames };
    }

    double cents (double hz, double reference) { return 1200.0 * std::log2 (hz / reference); }

    /** Largest sample-to-sample step over a range. */
    double maxStep (const std::vector<float>& x, double from, double to)
    {
        double m = 0.0;
        for (auto i = at (from) + 1; i < at (to); ++i)
            m = std::max (m, (double) std::abs (x[(size_t) i] - x[(size_t) i - 1]));
        return m;
    }

    struct Fixture
    {
        std::vector<float> x = threeNotes();
        Analysis a = analyse (x.data(), (int64_t) x.size(), sr);
        int64_t n = (int64_t) x.size();
        std::vector<float> renderOf (const NoteList& notes) const { return render (x.data(), n, a.track, a.marks, notes); }
    };
}

TEST ("timing: time map follows note boundaries and is identity when nothing moved")
{
    NoteList notes (2);
    notes[0].start = 100; notes[0].end = 200;
    notes[1].start = 300; notes[1].end = 400;
    CHECK (TimeMap (notes, 1000).isIdentity());

    notes[1].outStart = 350; notes[1].outEnd = 550; // moved later and stretched 2x
    const TimeMap map (notes, 1000);
    CHECK (! map.isIdentity());
    CHECK (map.sourceAt (150) == 150);                       // before the edit: untouched
    CHECK (map.sourceAt (350) == 300 && map.sourceAt (550) == 400);
    CHECK (map.sourceAt (450) == 350);                       // inside: evenly stretched
    CHECK (map.stretchAt (350) == 2.0);
    // Gap 200-300 widened to 200-350: its first half follows note 1 at normal speed, its second
    // half leads into note 2, silence in between.
    CHECK (map.sourceAt (240) == 240 && map.sourceAt (330) == 280);
    CHECK (map.silentRanges() == (std::vector<std::pair<double, double>> { { 250.0, 300.0 } }));
    CHECK (std::abs (map.sourceAt (775) - 700) < 1e-9);      // tail 400-1000 squeezed into 550-1000
    for (double u : { 0.0, 120.0, 240.0, 330.0, 351.0, 549.0, 600.0, 999.0 })
        CHECK_MSG (std::abs (map.outputAt (map.sourceAt (u)) - u) < 1e-9, "round trip at %.0f", u);
    CHECK (TimeMap (notes, 1000).silentRanges().size() == 1);
    CHECK (TimeMap (NoteList (notes.begin(), notes.begin() + 1), 1000).silentRanges().empty());
}

TEST ("timing: moving pushes neighbours, never pulls them")
{
    NoteList notes (3);
    for (int i = 0; i < 3; ++i)
    {
        notes[(size_t) i].id = (uint32_t) i + 1;
        notes[(size_t) i].start = 1000 + i * 1000;
        notes[(size_t) i].end = 1800 + i * 1000; // 200-sample gaps
    }
    const int64_t length = 5000, minLength = 100;

    // Later: the gap behind opens, note 3 is pushed (squeezed from its start).
    auto l = notes;
    CHECK (NoteOps::moveTime (l, { 2 }, 500, length, minLength) == 500);
    CHECK (l[1].outputStart() == 2500 && l[1].outputEnd() == 3300);
    CHECK (l[1].start == 2000 && l[1].end == 2800);          // still reads the audio it was sung at
    CHECK (! l[0].isRetimed());
    CHECK (l[2].outputStart() == 3300 && l[2].outputEnd() == 3800);
    // Further: note 3 down to its minimum, no more.
    CHECK (NoteOps::moveTime (l, { 2 }, 10000, length, minLength) == 400);
    CHECK (l[2].outputStart() == 3700 && l[2].outputEnd() == 3800);
    // Back: note 3 is not pulled along.
    CHECK (NoteOps::moveTime (l, { 2 }, -300, length, minLength) == -300);
    CHECK (l[1].outputEnd() == 3400 && l[2].outputStart() == 3700);

    // Earlier into note 1: its end is squeezed; note 3 stays.
    l = notes;
    CHECK (NoteOps::moveTime (l, { 2 }, -500, length, minLength) == -500);
    CHECK (l[0].outputStart() == 1000 && l[0].outputEnd() == 1500 && ! l[2].isRetimed());
    CHECK (NoteOps::moveTime (l, { 2 }, -5000, length, minLength) == -400);
    CHECK (l[0].outputEnd() == 1100);

    // Selected neighbours move together; the take's ends are limits.
    l = notes;
    CHECK (NoteOps::moveTime (l, { 1, 2 }, -5000, length, minLength) == -1000);
    CHECK (l[0].outputStart() == 0 && l[1].outputStart() == 1000);
    CHECK (! l[2].isRetimed());
    CHECK (NoteOps::moveTime (l, { 3 }, 5000, length, minLength) == 1200);
    CHECK (l[2].outputEnd() == length);

    // Nothing selected or nothing to do.
    l = notes;
    CHECK (NoteOps::moveTime (l, { 99 }, 100, length, minLength) == 0);
    CHECK (l == notes);
}

TEST ("timing: resizing an edge stretches the note; a touching neighbour follows")
{
    NoteList notes (2);
    notes[0].id = 1; notes[0].start = 1000; notes[0].end = 2000;
    notes[1].id = 2; notes[1].start = 2000; notes[1].end = 3000;
    const int64_t length = 4000, minLength = 100;

    auto l = notes;
    CHECK (NoteOps::resizeTime (l, 1, true, 2500, length, minLength));
    CHECK (l[0].outputEnd() == 2500 && l[1].outputStart() == 2500 && l[1].outputEnd() == 3000);
    CHECK (NoteOps::resizeTime (l, 1, true, 9000, length, minLength));
    CHECK (l[0].outputEnd() == 2900);                        // neighbour keeps its minimum
    CHECK (NoteOps::resizeTime (l, 1, false, -50, length, minLength));
    CHECK (l[0].outputStart() == 0);
    CHECK (NoteOps::resizeTime (l, 2, true, 3900, length, minLength));
    CHECK (l[1].outputEnd() == 3900);
    CHECK (NoteOps::resizeTime (l, 2, false, -500, length, minLength));
    CHECK (l[1].outputStart() == 100 && l[0].outputEnd() == 100); // first note down to its minimum
    CHECK (! NoteOps::resizeTime (l, 2, false, 100, length, minLength));
    CHECK (! NoteOps::resizeTime (l, 7, false, 100, length, minLength));
    for (const auto& note : l)
        CHECK (note.outputEnd() - note.outputStart() >= minLength);
}

TEST ("timing: split and merge keep where notes sound")
{
    PitchTrack track;
    track.frames.assign (100, PitchFrame { 200.0, 1.0f, 0.1f });
    NoteList l (1);
    l[0].id = 1; l[0].start = 4410; l[0].end = 8820; l[0].outStart = 6000; l[0].outEnd = 14820; // 2x
    CHECK (NoteOps::split (l, track, 1, 6615));
    CHECK (l.size() == 2);
    CHECK (l[0].outputStart() == 6000 && l[0].outputEnd() == 10410 && l[1].outputStart() == 10410 && l[1].outputEnd() == 14820);
    CHECK (NoteOps::merge (l, track, { l[0].id, l[1].id }));
    CHECK (l.size() == 1 && l[0].outputStart() == 6000 && l[0].outputEnd() == 14820 && l[0].start == 4410 && l[0].end == 8820);

    NoteList plain (1);
    plain[0].id = 1; plain[0].start = 4410; plain[0].end = 8820;
    CHECK (NoteOps::split (plain, track, 1, 6615));
    CHECK (! plain[0].isRetimed() && ! plain[1].isRetimed());
}

TEST ("timing render: a moved note sounds at its new time, unchanged, with the rest exact")
{
    Fixture f;
    CHECK_MSG (f.a.notes.size() == 3, "%zu notes", f.a.notes.size());
    if (f.a.notes.size() != 3)
        return;
    auto notes = f.a.notes;
    CHECK (NoteOps::moveTime (notes, { notes[1].id }, at (0.1), f.n, at (0.03)) == at (0.1));
    const auto y = f.renderOf (notes);
    CHECK (y.size() == f.x.size());

    // The note itself is a plain copy, 0.1 s later.
    const double moved = signals::snrDb (slice (f.x, 0.85, 1.25), slice (y, 0.95, 1.35));
    CHECK_MSG (moved >= 40.0, "moved note SNR %.1f dB", moved);
    const auto [hz, voiced] = pitchOver (y, 0.95, 1.35);
    CHECK_MSG (std::abs (cents (hz, 200.0)) < 10.0 && voiced > 0.9, "%.1f Hz, %.0f %% voiced", hz, voiced * 100);
    // Where it used to start is now (stretched) gap.
    CHECK_MSG (rms (y, 0.82, 0.88) < 0.1 * rms (f.x, 0.82, 0.88), "old position not quiet");

    // Everything not next to the edit is untouched.
    const double before = signals::snrDb (slice (f.x, 0.0, 0.58), slice (y, 0.0, 0.58));
    const double after = signals::snrDb (slice (f.x, 1.52, 2.2), slice (y, 1.52, 2.2));
    CHECK_MSG (before >= 60.0 && after >= 60.0, "untouched notes %.1f / %.1f dB", before, after);
}

TEST ("timing render: stretched and compressed notes keep pitch and level, no clicks")
{
    Fixture f;
    if (f.a.notes.size() != 3)
        return;
    struct Case { const char* name; int index; double newEnd, checkFrom, checkTo; };
    for (const Case c : { Case { "stretch 1.24x", 0, 0.72, 0.15, 0.67 }, Case { "compress 0.6x", 2, 1.8, 1.55, 1.75 } })
    {
        auto notes = f.a.notes;
        auto& note = notes[(size_t) c.index];
        CHECK (NoteOps::resizeTime (notes, note.id, true, at (c.newEnd), f.n, at (0.03)));
        const auto y = f.renderOf (notes);

        const double reference = c.index == 0 ? 160.0 : 240.0;
        const auto [hz, voiced] = pitchOver (y, c.checkFrom, c.checkTo);
        CHECK_MSG (std::abs (cents (hz, reference)) < 10.0, "%s: %.1f Hz", c.name, hz);
        CHECK_MSG (voiced > 0.9, "%s: %.0f %% voiced", c.name, voiced * 100);
        const double sourceStart = (double) note.start / sr;
        const double level = 20.0 * std::log10 (rms (y, c.checkFrom, c.checkTo) / rms (f.x, sourceStart + 0.05, sourceStart + 0.25));
        CHECK_MSG (std::abs (level) < 1.5, "%s: level %+.1f dB", c.name, level);
        const double step = maxStep (y, c.checkFrom - 0.05, c.checkTo + 0.05), sourceStep = maxStep (f.x, 0.1, 2.0);
        CHECK_MSG (step < 1.5 * sourceStep, "%s: step %.3f vs source %.3f", c.name, step, sourceStep);
        // The note now ends where it was dragged to.
        CHECK_MSG (rms (y, c.newEnd + 0.02, c.newEnd + 0.05) < 0.1 * rms (y, c.checkFrom, c.checkTo), "%s: sound after the new end", c.name);
    }
}

TEST ("timing render: incremental update equals full render across timing edits")
{
    Fixture f;
    if (f.a.notes.size() != 3)
        return;
    auto notes = f.a.notes;
    auto audio = f.renderOf (notes);
    auto step = [&] (const char* what, const std::function<void (NoteList&)>& edit, int64_t maxRange)
    {
        const auto before = notes;
        edit (notes);
        const auto range = renderChanges (f.x.data(), f.n, f.a.track, f.a.marks, before, notes, audio);
        const double snr = signals::snrDb (f.renderOf (notes), audio);
        CHECK_MSG (snr > 100.0, "%s: %.1f dB", what, snr);
        CHECK_MSG (range.end - range.start <= maxRange, "%s rewrote %.2f s", what, (double) (range.end - range.start) / sr);
    };
    const auto id = [&] (int i) { return notes[(size_t) i].id; };
    step ("move", [&] (NoteList& l) { NoteOps::moveTime (l, { id (1) }, at (0.08), f.n, at (0.03)); }, f.n);
    // A gap squeezed below 60 ms (where it sounds) is no place to stop, so ranges reach the next long gap.
    step ("shift moved note", [] (NoteList& l) { l[1].pitchShift = 2.0; }, at (1.6));
    step ("shift other note", [] (NoteList& l) { l[2].pitchShift = -3.0; }, at (1.6));
    step ("stretch", [&] (NoteList& l) { NoteOps::resizeTime (l, id (0), true, at (0.7), f.n, at (0.03)); }, f.n);
    step ("mute stretched", [] (NoteList& l) { l[0].muted = true; }, at (0.9));
    step ("reset", [&] (NoteList& l) { l = f.a.notes; }, f.n);
    CHECK_MSG (signals::snrDb (f.x, audio) > 60.0, "undoing everything gives %.1f dB", signals::snrDb (f.x, audio));
}

// User report (Sprint 3): moving close words apart made the first one keep sounding.
TEST ("timing render: moving a note away from a close neighbour leaves silence, not a held note")
{
    for (const double gap : { 0.0, 0.03 })
    {
        // 160 Hz 0.1-0.6 s, then 200 Hz from 0.6 + gap to 1.1 s.
        auto x = signals::voice (sr, 1.6, [gap] (double t)
        {
            if (t >= 0.1 && t < 0.6) return 160.0;
            if (t >= 0.6 + gap && t < 1.1) return 200.0;
            return 0.0;
        });
        const auto hiss = signals::noise (sr, 1.6, 0.002f, 9);
        for (size_t i = 0; i < x.size(); ++i)
            x[i] += hiss[i];
        const auto a = analyse (x.data(), (int64_t) x.size(), sr);
        CHECK_MSG (a.notes.size() == 2, "gap %.2f: %zu notes", gap, a.notes.size());
        if (a.notes.size() != 2)
            continue;
        auto notes = a.notes;
        const double end1 = (double) notes[0].end / sr;
        CHECK (NoteOps::moveTime (notes, { notes[1].id }, at (0.2), (int64_t) x.size(), at (0.02)) == at (0.2));
        CHECK (! notes[0].isRetimed());
        const auto y = render (x.data(), (int64_t) x.size(), a.track, a.marks, notes);

        const double newStart = (double) notes[1].outputStart() / sr;
        const double held = rms (y, end1 + 0.03, newStart - 0.03), sung = rms (y, 0.2, 0.5);
        CHECK_MSG (held < 0.02 * sung, "gap %.2f: %.1f dB left between the notes", gap, 20 * std::log10 (held / sung));
        const double first = signals::snrDb (slice (x, 0.0, end1 - 0.01), slice (y, 0.0, end1 - 0.01));
        CHECK_MSG (first >= 60.0, "gap %.2f: first note changed (%.1f dB)", gap, first);
        const auto [hz, voiced] = pitchOver (y, newStart + 0.05, newStart + 0.4);
        CHECK_MSG (std::abs (cents (hz, 200.0)) < 10.0 && voiced > 0.9, "gap %.2f: moved note %.1f Hz", gap, hz);
        const double step = maxStep (y, end1 - 0.05, newStart + 0.05), sourceStep = maxStep (x, 0.1, 1.1);
        CHECK_MSG (step < 1.5 * sourceStep, "gap %.2f: step %.3f vs source %.3f", gap, step, sourceStep);
    }
}

// QA (Sprint 3) D2, D3: no note shorter than the minimum where it sounds; damaged timing is dropped.
TEST ("timing: a squeezed note too short to halve is not split; moves never reverse; bad timing is dropped")
{
    PitchTrack track;
    track.frames.assign (2000, PitchFrame { 200.0, 1.0f, 0.1f });
    const int64_t minLength = (int64_t) (0.02 * track.sampleRate);
    NoteList l (1);
    l[0].id = 1; l[0].start = 22050; l[0].end = 110250;          // 2 s
    l[0].outStart = 22050; l[0].outEnd = 22050 + minLength;      // squeezed to 20 ms
    CHECK (! NoteOps::split (l, track, 1, 22050 + 4410));
    l[0].outEnd = 22050 + 4 * minLength;
    CHECK (NoteOps::split (l, track, 1, 66150));                 // the middle: 40 ms each
    for (const auto& n : l)
        CHECK (n.outputEnd() - n.outputStart() >= minLength);

    // A layout already below the limits (from older data): a move never goes the other way.
    NoteList m (2);
    m[0].id = 1; m[0].start = 1000; m[0].end = 2000; m[0].outStart = 1990; m[0].outEnd = 2000; // 10 samples, touching
    m[1].id = 2; m[1].start = 2000; m[1].end = 3000;
    CHECK (NoteOps::moveTime (m, { 2 }, -10, 5000, 100) == 0);
    CHECK (m[1].outputStart() == 2000);

    NoteList bad (2);
    bad[0].id = 1; bad[0].start = 1000; bad[0].end = 2000; bad[0].outStart = 2500; bad[0].outEnd = 3500;
    bad[1].id = 2; bad[1].start = 3000; bad[1].end = 4000;       // overlapped by the moved note
    CHECK (! NoteOps::validateTiming (bad, 10000));
    CHECK (! bad[0].isRetimed() && ! bad[1].isRetimed());
    NoteList past (1);
    past[0].start = 1000; past[0].end = 2000; past[0].outStart = 9000; past[0].outEnd = 11000;
    CHECK (! NoteOps::validateTiming (past, 10000) && ! past[0].isRetimed());
    NoteList good (1);
    good[0].start = 1000; good[0].end = 2000; good[0].outStart = 1500; good[0].outEnd = 2600;
    CHECK (NoteOps::validateTiming (good, 10000) && good[0].isRetimed());
}

// QA (Sprint 3) P1: a note moved (or stretched) and put back, then split, gave two overlapping notes.
TEST ("timing: a note put back where it was is unmoved, and splits like one")
{
    PitchTrack track;
    track.frames.assign (2000, PitchFrame { 200.0, 1.0f, 0.1f });
    NoteList l (1);
    l[0].id = 1; l[0].start = 22050; l[0].end = 66150;
    const int64_t length = 200000, minLength = 882;
    CHECK (NoteOps::moveTime (l, { 1 }, 8820, length, minLength) == 8820);
    CHECK (NoteOps::moveTime (l, { 1 }, -8820, length, minLength) == -8820);
    CHECK (l[0].outStart == Note::unmoved && l[0].outEnd == Note::unmoved);
    CHECK (NoteOps::resizeTime (l, 1, true, 80000, length, minLength));
    CHECK (NoteOps::resizeTime (l, 1, true, 66150, length, minLength));
    CHECK (l[0].outStart == Note::unmoved && l[0].outEnd == Note::unmoved);

    // Even with stale explicit times equal to the source (older data), split gives unmoved halves.
    l[0].outStart = 22050; l[0].outEnd = 66150;
    CHECK (NoteOps::split (l, track, 1, 44100));
    CHECK (l.size() == 2 && l[0].outputEnd() == 44100 && l[1].outputStart() == 44100);
    CHECK (! l[0].isRetimed() && ! l[1].isRetimed());
}
