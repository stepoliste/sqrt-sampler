#include "sampler_engine.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <cstdlib>

namespace sqs {
namespace {
constexpr int kHardOrder[4] = { 0, 1, 3, 2 };         // channel order for new voices
constexpr int kPairs[2][2] = { { 0, 3 }, { 1, 2 } };  // same-side channel pairs

// Hann window quantised to the 65 volume steps (what an Amiga mixer would use)
struct HannTable {
    int8_t w[257];
    HannTable() { for (int i = 0; i <= 256; ++i) w[i] = int8_t(std::lround(64.0 * 0.5 * (1.0 - std::cos(2.0 * M_PI * i / 256.0)))); }
};
const HannTable kHann;

inline uint32_t xorshift(uint32_t& s) { s ^= s << 13; s ^= s >> 17; s ^= s << 5; return s; }
inline double rnd(uint32_t& s) { return double(xorshift(s) & 0xFFFFFF) / double(0x1000000); }   // 0..1
inline double clockHz(VideoClock c) { return c == VideoClock::PAL ? kPaulaClockPAL : kPaulaClockNTSC; }
} // namespace

SamplerEngine::SamplerEngine()
{
    for (int c = 0; c < 4; ++c) paula_[size_t(c)].init(c, &SamplerEngine::irqTrampoline, this);
    chip_.assign(kChipRamBytes, 0);
    chipLo_.assign(kChipRamBytes, 0);
    mixBase_ = uint32_t((kChipRamBytes - 4 * 2 * kMixWords * 2) / 2);
    for (auto& ch : paula_) ch.setMemory(chip_.data(), uint32_t(kChipRamBytes / 2));
}

void SamplerEngine::prepare(double hostRate)
{
    fs_ = hostRate;
    updateClocks();
    for (auto& ch : paula_) ch.reset();
    for (auto& c : ctl_) c = ChanCtl{};
    for (auto& v : voices_) { v = Voice{}; v.filter.prepare(fs_); }
    output_.prepare(fs_, p_.model);
    output_.setLED(p_.ledFilter);
    output_.reset();
    gain_ = float(std::pow(10.0, p_.masterGainDb / 20.0));
    tickAcc_ = scanAcc_ = 0.0;
    prepared_ = true;
}

double SamplerEngine::tickRateHz() const
{
    switch (p_.tickSource) {
        case TickSource::VBlankNTSC: return kVBlankNTSC;
        case TickSource::HostTempo:  return std::max(20.0, std::min(999.0, p_.hostBpm)) * 2.0 / 5.0;
        default:                     return kVBlankPAL;
    }
}

void SamplerEngine::updateClocks()
{
    const bool pal = p_.clock == VideoClock::PAL;
    for (auto& ch : paula_) ch.setClock(clockHz(p_.clock), fs_, pal ? kLineCckPAL : kLineCckNTSC);
    samplesPerTick_ = fs_ / tickRateHz();
    samplesPerScan_ = fs_ / (pal ? kScanlineHzPAL : kScanlineHzNTSC);
}

void SamplerEngine::setParams(const EngineParams& np)
{
    const EngineParams old = p_;
    p_ = np;
    p_.grainCount = std::clamp(p_.grainCount, 1, EngineVis::kMaxGrains);
    p_.stretchSpeed = std::clamp(p_.stretchSpeed, 0.0f, 1.0f);
    if (!prepared_) return;
    if (old.model != np.model) { output_.prepare(fs_, np.model); output_.reset(); }
    if (old.ledFilter != np.ledFilter) output_.setLED(np.ledFilter);
    if (old.clock != np.clock || old.tickSource != np.tickSource || old.hostBpm != np.hostBpm) updateClocks();
    if (old.masterGainDb != np.masterGainDb) gain_ = float(std::pow(10.0, np.masterGainDb / 20.0));
    p_.maxVoices = std::clamp(p_.maxVoices, 1, 4);
    if (old.stretchMode != np.stretchMode || old.playMode != np.playMode || old.maxVoices != p_.maxVoices) killAll();
    else
        for (auto& v : voices_) if (v.active) applySettings(v);   // pitch, speed, length, stretch on/off: live
}

void SamplerEngine::setSample(std::shared_ptr<const AmigaSample> s, bool keepVoices)
{
    // where each sounding voice is, as a fraction of the sample, to go on from there
    const double oldBytes = double(sampleWords_) * 2.0;
    const uint32_t oldWords = sampleWords_;
    std::array<double, 4> frac {};
    std::array<bool, 4> carry {};
    for (int vi = 0; vi < 4; ++vi) {
        const Voice& v = voices_[size_t(vi)];
        carry[size_t(vi)] = keepVoices && s && sample_ && prepared_ && v.active && !v.finished;
        if (!carry[size_t(vi)]) continue;
        double b = v.srcPos;
        if (!v.stretch) {
            b = paula_[size_t(v.chA)].playingByte();
            if (revOk_ && b >= double(revBase_) * 2.0) b = oldBytes - 1.0 - (b - double(revBase_) * 2.0);
        }
        frac[size_t(vi)] = std::clamp(b / oldBytes, 0.0, 1.0);
    }
    for (int vi = 0; vi < 4; ++vi)
        if (voices_[size_t(vi)].active && !carry[size_t(vi)]) killVoice(vi);
    for (int c = 0; c < 4; ++c) {
        const int vi = ctl_[size_t(c)].voice;
        if (vi < 0 || !carry[size_t(vi)]) { paula_[size_t(c)].reset(); ctl_[size_t(c)] = ChanCtl{}; }
    }

    sample_ = std::move(s);
    std::memset(chip_.data(), 0, size_t(mixBase_) * 2);
    if (fine_) std::memset(chipLo_.data(), 0, chipLo_.size());
    fine_ = sample_ && sample_->bits == 12 && sample_->lo.size() == sample_->data.size();
    if (sample_) {
        const size_t n = std::min(sample_->data.size(), size_t(mixBase_) * 2);
        std::memcpy(chip_.data(), sample_->data.data(), n);
        if (fine_) std::memcpy(chipLo_.data(), sample_->lo.data(), n);
        sampleWords_ = uint32_t(n / 2);
        sampleRate_ = sample_->rate;
        // a reversed copy right after it, for reverse and ping-pong (Paula only reads forwards)
        revBase_ = sampleWords_;
        revOk_ = size_t(sampleWords_) * 4 <= size_t(mixBase_) * 2;
        if (revOk_)
            for (size_t i = 0; i < n; ++i) chip_[size_t(revBase_) * 2 + i] = chip_[n - 1 - i];
        if (revOk_ && fine_)
            for (size_t i = 0; i < n; ++i) chipLo_[size_t(revBase_) * 2 + i] = chipLo_[n - 1 - i];
        // the note the sample was taken at (nearest ProTracker period, finetune 0)
        int best = 12, bestD = INT32_MAX;
        for (int i = 0; i < kPTNotes; ++i) {
            const int d = std::abs(int(kPTPeriods[8][i]) - sample_->samplePeriod);
            if (d < bestD) { bestD = d; best = i; }
        }
        sampleNote_ = best;
    } else {
        sampleWords_ = 2;
    }
    setOctaveMemory();

    // carried voices: same place, same pitch (the period follows the new sampling note)
    const double ratio = double(sampleWords_) / double(std::max<uint32_t>(2, oldWords));
    for (int vi = 0; vi < 4; ++vi) {
        if (!carry[size_t(vi)]) continue;
        Voice& v = voices_[size_t(vi)];
        if (!revOk_) v.rev = false;
        if (v.trigger) {
            Region& sl = v.slice;
            sl.start = std::clamp<uint32_t>(uint32_t(std::lround(double(sl.start) * ratio)), 1u, sampleWords_ - 1);
            sl.end = std::clamp<uint32_t>(uint32_t(std::lround(double(sl.end) * ratio)), sl.start + 1, sampleWords_);
            sl.loopStart = sl.first = sl.start;
        }
        const Region r = regionOf(v);
        v.srcPos = std::clamp(frac[size_t(vi)] * double(sampleWords_) * 2.0, double(r.start) * 2.0, double(r.end) * 2.0 - 2.0);
        if (v.rev && !v.stretch) v.srcPos = std::max(v.srcPos, double(r.first) * 2.0 + 2.0);
        for (int ch : { v.chA, v.chB }) {
            if (ch < 0) continue;
            paula_[size_t(ch)].dmaOff();
            ctl_[size_t(ch)] = ChanCtl{};
            ctl_[size_t(ch)].voice = vi;
        }
        startVoice(v);                // the period follows the new sampling note
    }
}

void SamplerEngine::setOctaveMemory()
{
    for (auto& ch : paula_) ch.setLowBits(fine_ ? chipLo_.data() : nullptr);
    // the octave copies of the sample (same addresses as the sample and its reversed copy)
    for (int k = 1; k <= PaulaChannel::kMaxSkip; ++k) {
        const int8_t* m = nullptr;
        const uint8_t* lo = nullptr;
        uint32_t words = 0;
        if (sample_ && k <= AmigaSample::kOctaves) {
            const auto& o = sample_->octave[k - 1];
            if (o.size() >= size_t(sampleWords_) * 4) { m = o.data(); words = uint32_t(o.size() / 2); }
            if (m && fine_ && sample_->octaveLo[k - 1].size() == o.size()) lo = sample_->octaveLo[k - 1].data();
        }
        for (auto& ch : paula_) ch.setOctaveMemory(k, m, words, lo);
    }
}

// ---------------------------------------------------------------- geometry

uint32_t SamplerEngine::paramLoopStart() const
{
    const uint32_t E = sampleWords_;
    const uint32_t w = 1 + uint32_t(std::floor(std::clamp(p_.loopStart, 0.0f, 1.0f) * float(E - 1)));
    return std::min(w, E - 1);
}

uint32_t SamplerEngine::paramRegionEnd() const
{
    // END: where the sample stops (Gate and One shot), and the end of the loop when it loops
    const uint32_t E = sampleWords_;
    const uint32_t le = 1 + uint32_t(std::lround(std::clamp(p_.loopEnd, 0.0f, 1.0f) * float(E - 1)));
    const uint32_t lo = (p_.loop && !p_.oneShot) ? paramLoopStart() + 1 : 2u;
    return std::clamp(le, std::min(lo, E), E);
}

uint32_t SamplerEngine::paramStartWord() const
{
    const uint32_t w = 1 + uint32_t(std::floor(std::clamp(p_.sampleStart, 0.0f, 1.0f) * float(sampleWords_ - 1)));
    return std::min(w, paramRegionEnd() - 1);
}

SamplerEngine::Region SamplerEngine::regionOf(const Voice& v) const
{
    if (v.trigger) return v.slice;
    Region r;
    r.start = 1;
    r.end = paramRegionEnd();
    r.loop = p_.loop && !p_.oneShot;
    r.loopStart = r.loop ? paramLoopStart() : 1;
    r.pingPong = r.loop && p_.pingPong && revOk_;
    r.first = paramStartWord();
    return r;
}

SamplerEngine::Region SamplerEngine::playRegion(const Voice& v) const
{
    const Region r = regionOf(v);
    if (!v.rev) return r;
    // the same region in the reversed copy: from the end down to Start, or the loop backwards
    Region q;
    q.start = q.loopStart = q.first = revWord(r.end);
    q.end = r.loop ? revWord(r.loopStart) : revWord(r.first);
    q.loop = r.loop;
    q.pingPong = r.pingPong;
    return q;
}

uint32_t SamplerEngine::grainWords(const Voice& v) const
{
    const double w = std::max(2.0, std::round(double(v.grainMs) * 0.001 * sampleRate_ * 0.5));
    return uint32_t(std::min<double>(w, kMaxBlockWords));
}

int SamplerEngine::grainLen(const Voice& v) const
{
    return std::max(16, int(std::lround(double(v.grainMs) * 0.001 * sampleRate_)));
}

SliceSettings SamplerEngine::settingsFor(const Voice& v) const
{
    SliceSettings s;
    s.pitch = p_.pitch; s.reverse = p_.reverse; s.stretch = p_.stretchOn;
    s.speed = p_.stretchSpeed; s.grainMs = p_.grainMs;
    if (v.trigger && p_.sliceAffect == SliceAffect::Single && v.sliceIdx >= 0 && v.sliceIdx != p_.selectedSlice) {
        const auto& set = sliceSet_;
        if (set && v.sliceIdx < int(set->size())) s = (*set)[size_t(v.sliceIdx)];
    }
    s.speed = std::clamp(s.speed, 0.0f, 1.0f);
    s.grainMs = std::clamp(s.grainMs, 1.0f, 2000.0f);
    s.pitch = std::clamp(s.pitch, -48, 48);
    return s;
}

void SamplerEngine::applySettings(Voice& v)
{
    // reverse is taken at note-on; the rest follows the knobs while the note plays
    const SliceSettings s = settingsFor(v);
    v.pitch = std::clamp(s.pitch + v.addPitch, -48, 48);
    v.speed = v.forceSpeed >= 0.0f ? v.forceSpeed : s.speed;
    v.grainMs = s.grainMs;
    const bool on = v.forceStretch >= 0 ? v.forceStretch != 0 : s.stretch;
    if (on != v.stretch) setStretch(v, on);
}

SamplerEngine::Block SamplerEngine::normalBlock(const Voice& v, uint32_t from, bool inRev) const
{
    const Region r = playRegion(v);
    if (r.pingPong && inRev != v.rev) {
        // in the other copy (the return pass of a ping-pong loop): finish it, then turn again
        const uint32_t otherEnd = revWord(r.loopStart);
        if (from < otherEnd) return Block{ from, std::min<uint32_t>(otherEnd - from, kMaxBlockWords), false };
        from = r.loopStart;
        return Block{ from, std::min<uint32_t>(r.end - from, kMaxBlockWords), false };
    }
    if (from >= r.end) {
        if (!r.loop) return Block{};
        if (r.pingPong)   // loop end reached: the loop again in the other direction
            return Block{ revWord(r.end), std::min<uint32_t>(r.end - r.loopStart, kMaxBlockWords), false };
        from = r.loopStart;
    }
    from = std::max(from, r.start);
    if (from >= r.end) return Block{};
    return Block{ from, std::min<uint32_t>(r.end - from, kMaxBlockWords), false };
}

SamplerEngine::Block SamplerEngine::stretchBlock(const Voice& v, double srcPos, uint32_t words, int dir) const
{
    const Region r = regionOf(v);
    uint32_t w = uint32_t(std::max(0.0, srcPos) * 0.5);
    if (dir < 0 && revOk_) {
        // read head going backwards: the segment before it, from the reversed copy
        const uint32_t lo = r.loop ? r.loopStart : r.first;
        if (r.pingPong) w = std::clamp(w, lo + 1, r.end);
        else {
            if (w <= lo) { if (!r.loop) return Block{}; w = r.end; }
            w = std::min(w, r.end);
        }
        const uint32_t from = std::max(lo, w > words ? w - words : 0u);
        return Block{ revWord(w), std::max<uint32_t>(1, w - from), false };
    }
    if (w >= r.end) {
        if (!r.loop) return Block{};
        w = r.loopStart;
    }
    w = std::max(w, r.start);
    if (w >= r.end) return Block{};
    return Block{ w, std::max<uint32_t>(1, std::min<uint32_t>(words, r.end - w)), false };
}

void SamplerEngine::latch(int ch, const Block& b, WinMode mode)
{
    auto& P = paula_[size_t(ch)];
    P.writeLC(b.null ? 0 : b.lc);            // word 0 is the zero word
    P.writeLEN(b.null ? 1 : b.len);
    auto& c = ctl_[size_t(ch)];
    c.pending = Win{ mode, 1.0, 0.0, 0.0, 0.0 };
    c.pendingNull = b.null;
    c.pendLc = b.null ? 0 : b.lc;
    c.pendLen = b.null ? 1 : b.len;
}

double SamplerEngine::blockSeconds(int ch, uint32_t words) const
{
    // with SKIP k the channel fetches whole groups of 2^k words
    const auto& P = paula_[size_t(ch)];
    const uint32_t step = 1u << P.skip();
    return double((words + step - 1) / step) * 2.0 * double(P.period()) / clockHz(p_.clock);
}

double SamplerEngine::srcByteAt(int ch, double t) const
{
    const ChanCtl& c = ctl_[size_t(ch)];
    Sched next;                                   // the latched block follows the one playing
    if (c.now.valid && !c.pendingNull)
        next = Sched{ c.pendLc, c.pendLen, c.now.t0 + c.now.dur, blockSeconds(ch, c.pendLen) * fs_, true };
    for (const Sched* s : std::initializer_list<const Sched*> { &c.prev, &c.now, &next })
        if (s->valid && s->dur > 0.0 && t >= s->t0 && t < s->t0 + s->dur)
            return double(s->lc) * 2.0 + (t - s->t0) / s->dur * double(s->len) * 2.0;
    return -1.0;
}

// The CPU picks where the next DMA block starts. Taking the read head position
// as is makes every splice a jump in the waveform (clicks, buzz at the segment
// rate, phasing in the cross-fades). So, like choosing loop points by ear, the
// CPU looks around the read head for the word whose next bytes look most like
// what the listener hears at the splice: the natural continuation of the block
// that ends (one channel), or what the partner channel plays at that moment
// (paired channels). The comparison is an AMDF (sum of absolute differences of
// 8-bit bytes: subtractions only, no multiplies) over 12 ms, and the search
// reaches +-20 ms whatever the segment length: a splice can only be seamless if
// the search spans a whole period of what is playing, and the period of a low
// note (15 ms at C-2) or of a chord (about 30 ms for a major triad) is longer
// than short segments. In silence nothing is searched, and when the natural
// continuation is (nearly) as good as the best match it is kept, so at speed 1
// the playback stays exactly as recorded.
uint32_t SamplerEngine::alignSplice(uint32_t target, double refByte, uint32_t areaLo, uint32_t areaHi, bool junction, double searchSec) const
{
    const int32_t chipBytes = int32_t(chip_.size());
    const int32_t ref = int32_t(std::lround(refByte));      // may be odd: the partner plays any byte
    const int L = std::clamp(int(0.012 * sampleRate_), 32, 512);                       // bytes compared
    const uint32_t W = uint32_t(searchSec * sampleRate_ * 0.5) + 1;                    // words searched each way
    if (ref < 2 || ref + L > int32_t(mixBase_) * 2) return target;
    const uint32_t lo = std::max<uint32_t>(areaLo, target > W ? target - W : 0);
    const uint32_t hiEnd = areaHi > areaLo + 1 ? areaHi - 1 : areaLo;
    const uint32_t hi = std::min<uint32_t>({ target + W, hiEnd, uint32_t((chipBytes - L) / 2) });
    if (hi <= lo) return target;
    const int8_t* d = chip_.data();
    const int8_t* r = d + ref;
    int refAbs = 0;
    for (int i = 0; i < L; ++i) refAbs += std::abs(int(r[i]));
    const uint32_t nat = uint32_t(std::lround(refByte * 0.5));   // nearest word
    const bool natIn = nat >= lo && nat <= hi;
    if (refAbs < 2 * L) return natIn ? nat : target;           // silence: keep going (or follow the read head)
    // sum in chunks, giving up on a candidate as soon as it is worse than the best so far
    auto amdf = [&](uint32_t c, int limit) {
        const int8_t* q = d + 2 * size_t(c);
        int sum = 0;
        for (int i0 = 0; i0 < L; i0 += 32) {
            const int n = std::min(32, L - i0);
            for (int i = 0; i < n; ++i) sum += std::abs(int(r[i0 + i]) - int(q[i0 + i]));
            if (sum >= limit) break;
        }
        return sum;
    };
    const int natD = natIn ? amdf(nat, INT32_MAX) : INT32_MAX;
    int bestD = natD;
    uint32_t best = natIn ? nat : target;
    for (uint32_t c = lo; c <= hi; ++c) {
        const int D = amdf(c, bestD);
        if (D < bestD) { bestD = D; best = c; }
    }
    if (natIn && natD <= bestD + bestD / 8 + L) return nat;
    if (!natIn && searchSec < 0.019 && junction) {
        // GRIT: a narrow search cannot reach the next waveform period; at speed (nearly) 1
        // the natural continuation is just outside it, so look at it too
        const uint32_t natW = uint32_t(std::lround(refByte * 0.5));
        if (natW >= areaLo && natW + 1 < areaHi && (natW > target ? natW - target : target - natW) <= 2 * W) {
            const int d = amdf(natW, INT32_MAX);
            if (d <= bestD + bestD / 8 + L) return natW;
        }
    }
    if (!junction || junctionStep(best, refByte, 8) <= 2) return best;     // already continuous
    // One channel (Hard) and the best match would still jump: among the words that match about
    // as well, take the one whose first bytes continue the last byte played (value and slope).
    // Like putting a loop point on a zero crossing that goes the same way.
    const int limit = bestD + bestD / 4 + L;
    const bool narrow = searchSec < 0.002;        // GRIT near 1: only the junction counts
    auto jcost = [&](uint32_t c) {
        const int8_t* q = d + 2 * size_t(c);
        const int a0 = int(q[0]) - int(r[0]), a1 = int(q[1]) - int(r[1]), a2 = int(q[2]) - int(r[2]);
        return 4 * std::abs(a0) + 2 * std::abs(a1) + std::abs(a2) + std::abs((a1 - a0)) * 2;
    };
    int bestJ = jcost(best);
    uint32_t pick = best;
    for (uint32_t c = lo; c <= hi; ++c) {
        const int J = jcost(c);
        if (J >= bestJ) continue;
        if (narrow || amdf(c, limit) < limit) { bestJ = J; pick = c; }
    }
    return pick;
}

int SamplerEngine::junctionStep(uint32_t lc, double refByte, int motionTimes) const
{
    const int32_t ref = int32_t(std::lround(refByte));
    if (ref < 2 || ref + 2 >= int32_t(chip_.size()) || 2 * size_t(lc) + 2 >= chip_.size()) return 0;
    const int8_t* d = chip_.data();
    // jump between what would have followed and what follows instead, and how fast the
    // signal moves there anyway (a step is only a click where the waveform is smooth)
    const int jump = std::abs(int(d[2 * size_t(lc)]) - int(d[ref]));
    int motion = 0;
    for (int i = -4; i < 4; ++i)
        if (ref + i - 1 >= 0 && ref + i + 1 < int32_t(chip_.size())) motion += std::abs(int(d[ref + i + 1]) - int(d[ref + i]));
    return jump - (motionTimes * motion) / 64;    // minus motionTimes / 8 x the mean change per byte
}

// Grain version: the new grain fades in over what the other grains will play
// during its first bytes, so the reference is their window-weighted mix (all
// grains stay phase-locked to each other, not just pairs of them). The candidate
// read position is offset by age0 bytes (grains placed at note-on already have
// an age). keep: position to prefer when it is nearly as good (-1 = none).
int32_t SamplerEngine::alignGrain(const Voice& v, int self, int32_t target, int age0, int lenBytes, int32_t spanLo, int32_t spanHi, int32_t keep) const
{
    const int32_t total = int32_t(revOk_ ? revBase_ + sampleWords_ : sampleWords_) * 2;
    const int L = std::clamp(lenBytes / 2, 8, 128);                     // bytes compared
    const int32_t W = int32_t(0.020 * sampleRate_) + 1;                // +-20 ms, as for the DMA splices
    const int32_t lo = std::max({ spanLo, target - W, -age0 });
    const int32_t hi = std::min({ spanHi - lenBytes, target + W, total - age0 - L });
    if (hi <= lo) return target;
    const int8_t* d = chip_.data();
    int16_t ref[128];
    int refAbs = 0;
    bool any = false;
    for (int i = 0; i < L; ++i) {
        int acc = 0, wsum = 0;
        for (int j = 0; j < p_.grainCount; ++j) {
            const Grain& o = v.grains[size_t(j)];
            if (j == self || !o.active) continue;
            const int a = o.age + i;
            if (a >= o.len) continue;
            const int32_t at = o.pos + a;
            const int w = kHann.w[(a * 256) / o.len];
            acc += (at >= 0 && at < total ? int(d[at]) : 0) * w;
            wsum += w;
        }
        ref[i] = int16_t(wsum > 0 ? acc / wsum : 0);
        any |= wsum > 0;
        refAbs += std::abs(int(ref[i]));
    }
    const bool keepIn = keep >= lo && keep <= hi;
    if (!any) return keepIn ? keep : target;
    if (refAbs < 2 * L) return keepIn ? keep : target;           // silence: nothing to match
    auto amdf = [&](int32_t c, int limit) {
        const int8_t* q = d + (c + age0);
        int sum = 0;
        for (int i0 = 0; i0 < L; i0 += 32) {
            const int n = std::min(32, L - i0);
            for (int i = 0; i < n; ++i) sum += std::abs(int(ref[i0 + i]) - int(q[i0 + i]));
            if (sum >= limit) break;
        }
        return sum;
    };
    const int keepD = keepIn ? amdf(keep, INT32_MAX) : INT32_MAX;
    int bestD = keepD;
    int32_t best = keepIn ? keep : target;
    for (int32_t c = lo; c <= hi; ++c) {
        const int D = amdf(c, bestD);
        if (D < bestD) { bestD = D; best = c; }
    }
    if (keepIn && keepD <= bestD + bestD / 8 + L) best = keep;
    return best;
}

void SamplerEngine::startChannel(int ch, const Block& b, WinMode firstWin)
{
    // Paula drops the first word after a DMA start, so start one word early
    // (exactly what happens to ProTracker's zeroed first word).
    Block s = b;
    if (!s.null && s.lc > 0 && s.len < kMaxBlockWords) { --s.lc; ++s.len; }
    latch(ch, s, firstWin);
    paula_[size_t(ch)].dmaOn();              // the interrupt then latches the next block
}

double SamplerEngine::srcPerOutByte(const Voice& v, int ch) const
{
    // source bytes the cursor moves while the channel plays one byte of the mix buffer
    return double(v.speed) * sampleRate_ * double(paula_[size_t(ch)].period()) / clockHz(p_.clock);
}

double SamplerEngine::srcIncrement(const Voice& v) const
{
    return double(v.speed) * sampleRate_ / fs_;
}

GrainDirection SamplerEngine::grainDirection(const Voice& v) const
{
    if (!v.rev) return p_.direction;
    switch (p_.direction) {
        case GrainDirection::Forward:  return GrainDirection::Backward;
        case GrainDirection::Backward: return GrainDirection::Forward;
        default:                       return GrainDirection::PingPong;
    }
}

double SamplerEngine::grainSign(const Voice& v) const
{
    switch (grainDirection(v)) {
        case GrainDirection::Backward: return -1.0;
        case GrainDirection::PingPong: return double(v.dir);
        default:                       return 1.0;
    }
}

void SamplerEngine::advanceCursor(Voice& v, double bytes) const
{
    const Region r = regionOf(v);
    const double lo = double(r.loop ? r.loopStart : r.start) * 2.0;
    const double s0 = double(r.start) * 2.0, e = double(r.end) * 2.0;
    if (e - lo < 2.0) return;
    if (v.smode != StretchMode::Grain) {
        if (r.pingPong) {                         // bounce between the loop points
            v.srcPos += bytes * v.dir;
            if (v.srcPos >= e) { v.srcPos = 2.0 * e - v.srcPos; v.dir = -1; }
            if (v.srcPos < lo) { v.srcPos = 2.0 * lo - v.srcPos; v.dir = 1; }
            v.srcPos = std::clamp(v.srcPos, lo, e - 1.0);
            return;
        }
        if (v.rev) {                              // reverse: down to Start, or round the loop backwards
            const double low = r.loop ? lo : double(r.first) * 2.0;
            v.srcPos -= bytes;
            if (v.srcPos < low) { if (r.loop) { while (v.srcPos < lo) v.srcPos += (e - lo); } else v.srcPos = low; }
            return;
        }
        v.srcPos += bytes;
        if (v.srcPos >= e) { if (r.loop) { while (v.srcPos >= e) v.srcPos -= (e - lo); } else v.srcPos = e; }
        return;
    }
    const GrainDirection gd = grainDirection(v);
    const double back0 = v.rev ? double(r.first) * 2.0 : s0;     // where a backward one shot ends
    if (p_.oneShot) {                             // one shot: the cursor stops at the end and the voice fades
        switch (gd) {
            case GrainDirection::Forward:  v.srcPos += bytes; if (v.srcPos >= e) { v.srcPos = e - 1.0; v.ended = true; } break;
            case GrainDirection::Backward: v.srcPos -= bytes; if (v.srcPos < back0) { v.srcPos = back0; v.ended = true; } break;
            case GrainDirection::PingPong:
                v.srcPos += bytes * v.dir;
                if (v.srcPos >= e) { v.srcPos = 2.0 * e - v.srcPos; v.dir = -1; }
                if (v.srcPos < back0) { v.srcPos = back0; v.ended = true; }
                break;
        }
        return;
    }
    switch (gd) {
        case GrainDirection::Forward:
            v.srcPos += bytes;
            while (v.srcPos >= e) v.srcPos -= (e - lo);
            if (v.srcPos < s0) v.srcPos = s0;
            break;
        case GrainDirection::Backward:
            v.srcPos -= bytes;
            while (v.srcPos < lo) v.srcPos += (e - lo);
            break;
        case GrainDirection::PingPong:
            v.srcPos += bytes * v.dir;
            if (v.srcPos >= e) { v.srcPos = 2.0 * e - v.srcPos; v.dir = -1; }
            if (v.srcPos < lo) { v.srcPos = 2.0 * lo - v.srcPos; v.dir = 1; }
            v.srcPos = std::clamp(v.srcPos, lo, e - 1.0);
            break;
    }
}

// --------------------------------------------------------------- grains

double SamplerEngine::wrapInRegion(const Region& r, double pos)
{
    const double lo = double(r.loop ? r.loopStart : r.start) * 2.0, e = double(r.end) * 2.0;
    const double span = e - lo;
    if (span < 2.0) return lo;
    if (pos >= e) pos = lo + std::fmod(pos - lo, span);
    else if (pos < lo) pos = e - std::fmod(lo - pos, span);
    return pos;
}

void SamplerEngine::grainSpan(const Voice& v, const Region& r, int32_t& lo, int32_t& hi) const
{
    if (!v.rev) { lo = int32_t(r.start) * 2; hi = int32_t(r.end) * 2; return; }
    lo = int32_t(revWord(r.end)) * 2;
    hi = int32_t(revWord(r.start)) * 2;
}

void SamplerEngine::spawnGrain(Voice& v, Grain& g, double center, int32_t lo, int32_t hi, int len, int spray)
{
    double start = center - 0.5 * len + (spray > 0 ? (rnd(v.rng) * 2.0 - 1.0) * spray : 0.0);
    const double l = double(lo), h = double(hi) - len;
    start = h > l ? std::clamp(start, l, h) : l;
    g.pos = int32_t(start);
    g.len = len;
    g.age = 0;
    g.active = true;
}

void SamplerEngine::startGrains(Voice& v)
{
    const Region r = regionOf(v);
    const int len = grainLen(v);
    const int spray = int(std::lround(p_.sprayMs * 0.001 * sampleRate_));
    const int N = p_.grainCount;
    const GrainDirection gd = grainDirection(v);
    v.dir = gd == GrainDirection::Backward ? -1 : (gd == GrainDirection::PingPong && v.rev ? -1 : 1);
    int32_t lo, hi;
    grainSpan(v, r, lo, hi);
    // how fast the cursor moves through the bytes the grains read
    const double move = srcPerOutByte(v, v.chA) * grainSign(v) * (v.rev ? -1.0 : 1.0);
    for (int k = 0; k < EngineVis::kMaxGrains; ++k) {
        Grain& g = v.grains[size_t(k)];
        g.active = false;
        if (k >= N) continue;
        spawnGrain(v, g, toGrainByte(v, v.srcPos), lo, hi, len, spray);
        g.age = (k * len) / N;                    // spread the windows evenly...
        // ...as if each had started earlier on the same timeline, so that all of
        // them read the same byte now (coherent, no comb filtering at speed 1)
        g.pos = std::clamp(g.pos - int32_t(std::lround(g.age * move)), lo, std::max(lo, hi - len));
        // and phase-locked to the grains already placed
        if (k > 0) g.pos = alignGrain(v, k, g.pos, g.age, len, lo, hi, g.pos);
    }
    mixGrains(v, v.chA, 0, v.srcPos);
    startChannel(v.chA, Block{ mixHalfWord(v.chA, 0), kMixWords, false }, WinMode::Full);
}

void SamplerEngine::mixGrains(Voice& v, int ch, int half, double cursorNow)
{
    // A software mixer like the ones Amiga trackers used for more than four
    // voices: integer sum of 8-bit samples times 6-bit window, scaled with an
    // integer divide (rounds toward -inf like a shift), clipped to 8 bits.
    const Region r = regionOf(v);
    const int len = grainLen(v);
    const int spray = int(std::lround(p_.sprayMs * 0.001 * sampleRate_));
    const int N = p_.grainCount;
    const int div = 64 * N;
    // source bytes per output byte (the buffer plays at the note's period)
    const double srcPerOut = srcPerOutByte(v, ch);
    const double dirSign = grainSign(v);
    int32_t lo, hi;
    grainSpan(v, r, lo, hi);
    int8_t* dst = chip_.data() + size_t(mixHalfWord(ch, half)) * 2;
    const int bytes = int(kMixWords) * 2;
    // notes above B-3: each grain steps 2^k bytes per mixed byte, through the octave copy
    // (the mixer does the skipping, the channel plays the buffer at a period in range)
    const int step = 1 << std::clamp(v.grainSkip, 0, AmigaSample::kOctaves);
    const int8_t* src = chip_.data();
    const uint8_t* srcLo = fine_ ? chipLo_.data() : nullptr;
    if (v.grainSkip > 0 && sample_ && sample_->octave[v.grainSkip - 1].size() >= size_t(hi)) {
        src = sample_->octave[v.grainSkip - 1].data();
        srcLo = (fine_ && sample_->octaveLo[v.grainSkip - 1].size() >= size_t(hi)) ? sample_->octaveLo[v.grainSkip - 1].data() : nullptr;
    }
    uint8_t* dstLo = chipLo_.data() + size_t(mixHalfWord(ch, half)) * 2;
    for (int i = 0; i < bytes; ++i) {
        // grains that ended start again first, so that every grain is at the same
        // moment when the new ones are placed and aligned
        for (int k = 0; k < N; ++k) {
            Grain& g = v.grains[size_t(k)];
            if (g.active) continue;
            // the buffer plays one block later: aim at where the cursor will be
            spawnGrain(v, g, toGrainByte(v, wrapInRegion(r, cursorNow + dirSign * srcPerOut * double(bytes + i))), lo, hi, len, spray);
            // phase-align the new grain with what the others are playing; at speed 1
            // they all share one timeline, so prefer continuing it exactly
            int32_t keep = -1;
            if (std::abs(srcPerOut - 1.0) < 0.01) {
                int refW = -1;
                for (int j = 0; j < N; ++j) {
                    const Grain& o = v.grains[size_t(j)];
                    if (j == k || !o.active) continue;
                    const int wj = kHann.w[(o.age * 256) / o.len];
                    if (wj > refW) { refW = wj; keep = o.pos + o.age; }
                }
            }
            g.pos = alignGrain(v, k, g.pos, 0, len, lo, hi, keep);
        }
        int acc = 0;
        for (int k = 0; k < EngineVis::kMaxGrains; ++k) {
            Grain& g = v.grains[size_t(k)];
            if (!g.active) continue;
            const int32_t idx = g.pos + g.age;
            int s = (idx >= lo && idx < hi) ? src[size_t(idx)] : 0;
            if (fine_) s = s * 16 + ((idx >= lo && idx < hi && srcLo) ? (srcLo[size_t(idx)] & 15) : 0);   // 12 bit
            acc += s * kHann.w[(g.age * 256) / g.len];
            g.age += step;
            if (g.age >= g.len) g.active = false;     // starts again on the next byte (if k < N)
        }
        const int q = acc * 2;
        int out = q >= 0 ? q / div : -((-q + div - 1) / div);
        if (fine_) {                                  // S950: a 12-bit mix, stored as byte + low 4 bits
            out = std::clamp(out, -2048, 2047);
            dst[i] = int8_t(out >> 4);
            dstLo[i] = uint8_t(out & 15);
        } else {
            dst[i] = int8_t(std::clamp(out, -128, 127));
        }
    }
}

// --------------------------------------------------------- audio interrupt

void SamplerEngine::onIrq(int ch)
{
    ChanCtl& c = ctl_[size_t(ch)];
    c.prevWin = c.cur;                    // still heard until the old block's last word is out
    c.cur = c.pending;
    c.curNull = c.pendingNull;
    // when the block just fetched will sound: after the word now playing, or (DMA start)
    // after the first word, which is dropped, about half a scanline later on average
    const PaulaChannel& Pc = paula_[size_t(ch)];
    const double tNow = segT0_ + double(Pc.renderIndex());
    uint32_t lc = c.pendLc, len = c.pendLen;
    double t0 = tNow + Pc.hostToWordEnd();
    if (Pc.dmaStarting()) {
        if (len > 1) { ++lc; --len; }
        t0 = tNow + 0.5 * (p_.clock == VideoClock::PAL ? kLineCckPAL : kLineCckNTSC) * fs_ / clockHz(p_.clock);
    }
    c.prev = c.now;
    c.now = Sched{ lc, len, t0, blockSeconds(ch, len) * fs_, !c.pendingNull };
    const int vi = c.voice;
    if (vi < 0 || !sample_) { latch(ch, Block{}, WinMode::Silent); return; }
    Voice& v = voices_[size_t(vi)];
    auto& P = paula_[size_t(ch)];
    const double dirSign = v.smode == StretchMode::Grain ? grainSign(v) : double(v.dir);
    const double srcNow = v.srcPos + (v.stretch ? dirSign * srcIncrement(v) * P.renderIndex() : 0.0);

    if (v.stretch && v.smode == StretchMode::Grain) {
        // the half that just started is playing: fill the other one
        const int playing = (P.blockStart() >= mixHalfWord(ch, 1)) ? 1 : 0;
        mixGrains(v, ch, 1 - playing, srcNow);
        latch(ch, Block{ mixHalfWord(ch, 1 - playing), kMixWords, false }, WinMode::Full);
        return;
    }

    if (c.curNull) {
        latch(ch, Block{}, WinMode::Silent);
        bool any = false;
        for (int k : { v.chA, v.chB })
            if (k >= 0 && (k == v.chA || v.paired) && paula_[size_t(k)].busy() && !ctl_[size_t(k)].curNull) any = true;
        if (!any) v.finished = true;
        return;
    }

    if (v.stretch) {
        // the CPU writes one block ahead: pick the segment where the read head
        // will be when this block has finished
        const double blockSecs = blockSeconds(ch, P.blockLen());
        Voice ahead;
        ahead.smode = v.smode; ahead.trigger = v.trigger; ahead.slice = v.slice; ahead.rev = v.rev;
        ahead.srcPos = srcNow; ahead.dir = v.dir;
        advanceCursor(ahead, double(v.speed) * sampleRate_ * blockSecs);
        Block b = stretchBlock(v, ahead.srcPos, grainWords(v), ahead.dir);
        if (!b.null) {
            double ref = -1.0;
            if (!v.paired) ref = double(P.blockEnd()) * 2.0;     // what would follow without a splice
            else {
                const int other = (ch == v.chA) ? v.chB : v.chA;
                if (other >= 0) ref = srcByteAt(other, c.now.t0 + c.now.dur);
            }
            if (ref >= 0.0) {
                const Region r = regionOf(v);
                const bool rev = inRevCopy(b.lc);
                const uint32_t lo = rev ? revWord(r.end) : r.start;
                const uint32_t hi = rev ? revWord(r.loop ? r.loopStart : r.first) : r.end;
                // Hard: GRIT narrows the search from +-20 ms (period-matched, clean) down to
                // +-0.6 ms (the read head's fixed grid, Akai style)
                const double g = v.paired ? 0.0 : std::clamp(double(p_.hardGrit), 0.0, 1.0);
                b.lc = alignSplice(b.lc, ref, lo, hi, !v.paired, 0.0006 + 0.0194 * (1.0 - g) * (1.0 - g));
                b.len = std::max<uint32_t>(1, std::min<uint32_t>(grainWords(v), hi - b.lc));
            }
            bool dip = false;
            if (!v.paired && ref >= 0.0 && uint32_t(std::lround(ref * 0.5)) != b.lc)
                dip = junctionStep(b.lc, ref, 12) > 4;     // jump > 1.5x the usual change + 4
            latch(ch, b, v.paired ? WinMode::Tri : WinMode::Full);
            if (dip) {
                // no word continues the waveform here: the Copper list takes AUDxVOL down over the
                // last ~1.5 ms of this block and up again over the first ~1.5 ms of the next, so
                // the jump happens at volume 0 instead of clicking
                const double secPerByte = P.periodPerSourceByte() / clockHz(p_.clock);
                const double fadeBytes = 0.0015 / secPerByte;
                c.cur.fout = std::min(0.5, fadeBytes / std::max(2.0, double(P.blockLen()) * 2.0));
                c.pending.fin = std::min(0.5, fadeBytes / std::max(2.0, double(b.len) * 2.0));
            }
            return;
        }
        latch(ch, b, v.paired ? WinMode::Tri : WinMode::Full);
    } else {
        latch(ch, normalBlock(v, P.blockEnd(), inRevCopy(P.blockEnd() - 1)), WinMode::Full);
    }
}

// ------------------------------------------------------------------- pitch

namespace {
// Paula's DMA delivers one word per scanline (227 CCK): a period under ~114 cannot be fed
// and ProTracker's B-3 (113) already plays a little flat, repeating words. So from B-3 up
// a note plays from an octave copy (SKIP k) at period x 2^k, always 120 (A#-3) or more.
constexpr int kSkipBelow = 120;
}

SamplerEngine::ChanPitch SamplerEngine::noteToPeriod(int note, int pitch) const
{
    const int ft = std::clamp(p_.finetune, -8, 7);
    const int sn = std::clamp(sampleNote_, 0, kPTNotes - 1);
    const int semis = note - p_.rootKey + pitch;
    const int16_t* row = kPTPeriods[ft + 8];
    ChanPitch c;
    if (p_.pitchMode == PitchMode::ProTracker) {
        const int idx = sn + semis;
        if (idx >= kPTNotes - 1) {
            // B-3 and up: B-2 .. A#-3 of the table again, one octave copy up per octave
            // (B-3 = B-2's period 226 with SKIP 1, C-4 = C-3's 214 with SKIP 1, and so on)
            const int oct = std::min((idx - 23) / 12, PaulaChannel::kMaxSkip);
            c.per = row[std::min(idx - 12 * oct, kPTNotes - 1)];
            c.skip = oct;
        } else if (idx >= 0) c.per = row[idx];
        else if (p_.rangeMode == RangeMode::Clamp) c.per = row[0];
        else {
            const int oct = (-idx + 11) / 12;
            c.per = int(row[idx + 12 * oct]) << oct;           // octaves below C-1: double the period
        }
    } else {
        const double base = kPTPeriods[8][sn];
        double x = base * std::pow(2.0, -(double(semis) + ft / 8.0) / 12.0);
        if (p_.rangeMode == RangeMode::Clamp) x = std::min(x, double(row[0]));
        while (x < kSkipBelow - 0.5 && c.skip < PaulaChannel::kMaxSkip) { x *= 2.0; ++c.skip; }
        c.per = int(std::lround(x));
    }
    c.per = clampPeriod(c.per);
    return c;
}

SamplerEngine::ChanPitch SamplerEngine::writtenPeriod(ChanPitch base) const
{
    // the pitch wheel (+-2 semitones) is applied as a whole-number period, per tick
    if (bend_ == 0.0f) return base;
    double x = double(base.per) * std::pow(2.0, -2.0 * double(bend_) / 12.0);
    ChanPitch c { 0, base.skip };
    while (x < kSkipBelow - 0.5 && c.skip < PaulaChannel::kMaxSkip) { x *= 2.0; ++c.skip; }   // bent over B-3
    while (c.skip > 0 && x >= 2.0 * kSkipBelow) { x *= 0.5; --c.skip; }                         // back under it
    c.per = clampPeriod(int(std::lround(x)));
    return c;
}

void SamplerEngine::applyPitch(Voice& v)
{
    const ChanPitch c = writtenPeriod(noteToPeriod(v.trigger ? p_.rootKey : v.note, v.pitch));
    const bool grain = v.stretch && v.smode == StretchMode::Grain;
    v.grainSkip = grain ? c.skip : 0;                // grains: the mixer skips, not the DMA
    for (int ch : { v.chA, v.chB }) {
        if (ch < 0) continue;
        paula_[size_t(ch)].writePER(c.per);
        paula_[size_t(ch)].writeSkip(grain ? 0 : c.skip);
    }
}

// --------------------------------------------------------------- envelopes

void SamplerEngine::advanceEnv(Voice& v, double dt) const
{
    switch (v.stage) {
        case Stage::Attack:
            v.level += dt / std::max(1e-4f, p_.attack);
            if (v.level >= 1.0) { v.level = 1.0; v.stage = Stage::Decay; }
            break;
        case Stage::Decay:
            v.level -= dt * (1.0 - p_.sustain) / std::max(1e-4f, p_.decay);
            if (v.level <= p_.sustain) { v.level = p_.sustain; v.stage = Stage::Sustain; }
            break;
        case Stage::Sustain: v.level = p_.sustain; break;
        case Stage::Release:
            v.level -= dt * v.relFrom / std::max(1e-4f, p_.release);
            if (v.level <= 0.0) { v.level = 0.0; v.stage = Stage::Off; }
            break;
        case Stage::Off: v.level = 0.0; break;
    }
}

void SamplerEngine::updateFilter(Voice& v)
{
    const double units = double(std::clamp(p_.cutoff, 0, 99))
                       + double(p_.keytrack) * double(v.seq ? v.addPitch : v.note - p_.rootKey) * S950Filter::kUnitsPerSemitone
                       + double(p_.velToCutoff) * (double(v.vel) / 127.0 - 1.0);
    v.filter.setCutoff(S950Filter::unitsToHz(units), std::clamp(p_.resonance, 0.0f, 1.0f));
}

void SamplerEngine::doTick()
{
    const double dt = 1.0 / tickRateHz();
    for (int vi = 0; vi < 4; ++vi) {
        Voice& v = voices_[size_t(vi)];
        if (!v.active) continue;
        if (v.finished) { killVoice(vi); continue; }            // nothing left to play
        if (v.ended && !v.released) releaseVoice(v);             // one-shot grain cursor reached the end
        advanceEnv(v, dt);
        if (v.stage == Stage::Off) { killVoice(vi); continue; }
        v.env64 = int(std::lround(v.vel64 * v.level));
        applyPitch(v);
        if (!v.paired) paula_[size_t(v.chA)].writeVOL(int(std::lround(v.env64 * windowWeight(v.chA))));
        updateFilter(v);
    }
}

double SamplerEngine::windowWeight(int ch) const
{
    const bool old = paula_[size_t(ch)].blockPending();
    const Win& w = old ? ctl_[size_t(ch)].prevWin : ctl_[size_t(ch)].cur;
    const double p = old ? 1.0 : std::clamp(paula_[size_t(ch)].blockProgress(), 0.0, 1.0);
    switch (w.mode) {
        case WinMode::Full: {
            double g = 1.0;
            if (w.fin > 0.0 && p < w.fin) g = p / w.fin;
            if (w.fout > 0.0 && p > 1.0 - w.fout) g = std::min(g, (1.0 - p) / w.fout);
            return std::clamp(g, 0.0, 1.0);
        }
        case WinMode::Silent:  return 0.0;
        // linear: the Copper list steps AUDxVOL by whole units every line
        case WinMode::Tri:     return p < 0.5 ? 2.0 * p : 2.0 - 2.0 * p;
        case WinMode::TriHalf: return 1.0 - p;
        case WinMode::RampUp:
        case WinMode::RampDown: {
            const double t = w.p0 >= 1.0 ? 1.0 : std::clamp((p - w.p0) / (1.0 - w.p0), 0.0, 1.0);
            return w.mode == WinMode::RampUp ? w.from + (1.0 - w.from) * t : w.from * (1.0 - t);
        }
    }
    return 1.0;
}

void SamplerEngine::doScanline()
{
    // Copper-style volume writes once per video line (paired channels only)
    for (auto& v : voices_) {
        if (!v.active) continue;
        if (v.paired) {
            for (int ch : { v.chA, v.chB })
                paula_[size_t(ch)].writeVOL(int(std::lround(v.env64 * windowWeight(ch))));
        } else if (v.stretch && v.smode == StretchMode::Hard) {
            paula_[size_t(v.chA)].writeVOL(int(std::lround(v.env64 * windowWeight(v.chA))));
        }
    }
}

bool SamplerEngine::scanlineVoices() const
{
    for (const auto& v : voices_)
        if (v.active && (v.paired || (v.stretch && v.smode == StretchMode::Hard))) return true;
    return false;
}

// ------------------------------------------------------------------ voices

int SamplerEngine::activeVoices() const
{
    int n = 0;
    for (auto& v : voices_) n += v.active ? 1 : 0;
    return n;
}

void SamplerEngine::killVoice(int vi)
{
    Voice& v = voices_[size_t(vi)];
    for (int ch : { v.chA, v.chB }) {
        if (ch < 0) continue;
        paula_[size_t(ch)].writeVOL(0);
        paula_[size_t(ch)].dmaOff();
        ctl_[size_t(ch)] = ChanCtl{};
    }
    v.active = false;
}

void SamplerEngine::killAll()
{
    for (int i = 0; i < 4; ++i) if (voices_[size_t(i)].active) killVoice(i);
}

void SamplerEngine::releaseVoice(Voice& v)
{
    v.released = true; v.held = false;
    v.relFrom = v.level; v.stage = Stage::Release;
}

void SamplerEngine::allNotesOff()
{
    for (auto& v : voices_) if (v.active && !v.released) releaseVoice(v);
}

int SamplerEngine::allocate()
{
    const bool smooth = p_.stretchMode == StretchMode::Smooth;
    const int slots = smooth ? std::min(2, p_.maxVoices) : std::clamp(p_.maxVoices, 1, 4);
    auto slotVoice = [&](int k) { return smooth ? k : kHardOrder[k]; };
    int pick = -1;
    for (int k = 0; k < slots && pick < 0; ++k) { const int vi = slotVoice((rr_ + k) % slots); if (!voices_[size_t(vi)].active) pick = vi; }
    for (int k = 0; k < slots && pick < 0; ++k) { const int vi = slotVoice((rr_ + k) % slots); if (voices_[size_t(vi)].finished || voices_[size_t(vi)].released) pick = vi; }
    if (pick < 0) {
        uint64_t oldest = UINT64_MAX;
        for (int k = 0; k < slots; ++k) { const int vi = slotVoice(k); if (voices_[size_t(vi)].age < oldest) { oldest = voices_[size_t(vi)].age; pick = vi; } }
    }
    for (int k = 0; k < slots; ++k) if (slotVoice(k) == pick) rr_ = (k + 1) % slots;
    if (voices_[size_t(pick)].active) killVoice(pick);
    Voice& v = voices_[size_t(pick)];
    v.paired = smooth;
    if (smooth) { v.chA = kPairs[pick][0]; v.chB = kPairs[pick][1]; }
    else        { v.chA = pick; v.chB = -1; }
    return pick;
}

void SamplerEngine::setStretch(Voice& v, bool on)
{
    if (on == v.stretch) return;
    v.stretch = on;
    if (v.finished) return;
    PaulaChannel& A = paula_[size_t(v.chA)];
    if (on) {
        const Region r = regionOf(v);
        v.srcPos = (A.busy() && !ctl_[size_t(v.chA)].curNull) ? std::max(2.0, A.playingByte())
                 : double(v.rev ? r.end : r.first) * 2.0;
        v.dir = 1;
        if (revOk_ && v.srcPos >= double(revBase_) * 2.0) {      // was playing backwards (reversed copy)
            v.srcPos = double(sampleWords_) * 2.0 - 1.0 - (v.srcPos - double(revBase_) * 2.0);
            v.dir = -1;
        }
        startVoice(v);
        return;
    }
    if (v.smode == StretchMode::Grain) {
        // back to plain playback from the cursor
        applyPitch(v);                                // SKIP goes back to the channel
        const uint32_t w = uint32_t(v.srcPos * 0.5);
        startChannel(v.chA, normalBlock(v, v.rev ? revWord(w) : w, v.rev), WinMode::Full);
        return;
    }
    // off: continue contiguously from the end of the segment now playing
    if (!v.paired) {
        ctl_[size_t(v.chA)].cur.fout = 0.0;          // plain playback continues: no fade at the end
        if (!ctl_[size_t(v.chA)].curNull) latch(v.chA, normalBlock(v, A.blockEnd(), inRevCopy(A.blockEnd() - 1)), WinMode::Full);
        return;
    }
    const bool bLive = paula_[size_t(v.chB)].busy() && !ctl_[size_t(v.chB)].curNull;
    const double wA = ctl_[size_t(v.chA)].curNull ? 0.0 : windowWeight(v.chA);
    const double wB = bLive ? windowWeight(v.chB) : 0.0;
    const int S = (wA >= wB) ? v.chA : v.chB, O = (S == v.chA) ? v.chB : v.chA;
    ctl_[size_t(S)].cur = Win{ WinMode::RampUp, std::max(wA, wB), std::clamp(paula_[size_t(S)].blockProgress(), 0.0, 1.0) };
    latch(S, normalBlock(v, paula_[size_t(S)].blockEnd(), inRevCopy(paula_[size_t(S)].blockEnd() - 1)), WinMode::Full);
    ctl_[size_t(O)].cur = Win{ WinMode::RampDown, std::min(wA, wB), std::clamp(paula_[size_t(O)].blockProgress(), 0.0, 1.0) };
    latch(O, Block{}, WinMode::Silent);
    v.chA = S; v.chB = O;
}

void SamplerEngine::startVoice(Voice& v)
{
    // start the channel(s) from v.srcPos: plain playback, or the first stretch blocks
    applyPitch(v);
    const int G = int(grainWords(v));
    if (!v.stretch) {
        const uint32_t w = uint32_t(v.srcPos * 0.5);
        startChannel(v.chA, normalBlock(v, v.rev ? revWord(w) : w, v.rev), WinMode::Full);
        if (v.chB >= 0) { paula_[size_t(v.chB)].dmaOff(); ctl_[size_t(v.chB)].cur = Win{ WinMode::Silent }; ctl_[size_t(v.chB)].pending = Win{ WinMode::Silent }; }
    } else if (v.smode == StretchMode::Grain) {
        startGrains(v);
    } else if (!v.paired) {
        startChannel(v.chA, stretchBlock(v, v.srcPos, uint32_t(G), v.dir), WinMode::Full);
    } else {
        startChannel(v.chA, stretchBlock(v, v.srcPos, uint32_t(std::max(1, G / 2)), v.dir), WinMode::TriHalf);
        startChannel(v.chB, stretchBlock(v, v.srcPos, uint32_t(G), v.dir), WinMode::Tri);
    }
}

void SamplerEngine::noteOn(int note, int velocity, const NoteOptions& opt)
{
    if (!sample_ || !prepared_) return;
    if (velocity <= 0) { noteOff(note); return; }

    Region slice;
    int sliceIdx = -1;
    const bool seq = opt.chop >= 0;
    const bool trigger = seq || p_.playMode == PlayMode::Trigger;
    if (trigger) {
        const auto sl = slices_;
        const int idx = seq ? opt.chop : note - p_.rootKey;
        if (!sl || sl->empty() || idx < 0 || idx >= int(sl->size())) return;
        slice.start = std::min((*sl)[size_t(idx)], sampleWords_ - 1);
        slice.end = (idx + 1 < int(sl->size())) ? std::min((*sl)[size_t(idx) + 1], sampleWords_) : sampleWords_;
        if (const auto se = sliceEnds_; se && idx < int(se->size()) && (*se)[size_t(idx)] > slice.start)
            slice.end = std::min((*se)[size_t(idx)], sampleWords_);     // the chop's own end
        if (slice.end <= slice.start) slice.end = slice.start + 1;
        slice.loop = false;
        slice.loopStart = slice.first = slice.start;
        sliceIdx = idx;
    }

    // HOLD: the same key again starts the note over instead of piling up voices
    if (!seq)
        for (auto& h : voices_)
            if (h.active && h.held && !h.released && !h.seq && h.note == note) releaseVoice(h);

    const int vi = allocate();
    Voice& v = voices_[size_t(vi)];
    v.active = true; v.released = false; v.held = false; v.finished = false; v.ended = false;
    v.trigger = trigger; v.slice = slice; v.sliceIdx = sliceIdx;
    v.note = note; v.vel = velocity; v.age = ++ageCounter_;
    v.seq = seq; v.addPitch = std::clamp(opt.pitch, -48, 48); v.forceStretch = opt.stretch;
    v.forceSpeed = opt.speed >= 0.0f ? std::min(opt.speed, 1.0f) : -1.0f;
    v.rng = 0x9E3779B9u ^ uint32_t(v.age * 2654435761u);
    const SliceSettings st = settingsFor(v);
    v.pitch = std::clamp(st.pitch + v.addPitch, -48, 48); v.grainMs = st.grainMs;
    v.speed = v.forceSpeed >= 0.0f ? v.forceSpeed : st.speed;
    v.rev = (opt.reverse >= 0 ? opt.reverse != 0 : st.reverse) && revOk_;
    v.dir = v.rev ? -1 : 1;
    const double vs = std::clamp(p_.velocitySens, 0.0f, 1.0f);
    v.vel64 = int(std::lround(64.0 * (1.0 - vs + vs * velocity / 127.0)));
    // amplitude envelope: stepped at tick rate; an attack shorter than a tick starts at full level
    if (p_.attack < 1.0 / tickRateHz()) { v.level = 1.0; v.stage = Stage::Decay; }
    else { v.level = 0.0; v.stage = Stage::Attack; }
    v.env64 = int(std::lround(v.vel64 * v.level));
    v.filter.reset();
    updateFilter(v);

    for (int ch : { v.chA, v.chB }) {
        if (ch < 0) continue;
        ctl_[size_t(ch)] = ChanCtl{};
        ctl_[size_t(ch)].voice = vi;
    }
    paula_[size_t(v.chA)].writeVOL(v.env64);
    if (v.chB >= 0) paula_[size_t(v.chB)].writeVOL(0);

    v.stretch = v.forceStretch >= 0 ? v.forceStretch != 0 : st.stretch;
    v.smode = p_.stretchMode;
    const Region r = regionOf(v);
    v.srcPos = double(v.rev ? r.end : r.first) * 2.0;   // reverse starts at the end
    startVoice(v);
}

void SamplerEngine::noteOff(int note)
{
    if (p_.oneShot) return;                       // one shot: plays to the end
    for (auto& v : voices_) {
        if (!v.active || v.released || v.note != note) continue;
        if (pedal_ || (hold_ && !v.seq)) { v.held = true; continue; }
        releaseVoice(v);
    }
}

void SamplerEngine::sustainPedal(bool down)
{
    pedal_ = down;
    if (down || hold_) return;
    for (auto& v : voices_)
        if (v.active && v.held && !v.released) releaseVoice(v);
}

void SamplerEngine::setHold(bool on)
{
    if (on == hold_) return;
    hold_ = on;
    if (on || pedal_) return;
    for (auto& v : voices_)
        if (v.active && v.held && !v.released) releaseVoice(v);
}

// ------------------------------------------------------------------ render

void SamplerEngine::render(float* outL, float* outR, int n)
{
    const float req = cursorReq_.exchange(-1.0f);
    if (req >= 0.0f && sample_) {
        for (auto& v : voices_) {
            if (!v.active || !v.stretch) continue;
            const Region r = regionOf(v);
            v.srcPos = std::clamp(double(req) * double(sampleWords_) * 2.0, double(r.start) * 2.0, double(r.end) * 2.0 - 2.0);
        }
    }

    int pos = 0;
    while (pos < n) {
        int seg = std::min(n - pos, kSeg);
        seg = std::min(seg, std::max(1, int(std::ceil(samplesPerTick_ - tickAcc_ - 1e-9))));
        const bool paired = scanlineVoices();      // Copper volume writes once per line
        if (paired) seg = std::min(seg, std::max(1, int(std::ceil(samplesPerScan_ - scanAcc_ - 1e-9))));

        segT0_ = absTime_;
        for (int c = 0; c < 4; ++c) paula_[size_t(c)].renderBlock(chBuf_[c], seg);
        absTime_ += seg;

        float* L = outL + pos;
        float* R = outR + pos;
        std::fill(L, L + seg, 0.0f);
        std::fill(R, R + seg, 0.0f);
        bool used[4] = { false, false, false, false };
        for (auto& v : voices_) {
            if (!v.active) continue;
            float* a = chBuf_[v.chA];
            used[v.chA] = true;
            if (v.paired && v.chB >= 0) {
                const float* b = chBuf_[v.chB];
                for (int i = 0; i < seg; ++i) a[i] += b[i];
                used[v.chB] = true;
            }
            v.filter.processBlock(a, seg);
            for (int i = 0; i < seg; ++i) L[i] += a[i];          // mono: all four channels summed
            if (v.stretch) advanceCursor(v, srcIncrement(v) * seg);
        }
        for (int c = 0; c < 4; ++c) {
            if (used[c]) continue;
            for (int i = 0; i < seg; ++i) L[i] += chBuf_[c][i];
        }

        tickAcc_ += seg;
        if (tickAcc_ >= samplesPerTick_ - 1e-9) { tickAcc_ -= samplesPerTick_; doTick(); }
        if (paired) {
            scanAcc_ += seg;
            while (scanAcc_ >= samplesPerScan_ - 1e-9) { scanAcc_ -= samplesPerScan_; doScanline(); }
        }
        pos += seg;
    }
    // mono like the Amiga RF / composite output: (left + right) / 2
    for (int i = 0; i < n; ++i) outL[i] *= 0.5f;
    std::memcpy(outR, outL, sizeof(float) * size_t(n));
    output_.processBlock(outL, outR, n);
    if (gain_ != 1.0f)
        for (int i = 0; i < n; ++i) { outL[i] *= gain_; outR[i] *= gain_; }
    updateVis();
}

void SamplerEngine::updateVis()
{
    const float inv = 1.0f / float(std::max<uint32_t>(2, sampleWords_) * 2);
    const double revByte = double(revBase_) * 2.0, nBytes = double(sampleWords_) * 2.0;
    auto fwd = [&](double b) { return (revOk_ && b >= revByte) ? nBytes - 1.0 - (b - revByte) : b; };
    for (int c = 0; c < 4; ++c) {
        auto& o = vis_.ch[c];
        const int vi = ctl_[size_t(c)].voice;
        o.voice.store(vi, std::memory_order_relaxed);
        const auto& P = paula_[size_t(c)];
        o.period.store(vi >= 0 && P.busy() ? P.period() : 0, std::memory_order_relaxed);
        o.volume.store(vi >= 0 && P.busy() ? P.volume() : 0, std::memory_order_relaxed);
        const bool grain = vi >= 0 && voices_[size_t(vi)].stretch && voices_[size_t(vi)].smode == StretchMode::Grain;
        if (vi < 0 || !P.busy() || grain || ctl_[size_t(c)].curNull) {
            o.play.store(-1.0f, std::memory_order_relaxed);
            o.segStart.store(-1.0f, std::memory_order_relaxed);
            o.segEnd.store(-1.0f, std::memory_order_relaxed);
            continue;
        }
        const Voice& v = voices_[size_t(vi)];
        o.play.store(float(fwd(double(P.playingByte()))) * inv, std::memory_order_relaxed);
        if (v.stretch) {
            const double a = fwd(double(P.blockStart()) * 2.0), b = fwd(double(P.blockEnd()) * 2.0);
            o.segStart.store(float(std::min(a, b)) * inv, std::memory_order_relaxed);
            o.segEnd.store(float(std::max(a, b)) * inv, std::memory_order_relaxed);
        } else {
            o.segStart.store(-1.0f, std::memory_order_relaxed);
            o.segEnd.store(-1.0f, std::memory_order_relaxed);
        }
        o.weight.store(v.paired ? float(windowWeight(c)) : 1.0f, std::memory_order_relaxed);
    }
    for (int vi = 0; vi < 4; ++vi) {
        const Voice& v = voices_[size_t(vi)];
        auto& o = vis_.vo[vi];
        o.active.store(v.active ? 1 : 0, std::memory_order_relaxed);
        o.cursor.store(v.active && v.stretch ? float(v.srcPos) * inv : -1.0f, std::memory_order_relaxed);
        int ng = 0;
        if (v.active && v.stretch && v.smode == StretchMode::Grain) {
            for (const auto& g : v.grains) {
                if (!g.active) continue;
                const double a = fwd(double(g.pos)), b = fwd(double(g.pos + g.len));
                o.gStart[ng].store(float(std::min(a, b)) * inv, std::memory_order_relaxed);
                o.gEnd[ng].store(float(std::max(a, b)) * inv, std::memory_order_relaxed);
                o.gRead[ng].store(float(fwd(double(g.pos + g.age))) * inv, std::memory_order_relaxed);
                o.gAmp[ng].store(float(kHann.w[(g.age * 256) / std::max(1, g.len)]) / 64.0f, std::memory_order_relaxed);
                ++ng;
            }
        }
        o.grains.store(ng, std::memory_order_relaxed);
    }
}

} // namespace sqs
