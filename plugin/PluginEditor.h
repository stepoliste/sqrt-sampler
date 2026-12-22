#pragma once
#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_gui_basics/juce_gui_basics.h>
#include "PluginProcessor.h"
#include "RetroWidgets.h"
#include "WaveformView.h"
#include "GenerateView.h"
#include <array>
#include <memory>
#include <vector>

// One-bit classic Mac editor, same style as Sqrt machine: a window title bar, a top bar
// (load, sample name and info), the waveform and rows of titled panels.
// Everything is laid out at design size and scaled as a whole.
class SqrtSamplerEditor : public juce::AudioProcessorEditor,
                          public juce::FileDragAndDropTarget,
                          private juce::Timer
{
public:
    explicit SqrtSamplerEditor (SqrtSamplerProcessor&);
    ~SqrtSamplerEditor() override;

    void paint (juce::Graphics&) override;
    void resized() override;
    bool isInterestedInFileDrag (const juce::StringArray&) override { return true; }
    void fileDragEnter (const juce::StringArray&, int, int) override { setDropHighlight (true); }
    void fileDragExit (const juce::StringArray&) override { setDropHighlight (false); }
    void filesDropped (const juce::StringArray& files, int, int) override;

    static constexpr int designWidth = 1100;
    static constexpr int designHeight = 584;     // GENERATE closed
    static constexpr int expandedHeight = 776;   // GENERATE open
    void setGenerateOpen (bool open);
    bool generateOpen() const { return genOpen; }

private:
    struct Content : public juce::Component
    {
        explicit Content (SqrtSamplerEditor& e) : owner (e) {}
        void paint (juce::Graphics&) override;
        SqrtSamplerEditor& owner;
    };

    struct Item
    {
        juce::Component* first = nullptr;
        juce::Component* second = nullptr;   // stacked choice
        float units = 1.0f;
        bool choice = false;
    };
    struct PanelRow
    {
        Panel* panel;
        std::vector<Item> items;
    };

    void timerCallback() override;
    void buildRows();
    void layoutRow (std::vector<PanelRow>& row, int y, int height);
    void layoutTop();
    void openChooser();
    void setDropHighlight (bool on);
    void buildGenerate();
    void layoutGenerate();

    template <typename T, typename... Args>
    T& make (Args&&... args);
    ValueBox& knob (const char* id, const char* label);
    ToggleBox& toggle (const char* id, const char* label);
    ChoiceBox& choice (const char* id, const char* label);
    Panel& panel (const char* title, bool inverted = false);
    juce::RangedAudioParameter& param (const char* id);

    SqrtSamplerProcessor& proc;
    retro::LookAndFeel lookAndFeel;
    Content content { *this };
    std::vector<std::unique_ptr<juce::Component>> owned;

    Panel* wavePanel = nullptr;
    WaveformView* wave = nullptr;
    RetroButton* loadButton = nullptr;
    RetroButton* normalTab = nullptr;
    RetroButton* chopTab = nullptr;
    RetroButton* stretchTab = nullptr;
    RetroButton* holdTab = nullptr;
    Panel* playPanel = nullptr;
    Panel* slicePanel = nullptr;
    Panel* stretchPanel = nullptr;
    std::vector<juce::Component*> playControls, loopControls, pingPongControls, sliceControls, grainControls, hardControls,
                                  autoControls, regularControls;
    std::vector<PanelRow> rows[3];

    // GENERATE
    DisclosureButton* genDisclosure = nullptr;
    Panel* genPanel = nullptr;
    StepGrid* grid = nullptr;
    RetroButton* generateButton = nullptr;
    std::vector<std::pair<juce::Component*, float>> genItems;   // controls row: component, width units
    std::vector<juce::Component*> genChoices;
    bool genOpen = false;
    juce::String shownGenStatus, shownHover;

    juce::Rectangle<int> nameBox, infoArea;
    juce::String shownName, shownInfo;
    bool dropHighlight = false;

    std::unique_ptr<juce::FileChooser> chooser;
    std::unique_ptr<juce::TooltipWindow> tooltips;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (SqrtSamplerEditor)
};
