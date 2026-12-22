// SQRT sampler - the "CPU side": a 4-channel Paula driven like a ProTracker
// replayer, played from MIDI.
//
//  MIDI -> voice allocation (4 Paula channels, hard-panned L R R L)
//       -> per tick (50 Hz PAL VBlank by default): volume envelope (0..64) and
//          period (ProTracker table + finetune, pitch wheel rounded to whole periods;
//          above B-3 an octave copy at period / 2^k with SKIP k, see paula.h)
//       -> per scanline (Copper rate, 15625 Hz): AUDxVOL cross-fades (Smooth stretch)
//       -> audio interrupt per DMA block: next AUDxLC/AUDxLEN (sample chaining,
//          loops, slices, time-stretch segments, software-mixed grain buffers)
//       -> Paula channels (cycle-timed, ZOH + PWM volume, minBLEP)
//       -> S950 filter per voice -> L/R mix -> A500/A1200 output filters (+ LED)
#pragma once
#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <vector>
#include "amiga_sample.h"
#include "paula.h"
#include "s950_filter.h"

namespace sqs {

enum class VideoClock     { PAL = 0, NTSC = 1 };
enum class PitchMode      { ProTracker = 0, Free = 1 };
enum class RangeMode      { Clamp = 0, Extend = 1 };
enum class PlayMode       { Normal = 0, Trigger = 1 };
enum class StretchMode    { Hard = 0, Smooth = 1, Grain = 2 };
enum class GrainDirection { Forward = 0, Backward = 1, PingPong = 2 };
enum class TickSource     { VBlankPAL = 0, VBlankNTSC = 1, HostTempo = 2 };
enum class SliceAffect    { Group = 0, Single = 1 };

// What Trigger mode can set per slice (Affect = Single); in Group mode every slice
// follows the global parameters.
struct SliceSettings {
    int   pitch = 0;                 // semitones
    bool  reverse = false;
    bool  stretch = false;
    float speed = 1.0f;
    float grainMs = 50.0f;
    bool operator==(const SliceSettings& o) const
    { return pitch == o.pitch && reverse == o.reverse && stretch == o.stretch && speed == o.speed && grainMs == o.grainMs; }
    bool operator!=(const SliceSettings& o) const { return !(*this == o); }
};

struct EngineParams {
    // machine
    VideoClock clock = VideoClock::PAL;
    AmigaModel model = AmigaModel::A500;
    bool  ledFilter = false;
    float masterGainDb = 0.0f;
    TickSource tickSource = TickSource::VBlankPAL;
    double hostBpm = 125.0;          // CIA tempo: tick rate = BPM * 2 / 5 (125 BPM = 50 Hz)

    // pitch (the sampling note, C-1 .. B-3, comes from the sample's own period)
    int   rootKey = 60;              // MIDI key that plays the sample at its sampling note
    int   pitch = 0;                 // semitones added to every note (Trigger slices too)
    PitchMode pitchMode = PitchMode::ProTracker;
    RangeMode rangeMode = RangeMode::Extend;
    int   finetune = 0;              // -8..+7 (ProTracker finetune)

    // playback
    PlayMode playMode = PlayMode::Normal;
    float sampleStart = 0.0f;        // 0..1 (Normal mode)
    bool  loop = true;
    bool  pingPong = false;          // loop forwards and backwards (backwards = a reversed copy in chip RAM)
    bool  reverse = false;           // play backwards: from the end (or loop end) down to Start (or the loop backwards)
    float loopStart = 0.0f, loopEnd = 1.0f;   // loopEnd = END: where the sample stops, and the loop end
    bool  oneShot = false;           // false = gate (note off releases), true = play the sample / slice to its end
    int   maxVoices = 4;             // 1..4 (Smooth stretch: at most 2)

    // amplitude envelope (seconds), stepped at tick rate, quantised to 0..64
    float attack = 0.0f, decay = 0.5f, sustain = 1.0f, release = 0.3f;
    float velocitySens = 1.0f;

    // time stretch
    bool  stretchOn = false;
    float stretchSpeed = 1.0f;       // 0 = freeze .. 1 = original speed
    float grainMs = 50.0f;           // segment / grain length
    StretchMode stretchMode = StretchMode::Hard;
    // Hard: 0 = splices matched to the waveform over +-20 ms (clean), 1 = cut on the read
    // head's grid like the Akai samplers (metallic, stuttering), only nudged +-0.6 ms to the
    // word that continues the last byte (the Copper dip covers what still jumps)
    float hardGrit = 0.0f;
    int   grainCount = 4;            // Grain mode: grains mixed per voice (1..16)
    float sprayMs = 0.0f;            // Grain mode: random start offset around the cursor
    GrainDirection direction = GrainDirection::Forward;

    // Trigger slices
    SliceAffect sliceAffect = SliceAffect::Group;
    int   selectedSlice = 0;         // Single: this slice follows the parameters above live,
                                     // the others play with their stored SliceSettings

    // S950 filter
    int   cutoff = 99;               // 0..99
    float resonance = 0.0f;          // 0..1 (not on the original)
    float keytrack = 0.0f;           // 0..1
    float velToCutoff = 0.0f;        // 0..99 cutoff units at full velocity
};

// Lock-free snapshot for the GUI (positions are fractions of the sample bytes).
struct EngineVis {
    static constexpr int kMaxGrains = 16;
    struct Ch {
        std::atomic<int>   voice { -1 }, period { 0 }, volume { 0 };   // AUDxPER / AUDxVOL, 0 when idle
        std::atomic<float> play { -1.0f }, segStart { -1.0f }, segEnd { -1.0f }, weight { 0.0f };
    };
    struct Vo {
        std::atomic<int>   active { 0 }, grains { 0 };
        std::atomic<float> cursor { -1.0f };
        std::atomic<float> gStart[kMaxGrains] {}, gEnd[kMaxGrains] {}, gRead[kMaxGrains] {}, gAmp[kMaxGrains] {};
    };
    Ch ch[4];
    Vo vo[4];
};

// A note from the chop sequencer: plays one chop whatever the play mode, with its own
// pitch offset and stretch / reverse switches (-1 = as the knobs / the chop say)
struct NoteOptions {
    int chop = -1;        // >= 0: this chop
    int pitch = 0;        // semitones on top of PITCH (and the chop's own pitch)
    int stretch = -1;     // -1 as set, 0 off, 1 on
    int reverse = -1;     // -1 as set, 0 off, 1 on
    float speed = -1.0f;  // stretch speed 0..1, < 0 as set
};

class SamplerEngine {
public:
    SamplerEngine();
    void prepare(double hostRate);
    void setParams(const EngineParams& p);
    // audio thread. keepVoices: the same sound rebuilt (new sampling rate, bits...):
    // sounding notes carry on at the same place and pitch; otherwise they stop.
    void setSample(std::shared_ptr<const AmigaSample> s, bool keepVoices = false);
    // Chop mode: slice starts (words); ends[i] = where slice i stops (0 or <= its start: at the next start)
    void setSlices(std::shared_ptr<const std::vector<uint32_t>> s,
                   std::shared_ptr<const std::vector<uint32_t>> ends = nullptr) { slices_ = std::move(s); sliceEnds_ = std::move(ends); }
    void setSliceSettings(std::shared_ptr<const std::vector<SliceSettings>> s) { sliceSet_ = std::move(s); }
    int  sampleNote() const { return sampleNote_; }   // PT note index of the sample's period
    const EngineParams& params() const { return p_; }

    void noteOn(int note, int velocity) { noteOn(note, velocity, NoteOptions{}); }
    void noteOn(int note, int velocity, const NoteOptions& opt);
    void noteOff(int note);
    void sustainPedal(bool down);
    // HOLD (latch): while on, released keys keep sounding, as with the pedal down; a held key
    // played again starts over. Off: the held notes are released (unless the pedal holds them).
    // Sequencer notes are not held.
    void setHold(bool on);
    bool hold() const { return hold_; }
    void pitchBend(float v) { bend_ = v; }      // -1..1 = +-2 semitones
    void allNotesOff();
    void killAll();
    // GUI: move the stretch / grain cursor of the playing voices (thread-safe)
    void requestCursor(float fraction) { cursorReq_.store(fraction); }

    void render(float* outL, float* outR, int numSamples);

    const EngineVis& vis() const { return vis_; }
    int  activeVoices() const;
    int  channelPeriod(int ch) const { return paula_[size_t(ch)].period(); }
    int  channelSkip(int ch) const { return paula_[size_t(ch)].skip(); }
    // the pitch a note plays at, as the period of one source byte (CCK, can be below 113)
    double notePeriod(int note) const { const ChanPitch c = writtenPeriod(noteToPeriod(note, p_.pitch)); return double(c.per) / double(1 << c.skip); }
    int  channelVolume(int ch) const { return paula_[size_t(ch)].volume(); }
    uint64_t starvedWords(int ch) const { return paula_[size_t(ch)].starvedWords(); }
    double tickRateHz() const;

private:
    // what goes to the channel for a pitch: AUDxPER and SKIP (octave copy) - period / 2^skip
    struct ChanPitch { int per = 428; int skip = 0; };
    enum class Stage { Attack, Decay, Sustain, Release, Off };
    enum class WinMode { Full, Tri, TriHalf, RampUp, RampDown, Silent };
    // fin / fout: Hard stretch, a short Copper fade at the start / end of the block (fraction
    // of the block) where a splice could not continue the waveform (0 = none)
    struct Win { WinMode mode = WinMode::Full; double from = 1.0, p0 = 0.0, fin = 0.0, fout = 0.0; };
    // when each DMA block plays (host-sample time), so the CPU can tell what another
    // channel is playing at a given moment (splice alignment for paired channels)
    struct Sched { uint32_t lc = 0, len = 0; double t0 = 0.0, dur = 0.0; bool valid = false; };
    struct ChanCtl {
        int voice = -1; Win cur, pending, prevWin; bool curNull = false, pendingNull = false;
        uint32_t pendLc = 0, pendLen = 0;
        Sched prev, now;
    };
    struct Block { uint32_t lc = 0, len = 1; bool null = true; };
    // first: where forward playback starts (Start / slice start), where reverse playback ends
    struct Region { uint32_t start = 1, end = 2, loopStart = 1, first = 1; bool loop = false, pingPong = false; };
    struct Grain { int32_t pos = 0, len = 1, age = 0; bool active = false; };

    struct Voice {
        bool active = false, released = false, held = false, finished = false, ended = false;
        bool paired = false, stretch = false, trigger = false, rev = false;
        StretchMode smode = StretchMode::Hard;
        int  note = 60, vel = 100, vel64 = 64, chA = -1, chB = -1, dir = 1;
        int  pitch = 0, sliceIdx = -1;
        int  addPitch = 0, forceStretch = -1;   // sequencer steps (NoteOptions)
        int  grainSkip = 0;                      // Grain: source bytes per mixed byte = 2^grainSkip
        float forceSpeed = -1.0f;
        bool seq = false;
        float speed = 1.0f, grainMs = 50.0f;
        uint64_t age = 0;
        Stage stage = Stage::Off; double level = 0.0, relFrom = 0.0;
        int env64 = 0;
        Region slice;                 // Trigger mode region
        double srcPos = 0.0;          // stretch read head / grain cursor (bytes)
        std::array<Grain, EngineVis::kMaxGrains> grains {};
        uint32_t rng = 0x12345678u;
        S950Filter filter;
    };

    static void irqTrampoline(void* ctx, int ch) { static_cast<SamplerEngine*>(ctx)->onIrq(ch); }
    void onIrq(int ch);

    Region regionOf(const Voice& v) const;
    Region playRegion(const Voice& v) const;      // in the copy the voice plays (reversed copy for reverse)
    uint32_t paramRegionEnd() const;
    uint32_t paramLoopStart() const;
    uint32_t paramStartWord() const;
    uint32_t grainWords(const Voice& v) const;
    int  grainLen(const Voice& v) const;
    SliceSettings settingsFor(const Voice& v) const;
    void applySettings(Voice& v);
    // from: next word; inRev: the block before it was in the reversed copy
    Block normalBlock(const Voice& v, uint32_t from, bool inRev) const;
    Block stretchBlock(const Voice& v, double srcPos, uint32_t words, int dir) const;
    // forward word boundary <-> the same boundary in the reversed copy (an involution)
    uint32_t revWord(uint32_t fwdWord) const { return revBase_ + sampleWords_ - fwdWord; }
    bool inRevCopy(uint32_t word) const { return revOk_ && word >= revBase_; }
    void latch(int ch, const Block& b, WinMode pendingMode);
    void startChannel(int ch, const Block& b, WinMode firstWin);
    void startVoice(Voice& v);
    double srcIncrement(const Voice& v) const;
    double srcPerOutByte(const Voice& v, int ch) const;
    void advanceCursor(Voice& v, double bytes) const;
    double blockSeconds(int ch, uint32_t words) const;
    double srcByteAt(int ch, double t) const;
    // junction: also keep the first bytes continuous (one channel: nothing hides the splice)
    // searchSec: how far the search reaches each way (20 ms = a whole period of a low note)
    uint32_t alignSplice(uint32_t target, double refByte, uint32_t areaLo, uint32_t areaHi, bool junction = false,
                         double searchSec = 0.020) const;
    // how much the splice would jump (8-bit units), minus motionTimes / 8 x the mean change per byte there
    int  junctionStep(uint32_t lc, double refByte, int motionTimes) const;
    bool scanlineVoices() const;
    int32_t alignGrain(const Voice& v, int self, int32_t target, int age0, int lenBytes, int32_t lo, int32_t hi, int32_t keep) const;

    // grain mode (software mixing into a chip-RAM double buffer)
    static constexpr uint32_t kMixWords = 64;               // 128 bytes per half
    uint32_t mixHalfWord(int ch, int half) const { return mixBase_ + uint32_t(ch) * 2 * kMixWords + uint32_t(half) * kMixWords; }
    void startGrains(Voice& v);
    void mixGrains(Voice& v, int ch, int half, double cursorNow);
    void spawnGrain(Voice& v, Grain& g, double center, int32_t lo, int32_t hi, int lenBytes, int sprayBytes);
    static double wrapInRegion(const Region& r, double pos);
    // grains of a reverse voice read the reversed copy: byte positions there
    double toGrainByte(const Voice& v, double fwdByte) const
    { return v.rev ? double(revBase_) * 2.0 + double(sampleWords_) * 2.0 - 1.0 - fwdByte : fwdByte; }
    void grainSpan(const Voice& v, const Region& r, int32_t& lo, int32_t& hi) const;
    GrainDirection grainDirection(const Voice& v) const;   // reverse flips the cursor direction
    double grainSign(const Voice& v) const;

    ChanPitch noteToPeriod(int note, int semis) const;
    ChanPitch writtenPeriod(ChanPitch base) const;
    void applyPitch(Voice& v);                    // AUDxPER + SKIP of the voice's channel(s)
    void setOctaveMemory();
    void doTick();
    void doScanline();
    void updateFilter(Voice& v);
    double windowWeight(int ch) const;
    void advanceEnv(Voice& v, double dt) const;
    void killVoice(int vi);
    void releaseVoice(Voice& v);
    void setStretch(Voice& v, bool on);
    int  allocate();
    void updateClocks();
    void updateVis();

    double fs_ = 48000.0;
    EngineParams p_;
    std::shared_ptr<const AmigaSample> sample_;
    std::shared_ptr<const std::vector<uint32_t>> slices_;
    std::shared_ptr<const std::vector<uint32_t>> sliceEnds_;
    std::shared_ptr<const std::vector<SliceSettings>> sliceSet_;
    int sampleNote_ = 12;                         // PT note of the sample's period (C-2 = 428)
    std::vector<int8_t> chip_;                    // 2 MB chip RAM
    std::vector<uint8_t> chipLo_;                 // S950 12 bit: low 4 bits of every chip byte
    bool fine_ = false;                           // the sample is 12 bit
    uint32_t sampleWords_ = 2, mixBase_ = 0;
    uint32_t revBase_ = 0;                        // reversed copy of the sample (ping-pong loops)
    bool revOk_ = false;
    double sampleRate_ = 8287.0;
    std::array<PaulaChannel, 4> paula_;
    std::array<ChanCtl, 4> ctl_;
    std::array<Voice, 4> voices_;
    AmigaOutputStage output_;
    static constexpr int kSeg = 256;
    float chBuf_[4][kSeg] {};
    uint64_t ageCounter_ = 0;
    int rr_ = 0;
    bool pedal_ = false, hold_ = false;
    float bend_ = 0.0f;
    double tickAcc_ = 0.0, samplesPerTick_ = 960.0;
    double segT0_ = 0.0, absTime_ = 0.0;         // host-sample clock for the block schedule
    double scanAcc_ = 0.0, samplesPerScan_ = 3.0;
    float gain_ = 1.0f;
    bool prepared_ = false;
    std::atomic<float> cursorReq_ { -1.0f };
    EngineVis vis_;
};

} // namespace sqs
