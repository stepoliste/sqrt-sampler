#pragma once
// GENERATE: a step sequencer that plays the chops, synced to the host's beat position.
// The pattern is generated from the chops (in their original order at temperature 0, so the
// break plays as it was), then made more chaotic by the temperature: other chops, repeats,
// rests; each step can also get its own pitch, stretch and reverse. The pattern can be edited.
// Plain C++17, no JUCE.
#include <cstdint>
#include <vector>

namespace sqs {

enum class StepType : uint8_t { Rest = 0, Play = 1, Hold = 2 };   // Hold: the previous chop goes on

struct SeqStep {
    StepType type = StepType::Rest;
    int16_t chop = 0;          // which chop (0 = the first)
    int8_t  pitch = 0;         // semitones
    bool    stretch = false;
    bool    reverse = false;
    bool operator==(const SeqStep& o) const
    { return type == o.type && chop == o.chop && pitch == o.pitch && stretch == o.stretch && reverse == o.reverse; }
    bool operator!=(const SeqStep& o) const { return !(*this == o); }
};

constexpr int kMaxSteps = 64;

struct GenSettings {
    uint32_t seed = 1;
    float  temperature = 0.3f;    // 0 = the chops in order, 1 = chaos
    double stepBeats = 0.25;      // 1/16 = a quarter of a beat
    float  pitchChance = 0.2f;    // chance that a played step gets another pitch
    int    pitchRange = 12;       // semitones, up and down
    float  stretchChance = 0.2f;
    float  reverseChance = 0.1f;
};

// how many beats the whole sample lasts at this tempo, rounded to a power of two (1..256)
double estimateSampleBeats(double sampleSeconds, double bpm);

// chopStarts: where each chop starts, as a fraction of the sample's length (ascending)
std::vector<SeqStep> generatePattern(const GenSettings& g, const std::vector<double>& chopStarts,
                                     double sampleBeats, int steps = kMaxSteps);

// Turns the host's beat position into note-on / note-off events for one audio block.
class ChopSequencer {
public:
    struct Event {
        int offset = 0;           // sample in the block
        bool noteOn = false;      // false: note off
        SeqStep step;
        int index = 0;            // step index
    };
    void reset();
    // ppqStart: beat position of the block's first sample; returns the number of events written
    int process(double ppqStart, double ppqPerSample, int numSamples, const SeqStep* steps, int length,
                double stepBeats, float gate, Event* out, int maxOut);
    int  currentStep() const { return current_; }
    bool noteIsOn() const { return noteOn_; }

private:
    long long lastK_ = -0x7fffffffffffffffLL;
    double offPpq_ = -1.0, lastEnd_ = -1.0;
    int current_ = -1;
    bool noteOn_ = false;
};

} // namespace sqs
