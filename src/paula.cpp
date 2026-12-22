#include "paula.h"
#include <algorithm>
#include <cmath>

namespace sqs {

void PaulaChannel::setClock(double paulaClock, double hostRate, double lineCck)
{
    clock_ = paulaClock;
    hostRate_ = hostRate;
    lineCck_ = lineCck;
    slotHpos_ = kAudioSlotHpos[idx_ & 3];
    cckPerHost_ = clock_ / hostRate_;
    invCckPerHost_ = 1.0 / cckPerHost_;
    MinBlep::init(); // build the table before audio starts
}

void PaulaChannel::reset()
{
    dmaEnabled_ = restartPending_ = false;
    state_ = State::Idle;
    pt_ = 0; wlen_ = 1; hold_ = pbuf_ = 0; holdLo_ = pbufLo_ = 0; holdAddr_ = curWord_ = 0;
    fresh_ = fetchReload_ = pendingBlock_ = false;
    byte_ = 0; blockStart_ = 0; blockLen_ = 1; bytesInBlock_ = 0; starved_ = 0;
    fetchSkip_ = holdSkip_ = curSkip_ = 0;
    tSample_ = tFetch_ = tPwm_ = kNever;
    pwmRef_ = now_; pwmFrameEnd_ = now_ + 64.0; pwmOn_ = false;
    raw_ = rawLo_ = 0; vol_ = 0; level_ = 0.0f;
    blep_.reset();
}

void PaulaChannel::writeVOL(int vol)
{
    vol &= 127;
    if (vol > kMaxVolume) vol = kMaxVolume;
    if (vol == vol_) return;
    vol_ = vol;
    // the comparator sees the new value at once. The CPU writes between host samples, at
    // now_ (the sample last output): one whole host sample before the next one. (With 0.0
    // here every write moved a PWM edge by up to one host sample: a pulse of up to 20 us at
    // full sample level, a click, whenever a write landed next to an edge.)
    schedulePwm(now_, 1.0);
}

void PaulaChannel::schedulePwm(double t, double frac)
{
    if (vol_ <= 0)        { pwmOn_ = false; tPwm_ = kNever; }
    else if (vol_ >= 64)  { pwmOn_ = true;  tPwm_ = kNever; }
    else {
        const double frame = pwmRef_ + std::floor((t - pwmRef_) * (1.0 / 64.0)) * 64.0;
        pwmFrameEnd_ = frame + 64.0;
        const double pos = t - frame;
        pwmOn_ = pos < double(vol_);
        tPwm_ = pwmOn_ ? frame + double(vol_) : pwmFrameEnd_;
    }
    updateLevel(frac);
}

void PaulaChannel::onPwm(double t, double frac)
{
    if (t >= pwmFrameEnd_ - 1e-9) {          // new 64-CCK frame: counter back to 0
        pwmFrameEnd_ = t + 64.0;
        pwmOn_ = true;                        // vol is 1..63 here
        tPwm_ = t + double(vol_);
    } else {                                  // counter reached AUDxVOL
        pwmOn_ = false;
        tPwm_ = pwmFrameEnd_;
    }
    updateLevel(frac);
}

void PaulaChannel::dmaOn()
{
    if (dmaEnabled_ && state_ != State::Idle && !restartPending_) {
        // already running: a replayer would switch DMA off, wait, and on again
        dmaOff();
    }
    dmaEnabled_ = true;
    if (state_ == State::Idle) startDma(now_);
    else restartPending_ = true;   // starts as soon as the current word is done
}

void PaulaChannel::dmaOff()
{
    dmaEnabled_ = false;
    restartPending_ = false;
    tFetch_ = kNever;                       // no more DMA slots for this channel
    if (state_ == State::First || state_ == State::Second) { state_ = State::Idle; tSample_ = kNever; }
}

void PaulaChannel::startDma(double t)
{
    state_ = State::First;
    wlen_ = regLEN_;
    blockStart_ = regLC_;
    blockLen_ = regLEN_;
    bytesInBlock_ = 2;          // word 0 is fetched but never played
    fresh_ = false;
    pendingBlock_ = false;
    tFetch_ = kNever;
    fetchReload_ = true;
    fetchSkip_ = skip_;
    tFetch_ = slotHpos_ + std::ceil((t - slotHpos_) / lineCck_ + 1e-9) * lineCck_ + 1.0;
}

void PaulaChannel::request(double t)
{
    if (tFetch_ != kNever) return;          // a request is already pending
    fetchSkip_ = skip_;                     // SKIP as it is when the word is asked for
    fetchReload_ = (wlen_ <= (1u << fetchSkip_));   // LEN ran out: next fetch reloads LC
    // next DMA slot of this channel strictly after t, data usable 1 CCK later
    tFetch_ = slotHpos_ + std::ceil((t - slotHpos_) / lineCck_ + 1e-9) * lineCck_ + 1.0;
}

void PaulaChannel::onFetch(double t, double frac)
{
    tFetch_ = kNever;
    if (!dmaEnabled_) return;
    const bool reload = fetchReload_;
    if (reload) pt_ = regLC_;
    const uint16_t data = readWord(pt_);
    const uint8_t dataLo = readLow(pt_);
    const uint32_t addr = pt_;
    const uint32_t step = 1u << fetchSkip_;
    pt_ += step;

    switch (state_) {
        case State::First:
            wlen_ = wlen_ > step ? wlen_ - step : 1;
            hold_ = data; holdLo_ = dataLo; holdAddr_ = addr; holdSkip_ = fetchSkip_;
            state_ = State::Second;
            if (irq_) irq_(irqCtx_, idx_);
            request(t);
            break;
        case State::Second:
            if (reload) { blockStart_ = regLC_; }
            hold_ = data; holdLo_ = dataLo; holdAddr_ = addr; holdSkip_ = fetchSkip_;
            pbuf_ = data; pbufLo_ = dataLo; curWord_ = addr; curSkip_ = holdSkip_;   // the first word is gone
            state_ = State::Out;
            byte_ = 0;
            pwmRef_ = t;                             // volume counter restarts
            raw_ = int8_t(pbuf_ >> 8); rawLo_ = pbufLo_ >> 4;
            ++bytesInBlock_;
            schedulePwm(t, frac);
            tSample_ = t + double(period_);
            request(t);
            break;
        case State::Out:
            if (reload) {
                wlen_ = regLEN_;
                blockStart_ = regLC_;
                blockLen_ = regLEN_;
                pendingBlock_ = true;
                if (irq_) irq_(irqCtx_, idx_);
            } else if (step == 1) {
                wlen_ = (wlen_ - 1) & 0xFFFFu;
                if (wlen_ == 0) wlen_ = 65536;
            } else {
                wlen_ = wlen_ > step ? wlen_ - step : 1;
            }
            hold_ = data; holdLo_ = dataLo; holdAddr_ = addr; holdSkip_ = fetchSkip_;
            fresh_ = true;
            break;
        case State::Idle:
            break;
    }
}

void PaulaChannel::onSampleEnd(double t, double frac)
{
    if (byte_ == 0) {                            // high byte done -> low byte
        byte_ = 1;
        raw_ = int8_t(pbuf_ & 0xFF); rawLo_ = pbufLo_ & 15;
        ++bytesInBlock_;
        updateLevel(frac);
        tSample_ = t + double(period_);          // period read at every sample start
        return;
    }
    // low byte done
    if (!dmaEnabled_) {                          // DMA switched off: idle, DAC holds
        state_ = State::Idle;
        tSample_ = kNever;
        tFetch_ = kNever;
        return;
    }
    if (restartPending_) {
        restartPending_ = false;
        state_ = State::Idle;
        tSample_ = kNever;
        startDma(t);
        return;
    }
    if (fresh_) {
        fresh_ = false;
        pbuf_ = hold_; pbufLo_ = holdLo_; curWord_ = holdAddr_; curSkip_ = holdSkip_;
        if (pendingBlock_) { pendingBlock_ = false; bytesInBlock_ = 0; }
        request(t);
    } else {
        ++starved_;                              // DMA too slow: same word again
    }
    byte_ = 0;
    raw_ = int8_t(pbuf_ >> 8); rawLo_ = pbufLo_ >> 4;
    ++bytesInBlock_;
    updateLevel(frac);
    tSample_ = t + double(period_);
}

void PaulaChannel::renderBlock(float* out, int n)
{
    for (int j = 0; j < n; ++j) {
        renderIdx_ = j;
        now_ += cckPerHost_;
        for (;;) {
            double t = tSample_;
            int ev = 0;
            if (tFetch_ <= t) { t = tFetch_; ev = 1; }
            if (tPwm_ < t)    { t = tPwm_;   ev = 2; }
            if (t > now_) break;
            const double frac = (now_ - t) * invCckPerHost_;
            if (ev == 0) onSampleEnd(t, frac);
            else if (ev == 1) onFetch(t, frac);
            else onPwm(t, frac);
        }
        out[j] = level_ + blep_.next();
    }
    // keep the time base small (the line phase is preserved)
    if (now_ > 1.0e9) {
        const double shift = std::floor(now_ / (lineCck_ * 64.0)) * lineCck_ * 64.0;
        now_ -= shift;
        if (tSample_ != kNever) tSample_ -= shift;
        if (tFetch_ != kNever) tFetch_ -= shift;
        if (tPwm_ != kNever) tPwm_ -= shift;
        pwmRef_ -= shift; pwmFrameEnd_ -= shift;
    }
}

double PaulaChannel::blockProgress() const
{
    const double total = 2.0 * double(fetches(blockLen_, skip_));
    if (total <= 0.0) return 0.0;
    double inSample = 0.0;
    if (state_ == State::Out && tSample_ != kNever)
        inSample = 1.0 - std::clamp((tSample_ - now_) / double(period_), 0.0, 1.0);
    return (double(bytesInBlock_) - 1.0 + inSample) / total;
}

// ---------------------------------------------------------------------------

void AmigaOutputStage::OnePole::setup(double fs, double fc)
{
    // impulse-invariant RC section (exact time constant of the analogue RC)
    const double b = std::exp(-2.0 * M_PI * fc / fs);
    b1 = float(b);
    a0 = float(1.0 - b);
}

void AmigaOutputStage::Biquad::setupLowpass(double fs, double fc, double q)
{
    // bilinear transform, pre-warped at fc (exact cutoff and Q)
    const double k = std::tan(M_PI * fc / fs);
    const double norm = 1.0 / (1.0 + k / q + k * k);
    b0 = k * k * norm;
    b1 = 2.0 * b0;
    b2 = b0;
    a1 = 2.0 * (k * k - 1.0) * norm;
    a2 = (1.0 - k / q + k * k) * norm;
}

void AmigaOutputStage::prepare(double fs, AmigaModel model)
{
    double R, C;
    if (model == AmigaModel::A500) {
        R = 360.0; C = 1e-7;                       // 4420.97 Hz
        lp_.setup(fs, 1.0 / (2.0 * M_PI * R * C));
        useLP_ = true;
        R = 1390.0; C = 2.233e-5;                  // 5.13 Hz
        hp_.setup(fs, 1.0 / (2.0 * M_PI * R * C));
    } else {
        R = 680.0; C = 6.8e-9;                     // 34.4 kHz: only representable at high host rates
        const double fc = 1.0 / (2.0 * M_PI * R * C);
        useLP_ = fc < 0.45 * fs;
        if (useLP_) lp_.setup(fs, fc);
        R = 1360.0; C = 2.2e-5;                    // 5.32 Hz
        hp_.setup(fs, 1.0 / (2.0 * M_PI * R * C));
    }
    const double R1 = 10000.0, R2 = 10000.0, C1 = 6.8e-9, C2 = 3.9e-9;
    const double fc = 1.0 / (2.0 * M_PI * std::sqrt(R1 * R2 * C1 * C2));   // 3090.53 Hz
    const double q  = std::sqrt(R1 * R2 * C1 * C2) / (C2 * (R1 + R2));      // 0.6602
    ledFilter_.setupLowpass(fs, std::min(fc, 0.45 * fs), q);
}

void AmigaOutputStage::reset()
{
    lp_.zl = lp_.zr = hp_.zl = hp_.zr = 0.0f;
    ledFilter_.s1[0] = ledFilter_.s1[1] = ledFilter_.s2[0] = ledFilter_.s2[1] = 0.0;
}

void AmigaOutputStage::processBlock(float* L, float* R, int n)
{
    for (int i = 0; i < n; ++i) {
        float l = L[i], r = R[i];
        if (useLP_) {
            lp_.zl = l * lp_.a0 + lp_.zl * lp_.b1; l = lp_.zl;
            lp_.zr = r * lp_.a0 + lp_.zr * lp_.b1; r = lp_.zr;
        }
        // The LED stage always runs (its capacitors keep charging); the JFET only
        // selects whether its output is used, so switching is instantaneous.
        const float fl = float(ledFilter_.run(0, l));
        const float fr = float(ledFilter_.run(1, r));
        if (led_) { l = fl; r = fr; }
        hp_.zl = l * hp_.a0 + hp_.zl * hp_.b1; l = l - hp_.zl;
        hp_.zr = r * hp_.a0 + hp_.zr * hp_.b1; r = r - hp_.zr;
        L[i] = l; R[i] = r;
    }
}

} // namespace sqs
