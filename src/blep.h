// SQRT sampler - band-limited step (minBLEP) synthesis.
//
// Paula's output is a staircase: the DAC holds each 8-bit value for exactly
// `period` clock ticks (zero-order hold, no interpolation). Rendering that
// staircase directly at 44.1/48 kHz would move every step onto the host
// sample grid (jitter = new, wrong aliasing). Instead every step is placed at
// its exact sub-sample time and smoothed with a minimum-phase band-limited
// step. Result: the host signal equals the true analogue staircase, low-passed
// only above the host Nyquist. All in-band ZOH images (the "Amiga aliasing")
// are kept intact, and there is no latency (minimum phase).
#pragma once
#include <cstdint>

namespace sqs {

class MinBlep {
public:
    static constexpr int kZeroCrossings = 16;   // impulse length in host samples (x2)
    static constexpr int kOversample    = 64;   // table points per host sample
    static constexpr int kLength        = 2 * kZeroCrossings; // host samples of residual
    // residual(x) = 1 - step(x), x in host samples since the step, stored
    // polyphase: phase(p)[k] = residual(k + p / kOversample), p = 0..kOversample.
    static const float* phase(int p);
    static void init();
};

// One ring buffer of pending residuals (one per Paula channel).
struct BlepBuffer {
    static constexpr int kSize = 64; // power of two >= MinBlep::kLength + 1
    float buf[kSize] = {};
    int   pos = 0;
    int   active = 0;   // samples still carrying residual

    void reset() { for (float& b : buf) b = 0.0f; pos = 0; active = 0; }

    // A step of height `delta` (old - new) happened `frac` host samples
    // before the sample that is about to be output (0 <= frac < 1).
    void addStep(double frac, float delta);

    // Residual for the current output sample, then advance.
    inline float next() {
        if (active <= 0) return 0.0f;
        float r = buf[pos];
        buf[pos] = 0.0f;
        pos = (pos + 1) & (kSize - 1);
        --active;
        return r;
    }
};

} // namespace sqs
