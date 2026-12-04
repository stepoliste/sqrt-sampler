#pragma once
#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <array>
#include <atomic>
#include <deque>
#include <map>
#include <memory>
#include <vector>
#include "sampler_engine.h"
#include "chop_sequencer.h"

class SqrtSamplerProcessor : public juce::AudioProcessor,
                             private juce::Timer
{
public:
    SqrtSamplerProcessor();
    ~SqrtSamplerProcessor() override;

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override {}
    bool isBusesLayoutSupported (const BusesLayout& layouts) const override;
    void processBlock (juce::AudioBuffer<float>&, juce::MidiBuffer&) override;
    using juce::AudioProcessor::processBlock;

    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }

    const juce::String getName() const override { return "SQRT sampler"; }
    bool acceptsMidi() const override { return true; }
    bool producesMidi() const override { return false; }
    bool isMidiEffect() const override { return false; }
    double getTailLengthSeconds() const override { return 2.0; }

    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override { return "Default"; }
    void changeProgramName (int, const juce::String&) override {}

    void getStateInformation (juce::MemoryBlock& destData) override;
    void setStateInformation (const void* data, int sizeInBytes) override;

    // ---- message thread API (editor) ----
    bool loadSampleFile (const juce::File& file);
    juce::String getSampleName() const { return sampleName; }
    juce::String getSampleInfo() const;
    std::shared_ptr<const sqs::AmigaSample> getBuiltSample() const { return built; }
    std::shared_ptr<const std::vector<uint32_t>> getSlices() const { return slices; }
    // where each chop stops (words): its own END if moved, otherwise the next chop
    std::shared_ptr<const std::vector<uint32_t>> getSliceEnds() const { return sliceEnds; }
    bool chopEndMoved (int index) const;
    const std::vector<float>& getManualSlices() const { return manualSlices; }
    void addManualSlice (float fraction);
    int  moveManualSlice (int index, float fraction);   // returns the marker's new index
    void removeManualSlice (int index);
    void setCursor (float fraction);              // click on the waveform while stretching
    const sqs::EngineVis& getVis() const { return engine.vis(); }

    // Chop Regular / Auto: the chop starts can be dragged (double-click puts one back;
    // new STEPS, THRESHOLD or SENSITIVITY slice again from scratch)
    int  moveChopStart (int index, float fraction);      // returns the index
    void resetChopStart (int index);
    int  moveRegularSlice (int index, float fraction);   // returns the index
    void resetRegularSlice (int index);
    // every Chop mode: double-click adds a chop, double-click on a chop line deletes it
    void addChop (float fraction);
    void deleteChop (int index);
    // every Chop mode: each chop's END can be dragged (double-click: back to the next chop)
    void moveChopEnd (int index, float fraction);
    void resetChopEnd (int index);
    // the end of a drag on the markers: one step for the host (undo, saved state)
    void editFinished();
    // Chop, Affect = Single: PITCH, REVERSE, STRETCH, SPEED and LENGTH edit the selected slice
    bool affectSingle() const;
    int  getSelectedSlice() const { return selectedSlice.load(); }
    void selectSlice (int index);
    int  sliceAt (float fraction) const;           // slice under a waveform position, -1 if none

    // GENERATE: the chop sequencer
    std::shared_ptr<const std::vector<sqs::SeqStep>> getPattern() const { return pattern; }
    void setPatternStep (int index, const sqs::SeqStep& step);   // an edit by hand (editFinished() at mouse up)
    void generate();                                             // the GENERATE button: a new random seed
    bool patternEdited() const { return patEdited; }
    int  playingStep() const { return seqStep.load(); }          // -1 when the sequencer is stopped
    int  numChops() const { return slices != nullptr ? (int) slices->size() : 0; }
    int  genLength() const;                                      // steps that play: 8 .. 64
    bool generatePanelOpen() const { return genPanelOpen; }
    void setGeneratePanelOpen (bool open) { genPanelOpen = open; }

    bool  stretchOn() const;
    int   stretchMode() const;
    int   playMode() const;
    int   sliceMode() const;
    bool  loopOn() const;
    bool  pingPongOn() const;
    float paramValue (const char* id) const;

    juce::AudioProcessorValueTreeState apvts;
    static juce::AudioProcessorValueTreeState::ParameterLayout createLayout();

private:
    void timerCallback() override;
    void chopInserted (int mode, int index);       // keep ENDs, per-chop settings, selection and pattern aligned
    void chopRemoved (int mode, int index);
    std::vector<float>& editableMarks (int mode);  // Regular / Auto starts, filled from the chops if needed
    sqs::GenSettings genSettings() const;
    std::vector<double> chopStartFractions() const;
    double sampleBeats() const;
    void regenerate();                             // from the current settings and seed
    void publishPattern();
    void rebuildSample (bool keepVoices = false);
    void recomputeSlices();
    sqs::SliceSettings readSet() const;           // the per-slice parameters as they are now
    void loadSet (const sqs::SliceSettings&);     // ...written into the parameters
    void ensureSliceSet();
    void publishSliceSet();
    void syncAffect();
    sqs::BuildSettings currentBuildSettings() const;
    sqs::EngineParams readParams() const;
    void setSource (sqs::SourceAudio src, const juce::String& name);
    void publishSlices();
    void rebuildEnds();
    uint32_t fracToWord (float fraction) const;
    float wordToFrac (uint32_t word) const;
    static sqs::SourceAudio makeDefaultSource();

    // Host undo and saved state. Sample loads and marker edits are not parameters, so a host
    // that keeps its own copy of the state between parameter changes (Live) would bring back
    // an old one, after replacing the plugin and pressing cmd Z for example. Every such edit
    // therefore also steps the "edits" parameter: the host takes a fresh copy of the state, and
    // its undo of that step (the parameter going back) brings back the sample and markers as
    // they were at that step.
    struct Snapshot
    {
        std::shared_ptr<const sqs::SourceAudio> source;
        juce::String name;
        std::vector<float> manual, regular, autoMarks;
        std::array<std::vector<float>, 3> ends;
        std::shared_ptr<const std::vector<sqs::SeqStep>> pattern;
        uint32_t seed = 1;
        bool edited = false;
    };
    Snapshot takeSnapshot() const;
    void restoreSnapshot (const Snapshot&);
    void remember (int step);
    void markStateChanged();

    sqs::SamplerEngine engine;
    juce::AudioFormatManager formats;

    // message thread
    std::shared_ptr<const sqs::SourceAudio> source;
    juce::String sampleName { "built-in break" };
    sqs::BuildSettings lastBuild;
    bool buildValid = false;
    std::vector<float> manualSlices;
    std::vector<float> regularMarks;              // moved Regular slice starts (empty = equal steps)
    std::vector<float> autoMarks;                 // moved Auto chop starts (empty = as detected)
    std::array<std::vector<float>, 3> chopEnds;   // per slice mode, per chop: END (< 0 = the next chop)
    bool editPending = false;
    std::map<int, Snapshot> history;              // "edits" step -> sample and markers at that step
    std::deque<int> historyOrder;
    int editStep = 0;

    // GENERATE (message thread: pattern, seed; audio thread: sequencer)
    std::shared_ptr<const std::vector<sqs::SeqStep>> pattern, pendingPattern, playingPattern, retiredPattern;
    uint32_t genSeed = 1;
    bool patEdited = false, genPanelOpen = false, lastGenOn = false;
    struct GenKey
    {
        sqs::GenSettings g;
        std::vector<double> starts;
        double beats = 0.0;
        bool operator== (const GenKey& o) const
        {
            return g.seed == o.g.seed && g.temperature == o.g.temperature && g.stepBeats == o.g.stepBeats
                && g.pitchChance == o.g.pitchChance && g.pitchRange == o.g.pitchRange && g.stretchChance == o.g.stretchChance
                && g.reverseChance == o.g.reverseChance && starts == o.starts && beats == o.beats;
        }
    } lastGen;
    sqs::ChopSequencer sequencer;
    std::atomic<int> seqStep { -1 };
    std::atomic<double> hostBpm { 120.0 };
    bool seqRunning = false;
    double freePpq = 0.0;
    std::vector<sqs::SliceSettings> sliceSet;     // Affect = Single, one per slice
    sqs::SliceSettings groupSet;                  // the parameters as they were in Group mode
    std::atomic<int> selectedSlice { 0 };
    int lastAffect = 0;
    int lastSliceMode = -1, lastSliceCount = -1;
    float lastSensitivity = -1.0f, lastThreshold = 1.0f;

    // hand-over to the audio thread (message thread publishes, audio adopts,
    // old objects are released on the message thread)
    std::shared_ptr<const sqs::AmigaSample> built, pending, playing, retired;
    struct SlicePack { std::shared_ptr<const std::vector<uint32_t>> starts, ends; };
    std::shared_ptr<const std::vector<uint32_t>> slices, sliceEnds;
    std::shared_ptr<const SlicePack> pendingSlices, playingSlices, retiredSlices;
    std::shared_ptr<const std::vector<sqs::SliceSettings>> pendingSet, playingSet, retiredSet;
    std::atomic<bool> keepVoices { false };       // the pending sample is the same sound rebuilt

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (SqrtSamplerProcessor)
};
