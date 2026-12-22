#include "cantor/Interpolation.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <numeric>

namespace cantor
{

namespace
{
    double sinc (double t) { return std::abs (t) < 1e-9 ? 1.0 : std::sin (M_PI * t) / (M_PI * t); }

    /** Zeroth-order modified Bessel function, for the Kaiser window. */
    double bessel0 (double x)
    {
        double sum = 1.0, term = 1.0;
        for (int k = 1; k < 50 && term > 1e-12 * sum; ++k)
        {
            term *= (x / (2.0 * k)) * (x / (2.0 * k));
            sum += term;
        }
        return sum;
    }

    double kaiser (double t, double beta) // t in -1..1
    {
        return std::abs (t) >= 1.0 ? 0.0 : bessel0 (beta * std::sqrt (1.0 - t * t)) / bessel0 (beta);
    }

    float dot (const float* a, const float* b, int n)
    {
        float s[8] = {}; // separate sums let the compiler vectorise without -ffast-math
        int i = 0;
        for (; i + 8 <= n; i += 8)
            for (int k = 0; k < 8; ++k)
                s[k] += a[i + k] * b[i + k];
        float sum = (s[0] + s[4]) + (s[1] + s[5]) + (s[2] + s[6]) + (s[3] + s[7]);
        for (; i < n; ++i)
            sum += a[i] * b[i];
        return sum;
    }
}

void FractionalDelay::coefficients (double fraction, float* out)
{
    static constexpr int phases = 512; // static: MSVC does not let the lambda below use a local one
    static const auto table = []
    {
        std::vector<std::array<float, taps>> t (phases + 1);
        for (int p = 0; p <= phases; ++p)
        {
            double c[taps], sum = 0.0;
            for (int j = 0; j < taps; ++j)
            {
                const double d = (double) (j - (half - 1)) - (double) p / phases;
                sum += c[j] = sinc (d) * kaiser (d / half, 7.0);
            }
            for (int j = 0; j < taps; ++j)
                t[(size_t) p][(size_t) j] = (float) (c[j] / sum);
        }
        return t;
    }();
    const double at = std::clamp (fraction, 0.0, 1.0) * phases;
    const auto p = std::min (phases - 1, (int) at);
    const auto f = (float) (at - p);
    const auto& a = table[(size_t) p];
    const auto& b = table[(size_t) p + 1];
    for (int j = 0; j < taps; ++j)
        out[j] = a[(size_t) j] + f * (b[(size_t) j] - a[(size_t) j]);
}

std::vector<float> resample (const std::vector<float>& in, double fromRate, double toRate)
{
    if (in.empty() || fromRate <= 0.0 || toRate <= 0.0 || std::abs (fromRate - toRate) < 1e-6)
        return in;

    const double step = fromRate / toRate; // input samples per output sample
    std::vector<float> out ((size_t) std::llround ((double) in.size() / step));

    // The transition band (Kaiser, ~90 dB) ends at the lower Nyquist frequency.
    constexpr int zeroCrossings = 64;
    constexpr double rolloff = 0.955, beta = 9.0;
    const double cutoff = rolloff * std::min (1.0, toRate / fromRate);
    const int half = (int) std::ceil (zeroCrossings / cutoff);
    const int taps = 2 * half;

    // Whole-number rates repeat after a few positions between samples: one filter for each.
    // Anything else uses a fine grid of filters with interpolation between neighbours.
    int64_t up = 0, down = 0;
    if (std::abs (fromRate - std::round (fromRate)) < 1e-9 && std::abs (toRate - std::round (toRate)) < 1e-9)
    {
        const auto a = (int64_t) std::llround (fromRate), b = (int64_t) std::llround (toRate);
        const auto g = std::gcd (a, b);
        down = a / g;
        up = b / g;
    }
    const bool exact = up > 0 && up <= 1024;
    const int phases = exact ? (int) up : 1024;
    std::vector<float> filters ((size_t) (phases + 1) * (size_t) taps);
    for (int p = 0; p <= phases; ++p)
    {
        auto* f = filters.data() + (size_t) p * (size_t) taps;
        double sum = 0.0;
        std::vector<double> c ((size_t) taps);
        for (int j = 0; j < taps; ++j)
        {
            const double d = (double) (j - (half - 1)) - (double) p / phases;
            sum += c[(size_t) j] = sinc (d * cutoff) * kaiser (d / half, beta);
        }
        for (int j = 0; j < taps; ++j)
            f[j] = (float) (c[(size_t) j] / sum);
    }

    // Silence on both sides, so the inner loop needs no range checks.
    std::vector<float> padded (in.size() + 2 * (size_t) (taps + 1), 0.0f);
    std::copy (in.begin(), in.end(), padded.begin() + taps + 1);
    const auto* x = padded.data() + taps + 1;
    const auto last = (int64_t) in.size() + 1;

    for (size_t i = 0; i < out.size(); ++i)
    {
        int64_t at;
        double phase;
        if (exact)
        {
            const auto position = (int64_t) i * down;
            at = position / up;
            phase = (double) (position % up);
        }
        else
        {
            const double position = (double) i * step;
            at = (int64_t) std::floor (position);
            phase = (position - (double) at) * phases;
        }
        at = std::min (at, last);
        const auto p = (int) phase;
        const auto* source = x + at - (half - 1);
        const auto* f = filters.data() + (size_t) p * (size_t) taps;
        const float y = dot (source, f, taps);
        const auto between = (float) (phase - p);
        out[i] = exact ? y : y + between * (dot (source, f + taps, taps) - y);
    }
    return out;
}

} // namespace cantor
