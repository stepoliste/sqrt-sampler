// SQRT sampler - model of one Paula audio channel, timed in colour clocks (CCK),
// and of the Amiga analogue output stage (A500 / A1200 RC filters + "LED").
//
// The channel follows the audio state machine of the Amiga Hardware Reference
// Manual as implemented by the cycle-exact emulator WinUAE:
//   state 000  idle            DMA on -> request a word with pointer reload
//   state 001  first word      arrives at the channel's DMA slot: LEN counter -1,
//                              audio interrupt, request the next word
//   state 101  second word     overwrites the holding register (so the FIRST word
//                              after a DMA start is never played), output starts,
//                              volume PWM counter restarts, next word requested
//   state 010  high byte       for `period` CCK
//   state 011  low byte        for `period` CCK; at the end the holding register
//                              is copied to the output buffer and the next word
//                              is requested. If the DMA slot has not delivered it
//                              yet (period < ~114), the old word plays again.
// Every DMA fetch lands in the channel's fixed slot of the scanline (one word per
// line). When the LEN counter runs out, the next fetch reloads the pointer from
// AUDxLC, reloads LEN and raises the interrupt: the CPU then writes the registers
// for the block after (double buffering).
// Volume is pulse-width modulation: within every 64-CCK frame the DAC outputs the
// sample while the 6-bit counter is below AUDxVOL, else 0. Every edge is rendered.
// DMA off: the channel finishes the word it is playing, then goes idle and the DAC
// keeps its last value.
// All steps (sample changes and PWM edges) are placed at their exact time with
// minBLEP, so the host signal is the band-limited analogue output.
//
// Not a Paula register: SKIP (writeSkip). Paula cannot play faster than one word
// per scanline (period ~113, B-3). To go higher, Amiga replayers played octave
// copies of the sample with every 2nd / 4th / ... byte, at a period back in range
// (OctaMED's multi-octave instruments, "sample skipping"). SKIP = k plays every
// 2^k-th byte: each DMA word is bytes n and n + 2^k of the source, the pointer
// moves 2^k words per fetch, and LEN still counts source words. Each k can read
// its own copy (setOctaveMemory: the sample low-passed for that octave, same
// addresses); without one the bytes are simply skipped (aliasing, like "Raw").
// SKIP 0 is the plain Paula, unchanged.
//
// Also not Paula: the S950 12-bit format. The sample keeps its 8-bit bytes (what the
// CPU side analyses) plus a parallel plane with the low 4 bits of every byte, at the
// same addresses (setLowBits). The DAC then outputs 12-bit values; without the plane
// (lo == nullptr, the Paula format) every output is exactly the 8-bit one.
#pragma once
#include <cstddef>
#include <cstdint>
#include "amiga_tables.h"
#include "blep.h"

namespace sqs {

class PaulaChannel {
public:
    using IrqFn = void (*)(void* ctx, int channel);

    void init(int index, IrqFn fn, void* ctx) { idx_ = index; irq_ = fn; irqCtx_ = ctx; }
    void setClock(double paulaClock, double hostRate, double lineCck);
    void setMemory(const int8_t* mem, uint32_t words) { mem_ = mem; memWords_ = words; }
    // low 4 bits of each byte of mem (0..15), or nullptr for 8 bits
    void setLowBits(const uint8_t* lo) { lo_ = lo; }
    void reset();
    static constexpr int kMaxSkip = 6;   // up to 64x (6 octaves above the DMA limit)
    void setOctaveMemory(int skip, const int8_t* mem, uint32_t words, const uint8_t* lo = nullptr)
    { if (skip >= 1 && skip <= kMaxSkip) { oct_[skip] = mem; octWords_[skip] = words; octLo_[skip] = lo; } }

    // register writes (from the "CPU", between host samples or inside the IRQ)
    void writeLC(uint32_t wordAddr) { regLC_ = wordAddr; }
    void writeLEN(uint32_t words)   { regLEN_ = (words == 0 || words > 65536u) ? 65536u : words; }
    void writePER(int period)       { period_ = clampPeriod(period == 0 ? 65535 : period); }
    void writeVOL(int vol);
    void writeSkip(int skip)        { skip_ = skip < 0 ? 0 : (skip > kMaxSkip ? kMaxSkip : skip); }
    void dmaOn();
    void dmaOff();

    // render n host samples of DAC output (sample/128, PWM gated)
    void renderBlock(float* out, int n);
    // index of the host sample being rendered (valid inside the IRQ callback)
    int  renderIndex() const { return renderIdx_; }

    bool     dmaEnabled()  const { return dmaEnabled_; }
    bool     busy()        const { return state_ != State::Idle; }
    int      volume()      const { return vol_; }
    int      period()      const { return period_; }
    int      skip()        const { return skip_; }
    // CCK per source byte (period / 2^SKIP): what the CPU side times blocks with
    double   periodPerSourceByte() const { return double(period_) / double(1 << skip_); }
    int      rawSample()   const { return raw_; }
    uint32_t blockStart()  const { return blockStart_; }
    uint32_t blockLen()    const { return blockLen_; }
    // with SKIP the last fetch can reach past LEN (whole fetches of 2^k words)
    uint32_t blockEnd()    const { return blockStart_ + fetches(blockLen_, skip_) * (1u << skip_); }
    double   playingByte() const { return double(curWord_) * 2.0 + double(byte_) * double(1 << curSkip_); }
    double   blockProgress() const;
    // the next block is latched (interrupt done) but the last word of the old one still sounds
    bool     blockPending() const { return pendingBlock_; }
    // read-only timing for the CPU side: in the audio interrupt, whether it is the one of a
    // DMA start (its first word is never played), and how many host samples from the one
    // being rendered until the word now playing has finished (when the new block sounds)
    bool     dmaStarting() const { return state_ == State::Second; }
    double   hostToWordEnd() const
    {
        if (state_ != State::Out || tSample_ == kNever) return 0.0;
        return ((tSample_ - now_) + (byte_ == 0 ? double(period_) : 0.0)) * invCckPerHost_;
    }
    uint64_t starvedWords() const { return starved_; }

private:
    enum class State { Idle, First, Second, Out };
    static constexpr double kNever = 1e300;

    void startDma(double t);
    void request(double t);
    void onFetch(double t, double frac);
    void onSampleEnd(double t, double frac);
    void onPwm(double t, double frac);
    void schedulePwm(double t, double frac);
    inline void updateLevel(double frac)
    {
        const float lv = pwmOn_ ? float(raw_ * 16 + rawLo_) * (1.0f / 2048.0f) : 0.0f;
        if (lv != level_) { blep_.addStep(frac, level_ - lv); level_ = lv; }
    }
    static uint32_t fetches(uint32_t words, int skip) { const uint32_t s = 1u << skip; return (words + s - 1) / s; }
    inline uint16_t readWord(uint32_t w) const
    {
        if (fetchSkip_ == 0) {
            if (!mem_ || w >= memWords_) return 0;
            return uint16_t((uint8_t(mem_[size_t(w) * 2]) << 8) | uint8_t(mem_[size_t(w) * 2 + 1]));
        }
        // SKIP: bytes 2w and 2w + 2^k, from the octave copy when there is one
        const int8_t* m = oct_[fetchSkip_] ? oct_[fetchSkip_] : mem_;
        const size_t nb = size_t(oct_[fetchSkip_] ? octWords_[fetchSkip_] : memWords_) * 2;
        const size_t a = size_t(w) * 2, b = a + (size_t(1) << fetchSkip_);
        if (!m) return 0;
        const uint8_t hi = a < nb ? uint8_t(m[a]) : 0, lo = b < nb ? uint8_t(m[b]) : 0;
        return uint16_t((hi << 8) | lo);
    }
    // the low 4 bits of the same two bytes (high nibble: first byte), 0 without the plane
    inline uint8_t readLow(uint32_t w) const
    {
        const uint8_t* m = lo_;
        size_t nb = size_t(memWords_) * 2, step = 1;
        if (fetchSkip_ > 0) {
            step = size_t(1) << fetchSkip_;
            if (oct_[fetchSkip_]) { m = octLo_[fetchSkip_]; nb = size_t(octWords_[fetchSkip_]) * 2; }
        }
        if (!m) return 0;
        const size_t a = size_t(w) * 2, b = a + step;
        return uint8_t(((a < nb ? m[a] & 15 : 0) << 4) | (b < nb ? m[b] & 15 : 0));
    }

    int idx_ = 0;
    IrqFn irq_ = nullptr;
    void* irqCtx_ = nullptr;
    const int8_t* mem_ = nullptr;
    uint32_t memWords_ = 0;
    const int8_t* oct_[kMaxSkip + 1] {};
    const uint8_t* lo_ = nullptr;
    const uint8_t* octLo_[kMaxSkip + 1] {};
    uint32_t octWords_[kMaxSkip + 1] {};
    int skip_ = 0, fetchSkip_ = 0, holdSkip_ = 0, curSkip_ = 0;   // register, latched per fetch, per word

    // registers
    uint32_t regLC_ = 0, regLEN_ = 1;
    int period_ = 428, vol_ = 0;
    bool dmaEnabled_ = false, restartPending_ = false;

    // state machine
    State state_ = State::Idle;
    uint32_t pt_ = 0, wlen_ = 1;
    uint16_t hold_ = 0, pbuf_ = 0;
    uint8_t holdLo_ = 0, pbufLo_ = 0;          // low 4 bits of the two bytes (S950 12-bit)
    uint32_t holdAddr_ = 0, curWord_ = 0;
    bool fresh_ = false, fetchReload_ = false, pendingBlock_ = false;
    int byte_ = 0;
    uint32_t blockStart_ = 0, blockLen_ = 1, bytesInBlock_ = 0;
    uint64_t starved_ = 0;

    // time (CCK). now_ is the instant of the host sample being produced.
    double clock_ = kPaulaClockPAL, hostRate_ = 48000.0, cckPerHost_ = 73.9, invCckPerHost_ = 1.0 / 73.9;
    double lineCck_ = kLineCckPAL, slotHpos_ = 0x0F;
    double now_ = 0.0, tSample_ = kNever, tFetch_ = kNever, tPwm_ = kNever;
    double pwmRef_ = 0.0, pwmFrameEnd_ = 64.0;
    bool pwmOn_ = false;
    int raw_ = 0, rawLo_ = 0;
    float level_ = 0.0f;
    int renderIdx_ = 0;
    BlepBuffer blep_;
};

// ---------------------------------------------------------------------------
// Amiga audio output stage, after Paula's DACs (values from the schematics,
// A500 rev 6A and A1200 rev 1D4):
//   A500  : 1-pole RC low-pass  R=360 ohm,  C=0.1 uF      -> 4420.97 Hz
//   A1200 : 1-pole RC low-pass  R=680 ohm,  C=6800 pF     -> 34419 Hz
//   both  : "LED" 2-pole Sallen-Key low-pass, R1=R2=10k, C1=6800 pF, C2=3900 pF
//           -> fc 3090.53 Hz, Q 0.660 (switched in/out by a JFET via CIA-A PRA bit 1)
//   A500  : 1-pole RC high-pass R=1390 ohm, C=22.33 uF    -> 5.13 Hz
//   A1200 : 1-pole RC high-pass R=1360 ohm, C=22 uF       -> 5.32 Hz
// ---------------------------------------------------------------------------
enum class AmigaModel { A500 = 0, A1200 = 1 };

class AmigaOutputStage {
public:
    void prepare(double hostRate, AmigaModel model);
    void setLED(bool on) { led_ = on; }
    void reset();
    void processBlock(float* l, float* r, int n);

private:
    struct OnePole { float a0 = 1, b1 = 0, zl = 0, zr = 0; void setup(double fs, double fc); };
    struct Biquad  { double b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0; double s1[2] = {0,0}, s2[2] = {0,0};
                     void setupLowpass(double fs, double fc, double q);
                     inline double run(int c, double x) { double y = b0 * x + s1[c]; s1[c] = b1 * x - a1 * y + s2[c]; s2[c] = b2 * x - a2 * y; return y; } };
    OnePole lp_, hp_;
    Biquad  ledFilter_;
    bool useLP_ = true, led_ = false;
};

} // namespace sqs
