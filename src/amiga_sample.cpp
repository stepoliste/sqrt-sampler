#include "amiga_sample.h"
#include "amiga_tables.h"
#include <cmath>
#include <algorithm>

namespace sqs {
namespace {

std::vector<float> resampleClean(const std::vector<float>& x, double inRate, double outRate)
{
    const double ratio = inRate / outRate;               // input samples per output sample
    const size_t outLen = size_t(std::floor(double(x.size()) / ratio));
    std::vector<float> y(outLen);
    const double scale = std::min(1.0, outRate / inRate) * 0.95;   // cutoff, a bit under Nyquist
    const int half = int(std::ceil(16.0 / scale));          // taps on each side (input samples)
    for (size_t n = 0; n < outLen; ++n) {
        const double t = double(n) * ratio;
        const long c = long(std::floor(t));
        double acc = 0.0;
        for (long k = c - half + 1; k <= c + half; ++k) {
            if (k < 0 || k >= long(x.size())) continue;
            const double d = t - double(k);
            const double a = M_PI * d * scale;
            const double sinc = (std::fabs(a) < 1e-9) ? 1.0 : std::sin(a) / a;
            const double w = 0.5 + 0.5 * std::cos(M_PI * d / double(half)); // Hann
            acc += x[size_t(k)] * sinc * w * scale;
        }
        y[n] = float(acc);
    }
    return y;
}

std::vector<float> resampleRaw(const std::vector<float>& x, double inRate, double outRate)
{
    const double ratio = inRate / outRate;
    const size_t outLen = size_t(std::floor(double(x.size()) / ratio));
    std::vector<float> y(outLen);
    for (size_t n = 0; n < outLen; ++n) y[n] = x[std::min(x.size() - 1, size_t(double(n) * ratio))];
    return y;
}

// Half-band low-pass (cutoff fs/4), Kaiser-windowed sinc, 63 taps (beta 8: ~80 dB stop band)
struct HalfBand {
    static constexpr int M = 31;
    double h[M + 1];          // h[0] = centre, h[i] = h[-i]
    HalfBand()
    {
        auto bessel0 = [](double x) { double s = 1.0, t = 1.0; for (int k = 1; k < 30; ++k) { t *= (x / (2.0 * k)) * (x / (2.0 * k)); s += t; } return s; };
        const double beta = 8.0;
        double sum = 0.0;
        for (int i = 0; i <= M; ++i) {
            const double a = M_PI * 0.5 * i;
            const double sinc = i == 0 ? 1.0 : std::sin(a) / a;
            const double r = double(i) / double(M + 1);
            const double w = bessel0(beta * std::sqrt(1.0 - r * r)) / bessel0(beta);
            h[i] = 0.5 * sinc * w;
            sum += (i == 0 ? 1.0 : 2.0) * h[i];
        }
        for (double& v : h) v /= sum;
    }
};

// One octave further down: the half-band stretched by `dil` (a trous: taps dil samples
// apart). Applied to a signal already band-limited by the previous octaves it cuts at
// fs / (4 dil) and its images fall where that signal is already empty.
std::vector<float> halfBandDilated(const std::vector<float>& x, int dil)
{
    static const HalfBand hb;
    const long n = long(x.size());
    std::vector<float> y(x.size());
    for (long i = 0; i < n; ++i) {
        double acc = hb.h[0] * x[size_t(i)];
        for (int k = 1; k <= HalfBand::M; k += 2) {           // even taps (but the centre) are zero
            const long a = i - long(k) * dil, b = i + long(k) * dil;
            acc += hb.h[k] * ((a >= 0 ? x[size_t(a)] : 0.0f) + (b < n ? x[size_t(b)] : 0.0f));
        }
        y[size_t(i)] = float(acc);
    }
    return y;
}

// ADC: round to nearest. 8 bit: -128..127. 12 bit: -2048..2047, stored as the top 8 bits
// (arithmetic shift, so the 8-bit view is the 12-bit value truncated) and the low 4.
inline void quantise(double v, bool twelve, int8_t& hi, uint8_t& lo)
{
    if (!twelve) {
        const int q = std::max(-128, std::min(127, int(std::lround(v * 128.0))));
        hi = int8_t(q); lo = 0;
        return;
    }
    const int q = std::max(-2048, std::min(2047, int(std::lround(v * 2048.0))));
    hi = int8_t(q >> 4); lo = uint8_t(q & 15);
}

} // namespace

std::shared_ptr<AmigaSample> buildAmigaSample(const SourceAudio& src, const BuildSettings& st)
{
    auto out = std::make_shared<AmigaSample>();
    out->samplePeriod = clampPeriod(st.samplePeriod);
    out->rate = st.paulaClock / double(out->samplePeriod);

    std::vector<float> y;
    if (!src.mono.empty() && src.rate > 0.0)
        y = (st.quality == ResampleQuality::Clean) ? resampleClean(src.mono, src.rate, out->rate)
                                                   : resampleRaw(src.mono, src.rate, out->rate);

    float peak = 0.0f;
    for (float v : y) peak = std::max(peak, std::fabs(v));
    const float gain = (st.normalize && peak > 1e-9f) ? 1.0f / peak : 1.0f;

    // must fit in chip RAM (2 MB, A1200), together with the zero word
    if (y.size() > kMaxSampleBytes - 4) y.resize(kMaxSampleBytes - 4);

    const bool twelve = st.bits >= 12;
    out->bits = twelve ? 12 : 8;
    out->data.assign(2, 0);             // the ProTracker zero word
    out->data.reserve(y.size() + 4);
    if (twelve) { out->lo.assign(2, 0); out->lo.reserve(y.size() + 4); }
    for (float v : y) {
        int8_t hi; uint8_t lo;
        quantise(double(v) * gain, twelve, hi, lo);
        out->data.push_back(hi);
        if (twelve) out->lo.push_back(lo);
    }
    if (out->data.size() & 1) out->data.push_back(0);
    if (out->data.size() < 4) out->data.resize(4, 0);   // at least one real word
    if (twelve) out->lo.resize(out->data.size(), 0);
    out->words = uint32_t(out->data.size() / 2);

    // octave copies (Clean only: "Raw" has no anti-alias filter anywhere)
    if (st.quality == ResampleQuality::Clean && !y.empty()) {
        const size_t nb = out->data.size();
        std::vector<float> x(nb, 0.0f);
        for (size_t i = 0; i < y.size() && i + 2 < nb; ++i) x[i + 2] = y[i] * gain;   // same place as data
        for (int k = 1; k <= AmigaSample::kOctaves; ++k) {
            x = halfBandDilated(x, 1 << (k - 1));
            auto& o = out->octave[k - 1];
            auto& ol = out->octaveLo[k - 1];
            o.assign(nb * 2, 0);
            if (twelve) ol.assign(nb * 2, 0);
            for (size_t i = 2; i < nb; ++i) {
                uint8_t lo;
                quantise(double(x[i]), twelve, o[i], lo);
                if (twelve) ol[i] = lo;
            }
            for (size_t i = 0; i < nb; ++i) o[nb + i] = o[nb - 1 - i];    // the reversed copy after it
            if (twelve) for (size_t i = 0; i < nb; ++i) ol[nb + i] = ol[nb - 1 - i];
        }
    }
    return out;
}

} // namespace sqs

namespace sqs {

std::vector<uint32_t> computeSlices(const AmigaSample& s, SliceMode mode, int count,
                                    float sensitivity, float thresholdDb,
                                    const std::vector<float>& manual)
{
    std::vector<uint32_t> w;
    const uint32_t first = s.firstWord(), end = s.endWord();
    if (end <= first + 1) return { first };
    const double span = double(end - first);
    if (mode == SliceMode::Regular) {
        count = std::max(1, count);
        for (int i = 0; i < count; ++i) w.push_back(first + uint32_t(std::floor(span * i / count)));
    } else if (mode == SliceMode::Manual) {
        w.push_back(first);
        for (float f : manual)
            if (f > 0.0f && f < 1.0f) w.push_back(first + uint32_t(std::floor(span * f)));
    } else {
        // per ~4 ms frame: mean energy and peak of the 8-bit data
        const size_t frame = std::max<size_t>(8, size_t(s.rate * 0.004) & ~size_t(1));
        const size_t nBytes = s.data.size();
        std::vector<double> e;
        std::vector<int> pk;
        for (size_t p = 2; p + frame <= nBytes; p += frame) {
            double acc = 0.0;
            int peak = 0;
            for (size_t i = 0; i < frame; ++i) {
                const int v = s.data[p + i];
                acc += double(v) * double(v);
                peak = std::max(peak, v < 0 ? -v : v);
            }
            e.push_back(acc / double(frame));
            pk.push_back(peak);
        }
        // threshold as an 8-bit peak value: 0 dBFS = 128
        const double thrPeak = 128.0 * std::pow(10.0, double(std::clamp(thresholdDb, -72.0f, 0.0f)) / 20.0);
        const double jump = 2.5 - 2.2 * double(std::clamp(sensitivity, 0.0f, 1.0f));  // ln energy ratio
        const size_t minGap = std::max<size_t>(1, size_t(0.06 * s.rate / double(frame)));
        // peak envelope with a 50 ms release, so low notes (cycles longer than a frame)
        // do not dip below the threshold between their own peaks
        const double rel = std::exp(-double(frame) / (0.05 * s.rate));
        w.push_back(first);
        size_t last = 0;
        double env = 0.0;
        bool armed = true;                       // re-armed when the envelope falls 6 dB under the threshold
        for (size_t k = 0; k < e.size() && w.size() < 64; ++k) {
            env = std::max(double(pk[k]), env * rel);
            if (env < thrPeak * 0.5) { armed = true; continue; }
            if (env < thrPeak) continue;
            bool hit = armed && k > 0;                          // crossed the threshold
            if (!hit && k >= 4 && double(pk[k]) >= thrPeak) {
                const double past = (e[k - 1] + e[k - 2] + e[k - 3] + e[k - 4]) * 0.25;
                hit = std::log((e[k] + 1.0) / (past + 1.0)) > jump;   // or a sudden jump above it
            }
            armed = false;
            if (hit && k - last >= minGap) {
                w.push_back(uint32_t((2 + k * frame) / 2));
                last = k;
            }
        }
    }
    std::sort(w.begin(), w.end());
    w.erase(std::unique(w.begin(), w.end()), w.end());
    w.erase(std::remove_if(w.begin(), w.end(), [&](uint32_t x) { return x < first || x >= end; }), w.end());
    if (w.empty() || w.front() != first) w.insert(w.begin(), first);
    return w;
}

} // namespace sqs
