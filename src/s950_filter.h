// SQRT sampler - per-voice low-pass modelled on the Akai S950 / S900 VCF.
//
// The S950 filters every voice with a National MF6 switched-capacitor
// low-pass: a 6th-order (36 dB/oct) Butterworth whose cutoff is set by a clock
// (fc = fclk / 50 or /100), controlled by the 0..99 "FILTER" value per keygroup,
// with keyboard tracking (and an envelope, EG2, not used here). It has no resonance.
//
// Model: three cascaded biquads with the Butterworth pole Qs
// (0.5176, 0.7071, 1.9319). Cutoff 0..99 is mapped exponentially (like a
// clock divider swept by a DAC) from 25 Hz to 20 kHz, so each step is ~1/10
// octave. Resonance is an addition: it raises the Q of the sharpest section
// only, which keeps the steep Butterworth skirt and adds a peak at the edge.
#pragma once
#include <cmath>
#include <algorithm>

namespace sqs {

class S950Filter {
public:
    static double unitsToHz(double units)   // 0..99 (can go outside while modulated)
    {
        return 25.0 * std::pow(800.0, units / 99.0);
    }
    static constexpr double kUnitsPerSemitone = 99.0 / (12.0 * 9.643856); // log2(800) = 9.64

    void prepare(double fs) { fs_ = fs; reset(); }
    void reset() { for (auto& s : st_) s[0] = s[1] = 0.0; lastHz_ = -1; lastRes_ = -1; }

    // returns false when the filter is fully open (bypassed)
    bool setCutoff(double hz, double resonance);

    void processBlock(float* x, int n)
    {
        if (bypass_) return;
        for (int i = 0; i < n; ++i) x[i] = process(x[i]);
    }

    inline float process(float x)
    {
        if (bypass_) return x;
        double v = x;
        for (int i = 0; i < 3; ++i) {
            const Coef& c = co_[i];
            double y = c.b0 * v + st_[i][0];
            st_[i][0] = c.b1 * v - c.a1 * y + st_[i][1];
            st_[i][1] = c.b0 * v - c.a2 * y;
            v = y;
        }
        return float(v);
    }

private:
    struct Coef { double b0 = 1, b1 = 0, a1 = 0, a2 = 0; };
    Coef co_[3];
    double st_[3][2] = {};
    double fs_ = 48000.0, lastHz_ = -1, lastRes_ = -1;
    bool bypass_ = true;
};

inline bool S950Filter::setCutoff(double hz, double res)
{
    const double maxHz = std::min(19500.0, 0.45 * fs_);
    if (hz >= maxHz && res <= 0.0) {
        if (!bypass_) reset();
        bypass_ = true;
        return false;
    }
    hz = std::max(10.0, std::min(hz, maxHz));
    if (!bypass_ && std::fabs(hz - lastHz_) < 1e-3 * hz && res == lastRes_) return true;
    if (bypass_) reset();
    bypass_ = false;
    lastHz_ = hz; lastRes_ = res;
    static const double q[3] = { 0.51763809, 0.70710678, 1.93185165 };
    const double k = std::tan(M_PI * hz / fs_);
    for (int i = 0; i < 3; ++i) {
        const double Q = (i == 2) ? q[2] * (1.0 + res * res * 9.0) : q[i];
        const double n = 1.0 / (1.0 + k / Q + k * k);
        co_[i].b0 = k * k * n;
        co_[i].b1 = 2.0 * co_[i].b0;
        co_[i].a1 = 2.0 * (k * k - 1.0) * n;
        co_[i].a2 = (1.0 - k / Q + k * k) * n;
    }
    // keep the passband level: a resonant section boosts its peak, scale input
    if (res > 0.0) {
        const double Q3 = q[2] * (1.0 + res * res * 9.0);
        const double g = 1.0 / std::sqrt(1.0 + 0.15 * (Q3 - q[2]));
        co_[0].b0 *= g; co_[0].b1 *= g;
    }
    return true;
}

} // namespace sqs
