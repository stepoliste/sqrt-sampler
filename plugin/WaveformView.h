#pragma once
#include <juce_gui_basics/juce_gui_basics.h>
#include "PluginProcessor.h"

// The 8-bit sample as it sits in chip RAM, drawn in one bit, with markers, slices,
// playing DMA segments and grains (inverted) and the stretch cursor.
//   Everywhere       : hold the left button on the wave and move down / up to zoom in / out
//                      around the pointer (sideways scrolls while zooming), the wheel zooms too,
//                      double-click shows the whole sample again
//   Normal           : drag the LOOP / END flags (above the wave) and the S flag (inside it);
//                      click the wave to set Start (stretch off)
//   Stretch on       : click / drag the wave sideways to move the cursor of the playing voices
//   Chop             : click a chop to select it (Affect = Single: the knobs edit that chop);
//                      double-click on the wave adds a chop, on a chop line deletes it (right-click
//                      too); drag the chop lines; drag the END flag of the selected chop
//                      (double-click puts it back); double-click above the wave shows it all
//   Chop + Auto      : also drag the dotted threshold line up and down
class WaveformView : public juce::Component, private juce::Timer
{
public:
    explicit WaveformView (SqrtSamplerProcessor&);
    ~WaveformView() override;

    void paint (juce::Graphics&) override;
    void resized() override { peaksFor = nullptr; }
    void mouseDown (const juce::MouseEvent&) override;
    void mouseDrag (const juce::MouseEvent&) override;
    void mouseUp (const juce::MouseEvent&) override;
    void mouseDoubleClick (const juce::MouseEvent&) override;
    void mouseMove (const juce::MouseEvent&) override;
    void mouseWheelMove (const juce::MouseEvent&, const juce::MouseWheelDetails&) override;

    // visible part of the sample, as fractions (whole sample = 0, 1)
    float viewStart() const { return view0; }
    float viewLength() const { return viewLen; }
    void  setView (float start, float length);

    static constexpr int bandHeight = 14;   // marker band above the wave, hint line below

private:
    enum class Drag { None, Cursor, Start, LoopStart, LoopEnd, Marker, ChopStart, ChopEnd, Threshold, Zoom };

    void timerCallback() override { repaint(); }
    juce::Rectangle<float> plotArea() const;   // frame of the plot
    juce::Rectangle<float> waveArea() const;   // where the wave is drawn
    float xToFrac (float x) const;
    float fracToX (float f) const;
    bool  visibleX (float x) const;
    void  buildPeaks();
    void  drawWave (juce::Graphics&, float x0, float x1) const;
    // flags: a labelled box hanging off a marker line, right of it (or left, for END)
    juce::Rectangle<float> flagRect (float x, const juce::String& text, bool leftOfLine, float y) const;
    void  flag (juce::Graphics&, juce::Rectangle<float> box, const juce::String& text, bool inverted) const;
    juce::Rectangle<float> startFlag() const;
    juce::Rectangle<float> loopFlag() const;
    juce::Rectangle<float> endFlag() const;
    bool  loopShown() const;

    Drag  whatIsAt (juce::Point<float> p, int& markerIndex) const;
    bool  manualEditing() const;
    bool  chopStartEditing() const;   // Regular and Auto: the chop lines can be dragged
    juce::Rectangle<float> chopEndFlag() const;
    float chopEndX() const;           // END of the selected chop, -1 if none
    bool  autoSlicing() const;
    float thresholdY (bool upper) const;
    void  beginParam (const char* id);
    void  setParam (const char* id, float value);
    void  endParam();
    void  zoomAround (float anchorFrac, float anchorX, float newLength);
    float minViewLength() const;
    void  clampView();

    SqrtSamplerProcessor& proc;
    std::vector<std::pair<float, float>> peaks;
    const sqs::AmigaSample* peaksFor = nullptr;
    int peaksWidth = 0;
    float peaksView0 = -1.0f, peaksViewLen = -1.0f;
    float view0 = 0.0f, viewLen = 1.0f;

    Drag drag = Drag::None;
    Drag clickAction = Drag::None;   // a press on the wave: a click (no movement) does this
    bool pressPending = false;
    juce::Point<float> pressAt;
    float zoomLen0 = 1.0f, zoomAnchor = 0.0f;
    int dragMarker = -1;
    float grabDx = 0.0f;   // marker line minus mouse x when a flag was grabbed
    juce::RangedAudioParameter* gestureParam = nullptr;
};
