// SQRT sampler - turning any audio file into an Amiga sample.
//
// What an Amiga musician did with a sampler cartridge, in software:
//   1. pick the sampling rate as a Paula period (C-1 / C-2 / C-3 in ProTracker
//      terms: 4143 / 8287 / 16574 Hz on PAL),
//   2. resample: "Clean" = windowed-sinc anti-alias filter, "Raw" = no input
//      filter (point sampling, like cheap parallel-port samplers),
//   3. normalise and quantise to signed 8 bit,
//   4. format: Paula, signed 8 bit; or Akai S950, 12 bit (the 8-bit bytes plus a
//      plane with the low 4 bits of each, see paula.h).
// Memory layout follows ProTracker: word 0 is always zero (PT clears the first
// two bytes of every sample so that "no loop" can loop on silence; Paula also
// never plays the first word after a DMA start). Real audio starts at word 1.
// Total length is padded to whole words and capped to fit in 2 MB of chip RAM.
#pragma once
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

namespace sqs {

struct SourceAudio {
    std::vector<float> mono;     // already mixed to mono
    double rate = 44100.0;
};

enum class ResampleQuality { Clean = 0, Raw = 1 };

struct BuildSettings {
    int    samplePeriod = 428;          // Paula period that plays the sample at its own rate
    double paulaClock = 3546895.0;
    ResampleQuality quality = ResampleQuality::Clean;
    bool   normalize = true;
    int    bits = 8;                    // 8 (Paula) or 12 (S950)
};

struct AmigaSample {
    std::vector<int8_t> data;           // includes the zero word at the start, even size
    int bits = 8;                       // 8, or 12: lo holds the low 4 bits of each byte (value = data * 16 + lo)
    std::vector<uint8_t> lo;
    uint32_t words = 0;                 // data.size() / 2
    double   rate = 8287.0;             // Hz the sample was taken at
    int      samplePeriod = 428;
    // Octave copies for notes above the DMA limit (B-3), played with Paula SKIP k
    // (every 2^k-th byte): octave[k-1] is the sample low-passed under the Nyquist of
    // that octave and quantised the same way, then the same bytes reversed (the
    // layout of chip RAM: sample, reversed copy). Empty = bytes simply skipped
    // ("Raw" resampling, or samples built by hand).
    static constexpr int kOctaves = 6;
    std::vector<int8_t> octave[kOctaves];
    std::vector<uint8_t> octaveLo[kOctaves];   // 12 bit: their low 4 bits
    uint32_t firstWord() const { return 1; }
    uint32_t endWord()   const { return words; }   // one past the last word
};

std::shared_ptr<AmigaSample> buildAmigaSample(const SourceAudio& src, const BuildSettings& s);

// Largest sample that fits in chip RAM next to the grain-mode mix buffers.
constexpr size_t kMaxSampleBytes = 2u * 1024u * 1024u - 4096u;

// ---- slicing for Trigger mode ---------------------------------------------
enum class SliceMode { Auto = 0, Regular = 1, Manual = 2 };

// Returns the start word of every slice (sorted, unique, first = word 1).
// A slice ends where the next one starts (the last one at the end of the sample).
//   Auto    : transient detection on the 8-bit data. A slice starts where a ~4 ms frame
//             peaks above `thresholdDb` (dBFS, as drawn on the waveform) and either the
//             signal was below the threshold just before, or its energy jumps
//             (`sensitivity` 0..1: 0 = only big jumps, 1 = small ones too)
//   Regular : `count` equal slices (8, 16, 32)
//   Manual  : user markers, as fractions 0..1 of the sample
std::vector<uint32_t> computeSlices(const AmigaSample& s, SliceMode mode, int count,
                                    float sensitivity, float thresholdDb,
                                    const std::vector<float>& manual);

} // namespace sqs
