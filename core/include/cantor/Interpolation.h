#pragma once

#include <vector>

namespace cantor
{

/** Windowed-sinc fractional delay: 32 taps, flat to within 0.1 dB up to about 0.45 x the sample rate. */
struct FractionalDelay
{
    static constexpr int half = 16;       // taps reach from -(half - 1) to +half around the sample
    static constexpr int taps = 2 * half;

    /** Coefficients that read `fraction` (0..1) of a sample after x[0]: sum over j of
        coefficients[j] * x[j - (half - 1)]. */
    static void coefficients (double fraction, float* coefficients);
};

/** Converts audio between sample rates offline: linear phase, no delay (sample 0 stays at time 0),
    band-limited to the lower of the two rates, so nothing above it aliases. */
std::vector<float> resample (const std::vector<float>& in, double fromRate, double toRate);

} // namespace cantor
