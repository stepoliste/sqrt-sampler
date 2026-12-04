#include "blep.h"
#include <cmath>
#include <complex>
#include <vector>
#include <algorithm>

namespace sqs {
namespace {

using cplx = std::complex<double>;

void fft(std::vector<cplx>& a, bool inverse)
{
    const size_t n = a.size();
    for (size_t i = 1, j = 0; i < n; ++i) {
        size_t bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) std::swap(a[i], a[j]);
    }
    for (size_t len = 2; len <= n; len <<= 1) {
        const double ang = 2.0 * M_PI / double(len) * (inverse ? 1.0 : -1.0);
        const cplx wl(std::cos(ang), std::sin(ang));
        for (size_t i = 0; i < n; i += len) {
            cplx w(1.0);
            for (size_t k = 0; k < len / 2; ++k) {
                cplx u = a[i + k], v = a[i + k + len / 2] * w;
                a[i + k] = u + v;
                a[i + k + len / 2] = u - v;
                w *= wl;
            }
        }
    }
    if (inverse) for (auto& x : a) x /= double(n);
}

struct Table {
    std::vector<float> data;
    Table()
    {
        const int os = MinBlep::kOversample;
        const int n  = 2 * MinBlep::kZeroCrossings * os;     // impulse points
        // 1) Blackman-windowed sinc, cutoff at the host Nyquist.
        std::vector<double> h(n + 1);
        for (int i = 0; i <= n; ++i) {
            const double x = (double(i) - n / 2.0) / os;          // in host samples
            const double s = (x == 0.0) ? 1.0 : std::sin(M_PI * x) / (M_PI * x);
            const double t = double(i) / n;
            const double w = 0.42 - 0.5 * std::cos(2 * M_PI * t) + 0.08 * std::cos(4 * M_PI * t);
            h[i] = s * w;
        }
        // 2) Minimum phase via the real cepstrum (homomorphic method).
        const size_t N = 1u << 15;
        std::vector<cplx> X(N, 0.0);
        for (int i = 0; i <= n; ++i) X[i] = h[i];
        fft(X, false);
        for (auto& v : X) v = std::log(std::max(std::abs(v), 1e-12));
        fft(X, true);                                   // real cepstrum
        for (size_t i = 1; i < N / 2; ++i) { X[i] *= 2.0; X[N - i] = 0.0; }
        fft(X, false);
        for (auto& v : X) v = std::exp(v);
        fft(X, true);
        // 3) Integrate to a step, normalise, store residual = 1 - step.
        std::vector<double> step(n + 1);
        double acc = 0.0;
        for (int i = 0; i <= n; ++i) { acc += X[i].real(); step[i] = acc; }
        const double norm = acc;
        std::vector<float> flat(size_t(n) + 1);
        for (int i = 0; i <= n; ++i) flat[size_t(i)] = float(1.0 - step[size_t(i)] / norm);
        flat[size_t(n)] = 0.0f;
        // polyphase layout: contiguous taps per phase (vectorisable add)
        const int L = MinBlep::kLength;
        data.assign(size_t(os + 1) * L, 0.0f);
        for (int p = 0; p <= os; ++p)
            for (int k = 0; k < L; ++k) {
                const int idx = k * os + p;
                data[size_t(p) * L + size_t(k)] = idx <= n ? flat[size_t(idx)] : 0.0f;
            }
    }
};
const Table& theTable() { static const Table t; return t; }

} // namespace

const float* MinBlep::phase(int p) { return theTable().data.data() + size_t(p) * kLength; }
void MinBlep::init() { (void) theTable(); }   // built once, in prepare(), never in audio

void BlepBuffer::addStep(double frac, float delta)
{
    const double x = frac * MinBlep::kOversample;
    int p = int(x);
    if (p >= MinBlep::kOversample) p = MinBlep::kOversample - 1;
    const float f = float(x - p);
    const float* a = MinBlep::phase(p);
    const float* b = MinBlep::phase(p + 1);
    const float da = delta * (1.0f - f), db = delta * f;
    constexpr int L = MinBlep::kLength;
    const int n1 = std::min(L, kSize - pos);
    float* d = buf + pos;
    for (int k = 0; k < n1; ++k) d[k] += da * a[k] + db * b[k];
    for (int k = n1; k < L; ++k) buf[k - n1] += da * a[k] + db * b[k];
    active = L;
}

} // namespace sqs
