// QA, Sprint 3: timing edits (BL-060 move, BL-061 stretch; DECISIONS D-010).
// Core: time-map edge cases, move/resize limits, random edit/undo sequences (invariants and
// incremental == full render), identity exactness, pitch/level/clicks after stretch and
// compress. Plugin: what is heard equals what is shown after timing drags, state round trip,
// hand-edited (malformed) timing in a saved state, 48 kHz conversion.
//
//   qa_timing            run everything
//   qa_timing <substr>   run matching tests

#include <JuceHeader.h>

#include "PluginEditor.h"
#include "PluginProcessor.h"
#include "cantor/PitchDetector.h"
#include "cantor/Resynth.h"

#include "Signals.h"
#include "TestHarness.h"

#include <random>
#include <set>

using namespace cantor;

namespace
{
constexpr double sr = 44100.0;
const int64_t minLen = (int64_t) (0.02 * sr);
int64_t at (double seconds) { return (int64_t) std::llround (seconds * sr); }

float maxDiff (const std::vector<float>& a, const std::vector<float>& b, size_t from = 0, size_t to = SIZE_MAX)
{
    float m = 0.0f;
    for (size_t i = from; i < std::min ({ to, a.size(), b.size() }); ++i)
        m = std::max (m, std::abs (a[i] - b[i]));
    return m;
}

double rmsOver (const std::vector<float>& x, double from, double to)
{
    return signals::rms (x, (size_t) at (from), (size_t) at (to));
}

double stepOver (const std::vector<float>& x, double from, double to)
{
    return (double) signals::maxStep (x, (size_t) std::max<int64_t> (1, at (from)), (size_t) std::min<int64_t> ((int64_t) x.size(), at (to)));
}

/** Median re-detected f0 (Hz) of voiced frames in [from, to) and the voiced fraction. */
std::pair<double, double> pitchOver (const std::vector<float>& y, double from, double to)
{
    const auto track = PitchDetector().analyse (y.data(), (int64_t) y.size(), sr);
    std::vector<double> f;
    int frames = 0;
    for (size_t i = 0; i < track.frames.size(); ++i)
    {
        const double t = (double) track.frameToSample (i) / sr;
        if (t < from || t >= to) continue;
        ++frames;
        if (track.isVoiced (i)) f.push_back (track.frames[i].f0);
    }
    if (f.empty()) return { 0.0, 0.0 };
    std::nth_element (f.begin(), f.begin() + (ptrdiff_t) f.size() / 2, f.end());
    return { f[f.size() / 2], (double) f.size() / std::max (1, frames) };
}

double cents (double hz, double ref) { return 1200.0 * std::log2 (hz / ref); }

/** Breath-like noise burst with 20 ms fades, added in place. */
void addBreath (std::vector<float>& x, double from, double to, float level, unsigned seed)
{
    const auto n = signals::noise (sr, to - from, level, seed);
    for (size_t i = 0; i < n.size(); ++i)
    {
        const double t = (double) i / sr, len = to - from;
        const double g = std::min ({ 1.0, t / 0.02, (len - t) / 0.02 });
        const auto k = (size_t) at (from) + i;
        if (k < x.size()) x[k] += (float) g * n[i];
    }
}

double vib (double t, double hz, double centsDepth = 30.0) { return hz * std::exp2 (centsDepth / 1200.0 * std::sin (2 * M_PI * 5.5 * t)); }

/** Four notes with vibrato, a legato pair (notes 2-3), breaths in the gaps, light hiss. */
std::vector<float> phrase()
{
    auto x = signals::voice (sr, 2.5, [] (double t)
    {
        if (t >= 0.10 && t < 0.60) return vib (t, 196.0);
        if (t >= 0.75 && t < 1.25) return vib (t, 246.94);
        if (t >= 1.25 && t < 1.70) return vib (t, 293.66);
        if (t >= 1.85 && t < 2.35) return vib (t, 220.0);
        return 0.0;
    });
    addBreath (x, 0.62, 0.74, 0.03f, 3);
    addBreath (x, 1.72, 1.84, 0.03f, 4);
    const auto hiss = signals::noise (sr, 2.5, 0.002f, 5);
    for (size_t i = 0; i < x.size(); ++i) x[i] += hiss[i];
    return x;
}

struct Fixture
{
    std::vector<float> x;
    Analysis a;
    int64_t n;
    explicit Fixture (std::vector<float> in) : x (std::move (in)), a (analyse (x.data(), (int64_t) x.size(), sr)), n ((int64_t) x.size()) {}
    std::vector<float> renderOf (const NoteList& notes) const { return render (x.data(), n, a.track, a.marks, notes); }
};

/** Invariants every edited note list must keep. Returns "" when all hold. */
std::string invariants (const NoteList& l, int64_t length, bool checkMinLength = true)
{
    char buf[256];
    for (size_t i = 0; i < l.size(); ++i)
    {
        const auto& n = l[i];
        if (n.end <= n.start) { std::snprintf (buf, sizeof buf, "note %zu empty in source", i); return buf; }
        if (n.outputStart() < 0 || n.outputEnd() > length) { std::snprintf (buf, sizeof buf, "note %zu outside take: %lld-%lld", i, (long long) n.outputStart(), (long long) n.outputEnd()); return buf; }
        if (checkMinLength && n.outputEnd() - n.outputStart() < minLen) { std::snprintf (buf, sizeof buf, "note %zu output length %lld < %lld", i, (long long) (n.outputEnd() - n.outputStart()), (long long) minLen); return buf; }
        if (n.outputEnd() <= n.outputStart()) { std::snprintf (buf, sizeof buf, "note %zu empty in output", i); return buf; }
        if (i > 0)
        {
            const auto& p = l[i - 1];
            if (p.start > n.start || p.end > n.start) { std::snprintf (buf, sizeof buf, "notes %zu/%zu overlap or unsorted in source", i - 1, i); return buf; }
            if (p.outputEnd() > n.outputStart()) { std::snprintf (buf, sizeof buf, "notes %zu/%zu overlap in output: %lld > %lld", i - 1, i, (long long) p.outputEnd(), (long long) n.outputStart()); return buf; }
        }
    }
    return "";
}

bool finite (const std::vector<float>& y)
{
    return std::all_of (y.begin(), y.end(), [] (float v) { return std::isfinite (v) && std::abs (v) < 4.0f; });
}
} // namespace

// ======================================================================================
// TimeMap
// ======================================================================================

TEST ("qa3t: time map is monotonic and round-trips for legal edits, also with touching notes and notes at the take's ends")
{
    // Notes at 0 and at the end, a touching pair, a closed gap (moved note now touching).
    NoteList l (4);
    l[0].start = 0;    l[0].end = 1000;
    l[1].start = 1500; l[1].end = 2500;
    l[2].start = 2500; l[2].end = 3000;
    l[3].start = 3400; l[3].end = 5000;
    const int64_t length = 5000;
    l[0].outStart = 0; l[0].outEnd = 1500;      // stretched to close the gap: touches note 1
    l[2].outStart = 2500; l[2].outEnd = 3400;   // stretched to touch note 3 (zero gap)
    l[3].outStart = 3400; l[3].outEnd = 5000;
    const TimeMap map (l, length);
    double last = -1;
    for (double u = 0; u <= (double) length; u += 0.5)
    {
        const double s = map.sourceAt (u);
        CHECK_MSG (s >= last - 1e-9, "sourceAt not monotonic at %.1f: %.3f < %.3f", u, s, last);
        CHECK_MSG (s >= 0.0 && s <= (double) length, "sourceAt(%.1f) = %.3f outside the take", u, s);
        last = s;
    }
    last = -1;
    for (double t = 0; t <= (double) length; t += 0.5)
    {
        const double o = map.outputAt (t);
        CHECK_MSG (o >= last - 1e-9, "outputAt not monotonic at %.1f", t);
        last = o;
    }
    // Inside notes the map is invertible.
    for (const auto& n : l)
        for (double f : { 0.1, 0.5, 0.9 })
        {
            const double u = (double) n.outputStart() + f * (double) (n.outputEnd() - n.outputStart());
            CHECK_MSG (std::abs (map.outputAt (map.sourceAt (u)) - u) < 1e-6, "no round trip at %.1f", u);
        }
}

TEST ("qa3t: time map survives malformed (unsorted, overlapping, out-of-take) output times")
{
    std::mt19937 rng (11);
    for (int round = 0; round < 300; ++round)
    {
        const int64_t length = 10000;
        NoteList l ((size_t) (1 + rng() % 5));
        for (auto& n : l)
        {
            n.start = (int64_t) (rng() % 9000);
            n.end = n.start + 1 + (int64_t) (rng() % 2000);
            if (rng() % 3)
            {
                n.outStart = (int64_t) (rng() % 14000) - 2000;
                n.outEnd = n.outStart + (int64_t) (rng() % 3000) - 500;
            }
        }
        const TimeMap map (l, length);
        double last = -1e18, lastOut = -1e18;
        for (double u = -100; u <= (double) length + 100; u += 7)
        {
            const double s = map.sourceAt (u), o = map.outputAt (u);
            CHECK (std::isfinite (s) && std::isfinite (o) && std::isfinite (map.stretchAt (u)));
            CHECK_MSG (s >= last - 1e-6 && o >= lastOut - 1e-6, "round %d: map not monotonic at %.0f", round, u);
            last = s; lastOut = o;
        }
    }
}

// ======================================================================================
// moveTime / resizeTime / split limits
// ======================================================================================

namespace
{
NoteList spaced (std::initializer_list<std::pair<int64_t, int64_t>> spans)
{
    NoteList l;
    uint32_t id = 1;
    for (auto [s, e] : spans) { Note n; n.id = id++; n.start = s; n.end = e; l.push_back (n); }
    return l;
}
}

TEST ("qa3t: multi-selection with an unselected note in between, touching both: it is squeezed, not pulled")
{
    // A(sel) B C(sel) all touching; 2000 free after C.
    auto l = spaced ({ { 1000, 3000 }, { 3000, 5000 }, { 5000, 7000 } });
    const int64_t length = 9000;
    const auto got = NoteOps::moveTime (l, { 1, 3 }, 1500, length, minLen);
    CHECK_MSG (invariants (l, length).empty(), "%s", invariants (l, length).c_str());
    CHECK_MSG (got == 5000 - minLen - 3000 && l[1].outputEnd() == 5000, "moved %lld; B %lld-%lld", (long long) got, (long long) l[1].outputStart(), (long long) l[1].outputEnd());
    for (int64_t d : { -5000, -300, 300, 5000 })
    {
        auto m = spaced ({ { 1000, 3000 }, { 3000, 5000 }, { 5000, 7000 } });
        NoteOps::moveTime (m, { 1, 3 }, d, length, minLen);
        CHECK_MSG (invariants (m, length).empty(), "delta %lld: %s", (long long) d, invariants (m, length).c_str());
    }
}

TEST ("qa3t: pushed, never pulled: closing a gap, squeezing, then moving apart again")
{
    auto l = spaced ({ { 1000, 2000 }, { 3000, 4000 } });
    const int64_t length = 6000;
    CHECK (NoteOps::moveTime (l, { 1 }, 1000, length, minLen) == 1000); // closes the gap: touching
    CHECK (l[0].outputEnd() == l[1].outputStart() && ! l[1].isRetimed());
    CHECK (NoteOps::moveTime (l, { 1 }, 5000, length, minLen) == 1000 - minLen); // squeezes note 2 to minLength
    CHECK (l[1].outputEnd() - l[1].outputStart() == minLen && l[1].outputEnd() == 4000);
    CHECK (NoteOps::moveTime (l, { 1 }, -2000, length, minLen) == -2000);       // back: note 2 stays squeezed
    CHECK (l[1].outputStart() == 4000 - minLen && l[0].outputEnd() < l[1].outputStart());
    // A new drag of note 2 to the right opens a gap; note 1 is unchanged.
    const auto before = l[0];
    NoteOps::moveTime (l, { 2 }, 500, length, minLen);
    CHECK (l[0] == before);
}

TEST ("qa3t: splitting a squeezed note: refused when a half would sound < minimum, else both halves >= minimum")
{
    PitchTrack track;
    track.sampleRate = sr;
    track.frames.assign (2000, PitchFrame { 200.0, 1.0f, 0.1f });
    const int64_t length = at (4.0);
    // Squeezed to exactly 20 ms: no split can give two 20 ms halves, so every split is refused.
    auto l = spaced ({ { at (0.5), at (2.5) } }); // 2 s note
    CHECK (NoteOps::resizeTime (l, 1, true, at (0.5) + minLen, length, minLen));
    const auto squeezed = l;
    for (double p : { 0.1, 1.0, 1.9 })
        CHECK_MSG (! NoteOps::split (l, track, 1, at (0.5) + at (p)) && l == squeezed, "split at %.1f s of a 20 ms note accepted", p);

    // Squeezed to 100 ms (20x): splits near the source edges refused, the middle accepted.
    std::mt19937 rng (4);
    int accepted = 0, refused = 0;
    for (int k = 0; k < 400; ++k)
    {
        auto m = spaced ({ { at (0.5), at (2.5) }, { at (2.6), at (3.0) } });
        NoteOps::resizeTime (m, 1, true, at (0.6), length, minLen);
        const auto before = m;
        const auto pos = at (0.5) + at (0.02) + (int64_t) (rng() % (uint64_t) at (1.96));
        if (NoteOps::split (m, track, 1, pos)) ++accepted; else { ++refused; CHECK (m == before); }
        CHECK_MSG (invariants (m, length).empty(), "split at %lld: %s", (long long) pos, invariants (m, length).c_str());
        // Moves never go the opposite way to the request.
        for (int64_t d : { (int64_t) -10, (int64_t) 10, -at (1.0), at (1.0) })
            for (size_t i = 0; i < m.size(); ++i)
            {
                auto q = m;
                const auto got = NoteOps::moveTime (q, { q[i].id }, d, length, minLen);
                CHECK_MSG (got == 0 || (got > 0) == (d > 0), "asked %+lld, moved %+lld", (long long) d, (long long) got);
                CHECK (invariants (q, length).empty());
            }
    }
    std::printf ("    100 ms note from 2 s: %d splits accepted, %d refused\n", accepted, refused);
    CHECK (accepted > 0 && refused > 0);
}

TEST ("qa3t: splitting a note that was moved and moved back (explicit, unchanged output times)")
{
    PitchTrack track;
    track.sampleRate = sr;
    track.frames.assign (2000, PitchFrame { 200.0, 1.0f, 0.1f });
    const int64_t length = at (4.0);
    auto l = spaced ({ { at (0.5), at (1.5) }, { at (2.0), at (2.5) } });
    CHECK (NoteOps::moveTime (l, { 1 }, at (0.2), length, minLen) == at (0.2));
    CHECK (NoteOps::moveTime (l, { 1 }, -at (0.2), length, minLen) == -at (0.2));
    CHECK (! l[0].isRetimed());
    CHECK (NoteOps::split (l, track, 1, at (1.0)));
    CHECK_MSG (invariants (l, length).empty(), "%s (left out %lld-%lld, right out %lld-%lld)", invariants (l, length).c_str(),
               (long long) l[0].outputStart(), (long long) l[0].outputEnd(), (long long) l[1].outputStart(), (long long) l[1].outputEnd());
    CHECK (! l[0].isRetimed() && ! l[1].isRetimed());
    // Same after a stretch and un-stretch of the edge.
    auto m = spaced ({ { at (0.5), at (1.5) } });
    CHECK (NoteOps::resizeTime (m, 1, true, at (1.7), length, minLen));
    CHECK (NoteOps::resizeTime (m, 1, true, at (1.5), length, minLen));
    CHECK (NoteOps::split (m, track, 1, at (1.0)));
    CHECK_MSG (invariants (m, length).empty(), "after stretch back: %s", invariants (m, length).c_str());
}

TEST ("qa3t: resizeTime and moveTime never break invariants on random layouts")
{
    std::mt19937 rng (21);
    int bad = 0;
    std::string first;
    for (int round = 0; round < 3000; ++round)
    {
        const int64_t length = 20000;
        NoteList l;
        int64_t pos = (int64_t) (rng() % 3) * 500; // sometimes at 0
        uint32_t id = 1;
        while (pos < length - minLen * 2)
        {
            Note n; n.id = id++; n.start = pos; n.end = std::min (length, pos + minLen + (int64_t) (rng() % 4000));
            l.push_back (n);
            pos = n.end + (rng() % 2 ? 0 : (int64_t) (rng() % 2000)); // touching or gap
        }
        for (int op = 0; op < 8; ++op)
        {
            const auto i = rng() % l.size();
            if (rng() % 2)
            {
                std::vector<uint32_t> ids { l[i].id };
                if (rng() % 2) ids.push_back (l[rng() % l.size()].id);
                NoteOps::moveTime (l, ids, (int64_t) (rng() % 8000) - 4000, length, minLen);
            }
            else
                NoteOps::resizeTime (l, l[i].id, rng() % 2, (int64_t) (rng() % (length + 4000)) - 2000, length, minLen);
            const auto msg = invariants (l, length);
            if (! msg.empty() && bad++ == 0) first = "round " + std::to_string (round) + ": " + msg;
            if (! msg.empty()) break;
        }
    }
    CHECK_MSG (bad == 0, "%d layouts broke; first: %s", bad, first.c_str());
}

// ======================================================================================
// Rendering
// ======================================================================================

TEST ("qa3t: random move/resize/split/merge/mute/shift/undo/redo: invariants, incremental == full, length kept")
{
    Fixture f (phrase());
    CHECK_MSG (f.a.notes.size() >= 3, "%zu notes", f.a.notes.size());
    if (f.a.notes.size() < 3) return;
    std::printf ("    phrase notes:");
    for (const auto& n : f.a.notes) std::printf (" %.3f-%.3f", (double) n.start / sr, (double) n.end / sr);
    std::printf ("\n");

    int splitViolations = 0, otherViolations = 0;
    double worstSnr = 1e9;
    std::string firstOther;
    for (unsigned seed = 1; seed <= 6; ++seed)
    {
        std::mt19937 rng (seed);
        auto notes = f.a.notes;
        auto audio = f.renderOf (notes);
        EditHistory history;
        for (int step = 0; step < 30; ++step)
        {
            const auto before = notes;
            auto l = notes;
            const auto pick = [&] { return l[rng() % l.size()].id; };
            const int op = (int) (rng() % 9);
            const char* names[] = { "move", "move2", "resizeEnd", "resizeStart", "split", "merge", "mute", "shift", "undo/redo" };
            bool changed = false;
            switch (op)
            {
                case 0: changed = NoteOps::moveTime (l, { pick() }, at (((double) (rng() % 400) - 200.0) / 1000.0), f.n, minLen) != 0; break;
                case 1: changed = NoteOps::moveTime (l, { pick(), pick() }, at (((double) (rng() % 400) - 200.0) / 1000.0), f.n, minLen) != 0; break;
                case 2: case 3:
                {
                    const auto id = pick();
                    const auto* n = NoteOps::find (l, id);
                    const auto edge = op == 2 ? n->outputEnd() : n->outputStart();
                    changed = NoteOps::resizeTime (l, id, op == 2, edge + at (((double) (rng() % 600) - 300.0) / 1000.0), f.n, minLen);
                    break;
                }
                case 4:
                {
                    auto& n = l[rng() % l.size()];
                    changed = NoteOps::split (l, f.a.track, n.id, n.start + (int64_t) (rng() % (uint64_t) std::max<int64_t> (1, n.end - n.start)));
                    break;
                }
                case 5:
                {
                    if (l.size() < 2) break;
                    const auto i = rng() % (l.size() - 1);
                    changed = NoteOps::merge (l, f.a.track, { l[i].id, l[i + 1].id });
                    break;
                }
                case 6: { auto& n = l[rng() % l.size()]; n.muted = ! n.muted; changed = true; break; }
                case 7: { auto& n = l[rng() % l.size()]; n.pitchShift = (double) (rng() % 9) - 4.0; changed = true; break; }
                case 8:
                    if (rng() % 3 && history.canUndo()) changed = history.undo (l);
                    else if (history.canRedo()) changed = history.redo (l);
                    break;
            }
            if (! changed || l == notes) continue;
            if (op != 8) history.push (notes);
            notes = l;

            const auto msg = invariants (notes, f.n);
            if (! msg.empty() && std::getenv ("QA_DUMP"))
            {
                std::printf ("    seed %u step %d %s -> %s\n", seed, step, names[op], msg.c_str());
                for (const NoteList* list : { &before, (const NoteList*) &notes })
                {
                    std::printf ("      ");
                    for (const auto& k : *list) std::printf ("[#%u src %lld-%lld out %lld-%lld%s] ", k.id, (long long) k.start, (long long) k.end, (long long) k.outputStart(), (long long) k.outputEnd(), k.isRetimed() ? " R" : "");
                    std::printf ("\n");
                }
            }
            if (! msg.empty())
            {
                if (msg.find ("output length") != std::string::npos) ++splitViolations;
                else if (otherViolations++ == 0) firstOther = std::string ("seed ") + std::to_string (seed) + " " + names[op] + ": " + msg;
            }

            const auto range = renderChanges (f.x.data(), f.n, f.a.track, f.a.marks, before, notes, audio);
            const auto full = f.renderOf (notes);
            CHECK (full.size() == f.x.size() && audio.size() == f.x.size());
            const double snr = signals::snrDb (full, audio);
            worstSnr = std::min (worstSnr, snr);
            int64_t lo = -1, hi = -1;
            for (int64_t i = 0; i < f.n; ++i)
                if (std::abs (full[(size_t) i] - audio[(size_t) i]) > 1e-5f) { if (lo < 0) lo = i; hi = i; }
            CHECK_MSG (snr > 100.0, "seed %u step %d (%s): incremental vs full %.1f dB; rendered %.4f-%.4f s, differs %.4f-%.4f s",
                       seed, step, names[op], snr, range.start / sr, range.end / sr, lo / sr, hi / sr);
            CHECK (finite (full));
            audio = full; // keep later steps independent of an earlier mismatch
        }
    }
    std::printf ("    worst incremental-vs-full SNR %.1f dB; output-length violations %d; other violations %d\n", worstSnr, splitViolations, otherViolations);
    CHECK_MSG (otherViolations == 0, "%d invariant violations; first: %s", otherViolations, firstOther.c_str());
}

TEST ("qa3t: incremental == full for a mute next to a nearly closed gap")
{
    Fixture f (phrase());
    if (f.a.notes.size() < 4) { CHECK (false); return; }
    for (int64_t left : { (int64_t) 0, (int64_t) 1, (int64_t) 30, (int64_t) 300 })
    {
        auto notes = f.a.notes;
        // Close the gap after note 0 to `left` samples.
        const auto gap = notes[1].outputStart() - notes[0].outputEnd();
        NoteOps::moveTime (notes, { notes[0].id }, gap - left, f.n, minLen);
        auto audio = f.renderOf (notes);
        for (int which : { 0, 1 })
        {
            auto after = notes;
            after[(size_t) which].muted = true;
            const auto range = renderChanges (f.x.data(), f.n, f.a.track, f.a.marks, notes, after, audio);
            const auto full = f.renderOf (after);
            const double snr = signals::snrDb (full, audio);
            int64_t lo = -1, hi = -1;
            for (int64_t i = 0; i < f.n; ++i)
                if (std::abs (full[(size_t) i] - audio[(size_t) i]) > 1e-5f) { if (lo < 0) lo = i; hi = i; }
            if (snr <= 100.0)
                std::printf ("    gap %lld mute %d: rendered %.4f-%.4f s, differs %.4f-%.4f s; note %.4f-%.4f out (src %.4f-%.4f)\n", (long long) left, which,
                             range.start / sr, range.end / sr, lo / sr, hi / sr, after[(size_t) which].outputStart() / sr, after[(size_t) which].outputEnd() / sr,
                             after[(size_t) which].start / sr, after[(size_t) which].end / sr);
            CHECK_MSG (snr > 100.0, "gap %lld, mute note %d: incremental vs full %.1f dB", (long long) left, which, snr);
            audio = f.renderOf (notes);
        }
    }
}

TEST ("qa3t: moving and stretching back restores the unedited render exactly")
{
    Fixture f (phrase());
    if (f.a.notes.size() < 4) { CHECK (false); return; }
    const auto original = f.a.notes;
    const auto unedited = f.renderOf (original);
    auto l = original;
    const auto id1 = l[0].id, id2 = l[1].id, id3 = l[2].id;
    const auto d1 = NoteOps::moveTime (l, { id1 }, at (0.07), f.n, minLen);
    const auto d2 = NoteOps::moveTime (l, { id2, id3 }, at (-0.05), f.n, minLen);
    const auto end3 = NoteOps::find (l, id3)->outputEnd();
    CHECK (NoteOps::resizeTime (l, id3, true, end3 + at (0.06), f.n, minLen));
    CHECK (f.renderOf (l) != unedited);
    CHECK (NoteOps::resizeTime (l, id3, true, end3, f.n, minLen));
    CHECK (NoteOps::moveTime (l, { id2, id3 }, -d2, f.n, minLen) == -d2);
    CHECK (NoteOps::moveTime (l, { id1 }, -d1, f.n, minLen) == -d1);
    CHECK (l == original);
    CHECK (std::none_of (l.begin(), l.end(), [] (const Note& n) { return n.isRetimed(); }));
    CHECK_MSG (maxDiff (f.renderOf (l), unedited) == 0.0f, "differs by %g", maxDiff (f.renderOf (l), unedited));

    // Legato pair (touching in source): move the second note and back.
    auto m = original;
    const auto g = NoteOps::moveTime (m, { id3 }, at (0.04), f.n, minLen);
    CHECK (g != 0);
    NoteOps::moveTime (m, { id3 }, -g, f.n, minLen);
    CHECK_MSG (m == original, "legato pair not restored");
    CHECK (maxDiff (f.renderOf (m), unedited) == 0.0f);

    // Incrementally rendered there and back.
    auto audio = unedited;
    auto moved = original;
    NoteOps::moveTime (moved, { id1 }, at (0.05), f.n, minLen);
    renderChanges (f.x.data(), f.n, f.a.track, f.a.marks, original, moved, audio);
    renderChanges (f.x.data(), f.n, f.a.track, f.a.marks, moved, original, audio);
    CHECK_MSG (maxDiff (audio, unedited) == 0.0f, "incremental round trip differs by %g", maxDiff (audio, unedited));
}

namespace
{
/** One 0.4 s note with vibrato at 0.3 s, breath after it, a long hissy rest, a second note at 2.2 s. */
std::vector<float> roomy (double hz, double depth = 40.0)
{
    auto x = signals::voice (sr, 3.0, [hz, depth] (double t)
    {
        if (t >= 0.3 && t < 0.7) return vib (t, hz, depth);
        if (t >= 2.2 && t < 2.6) return vib (t, hz * 1.25, depth);
        return 0.0;
    });
    addBreath (x, 0.75, 0.9, 0.03f, 8);
    addBreath (x, 2.0, 2.15, 0.03f, 9);
    const auto hiss = signals::noise (sr, 3.0, 0.002f, 10);
    for (size_t i = 0; i < x.size(); ++i) x[i] += hiss[i];
    return x;
}
}

TEST ("qa3t: stretch 1.5-3x and compress to 0.5-0.3x keep pitch < 10 ct, level < 1.5 dB, no clicks; the rest exact")
{
    for (auto [hz, depth] : { std::pair { 110.0, 40.0 }, { 110.0, 0.0 }, { 196.0, 40.0 }, { 330.0, 40.0 } })
    {
        Fixture f (roomy (hz, depth));
        std::printf ("    -- %.0f Hz, vibrato +-%.0f ct\n", hz, depth);
        if (f.a.notes.size() != 2) { CHECK_MSG (false, "%.0f Hz: %zu notes", hz, f.a.notes.size()); continue; }
        const auto unedited = f.renderOf (f.a.notes);
        const auto& src = f.a.notes[0];
        const double s0 = (double) src.start / sr, s1 = (double) src.end / sr, len = s1 - s0;
        const double sourceLevel = rmsOver (f.x, s0 + 0.05, s1 - 0.05);
        const double sourceStep = stepOver (f.x, s0 - 0.05, s1 + 0.05);
        for (double factor : { 1.5, 2.0, 3.0, 0.5, 0.3 })
            for (bool endEdge : { true, false })
            {
                auto notes = f.a.notes;
                const auto target = endEdge ? src.start + (int64_t) std::llround ((double) (src.end - src.start) * factor)
                                            : src.end - (int64_t) std::llround ((double) (src.end - src.start) * factor);
                CHECK (NoteOps::resizeTime (notes, src.id, endEdge, target, f.n, minLen));
                const auto& n = notes[0];
                const double o0 = (double) n.outputStart() / sr, o1 = (double) n.outputEnd() / sr;
                if (target >= 0) // a start edge can't go before the take
                    CHECK_MSG (std::abs ((o1 - o0) / len - factor) < 0.01, "%.0f Hz x%.1f: got %.3f", hz, factor, (o1 - o0) / len);
                const double actual = (o1 - o0) / len;
                const auto y = f.renderOf (notes);
                CHECK (y.size() == f.x.size());

                const double margin = std::min (0.05, 0.15 * (o1 - o0));
                const auto [got, voiced] = pitchOver (y, o0 + margin, o1 - margin);
                // Reference: the source over the same stretch of the note (vibrato phase matters).
                const auto [want, wantVoiced] = pitchOver (f.x, s0 + margin / actual, s1 - margin / actual);
                const double err = cents (got, want);
                (void) wantVoiced;
                const double level = 20.0 * std::log10 (rmsOver (y, o0 + margin, o1 - margin) / sourceLevel);
                const double step = stepOver (y, o0 - 0.05, o1 + 0.05);
                std::printf ("    %3.0f Hz x%.2f %-5s: pitch %+5.1f ct, voiced %3.0f%%, level %+4.2f dB, step %.3f (source %.3f)\n",
                             hz, actual, endEdge ? "end" : "start", err, voiced * 100, level, step, sourceStep);
                // Compressed 0.3x, +-40 ct vibrato runs at 18 Hz and the window holds < 0.1 s: the
                // detector's median is then only good to ~20 ct (flat notes stay < 2 ct).
                const double tolerance = depth > 0.0 && factor < 0.4 ? 20.0 : 10.0;
                CHECK_MSG (std::abs (err) < tolerance && voiced > 0.85, "%.0f Hz x%.1f: %+.1f ct, %.0f%% voiced", hz, factor, err, voiced * 100);
                CHECK_MSG (std::abs (level) < 1.5, "%.0f Hz x%.1f: level %+.2f dB", hz, factor, level);
                CHECK_MSG (step < 1.5 * sourceStep, "%.0f Hz x%.1f %s: step %.3f vs source %.3f", hz, factor, endEdge ? "end" : "start", step, sourceStep);
                // The second note (and everything after the following gap) is untouched.
                const auto from = (size_t) (f.a.notes[1].start + at (0.01));
                CHECK_MSG (maxDiff (y, unedited, from) == 0.0f, "%.0f Hz x%.1f: rest of the take differs by %g", hz, factor, maxDiff (y, unedited, from));
            }
    }
}

TEST ("qa3t: a note sung from the very first sample, moved later, does not leave a drone before it")
{
    // Voiced from sample 0 (a take trimmed tight at the onset), then a rest.
    auto x = signals::voice (sr, 1.5, [] (double t) { return t < 0.5 ? vib (t, 220.0) : 0.0; });
    const auto hiss = signals::noise (sr, 1.5, 0.002f, 12);
    for (size_t i = 0; i < x.size(); ++i) x[i] += hiss[i];
    Fixture f (x);
    if (f.a.notes.empty()) { CHECK (false); return; }
    auto notes = f.a.notes;
    std::printf ("    first note %.3f-%.3f s\n", (double) notes[0].start / sr, (double) notes[0].end / sr);
    CHECK (NoteOps::moveTime (notes, { notes[0].id }, at (0.3), f.n, minLen) == at (0.3));
    const auto y = f.renderOf (notes);
    const double before = rmsOver (y, 0.0, 0.25), note = rmsOver (y, 0.4, 0.7);
    const auto [hz, voiced] = pitchOver (y, 0.0, 0.25);
    std::printf ("    0-0.25 s: rms %.4f (note %.4f), voiced %.0f%% at %.0f Hz\n", before, note, voiced * 100, hz);
    CHECK_MSG (before < 0.1 * note, "0-0.25 s before the moved note: rms %.4f vs note %.4f, %.0f%% voiced at %.0f Hz",
               before, note, voiced * 100, hz);
}

TEST ("qa3t: moving a note away from a touching or close neighbour leaves silence between them")
{
    // Legato pair 0.2-0.6 / 0.6-1.0 s (touching in source), and a pair 1.4-1.8 / 1.83-2.2 s (30 ms breath gap).
    auto x = signals::voice (sr, 2.6, [] (double t)
    {
        if (t >= 0.2 && t < 0.6) return vib (t, 220.0);
        if (t >= 0.6 && t < 1.0) return vib (t, 293.66);
        if (t >= 1.4 && t < 1.8) return vib (t, 196.0);
        if (t >= 1.83 && t < 2.2) return vib (t, 261.63);
        return 0.0;
    });
    addBreath (x, 1.8, 1.83, 0.02f, 13);
    Fixture f (x);
    std::printf ("    notes:");
    for (const auto& n : f.a.notes) std::printf (" %.3f-%.3f", (double) n.start / sr, (double) n.end / sr);
    std::printf ("\n");
    if (f.a.notes.size() != 4) { CHECK (false); return; }
    for (int pair : { 0, 2 })
        for (bool moveLater : { true, false })
        {
            auto notes = f.a.notes;
            const auto& mover = notes[(size_t) (moveLater ? pair + 1 : pair)];
            const auto d = NoteOps::moveTime (notes, { mover.id }, at (moveLater ? 0.15 : -0.15), f.n, minLen);
            CHECK (std::abs (d) == at (0.15));
            CHECK_MSG (invariants (notes, f.n).empty(), "%s", invariants (notes, f.n).c_str());
            const auto& a = notes[(size_t) pair];
            const auto& b = notes[(size_t) pair + 1];
            CHECK_MSG (! (moveLater ? a : b).isRetimed(), "the neighbour was pulled along");
            const auto y = f.renderOf (notes);
            const double g0 = (double) a.outputEnd() / sr, g1 = (double) b.outputStart() / sr, gap = g1 - g0;
            // The middle of the opened gap: silence (the earlier note must not keep sounding).
            const double mid = rmsOver (y, g0 + 0.3 * gap, g1 - 0.3 * gap), note = rmsOver (y, (double) a.outputStart() / sr, g0);
            const auto [hz, voiced] = pitchOver (y, g0 + 0.3 * gap, g1 - 0.3 * gap);
            std::printf ("    pair %d, %s moved %s: gap %.3f-%.3f s, middle %.1f dB re the note (%.0f%% voiced %.0f Hz), step %.3f vs source %.3f\n",
                         pair / 2 + 1, moveLater ? "second" : "first", moveLater ? "later" : "earlier", g0, g1,
                         20.0 * std::log10 (std::max (1e-9, mid) / note), voiced * 100, hz, stepOver (y, g0 - 0.03, g1 + 0.03), stepOver (f.x, 0.1, 2.5));
            CHECK_MSG (mid < 0.01 * note, "pair %d: opened gap not silent (%.1f dB re note)", pair / 2 + 1, 20.0 * std::log10 (std::max (1e-9, mid) / note));
            CHECK_MSG (stepOver (y, g0 - 0.03, g1 + 0.03) < 1.5 * stepOver (f.x, 0.1, 2.5), "pair %d: click at the opened gap", pair / 2 + 1);
            // Incremental from the unedited render agrees.
            auto audio = f.renderOf (f.a.notes);
            renderChanges (f.x.data(), f.n, f.a.track, f.a.marks, f.a.notes, notes, audio);
            CHECK (signals::snrDb (y, audio) > 100.0);
        }
}

TEST ("qa3t: a note running to the take's end, moved earlier; and stretched over its tail")
{
    auto x = signals::voice (sr, 1.5, [] (double t) { return t > 0.8 ? vib (t, 196.0) : 0.0; });
    Fixture f (x);
    if (f.a.notes.empty()) { CHECK (false); return; }
    auto notes = f.a.notes;
    const auto& last = notes.back();
    std::printf ("    last note %.3f-%.3f s of %.3f\n", (double) last.start / sr, (double) last.end / sr, (double) f.n / sr);
    CHECK (NoteOps::moveTime (notes, { last.id }, at (-0.3), f.n, minLen) != 0);
    const auto y = f.renderOf (notes);
    CHECK (y.size() == f.x.size() && finite (y));
    const auto [hz, voiced] = pitchOver (y, (double) notes.back().outputStart() / sr + 0.05, (double) notes.back().outputEnd() / sr - 0.05);
    CHECK_MSG (std::abs (cents (hz, 196.0)) < 10.0, "%.1f Hz", hz);
    CHECK_MSG (stepOver (y, 0.4, 1.5) < 1.5 * stepOver (x, 0.7, 1.5), "step %.3f vs %.3f", stepOver (y, 0.4, 1.5), stepOver (x, 0.7, 1.5));
}

TEST ("qa3t: closing a gap completely between two notes does not click")
{
    Fixture f (phrase());
    if (f.a.notes.size() < 4) { CHECK (false); return; }
    const double sourceStep = stepOver (f.x, 0.05, 2.45);
    for (int which : { 0, 2 })
    {
        auto notes = f.a.notes;
        // Move note `which` later until it touches the next one, then compress that one a bit.
        NoteOps::moveTime (notes, { notes[(size_t) which].id }, at (0.5), f.n, minLen);
        const auto y = f.renderOf (notes);
        const double joint = (double) notes[(size_t) which].outputEnd() / sr;
        const double step = stepOver (y, joint - 0.03, joint + 0.03);
        std::printf ("    note %d moved +%.3f s, joint at %.3f s: step %.3f (source max %.3f)\n", which,
                     (double) (notes[(size_t) which].outputStart() - f.a.notes[(size_t) which].start) / sr, joint, step, sourceStep);
        CHECK_MSG (step < 1.5 * sourceStep, "note %d: step %.3f at the closed gap vs source %.3f", which, step, sourceStep);
    }
}

// ======================================================================================
// Real vocals (optional): CANTOR_QA_VOCALS="a.wav;b.wav" - read only, nothing is written.
// ======================================================================================

TEST ("qa3t real: stretch 2x / compress 0.5x every clear note: frame pitch vs mapped source, level, clicks")
{
    const auto list = juce::SystemStats::getEnvironmentVariable ("CANTOR_QA_VOCALS", {});
    if (list.isEmpty()) { std::printf ("    (set CANTOR_QA_VOCALS to run)\n"); return; }
    juce::AudioFormatManager formats;
    formats.registerBasicFormats();
    for (const auto& path : juce::StringArray::fromTokens (list, ";", ""))
    {
        std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (juce::File (path)));
        if (reader == nullptr) { CHECK_MSG (false, "cannot read %s", path.toRawUTF8()); continue; }
        const auto len = (int) std::min<juce::int64> (reader->lengthInSamples, (juce::int64) (40.0 * reader->sampleRate));
        juce::AudioBuffer<float> buf ((int) reader->numChannels, len);
        reader->read (&buf, 0, len, 0, true, true);
        std::vector<float> x ((size_t) len, 0.0f);
        for (int ch = 0; ch < buf.getNumChannels(); ++ch)
            juce::FloatVectorOperations::addWithMultiply (x.data(), buf.getReadPointer (ch), 1.0f / (float) buf.getNumChannels(), len);
        const double rate = reader->sampleRate;
        const auto n = (int64_t) x.size();
        const auto a = analyse (x.data(), n, rate);
        const auto unedited = render (x.data(), n, a.track, a.marks, a.notes);
        const auto ml = (int64_t) (0.02 * rate);
        std::vector<double> errs, levels;
        double worstStep = 0.0;
        int edits = 0;
        for (double factor : { 2.0, 0.5 })
            for (size_t i = 0; i < a.notes.size(); ++i)
            {
                const auto& src = a.notes[i];
                if ((double) (src.end - src.start) / rate < 0.2) continue;
                auto notes = a.notes;
                const auto want = src.start + (int64_t) ((double) (src.end - src.start) * factor);
                if (! NoteOps::resizeTime (notes, src.id, true, want, n, ml)) continue;
                const auto& e = notes[i];
                const double actual = (double) (e.outputEnd() - e.outputStart()) / (double) (src.end - src.start);
                if (std::abs (actual - factor) > 0.05) continue; // limited by a neighbour
                ++edits;
                const auto y = render (x.data(), n, a.track, a.marks, notes);
                const TimeMap map (notes, n);
                PitchDetector::Params wide; wide.minHz = 40.0; wide.maxHz = 2300.0;
                const auto t = PitchDetector (wide).analyse (y.data(), n, rate);
                // Per frame inside the note (10 % margins): output f0 vs source f0 at the mapped time.
                for (size_t k = 0; k < t.frames.size(); ++k)
                {
                    const auto u = t.frameToSample (k);
                    const auto lo = e.outputStart() + (e.outputEnd() - e.outputStart()) / 10, hi = e.outputEnd() - (e.outputEnd() - e.outputStart()) / 10;
                    if (u < lo || u >= hi || ! t.isVoiced (k)) continue;
                    const auto sf = (size_t) std::clamp<int64_t> ((int64_t) std::llround (map.sourceAt ((double) u) / a.track.hop), 0, (int64_t) a.track.frames.size() - 1);
                    if (! a.track.isVoiced (sf)) continue;
                    errs.push_back (std::abs (1200.0 * std::log2 (t.frames[k].f0 / a.track.frames[sf].f0)));
                }
                const auto mid0 = e.outputStart() + (e.outputEnd() - e.outputStart()) / 10, mid1 = e.outputEnd() - (e.outputEnd() - e.outputStart()) / 10;
                const auto smid0 = src.start + (src.end - src.start) / 10, smid1 = src.end - (src.end - src.start) / 10;
                levels.push_back (20.0 * std::log10 (signals::rms (y, (size_t) mid0, (size_t) mid1) / signals::rms (unedited, (size_t) smid0, (size_t) smid1)));
                const auto c0 = (size_t) std::max<int64_t> (1, e.outputStart() - (int64_t) (0.05 * rate)), c1 = (size_t) std::min<int64_t> (n, e.outputEnd() + (int64_t) (0.05 * rate));
                const auto s0 = (size_t) std::max<int64_t> (1, src.start - (int64_t) (0.05 * rate)), s1 = (size_t) std::min<int64_t> (n, src.end + (int64_t) (0.05 * rate));
                worstStep = std::max (worstStep, (double) signals::maxStep (y, c0, c1) / std::max (1e-6f, signals::maxStep (unedited, s0, s1)));
            }
        if (errs.empty()) { std::printf ("    %s: no edits\n", juce::File (path).getFileName().toRawUTF8()); continue; }
        std::sort (errs.begin(), errs.end());
        std::sort (levels.begin(), levels.end(), [] (double p, double q) { return std::abs (p) < std::abs (q); });
        const double med = errs[errs.size() / 2], p90 = errs[errs.size() * 9 / 10];
        std::printf ("    %-40.40s %2d edits, %5zu frames: |err| median %.1f ct, p90 %.1f ct; worst level %+.2f dB; worst step ratio %.2f\n",
                     juce::File (path).getFileName().toRawUTF8(), edits, errs.size(), med, p90, levels.back(), worstStep);
        CHECK_MSG (med < 10.0, "%s: median frame pitch error %.1f ct", path.toRawUTF8(), med);
    }
}

TEST ("qa3t real: moving a note 0.5 s next to a short gap leaves silence there, not a drone")
{
    const auto list = juce::SystemStats::getEnvironmentVariable ("CANTOR_QA_VOCALS", {});
    if (list.isEmpty()) { std::printf ("    (set CANTOR_QA_VOCALS to run)\n"); return; }
    juce::AudioFormatManager formats;
    formats.registerBasicFormats();
    for (const auto& path : juce::StringArray::fromTokens (list, ";", ""))
    {
        std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (juce::File (path)));
        if (reader == nullptr) continue;
        const auto len = (int) std::min<juce::int64> (reader->lengthInSamples, (juce::int64) (40.0 * reader->sampleRate));
        juce::AudioBuffer<float> buf ((int) reader->numChannels, len);
        reader->read (&buf, 0, len, 0, true, true);
        std::vector<float> x ((size_t) len, 0.0f);
        for (int ch = 0; ch < buf.getNumChannels(); ++ch)
            juce::FloatVectorOperations::addWithMultiply (x.data(), buf.getReadPointer (ch), 1.0f / (float) buf.getNumChannels(), len);
        const double rate = reader->sampleRate;
        const auto n = (int64_t) x.size();
        const auto a = analyse (x.data(), n, rate);
        const auto unedited = render (x.data(), n, a.track, a.marks, a.notes);
        int moves = 0, loud = 0;
        double worstStep = 0.0;
        for (size_t i = 0; i + 1 < a.notes.size(); ++i)
            for (double sec : { -0.5, 0.5 })
            {
                auto notes = a.notes;
                const auto d = NoteOps::moveTime (notes, { notes[i].id }, (int64_t) (sec * rate), n, (int64_t) (0.02 * rate));
                if (std::abs ((double) d / rate) < 0.3) continue;
                const auto& e = notes[i];
                const int64_t g0 = d < 0 ? e.outputEnd() : (i > 0 ? notes[i - 1].outputEnd() : 0);
                const int64_t g1 = d < 0 ? notes[i + 1].outputStart() : e.outputStart();
                const int64_t s0 = d < 0 ? a.notes[i].end : (i > 0 ? a.notes[i - 1].end : 0);
                const int64_t s1 = d < 0 ? a.notes[i + 1].start : a.notes[i].start;
                if (s1 - s0 > (int64_t) (0.15 * rate)) continue; // short gaps that grew a lot
                ++moves;
                const auto y = render (x.data(), n, a.track, a.marks, notes);
                const auto m0 = (size_t) (g0 + (g1 - g0) * 3 / 10), m1 = (size_t) (g1 - (g1 - g0) * 3 / 10);
                const double rel = signals::rms (y, m0, m1) / std::max (1e-9, signals::rms (y, (size_t) e.outputStart(), (size_t) e.outputEnd()));
                if (rel > 0.03 && loud++ < 3)
                    std::printf ("      note %zu moved %+.2f s: middle of the opened gap at %+.1f dB re the note\n", i + 1, (double) d / rate, 20 * std::log10 (rel));
                const auto c0 = (size_t) std::max<int64_t> (1, g0 - (int64_t) (0.03 * rate)), c1 = (size_t) std::min<int64_t> (n, g1 + (int64_t) (0.03 * rate));
                const auto r0 = (size_t) std::max<int64_t> (1, s0 - (int64_t) (0.03 * rate)), r1 = (size_t) std::min<int64_t> (n, s1 + (int64_t) (0.03 * rate));
                worstStep = std::max (worstStep, (double) signals::maxStep (y, c0, c1) / std::max (1e-4f, signals::maxStep (unedited, r0, r1)));
            }
        std::printf ("    %-40.40s %d moves of 0.5 s next to a short gap: %d not silent; worst step ratio at the gap %.2f\n",
                     juce::File (path).getFileName().toRawUTF8(), moves, loud, worstStep);
        CHECK_MSG (loud == 0, "%s: %d of %d opened gaps not silent", juce::File (path).getFileName().toRawUTF8(), loud, moves);
        CHECK_MSG (worstStep < 1.5, "%s: step at an opened gap %.2fx the unedited one", juce::File (path).getFileName().toRawUTF8(), worstStep);
    }
}

// ======================================================================================
// Plugin level
// ======================================================================================

namespace
{
using juce::ModifierKeys;
void pump (int ms) { juce::MessageManager::getInstance()->runDispatchLoopUntil (ms); }

struct FakeHead : juce::AudioPlayHead
{
    bool playing = false;
    juce::int64 pos = 0;
    juce::Optional<PositionInfo> getPosition() const override
    {
        PositionInfo info;
        info.setIsPlaying (playing);
        info.setTimeInSamples (pos);
        return info;
    }
};

std::vector<float> playback (CantorAudioProcessor& p, FakeHead& head, juce::int64 t0, juce::int64 len)
{
    std::vector<float> out ((size_t) len);
    juce::MidiBuffer midi;
    for (juce::int64 done = 0; done < len;)
    {
        const int n = (int) std::min<juce::int64> (512, len - done);
        juce::AudioBuffer<float> buf (p.getTotalNumOutputChannels(), n);
        buf.clear();
        head.playing = true;
        head.pos = t0 + done;
        p.processBlock (buf, midi);
        std::copy (buf.getReadPointer (0), buf.getReadPointer (0) + n, out.begin() + done);
        done += n;
    }
    return out;
}

/** What is heard must be the render of the notes that are shown. */
bool heardMatchesShown (CantorAudioProcessor& p, FakeHead& head, float* diff = nullptr)
{
    pump (300);
    for (int i = 0, idle = 0; i < 500 && idle < 10; ++i)
    {
        idle = p.getStatus().endsWith (" notes") ? idle + 1 : 0;
        pump (20);
    }
    const auto* t = p.getTake();
    if (t == nullptr) return false;
    const auto expected = render (t->audio.data(), (int64_t) t->audio.size(), t->analysis.track, t->analysis.marks, p.getNotes());
    float d = 1.0f;
    for (int waited = 0; waited < 15000 && d >= 1e-6f; waited += 30)
    {
        pump (30);
        // The first and last 5 ms blend with the input.
        const auto edge = (ptrdiff_t) (0.005 * t->sampleRate) + 1;
        const auto heard = playback (p, head, t->timelineStart, (juce::int64) expected.size());
        d = maxDiff (std::vector<float> (heard.begin() + edge, heard.end() - edge), std::vector<float> (expected.begin() + edge, expected.end() - edge));
    }
    if (diff) *diff = d;
    return d < 1e-6f;
}

std::vector<juce::File> created;

struct Rig
{
    CantorAudioProcessor p;
    FakeHead head;
    std::unique_ptr<juce::AudioProcessorEditor> editor;
    NoteEditor* roll = nullptr;
    juce::File file;

    Rig()
    {
        p.prepareToPlay (44100.0, 512);
        p.setPlayHead (&head);
        const auto x = signals::voice (44100.0, 2.4, [] (double t)
        {
            const double f[] = { 220.0, 261.63, 196.0, 246.94 };
            const int i = (int) (t / 0.6);
            return t - i * 0.6 < 0.5 ? f[std::min (i, 3)] * std::exp2 (0.2 / 12.0 * std::sin (2 * M_PI * 5.5 * t)) : 0.0;
        });
        file = juce::File::createTempFile (".wav");
        {
            juce::WavAudioFormat format;
            std::unique_ptr<juce::AudioFormatWriter> w (format.createWriterFor (new juce::FileOutputStream (file), 44100.0, 1, 24, {}, 0));
            const float* ch[] = { x.data() };
            w->writeFromFloatArrays (ch, 1, (int) x.size());
        }
        p.loadAudioFile (file);
        for (int waited = 0; waited < 15000 && p.getTake() == nullptr; waited += 20) pump (20);
        if (p.getTake() != nullptr) created.push_back (p.getTake()->file);
        editor.reset (p.createEditor());
        editor->setSize (1200, 600);
        editor->setVisible (true);
        for (auto* c : editor->getChildren())
            if (auto* r = dynamic_cast<NoteEditor*> (c)) roll = r;
        pump (60);
    }
    ~Rig() { editor.reset(); file.deleteFile(); }

    juce::MouseEvent event (juce::Component* c, juce::Point<float> pos, juce::Point<float> downAt, ModifierKeys mods, int clicks, bool dragged)
    {
        const auto local = c->getLocalPoint (editor.get(), pos), localDown = c->getLocalPoint (editor.get(), downAt);
        const auto now = juce::Time::getCurrentTime();
        return { juce::Desktop::getInstance().getMainMouseSource(), local, mods.withFlags (ModifierKeys::leftButtonModifier), 1.0f,
                 0.0f, 0.0f, 0.0f, 0.0f, c, c, now, localDown, now, clicks, dragged };
    }
    void drag (juce::Point<float> from, juce::Point<float> to, ModifierKeys mods = {}, int steps = 8)
    {
        auto* c = editor->getComponentAt (from);
        c->mouseDown (event (c, from, from, mods, 1, false));
        for (int i = 1; i <= steps; ++i)
            c->mouseDrag (event (c, from + (to - from) * ((float) i / (float) steps), from, mods, 1, true));
        c->mouseUp (event (c, to, from, mods, 1, true));
        pump (60);
    }
    const Note& note (size_t i) { return p.getNotes()[i]; }
    juce::Point<float> body (size_t i, float proportion = 0.5f)
    {
        const auto r = roll->noteBounds (note (i));
        return editor->getLocalPoint (roll, juce::Point<float> (r.getX() + r.getWidth() * proportion, r.getCentreY()));
    }
    juce::Point<float> edge (size_t i, bool end)
    {
        const auto r = roll->noteBounds (note (i));
        return editor->getLocalPoint (roll, juce::Point<float> (end ? r.getRight() - 1.0f : r.getX() + 1.0f, r.getCentreY()));
    }
};

juce::MemoryBlock stateOf (CantorAudioProcessor& p)
{
    juce::MemoryBlock m;
    p.getStateInformation (m);
    return m;
}

bool waitForNotes (CantorAudioProcessor& q, size_t count)
{
    for (int waited = 0; waited < 15000 && (q.getTake() == nullptr || q.getNotes().size() != count); waited += 20) pump (20);
    return q.getTake() != nullptr && q.getNotes().size() == count;
}
} // namespace

TEST ("qa3t plugin: heard == shown during and after timing drags, through undo/redo")
{
    Rig r;
    if (r.p.getNotes().size() != 4 || r.roll == nullptr) { CHECK_MSG (false, "%zu notes", r.p.getNotes().size()); return; }
    const auto original = r.p.getNotes();
    float d = 0;

    // Mid-drag: still holding the mouse after a sideways move.
    {
        const auto from = r.body (1);
        auto* c = r.editor->getComponentAt (from);
        c->mouseDown (r.event (c, from, from, {}, 1, false));
        for (int i = 1; i <= 6; ++i)
            c->mouseDrag (r.event (c, from + juce::Point<float> (3.0f * (float) i, 0.5f), from, {}, 1, true));
        CHECK_MSG (r.note (1).isRetimed(), "sideways drag did not move the note");
        CHECK_MSG (heardMatchesShown (r.p, r.head, &d), "mid-drag: heard differs from shown by %g", d);
        c->mouseUp (r.event (c, from + juce::Point<float> (18.0f, 0.5f), from, {}, 1, true));
        pump (60);
    }
    CHECK_MSG (heardMatchesShown (r.p, r.head, &d), "after move: %g", d);
    const auto moved = r.p.getNotes();

    // Stretch note 2 at its end, compress note 3 from its start.
    r.drag (r.edge (2, true), r.edge (2, true) + juce::Point<float> (25.0f, 0.0f));
    CHECK_MSG (r.note (2).outputEnd() > original[2].end, "not stretched");
    r.drag (r.edge (3, false), r.edge (3, false) + juce::Point<float> (15.0f, 0.0f));
    CHECK_MSG (r.note (3).outputStart() > original[3].start, "not compressed");
    CHECK_MSG (invariants (r.p.getNotes(), (int64_t) r.p.getTake()->audio.size()).empty(), "%s", invariants (r.p.getNotes(), (int64_t) r.p.getTake()->audio.size()).c_str());
    CHECK_MSG (heardMatchesShown (r.p, r.head, &d), "after stretch: %g", d);

    // Undo the three drags: back to the original, heard == shown == identity render.
    CHECK (r.p.undo() && r.p.undo());
    CHECK (r.p.getNotes() == moved);
    CHECK (r.p.undo());
    CHECK (r.p.getNotes() == original);
    CHECK (! r.p.canUndo());
    CHECK_MSG (heardMatchesShown (r.p, r.head, &d), "after undo: %g", d);
    CHECK (r.p.redo() && r.p.redo() && r.p.redo());
    CHECK_MSG (heardMatchesShown (r.p, r.head, &d), "after redo: %g", d);

    // A pitch drag on a moved note then is heard where the note is shown.
    r.drag (r.body (1), r.body (1) + juce::Point<float> (0.0f, -40.0f));
    CHECK (r.note (1).pitchShift != 0.0 && r.note (1).isRetimed());
    CHECK_MSG (heardMatchesShown (r.p, r.head, &d), "pitch on moved note: %g", d);
}

TEST ("qa3t plugin: state round trip and 48 kHz conversion keep timing, history and heard == shown")
{
    Rig r;
    if (r.p.getNotes().size() != 4 || r.roll == nullptr) { CHECK (false); return; }
    const auto original = r.p.getNotes();
    r.drag (r.body (1), r.body (1) + juce::Point<float> (20.0f, 0.0f));
    r.drag (r.edge (2, true), r.edge (2, true) + juce::Point<float> (30.0f, 0.0f));
    const auto edited = r.p.getNotes();
    CHECK (edited[1].isRetimed() && edited[2].isRetimed());

    const auto state = stateOf (r.p);
    CantorAudioProcessor q;
    FakeHead head;
    q.prepareToPlay (44100.0, 512);
    q.setPlayHead (&head);
    q.setStateInformation (state.getData(), (int) state.getSize());
    CHECK (waitForNotes (q, 4));
    for (size_t i = 0; i < std::min (edited.size(), q.getNotes().size()); ++i)
    {
        const auto& g = q.getNotes()[i];
        const auto& e = edited[i];
        CHECK_MSG (g == e, "note %zu differs after reload: id %u/%u src %lld-%lld/%lld-%lld out %lld-%lld/%lld-%lld pitch %.17g/%.17g shift %.17g/%.17g",
                   i, g.id, e.id, (long long) g.start, (long long) g.end, (long long) e.start, (long long) e.end,
                   (long long) g.outputStart(), (long long) g.outputEnd(), (long long) e.outputStart(), (long long) e.outputEnd(),
                   g.originalPitch, e.originalPitch, g.pitchShift, e.pitchShift);
    }
    float d = 0;
    CHECK_MSG (heardMatchesShown (q, head, &d), "reloaded: %g", d);

    // Original processor at 48 kHz: notes, undo history converted.
    r.p.prepareToPlay (48000.0, 512);
    for (int i = 0; i < 750 && r.p.getTake()->sampleRate != 48000.0; ++i) pump (20);
    if (r.p.getTake() != nullptr) created.push_back (r.p.getTake()->file);
    CHECK (r.p.getTake()->sampleRate == 48000.0);
    const double ratio = 48000.0 / 44100.0;
    const auto length = (int64_t) r.p.getTake()->audio.size();
    CHECK_MSG (invariants (r.p.getNotes(), length, false).empty(), "%s", invariants (r.p.getNotes(), length, false).c_str());
    for (size_t i = 0; i < 4; ++i)
    {
        const auto& n = r.note (i);
        CHECK_MSG (std::abs ((double) n.outputStart() - (double) edited[i].outputStart() * ratio) <= 1.0
                       && std::abs ((double) n.outputEnd() - (double) edited[i].outputEnd() * ratio) <= 1.0
                       && n.isRetimed() == edited[i].isRetimed(), "note %zu timing not converted", i);
    }
    CHECK_MSG (heardMatchesShown (r.p, r.head, &d), "48 kHz: %g", d);
    CHECK (r.p.undo() && r.p.undo());
    for (size_t i = 0; i < 4; ++i)
        CHECK_MSG (! r.note (i).isRetimed() && std::abs ((double) r.note (i).start - (double) original[i].start * ratio) <= 1.0, "undo at 48 kHz: note %zu", i);
    CHECK_MSG (heardMatchesShown (r.p, r.head, &d), "48 kHz after undo: %g", d);

    // Reload the 44.1 kHz state into a 48 kHz host.
    CantorAudioProcessor s;
    FakeHead head2;
    s.prepareToPlay (48000.0, 512);
    s.setPlayHead (&head2);
    s.setStateInformation (state.getData(), (int) state.getSize());
    for (int i = 0; i < 750 && (s.getTake() == nullptr || s.getTake()->sampleRate != 48000.0 || s.getNotes().size() != 4); ++i) pump (20);
    if (s.getTake() != nullptr) created.push_back (s.getTake()->file);
    CHECK (s.getTake() != nullptr && s.getTake()->sampleRate == 48000.0 && s.getNotes().size() == 4);
    for (size_t i = 0; i < std::min<size_t> (4, s.getNotes().size()); ++i)
        CHECK_MSG (std::abs ((double) s.getNotes()[i].outputEnd() - (double) edited[i].outputEnd() * ratio) <= 1.0, "state at 48 kHz: note %zu", i);
    CHECK_MSG (heardMatchesShown (s, head2, &d), "state loaded at 48 kHz: %g", d);
}

TEST ("qa3t plugin: hand-edited state with malformed output times loads without crashing and plays what it shows")
{
    Rig r;
    if (r.p.getNotes().size() != 4) { CHECK (false); return; }
    const auto length = (juce::int64) r.p.getTake()->audio.size();
    const auto base = stateOf (r.p);
    struct Case { const char* name; std::function<void (juce::XmlElement&, int)> edit; };
    const Case cases[] = {
        { "outEnd beyond the take", [&] (juce::XmlElement& n, int i) { if (i == 3) { n.setAttribute ("outStart", juce::String (n.getStringAttribute ("start"))); n.setAttribute ("outEnd", juce::String (length * 3)); } } },
        { "negative outStart", [&] (juce::XmlElement& n, int i) { if (i == 0) { n.setAttribute ("outStart", "-50000"); n.setAttribute ("outEnd", n.getStringAttribute ("end")); } } },
        { "overlapping neighbours", [&] (juce::XmlElement& n, int i) { if (i == 1) { n.setAttribute ("outStart", "1000"); n.setAttribute ("outEnd", juce::String (length - 1000)); } } },
        { "out of order", [&] (juce::XmlElement& n, int i) { if (i == 0) { n.setAttribute ("outStart", juce::String (length - 20000)); n.setAttribute ("outEnd", juce::String (length - 100)); } } },
        { "huge values", [&] (juce::XmlElement& n, int i) { if (i == 2) { n.setAttribute ("outStart", "-9000000000000000000"); n.setAttribute ("outEnd", "9000000000000000000"); } } },
        { "zero length", [&] (juce::XmlElement& n, int i) { if (i == 2) { n.setAttribute ("outStart", "50000"); n.setAttribute ("outEnd", "50001"); } } },
    };
    for (const auto& c : cases)
    {
        auto xml = juce::AudioProcessor::getXmlFromBinary (base.getData(), (int) base.getSize());
        if (xml == nullptr) { CHECK (false); return; }
        if (auto* notes = xml->getChildByName ("Notes"))
        {
            int i = 0;
            for (auto* n : notes->getChildIterator()) c.edit (*n, i++);
        }
        juce::MemoryBlock state;
        juce::AudioProcessor::copyXmlToBinary (*xml, state);

        CantorAudioProcessor q;
        FakeHead head;
        q.prepareToPlay (44100.0, 512);
        q.setPlayHead (&head);
        q.setStateInformation (state.getData(), (int) state.getSize());
        const bool loaded = waitForNotes (q, 4);
        CHECK_MSG (loaded, "%s: %zu notes after load", c.name, q.getNotes().size());
        if (! loaded) continue;
        const auto msg = invariants (q.getNotes(), length, false);
        CHECK_MSG (std::none_of (q.getNotes().begin(), q.getNotes().end(), [] (const Note& k) { return k.isRetimed(); }) || std::string (c.name) == "zero length",
                   "%s: damaged timing kept", c.name);
        std::printf ("    %-24s -> %s\n", c.name, msg.empty() ? "sanitised / valid" : msg.c_str());
        CHECK_MSG (msg.empty(), "%s: loaded notes break invariants: %s", c.name, msg.c_str());
        float d = 0;
        CHECK_MSG (heardMatchesShown (q, head, &d), "%s: heard differs from the render of the shown notes (%g)", c.name, d);
        // Render must be finite and audible where notes are shown.
        const auto* t = q.getTake();
        const auto y = render (t->audio.data(), (int64_t) t->audio.size(), t->analysis.track, t->analysis.marks, q.getNotes());
        CHECK_MSG (finite (y) && (juce::int64) y.size() == length, "%s: render not finite", c.name);
        // Editing on top of it must not crash.
        auto l = q.getNotes();
        NoteOps::moveTime (l, { l[1].id }, 2000, length, minLen);
        NoteOps::resizeTime (l, l[2].id, true, l[2].outputEnd() + 3000, length, minLen);
        NoteOps::resizeTime (l, l[0].id, false, -5, length, minLen);
        CHECK (finite (render (t->audio.data(), (int64_t) t->audio.size(), t->analysis.track, t->analysis.marks, l)));
    }
}

TEST ("qa3t plugin: heard == shown after closing a gap by dragging, then muting or shifting a note")
{
    for (int which : { 0, 1 })
        for (bool mute : { true, false })
        {
            Rig r;
            if (r.p.getNotes().size() != 4) { CHECK (false); return; }
            r.drag (r.body (0), r.body (0) + juce::Point<float> (400.0f, 0.0f), {}, 16); // far: closes the gap
            CHECK_MSG (r.note (0).outputEnd() == r.note (1).outputStart(), "gap not closed: %lld vs %lld", (long long) r.note (0).outputEnd(), (long long) r.note (1).outputStart());
            float d = 0;
            CHECK_MSG (heardMatchesShown (r.p, r.head, &d), "after closing the gap: %g", d);
            r.p.applyEdit ([&] (NoteList& l) { if (mute) l[(size_t) which].muted = true; else l[(size_t) which].pitchShift = 2.0; return true; });
            CHECK_MSG (heardMatchesShown (r.p, r.head, &d), "%s note %d after closing the gap: heard differs from shown by %g", mute ? "mute" : "shift", which, d);
        }
}

TEST ("qa3t plugin: a state without originalPitchBits (older version) still loads, pitch from the decimal value")
{
    Rig r;
    if (r.p.getNotes().size() != 4) { CHECK (false); return; }
    r.p.applyEdit ([] (NoteList& l) { l[1].pitchShift = 2.0; return true; });
    const auto shown = r.p.getNotes();
    const auto base = stateOf (r.p);
    auto xml = juce::AudioProcessor::getXmlFromBinary (base.getData(), (int) base.getSize());
    int had = 0;
    if (auto* notes = xml->getChildByName ("Notes"))
        for (auto* n : notes->getChildIterator())
            had += n->hasAttribute ("originalPitchBits"), n->removeAttribute ("originalPitchBits");
    CHECK (had == 4);
    juce::MemoryBlock state;
    juce::AudioProcessor::copyXmlToBinary (*xml, state);
    CantorAudioProcessor q;
    FakeHead head;
    q.prepareToPlay (44100.0, 512);
    q.setPlayHead (&head);
    q.setStateInformation (state.getData(), (int) state.getSize());
    CHECK (waitForNotes (q, 4));
    for (size_t i = 0; i < std::min<size_t> (4, q.getNotes().size()); ++i)
        CHECK_MSG (std::abs (q.getNotes()[i].originalPitch - shown[i].originalPitch) < 1e-12 && q.getNotes()[i].pitchShift == shown[i].pitchShift,
                   "note %zu pitch %.17g vs %.17g", i, q.getNotes()[i].originalPitch, shown[i].originalPitch);
    float d = 0;
    CHECK_MSG (heardMatchesShown (q, head, &d), "old state: %g", d);
}

TEST ("qa3t plugin: drag a note sideways, drag it back, double-click to split: no overlapping notes, heard == shown")
{
    Rig r;
    if (r.p.getNotes().size() != 4) { CHECK (false); return; }
    r.drag (r.body (1), r.body (1) + juce::Point<float> (12.0f, 0.0f));
    CHECK (r.note (1).isRetimed());
    r.drag (r.body (1), r.body (1) + juce::Point<float> (-12.0f, 0.0f));
    CHECK_MSG (! r.note (1).isRetimed(), "not back: %lld vs %lld", (long long) r.note (1).outputStart(), (long long) r.note (1).start);
    const auto beforeSplit = r.p.getNotes(); // note 2 may stay squeezed: pushed, never pulled back
    const auto at = r.body (1, 0.5f);
    auto* c = r.editor->getComponentAt (at);
    c->mouseDown (r.event (c, at, at, {}, 1, false));
    c->mouseUp (r.event (c, at, at, {}, 1, false));
    c->mouseDoubleClick (r.event (c, at, at, {}, 2, false));
    pump (60);
    CHECK_MSG (r.p.getNotes().size() == 5, "%zu notes", r.p.getNotes().size());
    const auto length = (int64_t) r.p.getTake()->audio.size();
    CHECK_MSG (invariants (r.p.getNotes(), length).empty(), "%s", invariants (r.p.getNotes(), length).c_str());
    float d = 0;
    CHECK_MSG (heardMatchesShown (r.p, r.head, &d), "%g", d);
    // What it sounds like: the split note should sound as before the split.
    const auto* t = r.p.getTake();
    const auto y = render (t->audio.data(), length, t->analysis.track, t->analysis.marks, r.p.getNotes());
    const auto y0 = render (t->audio.data(), length, t->analysis.track, t->analysis.marks, beforeSplit);
    CHECK_MSG (signals::snrDb (y0, y) > 60.0, "split changed the audio: %.1f dB vs the render before the split", signals::snrDb (y0, y));
    CHECK (! r.note (1).isRetimed() && ! r.note (2).isRetimed());
}

TEST ("qa3t plugin: the adapted pitch drag (2,4 px) and a diagonal drag pick one mode")
{
    Rig r;
    if (r.p.getNotes().size() != 4) { CHECK (false); return; }
    const auto original = r.p.getNotes();
    // 45 degree drag: decided by the first movement past 3 px; must change only one property.
    r.drag (r.body (2), r.body (2) + juce::Point<float> (30.0f, -30.0f));
    const auto& n = r.note (2);
    CHECK_MSG (! (n.isRetimed() && n.pitchShift != 0.0), "diagonal drag changed both time and pitch");
    CHECK (r.p.undo());
    CHECK (r.p.getNotes() == original);
    // Tiny sideways jitter while clicking: no edit, no undo step.
    r.drag (r.body (2), r.body (2) + juce::Point<float> (2.0f, 0.0f));
    CHECK_MSG (! r.p.canUndo(), "a 2 px jitter created an undo step");
    // A 4 px sideways drag (just past the threshold) moves by about 4 px worth of time.
    r.drag (r.body (2), r.body (2) + juce::Point<float> (4.0f, 0.0f));
    CHECK (r.note (2).isRetimed() || r.note (1).isRetimed() || r.note (3).isRetimed());
}

int main (int argc, char** argv)
{
    juce::ScopedJuceInitialiser_GUI juce;
    const auto takes = juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("cantor_qa_timing_" + juce::Uuid().toString());
    TakeEngine::setTakesFolder (takes);
    takes.createDirectory();
    const char* filter = argc > 1 ? argv[1] : nullptr;
    int run = 0;
    for (auto& c : cantor_test::registry())
    {
        if (filter && ! std::strstr (c.name, filter)) continue;
        const int before = cantor_test::failures();
        c.fn();
        std::printf ("%s %s\n", cantor_test::failures() == before ? "[ OK ]" : "[FAIL]", c.name);
        std::fflush (stdout);
        ++run;
    }
    for (auto& f : created) f.deleteFile();
    takes.deleteRecursively();
    std::printf ("%d tests, %d failed checks\n", run, cantor_test::failures());
    return cantor_test::failures() == 0 && run > 0 ? 0 : 1;
}
