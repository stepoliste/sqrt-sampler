// SQRT sampler - Amiga hardware constants and ProTracker tables.
// Plain C++17, no dependencies.
#pragma once
#include <cstdint>

namespace sqs {

// Paula is clocked from the colour clock divided by 2 ("CCK").
// One audio sample lasts `period` ticks of this clock.
constexpr double kPaulaClockPAL  = 3546895.0;   // 28.37516 MHz / 8
constexpr double kPaulaClockNTSC = 3579545.0;   // 28.63636 MHz / 8

// Period limits. Period 0 behaves as 65536 on the real chip. Paula itself accepts
// tiny periods, but audio DMA delivers only one word per channel per scanline
// (227 CCK on PAL): below period ~114 the next word is not there in time and the
// old one is played again. That starvation is emulated (see PaulaChannel), so the
// floor here is only a sanity limit. ProTracker's own range ends at 113 (B-3).
constexpr int kMinPeriod = 64;
constexpr int kMaxPeriod = 65535;

// Volume register: 7 bits written, values above 64 read as 64 -> 65 levels.
constexpr int kMaxVolume = 64;

// AUDxLEN is a 16-bit word count: one DMA block is at most 65535 words.
constexpr uint32_t kMaxBlockWords = 65535;

// Chip RAM of an A1200 / ECS A500+ (2 MB). The sample and the software-mix
// buffers of grain mode live in this one address space, like on the machine.
constexpr uint32_t kChipRamBytes = 2u * 1024u * 1024u;

// Horizontal timing: CCK per scanline (PAL 227, NTSC alternates 227/228).
constexpr double kLineCckPAL  = 227.0;
constexpr double kLineCckNTSC = 227.5;
// Each audio channel owns one fixed DMA slot per line, two CCK apart from the
// next channel (HRM fig. 6-9). The exact hpos only shifts the phase.
constexpr double kAudioSlotHpos[4] = { 0x0F, 0x11, 0x13, 0x15 };

// Horizontal line rate (Copper can rewrite registers once per scanline).
constexpr double kScanlineHzPAL  = 15625.0;
constexpr double kScanlineHzNTSC = 15734.264;

// Vertical blank rates (ProTracker "VBlank" timing).
constexpr double kVBlankPAL  = 50.0;
constexpr double kVBlankNTSC = 60.0;

// ProTracker period table: 16 finetunes (-8..+7) x 36 notes (C-1 .. B-3).
// Values copied from the ProTracker 2.3 replayer (as documented in pt2-clone),
// including its hand-made rounding quirks. Indexed [finetune + 8][note].
constexpr int kPTNotes = 36;
constexpr int16_t kPTPeriods[16][kPTNotes] = {
    // finetune -8
    {907,856,808,762,720,678,640,604,570,538,508,480,453,428,404,381,360,339,320,302,285,269,254,240,226,214,202,190,180,170,160,151,143,135,127,120},
    // finetune -7
    {900,850,802,757,715,675,636,601,567,535,505,477,450,425,401,379,357,337,318,300,284,268,253,238,225,212,200,189,179,169,159,150,142,134,126,119},
    // finetune -6
    {894,844,796,752,709,670,632,597,563,532,502,474,447,422,398,376,355,335,316,298,282,266,251,237,223,211,199,188,177,167,158,149,141,133,125,118},
    // finetune -5
    {887,838,791,746,704,665,628,592,559,528,498,470,444,419,395,373,352,332,314,296,280,264,249,235,222,209,198,187,176,166,157,148,140,132,125,118},
    // finetune -4
    {881,832,785,741,699,660,623,588,555,524,494,467,441,416,392,370,350,330,312,294,278,262,247,233,220,208,196,185,175,165,156,147,139,131,123,117},
    // finetune -3
    {875,826,779,736,694,655,619,584,551,520,491,463,437,413,390,368,347,328,309,292,276,260,245,232,219,206,195,184,174,164,155,146,138,130,123,116},
    // finetune -2
    {868,820,774,730,689,651,614,580,547,516,487,460,434,410,387,365,345,325,307,290,274,258,244,230,217,205,193,183,172,163,154,145,137,129,122,115},
    // finetune -1
    {862,814,768,725,684,646,610,575,543,513,484,457,431,407,384,363,342,323,305,288,272,256,242,228,216,203,192,181,171,161,152,144,136,128,121,114},
    // finetune +0
    {856,808,762,720,678,640,604,570,538,508,480,453,428,404,381,360,339,320,302,285,269,254,240,226,214,202,190,180,170,160,151,143,135,127,120,113},
    // finetune +1
    {850,802,757,715,674,637,601,567,535,505,477,450,425,401,379,357,337,318,300,284,268,253,239,225,213,201,189,179,169,159,150,142,134,126,119,113},
    // finetune +2
    {844,796,752,709,670,632,597,563,532,502,474,447,422,398,376,355,335,316,298,282,266,251,237,224,211,199,188,177,167,158,149,141,133,125,118,112},
    // finetune +3
    {838,791,746,704,665,628,592,559,528,498,470,444,419,395,373,352,332,314,296,280,264,249,235,222,209,198,187,176,166,157,148,140,132,125,118,111},
    // finetune +4
    {832,785,741,699,660,623,588,555,524,495,467,441,416,392,370,350,330,312,294,278,262,247,233,220,208,196,185,175,165,156,147,139,131,124,117,110},
    // finetune +5
    {826,779,736,694,655,619,584,551,520,491,463,437,413,390,368,347,328,309,292,276,260,245,232,219,206,195,184,174,164,155,146,138,130,123,116,109},
    // finetune +6
    {820,774,730,689,651,614,580,547,516,487,460,434,410,387,365,345,325,307,290,274,258,244,230,217,205,193,183,172,163,154,145,137,129,122,115,109},
    // finetune +7
    {814,768,725,684,646,610,575,543,513,484,457,431,407,384,363,342,323,305,288,272,256,242,228,216,204,192,181,171,161,152,144,136,128,121,114,108},};

// ProTracker vibrato/tremolo sine table (half wave, 32 steps, 0..255).
constexpr uint8_t kPTVibrato[32] = {
    0x00, 0x18, 0x31, 0x4A, 0x61, 0x78, 0x8D, 0xA1,
    0xB4, 0xC5, 0xD4, 0xE0, 0xEB, 0xF4, 0xFA, 0xFD,
    0xFF, 0xFD, 0xFA, 0xF4, 0xEB, 0xE0, 0xD4, 0xC5,
    0xB4, 0xA1, 0x8D, 0x78, 0x61, 0x4A, 0x31, 0x18
};

inline int clampPeriod(int p) { return p < kMinPeriod ? kMinPeriod : (p > kMaxPeriod ? kMaxPeriod : p); }

} // namespace sqs
