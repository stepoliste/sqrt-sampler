#include "chop_sequencer.h"
#include <algorithm>
#include <cmath>

namespace sqs {

namespace {
// a fixed random number in [0, 1) for (seed, step, what): changing one setting never
// reshuffles the others, and a higher temperature only adds changes to a lower one
double rnd(uint32_t seed, int step, uint32_t what)
{
    uint32_t x = seed * 0x9E3779B1u ^ (uint32_t(step) * 0x85EBCA77u) ^ ((what + 1u) * 0xC2B2AE3Du);
    x ^= x >> 16; x *= 0x7FEB352Du; x ^= x >> 15; x *= 0x846CA68Bu; x ^= x >> 16;
    return double(x >> 8) * (1.0 / 16777216.0);
}

int pickInterval(double u, int range)
{
    // consonant leaps first: octaves, fifths, fourths, then smaller steps
    static const int iv[]  = { 12, -12, 7, -5, 5, -7, 3, -3, 2, -2, 24, -24, 19, -17, 10, -10 };
    static const int wt[]  = {  4,   4, 3,  3, 2,  2, 1,  1, 1,  1,  1,   1,  1,   1,  1,   1 };
    int total = 0;
    for (size_t k = 0; k < sizeof(iv) / sizeof(iv[0]); ++k) if (std::abs(iv[k]) <= range) total += wt[k];
    if (total == 0) return u < 0.5 ? range : -range;
    double t = u * total;
    for (size_t k = 0; k < sizeof(iv) / sizeof(iv[0]); ++k) {
        if (std::abs(iv[k]) > range) continue;
        if (t < wt[k]) return iv[k];
        t -= wt[k];
    }
    return range;
}

enum : uint32_t { kRetrig, kSub, kSubWidth, kSubSign, kRest, kFill, kFillChop, kPitchOn, kPitchVal, kStretch, kReverse };
} // namespace

double estimateSampleBeats(double sampleSeconds, double bpm)
{
    if (!(sampleSeconds > 0.0) || !(bpm > 0.0)) return 16.0;
    const double beats = sampleSeconds * bpm / 60.0;
    const double p = std::round(std::log2(std::max(beats, 1e-3)));
    return std::clamp(std::pow(2.0, p), 1.0, 256.0);
}

std::vector<SeqStep> generatePattern(const GenSettings& g, const std::vector<double>& chopStarts,
                                     double sampleBeats, int steps)
{
    steps = std::clamp(steps, 1, kMaxSteps);
    std::vector<SeqStep> out(static_cast<size_t>(steps));
    const int n = int(chopStarts.size());
    if (n == 0) return out;
    const double T = std::clamp(double(g.temperature), 0.0, 1.0);
    const double L = g.stepBeats > 0.0 ? g.stepBeats : 0.25;
    const double SB = sampleBeats > 0.0 ? sampleBeats : 16.0;

    // temperature 0: the chop under each step, played where it begins (the sample as it was);
    // a chop starts on the step nearest to its start
    std::vector<int> under(static_cast<size_t>(steps), -1);
    const double half = 0.5 * L / SB;
    for (int i = 0; i < steps; ++i) {
        const double b = double(i) * L;
        const double p = std::fmod(b, SB) / SB;
        int c = -1;
        for (int k = 0; k < n; ++k) if (chopStarts[size_t(k)] <= p + half - 1e-9) c = k;
        under[size_t(i)] = c;
        SeqStep& s = out[size_t(i)];
        const bool wrapped = i > 0 && std::floor(b / SB) != std::floor(double(i - 1) * L / SB);
        if (c < 0) s.type = StepType::Rest;
        else if (i == 0 || wrapped || c != under[size_t(i) - 1]) { s.type = StepType::Play; s.chop = int16_t(c); }
        else { s.type = StepType::Hold; s.chop = int16_t(c); }
    }

    // temperature: repeats, other chops, rests, extra hits
    for (int i = 0; i < steps; ++i) {
        SeqStep& s = out[size_t(i)];
        const int c = under[size_t(i)];
        if (s.type == StepType::Hold && rnd(g.seed, i, kRetrig) < 0.5 * T)
            s.type = StepType::Play;                                   // the same chop again: a stutter
        if (s.type == StepType::Play && rnd(g.seed, i, kSub) < 0.75 * T) {
            // another chop: nearby ones when cool, any one when hot
            const int width = std::max(1, int(std::lround(T * T * n)));
            const int k = 1 + int(rnd(g.seed, i, kSubWidth) * width);
            const int sign = rnd(g.seed, i, kSubSign) < 0.5 ? -1 : 1;
            s.chop = int16_t(((c + sign * k) % n + n) % n);
        }
        if (s.type != StepType::Rest && i > 0 && rnd(g.seed, i, kRest) < 0.2 * T * T)
            s.type = StepType::Rest;
        if (s.type == StepType::Rest && rnd(g.seed, i, kFill) < 0.3 * T) {
            s.type = StepType::Play;
            s.chop = int16_t(std::min(n - 1, int(rnd(g.seed, i, kFillChop) * n)));
        }
    }

    // a Hold goes on with whatever chop the step before it played
    for (int i = 1; i < steps; ++i)
        if (out[size_t(i)].type == StepType::Hold) out[size_t(i)].chop = out[size_t(i) - 1].chop;

    // pitch, stretch, reverse for the steps that play
    for (int i = 0; i < steps; ++i) {
        SeqStep& s = out[size_t(i)];
        if (s.type != StepType::Play) continue;
        if (g.pitchRange > 0 && rnd(g.seed, i, kPitchOn) < g.pitchChance)
            s.pitch = int8_t(std::clamp(pickInterval(rnd(g.seed, i, kPitchVal), std::min(g.pitchRange, 24)), -24, 24));
        s.stretch = rnd(g.seed, i, kStretch) < g.stretchChance;
        s.reverse = rnd(g.seed, i, kReverse) < g.reverseChance;
    }
    return out;
}

void ChopSequencer::reset()
{
    lastK_ = -0x7fffffffffffffffLL;
    offPpq_ = -1.0;
    lastEnd_ = -1.0;
    current_ = -1;
    noteOn_ = false;
}

int ChopSequencer::process(double ppqStart, double ppqPerSample, int numSamples, const SeqStep* steps, int length,
                           double stepBeats, float gate, Event* out, int maxOut)
{
    int count = 0;
    auto emit = [&](int offset, bool on, const SeqStep& s, int idx) {
        if (count < maxOut) out[count++] = Event{ std::clamp(offset, 0, std::max(0, numSamples - 1)), on, s, idx };
    };
    if (numSamples <= 0 || length <= 0 || steps == nullptr || !(stepBeats > 0.0) || !(ppqPerSample > 0.0)) return 0;
    const double ppqEnd = ppqStart + ppqPerSample * double(numSamples);
    const double eps = 1e-7;
    auto offsetOf = [&](double ppq) { return int(std::floor((ppq - ppqStart) / ppqPerSample + 0.5)); };

    // the host jumped (loop, locate): stop the note, start counting again from here
    if (lastEnd_ >= 0.0 && std::abs(ppqStart - lastEnd_) > std::max(1e-6, ppqPerSample * 2.0)) {
        if (noteOn_) emit(0, false, SeqStep{}, current_);
        noteOn_ = false;
        offPpq_ = -1.0;
        lastK_ = -0x7fffffffffffffffLL;
    }
    lastEnd_ = ppqEnd;

    const double L = stepBeats;
    for (long long k = (long long)std::ceil(ppqStart / L - eps); double(k) * L < ppqEnd - eps; ++k) {
        if (k == lastK_) continue;
        const double at = double(k) * L;
        if (noteOn_ && offPpq_ >= 0.0 && offPpq_ < at - eps) {        // gate ends before this step
            emit(offsetOf(std::max(offPpq_, ppqStart)), false, SeqStep{}, current_);
            noteOn_ = false;
        }
        const int idx = int(((k % length) + length) % length);
        const SeqStep& s = steps[idx];
        const int off = offsetOf(std::max(at, ppqStart));
        if (s.type == StepType::Rest) {
            if (noteOn_) emit(off, false, s, idx);
            noteOn_ = false;
        } else if (s.type == StepType::Play) {
            if (noteOn_) emit(off, false, s, idx);
            emit(off, true, s, idx);
            noteOn_ = true;
            int run = 1;
            while (run < length && steps[(idx + run) % length].type == StepType::Hold) ++run;
            offPpq_ = gate < 0.999f ? (double(k + run - 1) + double(std::max(gate, 0.01f))) * L : -1.0;
        }
        current_ = idx;
        lastK_ = k;
    }
    if (noteOn_ && offPpq_ >= 0.0 && offPpq_ < ppqEnd - eps) {
        emit(offsetOf(std::max(offPpq_, ppqStart)), false, SeqStep{}, current_);
        noteOn_ = false;
    }
    std::stable_sort(out, out + count, [](const Event& a, const Event& b) { return a.offset < b.offset; });
    return count;
}

} // namespace sqs
