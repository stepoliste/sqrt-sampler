#include "PluginProcessor.h"
#include "PluginEditor.h"
#include <algorithm>
#include <cmath>
#include <set>
#if SQS_INIT_WAV
 #include <BinaryData.h>
#endif

namespace
{
using APF = juce::AudioParameterFloat;
using APC = juce::AudioParameterChoice;
using APB = juce::AudioParameterBool;
using API = juce::AudioParameterInt;

juce::NormalisableRange<float> secs (float maxS)
{
    juce::NormalisableRange<float> r (0.0f, maxS);
    r.setSkewForCentre (juce::jmax (0.05f, maxS / 20.0f));
    return r;
}

// value text for the GUI boxes and the host: fixed decimals, optional suffix
juce::AudioParameterFloatAttributes fmt (int decimals, const char* suffix = "")
{
    const juce::String sfx (suffix);
    return juce::AudioParameterFloatAttributes()
        .withStringFromValueFunction ([decimals, sfx] (float v, int) { return juce::String (v, decimals) + sfx; })
        .withValueFromStringFunction ([] (const juce::String& t) { return t.retainCharacters ("-0123456789.").getFloatValue(); });
}

juce::AudioParameterIntAttributes noteName()
{
    return juce::AudioParameterIntAttributes()
        .withStringFromValueFunction ([] (int n, int) { return juce::MidiMessage::getMidiNoteName (n, true, true, 3); })
        .withValueFromStringFunction ([] (const juce::String& t)
        {
            for (int n = 0; n < 128; ++n)
                if (juce::MidiMessage::getMidiNoteName (n, true, true, 3).equalsIgnoreCase (t.trim())) return n;
            return t.getIntValue();
        });
}

float getF (const juce::AudioProcessorValueTreeState& s, const char* id) { return s.getRawParameterValue (id)->load(); }
int   getI (const juce::AudioProcessorValueTreeState& s, const char* id) { return (int) std::lround (s.getRawParameterValue (id)->load()); }
bool  getB (const juce::AudioProcessorValueTreeState& s, const char* id) { return s.getRawParameterValue (id)->load() > 0.5f; }

// sampling rates = ProTracker notes (index into the period table, finetune 0)
const int kRateNotes[] = { 0, 5, 9, 12, 16, 19, 21, 24, 28, 31, 33, 35 };
constexpr int kNumRates = (int) (sizeof (kRateNotes) / sizeof (kRateNotes[0]));
const int kSliceCounts[] = { 8, 16, 32 };
constexpr int kEditSteps = 10000;           // the "edits" parameter counts 0 .. 9999 and wraps
constexpr uint32_t kMinChopWords = 8;       // shortest chop an END can make (16 bytes)
constexpr int kSeqNote = 1000;              // note number of the sequencer's notes (not a MIDI key)
const double kGenRateBeats[] = { 0.5, 0.25, 0.125 };   // 1/8, 1/16, 1/32
const int kGenSteps[] = { 8, 16, 32, 64 };

juce::StringArray rateNames()
{
    // shown in a number box like BITS and ROOT: just the rate in Hz (ProTracker note in the tooltip)
    juce::StringArray a;
    for (int n : kRateNotes)
        a.add (juce::String (juce::roundToInt (sqs::kPaulaClockPAL / sqs::kPTPeriods[8][n])));
    return a;
}

juce::AudioParameterIntAttributes semitones()
{
    return juce::AudioParameterIntAttributes()
        .withStringFromValueFunction ([] (int v, int) { return v > 0 ? "+" + juce::String (v) : juce::String (v); })
        .withValueFromStringFunction ([] (const juce::String& t) { return t.retainCharacters ("-0123456789").getIntValue(); });
}
} // namespace

juce::AudioProcessorValueTreeState::ParameterLayout SqrtSamplerProcessor::createLayout()
{
    juce::AudioProcessorValueTreeState::ParameterLayout l;
    auto grp = [] (const char* id, const char* name) { return std::make_unique<juce::AudioProcessorParameterGroup> (id, name, " | "); };

    auto machine = grp ("machine", "Amiga");
    machine->addChild (std::make_unique<APC> (juce::ParameterID { "model", 1 }, "Model", juce::StringArray { "A500", "A1200" }, 1));
    machine->addChild (std::make_unique<APB> (juce::ParameterID { "led", 1 }, "LED filter", false));
    machine->addChild (std::make_unique<API> (juce::ParameterID { "voices", 3 }, "Voices", 1, 4, 1));
    machine->addChild (std::make_unique<APF> (juce::ParameterID { "gain", 1 }, "Output gain (dB)", juce::NormalisableRange<float> (-24.0f, 12.0f, 0.1f), 0.0f, fmt (1)));
    l.add (std::move (machine));

    auto smp = grp ("sample", "Sample");
    smp->addChild (std::make_unique<APC> (juce::ParameterID { "srate", 2 }, "Sampling rate", rateNames(), 9));
    smp->addChild (std::make_unique<APC> (juce::ParameterID { "quality", 1 }, "Input filter", juce::StringArray { "Clean", "Raw (no filter)" }, 0));
    smp->addChild (std::make_unique<APC> (juce::ParameterID { "format", 9 }, "Format", juce::StringArray { "Paula 8-bit", "S950 12-bit" }, 0));
    smp->addChild (std::make_unique<API> (juce::ParameterID { "root", 1 }, "Root key", 0, 127, 60, noteName()));
    smp->addChild (std::make_unique<APC> (juce::ParameterID { "playmode", 1 }, "Play mode", juce::StringArray { "Normal", "Chop" }, 0));
    smp->addChild (std::make_unique<APB> (juce::ParameterID { "hold", 8 }, "Hold", false));
    smp->addChild (std::make_unique<APF> (juce::ParameterID { "start", 1 }, "Start", juce::NormalisableRange<float> (0.0f, 1.0f), 0.0f, fmt (3)));
    smp->addChild (std::make_unique<APB> (juce::ParameterID { "loop", 1 }, "Loop", true));
    smp->addChild (std::make_unique<APB> (juce::ParameterID { "pingpong", 3 }, "Ping-pong loop", false));
    smp->addChild (std::make_unique<APB> (juce::ParameterID { "reverse", 5 }, "Reverse", false));
    smp->addChild (std::make_unique<APF> (juce::ParameterID { "loopstart", 1 }, "Loop start", juce::NormalisableRange<float> (0.0f, 1.0f), 0.0f, fmt (3)));
    smp->addChild (std::make_unique<APF> (juce::ParameterID { "loopend", 1 }, "End", juce::NormalisableRange<float> (0.0f, 1.0f), 1.0f, fmt (3)));
    l.add (std::move (smp));

    auto sl = grp ("slices", "Chops");
    sl->addChild (std::make_unique<APC> (juce::ParameterID { "affect", 5 }, "Affect", juce::StringArray { "Group", "Single" }, 0));
    sl->addChild (std::make_unique<APC> (juce::ParameterID { "slicemode", 1 }, "Chop mode", juce::StringArray { "Auto", "Regular", "Manual" }, 1));
    sl->addChild (std::make_unique<APC> (juce::ParameterID { "slices", 1 }, "Regular steps", juce::StringArray { "8", "16", "32" }, 0));
    sl->addChild (std::make_unique<APF> (juce::ParameterID { "thresh", 1 }, "Auto threshold (dB)", juce::NormalisableRange<float> (-60.0f, 0.0f, 0.5f), -30.0f, fmt (1)));
    sl->addChild (std::make_unique<APF> (juce::ParameterID { "sens", 1 }, "Auto sensitivity", juce::NormalisableRange<float> (0.0f, 1.0f), 0.5f, fmt (2)));
    l.add (std::move (sl));

    auto pitch = grp ("pitch", "Pitch (ProTracker)");
    pitch->addChild (std::make_unique<API> (juce::ParameterID { "finetune", 1 }, "Finetune", -8, 7, 0));
    pitch->addChild (std::make_unique<API> (juce::ParameterID { "pitch", 5 }, "Pitch (semitones)", -24, 24, 0, semitones()));
    l.add (std::move (pitch));

    auto amp = grp ("amp", "Volume envelope (0..64, per tick)");
    amp->addChild (std::make_unique<APC> (juce::ParameterID { "notemode", 3 }, "Note length", juce::StringArray { "Gate", "One shot" }, 0));
    amp->addChild (std::make_unique<APF> (juce::ParameterID { "attack", 1 }, "Attack (s)", secs (10.0f), 0.0f, fmt (2)));
    amp->addChild (std::make_unique<APF> (juce::ParameterID { "decay", 1 }, "Decay (s)", secs (10.0f), 0.5f, fmt (2)));
    amp->addChild (std::make_unique<APF> (juce::ParameterID { "sustain", 1 }, "Sustain", juce::NormalisableRange<float> (0.0f, 1.0f), 1.0f, fmt (2)));
    amp->addChild (std::make_unique<APF> (juce::ParameterID { "release", 1 }, "Release (s)", secs (10.0f), 0.3f, fmt (2)));
    amp->addChild (std::make_unique<APF> (juce::ParameterID { "velsens", 1 }, "Velocity", juce::NormalisableRange<float> (0.0f, 1.0f), 1.0f, fmt (2)));
    l.add (std::move (amp));

    auto st = grp ("stretch", "Time stretch");
    st->addChild (std::make_unique<APB> (juce::ParameterID { "stretch", 1 }, "Stretch on", false));
    st->addChild (std::make_unique<APC> (juce::ParameterID { "stmode", 2 }, "Stretch mode",
                                         juce::StringArray { "Hard", "Smooth", "Grain" }, 0));
    st->addChild (std::make_unique<APF> (juce::ParameterID { "speed", 2 }, "Speed", juce::NormalisableRange<float> (0.0f, 1.0f, 0.001f), 1.0f, fmt (2, "x")));
    juce::NormalisableRange<float> gr (5.0f, 500.0f, 1.0f); gr.setSkewForCentre (60.0f);
    st->addChild (std::make_unique<APF> (juce::ParameterID { "grain", 1 }, "Grain / segment length (ms)", gr, 50.0f, fmt (0)));
    st->addChild (std::make_unique<API> (juce::ParameterID { "grains", 1 }, "Grains", 1, 16, 4));
    juce::NormalisableRange<float> sp (0.0f, 2000.0f, 1.0f); sp.setSkewForCentre (150.0f);
    st->addChild (std::make_unique<APF> (juce::ParameterID { "spray", 1 }, "Spray (ms)", sp, 0.0f, fmt (0)));
    st->addChild (std::make_unique<APC> (juce::ParameterID { "direction", 1 }, "Cursor direction", juce::StringArray { "Forward", "Backward", "Ping-pong" }, 0));
    st->addChild (std::make_unique<APF> (juce::ParameterID { "grit", 8 }, "Hard grit", juce::NormalisableRange<float> (0.0f, 1.0f), 0.5f, fmt (2)));
    l.add (std::move (st));

    auto f = grp ("filter", "S950 filter");
    f->addChild (std::make_unique<API> (juce::ParameterID { "cutoff", 1 }, "Cutoff", 0, 99, 99));
    f->addChild (std::make_unique<APF> (juce::ParameterID { "reso", 1 }, "Resonance (extra)", juce::NormalisableRange<float> (0.0f, 1.0f), 0.0f, fmt (2)));
    f->addChild (std::make_unique<APF> (juce::ParameterID { "keytrack", 1 }, "Key track", juce::NormalisableRange<float> (0.0f, 1.0f), 0.0f, fmt (2)));
    f->addChild (std::make_unique<APF> (juce::ParameterID { "fvel", 1 }, "Velocity > cutoff", juce::NormalisableRange<float> (0.0f, 99.0f, 1.0f), 0.0f, fmt (0)));
    l.add (std::move (f));

    auto gen = grp ("generate", "Generate (chop sequencer)");
    gen->addChild (std::make_unique<APB> (juce::ParameterID { "gen_on", 7 }, "Generate on", false));
    gen->addChild (std::make_unique<APF> (juce::ParameterID { "gen_temp", 7 }, "Temperature", juce::NormalisableRange<float> (0.0f, 1.0f), 0.3f, fmt (2)));
    gen->addChild (std::make_unique<APC> (juce::ParameterID { "gen_steps", 7 }, "Generate steps", juce::StringArray { "8", "16", "32", "64" }, 3));
    gen->addChild (std::make_unique<APC> (juce::ParameterID { "gen_rate", 7 }, "Generate rate", juce::StringArray { "1/8", "1/16", "1/32" }, 1));
    gen->addChild (std::make_unique<APF> (juce::ParameterID { "gen_pitch", 7 }, "Pitch chance", juce::NormalisableRange<float> (0.0f, 1.0f), 0.2f, fmt (2)));
    gen->addChild (std::make_unique<API> (juce::ParameterID { "gen_range", 7 }, "Pitch range", 1, 24, 12));
    gen->addChild (std::make_unique<APF> (juce::ParameterID { "gen_stretch", 7 }, "Stretch chance", juce::NormalisableRange<float> (0.0f, 1.0f), 0.2f, fmt (2)));
    gen->addChild (std::make_unique<APF> (juce::ParameterID { "gen_speed", 7 }, "Stretch speed", juce::NormalisableRange<float> (0.0f, 1.0f, 0.001f), 0.5f, fmt (2, "x")));
    gen->addChild (std::make_unique<APF> (juce::ParameterID { "gen_rev", 7 }, "Reverse chance", juce::NormalisableRange<float> (0.0f, 1.0f), 0.1f, fmt (2)));
    gen->addChild (std::make_unique<APF> (juce::ParameterID { "gen_gate", 7 }, "Gate", juce::NormalisableRange<float> (0.05f, 1.0f), 1.0f, fmt (2)));
    l.add (std::move (gen));

    // not a sound parameter: steps on every sample load and marker edit, so the host keeps
    // an up-to-date copy of the state and can undo those edits (see markStateChanged)
    l.add (std::make_unique<API> (juce::ParameterID { "edits", 6 }, "Sample / chop edits", 0, kEditSteps - 1, 0));
    return l;
}

SqrtSamplerProcessor::SqrtSamplerProcessor()
    : AudioProcessor (BusesProperties().withOutput ("Output", juce::AudioChannelSet::stereo(), true)),
      apvts (*this, nullptr, "SQRTSAMPLER", createLayout())
{
    formats.registerBasicFormats();
    source = std::make_shared<const sqs::SourceAudio> (makeDefaultSource());
    rebuildSample();
    regenerate();
    editStep = getI (apvts, "edits");
    remember (editStep);
    startTimerHz (10);
}

SqrtSamplerProcessor::~SqrtSamplerProcessor() { stopTimer(); }

bool SqrtSamplerProcessor::isBusesLayoutSupported (const BusesLayout& layouts) const
{
    return layouts.getMainOutputChannelSet() == juce::AudioChannelSet::stereo();
}

static sqs::SourceAudio readMono (juce::AudioFormatReader& reader)
{
    const int len = (int) juce::jmin<juce::int64> (reader.lengthInSamples, (juce::int64) (reader.sampleRate * 300.0));
    juce::AudioBuffer<float> buf ((int) juce::jmax (1u, reader.numChannels), len);
    reader.read (&buf, 0, len, 0, true, true);
    sqs::SourceAudio src;
    src.rate = reader.sampleRate;
    src.mono.assign ((size_t) len, 0.0f);
    const float g = 1.0f / (float) buf.getNumChannels();
    for (int c = 0; c < buf.getNumChannels(); ++c)
        for (int i = 0; i < len; ++i)
            src.mono[(size_t) i] += buf.getSample (c, i) * g;     // Paula channels are mono
    return src;
}

namespace
{
// A drum break in the style of the classic "Amen" pattern, synthesised here (no recording):
// 4 bars at 136 BPM, kick, snare with ghost notes, ride on the eighths, a crash in bar 4.
sqs::SourceAudio synthBreak()
{
    sqs::SourceAudio s;
    s.rate = 44100.0;
    const double step = 60.0 / 136.0 / 4.0;                 // a sixteenth
    const int n = (int) std::lround (64.0 * step * s.rate); // 4 bars, loops seamlessly
    std::vector<double> out ((size_t) n, 0.0);
    const double twoPi = juce::MathConstants<double>::twoPi;
    uint32_t rng = 0x2545F491u;
    auto noise = [&rng] { rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5; return (double) (int32_t) rng / 2147483648.0; };

    auto kick = [&] (int at, double v)
    {
        double ph = 0.0;
        for (int i = 0; i < (int) (0.45 * s.rate) && at + i < n; ++i)
        {
            const double t = i / s.rate;
            ph += (46.0 + 120.0 * std::exp (-t / 0.028)) / s.rate;
            double x = std::sin (twoPi * ph) * std::exp (-t / 0.22);
            if (t < 0.003) x += 0.5 * noise() * (1.0 - t / 0.003);           // beater click
            out[(size_t) (at + i)] += v * 0.95 * std::tanh (1.6 * x);
        }
    };
    auto snare = [&] (int at, double v)
    {
        double hp = 0.0, prevN = 0.0, lp = 0.0;
        for (int i = 0; i < (int) (0.35 * s.rate) && at + i < n; ++i)
        {
            const double t = i / s.rate;
            const double body = (0.6 * std::sin (twoPi * 190.0 * t) + 0.35 * std::sin (twoPi * 335.0 * t)) * std::exp (-t / 0.045);
            const double w = noise();
            hp = 0.92 * (hp + w - prevN); prevN = w;                       // one-pole high-pass, ~550 Hz
            lp += 0.55 * (hp - lp);                                        // soften the top a little
            const double rattle = lp * (std::exp (-t / 0.09) * 0.85 + 0.15 * std::exp (-t / 0.25));
            out[(size_t) (at + i)] += v * 0.75 * (body + 0.9 * rattle);
        }
    };
    auto cymbal = [&] (int at, double v, double decay, double len)
    {
        // six detuned square waves (metallic), high-passed twice
        const double fr[] = { 349.0, 517.5, 628.3, 888.6, 918.0, 1360.0 };
        double ph[6] = {}, h1 = 0.0, p1 = 0.0, h2 = 0.0, p2 = 0.0;
        for (int i = 0; i < (int) (len * s.rate) && at + i < n; ++i)
        {
            const double t = i / s.rate;
            double x = 0.0;
            for (int k = 0; k < 6; ++k) { ph[k] = std::fmod (ph[k] + fr[k] * 1.9 / s.rate, 1.0); x += ph[k] < 0.5 ? 1.0 : -1.0; }
            x = x / 6.0 + 0.35 * noise();
            h1 = 0.75 * (h1 + x - p1); p1 = x;
            h2 = 0.75 * (h2 + h1 - p2); p2 = h1;
            out[(size_t) (at + i)] += v * h2 * (std::exp (-t / decay) * 0.9 + 0.1 * std::exp (-t / 0.01));
        }
    };

    // per bar, 16 steps: kick, snare (velocity), ride
    const char* kicks[4]  = { "x.x.......xx....", "x.x.......xx....", "x.x.......x.....", "..xx......x....." };
    const char* snares[4] = { "....X..o.o..X..o", "....X..o.o..X..o", "....X..o.o....X.", ".o..X..o.o....X." };
    auto at = [&] (int bar, int st)
    {
        const double jitter = 0.0015 * noise();                            // a drummer, not a grid
        return juce::jlimit (0, n - 1, (int) std::lround (((bar * 16 + st) * step + 0.002 + jitter) * s.rate));
    };
    for (int bar = 0; bar < 4; ++bar)
        for (int st = 0; st < 16; ++st)
        {
            if (kicks[bar][st] == 'x') kick (at (bar, st), 1.0);
            if (snares[bar][st] == 'X') snare (at (bar, st), 1.0);
            else if (snares[bar][st] == 'o') snare (at (bar, st), 0.55 + 0.1 * noise());
            if (st % 2 == 0 && ! (bar == 3 && st >= 10)) cymbal (at (bar, st), st % 4 == 0 ? 0.30 : 0.22, 0.18, 0.5);
        }
    cymbal (at (3, 10), 0.55, 0.9, 1.6);                                    // crash

    double peak = 1e-9;
    for (double x : out) peak = std::max (peak, std::abs (x));
    s.mono.resize ((size_t) n);
    for (int i = 0; i < n; ++i) s.mono[(size_t) i] = (float) (out[(size_t) i] * 0.9 / peak);
    return s;
}
} // namespace

sqs::SourceAudio SqrtSamplerProcessor::makeDefaultSource()
{
   #if SQS_INIT_WAV
    // resources/init_break.wav, when it was there at build time
    {
        juce::WavAudioFormat wav;
        std::unique_ptr<juce::AudioFormatReader> r (wav.createReaderFor (
            new juce::MemoryInputStream (BinaryData::init_break_wav, (size_t) BinaryData::init_break_wavSize, false), true));
        if (r != nullptr && r->lengthInSamples > 0)
            return readMono (*r);
    }
   #endif
    return synthBreak();
}

float SqrtSamplerProcessor::paramValue (const char* id) const { return getF (apvts, id); }
bool SqrtSamplerProcessor::stretchOn() const { return getB (apvts, "stretch"); }
int  SqrtSamplerProcessor::stretchMode() const { return getI (apvts, "stmode"); }
int  SqrtSamplerProcessor::playMode() const { return getI (apvts, "playmode"); }
int  SqrtSamplerProcessor::sliceMode() const { return getI (apvts, "slicemode"); }
bool SqrtSamplerProcessor::loopOn() const { return getB (apvts, "loop"); }
bool SqrtSamplerProcessor::pingPongOn() const { return getB (apvts, "pingpong"); }

sqs::BuildSettings SqrtSamplerProcessor::currentBuildSettings() const
{
    sqs::BuildSettings b;
    b.samplePeriod = sqs::kPTPeriods[8][kRateNotes[juce::jlimit (0, kNumRates - 1, getI (apvts, "srate"))]];
    b.paulaClock = sqs::kPaulaClockPAL;      // PAL machine
    b.quality = getI (apvts, "quality") == 0 ? sqs::ResampleQuality::Clean : sqs::ResampleQuality::Raw;
    b.normalize = true;                      // always normalised (8 bits are precious)
    b.bits = getI (apvts, "format") == 1 ? 12 : 8;   // Paula 8 bit / Akai S950 12 bit
    return b;
}

static bool sameBuild (const sqs::BuildSettings& a, const sqs::BuildSettings& b)
{
    return a.samplePeriod == b.samplePeriod && a.paulaClock == b.paulaClock && a.quality == b.quality
        && a.normalize == b.normalize && a.bits == b.bits;
}

void SqrtSamplerProcessor::rebuildSample (bool keep)
{
    lastBuild = currentBuildSettings();
    buildValid = true;
    built = sqs::buildAmigaSample (*source, lastBuild);
    keepVoices.store (keep);          // same sound at a new rate / bit depth: sounding notes carry on
    std::atomic_store (&pending, built);
    recomputeSlices();
}

uint32_t SqrtSamplerProcessor::fracToWord (float f) const
{
    if (built == nullptr) return 1;
    const double w = (double) juce::jlimit (0.0f, 1.0f, f) * (double) built->data.size() * 0.5;
    return juce::jlimit (built->firstWord(), built->endWord(), (uint32_t) std::llround (w));
}

float SqrtSamplerProcessor::wordToFrac (uint32_t w) const
{
    return built != nullptr ? (float) ((double) w * 2.0 / (double) built->data.size()) : 0.0f;
}

void SqrtSamplerProcessor::recomputeSlices()
{
    lastSliceMode = getI (apvts, "slicemode");
    lastSliceCount = getI (apvts, "slices");
    lastSensitivity = getF (apvts, "sens");
    lastThreshold = getF (apvts, "thresh");
    if (built == nullptr) return;
    const int count = kSliceCounts[juce::jlimit (0, 2, lastSliceCount)];
    const uint32_t first = built->firstWord(), end = built->endWord();
    std::vector<uint32_t> w;
    if (lastSliceMode == 1 && ! regularMarks.empty())
    {
        // Regular, with chops moved, added or deleted by hand: one start per marker, in order
        const double span = double (end - first);
        for (float f : regularMarks)
        {
            uint32_t x = first + (uint32_t) std::llround (span * juce::jlimit (0.0f, 1.0f, f));
            if (! w.empty()) x = juce::jmax (x, w.back() + 1);
            w.push_back (juce::jmin (x, end - 1));
        }
    }
    else if (lastSliceMode == 0 && ! autoMarks.empty())
    {
        // Auto, with chop starts moved by hand
        for (float f : autoMarks)
        {
            uint32_t x = juce::jmax (first, fracToWord (f));
            if (! w.empty()) x = juce::jmax (x, w.back() + 1);
            w.push_back (juce::jmin (x, end - 1));
        }
    }
    else
    {
        w = sqs::computeSlices (*built, (sqs::SliceMode) juce::jlimit (0, 2, lastSliceMode), count,
                                lastSensitivity, lastThreshold, manualSlices);
    }
    slices = std::make_shared<const std::vector<uint32_t>> (std::move (w));
    selectedSlice.store (juce::jlimit (0, juce::jmax (0, (int) slices->size() - 1), selectedSlice.load()));
    rebuildEnds();
    if (affectSingle())
    {
        ensureSliceSet();
        publishSliceSet();
    }
}

void SqrtSamplerProcessor::rebuildEnds()
{
    if (built == nullptr || slices == nullptr) return;
    const auto& w = *slices;
    const uint32_t end = built->endWord();
    auto& ce = chopEnds[(size_t) juce::jlimit (0, 2, lastSliceMode)];
    if (ce.size() < w.size()) ce.resize (w.size(), -1.0f);
    std::vector<uint32_t> e (w.size());
    for (size_t i = 0; i < w.size(); ++i)
    {
        e[i] = i + 1 < w.size() ? w[i + 1] : end;            // up to the next chop
        if (ce[i] >= 0.0f)
            if (const uint32_t x = fracToWord (ce[i]); x >= w[i] + kMinChopWords && x <= end)
                e[i] = x;                                    // its own END (may pass the next chop)
    }
    sliceEnds = std::make_shared<const std::vector<uint32_t>> (std::move (e));
    publishSlices();
}

void SqrtSamplerProcessor::publishSlices()
{
    auto pack = std::make_shared<SlicePack>();
    pack->starts = slices;
    pack->ends = sliceEnds;
    std::atomic_store (&pendingSlices, std::shared_ptr<const SlicePack> (std::move (pack)));
}

bool SqrtSamplerProcessor::chopEndMoved (int i) const
{
    const auto& ce = chopEnds[(size_t) juce::jlimit (0, 2, lastSliceMode)];
    if (slices == nullptr || sliceEnds == nullptr || built == nullptr
        || ! juce::isPositiveAndBelow (i, (int) slices->size()) || ! juce::isPositiveAndBelow (i, (int) ce.size()))
        return false;
    const uint32_t def = i + 1 < (int) slices->size() ? (*slices)[(size_t) i + 1] : built->endWord();
    return ce[(size_t) i] >= 0.0f && (*sliceEnds)[(size_t) i] != def;
}

// ---- Affect = Single: per-slice settings ---------------------------------------------

bool SqrtSamplerProcessor::affectSingle() const { return getI (apvts, "affect") == 1; }

sqs::SliceSettings SqrtSamplerProcessor::readSet() const
{
    sqs::SliceSettings s;
    s.pitch = getI (apvts, "pitch");
    s.reverse = getB (apvts, "reverse");
    s.stretch = getB (apvts, "stretch");
    s.speed = getF (apvts, "speed");
    s.grainMs = getF (apvts, "grain");
    return s;
}

void SqrtSamplerProcessor::loadSet (const sqs::SliceSettings& s)
{
    auto set = [this] (const char* id, float v)
    {
        if (auto* p = apvts.getParameter (id))
            p->setValueNotifyingHost (p->convertTo0to1 (v));
    };
    set ("pitch", (float) s.pitch);
    set ("reverse", s.reverse ? 1.0f : 0.0f);
    set ("stretch", s.stretch ? 1.0f : 0.0f);
    set ("speed", s.speed);
    set ("grain", s.grainMs);
}

void SqrtSamplerProcessor::ensureSliceSet()
{
    const size_t n = slices != nullptr ? slices->size() : 0;
    if (sliceSet.size() < n) sliceSet.resize (n, groupSet);     // new slices start from the group values
}

void SqrtSamplerProcessor::publishSliceSet()
{
    std::atomic_store (&pendingSet, std::make_shared<const std::vector<sqs::SliceSettings>> (sliceSet));
}

void SqrtSamplerProcessor::syncAffect()
{
    const int affect = getI (apvts, "affect");
    const size_t sel = (size_t) selectedSlice.load();
    if (affect != lastAffect)
    {
        lastAffect = affect;
        if (affect == 1)
        {
            groupSet = readSet();          // remembered for the way back to Group
            ensureSliceSet();
            if (sel < sliceSet.size()) loadSet (sliceSet[sel]);
        }
        else
        {
            if (sel < sliceSet.size()) sliceSet[sel] = readSet();
            loadSet (groupSet);
        }
        publishSliceSet();
        return;
    }
    if (affect == 1)
    {
        // the knobs edit the selected slice (the engine follows them live for that slice)
        ensureSliceSet();
        if (sel < sliceSet.size())
        {
            const auto now = readSet();
            if (now != sliceSet[sel]) { sliceSet[sel] = now; publishSliceSet(); }
        }
    }
}

void SqrtSamplerProcessor::selectSlice (int index)
{
    const int n = slices != nullptr ? (int) slices->size() : 0;
    if (n <= 0) return;
    index = juce::jlimit (0, n - 1, index);
    const int old = selectedSlice.load();
    if (index == old) return;
    if (! affectSingle()) { selectedSlice.store (index); return; }
    ensureSliceSet();
    if (juce::isPositiveAndBelow (old, (int) sliceSet.size())) sliceSet[(size_t) old] = readSet();
    publishSliceSet();
    selectedSlice.store (index);
    loadSet (sliceSet[(size_t) index]);
}

int SqrtSamplerProcessor::sliceAt (float f) const
{
    if (built == nullptr || slices == nullptr || slices->empty()) return -1;
    const double word = (double) f * (double) built->data.size() * 0.5;
    if (word < (double) slices->front()) return -1;
    int idx = 0;
    for (int i = 0; i < (int) slices->size(); ++i)
        if ((double) (*slices)[(size_t) i] <= word) idx = i;
    return idx;
}

// ---- Chop starts and ends ------------------------------------------------------------------

int SqrtSamplerProcessor::moveChopStart (int index, float f)
{
    const int mode = getI (apvts, "slicemode");
    if (mode == 1) return moveRegularSlice (index, f);
    if (mode != 0 || slices == nullptr || built == nullptr) return -1;
    const int n = (int) slices->size();
    if (! juce::isPositiveAndBelow (index, n)) return -1;
    editableMarks (0);
    const float gap = wordToFrac (kMinChopWords);  // chops keep their order
    const float lo = index > 0 ? autoMarks[(size_t) index - 1] + gap : 0.0f;
    const float hi = index + 1 < n ? autoMarks[(size_t) index + 1] - gap : 1.0f - gap;
    autoMarks[(size_t) index] = juce::jlimit (lo, juce::jmax (lo, hi), f);
    editPending = true;
    recomputeSlices();
    return index;
}

void SqrtSamplerProcessor::resetChopStart (int index)
{
    const int mode = getI (apvts, "slicemode");
    if (mode == 1) { resetRegularSlice (index); return; }
    if (mode != 0 || built == nullptr || ! juce::isPositiveAndBelow (index, (int) autoMarks.size())) return;
    const auto found = sqs::computeSlices (*built, sqs::SliceMode::Auto, 0, getF (apvts, "sens"), getF (apvts, "thresh"), {});
    if (found.size() != autoMarks.size()) return;
    autoMarks[(size_t) index] = wordToFrac (found[(size_t) index]);
    bool moved = false;
    for (size_t k = 0; k < found.size(); ++k) moved |= fracToWord (autoMarks[k]) != found[k];
    if (! moved) autoMarks.clear();
    recomputeSlices();
    markStateChanged();
}

std::vector<float>& SqrtSamplerProcessor::editableMarks (int mode)
{
    // Regular marks count from the first word to the end, Auto marks are fractions of the whole data
    auto& marks = mode == 1 ? regularMarks : autoMarks;
    if (slices != nullptr && built != nullptr && marks.size() != slices->size())
    {
        marks.clear();                             // start from the chops as they are
        const double first = built->firstWord(), span = double (built->endWord() - built->firstWord());
        for (uint32_t x : *slices)
            marks.push_back (mode == 1 ? (float) ((double (x) - first) / span) : wordToFrac (x));
    }
    return marks;
}

void SqrtSamplerProcessor::addChop (float f)
{
    const int mode = getI (apvts, "slicemode");
    if (mode == 2) { addManualSlice (f); return; }
    if (built == nullptr || slices == nullptr) return;
    auto& marks = editableMarks (mode);
    const uint32_t w = fracToWord (f);
    if (w <= built->firstWord() || w >= built->endWord() - 1) return;
    for (uint32_t x : *slices) if (x + 2 > w && x < w + 2) return;          // already a chop there
    const float m = mode == 1 ? (float) ((double (w) - built->firstWord()) / double (built->endWord() - built->firstWord()))
                              : wordToFrac (w);
    const auto at = std::upper_bound (marks.begin(), marks.end(), m);
    const int index = (int) (at - marks.begin());
    marks.insert (at, m);
    chopInserted (mode, index);
    recomputeSlices();
    markStateChanged();
}

void SqrtSamplerProcessor::deleteChop (int index)
{
    const int mode = getI (apvts, "slicemode");
    if (slices == nullptr || slices->size() <= 1 || ! juce::isPositiveAndBelow (index, (int) slices->size())) return;
    if (mode == 2)
    {
        if (index > 0) removeManualSlice (index - 1);    // the first chop starts with the sample
        return;
    }
    auto& marks = editableMarks (mode);
    marks.erase (marks.begin() + index);
    chopRemoved (mode, index);
    recomputeSlices();
    markStateChanged();
}

void SqrtSamplerProcessor::chopInserted (int mode, int index)
{
    auto& ce = chopEnds[(size_t) juce::jlimit (0, 2, mode)];
    if ((int) ce.size() >= index) ce.insert (ce.begin() + index, -1.0f);
    if ((int) sliceSet.size() >= index && index > 0)                 // the new chop starts like the one it splits
        sliceSet.insert (sliceSet.begin() + index, sliceSet[(size_t) index - 1]);
    if (selectedSlice.load() >= index) selectedSlice.store (selectedSlice.load() + 1);
    if (patEdited && pattern != nullptr)
    {
        auto p = *pattern;                                           // the steps keep playing the same audio
        for (auto& st : p) if (st.chop >= index) ++st.chop;
        pattern = std::make_shared<const std::vector<sqs::SeqStep>> (std::move (p));
        publishPattern();
    }
}

void SqrtSamplerProcessor::chopRemoved (int mode, int index)
{
    auto& ce = chopEnds[(size_t) juce::jlimit (0, 2, mode)];
    if ((int) ce.size() > index) ce.erase (ce.begin() + index);
    if ((int) sliceSet.size() > index) sliceSet.erase (sliceSet.begin() + index);
    if (selectedSlice.load() > index) selectedSlice.store (selectedSlice.load() - 1);
    if (patEdited && pattern != nullptr)
    {
        auto p = *pattern;
        for (auto& st : p) if (st.chop > index) --st.chop;
        pattern = std::make_shared<const std::vector<sqs::SeqStep>> (std::move (p));
        publishPattern();
    }
}

void SqrtSamplerProcessor::moveChopEnd (int index, float f)
{
    if (slices == nullptr || ! juce::isPositiveAndBelow (index, (int) slices->size())) return;
    auto& ce = chopEnds[(size_t) juce::jlimit (0, 2, lastSliceMode)];
    if (ce.size() < slices->size()) ce.resize (slices->size(), -1.0f);
    const float lo = wordToFrac ((*slices)[(size_t) index] + kMinChopWords);
    ce[(size_t) index] = juce::jlimit (juce::jmin (lo, 1.0f), 1.0f, f);
    editPending = true;
    rebuildEnds();
}

void SqrtSamplerProcessor::resetChopEnd (int index)
{
    auto& ce = chopEnds[(size_t) juce::jlimit (0, 2, lastSliceMode)];
    if (! juce::isPositiveAndBelow (index, (int) ce.size())) return;
    ce[(size_t) index] = -1.0f;
    rebuildEnds();
    markStateChanged();
}

void SqrtSamplerProcessor::editFinished()
{
    if (editPending) markStateChanged();
}

// ---- GENERATE ------------------------------------------------------------------------------

int SqrtSamplerProcessor::genLength() const { return kGenSteps[juce::jlimit (0, 3, getI (apvts, "gen_steps"))]; }

sqs::GenSettings SqrtSamplerProcessor::genSettings() const
{
    sqs::GenSettings g;
    g.seed = genSeed;
    g.temperature = getF (apvts, "gen_temp");
    g.stepBeats = kGenRateBeats[juce::jlimit (0, 2, getI (apvts, "gen_rate"))];
    g.pitchChance = getF (apvts, "gen_pitch");
    g.pitchRange = getI (apvts, "gen_range");
    g.stretchChance = getF (apvts, "gen_stretch");
    g.reverseChance = getF (apvts, "gen_rev");
    return g;
}

std::vector<double> SqrtSamplerProcessor::chopStartFractions() const
{
    std::vector<double> f;
    if (built == nullptr || slices == nullptr) return f;
    const double first = built->firstWord(), span = double (built->endWord() - built->firstWord());
    for (uint32_t x : *slices) f.push_back ((double (x) - first) / span);
    return f;
}

double SqrtSamplerProcessor::sampleBeats() const
{
    if (built == nullptr) return 16.0;
    return sqs::estimateSampleBeats ((double) (built->data.size() - 2) / built->rate, hostBpm.load());
}

void SqrtSamplerProcessor::regenerate()
{
    lastGen.g = genSettings();
    lastGen.starts = chopStartFractions();
    lastGen.beats = sampleBeats();
    pattern = std::make_shared<const std::vector<sqs::SeqStep>> (sqs::generatePattern (lastGen.g, lastGen.starts, lastGen.beats));
    patEdited = false;
    publishPattern();
}

void SqrtSamplerProcessor::publishPattern()
{
    std::atomic_store (&pendingPattern, pattern);
}

void SqrtSamplerProcessor::generate()
{
    genSeed = genSeed * 1664525u + 1013904223u + (uint32_t) juce::Time::getMillisecondCounter();
    if (genSeed == 0) genSeed = 1;
    regenerate();
    markStateChanged();
}

void SqrtSamplerProcessor::setPatternStep (int index, const sqs::SeqStep& step)
{
    if (pattern == nullptr || ! juce::isPositiveAndBelow (index, (int) pattern->size())) return;
    if ((*pattern)[(size_t) index] == step) return;
    auto p = *pattern;
    p[(size_t) index] = step;
    pattern = std::make_shared<const std::vector<sqs::SeqStep>> (std::move (p));
    patEdited = true;                              // from now on only GENERATE replaces it
    editPending = true;
    publishPattern();
}

// ---- host undo / saved state ------------------------------------------------------------

SqrtSamplerProcessor::Snapshot SqrtSamplerProcessor::takeSnapshot() const
{
    return { source, sampleName, manualSlices, regularMarks, autoMarks, chopEnds, pattern, genSeed, patEdited };
}

void SqrtSamplerProcessor::restoreSnapshot (const Snapshot& snap)
{
    const Snapshot sn = snap;
    manualSlices = sn.manual;
    regularMarks = sn.regular;
    autoMarks = sn.autoMarks;
    chopEnds = sn.ends;
    genSeed = sn.seed;
    if (sn.pattern != nullptr)
    {
        pattern = sn.pattern;
        patEdited = sn.edited;
        publishPattern();
    }
    if (sn.source != source)
    {
        source = sn.source;
        sampleName = sn.name;
        rebuildSample (false);
    }
    else
    {
        recomputeSlices();
    }
}

void SqrtSamplerProcessor::remember (int step)
{
    history[step] = takeSnapshot();
    historyOrder.erase (std::remove (historyOrder.begin(), historyOrder.end(), step), historyOrder.end());
    historyOrder.push_back (step);
    // at most 100 steps, and the audio of at most 8 different samples
    auto sources = [this]
    {
        std::set<const sqs::SourceAudio*> u;
        for (const auto& h : history) u.insert (h.second.source.get());
        return u.size();
    };
    while (historyOrder.size() > 1 && (historyOrder.size() > 100 || sources() > 8))
    {
        history.erase (historyOrder.front());
        historyOrder.pop_front();
    }
}

void SqrtSamplerProcessor::markStateChanged()
{
    editPending = false;
    auto* p = apvts.getParameter ("edits");
    if (p == nullptr) return;
    editStep = (getI (apvts, "edits") + 1) % kEditSteps;
    remember (editStep);
    p->beginChangeGesture();
    p->setValueNotifyingHost (p->convertTo0to1 ((float) editStep));
    p->endChangeGesture();
    // VST3: the host marks the project as changed; AU: the state (ClassInfo) changed
    updateHostDisplay (ChangeDetails().withNonParameterStateChanged (true).withProgramChanged (true));
}

// ---- Chop Regular: movable slice starts --------------------------------------------

int SqrtSamplerProcessor::moveRegularSlice (int index, float f)
{
    editableMarks (1);
    const int count = (int) regularMarks.size();
    if (! juce::isPositiveAndBelow (index, count)) return -1;
    constexpr float minGap = 0.002f;               // slices keep their order
    const float lo = index > 0 ? regularMarks[(size_t) index - 1] + minGap : 0.0f;
    const float hi = index + 1 < count ? regularMarks[(size_t) index + 1] - minGap : 1.0f - minGap;
    regularMarks[(size_t) index] = juce::jlimit (lo, juce::jmax (lo, hi), f);
    editPending = true;
    recomputeSlices();
    return index;
}

void SqrtSamplerProcessor::resetRegularSlice (int index)
{
    const int count = kSliceCounts[juce::jlimit (0, 2, getI (apvts, "slices"))];
    if ((int) regularMarks.size() != count || ! juce::isPositiveAndBelow (index, count)) return;
    regularMarks[(size_t) index] = (float) index / (float) count;
    bool moved = false;
    for (int k = 0; k < count; ++k) moved |= std::abs (regularMarks[(size_t) k] - (float) k / (float) count) > 1e-6f;
    if (! moved) regularMarks.clear();
    recomputeSlices();
    markStateChanged();
}

void SqrtSamplerProcessor::timerCallback()
{
    // release objects the audio thread has let go of (never freed on the audio thread)
    std::atomic_store (&retired, std::shared_ptr<const sqs::AmigaSample>());
    std::atomic_store (&retiredSlices, std::shared_ptr<const SlicePack>());
    std::atomic_store (&retiredSet, std::shared_ptr<const std::vector<sqs::SliceSettings>>());
    std::atomic_store (&retiredPattern, std::shared_ptr<const std::vector<sqs::SeqStep>>());
    // the host moved "edits" (its undo / redo): the sample and chops as they were at that step
    if (const int step = getI (apvts, "edits"); step != editStep)
    {
        editStep = step;
        if (const auto it = history.find (step); it != history.end())
            restoreSnapshot (it->second);
    }
    bool cleared = false;
    if (lastSliceCount >= 0 && lastSliceCount != getI (apvts, "slices"))
    {
        cleared = ! regularMarks.empty() || ! chopEnds[1].empty();
        regularMarks.clear();                      // new STEPS: equal slices again
        chopEnds[1].clear();
    }
    if (lastSensitivity >= 0.0f && (std::abs (lastSensitivity - getF (apvts, "sens")) > 1e-4f
                                    || std::abs (lastThreshold - getF (apvts, "thresh")) > 1e-4f))
    {
        cleared |= ! autoMarks.empty() || ! chopEnds[0].empty();
        autoMarks.clear();                         // new THRESHOLD / SENSITIVITY: detected again
        chopEnds[0].clear();
    }
    if (cleared) remember (editStep);              // the current step now has them cleared too
    if (! buildValid || ! sameBuild (lastBuild, currentBuildSettings()))
        rebuildSample (buildValid);
    else if (lastSliceMode != getI (apvts, "slicemode") || lastSliceCount != getI (apvts, "slices")
             || std::abs (lastSensitivity - getF (apvts, "sens")) > 1e-4f
             || std::abs (lastThreshold - getF (apvts, "thresh")) > 1e-4f)
        recomputeSlices();
    syncAffect();

    // GENERATE: switching it on goes to Chop mode; a pattern nobody edited follows its settings,
    // the chops and the tempo (an edited one changes only with the GENERATE button)
    const bool genOn = getB (apvts, "gen_on");
    if (genOn && ! lastGenOn && playMode() == 0)
        if (auto* pm = apvts.getParameter ("playmode"))
            pm->setValueNotifyingHost (pm->convertTo0to1 (1.0f));
    lastGenOn = genOn;
    if (! patEdited)
    {
        GenKey now { genSettings(), chopStartFractions(), sampleBeats() };
        if (! (now == lastGen))
        {
            regenerate();
            remember (editStep);                    // the current step has the new pattern too
        }
    }
}

void SqrtSamplerProcessor::addManualSlice (float f)
{
    f = juce::jlimit (0.001f, 0.999f, f);
    const auto at = std::upper_bound (manualSlices.begin(), manualSlices.end(), f);
    const size_t k = (size_t) (at - manualSlices.begin());
    auto& ce = chopEnds[2];
    if (ce.size() < manualSlices.size() + 1) ce.resize (manualSlices.size() + 1, -1.0f);
    manualSlices.insert (at, f);
    chopInserted (2, (int) k + 1);
    recomputeSlices();
    markStateChanged();
}

int SqrtSamplerProcessor::moveManualSlice (int i, float f)
{
    if (! juce::isPositiveAndBelow (i, (int) manualSlices.size())) return -1;
    f = juce::jlimit (0.001f, 0.999f, f);
    manualSlices.erase (manualSlices.begin() + i);
    const auto at = std::upper_bound (manualSlices.begin(), manualSlices.end(), f);
    const int index = (int) (at - manualSlices.begin());
    manualSlices.insert (at, f);
    auto& ce = chopEnds[2];
    if (ce.size() < manualSlices.size() + 1) ce.resize (manualSlices.size() + 1, -1.0f);
    const float end = ce[(size_t) i + 1];
    ce.erase (ce.begin() + i + 1);
    ce.insert (ce.begin() + index + 1, end);
    editPending = true;
    recomputeSlices();
    return index;
}

void SqrtSamplerProcessor::removeManualSlice (int i)
{
    if (! juce::isPositiveAndBelow (i, (int) manualSlices.size())) return;
    manualSlices.erase (manualSlices.begin() + i);
    chopRemoved (2, i + 1);
    recomputeSlices();
    markStateChanged();
}

void SqrtSamplerProcessor::setCursor (float f)
{
    f = juce::jlimit (0.0f, 1.0f, f);
    engine.requestCursor (f);
    if (playMode() == 0)   // new notes start there too
        if (auto* p = apvts.getParameter ("start"))
            p->setValueNotifyingHost (p->convertTo0to1 (f));
}

void SqrtSamplerProcessor::setSource (sqs::SourceAudio src, const juce::String& name)
{
    source = std::make_shared<const sqs::SourceAudio> (std::move (src));
    sampleName = name;
    manualSlices.clear();
    regularMarks.clear();
    autoMarks.clear();
    for (auto& ce : chopEnds) ce.clear();
    rebuildSample (false);
}

bool SqrtSamplerProcessor::loadSampleFile (const juce::File& file)
{
    std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (file));
    if (reader == nullptr || reader->lengthInSamples <= 0)
        return false;
    setSource (readMono (*reader), file.getFileNameWithoutExtension());
    markStateChanged();
    return true;
}

juce::String SqrtSamplerProcessor::getSampleInfo() const
{
    if (built == nullptr) return {};
    const int n = (int) (built->data.size() - 2);
    juce::String s = juce::String (built->rate, 1) + " Hz, "
                   + (built->bits == 12 ? juce::String (n) + " samples at 12 bit (" : juce::String (n) + " bytes (")
                   + juce::String ((double) n / built->rate, 2) + " s)";
    if (slices != nullptr && playMode() == 1) s << ", " << (int) slices->size() << " slices";
    return s;
}

sqs::EngineParams SqrtSamplerProcessor::readParams() const
{
    sqs::EngineParams p;
    p.model = getI (apvts, "model") == 0 ? sqs::AmigaModel::A500 : sqs::AmigaModel::A1200;
    p.ledFilter = getB (apvts, "led");
    p.clock = sqs::VideoClock::PAL;
    p.tickSource = sqs::TickSource::VBlankPAL;   // 50 Hz vertical blank, as on a PAL Amiga
    p.maxVoices = getI (apvts, "voices");
    p.masterGainDb = getF (apvts, "gain");
    p.rootKey = getI (apvts, "root");
    p.pitch = getI (apvts, "pitch");
    p.reverse = getB (apvts, "reverse");
    p.sliceAffect = getI (apvts, "affect") == 1 ? sqs::SliceAffect::Single : sqs::SliceAffect::Group;
    p.selectedSlice = selectedSlice.load();
    p.playMode = getI (apvts, "playmode") == 0 ? sqs::PlayMode::Normal : sqs::PlayMode::Trigger;
    p.sampleStart = getF (apvts, "start");
    p.loop = getB (apvts, "loop");
    p.pingPong = getB (apvts, "pingpong");
    p.oneShot = getI (apvts, "notemode") == 1;
    p.loopStart = getF (apvts, "loopstart");
    p.loopEnd = getF (apvts, "loopend");
    p.pitchMode = sqs::PitchMode::ProTracker;
    p.rangeMode = sqs::RangeMode::Extend;        // keys below C-1 keep going down the octaves
    p.finetune = getI (apvts, "finetune");
    p.attack = getF (apvts, "attack");
    p.decay = getF (apvts, "decay");
    p.sustain = getF (apvts, "sustain");
    p.release = getF (apvts, "release");
    p.velocitySens = getF (apvts, "velsens");
    p.stretchOn = getB (apvts, "stretch");
    p.stretchSpeed = getF (apvts, "speed");
    p.grainMs = getF (apvts, "grain");
    p.stretchMode = (sqs::StretchMode) juce::jlimit (0, 2, getI (apvts, "stmode"));
    p.hardGrit = getF (apvts, "grit");
    p.grainCount = getI (apvts, "grains");
    p.sprayMs = getF (apvts, "spray");
    p.direction = (sqs::GrainDirection) juce::jlimit (0, 2, getI (apvts, "direction"));
    p.cutoff = getI (apvts, "cutoff");
    p.resonance = getF (apvts, "reso");
    p.keytrack = getF (apvts, "keytrack");
    p.velToCutoff = getF (apvts, "fvel");
    return p;
}

void SqrtSamplerProcessor::prepareToPlay (double sampleRate, int)
{
    engine.setParams (readParams());
    engine.prepare (sampleRate);
    playing.reset();          // adopt the current sample and slices again on the next block
    playingSlices.reset();
    playingPattern.reset();
    sequencer.reset();
    seqRunning = false;
    seqStep.store (-1);
}

void SqrtSamplerProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi)
{
    juce::ScopedNoDenormals noDenormals;
    if (auto s = std::atomic_load (&pending); s != playing)
    {
        std::atomic_store (&retired, playing);
        playing = s;
        engine.setSample (playing, keepVoices.load());
    }
    if (auto s = std::atomic_load (&pendingSlices); s != playingSlices)
    {
        std::atomic_store (&retiredSlices, playingSlices);
        playingSlices = s;
        if (playingSlices != nullptr) engine.setSlices (playingSlices->starts, playingSlices->ends);
        else engine.setSlices (nullptr, nullptr);
    }
    if (auto s = std::atomic_load (&pendingSet); s != playingSet)
    {
        std::atomic_store (&retiredSet, playingSet);
        playingSet = s;
        engine.setSliceSettings (playingSet);
    }
    if (auto s = std::atomic_load (&pendingPattern); s != playingPattern)
    {
        std::atomic_store (&retiredPattern, playingPattern);
        playingPattern = s;
    }
    engine.setParams (readParams());
    engine.setHold (getB (apvts, "hold"));

    const int n = buffer.getNumSamples();
    float* L = buffer.getWritePointer (0);
    float* R = buffer.getNumChannels() > 1 ? buffer.getWritePointer (1) : nullptr;
    juce::HeapBlock<float> tmp;
    if (R == nullptr) { tmp.allocate ((size_t) n, true); R = tmp.get(); }

    // GENERATE: steps on the host's beat grid (free running at the host tempo, or 120 BPM, when
    // there is no transport, as in the standalone app)
    double ppq = 0.0, bpm = 120.0;
    bool hasPpq = false, hostPlaying = false;
    if (auto* ph = getPlayHead())
        if (const auto info = ph->getPosition())
        {
            hostPlaying = info->getIsPlaying();
            if (const auto b = info->getBpm(); b.hasValue() && *b > 1.0) bpm = *b;
            if (const auto q = info->getPpqPosition(); q.hasValue()) { ppq = *q; hasPpq = true; }
        }
    hostBpm.store (bpm);
    const bool freeRun = wrapperType == wrapperType_Standalone || ! hasPpq;
    const bool run = getB (apvts, "gen_on") && (freeRun || hostPlaying) && playingPattern != nullptr && ! playingPattern->empty();
    std::array<sqs::ChopSequencer::Event, 64> ev;
    int nev = 0, ei = 0;
    if (run)
    {
        if (! seqRunning) { sequencer.reset(); freePpq = 0.0; }
        const double pps = bpm / 60.0 / getSampleRate();
        const int len = juce::jmin (genLength(), (int) playingPattern->size());
        const double stepBeats = kGenRateBeats[juce::jlimit (0, 2, getI (apvts, "gen_rate"))];
        nev = sequencer.process (freeRun ? freePpq : ppq, pps, n, playingPattern->data(), len, stepBeats,
                                 getF (apvts, "gen_gate"), ev.data(), (int) ev.size());
        if (freeRun) freePpq += pps * n;
        seqStep.store (sequencer.currentStep());
    }
    else if (seqRunning)
    {
        engine.noteOff (kSeqNote);
        sequencer.reset();
        seqStep.store (-1);
    }
    seqRunning = run;
    auto playStep = [this] (const sqs::ChopSequencer::Event& e)
    {
        if (! e.noteOn) { engine.noteOff (kSeqNote); return; }
        sqs::NoteOptions o;
        o.chop = e.step.chop;
        o.pitch = e.step.pitch;
        o.stretch = e.step.stretch ? 1 : 0;
        o.reverse = e.step.reverse ? 1 : 0;
        if (e.step.stretch) o.speed = getF (apvts, "gen_speed");
        engine.noteOn (kSeqNote, 100, o);
    };

    int pos = 0;
    auto renderTo = [&] (int t) { if (t > pos) { engine.render (L + pos, R + pos, t - pos); pos = t; } };
    for (const auto meta : midi)
    {
        const int at = juce::jlimit (0, n, meta.samplePosition);
        for (; ei < nev && ev[(size_t) ei].offset <= at; ++ei) { renderTo (ev[(size_t) ei].offset); playStep (ev[(size_t) ei]); }
        renderTo (at);
        const auto m = meta.getMessage();
        if (m.isNoteOn()) engine.noteOn (m.getNoteNumber(), m.getVelocity());
        else if (m.isNoteOff()) engine.noteOff (m.getNoteNumber());
        else if (m.isPitchWheel()) engine.pitchBend ((float) (m.getPitchWheelValue() - 8192) / 8192.0f);
        else if (m.isSustainPedalOn()) engine.sustainPedal (true);
        else if (m.isSustainPedalOff()) engine.sustainPedal (false);
        else if (m.isAllNotesOff() || m.isAllSoundOff()) engine.allNotesOff();
    }
    for (; ei < nev; ++ei) { renderTo (ev[(size_t) ei].offset); playStep (ev[(size_t) ei]); }
    renderTo (n);
}

void SqrtSamplerProcessor::getStateInformation (juce::MemoryBlock& destData)
{
    auto state = apvts.copyState();
    juce::ValueTree smp ("SAMPLE");
    smp.setProperty ("name", sampleName, nullptr);
    smp.setProperty ("rate", source->rate, nullptr);
    // the source audio travels with the project, as 16-bit PCM
    const auto& mono = source->mono;
    juce::MemoryBlock pcm (mono.size() * 2);
    auto* d = static_cast<juce::int16*> (pcm.getData());
    for (size_t i = 0; i < mono.size(); ++i)
        d[i] = (juce::int16) juce::jlimit (-32768, 32767, (int) std::lround (mono[i] * 32767.0f));
    smp.setProperty ("pcm16", juce::var (pcm), nullptr);
    juce::StringArray marks;
    for (float f : manualSlices) marks.add (juce::String (f, 6));
    smp.setProperty ("manualSlices", marks.joinIntoString (","), nullptr);
    juce::StringArray reg;
    for (float f : regularMarks) reg.add (juce::String (f, 6));
    smp.setProperty ("regularSlices", reg.joinIntoString (","), nullptr);
    auto list = [] (const std::vector<float>& v)
    {
        juce::StringArray a;
        for (float f : v) a.add (juce::String (f, 8));
        return a.joinIntoString (",");
    };
    smp.setProperty ("autoSlices", list (autoMarks), nullptr);
    // chop ENDs, per slice mode (Auto | Regular | Manual), -1 = up to the next chop
    smp.setProperty ("chopEnds", list (chopEnds[0]) + "|" + list (chopEnds[1]) + "|" + list (chopEnds[2]), nullptr);
    // GENERATE: "type chop pitch stretch reverse" per step, ";"-separated
    juce::StringArray steps;
    if (pattern != nullptr)
        for (const auto& st : *pattern)
            steps.add (juce::String ((int) st.type) + " " + juce::String (st.chop) + " " + juce::String (st.pitch) + " "
                       + juce::String (st.stretch ? 1 : 0) + " " + juce::String (st.reverse ? 1 : 0));
    smp.setProperty ("pattern", steps.joinIntoString (";"), nullptr);
    smp.setProperty ("genSeed", juce::String ((juce::int64) genSeed), nullptr);
    smp.setProperty ("patternEdited", patEdited, nullptr);
    smp.setProperty ("generateOpen", genPanelOpen, nullptr);
    // per-slice settings: pitch reverse stretch speed length, per slice ";"-separated
    auto setText = [] (const sqs::SliceSettings& s)
    {
        return juce::String (s.pitch) + " " + juce::String (s.reverse ? 1 : 0) + " " + juce::String (s.stretch ? 1 : 0) + " "
             + juce::String (s.speed, 4) + " " + juce::String (s.grainMs, 2);
    };
    juce::StringArray sets;
    for (const auto& st : sliceSet) sets.add (setText (st));
    smp.setProperty ("sliceSettings", sets.joinIntoString (";"), nullptr);
    smp.setProperty ("groupSettings", setText (groupSet), nullptr);
    smp.setProperty ("selectedSlice", selectedSlice.load(), nullptr);
    state.removeChild (state.getChildWithName ("SAMPLE"), nullptr);
    state.appendChild (smp, nullptr);
    if (auto xml = state.createXml())
        copyXmlToBinary (*xml, destData);
}

void SqrtSamplerProcessor::setStateInformation (const void* data, int sizeInBytes)
{
    auto xml = getXmlFromBinary (data, sizeInBytes);
    if (xml == nullptr) return;
    auto state = juce::ValueTree::fromXml (*xml);
    if (! state.isValid()) return;
    auto smp = state.getChildWithName ("SAMPLE");
    if (smp.isValid())
    {
        state.removeChild (smp, nullptr);
        apvts.replaceState (state);
        if (auto* mb = smp["pcm16"].getBinaryData(); mb != nullptr && mb->getSize() >= 2)
        {
            sqs::SourceAudio src;
            src.rate = (double) smp["rate"];
            const auto* d = static_cast<const juce::int16*> (mb->getData());
            src.mono.resize (mb->getSize() / 2);
            for (size_t i = 0; i < src.mono.size(); ++i) src.mono[i] = (float) d[i] / 32767.0f;
            setSource (std::move (src), smp["name"].toString());
        }
        manualSlices.clear();
        for (auto& t : juce::StringArray::fromTokens (smp["manualSlices"].toString(), ",", ""))
            if (t.isNotEmpty()) manualSlices.push_back (t.getFloatValue());
        regularMarks.clear();
        for (auto& t : juce::StringArray::fromTokens (smp["regularSlices"].toString(), ",", ""))
            if (t.isNotEmpty()) regularMarks.push_back (t.getFloatValue());
        auto parseList = [] (const juce::String& text)
        {
            std::vector<float> v;
            for (auto& t : juce::StringArray::fromTokens (text, ",", ""))
                if (t.trim().isNotEmpty()) v.push_back (t.getFloatValue());
            return v;
        };
        autoMarks = parseList (smp["autoSlices"].toString());
        const auto ends = juce::StringArray::fromTokens (smp["chopEnds"].toString(), "|", "");
        for (int m = 0; m < 3; ++m)
            chopEnds[(size_t) m] = parseList (ends[m]);
        genSeed = (uint32_t) smp.getProperty ("genSeed", "1").toString().getLargeIntValue();
        if (genSeed == 0) genSeed = 1;
        genPanelOpen = (bool) smp.getProperty ("generateOpen", false);
        std::vector<sqs::SeqStep> steps;
        for (auto& t : juce::StringArray::fromTokens (smp["pattern"].toString(), ";", ""))
        {
            auto v = juce::StringArray::fromTokens (t, " ", "");
            v.removeEmptyStrings();
            if (v.size() < 5) continue;
            sqs::SeqStep st;
            st.type = (sqs::StepType) juce::jlimit (0, 2, v[0].getIntValue());
            st.chop = (int16_t) juce::jlimit (0, 999, v[1].getIntValue());
            st.pitch = (int8_t) juce::jlimit (-24, 24, v[2].getIntValue());
            st.stretch = v[3].getIntValue() != 0;
            st.reverse = v[4].getIntValue() != 0;
            steps.push_back (st);
        }
        const bool edited = (bool) smp.getProperty ("patternEdited", false) && ! steps.empty();
        auto parseSet = [] (const juce::String& text)
        {
            sqs::SliceSettings s;
            auto v = juce::StringArray::fromTokens (text, " ", "");
            v.removeEmptyStrings();
            if (v.size() >= 5)
            {
                s.pitch = v[0].getIntValue(); s.reverse = v[1].getIntValue() != 0; s.stretch = v[2].getIntValue() != 0;
                s.speed = v[3].getFloatValue(); s.grainMs = v[4].getFloatValue();
            }
            return s;
        };
        sliceSet.clear();
        for (auto& t : juce::StringArray::fromTokens (smp["sliceSettings"].toString(), ";", ""))
            if (t.trim().isNotEmpty()) sliceSet.push_back (parseSet (t));
        groupSet = smp.hasProperty ("groupSettings") ? parseSet (smp["groupSettings"].toString()) : readSet();
        selectedSlice.store ((int) smp.getProperty ("selectedSlice", 0));
        lastAffect = getI (apvts, "affect");     // the knobs already hold what was saved
        lastSliceCount = getI (apvts, "slices");
        rebuildSample (false);
        publishSliceSet();
        regenerate();
        if (edited)
        {
            steps.resize ((size_t) sqs::kMaxSteps);
            pattern = std::make_shared<const std::vector<sqs::SeqStep>> (std::move (steps));
            patEdited = true;
            publishPattern();
        }
    }
    else
    {
        apvts.replaceState (state);
        lastAffect = getI (apvts, "affect");
        rebuildSample (false);
        regenerate();
    }
    // the host's undo history starts again from this state
    history.clear();
    historyOrder.clear();
    editStep = getI (apvts, "edits");
    remember (editStep);
}

juce::AudioProcessorEditor* SqrtSamplerProcessor::createEditor() { return new SqrtSamplerEditor (*this); }

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new SqrtSamplerProcessor(); }
