#include "cantor/FFT.h"

#include <cassert>
#include <cmath>

namespace cantor
{

int FFT::nextPowerOfTwo (int x)
{
    int p = 1;
    while (p < x)
        p <<= 1;
    return p;
}

FFT::FFT (int size) : n (size), bitReverse ((size_t) size), twiddles ((size_t) size / 2)
{
    assert (size > 0 && (size & (size - 1)) == 0);

    int bits = 0;
    while ((1 << bits) < n)
        ++bits;

    for (int i = 0; i < n; ++i)
    {
        int r = 0;
        for (int b = 0; b < bits; ++b)
            if (i & (1 << b))
                r |= 1 << (bits - 1 - b);
        bitReverse[(size_t) i] = r;
    }

    const double twoPi = 2.0 * M_PI;
    for (int i = 0; i < n / 2; ++i)
        twiddles[(size_t) i] = std::polar (1.0f, (float) (-twoPi * i / n));
}

void FFT::transform (std::complex<float>* data, bool inverse) const
{
    for (int i = 0; i < n; ++i)
        if (i < bitReverse[(size_t) i])
            std::swap (data[i], data[bitReverse[(size_t) i]]);

    for (int len = 2; len <= n; len <<= 1)
    {
        const int half = len / 2;
        const int step = n / len;

        for (int start = 0; start < n; start += len)
        {
            for (int k = 0; k < half; ++k)
            {
                auto w = twiddles[(size_t) (k * step)];
                if (inverse)
                    w = std::conj (w);

                const auto a = data[start + k];
                const auto b = data[start + k + half] * w;
                data[start + k] = a + b;
                data[start + k + half] = a - b;
            }
        }
    }

    if (inverse)
    {
        const float scale = 1.0f / (float) n;
        for (int i = 0; i < n; ++i)
            data[i] *= scale;
    }
}

} // namespace cantor
