// SQRT sampler - offline checks of the Paula model and a demo render.
//   engine_test [output_dir]
#include "sampler_engine.h"
#include "chop_sequencer.h"
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

using namespace sqs;

static int failures = 0;
#define CHECK(cond, ...) do { if (!(cond)) { ++failures; std::printf("FAIL: " __VA_ARGS__); std::printf("\n"); } else { std::printf("ok:   " __VA_ARGS__); std::printf("\n"); } } while (0)

static void writeWav(const std::string& path, const std::vector<float>& L, const std::vector<float>& R, int rate)
{
    FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) { std::printf("cannot write %s\n", path.c_str()); return; }
    const uint32_t n = uint32_t(L.size()), dataBytes = n * 4;
    auto u32 = [&](uint32_t v) { std::fwrite(&v, 4, 1, f); };
    auto u16 = [&](uint16_t v) { std::fwrite(&v, 2, 1, f); };
    std::fwrite("RIFF", 1, 4, f); u32(36 + dataBytes); std::fwrite("WAVEfmt ", 1, 8, f);
    u32(16); u16(1); u16(2); u32(uint32_t(rate)); u32(uint32_t(rate) * 4); u16(4); u16(16);
    std::fwrite("data", 1, 4, f); u32(dataBytes);
    for (uint32_t i = 0; i < n; ++i) {
        for (float s : { L[i], R[i] }) {
            const int v = int(std::lround(std::max(-1.0f, std::min(1.0f, s)) * 32767.0f));
            u16(uint16_t(int16_t(v)));
        }
    }
    std::fclose(f);
}

// single-cycle looped waveform written straight into Amiga sample memory
static std::shared_ptr<AmigaSample> cycleSample(int len, int repeats, bool square = false)
{
    auto s = std::make_shared<AmigaSample>();
    s->data.assign(2, 0);
    for (int r = 0; r < repeats; ++r)
        for (int i = 0; i < len; ++i) {
            const double ph = 2.0 * M_PI * i / len;
            s->data.push_back(int8_t(square ? (i < len / 2 ? 100 : -100) : std::lround(100.0 * std::sin(ph))));
        }
    s->words = uint32_t(s->data.size() / 2);
    s->rate = kPaulaClockPAL / 428.0;
    return s;
}

static double toneLevel(const std::vector<float>& x, size_t from, double freq, double fs)
{
    // Hann-windowed single-bin DFT, amplitude
    double re = 0, im = 0, wsum = 0;
    const size_t N = x.size() - from;
    for (size_t i = 0; i < N; ++i) {
        const double w = 0.5 - 0.5 * std::cos(2 * M_PI * i / (N - 1));
        const double ph = 2 * M_PI * freq * double(i) / fs;
        re += x[from + i] * w * std::cos(ph);
        im -= x[from + i] * w * std::sin(ph);
        wsum += w;
    }
    return 2.0 * std::sqrt(re * re + im * im) / wsum;
}

static std::vector<float> renderMono(SamplerEngine& e, int n)
{
    std::vector<float> L(static_cast<size_t>(n)), R(static_cast<size_t>(n));
    e.render(L.data(), R.data(), n);
    for (int i = 0; i < n; ++i) L[size_t(i)] += R[size_t(i)];
    return L;
}

// in-place radix-2 FFT (n = power of two)
static void fft(std::vector<double>& re, std::vector<double>& im)
{
    const size_t n = re.size();
    for (size_t i = 1, j = 0; i < n; ++i) {
        size_t bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) { std::swap(re[i], re[j]); std::swap(im[i], im[j]); }
    }
    for (size_t len = 2; len <= n; len <<= 1) {
        const double a = -2.0 * M_PI / double(len);
        for (size_t i = 0; i < n; i += len)
            for (size_t k = 0; k < len / 2; ++k) {
                const double wr = std::cos(a * double(k)), wi = std::sin(a * double(k));
                const size_t u = i + k, v = i + k + len / 2;
                const double xr = re[v] * wr - im[v] * wi, xi = re[v] * wi + im[v] * wr;
                re[v] = re[u] - xr; im[v] = im[u] - xi;
                re[u] += xr; im[u] += xi;
            }
    }
}

// harmonic-to-noise ratio below 6 kHz of a steady tone at f0 (65536 samples from 'from')
static double hnrDb(const std::vector<float>& x, size_t from, double f0, double fs)
{
    const size_t N = 65536;
    std::vector<double> re(N), im(N, 0.0);
    for (size_t i = 0; i < N; ++i) re[i] = x[from + i] * (0.5 - 0.5 * std::cos(2 * M_PI * double(i) / double(N - 1)));
    fft(re, im);
    double h = 0, r = 0;
    for (size_t k = 1; k < N / 2; ++k) {
        const double f = double(k) * fs / double(N);
        if (f >= 6000.0) break;
        const double e = re[k] * re[k] + im[k] * im[k];
        const double nearest = std::round(f / f0);
        (nearest >= 1 && std::fabs(f - nearest * f0) < 4.0 ? h : r) += e;
    }
    return 10.0 * std::log10(h / std::max(1e-20, r));
}

// same, for a set of partials (a chord)
static double hnrPartialsDb(const std::vector<float>& x, size_t from, const std::vector<double>& partials, double fs)
{
    const size_t N = 65536;
    std::vector<double> re(N), im(N, 0.0);
    for (size_t i = 0; i < N; ++i) re[i] = x[from + i] * (0.5 - 0.5 * std::cos(2 * M_PI * double(i) / double(N - 1)));
    fft(re, im);
    double h = 0, r = 0;
    for (size_t k = 1; k < N / 2; ++k) {
        const double f = double(k) * fs / double(N);
        if (f >= 6000.0) break;
        if (f < 40.0) continue;
        const double e = re[k] * re[k] + im[k] * im[k];
        bool near = false;
        for (double q : partials) near |= std::fabs(f - q) < 4.0;
        (near ? h : r) += e;
    }
    return 10.0 * std::log10(h / std::max(1e-20, r));
}

static double rms(const std::vector<float>& x, size_t a, size_t b)
{
    double s = 0; for (size_t i = a; i < b; ++i) s += double(x[i]) * x[i];
    return std::sqrt(s / double(std::max<size_t>(1, b - a)));
}

int main(int argc, char** argv)
{
    const std::string outDir = argc > 1 ? argv[1] : ".";
    const double fs = 48000.0;

    // ---- 0. Paula channel state machine ----------------------------------
    {
        // words: 0x0A0B, 0x1A1B, 0x2A2B ; LEN 3, loop on itself
        std::vector<int8_t> mem = { 0x0A, 0x0B, 0x1A, 0x1B, 0x2A, 0x2B };
        PaulaChannel ch; ch.init(0, nullptr, nullptr); ch.setClock(kPaulaClockPAL, fs, kLineCckPAL); ch.reset();
        ch.setMemory(mem.data(), 3);
        ch.writeLC(0); ch.writeLEN(3); ch.writePER(1000); ch.writeVOL(64);
        ch.dmaOn();
        std::vector<int> seq; int last = 0; float tmp; int firstAt = -1;
        for (int i = 0; i < 4000 && seq.size() < 9; ++i) {
            ch.renderBlock(&tmp, 1);
            if (ch.rawSample() != last) { last = ch.rawSample(); seq.push_back(last); if (firstAt < 0) firstAt = i; }
        }
        const std::vector<int> expect = { 0x1A, 0x1B, 0x2A, 0x2B, 0x0A, 0x0B, 0x1A, 0x1B, 0x2A };
        CHECK(seq == expect, "DMA start skips the first word, then the block loops in full (first sample after %.0f us)", firstAt * 1e6 / fs);
        CHECK(firstAt * 1e6 / fs > 60.0 && firstAt * 1e6 / fs < 160.0, "start latency is 1-2 scanlines (64-128 us)");
    }
    {
        // DMA starvation: one word per scanline (227 CCK) cannot feed period 113 (226 CCK per word)
        std::vector<int8_t> mem(2 * 4096);
        for (size_t i = 0; i < mem.size(); ++i) mem[i] = int8_t((i / 2) & 0x7F);
        auto repeats = [&](int period) {
            PaulaChannel ch; ch.init(1, nullptr, nullptr); ch.setClock(kPaulaClockPAL, fs, kLineCckPAL); ch.reset();
            ch.setMemory(mem.data(), 4096);
            ch.writeLC(0); ch.writeLEN(4096); ch.writePER(period); ch.writeVOL(64); ch.dmaOn();
            std::vector<float> o(4800); ch.renderBlock(o.data(), 4800);
            return ch.starvedWords();
        };
        const auto r114 = repeats(114), r113 = repeats(113), r100 = repeats(100);
        CHECK(r114 == 0 && r113 > 0 && r100 > r113, "DMA starvation: period 114 -> %llu repeated words, 113 -> %llu, 100 -> %llu (in 0.1 s)",
              (unsigned long long) r114, (unsigned long long) r113, (unsigned long long) r100);
    }
    {
        // volume is PWM: the average is sample * vol / 64
        std::vector<int8_t> mem(64, 100);
        PaulaChannel ch; ch.init(2, nullptr, nullptr); ch.setClock(kPaulaClockPAL, fs, kLineCckPAL); ch.reset();
        ch.setMemory(mem.data(), 32);
        ch.writeLC(0); ch.writeLEN(32); ch.writePER(300); ch.writeVOL(21); ch.dmaOn();
        std::vector<float> o(48000); ch.renderBlock(o.data(), 48000);
        double mean = 0; for (size_t i = 24000; i < o.size(); ++i) mean += o[i]; mean /= 24000.0;
        const double expect = 100.0 / 128.0 * 21.0 / 64.0;
        CHECK(std::fabs(mean - expect) < 0.002, "PWM volume 21/64: mean %.4f (expected %.4f)", mean, expect);
    }
    {
        // volume written once per scanline (Copper fades): the output follows it smoothly, with
        // no pulse when a write lands next to a PWM edge
        std::vector<int8_t> mem(2 * 4096, 100);
        PaulaChannel ch; ch.init(3, nullptr, nullptr); ch.setClock(kPaulaClockPAL, fs, kLineCckPAL); ch.reset();
        ch.setMemory(mem.data(), 4096);
        ch.writeLC(0); ch.writeLEN(4096); ch.writePER(300); ch.writeVOL(32); ch.dmaOn();
        const double spl = fs / 15625.0;
        double acc = 0.0; int line = 0;
        std::vector<float> o; float x = 0.0f;
        for (int i = 0; i < 48000; ++i) {
            ch.renderBlock(&x, 1); o.push_back(x);
            acc += 1.0;
            while (acc >= spl) { acc -= spl; ++line; ch.writeVOL(int(std::lround(32.0 + 31.0 * std::sin(2.0 * M_PI * line / 400.0)))); }
        }
        double worst = 0.0;
        for (size_t i = 4800; i + 3 < o.size(); ++i) worst = std::max(worst, double(std::fabs(o[i + 3] - 3.0f * o[i + 2] + 3.0f * o[i + 1] - o[i])));
        CHECK(worst < 0.03, "volume written every scanline: no pulses (largest 3rd difference %.4f)", worst);
    }

    // ---- 1. period -> frequency, ProTracker table -------------------------
    {
        SamplerEngine e; EngineParams p;
        p.model = AmigaModel::A1200; p.sustain = 1.0f; p.loop = true; p.loopStart = 0; p.loopEnd = 1;
        e.setParams(p); e.prepare(fs); e.setSample(cycleSample(32, 1, true));
        e.noteOn(60, 127);                  // root key = C-2 = period 428
        auto y = renderMono(e, int(fs));
        // count rising zero crossings over the last 0.9 s
        int zc = 0; size_t first = 0, last = 0;
        for (size_t i = size_t(fs * 0.1); i + 1 < y.size(); ++i)
            if (y[i] <= 0 && y[i + 1] > 0) { if (!zc) first = i; last = i; ++zc; }
        const double f = (zc - 1) * fs / double(last - first);
        const double expect = kPaulaClockPAL / 428.0 / 32.0;   // 259.03 Hz
        CHECK(std::fabs(f - expect) < 0.05, "C-2 period 428, 32-byte cycle: %.3f Hz (expected %.3f)", f, expect);
        CHECK(e.channelPeriod(0) == 428, "channel 0 period %d", e.channelPeriod(0));

        e.killAll(); e.noteOn(72, 127);   // C-3 -> 214
        e.render(y.data(), y.data(), 2000);
        int ch = -1; for (int c = 0; c < 4; ++c) if (e.channelPeriod(c) == 214) ch = c;
        CHECK(ch >= 0, "C-3 uses period 214");
        e.killAll(); e.noteOn(48 - 12, 127);   // two octaves below root: C-0 extended -> 1712
        e.render(y.data(), y.data(), 2000);
        ch = -1; for (int c = 0; c < 4; ++c) if (e.channelPeriod(c) == 1712) ch = c;
        CHECK(ch >= 0, "C-0 (extended range) uses period 1712");
        e.killAll(); e.noteOn(60 + 30, 127);   // F#-4, above B-3: F#-3's period 151, every 2nd byte
        e.render(y.data(), y.data(), 2000);
        ch = -1; for (int c = 0; c < 4; ++c) if (e.channelPeriod(c) == 151 && e.channelSkip(c) == 1) ch = c;
        CHECK(ch >= 0, "F#-4 (above B-3) uses period 151 with SKIP 1");
    }

    // ---- 2. zero-order-hold images must be there (no interpolation) ------
    {
        SamplerEngine e; EngineParams p;
        p.model = AmigaModel::A1200; p.ledFilter = false;
        e.setParams(p); e.prepare(fs); e.setSample(cycleSample(16, 1));
        e.noteOn(72, 127);                                     // period 214 -> 16574 Hz step rate
        auto y = renderMono(e, int(fs));
        const double step = kPaulaClockPAL / 214.0, f0 = step / 16.0;
        const double a0 = toneLevel(y, size_t(fs * 0.2), f0, fs);
        const double a1 = toneLevel(y, size_t(fs * 0.2), step - f0, fs);
        const double a2 = toneLevel(y, size_t(fs * 0.2), step + f0, fs);
        auto sincdb = [&](double f) { const double x = M_PI * f / step; return 20 * std::log10(std::fabs(std::sin(x) / x)); };
        const double e1 = sincdb(step - f0) - sincdb(f0), e2 = sincdb(step + f0) - sincdb(f0);
        const double m1 = 20 * std::log10(a1 / a0), m2 = 20 * std::log10(a2 / a0);
        CHECK(std::fabs(m1 - e1) < 0.5, "image at %.0f Hz: %.2f dB (ZOH theory %.2f dB)", step - f0, m1, e1);
        CHECK(std::fabs(m2 - e2) < 0.5, "image at %.0f Hz: %.2f dB (ZOH theory %.2f dB)", step + f0, m2, e2);
        // an alias frequency that a host-grid hold would create but true Paula doesn't
        // the image at 2*step - f0 (32.1 kHz) is above the host Nyquist: rendering the
        // staircase on the host grid would fold it to fs - 32.1k = 15.9 kHz. With minBLEP it must vanish.
        const double folded = fs - (2 * step - f0);
        const double bad = toneLevel(y, size_t(fs * 0.2), folded, fs);
        const double theory = sincdb(2 * step - f0) - sincdb(f0);
        CHECK(20 * std::log10(bad / a0) < theory - 30.0, "folded image at %.0f Hz: %.1f dB (would be %.1f dB without band-limiting)", folded, 20 * std::log10(bad / a0), theory);
    }

    // ---- 3. A500 / LED filter response ------------------------------------
    {
        AmigaOutputStage st; st.prepare(fs, AmigaModel::A500); st.setLED(true);
        auto gainAt = [&](double f) {
            st.reset(); double pk = 0;
            for (int i = 0; i < int(fs); ++i) { float l = float(std::sin(2 * M_PI * f * i / fs)), r = l; st.processBlock(&l, &r, 1); if (i > fs / 2) pk = std::max(pk, double(std::fabs(l))); }
            return 20 * std::log10(pk);
        };
        const double g1 = gainAt(1000), g3 = gainAt(3090.5), g10 = gainAt(10000);
        std::printf("      A500+LED: 1 kHz %.2f dB, 3.09 kHz %.2f dB, 10 kHz %.2f dB\n", g1, g3, g10);
        // analogue reference: RC (4421 Hz) x Sallen-Key (3090.5 Hz, Q 0.66)
        auto ref = [](double f) {
            const double rc = 1.0 / std::sqrt(1 + std::pow(f / 4420.97, 2));
            const double w = f / 3090.533, q = 0.660225;
            const double sk = 1.0 / std::sqrt(std::pow(1 - w * w, 2) + std::pow(w / q, 2));
            return 20 * std::log10(rc * sk);
        };
        CHECK(std::fabs(g1 - ref(1000)) < 0.3 && std::fabs(g3 - ref(3090.5)) < 0.5, "A500+LED matches the analogue circuit (ref %.2f / %.2f dB)", ref(1000), ref(3090.5));
    }

    // ---- 4. demo: pad sample, chords, stretch toggled live ----------------
    {
        SourceAudio src; src.rate = 44100.0;
        const int n = int(src.rate * 3.0);
        src.mono.resize(size_t(n));
        const double fr[] = { 130.81, 130.81 * 1.004, 130.81 * 0.997, 261.6 * 1.002 };
        for (int i = 0; i < n; ++i) {
            double t = i / src.rate, v = 0;
            for (double f : fr) { double ph = std::fmod(f * t, 1.0); v += (2 * ph - 1) * 0.25; }
            v *= (1.0 - std::exp(-t * 8.0)) * (0.7 + 0.3 * std::sin(2 * M_PI * 0.7 * t));
            src.mono[size_t(i)] = float(v);
        }
        struct Variant { const char* name; ResampleQuality q; int bits; StretchMode sm; bool led; AmigaModel m; PlayMode pm; };
        const Variant vars[] = {
            { "demo_a500_hard",    ResampleQuality::Clean, 8, StretchMode::Hard,   false, AmigaModel::A500,  PlayMode::Normal },
            { "demo_a1200_smooth", ResampleQuality::Clean, 8, StretchMode::Smooth, false, AmigaModel::A1200, PlayMode::Normal },
            { "demo_grain_led",    ResampleQuality::Raw,   8, StretchMode::Grain,  true,  AmigaModel::A500,  PlayMode::Normal },
            { "demo_s950_12bit",   ResampleQuality::Clean, 12, StretchMode::Grain,  false, AmigaModel::A500,  PlayMode::Normal },
            { "demo_trigger",      ResampleQuality::Clean, 8, StretchMode::Hard,   false, AmigaModel::A500,  PlayMode::Trigger },
        };
        for (const auto& var : vars) {
            BuildSettings bs; bs.samplePeriod = 428; bs.quality = var.q; bs.bits = var.bits;
            auto smp = buildAmigaSample(src, bs);
            SamplerEngine e; EngineParams p;
            p.model = var.m; p.ledFilter = var.led; p.stretchMode = var.sm; p.playMode = var.pm;
            p.loop = true; p.loopStart = 0.3f; p.loopEnd = 1.0f;
            p.attack = 0.15f; p.release = 1.0f; p.sustain = 0.8f;
            p.grainMs = 80.0f; p.stretchSpeed = 0.25f;
            p.grainCount = 6; p.sprayMs = 40.0f; p.direction = GrainDirection::PingPong;
            const std::string name = var.name;
            if (name == "demo_s950_12bit") { p.cutoff = 55; p.resonance = 0.5f; p.direction = GrainDirection::Backward; }
            if (name == "demo_trigger") { p.attack = 0.0f; p.release = 0.05f; }
            e.setParams(p); e.prepare(fs); e.setSample(smp);
            auto slices = std::make_shared<std::vector<uint32_t>>(computeSlices(*smp, SliceMode::Regular, 8, 0.5f, -30.0f, {}));
            e.setSlices(slices);
            const int total = int(fs * 12.0);
            std::vector<float> L(static_cast<size_t>(total)), R(static_cast<size_t>(total));
            const int chord[] = { 48, 55, 60, 63 };
            const int chordCount = var.sm == StretchMode::Smooth ? 2 : 4;
            const auto t0 = std::chrono::steady_clock::now();
            int pos = 0;
            auto run = [&](double untilSec) {
                const int until = int(untilSec * fs);
                while (pos < until) { const int b = std::min(256, until - pos); e.render(&L[size_t(pos)], &R[size_t(pos)], b); pos += b; }
            };
            int maxGrains = 0;
            if (var.pm == PlayMode::Trigger) {
                // play the 8 slices as a pattern, twice, then with stretch on
                for (int rep = 0; rep < 3; ++rep) {
                    if (rep == 2) { p.stretchOn = true; e.setParams(p); }
                    for (int k = 0; k < 8; ++k) {
                        e.noteOn(60 + ((k * 3) % 8), 110);
                        run(pos / fs + 0.35); e.noteOff(60 + ((k * 3) % 8));
                        run(pos / fs + 0.05);
                    }
                }
                run(12.0);
            } else {
                for (int k = 0; k < chordCount; ++k) e.noteOn(chord[k], 100);
                run(3.0); p.stretchOn = true;  e.setParams(p);   // live on
                run(4.5); e.requestCursor(0.15f);                 // click on the waveform
                run(6.0); e.pitchBend(-0.5f);
                for (int k = 0; k < 4; ++k) maxGrains = std::max(maxGrains, e.vis().vo[k].grains.load());
                run(7.5); p.stretchOn = false; e.setParams(p);   // live off
                run(9.0); e.allNotesOff();
                run(12.0);
            }
            const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
            double peak = 0; bool finite = true;
            for (int i = 0; i < total; ++i) { peak = std::max(peak, double(std::max(std::fabs(L[size_t(i)]), std::fabs(R[size_t(i)])))); finite &= std::isfinite(L[size_t(i)]) && std::isfinite(R[size_t(i)]); }
            CHECK(finite && peak > 0.05 && peak < 1.2, "%s: peak %.2f, CPU %.2f%% of one core%s", var.name, peak, 100.0 * secs / 12.0,
                  var.sm == StretchMode::Grain ? (" , grains visible " + std::to_string(maxGrains)).c_str() : "");
            writeWav(outDir + "/" + var.name + ".wav", L, R, int(fs));
        }
        {
            BuildSettings bs; bs.samplePeriod = 428;
            auto smp = buildAmigaSample(src, bs);
            const auto a8 = computeSlices(*smp, SliceMode::Regular, 8, 0.5f, -30.0f, {});
            const auto am = computeSlices(*smp, SliceMode::Manual, 0, 0.5f, -30.0f, { 0.5f, 0.25f });
            CHECK(a8.size() == 8 && a8.front() == 1 && am.size() == 3, "slices: regular 8 -> %zu, manual 2 markers -> %zu", a8.size(), am.size());
        }
        {
            // auto slicing on a sample made of 6 separate hits
            SourceAudio hits; hits.rate = 44100.0; hits.mono.assign(size_t(44100 * 3), 0.0f);
            for (int h = 0; h < 6; ++h)
                for (int i = 0; i < 6000; ++i)
                    hits.mono[size_t(h * 20000 + 3000 + i)] = float(std::sin(i * 0.05 * (h + 1)) * std::exp(-i / 1500.0));
            BuildSettings bs; bs.samplePeriod = 214;
            auto smp = buildAmigaSample(hits, bs);
            const auto au = computeSlices(*smp, SliceMode::Auto, 0, 0.5f, -30.0f, {});
            CHECK(au.size() == 7, "auto slicing finds the 6 hits (+ start): %zu slices", au.size());
        }
        {
            // threshold: hits at 0, -6, -12, -18, -24, -30 dB
            SourceAudio hits; hits.rate = 44100.0; hits.mono.assign(size_t(44100 * 3), 0.0f);
            for (int h = 0; h < 6; ++h)
                for (int i = 0; i < 6000; ++i)
                    hits.mono[size_t(h * 20000 + 3000 + i)] = float(std::pow(0.5, h) * std::sin(i * 0.05) * std::exp(-i / 1500.0));
            BuildSettings bs; bs.samplePeriod = 214;
            auto smp = buildAmigaSample(hits, bs);
            const auto t9  = computeSlices(*smp, SliceMode::Auto, 0, 0.5f, -9.0f, {});
            const auto t21 = computeSlices(*smp, SliceMode::Auto, 0, 0.5f, -21.0f, {});
            const auto t40 = computeSlices(*smp, SliceMode::Auto, 0, 0.5f, -40.0f, {});
            CHECK(t9.size() == 3 && t21.size() == 5 && t40.size() == 7,
                  "auto threshold -9 / -21 / -40 dB -> %zu / %zu / %zu slices (expected 3 / 5 / 7)", t9.size(), t21.size(), t40.size());
        }
        {
            // chop ends: a steady tone cut in 4 chops; chop 1 ends a quarter of the way to chop 2
            SourceAudio tone; tone.rate = 44100.0; tone.mono.resize(size_t(44100 * 2));
            for (size_t i = 0; i < tone.mono.size(); ++i) tone.mono[i] = float(0.8 * std::sin(double(i) * 0.06));
            BuildSettings bs; bs.samplePeriod = 214;
            auto smp = buildAmigaSample(tone, bs);
            const auto st = computeSlices(*smp, SliceMode::Regular, 4, 0.5f, -30.0f, {});
            auto playLen = [&](std::shared_ptr<const std::vector<uint32_t>> ends) {
                SamplerEngine e; EngineParams p;
                p.playMode = PlayMode::Trigger; p.oneShot = true; p.attack = 0.0f; p.sustain = 1.0f; p.release = 0.0f;
                p.rootKey = 60; p.loop = false;
                e.setParams(p); e.prepare(fs); e.setSample(smp);
                e.setSlices(std::make_shared<std::vector<uint32_t>>(st), ends);
                e.noteOn(61, 127);            // chop 2 (index 1)
                std::vector<float> L(static_cast<size_t>(fs)), R(static_cast<size_t>(fs));
                e.render(L.data(), R.data(), int(L.size()));
                int last = 0;
                for (int i = 0; i < int(L.size()); ++i) if (std::fabs(L[size_t(i)]) > 0.01f) last = i;
                return double(last) / fs;
            };
            const double full = playLen(nullptr);
            auto ends = std::make_shared<std::vector<uint32_t>>(st.size(), 0u);
            (*ends)[1] = st[1] + (st[2] - st[1]) / 4;
            const double cut = playLen(ends);
            (*ends)[1] = st[3] + 100;          // past the next chop: allowed
            const double longer = playLen(ends);
            (*ends)[1] = st[1];                // not after the start: ignored
            const double same = playLen(ends);
            const double chopSec = double(st[2] - st[1]) * 2.0 / smp->rate;
            CHECK(std::fabs(full - chopSec) < 0.02 && std::fabs(cut - chopSec / 4.0) < 0.02
                  && longer > chopSec * 1.9 && std::fabs(same - full) < 0.005,
                  "chop ends: default %.3f s (chop %.3f), end at 1/4 %.3f s, end past the next chop %.3f s, invalid end %.3f s",
                  full, chopSec, cut, longer, same);
        }
    }


    // ---- 5. mono output, voices, gate / one shot, ping-pong ----------------
    {
        SamplerEngine e; EngineParams p; p.sustain = 1.0f;
        e.setParams(p); e.prepare(fs); e.setSample(cycleSample(32, 40));
        e.noteOn(48, 100); e.noteOn(55, 100); e.noteOn(60, 100);
        std::vector<float> L(4800), R(4800);
        e.render(L.data(), R.data(), 4800);
        CHECK(L == R && rms(L, 0, L.size()) > 0.01, "mono output: left == right");
        CHECK(e.activeVoices() == 3, "voices 4: three notes -> %d voices", e.activeVoices());
        p.maxVoices = 1; e.setParams(p);
        e.noteOn(48, 100); e.noteOn(55, 100); e.noteOn(60, 100);
        e.render(L.data(), R.data(), 4800);
        CHECK(e.activeVoices() == 1, "voices 1: three notes -> %d voice", e.activeVoices());
        p.maxVoices = 2; e.setParams(p);
        e.noteOn(48, 100); e.noteOn(55, 100); e.noteOn(60, 100);
        e.render(L.data(), R.data(), 4800);
        CHECK(e.activeVoices() == 2, "voices 2: three notes -> %d voices", e.activeVoices());
    }
    {
        // 32 * 200 bytes at period 428 = 0.77 s; note off after 50 ms
        auto play = [&](bool oneShot, bool loop) {
            SamplerEngine e; EngineParams p;
            p.attack = 0.0f; p.sustain = 1.0f; p.release = 0.02f; p.oneShot = oneShot; p.loop = loop;
            e.setParams(p); e.prepare(fs); e.setSample(cycleSample(32, 200));
            e.noteOn(60, 127);
            std::vector<float> y = renderMono(e, int(fs * 0.05));
            e.noteOff(60);
            const auto rest = renderMono(e, int(fs * 1.45));
            y.insert(y.end(), rest.begin(), rest.end());
            return std::make_pair(y, e.activeVoices());
        };
        const auto gate = play(false, false), shot = play(true, true);
        const double g = rms(gate.first, size_t(fs * 0.3), size_t(fs * 0.4));
        const double s1 = rms(shot.first, size_t(fs * 0.3), size_t(fs * 0.4));
        const double s2 = rms(shot.first, size_t(fs * 1.2), size_t(fs * 1.5));
        CHECK(g < 1e-3 && s1 > 0.05, "gate stops at note off (%.4f), one shot keeps playing (%.3f)", g, s1);
        CHECK(s2 < 1e-3 && shot.second == 0, "one shot ignores the loop and ends with the sample (%.4f, %d voices left)", s2, shot.second);
    }
    {
        // END without a loop: Gate (key held) and One shot both stop at END; with the loop, END is the loop end
        auto play = [&](bool oneShot, bool loop, double holdSecs) {
            SamplerEngine e; EngineParams p;
            p.attack = 0.0f; p.sustain = 1.0f; p.release = 0.02f; p.oneShot = oneShot; p.loop = loop;
            p.loopStart = 0.25f; p.loopEnd = 0.5f;
            e.setParams(p); e.prepare(fs); e.setSample(cycleSample(32, 200));   // 0.77 s, END at 0.385 s
            e.noteOn(60, 127);
            std::vector<float> y; float hi = 0.0f;
            for (int i = 0; i < int(fs * 1.2) / 64; ++i) {
                if (i == int(fs * holdSecs) / 64) e.noteOff(60);
                const auto b = renderMono(e, 64);
                y.insert(y.end(), b.begin(), b.end());
                for (int k = 0; k < 4; ++k) hi = std::max(hi, e.vis().ch[k].play.load());
            }
            return std::make_pair(y, hi);
        };
        const auto gate = play(false, false, 1.1), shot = play(true, false, 0.05), looped = play(false, true, 1.1);
        const double gBefore = rms(gate.first, size_t(fs * 0.30), size_t(fs * 0.37)), gAfter = rms(gate.first, size_t(fs * 0.42), size_t(fs * 1.0));
        const double sBefore = rms(shot.first, size_t(fs * 0.30), size_t(fs * 0.37)), sAfter = rms(shot.first, size_t(fs * 0.42), size_t(fs * 1.0));
        const double lLate = rms(looped.first, size_t(fs * 0.9), size_t(fs * 1.0));
        CHECK(gBefore > 0.05 && gAfter < 1e-3 && sBefore > 0.05 && sAfter < 1e-3 && lLate > 0.05 && looped.second < 0.51f,
              "END at 0.5 without the loop: Gate %.3f then %.4f, One shot %.3f then %.4f; with the loop it keeps going (%.3f), never past %.3f",
              gBefore, gAfter, sBefore, sAfter, lLate, looped.second);
    }
    {
        // ping-pong: the play position runs back down inside the loop, without jumping to loop start
        SamplerEngine e; EngineParams p;
        p.sustain = 1.0f; p.loop = true; p.pingPong = true; p.loopStart = 0.5f; p.loopEnd = 1.0f;
        e.setParams(p); e.prepare(fs); e.setSample(cycleSample(32, 100));   // 3200 bytes, 0.39 s
        e.noteOn(60, 127);
        std::vector<float> L(64), R(64);
        float prev = -1.0f, lo = 2.0f; int down = 0, up = 0, jumps = 0;
        for (int i = 0; i < int(fs * 2.0) / 64; ++i) {
            e.render(L.data(), R.data(), 64);
            int c = -1; for (int k = 0; k < 4; ++k) if (e.vis().ch[k].play.load() >= 0.0f) c = k;
            if (c < 0) continue;
            const float f = e.vis().ch[c].play.load();
            if (prev >= 0.0f && i * 64 > fs * 0.4) {
                if (f < prev - 1e-4f) ++down; else if (f > prev + 1e-4f) ++up;
                if (std::fabs(f - prev) > 0.05f) ++jumps;
                lo = std::min(lo, f);
            }
            prev = f;
        }
        CHECK(down > 100 && up > 100 && jumps == 0 && lo > 0.48f,
              "ping-pong loop: %d steps back, %d forward, %d jumps, lowest %.3f", down, up, jumps, lo);
    }

    // ---- 6. time stretch at low speed: steady tone stays clean -------------
    {
        SourceAudio src; src.rate = 44100.0;
        src.mono.resize(size_t(src.rate * 4.0));
        const double f0 = 196.0;
        for (size_t i = 0; i < src.mono.size(); ++i) {
            const double t = double(i) / src.rate; double v = 0.0;
            for (int k = 1; k <= 8; ++k) v += std::sin(2 * M_PI * f0 * k * t + k * 0.7) / k;
            src.mono[i] = float(0.5 * v);
        }
        BuildSettings bs; bs.samplePeriod = 428;
        auto smp = buildAmigaSample(src, bs);
        const StretchMode modes[] = { StretchMode::Hard, StretchMode::Smooth, StretchMode::Grain };
        const char* names[] = { "hard", "smooth", "grain" };
        for (int m = 0; m < 3; ++m) {
            double worst = 1e9;
            for (float sp : { 0.1f, 0.0f }) {
                SamplerEngine e; EngineParams p;
                p.stretchMode = modes[m]; p.loop = true; p.attack = 0.0f; p.sustain = 1.0f;
                p.grainMs = 60.0f; p.grainCount = 4; p.stretchOn = true; p.stretchSpeed = sp; p.sampleStart = 0.3f;
                e.setParams(p); e.prepare(fs); e.setSample(smp);
                e.noteOn(60, 127);
                std::vector<float> y; y.reserve(size_t(fs * 2.5));
                for (int k = 0; k < 10; ++k) { auto b = renderMono(e, int(fs * 0.25)); y.insert(y.end(), b.begin(), b.end()); }
                worst = std::min(worst, hnrDb(y, size_t(fs), f0, fs));
            }
            CHECK(worst > 20.0, "stretch %s at speed 0.1 and 0: harmonics %.1f dB above the noise", names[m], worst);
        }
        {
            // grains at speed 1 and 0.5 (24 ms): in tune, no drift between the grains
            double h[2];
            for (int k = 0; k < 2; ++k) {
                SamplerEngine e; EngineParams p;
                p.stretchMode = StretchMode::Grain; p.loop = true; p.sustain = 1.0f; p.grainMs = 24.0f;
                p.stretchOn = true; p.stretchSpeed = k == 0 ? 1.0f : 0.5f; p.sampleStart = 0.1f;
                e.setParams(p); e.prepare(fs); e.setSample(smp); e.noteOn(60, 127);
                std::vector<float> y; for (int b = 0; b < 8; ++b) { auto c = renderMono(e, int(fs * 0.25)); y.insert(y.end(), c.begin(), c.end()); }
                h[k] = hnrDb(y, size_t(fs * 0.5), f0, fs);
            }
            CHECK(h[0] > 30.0 && h[1] > 30.0, "grain 24 ms at speed 1 / 0.5: harmonics %.1f / %.1f dB above the noise", h[0], h[1]);
        }
    }

    // ---- 6b. short segments below 0.5x: a low note (15 ms period, longer than the
    //          segment) and a chord stay clean, at 24803 Hz on an A1200 -----------
    {
        auto make = [](const std::vector<double>& f0s, double amp) {
            SourceAudio src; src.rate = 44100.0;
            src.mono.resize(size_t(src.rate * 4.0));
            for (size_t i = 0; i < src.mono.size(); ++i) {
                const double t = double(i) / src.rate; double v = 0.0;
                for (double f0 : f0s)
                    for (int k = 1; k <= 6; ++k) v += std::sin(2 * M_PI * f0 * k * t + k * 0.7 + f0) / k;
                src.mono[i] = float(amp * v);
            }
            BuildSettings bs; bs.samplePeriod = 143;
            return buildAmigaSample(src, bs);
        };
        auto partialsOf = [](const std::vector<double>& f0s) {
            std::vector<double> q;
            for (double f0 : f0s) for (int k = 1; k <= 6; ++k) q.push_back(f0 * k);
            return q;
        };
        const std::vector<double> low { 65.41 }, chord { 130.81, 164.81, 196.0 };
        auto lowSmp = make(low, 0.5), chordSmp = make(chord, 0.25);
        const StretchMode modes[] = { StretchMode::Hard, StretchMode::Smooth, StretchMode::Grain };
        const char* names[] = { "hard", "smooth", "grain" };
        const double needLow[] = { 35.0, 20.0, 35.0 }, needChord[] = { 12.0, 12.0, 12.0 };
        for (int m = 0; m < 3; ++m) {
            double worstLow = 1e9, worstChord = 1e9;
            for (float sp : { 0.5f, 0.25f, 0.1f, 0.0f })
                for (int which = 0; which < 2; ++which) {
                    SamplerEngine e; EngineParams p;
                    p.model = AmigaModel::A1200;
                    p.stretchMode = modes[m]; p.loop = true; p.attack = 0.0f; p.sustain = 1.0f;
                    p.grainMs = which == 0 ? 5.0f : 10.0f; p.grainCount = 4;
                    p.stretchOn = true; p.stretchSpeed = sp; p.sampleStart = 0.1f;
                    e.setParams(p); e.prepare(fs); e.setSample(which == 0 ? lowSmp : chordSmp);
                    e.noteOn(60, 127);
                    std::vector<float> y; y.reserve(size_t(fs * 2.0));
                    for (int k = 0; k < 8; ++k) { auto b = renderMono(e, int(fs * 0.25)); y.insert(y.end(), b.begin(), b.end()); }
                    const double h = hnrPartialsDb(y, size_t(fs * 0.5), partialsOf(which == 0 ? low : chord), fs);
                    (which == 0 ? worstLow : worstChord) = std::min(which == 0 ? worstLow : worstChord, h);
                }
            CHECK(worstLow > needLow[m] && worstChord > needChord[m],
                  "stretch %s 0.5x .. 0x: 65 Hz note with 5 ms segments %.1f dB, chord with 10 ms %.1f dB above the noise",
                  names[m], worstLow, worstChord);
        }
    }


    // ---- 6c. splices do not click: Hard (one channel) and Smooth (Copper cross-fades) ----
    {
        SourceAudio src; src.rate = 44100.0;
        src.mono.resize(size_t(src.rate * 3.0));
        for (size_t i = 0; i < src.mono.size(); ++i) {
            const double t = double(i) / src.rate; double v = 0.0;
            for (double f0 : { 130.81, 164.81, 196.00 })
                for (int k = 1; k <= 6; ++k) v += std::sin(2 * M_PI * f0 * k * t + k * 0.7 + f0) / k;
            src.mono[i] = float(0.25 * v);
        }
        BuildSettings bs; bs.samplePeriod = 143;                    // 24803 Hz
        const auto smp = buildAmigaSample(src, bs);
        auto worst3 = [&](bool stretch, StretchMode m, float speed, float len, float grit = 0.0f) {
            SamplerEngine e; EngineParams p;
            p.model = AmigaModel::A1200; p.stretchMode = m; p.hardGrit = grit; p.loop = true; p.maxVoices = 1;
            p.attack = 0.0f; p.sustain = 1.0f; p.grainMs = len; p.stretchOn = stretch; p.stretchSpeed = speed; p.sampleStart = 0.1f;
            e.setParams(p); e.prepare(fs); e.setSample(smp);
            e.noteOn(60, 127);
            const auto y = renderMono(e, int(fs * 2.5));
            double w = 0.0;
            for (size_t i = size_t(fs * 0.5); i + 3 < y.size(); ++i)
                w = std::max(w, double(std::fabs(y[i + 3] - 3.0f * y[i + 2] + 3.0f * y[i + 1] - y[i])));
            return w;
        };
        const double ref = worst3(false, StretchMode::Hard, 1.0f, 50.0f);
        double hard = 0.0, smooth = 0.0, gritty[2] = { 0.0, 0.0 };
        for (float sp : { 0.5f, 0.25f })
            for (float len : { 24.0f, 50.0f }) {
                const double h = worst3(true, StretchMode::Hard, sp, len), sm = worst3(true, StretchMode::Smooth, sp, len);
                const double g5 = worst3(true, StretchMode::Hard, sp, len, 0.5f), g1 = worst3(true, StretchMode::Hard, sp, len, 1.0f);
                if (std::getenv("SQS_VERBOSE")) std::printf("      %.2fx %2.0f ms: Hard %.3f (GRIT 0.5 %.3f, 1 %.3f) Smooth %.3f\n", sp, len, h, g5, g1, sm);
                hard = std::max(hard, h); smooth = std::max(smooth, sm);
                gritty[0] = std::max(gritty[0], g5); gritty[1] = std::max(gritty[1], g1);
            }
        // (version 0.8: Hard 0.41, Smooth 1.9 - every Copper volume write could make a pulse)
        CHECK(hard < 2.5 * ref && smooth < 1.5 * ref, "chord stretched at 0.5x / 0.25x, LENGTH 24 / 50 ms: largest 3rd difference Hard %.3f, Smooth %.3f (plain playback %.3f)",
              hard, smooth, ref);
        CHECK(gritty[0] < 2.5 * ref && gritty[1] < 2.5 * ref, "Hard with GRIT 0.5 / 1 does not click either: largest 3rd difference %.3f / %.3f (plain playback %.3f)",
              gritty[0], gritty[1], ref);
    }

    // ---- 7. pitch knob, also for Trigger slices ------------------------------
    {
        auto periodOf = [&](SamplerEngine& e) { int per = 0; for (int c = 0; c < 4; ++c) if (e.vis().ch[c].period.load() > 0) per = e.vis().ch[c].period.load(); return per; };
        SamplerEngine e; EngineParams p; p.sustain = 1.0f; p.pitch = 12;
        e.setParams(p); e.prepare(fs); e.setSample(cycleSample(32, 40));
        std::vector<float> L(2400), R(2400);
        e.noteOn(60, 100); e.render(L.data(), R.data(), 2400);
        const int up = periodOf(e);
        e.killAll(); p.pitch = -12; e.setParams(p);
        e.noteOn(60, 100); e.render(L.data(), R.data(), 2400);
        const int down = periodOf(e);
        e.killAll(); p.pitch = 7; p.playMode = PlayMode::Trigger; e.setParams(p);
        auto smp = cycleSample(32, 400);
        e.setSample(smp);
        e.setSlices(std::make_shared<std::vector<uint32_t>>(computeSlices(*smp, SliceMode::Regular, 8, 0.5f, -30.0f, {})));
        e.noteOn(62, 100); e.render(L.data(), R.data(), 2400);
        const int trig = periodOf(e);
        CHECK(up == 214 && down == 856 && trig == kPTPeriods[8][12 + 7],
              "pitch +12 -> %d, -12 -> %d, Trigger slice +7 -> %d (expected 214 / 856 / %d)", up, down, trig, int(kPTPeriods[8][19]));
    }

    // ---- 7b. sequencer notes: a chop in Normal mode, with its own pitch, stretch, reverse ----
    {
        auto periodOf = [&](SamplerEngine& e) { int per = 0; for (int c = 0; c < 4; ++c) if (e.vis().ch[c].period.load() > 0) per = e.vis().ch[c].period.load(); return per; };
        SamplerEngine e; EngineParams p; p.sustain = 1.0f; p.pitch = 0; p.playMode = PlayMode::Normal; p.maxVoices = 1;
        e.setParams(p); e.prepare(fs);
        auto smp = cycleSample(32, 400);
        e.setSample(smp);
        const auto st = computeSlices(*smp, SliceMode::Regular, 8, 0.5f, -30.0f, {});
        e.setSlices(std::make_shared<std::vector<uint32_t>>(st));
        std::vector<float> L(2400), R(2400);
        NoteOptions o; o.chop = 3; o.pitch = 12;
        e.noteOn(1000, 100, o); e.render(L.data(), R.data(), 2400);
        const int per = periodOf(e);
        const float pos = e.vis().ch[0].play.load();
        const double c3 = double(st[3]) * 2.0 / double(smp->data.size()), c4 = double(st[4]) * 2.0 / double(smp->data.size());
        e.noteOff(1000); e.killAll();
        o.chop = 5; o.pitch = 0; o.stretch = 1;
        e.noteOn(1000, 100, o); e.render(L.data(), R.data(), 2400);
        const float cur = e.vis().vo[0].cursor.load();
        e.killAll();
        o.speed = 0.5f;                                   // the sequencer's stretch speed
        e.noteOn(1000, 100, o); e.render(L.data(), R.data(), 2400);
        const float curHalf = e.vis().vo[0].cursor.load();
        e.killAll();
        const double c5 = double(st[5]) * 2.0 / double(smp->data.size());
        const double ratio = (curHalf - c5) / std::max(1e-9, double(cur) - c5);
        CHECK(ratio > 0.4 && ratio < 0.6, "sequencer stretch speed 0.5: cursor moves %.2f of the distance at speed 1", ratio);
        o.speed = -1.0f;
        o.chop = 2; o.stretch = 0; o.reverse = 1;
        e.noteOn(1000, 100, o); e.render(L.data(), R.data(), 2400);
        const float rpos = e.vis().ch[0].play.load();
        const double c2 = double(st[2]) * 2.0 / double(smp->data.size());
        CHECK(per == 214 && pos > c3 && pos < c4 && cur >= 0.0f && rpos > c2 && rpos < c3,
              "sequencer note: chop 4 in Normal mode +12 -> period %d at %.3f (chop %.3f..%.3f), stretched cursor %.3f, chop 3 reversed at %.3f",
              per, pos, c3, c4, cur, rpos);
    }

    // ---- 7c. GENERATE: pattern from the chops, temperature, sequencer events ----
    {
        std::vector<double> starts;
        for (int k = 0; k < 8; ++k) starts.push_back(k / 8.0);
        GenSettings g; g.temperature = 0.0f; g.stepBeats = 0.25; g.pitchChance = 0.0f; g.stretchChance = 0.0f; g.reverseChance = 0.0f;
        const auto cold = generatePattern(g, starts, 16.0);
        bool inOrder = cold.size() == 64;
        for (int i = 0; i < 64 && inOrder; ++i) {
            const auto& st = cold[size_t(i)];
            inOrder = (i % 8 == 0) ? (st.type == StepType::Play && st.chop == i / 8) : (st.type == StepType::Hold && st.chop == i / 8);
        }
        auto changes = [&](const std::vector<SeqStep>& v) { int c = 0; for (size_t i = 0; i < v.size(); ++i) c += v[i] != cold[i]; return c; };
        g.temperature = 0.3f; const auto warm = generatePattern(g, starts, 16.0);
        g.temperature = 1.0f; const auto hot = generatePattern(g, starts, 16.0);
        const auto hot2 = generatePattern(g, starts, 16.0);
        g.seed = 2; const auto hotB = generatePattern(g, starts, 16.0);
        g.seed = 1; g.temperature = 0.3f; g.pitchChance = 1.0f; g.pitchRange = 7; g.stretchChance = 0.5f; g.reverseChance = 0.25f;
        const auto spiced = generatePattern(g, starts, 16.0);
        int plays = 0, pitched = 0, maxPitch = 0, str = 0, rev = 0;
        for (const auto& st : spiced) {
            if (st.type != StepType::Play) continue;
            ++plays; pitched += st.pitch != 0; maxPitch = std::max(maxPitch, std::abs(int(st.pitch))); str += st.stretch; rev += st.reverse;
        }
        CHECK(inOrder && changes(warm) > 0 && changes(hot) > changes(warm) && hot == hot2 && hot != hotB
              && pitched == plays && maxPitch <= 7 && str > 0 && str < plays && rev > 0 && rev < str + plays,
              "generate: temperature 0 = chops in order %s, changed steps at 0.3 / 1.0: %d / %d, same seed same pattern, "
              "pitch on %d of %d plays (max %d), stretch %d, reverse %d", inOrder ? "yes" : "no", changes(warm), changes(hot),
              pitched, plays, maxPitch, str, rev);
        CHECK(std::abs(estimateSampleBeats(7.06, 136.0) - 16.0) < 1e-9 && std::abs(estimateSampleBeats(7.06, 120.0) - 16.0) < 1e-9
              && std::abs(estimateSampleBeats(1.0, 120.0) - 2.0) < 1e-9, "sample length in beats: 7.06 s at 136 / 120 BPM -> 16, 1 s at 120 -> 2");

        // events: Play, Hold, Rest, Play at 1/16, 120 BPM, 48 kHz (a step = 6000 samples)
        std::vector<SeqStep> pat(4);
        pat[0].type = StepType::Play; pat[0].chop = 0;
        pat[1].type = StepType::Hold;
        pat[2].type = StepType::Rest;
        pat[3].type = StepType::Play; pat[3].chop = 5; pat[3].pitch = 7;
        auto runSeq = [&](float gate, double startPpq, int blocks) {
            ChopSequencer sq; sq.reset();
            std::vector<std::pair<int, int>> got;      // (absolute sample, +chop+1 for on / -1 for off)
            ChopSequencer::Event ev[16];
            const double pps = 2.0 / 48000.0;
            for (int b = 0; b < blocks; ++b) {
                const int n = sq.process(startPpq + b * 512 * pps, pps, 512, pat.data(), 4, 0.25, gate, ev, 16);
                for (int k = 0; k < n; ++k) got.push_back({ b * 512 + ev[k].offset, ev[k].noteOn ? ev[k].step.chop + 1 : -1 });
            }
            return got;
        };
        const auto full = runSeq(1.0f, 0.0, 46);       // 23552 samples: just under a beat
        const auto half = runSeq(0.5f, 0.0, 46);
        const std::vector<std::pair<int, int>> wantFull { { 0, 1 }, { 12000, -1 }, { 18000, 6 } };
        const std::vector<std::pair<int, int>> wantHalf { { 0, 1 }, { 9000, -1 }, { 18000, 6 }, { 21000, -1 } };
        auto show = [](const std::vector<std::pair<int, int>>& v) { std::string t; for (auto& e : v) t += std::to_string(e.first) + (e.second > 0 ? "+" + std::to_string(e.second - 1) : std::string("off")) + " "; return t; };
        CHECK(full == wantFull && half == wantHalf, "sequencer events, gate 1: %s; gate 0.5: %s", show(full).c_str(), show(half).c_str());
    }

    // ---- 8. new sampling rate while a note sounds: same pitch, same place ----
    {
        SourceAudio src; src.rate = 44100.0; src.mono.resize(size_t(44100 * 3));
        for (size_t i = 0; i < src.mono.size(); ++i) src.mono[i] = float(0.8 * std::sin(2 * M_PI * 220.0 * double(i) / 44100.0));
        BuildSettings b2; b2.samplePeriod = 428;
        BuildSettings b3; b3.samplePeriod = 214;
        auto s2 = buildAmigaSample(src, b2), s3 = buildAmigaSample(src, b3);
        auto freq = [&](std::vector<float> y) {
            // 4 one-pole low-passes at 600 Hz (the Paula images would add zero crossings), then count
            const double a = std::exp(-2 * M_PI * 600.0 / fs);
            for (int k = 0; k < 4; ++k) { double z = 0; for (auto& x : y) { z = (1 - a) * x + a * z; x = float(z); } }
            int zc = 0; size_t first = 0, last = 0;
            for (size_t i = 2400; i + 1 < y.size(); ++i) if (y[i] <= 0 && y[i + 1] > 0) { if (!zc) first = i; last = i; ++zc; }
            return zc > 2 ? (zc - 1) * fs / double(last - first) : 0.0;
        };
        SamplerEngine e; EngineParams p; p.sustain = 1.0f; p.loop = false; p.model = AmigaModel::A1200;
        e.setParams(p); e.prepare(fs); e.setSample(s2);
        e.noteOn(60, 100);
        const auto a = renderMono(e, int(fs * 0.5));
        const float posA = e.vis().ch[0].play.load();
        e.setSample(s3, true);                                 // the rebuilt sample arrives
        const float posB = e.vis().ch[0].play.load();
        const auto b = renderMono(e, int(fs * 0.5));
        const double fa = freq(a), fb = freq(b);
        int per = 0; for (int c = 0; c < 4; ++c) if (e.channelPeriod(c) > 0 && e.vis().ch[c].voice.load() >= 0) per = e.channelPeriod(c);
        CHECK(e.activeVoices() == 1 && std::fabs(fa - 220.0) < 1.0 && std::fabs(fb - 220.0) < 1.0 && per == 214,
              "rate C-2 -> C-3 while playing: %.2f Hz -> %.2f Hz, period %d, voice kept", fa, fb, per);
        CHECK(std::fabs(posA - posB) < 0.02f || posB < 0.0f, "rate change keeps the play position (%.3f -> %.3f)", posA, posB);
        e.setSample(s2, false);                                // a new file: notes stop
        CHECK(e.activeVoices() == 0, "loading another sample stops the notes");
    }

    // ---- 9. reverse ----------------------------------------------------------
    {
        // play position of the sounding channel, sampled every 64 host samples
        auto track = [&](SamplerEngine& e, double secs, float& first, float& lastPos, int& down, int& up, int& jumps, float& lo, float& hi) {
            std::vector<float> L(64), R(64);
            float prev = -1.0f; first = -1.0f; down = up = jumps = 0; lo = 2.0f; hi = -1.0f; lastPos = -1.0f;
            for (int i = 0; i < int(fs * secs) / 64; ++i) {
                e.render(L.data(), R.data(), 64);
                int c = -1; for (int k = 0; k < 4; ++k) if (e.vis().ch[k].play.load() >= 0.0f) c = k;
                if (c < 0) continue;
                const float f = e.vis().ch[c].play.load();
                if (first < 0.0f && i > 4) first = f;
                if (prev >= 0.0f && i > 4) {
                    if (std::fabs(f - prev) > 0.05f) ++jumps;
                    else if (f < prev - 1e-5f) ++down;
                    else if (f > prev + 1e-5f) ++up;
                    lo = std::min(lo, f); hi = std::max(hi, f);
                }
                prev = f; lastPos = f;
            }
        };
        float first, lastPos, lo, hi; int down, up, jumps;
        {
            SamplerEngine e; EngineParams p; p.sustain = 1.0f; p.loop = false; p.reverse = true; p.sampleStart = 0.25f;
            e.setParams(p); e.prepare(fs); e.setSample(cycleSample(32, 100));   // 0.39 s
            e.noteOn(60, 127);
            track(e, 0.6, first, lastPos, down, up, jumps, lo, hi);
            CHECK(first > 0.95f && down > 100 && up == 0 && jumps == 0 && lo > 0.24f && e.activeVoices() == 0,
                  "reverse: from the end (%.3f) down to Start (lowest %.3f), %d steps back, %d forward, then stops", first, lo, down, up);
        }
        {
            SamplerEngine e; EngineParams p; p.sustain = 1.0f; p.loop = true; p.reverse = true; p.loopStart = 0.5f; p.loopEnd = 0.9f;
            e.setParams(p); e.prepare(fs); e.setSample(cycleSample(32, 100));
            e.noteOn(60, 127);
            track(e, 1.5, first, lastPos, down, up, jumps, lo, hi);
            CHECK(first > 0.85f && first < 0.91f && up == 0 && lo > 0.49f && hi < 0.91f && jumps >= 3 && e.activeVoices() == 1,
                  "reverse loop: starts at %.3f, the loop backwards, %.3f..%.3f, %d wraps, %d forward steps", first, lo, hi, jumps, up);
        }
        {
            SamplerEngine e; EngineParams p; p.sustain = 1.0f; p.loop = true; p.reverse = true; p.pingPong = true; p.loopStart = 0.5f; p.loopEnd = 1.0f;
            e.setParams(p); e.prepare(fs); e.setSample(cycleSample(32, 100));
            e.noteOn(60, 127);
            track(e, 2.0, first, lastPos, down, up, jumps, lo, hi);
            CHECK(first > 0.95f && down > 100 && up > 100 && jumps == 0 && lo > 0.48f,
                  "reverse ping-pong: starts at the end going down, %d back, %d forward, %d jumps", down, up, jumps);
        }
        {
            // Trigger slice 3 of 8, reversed: inside the slice, backwards
            SamplerEngine e; EngineParams p; p.sustain = 1.0f; p.playMode = PlayMode::Trigger; p.reverse = true;
            auto smp = cycleSample(32, 400);
            e.setParams(p); e.prepare(fs); e.setSample(smp);
            e.setSlices(std::make_shared<std::vector<uint32_t>>(computeSlices(*smp, SliceMode::Regular, 8, 0.5f, -30.0f, {})));
            e.noteOn(62, 127);
            track(e, 0.3, first, lastPos, down, up, jumps, lo, hi);
            CHECK(first > 0.36f && first <= 0.376f && lo >= 0.249f && up == 0 && down > 30,
                  "reverse slice 3/8: %.3f down to %.3f", first, lo);
        }
        // stretch, reversed: the cursor runs backwards and the tone stays clean
        SourceAudio src; src.rate = 44100.0; src.mono.resize(size_t(src.rate * 4.0));
        for (size_t i = 0; i < src.mono.size(); ++i) {
            const double t = double(i) / src.rate; double v = 0.0;
            for (int k = 1; k <= 8; ++k) v += std::sin(2 * M_PI * 196.0 * k * t + k * 0.7) / k;
            src.mono[i] = float(0.5 * v);
        }
        BuildSettings bs; bs.samplePeriod = 428;
        auto smp = buildAmigaSample(src, bs);
        const StretchMode modes[] = { StretchMode::Hard, StretchMode::Smooth, StretchMode::Grain };
        const char* names[] = { "hard", "smooth", "grain" };
        for (int m = 0; m < 3; ++m) {
            SamplerEngine e; EngineParams p;
            p.stretchMode = modes[m]; p.loop = false; p.attack = 0.0f; p.sustain = 1.0f; p.reverse = true;
            p.grainMs = 24.0f; p.stretchOn = true; p.stretchSpeed = 0.5f;
            e.setParams(p); e.prepare(fs); e.setSample(smp);
            e.noteOn(60, 127);
            std::vector<float> y; float c0 = -1.0f, c1 = -1.0f;
            for (int k = 0; k < 8; ++k) {
                auto b = renderMono(e, int(fs * 0.25)); y.insert(y.end(), b.begin(), b.end());
                if (k == 1) c0 = e.vis().vo[0].cursor.load();
                if (k == 7) c1 = e.vis().vo[0].cursor.load();
            }
            const double h = hnrDb(y, size_t(fs * 0.5), 196.0, fs);
            // the same forwards, for comparison
            SamplerEngine f; p.reverse = false; p.sampleStart = 0.05f;
            f.setParams(p); f.prepare(fs); f.setSample(smp); f.noteOn(60, 127);
            std::vector<float> yf;
            for (int k = 0; k < 8; ++k) { auto b = renderMono(f, int(fs * 0.25)); yf.insert(yf.end(), b.begin(), b.end()); }
            const double hf = hnrDb(yf, size_t(fs * 0.5), 196.0, fs);
            CHECK(c0 > 0.0f && c1 >= 0.0f && c1 < c0 - 0.1f && h > hf - 3.0,
                  "reverse stretch %s at 0.5x: cursor %.3f -> %.3f, harmonics %.1f dB above the noise (forwards %.1f dB)", names[m], c0, c1, h, hf);
        }
    }

    // ---- 10. Affect = Single: every slice with its own pitch / reverse --------
    {
        SamplerEngine e; EngineParams p; p.sustain = 1.0f; p.playMode = PlayMode::Trigger;
        p.sliceAffect = SliceAffect::Single; p.selectedSlice = 0; p.pitch = 0;
        auto smp = cycleSample(32, 400);
        e.setParams(p); e.prepare(fs); e.setSample(smp);
        e.setSlices(std::make_shared<std::vector<uint32_t>>(computeSlices(*smp, SliceMode::Regular, 8, 0.5f, -30.0f, {})));
        auto set = std::make_shared<std::vector<SliceSettings>>(8);
        (*set)[1].pitch = 12;
        (*set)[2].reverse = true;
        (*set)[3].stretch = true; (*set)[3].speed = 0.0f;
        e.setSliceSettings(set);
        std::vector<float> L(9600), R(9600);
        auto periodOf = [&]() { int per = 0; for (int c = 0; c < 4; ++c) if (e.vis().ch[c].period.load() > 0) per = e.vis().ch[c].period.load(); return per; };
        e.noteOn(60, 100); e.render(L.data(), R.data(), 2400); const int p0 = periodOf(); e.killAll();
        e.noteOn(61, 100); e.render(L.data(), R.data(), 2400); const int p1 = periodOf(); e.killAll();
        e.noteOn(62, 100); e.render(L.data(), R.data(), 2400);
        float pos2 = -1.0f; for (int c = 0; c < 4; ++c) pos2 = std::max(pos2, e.vis().ch[c].play.load()); e.killAll();
        e.noteOn(63, 100); e.render(L.data(), R.data(), 9600);
        const float cur3 = e.vis().vo[0].cursor.load() + e.vis().vo[1].cursor.load() + e.vis().vo[2].cursor.load() + e.vis().vo[3].cursor.load() + 3.0f;
        e.killAll();
        // the selected slice follows the knobs live
        p.pitch = -12; e.setParams(p);
        e.noteOn(60, 100); e.render(L.data(), R.data(), 2400); const int p0b = periodOf(); e.killAll();
        CHECK(p0 == 428 && p1 == 214 && pos2 > 0.33f && pos2 < 0.376f && cur3 > 0.37f && cur3 < 0.38f && p0b == 856,
              "single: slice 1 %d, slice 2 +12 -> %d, slice 3 reversed (at %.3f), slice 4 frozen (cursor %.3f), selected slice follows PITCH -> %d",
              p0, p1, pos2, cur3, p0b);
    }


    // ---- 11. notes above B-3: octave copies + SKIP, in tune all the way up -------------
    {
        auto sineSmp = [](double f, double f2, double a2, ResampleQuality q) {
            SourceAudio src; src.rate = 44100.0;
            src.mono.resize(size_t(src.rate * 2.0));
            for (size_t i = 0; i < src.mono.size(); ++i) {
                const double t = double(i) / src.rate;
                src.mono[i] = float(0.5 * std::sin(2 * M_PI * f * t) + a2 * std::sin(2 * M_PI * f2 * t));
            }
            BuildSettings bs; bs.samplePeriod = 143; bs.quality = q;          // 24803 Hz: sampling note G-3
            return buildAmigaSample(src, bs);
        };
        auto freqOf = [&](std::vector<float> y, size_t from) {
            // low-pass first (two 6 kHz biquads): the ZOH images of a low period would add crossings
            const double k = std::tan(M_PI * 6000.0 / fs), q = 0.7071, nrm = 1.0 / (1.0 + k / q + k * k);
            const double b0 = k * k * nrm, b1 = 2.0 * b0, a1 = 2.0 * (k * k - 1.0) * nrm, a2 = (1.0 - k / q + k * k) * nrm;
            for (int pass = 0; pass < 2; ++pass) {
                double x1 = 0, x2 = 0, y1 = 0, y2 = 0;
                for (auto& v : y) { const double o = b0 * v + b1 * x1 + b0 * x2 - a1 * y1 - a2 * y2; x2 = x1; x1 = v; y2 = y1; y1 = o; v = float(o); }
            }
            int zc = 0; double first = 0, last = 0;
            for (size_t i = from; i + 1 < y.size(); ++i)
                if (y[i] <= 0 && y[i + 1] > 0) {
                    const double x = double(i) + y[i] / (y[i] - y[i + 1]);     // interpolated crossing
                    if (!zc) first = x; last = x; ++zc;
                }
            return zc > 1 ? (zc - 1) * fs / (last - first) : 0.0;
        };
        const auto smp = sineSmp(220.0, 0.0, 0.0, ResampleQuality::Clean);
        double worstCents = 0.0, prev = 0.0;
        bool rising = true;
        int maxSkip = 0;
        for (int semi = 0; semi <= 48; semi += 1) {
            SamplerEngine e; EngineParams p;
            p.model = AmigaModel::A1200; p.loop = true; p.sustain = 1.0f; p.attack = 0.0f;
            e.setParams(p); e.prepare(fs); e.setSample(smp);
            e.noteOn(60 + semi, 127);
            const auto y = renderMono(e, int(fs * 0.5));
            const double f = freqOf(y, size_t(fs * 0.1));
            maxSkip = std::max(maxSkip, e.channelSkip(0));
            // what the table asks for: the source frequency x sampling period / period per source byte
            const double expect = 220.0 * 143.0 / e.notePeriod(60 + semi);
            const double ideal = 220.0 * std::pow(2.0, semi / 12.0);
            worstCents = std::max(worstCents, std::fabs(1200.0 * std::log2(f / expect)));
            if (std::fabs(1200.0 * std::log2(expect / ideal)) > 20.0) rising = false;      // the PT table is within a few cents
            if (f <= prev * 1.03) rising = false;                                           // every semitone goes up
            if (std::getenv("SQS_VERBOSE")) std::printf("      +%d: %.2f Hz (period %.2f, expected %.2f), skip %d\n", semi, f, e.notePeriod(60 + semi), expect, e.channelSkip(0));
            prev = f;
        }
        CHECK(rising && worstCents < 3.0 && maxSkip >= 3,
              "keys root .. root+48 (G-3 sample, B-3 is root+4): every semitone higher, within %.2f cents of the period, up to SKIP %d",
              worstCents, maxSkip);

        // octave copies: a partial near Nyquist must not fold back when bytes are skipped
        auto aliasDb = [&](ResampleQuality q) {
            const auto s2 = sineSmp(300.0, 10500.0, 0.4, q);
            SamplerEngine e; EngineParams p;
            p.model = AmigaModel::A1200; p.loop = true; p.sustain = 1.0f; p.attack = 0.0f;
            e.setParams(p); e.prepare(fs); e.setSample(s2);
            e.noteOn(72, 127);                       // +12: period 143 with SKIP 1
            const auto y = renderMono(e, int(fs));
            const double rate = kPaulaClockPAL / 143.0;
            const double alias = 2.0 * (rate * 0.5 - 10500.0);          // 10.5 kHz folded at rate / 4, played 2x
            return 20.0 * std::log10(toneLevel(y, size_t(fs * 0.2), alias, fs) / toneLevel(y, size_t(fs * 0.2), 600.0, fs));
        };
        const double clean = aliasDb(ResampleQuality::Clean), raw = aliasDb(ResampleQuality::Raw);
        CHECK(clean < -50.0 && raw > -30.0, "one octave above B-3, alias of a 10.5 kHz partial: Clean %.1f dB (octave copy), Raw %.1f dB (bytes skipped)",
              clean, raw);

        // stretch above B-3: in tune and clean in every mode (timing of SKIP blocks, grain mixer skip)
        const StretchMode modes[] = { StretchMode::Hard, StretchMode::Smooth, StretchMode::Grain };
        const char* names[] = { "Hard", "Smooth", "Grain" };
        double worstHnr = 1e9, worstC = 0.0;
        for (int m = 0; m < 3; ++m) {
            SamplerEngine e; EngineParams p;
            p.model = AmigaModel::A1200; p.loop = true; p.sustain = 1.0f; p.attack = 0.0f;
            p.stretchOn = true; p.stretchMode = modes[m]; p.stretchSpeed = 0.5f; p.grainMs = 60.0f; p.sampleStart = 0.1f;
            e.setParams(p); e.prepare(fs); e.setSample(smp);
            e.noteOn(60 + 24, 127);                                   // two octaves up: SKIP 2
            const auto y = renderMono(e, int(fs * 2.0));
            const double expect = 220.0 * 143.0 / e.notePeriod(84);
            const double f = freqOf(y, size_t(fs * 0.3));
            const double h = hnrDb(y, size_t(fs * 0.3), expect, fs);
            if (std::getenv("SQS_VERBOSE")) std::printf("      %s +24 at 0.5x: %.2f Hz (expected %.2f), %.1f dB\n", names[m], f, expect, h);
            worstHnr = std::min(worstHnr, h);
            worstC = std::max(worstC, std::fabs(1200.0 * std::log2(f / expect)));
        }
        CHECK(worstHnr > 20.0 && worstC < 5.0, "stretch 0.5x two octaves above the root (SKIP 2), Hard / Smooth / Grain: within %.2f cents, harmonics at least %.1f dB above the noise",
              worstC, worstHnr);
    }

    // ---- 12. HOLD ------------------------------------------------------------------
    {
        SamplerEngine e; EngineParams p;
        p.model = AmigaModel::A1200; p.loop = true; p.sustain = 1.0f; p.release = 0.05f; p.maxVoices = 4;
        e.setParams(p); e.prepare(fs); e.setSample(cycleSample(32, 400));
        e.setHold(true);
        e.noteOn(60, 127); renderMono(e, 4800); e.noteOff(60);
        const double held = rms(renderMono(e, int(fs * 0.5)), 0, size_t(fs * 0.5));
        e.noteOn(60, 127); renderMono(e, int(fs * 0.2)); e.noteOff(60);     // the same key again: starts over
        const int voicesAgain = e.activeVoices();
        e.noteOn(64, 127); renderMono(e, 4800); e.noteOff(64);
        renderMono(e, int(fs * 0.2));
        const int twoKeys = e.activeVoices();
        e.setHold(false);
        renderMono(e, int(fs * 0.2));
        const double after = rms(renderMono(e, int(fs * 0.1)), 0, size_t(fs * 0.1));
        CHECK(held > 0.1 && voicesAgain == 1 && twoKeys == 2 && after < 1e-3 && e.activeVoices() == 0,
              "HOLD: key released and still playing (%.3f), same key again -> %d voice, two keys -> %d, HOLD off -> silent (%.5f, %d voices)",
              held, voicesAgain, twoKeys, after, e.activeVoices());
    }


    // ---- 13. formats: Paula 8 bit, S950 12 bit -----------------------------------------
    {
        SourceAudio src; src.rate = 44100.0;
        src.mono.resize(size_t(src.rate * 6.0   /* +12 plays it twice as fast: no loop seam in the window */));
        for (size_t i = 0; i < src.mono.size(); ++i)
            src.mono[i] = float(std::sin(2 * M_PI * 220.0 * double(i) / src.rate) * (i < 10 ? 1.0 : 0.25));   // quiet sine (one loud click to normalise on)
        // signal / noise up to 11 kHz with a 4-term Blackman-Harris window (Hann leaks above -55 dB)
        auto snrDb = [&](const std::vector<float>& x, size_t from, double f0) {
            const size_t N = 65536;
            std::vector<double> re(N), im(N, 0.0);
            for (size_t i = 0; i < N; ++i) {
                const double t = 2 * M_PI * double(i) / double(N - 1);
                re[i] = x[from + i] * (0.35875 - 0.48829 * std::cos(t) + 0.14128 * std::cos(2 * t) - 0.01168 * std::cos(3 * t));
            }
            fft(re, im);
            double h = 0, r = 0;
            for (size_t k = 1; k < N / 2; ++k) {
                const double fr = double(k) * fs / double(N);
                if (fr >= 11000.0) break;
                if (fr < 30.0) continue;
                const double en = re[k] * re[k] + im[k] * im[k];
                const double nearest = std::round(fr / f0);
                (nearest >= 1 && std::fabs(fr - nearest * f0) < 6.0 ? h : r) += en;
            }
            return 10.0 * std::log10(h / std::max(1e-30, r));
        };
        double snr[2][3];
        const char* what[3] = { "plain", "grain 1x", "+12 over B-3" };
        for (int f = 0; f < 2; ++f) {
            BuildSettings bs; bs.samplePeriod = 143; bs.bits = f == 0 ? 8 : 12;
            const auto smp = buildAmigaSample(src, bs);
            for (int m = 0; m < 3; ++m) {
                SamplerEngine e; EngineParams p;
                p.model = AmigaModel::A1200; p.loop = true; p.sustain = 1.0f; p.attack = 0.0f; p.sampleStart = 0.05f;
                if (m == 1) { p.stretchOn = true; p.stretchMode = StretchMode::Grain; p.stretchSpeed = 1.0f; p.grainMs = 60.0f; p.grainCount = 2; }
                e.setParams(p); e.prepare(fs); e.setSample(smp);
                const int note = m == 2 ? 72 : 60;
                e.noteOn(note, 127);
                const auto y = renderMono(e, int(fs * 2.0));
                snr[f][m] = snrDb(y, size_t(fs * 0.4), 220.0 * 143.0 / e.notePeriod(note));
            }
        }
        bool better = true;
        for (int m = 0; m < 3; ++m) better &= snr[1][m] > snr[0][m] + 15.0;
        CHECK(better, "S950 12 bit vs Paula 8 bit, sine at -12 dB: plain %.1f / %.1f dB, %s %.1f / %.1f dB, %s %.1f / %.1f dB",
              snr[1][0], snr[0][0], what[1], snr[1][1], snr[0][1], what[2], snr[1][2], snr[0][2]);
    }

    std::printf(failures ? "\n%d check(s) FAILED\n" : "\nall checks passed\n", failures);
    return failures ? 1 : 0;
}
