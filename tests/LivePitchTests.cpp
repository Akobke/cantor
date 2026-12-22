// Live capture pitch tracking (BL-344): streaming results match the offline analysis, arrive
// within the latency budget, and do not depend on how the input is cut into blocks.
#include "Signals.h"
#include "TestHarness.h"

#include "cantor/LivePitch.h"
#include "cantor/PitchDetector.h"
#include "cantor/Resynth.h"

#include <chrono>
#include <cmath>
#include <cstdio>

using namespace cantor;

namespace
{
    double hz (double midi) { return 440.0 * std::pow (2.0, (midi - 69.0) / 12.0); }

    /** Three sung notes with vibrato and gaps: 57 (0.2-0.8 s), 60 (1.0-1.6 s), 64 (1.8-2.6 s). */
    std::vector<float> melody (double sr)
    {
        return signals::voice (sr, 3.0, [] (double t) {
            const double vib = 0.25 * std::sin (2.0 * M_PI * 5.5 * t);
            if (t >= 0.2 && t < 0.8) return hz (57.0 + vib);
            if (t >= 1.0 && t < 1.6) return hz (60.0 + vib);
            if (t >= 1.8 && t < 2.6) return hz (64.0 + vib);
            return 0.0;
        });
    }

    template <typename BlockSize>
    void feed (LivePitchTracker& live, const std::vector<float>& x, BlockSize next)
    {
        for (size_t i = 0; i < x.size();)
        {
            const int n = std::min ((int) (x.size() - i), next());
            live.push (x.data() + i, n);
            i += (size_t) n;
        }
    }
}

TEST ("live pitch: results do not depend on block size")
{
    const double sr = 44100.0;
    const auto x = melody (sr);
    LivePitchTracker reference (sr);
    feed (reference, x, [] { return 512; });
    for (const int size : { 1, 37, 4096 })
    {
        LivePitchTracker live (sr);
        feed (live, x, [size] { return size; });
        CHECK_MSG (live.finalFrames() == reference.finalFrames(), "block %d: final frames differ", size);
        CHECK_MSG (live.provisionalFrames() == reference.provisionalFrames(), "block %d: provisional frames differ", size);
        CHECK (live.notes().size() == reference.notes().size());
    }
    LivePitchTracker random (sr);
    unsigned seed = 7;
    feed (random, x, [&seed] { seed = seed * 1103515245u + 12345u; return 1 + (int) ((seed >> 16) % 2048); });
    CHECK (random.finalFrames() == reference.finalFrames());
}

TEST ("live pitch: final frames agree with the offline pitch track")
{
    for (const double sr : { 44100.0, 48000.0, 96000.0 })
    {
        const auto x = melody (sr);
        const auto offline = PitchDetector().analyse (x.data(), (int64_t) x.size(), sr);
        LivePitchTracker live (sr);
        feed (live, x, [] { return 480; });
        const auto& fin = live.finalFrames();
        size_t both = 0, close = 0, disagree = 0;
        const size_t n = std::min (fin.size(), offline.frames.size());
        for (size_t i = 0; i < n; ++i)
        {
            const bool v0 = offline.isVoiced (i), v1 = fin[i] > 0.0f;
            if (v0 && v1) { ++both; close += std::abs (offline.midi (i) - fin[i]) < 0.05; }
            else if (v0 != v1) ++disagree;
        }
        CHECK_MSG (n + 40 >= offline.frames.size(), "%.0f Hz: only %zu of %zu frames final at the end", sr, n, offline.frames.size());
        CHECK_MSG (close >= both * 99 / 100, "%.0f Hz: %zu of %zu voiced frames within 5 cents", sr, close, both);
        CHECK_MSG (disagree <= both / 50, "%.0f Hz: voicing differs on %zu frames (%zu voiced)", sr, disagree, both);
    }
}

TEST ("live pitch: provisional pitch within 30 ms, final within 120 ms")
{
    for (const double sr : { 44100.0, 48000.0, 96000.0 })
    {
        LivePitchTracker live (sr);
        CHECK_MSG (live.provisionalLatencySeconds() <= 0.030, "%.0f Hz: provisional latency %.1f ms", sr, 1000.0 * live.provisionalLatencySeconds());
        CHECK_MSG (live.finalLatencySeconds() <= 0.120, "%.0f Hz: final latency %.1f ms", sr, 1000.0 * live.finalLatencySeconds());

        // Measured: once the input reaches t, a pitch is shown for t - latency (within one hop).
        const auto x = melody (sr);
        int64_t worst = 0;
        for (size_t i = 0; i < x.size(); i += 64)
        {
            live.push (x.data() + i, (int) std::min<size_t> (64, x.size() - i));
            const auto shown = (int64_t) (live.finalFrames().size() + live.provisionalFrames().size()) * live.getHop();
            if (live.samplesPushed() > (int64_t) (0.1 * sr))
                worst = std::max (worst, live.samplesPushed() - shown);
        }
        CHECK_MSG ((double) worst / sr <= 0.030 + 64.0 / sr + (double) live.getHop() / sr, "%.0f Hz: pitch shown %.1f ms behind the input", sr, 1000.0 * worst / sr);
        // The note being sung shows its pitch while it lasts: at 2.2 s the open note is 64.
        LivePitchTracker mid (sr);
        mid.push (x.data(), (int) (2.2 * sr));
        const auto notes = mid.notes();
        CHECK_MSG (! notes.empty() && notes.back().open && std::abs (notes.back().midi - 64.0) < 0.3, "%.0f Hz: open note at 2.2 s", sr);
    }
}

TEST ("live pitch: notes of a sung melody")
{
    const double sr = 44100.0;
    const auto x = melody (sr);
    LivePitchTracker live (sr);
    feed (live, x, [] { return 256; });
    const auto notes = live.notes();
    const double want[3][3] = { { 57.0, 0.2, 0.8 }, { 60.0, 1.0, 1.6 }, { 64.0, 1.8, 2.6 } };
    CHECK_MSG (notes.size() == 3, "%zu notes", notes.size());
    for (size_t i = 0; i < std::min<size_t> (3, notes.size()); ++i)
    {
        const double start = (double) notes[i].startFrame * live.getHop() / sr, end = (double) notes[i].endFrame * live.getHop() / sr;
        CHECK_MSG (std::abs (notes[i].midi - want[i][0]) < 0.15 && std::abs (start - want[i][1]) < 0.04 && std::abs (end - want[i][2]) < 0.04 && ! notes[i].open,
                   "note %zu: %.2f %.3f-%.3f s", i, notes[i].midi, start, end);
    }
}

TEST ("live pitch: silence, noise and breath give no notes; reset starts over")
{
    const double sr = 48000.0;
    LivePitchTracker live (sr);
    const std::vector<float> silence ((size_t) sr, 0.0f);
    live.push (silence.data(), (int) silence.size());
    const auto n = signals::noise (sr, 1.0, 0.1f);
    live.push (n.data(), (int) n.size());
    CHECK (live.notes().empty());
    size_t voiced = 0;
    for (const float v : live.finalFrames()) voiced += v > 0.0f;
    CHECK_MSG (voiced < live.finalFrames().size() / 20, "%zu voiced frames in silence + noise", voiced);

    live.reset();
    CHECK (live.samplesPushed() == 0 && live.finalFrames().empty() && live.provisionalFrames().empty() && live.notes().empty());
    const auto x = melody (sr);
    live.push (x.data(), (int) x.size());
    LivePitchTracker fresh (sr);
    fresh.push (x.data(), (int) x.size());
    CHECK (live.finalFrames() == fresh.finalFrames());
}

TEST ("live pitch: a long take streams fast enough with bounded state")
{
    const double sr = 48000.0, seconds = 120.0;
    const auto x = signals::voice (sr, seconds, [] (double t) { return std::fmod (t, 1.0) < 0.8 ? hz (55.0 + std::fmod (std::floor (t), 12.0)) : 0.0; });
    LivePitchTracker live (sr);
    const auto t0 = std::chrono::steady_clock::now();
    feed (live, x, [] { return 512; });
    const double took = std::chrono::duration<double> (std::chrono::steady_clock::now() - t0).count();
    std::printf ("    %.0f s take streamed in %.2f s (%.0fx realtime), %zu notes\n", seconds, took, seconds / took, live.notes().size());
    CHECK_MSG (seconds / took > (cantor_test::sanitized ? 1.0 : 20.0), "only %.1fx realtime", seconds / took);
    CHECK_MSG (live.notes().size() >= 115 && live.notes().size() <= 121, "%zu notes (want 120)", live.notes().size());
    CHECK (live.provisionalFrames().size() < 40);
}
