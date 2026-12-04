#include "RetroWidgets.h"
#include "BinaryData.h"
#include <cmath>

namespace retro
{
juce::Typeface::Ptr typeface()
{
    static juce::Typeface::Ptr face =
        juce::Typeface::createSystemTypefaceFor (BinaryData::ChicagoFLF_ttf, BinaryData::ChicagoFLF_ttfSize);
    return face;
}

juce::Font font (float height)
{
    return juce::Font (juce::FontOptions (typeface()).withHeight (height));
}

void stripes (juce::Graphics& g, juce::Rectangle<int> area)
{
    g.setColour (ink);
    for (int y = area.getY(); y < area.getBottom(); y += 2)
        g.fillRect (area.getX(), y, area.getWidth(), 1);
}

void shadowBox (juce::Graphics& g, juce::Rectangle<int> box, bool thickBorder)
{
    g.setColour (ink);
    g.fillRect (box.translated (2, 2));
    g.setColour (paper);
    g.fillRect (box);
    g.setColour (ink);
    g.drawRect (box, thickBorder ? 2 : 1);
}

void dottedLine (juce::Graphics& g, float x0, float y0, float x1, float y1)
{
    const float dash[] { 1.0f, 3.0f };
    g.drawDashedLine ({ x0, y0, x1, y1 }, dash, 2, 1.0f);
}

juce::FillType dither()
{
    static const juce::Image tile = []
    {
        juce::Image im (juce::Image::ARGB, 2, 2, true);
        im.setPixelAt (0, 0, ink);
        im.setPixelAt (1, 1, ink);
        return im;
    }();
    return juce::FillType (tile, juce::AffineTransform());
}

LookAndFeel::LookAndFeel()
{
    setColour (juce::PopupMenu::backgroundColourId, paper);
    setColour (juce::PopupMenu::textColourId, ink);
    setColour (juce::PopupMenu::highlightedBackgroundColourId, ink);
    setColour (juce::PopupMenu::highlightedTextColourId, paper);
    setColour (juce::TooltipWindow::backgroundColourId, paper);
    setColour (juce::TooltipWindow::textColourId, ink);
    setColour (juce::TooltipWindow::outlineColourId, ink);
}

juce::Typeface::Ptr LookAndFeel::getTypefaceForFont (const juce::Font&)
{
    return typeface();
}

void LookAndFeel::drawPopupMenuBackground (juce::Graphics& g, int width, int height)
{
    g.fillAll (paper);
    g.setColour (ink);
    g.drawRect (0, 0, width, height, 1);
}

void LookAndFeel::drawPopupMenuItem (juce::Graphics& g, const juce::Rectangle<int>& area, bool isSeparator,
                                     bool isActive, bool isHighlighted, bool isTicked, bool,
                                     const juce::String& text, const juce::String&, const juce::Drawable*,
                                     const juce::Colour*)
{
    if (isSeparator)
    {
        retro::dottedLine (g, (float) area.getX() + 4, (float) area.getCentreY(), (float) area.getRight() - 4,
                           (float) area.getCentreY());
        return;
    }

    if (isHighlighted && isActive)
    {
        g.setColour (ink);
        g.fillRect (area.reduced (1, 0));
    }
    g.setColour (isHighlighted && isActive ? paper : (isActive ? ink : faint));
    g.setFont (font (12.0f));
    if (isTicked)
        g.drawText (juce::String (juce::CharPointer_UTF8 ("\xe2\x9c\x93")), area.withWidth (18), juce::Justification::centred);
    g.drawText (text, area.withTrimmedLeft (20).withTrimmedRight (8), juce::Justification::centredLeft, true);
}

juce::Rectangle<int> LookAndFeel::getTooltipBounds (const juce::String& text, juce::Point<int> screenPos,
                                                    juce::Rectangle<int> parentArea)
{
    const int w = juce::GlyphArrangement::getStringWidthInt (font (12.0f), text) + 14;
    const int h = 20;
    return juce::Rectangle<int> (screenPos.x > parentArea.getCentreX() ? screenPos.x - (w + 12) : screenPos.x + 16,
                                 screenPos.y > parentArea.getCentreY() ? screenPos.y - (h + 6) : screenPos.y + 8, w, h)
        .constrainedWithin (parentArea);
}

void LookAndFeel::drawTooltip (juce::Graphics& g, const juce::String& text, int width, int height)
{
    g.fillAll (paper);
    g.setColour (ink);
    g.drawRect (0, 0, width, height, 1);
    g.setFont (font (12.0f));
    g.drawText (text, 7, 0, width - 14, height, juce::Justification::centredLeft, true);
}
} // namespace retro

// ---- Panel -----------------------------------------------------------------

Panel::Panel (juce::String t, bool invertedTitle) : title (std::move (t)), inverted (invertedTitle)
{
    setInterceptsMouseClicks (false, true);
}

void Panel::setInverted (bool shouldBeInverted)
{
    if (inverted != shouldBeInverted)
    {
        inverted = shouldBeInverted;
        repaint();
    }
}

juce::Rectangle<int> Panel::headerSpace() const
{
    const int titleW = juce::GlyphArrangement::getStringWidthInt (retro::font (12.0f), title) + 12;
    return { 18 + titleW + 8, 1, getWidth() - (18 + titleW + 8) - 4, headerHeight };
}

void Panel::paint (juce::Graphics& g)
{
    using namespace retro;
    auto r = getLocalBounds();

    g.setColour (paper);
    g.fillRect (r);
    g.setColour (ink);
    g.drawRect (r, 1);

    // title bar: pinstripes, a small grip box, the title in a box
    auto header = r.removeFromTop (headerHeight + 1).reduced (1, 1);
    stripes (g, header.reduced (2, 2).withTrimmedTop (1));
    g.fillRect (r.getX(), header.getBottom(), r.getWidth(), 1);

    auto grip = juce::Rectangle<int> (header.getX() + 3, header.getY() + 1, 9, header.getHeight() - 2);
    g.setColour (paper);
    g.fillRect (grip.expanded (2, 0));
    g.setColour (ink);
    g.drawRect (grip, 1);
    for (int y = grip.getY() + 2; y < grip.getBottom() - 1; y += 2)
        g.fillRect (grip.getX() + 2, y, grip.getWidth() - 4, 1);

    const int titleW = juce::GlyphArrangement::getStringWidthInt (font (12.0f), title) + 12;
    auto titleBox = juce::Rectangle<int> (grip.getRight() + 3, header.getY(), titleW, header.getHeight());
    g.setColour (inverted ? ink : paper);
    g.fillRect (titleBox);
    g.setColour (inverted ? paper : ink);
    g.setFont (font (12.0f));
    g.drawText (title, titleBox, juce::Justification::centred, false);
}

// ---- ValueBox --------------------------------------------------------------

ValueBox::ValueBox (juce::RangedAudioParameter& p, juce::String l)
    : param (p), label (std::move (l)),
      attachment (p, [this] (float v) { value = v; repaint(); }, nullptr)
{
    attachment.sendInitialUpdate();
    setTooltip (p.getName (64));
}

void ValueBox::paint (juce::Graphics& g)
{
    using namespace retro;
    const int w = getWidth();
    const int boxW = juce::jmin (w - 2, 52);
    const int x0 = (w - boxW) / 2;
    const bool invert = hover || dragging;

    g.setColour (ink);
    g.setFont (font (10.0f));
    g.drawText (label, 0, 0, w, 12, juce::Justification::centred, false);

    auto box = juce::Rectangle<int> (x0, 14, boxW, 18);
    g.setColour (invert ? ink : paper);
    g.fillRect (box);
    g.setColour (ink);
    g.drawRect (box, 1);
    g.setColour (invert ? paper : ink);
    g.setFont (font (12.0f));
    g.drawText (param.getCurrentValueAsText(), box.reduced (2, 0), juce::Justification::centred, false);

    // value bar: filled from the left, or from zero for bipolar ranges
    auto bar = juce::Rectangle<int> (x0, 36, boxW, 6);
    g.setColour (ink);
    g.drawRect (bar, 1);
    const auto range = param.getNormalisableRange();
    const float norm = param.convertTo0to1 (value);
    const auto inner = bar.reduced (1);
    if (range.start < 0.0f && range.end > 0.0f)
    {
        const float zero = range.convertTo0to1 (0.0f);
        const int zx = inner.getX() + juce::roundToInt (zero * (float) inner.getWidth());
        const int vx = inner.getX() + juce::roundToInt (norm * (float) inner.getWidth());
        g.fillRect (zx, bar.getY() - 1, 1, bar.getHeight() + 2);
        g.fillRect (juce::jmin (zx, vx), inner.getY(), juce::jmax (1, std::abs (vx - zx)), inner.getHeight());
    }
    else
    {
        g.fillRect (inner.withWidth (juce::roundToInt (norm * (float) inner.getWidth())));
    }
}

void ValueBox::setNormalised (float norm, bool asGesture)
{
    const float v = param.convertFrom0to1 (juce::jlimit (0.0f, 1.0f, norm));
    if (asGesture)
        attachment.setValueAsPartOfGesture (v);
    else
        attachment.setValueAsCompleteGesture (v);
}

void ValueBox::mouseDown (const juce::MouseEvent& e)
{
    dragging = true;
    dragNorm = dragStartNorm = param.convertTo0to1 (value);
    lastDragY = e.y;
    attachment.beginGesture();
    repaint();
}

void ValueBox::mouseDrag (const juce::MouseEvent& e)
{
    const float pixelsForFullRange = e.mods.isShiftDown() ? 1200.0f : 200.0f;
    dragNorm = juce::jlimit (0.0f, 1.0f, dragNorm + (float) (lastDragY - e.y) / pixelsForFullRange);
    lastDragY = e.y;
    setNormalised (dragNorm, true);
}

void ValueBox::mouseUp (const juce::MouseEvent&)
{
    attachment.endGesture();
    dragging = false;
    repaint();
}

void ValueBox::mouseDoubleClick (const juce::MouseEvent&)
{
    setNormalised (param.getDefaultValue(), false);
}

void ValueBox::mouseWheelMove (const juce::MouseEvent& e, const juce::MouseWheelDetails& wheel)
{
    const float steps = (float) param.getNumSteps();
    float delta = wheel.deltaY * (e.mods.isShiftDown() ? 0.02f : 0.1f);
    if (steps > 1.0f && steps < 200.0f)
        delta = (wheel.deltaY > 0 ? 1.0f : -1.0f) / (steps - 1.0f);
    setNormalised (param.convertTo0to1 (value) + delta, false);
}

// ---- ToggleBox -------------------------------------------------------------

ToggleBox::ToggleBox (juce::RangedAudioParameter& p, juce::String l)
    : label (std::move (l)),
      attachment (p, [this] (float v) { on = v > 0.5f; repaint(); }, nullptr)
{
    attachment.sendInitialUpdate();
    setTooltip (p.getName (64));
}

void ToggleBox::paint (juce::Graphics& g)
{
    using namespace retro;
    const int w = getWidth();
    const int boxW = juce::jmin (w - 2, 52);
    const int x0 = (w - boxW) / 2;

    g.setColour (ink);
    g.setFont (font (10.0f));
    g.drawText (label, 0, 0, w, 12, juce::Justification::centred, false);

    auto box = juce::Rectangle<int> (x0, 14, boxW, 18);
    g.setColour (on ? ink : paper);
    g.fillRect (box);
    g.setColour (ink);
    g.drawRect (box, 1);
    if (hover)
    {
        g.setColour (on ? paper : ink);
        g.drawRect (box.reduced (2), 1);
    }
    g.setColour (on ? paper : ink);
    g.setFont (font (12.0f));
    g.drawText (on ? "ON" : "OFF", box, juce::Justification::centred, false);
}

void ToggleBox::mouseDown (const juce::MouseEvent&)
{
    attachment.setValueAsCompleteGesture (on ? 0.0f : 1.0f);
}

// ---- ChoiceBox -------------------------------------------------------------

ChoiceBox::ChoiceBox (juce::RangedAudioParameter& p, juce::String l)
    : param (&p), label (std::move (l))
{
    if (auto* choice = dynamic_cast<juce::AudioParameterChoice*> (&p))
        items = choice->choices;
    attachment = std::make_unique<juce::ParameterAttachment> (
        p, [this] (float v) { index = juce::roundToInt (v); repaint(); }, nullptr);
    attachment->sendInitialUpdate();
    setTooltip (p.getName (64));
}

ChoiceBox::ChoiceBox (juce::String l, juce::String ph, juce::StringArray list, std::function<void (int)> pick)
    : label (std::move (l)), placeholder (std::move (ph)), items (std::move (list)), onPick (std::move (pick))
{
}

void ChoiceBox::paint (juce::Graphics& g)
{
    using namespace retro;
    int y = 0;
    if (label.isNotEmpty())
    {
        g.setColour (ink);
        g.setFont (font (10.0f));
        g.drawText (label, 0, 0, getWidth(), 12, juce::Justification::centredLeft, false);
        y = 13;
    }
    auto box = juce::Rectangle<int> (0, y, getWidth() - 3, getHeight() - y - 3);
    shadowBox (g, box);
    g.setFont (font (12.0f));
    const juce::String text = param != nullptr ? items[index] : placeholder;
    g.drawText (text, box.reduced (8, 0), juce::Justification::centredLeft, true);
}

void ChoiceBox::mouseDown (const juce::MouseEvent&)
{
    juce::PopupMenu menu;
    for (int i = 0; i < items.size(); ++i)
        menu.addItem (i + 1, items[i], true, param != nullptr && i == index);

    juce::Component::SafePointer<ChoiceBox> safe (this);
    menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (this).withMinimumWidth (getWidth()),
                        [safe] (int result)
                        {
                            if (safe == nullptr || result <= 0)
                                return;
                            if (safe->attachment != nullptr)
                                safe->attachment->setValueAsCompleteGesture ((float) (result - 1));
                            else if (safe->onPick)
                                safe->onPick (result - 1);
                        });
}

// ---- RetroButton -----------------------------------------------------------

RetroButton::RetroButton (juce::String buttonText, bool thickBorder) : juce::Button (buttonText), thick (thickBorder)
{
}

void RetroButton::bindToggle (juce::RangedAudioParameter& p)
{
    setClickingTogglesState (true);
    attachment = std::make_unique<juce::ParameterAttachment> (
        p, [this] (float v) { setToggleState (v > 0.5f, juce::dontSendNotification); }, nullptr);
    attachment->sendInitialUpdate();
    onClick = [this] { attachment->setValueAsCompleteGesture (getToggleState() ? 1.0f : 0.0f); };
}

void RetroButton::bindChoice (juce::RangedAudioParameter& p, int index)
{
    attachment = std::make_unique<juce::ParameterAttachment> (
        p, [this, index] (float v) { setToggleState (juce::roundToInt (v) == index, juce::dontSendNotification); }, nullptr);
    attachment->sendInitialUpdate();
    onClick = [this, index] { attachment->setValueAsCompleteGesture ((float) index); };
}

void RetroButton::paintButton (juce::Graphics& g, bool highlighted, bool down)
{
    using namespace retro;
    auto r = getLocalBounds();
    const bool on = getToggleState() || down;

    g.setColour (on ? ink : paper);
    g.fillRect (r);
    g.setColour (ink);
    if (dim && ! on)
    {
        const float x0 = 0.5f, y0 = 0.5f, x1 = (float) r.getWidth() - 0.5f, y1 = (float) r.getHeight() - 0.5f;
        dottedLine (g, x0, y0, x1, y0);
        dottedLine (g, x0, y1, x1, y1);
        dottedLine (g, x0, y0, x0, y1);
        dottedLine (g, x1, y0, x1, y1);
    }
    else
    {
        g.drawRect (r, thick ? 2 : 1);
    }
    if (highlighted && ! on)
        g.drawRect (r.reduced (thick ? 3 : 2), 1);

    g.setColour (on ? paper : ink);
    g.setFont (font (12.0f));
    g.drawText (getButtonText(), r, juce::Justification::centred, false);
}

