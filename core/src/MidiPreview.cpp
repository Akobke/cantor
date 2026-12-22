#include "cantor/MidiExport.h"

#include <algorithm>
#include <cmath>

namespace cantor
{

std::vector<float> renderMidiPreview (const std::vector<MidiNote>& notes, double sampleRate, double fromSeconds, int64_t length,
                                      CancelFlag cancel)
{
    std::vector<float> out ((size_t) std::max<int64_t> (0, length), 0.0f);
    constexpr double attack = 0.005, release = 0.03;
    constexpr int harmonics = 6;
    const double twoPi = 2.0 * M_PI;

    for (const auto& n : notes)
    {
        if (isCancelled (cancel))
            return out;
        const auto first = std::max<int64_t> (0, (int64_t) std::floor ((n.start - fromSeconds) * sampleRate));
        const auto last = std::min<int64_t> (length, (int64_t) std::ceil ((n.end + release - fromSeconds) * sampleRate));
        const double gain = 0.25 * std::pow (n.velocity / 127.0, 2.0);
        double phase = 0.0;
        size_t b = 0; // next bend point
        for (int64_t i = first; i < last; ++i)
        {
            const double t = (double) i / sampleRate + fromSeconds - n.start; // time in the note
            if (t < 0.0)
                continue;
            // Pitch bend: linear between points, held before the first and after the last.
            while (b < n.bends.size() && n.bends[b].first <= t) ++b;
            double bend = 0.0;
            if (! n.bends.empty())
            {
                if (b == 0) bend = n.bends.front().second;
                else if (b == n.bends.size()) bend = n.bends.back().second;
                else
                {
                    const auto& [t0, v0] = n.bends[b - 1];
                    const auto& [t1, v1] = n.bends[b];
                    bend = v0 + (v1 - v0) * (t - t0) / std::max (1e-9, t1 - t0);
                }
            }
            const double hz = 440.0 * std::exp2 ((n.key + bend - 69.0) / 12.0);
            phase = std::fmod (phase + twoPi * hz / sampleRate, twoPi);
            const double length_ = n.end - n.start;
            double env = std::min (1.0, t / attack);
            if (t > length_)
                env *= std::max (0.0, 1.0 - (t - length_) / release);
            // sin (k x) = 2 cos x sin ((k-1) x) - sin ((k-2) x): one sin and cos per sample.
            const double c2 = 2.0 * std::cos (phase);
            double prev = 0.0, cur = std::sin (phase), s = 0.0;
            for (int k = 1; k <= harmonics && k * hz < 0.45 * sampleRate; ++k)
            {
                s += cur / k;
                const double next = c2 * cur - prev;
                prev = cur;
                cur = next;
            }
            out[(size_t) i] += (float) (gain * env * s);
        }
    }
    return out;
}

} // namespace cantor
