#pragma once

#include <complex>
#include <vector>

namespace cantor
{

/** Minimal in-place radix-2 complex FFT. Size must be a power of two. */
class FFT
{
public:
    explicit FFT (int size);

    int size() const { return n; }
    void forward (std::complex<float>* data) const { transform (data, false); }
    /** Inverse transform, scaled by 1/N. */
    void inverse (std::complex<float>* data) const { transform (data, true); }

    static int nextPowerOfTwo (int x);

private:
    void transform (std::complex<float>* data, bool inverse) const;

    int n;
    std::vector<int> bitReverse;
    std::vector<std::complex<float>> twiddles;
};

} // namespace cantor
