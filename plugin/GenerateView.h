#pragma once
#include <juce_gui_basics/juce_gui_basics.h>
#include <functional>
#include "PluginProcessor.h"

// Classic Mac disclosure triangle with a label: opens and closes the GENERATE section.
class DisclosureButton : public juce::Component, public juce::SettableTooltipClient
{
public:
    explicit DisclosureButton (juce::String label);
    void paint (juce::Graphics&) override;
    void mouseDown (const juce::MouseEvent&) override { if (onClick) onClick(); }
    void setOpen (bool shouldBeOpen) { open = shouldBeOpen; repaint(); }
    std::function<void()> onClick;

private:
    juce::String label;
    bool open = false;
};

// The GENERATE pattern, one column per step:
//   CHOP    : click cycles play / hold (the chop goes on) / rest; drag up and down picks the chop
//             (the wheel too)
//   PITCH   : drag up and down (semitones), double-click = 0
//   STRETCH : click or paint across the steps
//   REVERSE : click or paint across the steps
// The step that plays is inverted.
class StepGrid : public juce::Component, public juce::SettableTooltipClient, private juce::Timer
{
public:
    explicit StepGrid (SqrtSamplerProcessor&);
    ~StepGrid() override;

    void paint (juce::Graphics&) override;
    void mouseDown (const juce::MouseEvent&) override;
    void mouseDrag (const juce::MouseEvent&) override;
    void mouseUp (const juce::MouseEvent&) override;
    void mouseDoubleClick (const juce::MouseEvent&) override;
    void mouseMove (const juce::MouseEvent&) override;
    void mouseExit (const juce::MouseEvent&) override;
    void mouseWheelMove (const juce::MouseEvent&, const juce::MouseWheelDetails&) override;

    juce::String hoverText() const;    // about the step under the mouse, for the strip above
    static constexpr int labelWidth = 64;

    enum class Lane { None, Header, Chop, Pitch, Stretch, Reverse };
    juce::Rectangle<float> laneRect (Lane) const;
    juce::Rectangle<float> cellRect (Lane, int step) const;

private:
    void timerCallback() override;
    Lane laneAt (float y) const;
    int  stepAt (float x) const;
    float cellWidth() const;
    void edit (int step, const std::function<void (sqs::SeqStep&)>& change);

    SqrtSamplerProcessor& proc;
    Lane dragLane = Lane::None;
    int dragStep = -1, lastPainted = -1;
    juce::Point<float> downAt;
    bool moved = false, paintValue = false;
    sqs::SeqStep orig;
    int hoverStep = -1;
    Lane hoverLane = Lane::None;
    int shownStep = -2, shownLength = 0;
    const void* shownPattern = nullptr;
};
