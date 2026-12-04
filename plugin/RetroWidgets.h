#pragma once
// One-bit "classic Mac" widgets: black ink on white paper, Chicago everywhere.
// Same look as the Sqrt machine plugin.
#include <juce_gui_basics/juce_gui_basics.h>
#include <juce_audio_processors/juce_audio_processors.h>
#include <functional>
#include <memory>

namespace retro
{
inline const juce::Colour ink { 0xff000000 };
inline const juce::Colour paper { 0xffffffff };
inline const juce::Colour faint { 0xff9a9a9a };

juce::Typeface::Ptr typeface();
juce::Font font (float height);

void stripes (juce::Graphics& g, juce::Rectangle<int> area);
void shadowBox (juce::Graphics& g, juce::Rectangle<int> box, bool thickBorder = false);
void dottedLine (juce::Graphics& g, float x0, float y0, float x1, float y1);
juce::FillType dither();   // 50% checkerboard, for "grey" in one bit

class LookAndFeel : public juce::LookAndFeel_V4
{
public:
    LookAndFeel();
    juce::Typeface::Ptr getTypefaceForFont (const juce::Font&) override;
    juce::Font getPopupMenuFont() override { return font (12.0f); }
    void drawPopupMenuBackground (juce::Graphics&, int width, int height) override;
    void drawPopupMenuItem (juce::Graphics&, const juce::Rectangle<int>& area, bool isSeparator, bool isActive,
                            bool isHighlighted, bool isTicked, bool hasSubMenu, const juce::String& text,
                            const juce::String& shortcutKeyText, const juce::Drawable* icon,
                            const juce::Colour* textColour) override;
    int getPopupMenuBorderSize() override { return 2; }
    juce::Rectangle<int> getTooltipBounds (const juce::String& text, juce::Point<int> screenPos,
                                           juce::Rectangle<int> parentArea) override;
    void drawTooltip (juce::Graphics&, const juce::String& text, int width, int height) override;
};
} // namespace retro

// Bordered box with a pinstriped title bar, like a System 7 window.
class Panel : public juce::Component
{
public:
    Panel (juce::String title, bool invertedTitle = false);
    void paint (juce::Graphics&) override;
    void setInverted (bool shouldBeInverted);
    juce::Rectangle<int> headerSpace() const;   // free header area right of the title

    static constexpr int headerHeight = 16;

private:
    juce::String title;
    bool inverted;
};

// Label, number box, value bar. Drag up/down (shift = fine), double-click = default, wheel = nudge.
class ValueBox : public juce::Component, public juce::SettableTooltipClient
{
public:
    ValueBox (juce::RangedAudioParameter& param, juce::String label);
    void paint (juce::Graphics&) override;
    void mouseEnter (const juce::MouseEvent&) override { hover = true; repaint(); }
    void mouseExit (const juce::MouseEvent&) override { hover = false; repaint(); }
    void mouseDown (const juce::MouseEvent&) override;
    void mouseDrag (const juce::MouseEvent&) override;
    void mouseUp (const juce::MouseEvent&) override;
    void mouseDoubleClick (const juce::MouseEvent&) override;
    void mouseWheelMove (const juce::MouseEvent&, const juce::MouseWheelDetails&) override;

    static constexpr int preferredHeight = 44;

private:
    void setNormalised (float norm, bool asGesture);

    juce::RangedAudioParameter& param;
    juce::String label;
    juce::ParameterAttachment attachment;
    float value = 0.0f;
    float dragStartNorm = 0.0f, dragNorm = 0.0f;
    int lastDragY = 0;
    bool hover = false, dragging = false;
};

// Same footprint as a ValueBox, for a bool parameter: the box reads ON / OFF and inverts when on.
class ToggleBox : public juce::Component, public juce::SettableTooltipClient
{
public:
    ToggleBox (juce::RangedAudioParameter& param, juce::String label);
    void paint (juce::Graphics&) override;
    void mouseEnter (const juce::MouseEvent&) override { hover = true; repaint(); }
    void mouseExit (const juce::MouseEvent&) override { hover = false; repaint(); }
    void mouseDown (const juce::MouseEvent&) override;

private:
    juce::String label;
    juce::ParameterAttachment attachment;
    bool on = false, hover = false;
};

// Drop-down with a classic shadow. Either bound to a choice parameter or fires an action.
class ChoiceBox : public juce::Component, public juce::SettableTooltipClient
{
public:
    ChoiceBox (juce::RangedAudioParameter& param, juce::String label);   // bound
    ChoiceBox (juce::String label, juce::String placeholder, juce::StringArray items,
               std::function<void (int)> onPick);                       // action menu
    void paint (juce::Graphics&) override;
    void mouseDown (const juce::MouseEvent&) override;

    static constexpr int preferredHeight = 34;

private:
    juce::RangedAudioParameter* param = nullptr;
    std::unique_ptr<juce::ParameterAttachment> attachment;
    juce::String label, placeholder;
    juce::StringArray items;
    std::function<void (int)> onPick;
    int index = 0;
};

// Square-cornered push button; toggles draw inverted when on.
class RetroButton : public juce::Button
{
public:
    explicit RetroButton (juce::String buttonText, bool thickBorder = false);
    void paintButton (juce::Graphics&, bool highlighted, bool down) override;
    void bindToggle (juce::RangedAudioParameter& param);             // follows a bool parameter
    void bindChoice (juce::RangedAudioParameter& param, int index);  // radio button for one choice
    bool dim = false;                                                // drawn with a dotted border

private:
    bool thick;
    std::unique_ptr<juce::ParameterAttachment> attachment;
};
