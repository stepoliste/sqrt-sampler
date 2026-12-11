#include "WaveformView.h"
#include "RetroWidgets.h"
#include <cmath>

using namespace retro;

WaveformView::WaveformView (SqrtSamplerProcessor& p) : proc (p)
{
    setOpaque (true);
    startTimerHz (30);
}

WaveformView::~WaveformView()
{
    stopTimer();
    endParam();
}

juce::Rectangle<float> WaveformView::plotArea() const
{
    return getLocalBounds().toFloat().withTrimmedTop ((float) bandHeight).withTrimmedBottom ((float) bandHeight);
}

juce::Rectangle<float> WaveformView::waveArea() const { return plotArea(); }

float WaveformView::xToFrac (float x) const
{
    const auto a = plotArea().reduced (1.0f, 0.0f);
    return juce::jlimit (0.0f, 1.0f, view0 + (x - a.getX()) / a.getWidth() * viewLen);
}

float WaveformView::fracToX (float f) const
{
    const auto a = plotArea().reduced (1.0f, 0.0f);
    return a.getX() + (f - view0) / viewLen * a.getWidth();
}

bool WaveformView::visibleX (float x) const
{
    const auto a = plotArea();
    return x >= a.getX() - 0.5f && x <= a.getRight() + 0.5f;
}

float WaveformView::minViewLength() const
{
    // at most zoomed in: 32 bytes across the plot
    auto s = proc.getBuiltSample();
    return s != nullptr ? juce::jmin (1.0f, 32.0f / (float) juce::jmax<size_t> (32, s->data.size())) : 1.0f;
}

void WaveformView::clampView()
{
    viewLen = juce::jlimit (minViewLength(), 1.0f, viewLen);
    view0 = juce::jlimit (0.0f, 1.0f - viewLen, view0);
}

void WaveformView::setView (float start, float length)
{
    view0 = start;
    viewLen = length;
    clampView();
    repaint();
}

void WaveformView::zoomAround (float anchorFrac, float anchorX, float newLength)
{
    // the point of the sample under the pointer stays under the pointer
    const float len = juce::jlimit (minViewLength(), 1.0f, newLength);
    const auto a = plotArea().reduced (1.0f, 0.0f);
    setView (anchorFrac - (anchorX - a.getX()) / a.getWidth() * len, len);
}

bool WaveformView::manualEditing() const  { return proc.playMode() == 1 && proc.sliceMode() == 2; }
bool WaveformView::chopStartEditing() const { return proc.playMode() == 1 && proc.sliceMode() <= 1; }
bool WaveformView::autoSlicing() const    { return proc.playMode() == 1 && proc.sliceMode() == 0; }

float WaveformView::thresholdY (bool upper) const
{
    const auto a = waveArea();
    const float amp = std::pow (10.0f, proc.paramValue ("thresh") / 20.0f);
    const float half = a.getHeight() * 0.5f - 2.0f;
    return a.getCentreY() + (upper ? -1.0f : 1.0f) * amp * half;
}

void WaveformView::buildPeaks()
{
    auto s = proc.getBuiltSample();
    peaks.clear();
    peaksFor = s.get();
    peaksView0 = view0;
    peaksViewLen = viewLen;
    const auto a = plotArea().reduced (1.0f, 0.0f);
    peaksWidth = juce::jmax (1, (int) a.getWidth());
    if (s == nullptr) return;
    const size_t n = s->data.size();
    const double b0 = (double) view0 * (double) n, perPixel = (double) viewLen * (double) n / (double) peaksWidth;
    peaks.resize ((size_t) peaksWidth, { 0.0f, 0.0f });
    for (int x = 0; x < peaksWidth; ++x)
    {
        size_t i0 = (size_t) (b0 + (double) x * perPixel);
        const size_t i1 = juce::jmax (i0 + 1, (size_t) (b0 + (double) (x + 1) * perPixel));
        if (i0 > 0) --i0;                        // join each column to the byte before: no gaps when zoomed
        int lo = 127, hi = -128;
        for (size_t i = i0; i < i1 && i < n; ++i)
        {
            lo = juce::jmin (lo, (int) s->data[i]);
            hi = juce::jmax (hi, (int) s->data[i]);
        }
        if (lo > hi) lo = hi = 0;
        peaks[(size_t) x] = { (float) lo / 128.0f, (float) hi / 128.0f };
    }
}

void WaveformView::drawWave (juce::Graphics& g, float x0, float x1) const
{
    const auto a = waveArea();
    const float mid = a.getCentreY(), half = a.getHeight() * 0.5f - 2.0f;
    const float left = plotArea().reduced (1.0f, 0.0f).getX();
    const int c0 = juce::jmax (0, (int) std::floor (x0 - left));
    const int c1 = juce::jmin ((int) peaks.size(), (int) std::ceil (x1 - left));
    for (int c = c0; c < c1; ++c)
    {
        const auto& pk = peaks[(size_t) c];
        const float top = mid - pk.second * half, bottom = mid - pk.first * half;
        g.fillRect (left + (float) c, top, 1.0f, juce::jmax (1.0f, bottom - top));
    }
}

juce::Rectangle<float> WaveformView::flagRect (float x, const juce::String& text, bool leftOfLine, float y) const
{
    const float w = (float) juce::GlyphArrangement::getStringWidthInt (font (10.0f), text) + 6.0f;
    auto box = juce::Rectangle<float> (leftOfLine ? x - w + 0.5f : x - 0.5f, y, w, (float) bandHeight - 2.0f);
    if (box.getRight() > (float) getWidth() - 1.0f) box.setX (x - w + 0.5f);   // keep it on screen
    if (box.getX() < 0.0f) box.setX (x - 0.5f);
    return box;
}

bool WaveformView::loopShown() const
{
    return proc.playMode() == 0 && proc.loopOn() && proc.paramValue ("notemode") < 0.5f;
}

juce::Rectangle<float> WaveformView::startFlag() const
{
    return flagRect (fracToX (proc.paramValue ("start")), "S", false, plotArea().getY() + 2.0f);
}

juce::Rectangle<float> WaveformView::loopFlag() const
{
    return flagRect (fracToX (proc.paramValue ("loopstart")), "LOOP", false, 1.0f);
}

juce::Rectangle<float> WaveformView::endFlag() const
{
    return flagRect (fracToX (proc.paramValue ("loopend")), "END", true, 1.0f);
}

float WaveformView::chopEndX() const
{
    auto s = proc.getBuiltSample();
    auto ends = proc.getSliceEnds();
    const int sel = proc.getSelectedSlice();
    if (proc.playMode() != 1 || s == nullptr || ends == nullptr || ! juce::isPositiveAndBelow (sel, (int) ends->size()))
        return -1.0f;
    return std::round (fracToX ((float) (*ends)[(size_t) sel] * 2.0f / (float) s->data.size()));
}

juce::Rectangle<float> WaveformView::chopEndFlag() const
{
    return flagRect (chopEndX(), "END", true, 1.0f);
}

void WaveformView::flag (juce::Graphics& g, juce::Rectangle<float> box, const juce::String& text, bool inverted) const
{
    g.setColour (inverted ? ink : paper);
    g.fillRect (box);
    g.setColour (ink);
    g.drawRect (box, 1.0f);
    g.setColour (inverted ? paper : ink);
    g.setFont (font (10.0f));
    g.drawText (text, box, juce::Justification::centred, false);
}

void WaveformView::paint (juce::Graphics& g)
{
    g.fillAll (paper);
    auto s = proc.getBuiltSample();
    const auto a = plotArea();
    clampView();                       // a new (shorter) sample: keep the view valid
    if (s.get() != peaksFor || peaksWidth != (int) a.reduced (1.0f, 0.0f).getWidth()
        || peaksView0 != view0 || peaksViewLen != viewLen)
        buildPeaks();

    const bool trigger = proc.playMode() == 1;
    const bool stretch = proc.stretchOn();
    const bool single = trigger && proc.affectSingle();
    const auto ends = proc.getSliceEnds();
    const int smode = proc.stretchMode();
    const auto wa = waveArea();
    const float mid = wa.getCentreY();

    g.setColour (ink);
    g.drawRect (a, 1.0f);

    if (s == nullptr)
    {
        g.setFont (font (12.0f));
        g.drawText ("Drop a sample here or press LOAD", a, juce::Justification::centred, false);
        return;
    }

    const auto sl = proc.getSlices();
    const float total = (float) s->data.size();
    const int selected = proc.getSelectedSlice();
    auto sliceX = [&] (size_t i) { return std::round (fracToX ((float) (*sl)[i] * 2.0f / total)); };
    auto sliceEndX = [&] (size_t i)
    {
        if (ends != nullptr && i < ends->size()) return std::round (fracToX ((float) (*ends)[i] * 2.0f / total));
        return i + 1 < sl->size() ? sliceX (i + 1) : fracToX (1.0f);
    };

    const float startX = fracToX (proc.paramValue ("start"));
    const float loopX0 = fracToX (proc.paramValue ("loopstart")), loopX1 = fracToX (proc.paramValue ("loopend"));
    const auto& vis = proc.getVis();
    {
        // everything inside the frame is clipped to it (zoomed views)
        juce::Graphics::ScopedSaveState clip (g);
        g.reduceClipRegion (a.toNearestInt());

        // loop band (Normal)
        if (loopShown())
        {
            g.setFillType (dither());
            g.fillRect (juce::Rectangle<float> (loopX0, a.getY() + 1.0f, juce::jmax (1.0f, loopX1 - loopX0), 4.0f));
            g.fillRect (juce::Rectangle<float> (loopX0, a.getBottom() - 5.0f, juce::jmax (1.0f, loopX1 - loopX0), 4.0f));
            g.setColour (ink);
            dottedLine (g, loopX0 + 0.5f, a.getY(), loopX0 + 0.5f, a.getBottom());
            dottedLine (g, loopX1 - 0.5f, a.getY(), loopX1 - 0.5f, a.getBottom());
        }
        else if (proc.playMode() == 0 && proc.paramValue ("loopend") < 0.999f)
        {
            // END without a loop: the sample stops there, what follows is not played
            g.setColour (ink);
            dottedLine (g, loopX1 - 0.5f, a.getY(), loopX1 - 0.5f, a.getBottom());
            g.setFillType (dither());
            g.fillRect (juce::Rectangle<float> (loopX1, a.getY() + 1.0f, juce::jmax (0.0f, a.getRight() - loopX1), 4.0f));
            g.fillRect (juce::Rectangle<float> (loopX1, a.getBottom() - 5.0f, juce::jmax (0.0f, a.getRight() - loopX1), 4.0f));
        }
        // the selected chop, from its start to its END, banded like the loop
        if (trigger && sl != nullptr && juce::isPositiveAndBelow (selected, (int) sl->size()))
        {
            const float x0 = sliceX ((size_t) selected), x1 = sliceEndX ((size_t) selected);
            g.setFillType (dither());
            g.fillRect (juce::Rectangle<float> (x0, a.getY() + 1.0f, juce::jmax (1.0f, x1 - x0), 4.0f));
            g.fillRect (juce::Rectangle<float> (x0, a.getBottom() - 5.0f, juce::jmax (1.0f, x1 - x0), 4.0f));
        }

        // the wave
        g.setColour (ink);
        dottedLine (g, a.getX() + 2.0f, mid, a.getRight() - 2.0f, mid);
        drawWave (g, a.getX(), a.getRight());

        // DMA blocks being played while stretching: inverted, like a selection
        for (int c = 0; c < 4; ++c)
        {
            const float s0 = vis.ch[c].segStart.load(), s1 = vis.ch[c].segEnd.load();
            if (s0 < 0.0f || s1 <= s0) continue;
            auto seg = juce::Rectangle<float> (fracToX (s0), wa.getY() + 1.0f, juce::jmax (2.0f, fracToX (s1) - fracToX (s0)), wa.getHeight() - 2.0f);
            if (vis.ch[c].weight.load() >= 0.3f)
            {
                juce::Graphics::ScopedSaveState state (g);
                g.reduceClipRegion (seg.toNearestInt());
                g.setColour (ink);
                g.fillRect (seg);
                g.setColour (paper);
                drawWave (g, seg.getX(), seg.getRight());
            }
            else
            {
                g.setColour (ink);
                g.drawRect (seg, 1.0f);
            }
        }

        // chop lines: draggable ones are thick
        if (trigger && sl != nullptr)
        {
            const bool manual = manualEditing(), movable = chopStartEditing();
            g.setColour (ink);
            for (size_t i = 0; i < sl->size(); ++i)
            {
                const float x = sliceX (i);
                if ((manual && i > 0) || movable)
                    g.fillRect (x - 0.5f, a.getY(), 2.0f, a.getHeight());
                else
                    g.fillRect (x, a.getY(), 1.0f, a.getHeight());
            }
            // a moved END of the selected chop: dashed line
            if (proc.chopEndMoved (selected))
            {
                const float ex = sliceEndX ((size_t) selected) - 0.5f;
                const float dash[] { 3.0f, 2.0f };
                g.drawDashedLine ({ ex, a.getY(), ex, a.getBottom() }, dash, 2, 2.0f);
            }
        }
        if (trigger && autoSlicing())
        {
            g.setColour (ink);
            const float dash[] { 4.0f, 3.0f };
            for (bool up : { true, false })
            {
                const float y = thresholdY (up);
                g.drawDashedLine ({ a.getX() + 1.0f, y, a.getRight() - 1.0f, y }, dash, 2, 1.0f);
            }
            const juce::String t = "THR " + juce::String (proc.paramValue ("thresh"), 1) + " dB";
            const float w = (float) juce::GlyphArrangement::getStringWidthInt (font (10.0f), t) + 8.0f;
            auto box = juce::Rectangle<float> (a.getRight() - w - 4.0f, thresholdY (true) - 13.0f, w, 12.0f);
            if (box.getY() < a.getY() + 1.0f) box.setY (a.getY() + 1.0f);
            g.setColour (paper);
            g.fillRect (box);
            g.setColour (ink);
            g.drawRect (box, 1.0f);
            g.setFont (font (10.0f));
            g.drawText (t, box, juce::Justification::centred, false);
        }
        if (! trigger)
        {
            g.setColour (ink);
            g.fillRect (startX, a.getY(), 1.0f, a.getHeight());
        }

        // playheads: ink line with paper edges, visible on both the wave and inverted blocks
        for (int c = 0; c < 4; ++c)
        {
            const float p = vis.ch[c].play.load();
            if (p < 0.0f) continue;
            const float x = std::round (fracToX (p));
            g.setColour (paper);
            g.fillRect (x - 1.0f, a.getY() + 1.0f, 3.0f, a.getHeight() - 2.0f);
            g.setColour (ink);
            g.fillRect (x, a.getY() + 1.0f, 1.0f, a.getHeight() - 2.0f);
        }

        // grains: the part of the wave each grain reads is inverted (at least 3 px wide),
        // with its read head as a thin paper line
        for (int v = 0; v < 4; ++v)
        {
            const int ng = juce::jmin (vis.vo[v].grains.load(), sqs::EngineVis::kMaxGrains);
            for (int k = 0; k < ng; ++k)
            {
                float gx0 = fracToX (vis.vo[v].gStart[k].load()), gx1 = fracToX (vis.vo[v].gEnd[k].load());
                if (gx1 - gx0 < 3.0f) { const float c = 0.5f * (gx0 + gx1); gx0 = c - 1.5f; gx1 = c + 1.5f; }
                auto span = juce::Rectangle<float> (gx0, wa.getY() + 1.0f, gx1 - gx0, wa.getHeight() - 2.0f);
                {
                    juce::Graphics::ScopedSaveState state (g);
                    g.reduceClipRegion (span.getSmallestIntegerContainer());
                    g.setColour (ink);
                    g.fillRect (span);
                    g.setColour (paper);
                    drawWave (g, span.getX(), span.getRight());
                }
                const float rx = std::round (fracToX (vis.vo[v].gRead[k].load()));
                if (rx > gx0 + 1.0f && rx < gx1 - 1.0f)
                {
                    g.setColour (paper);
                    g.fillRect (rx, span.getY() + 2.0f, 1.0f, span.getHeight() - 4.0f);
                }
            }
        }

        // stretch cursor: thick bar through the wave, arrow at the bottom
        for (int v = 0; v < 4; ++v)
        {
            const float cur = vis.vo[v].cursor.load();
            if (cur < 0.0f) continue;
            const float x = std::round (fracToX (cur));
            g.setColour (ink);
            g.fillRect (x - 1.0f, a.getY(), 3.0f, a.getHeight());
            g.setColour (paper);
            g.fillRect (x, a.getY() + 2.0f, 1.0f, a.getHeight() - 4.0f);
            juce::Path tri;
            tri.addTriangle (x - 6.0f, a.getBottom(), x + 7.0f, a.getBottom(), x + 0.5f, a.getBottom() - 8.0f);
            g.setColour (ink);
            g.fillPath (tri);
        }
    }

    // flags (only for markers in view)
    if (trigger && sl != nullptr)
    {
        float labelEnd = -1000.0f;
        for (size_t i = 0; i < sl->size(); ++i)
        {
            const float x = sliceX (i);
            if (! visibleX (x)) continue;
            const juce::String label ((int) i + 1);
            const bool sel = (int) i == selected;
            if (x >= labelEnd || sel)   // dense slices: skip numbers that would overlap
            {
                flag (g, flagRect (x, label, false, 1.0f), label, sel);
                labelEnd = x + (float) juce::GlyphArrangement::getStringWidthInt (font (10.0f), label) + 8.0f;
            }
        }
        // END of the selected chop, hanging left of its line
        if (const float ex = chopEndX(); ex >= 0.0f && visibleX (ex))
            flag (g, chopEndFlag(), "END", drag == Drag::ChopEnd || proc.chopEndMoved (selected));
    }
    else if (! trigger)
    {
        if (loopShown() && visibleX (loopX0)) flag (g, loopFlag(), "LOOP", drag == Drag::LoopStart);
        // END: where the sample stops, with or without the loop (in negative once moved)
        if (visibleX (loopX1)) flag (g, endFlag(), "END", drag == Drag::LoopEnd || proc.paramValue ("loopend") < 0.999f);
        if (visibleX (startX)) flag (g, startFlag(), "S", true);
    }

    // state line (right) and hint (left, in the space that is left)
    g.setColour (ink);
    g.setFont (font (10.0f));
    juce::String state = trigger ? "CHOP" : "NORMAL";
    if (trigger) state << (proc.sliceMode() == 0 ? " / AUTO" : proc.sliceMode() == 1 ? " / REGULAR" : " / MANUAL");
    if (loopShown() && proc.pingPongOn()) state << " / PING-PONG";
    if (proc.paramValue ("reverse") > 0.5f) state << "   REVERSE";
    if (proc.paramValue ("notemode") > 0.5f) state << "   ONE SHOT";
    if (trigger) state << "   CHOP " << (selected + 1) << (single ? " (SINGLE)" : "");
    if (stretch) state << "   STRETCH " << (smode == 0 ? "HARD" : smode == 1 ? "SMOOTH" : "GRAIN");
    if (viewLen < 0.999f) state << "   ZOOM x" << juce::String (1.0f / viewLen, 1);
    state << "   " << juce::String ((double) (s->data.size() - 2) / s->rate, 2) << " s";

    juce::String hint;
    if (stretch) hint << "Click or drag sideways: cursor.  ";
    else if (! trigger) hint << (loopShown() ? "Click: start.  Drag S, LOOP, END.  " : "Click: start.  Drag S and END (double-click END: back to the end).  ");
    if (trigger) hint << "Double-click: new chop, on a line: delete it.  Drag lines and END" << (autoSlicing() ? ", dotted line: threshold.  " : ".  ");
    hint << "Drag up/down: zoom" << (trigger ? " (double-click above the wave: all)." : ".");

    auto line = getLocalBounds().toFloat().removeFromBottom ((float) bandHeight).reduced (2.0f, 0.0f);
    const float stateW = (float) juce::GlyphArrangement::getStringWidthInt (font (10.0f), state) + 8.0f;
    g.drawText (state, line, juce::Justification::centredRight, false);
    g.drawText (hint, line.withTrimmedRight (stateW), juce::Justification::centredLeft, true);
}

// ---- mouse -------------------------------------------------------------------

WaveformView::Drag WaveformView::whatIsAt (juce::Point<float> p, int& markerIndex) const
{
    markerIndex = -1;
    const auto a = plotArea();
    auto s = proc.getBuiltSample();
    if (s == nullptr) return Drag::None;
    const bool inBand = p.y < a.getY();
    const bool trigger = proc.playMode() == 1;

    if (! trigger)
    {
        // the S flag sits inside the wave, LOOP and END above it; grab the flags by their boxes
        if (startFlag().expanded (2.0f).contains (p)) return Drag::Start;
        if (inBand)
        {
            const float l0 = fracToX (proc.paramValue ("loopstart")), l1 = fracToX (proc.paramValue ("loopend"));
            const bool onLoop = loopShown() && (loopFlag().expanded (1.0f).contains (p) || std::abs (p.x - l0) < 4.0f);
            const bool onEnd  = endFlag().expanded (1.0f).contains (p)  || std::abs (p.x - l1) < 4.0f;
            if (onLoop && onEnd) return std::abs (p.x - l0) < std::abs (p.x - l1) ? Drag::LoopStart : Drag::LoopEnd;
            if (onEnd)  return Drag::LoopEnd;
            if (onLoop) return Drag::LoopStart;
        }
    }
    if (trigger && inBand)
    {
        // the END of the selected chop, by its flag or its line
        if (const float ex = chopEndX(); ex >= 0.0f && (chopEndFlag().expanded (1.0f).contains (p) || std::abs (p.x - ex) < 4.0f))
        {
            markerIndex = proc.getSelectedSlice();
            return Drag::ChopEnd;
        }
    }
    if (manualEditing())
    {
        const auto& m = proc.getManualSlices();
        float best = 6.0f;
        for (int i = 0; i < (int) m.size(); ++i)
        {
            const float d = std::abs (fracToX (m[(size_t) i]) - p.x);
            if (d < best) { best = d; markerIndex = i; }
        }
        if (markerIndex >= 0) return Drag::Marker;
    }
    if (chopStartEditing())
    {
        if (auto sl = proc.getSlices())
        {
            const float total = (float) s->data.size();
            float best = 6.0f;
            for (int i = 0; i < (int) sl->size(); ++i)
            {
                const float d = std::abs (fracToX ((float) (*sl)[(size_t) i] * 2.0f / total) - p.x);
                if (d < best) { best = d; markerIndex = i; }
            }
            if (markerIndex >= 0) return Drag::ChopStart;
        }
    }
    if (trigger && ! inBand && proc.chopEndMoved (proc.getSelectedSlice()))
    {
        // a moved END: its dashed line inside the wave too
        if (const float ex = chopEndX(); ex >= 0.0f && std::abs (p.x - ex) < 4.0f)
        {
            markerIndex = proc.getSelectedSlice();
            return Drag::ChopEnd;
        }
    }
    if (autoSlicing() && ! inBand
        && (std::abs (p.y - thresholdY (true)) < 5.0f || std::abs (p.y - thresholdY (false)) < 5.0f))
        return Drag::Threshold;
    if (! inBand && a.contains (p))
    {
        if (proc.stretchOn()) return Drag::Cursor;
        if (! trigger) return Drag::Start;
    }
    return Drag::None;
}

void WaveformView::beginParam (const char* id)
{
    endParam();
    gestureParam = proc.apvts.getParameter (id);
    if (gestureParam != nullptr) gestureParam->beginChangeGesture();
}

void WaveformView::setParam (const char* id, float value)
{
    if (auto* p = proc.apvts.getParameter (id))
        p->setValueNotifyingHost (p->convertTo0to1 (value));
}

void WaveformView::endParam()
{
    if (gestureParam != nullptr) gestureParam->endChangeGesture();
    gestureParam = nullptr;
}

void WaveformView::mouseMove (const juce::MouseEvent& e)
{
    int idx = -1;
    switch (whatIsAt (e.position, idx))
    {
        case Drag::Start: case Drag::LoopStart: case Drag::LoopEnd: case Drag::Marker: case Drag::ChopStart: case Drag::ChopEnd:
            setMouseCursor (juce::MouseCursor::LeftRightResizeCursor); break;
        case Drag::Threshold: setMouseCursor (juce::MouseCursor::UpDownResizeCursor); break;
        case Drag::Cursor:    setMouseCursor (juce::MouseCursor::CrosshairCursor); break;
        case Drag::None: case Drag::Zoom: setMouseCursor (juce::MouseCursor::NormalCursor); break;
    }
}

void WaveformView::mouseDown (const juce::MouseEvent& e)
{
    int idx = -1;
    const Drag at = whatIsAt (e.position, idx);
    drag = Drag::None;
    clickAction = Drag::None;
    pressPending = false;
    dragMarker = idx;
    grabDx = 0.0f;
    if (e.mods.isPopupMenu())
    {
        if (at == Drag::Marker && dragMarker >= 0) proc.removeManualSlice (dragMarker);
        else if (at == Drag::ChopStart && dragMarker >= 0) proc.deleteChop (dragMarker);
        return;
    }
    // flags and the threshold follow the mouse at once (keeping the grab offset)
    const bool onStartFlag = at == Drag::Start && startFlag().expanded (2.0f).contains (e.position);
    const bool endInBand = at == Drag::ChopEnd && e.position.y < plotArea().getY();
    if (onStartFlag || endInBand || at == Drag::LoopStart || at == Drag::LoopEnd || at == Drag::Threshold)
    {
        drag = at;
        if (at == Drag::ChopEnd) { grabDx = chopEndX() - e.position.x; return; }
        if (at == Drag::Start)          { grabDx = fracToX (proc.paramValue ("start")) - e.position.x;     beginParam ("start"); }
        else if (at == Drag::LoopStart) { grabDx = fracToX (proc.paramValue ("loopstart")) - e.position.x; beginParam ("loopstart"); }
        else if (at == Drag::LoopEnd)   { grabDx = fracToX (proc.paramValue ("loopend")) - e.position.x;   beginParam ("loopend"); }
        else if (at == Drag::Threshold) beginParam ("thresh");
        return;
    }
    // on the wave: a click sets the start / cursor (or selects a slice); moving sideways
    // drags the start / cursor / slice line, moving up or down zooms
    if (plotArea().contains (e.position) || at == Drag::Marker || at == Drag::ChopStart || at == Drag::ChopEnd)
    {
        pressPending = true;
        clickAction = at;
        pressAt = e.position;
        zoomLen0 = viewLen;
        zoomAnchor = xToFrac (e.position.x);
    }
}

void WaveformView::mouseDrag (const juce::MouseEvent& e)
{
    if (pressPending)
    {
        const auto d = e.position - pressAt;
        if (std::abs (d.x) < 3.0f && std::abs (d.y) < 3.0f) return;
        pressPending = false;
        if (std::abs (d.y) > std::abs (d.x) || clickAction == Drag::None)
            drag = Drag::Zoom;
        else
        {
            drag = clickAction;
            if (drag == Drag::Start) beginParam ("start");
        }
    }
    const float f = xToFrac (e.position.x + grabDx);
    switch (drag)
    {
        case Drag::Zoom:      zoomAround (zoomAnchor, e.position.x, zoomLen0 * std::exp ((e.position.y - pressAt.y) * -0.015f)); break;
        case Drag::Cursor:    proc.setCursor (f); break;
        case Drag::Start:     setParam ("start", juce::jmin (f, proc.paramValue ("loopend") - 0.001f)); break;
        case Drag::LoopStart: setParam ("loopstart", juce::jmin (f, proc.paramValue ("loopend") - 0.001f)); break;
        case Drag::LoopEnd:   setParam ("loopend", juce::jmax (f, proc.paramValue (loopShown() ? "loopstart" : "start") + 0.001f)); break;
        case Drag::Marker:    if (dragMarker >= 0) dragMarker = proc.moveManualSlice (dragMarker, f); break;
        case Drag::ChopStart: if (dragMarker >= 0) dragMarker = proc.moveChopStart (dragMarker, f); break;
        case Drag::ChopEnd:   if (dragMarker >= 0) proc.moveChopEnd (dragMarker, f); break;
        case Drag::Threshold:
        {
            const auto a = waveArea();
            const float half = a.getHeight() * 0.5f - 2.0f;
            const float amp = juce::jlimit (0.001f, 1.0f, std::abs (e.position.y - a.getCentreY()) / half);
            setParam ("thresh", juce::jlimit (-60.0f, 0.0f, 20.0f * std::log10 (amp)));
            break;
        }
        case Drag::None: break;
    }
    repaint();
}

void WaveformView::mouseUp (const juce::MouseEvent&)
{
    if (pressPending)
    {
        // a click on the wave
        const float f = xToFrac (pressAt.x);
        if (clickAction == Drag::Cursor) proc.setCursor (f);
        else if (clickAction == Drag::Start) { beginParam ("start"); setParam ("start", juce::jmin (f, proc.paramValue ("loopend") - 0.001f)); }
        if (proc.playMode() == 1)
            if (const int i = proc.sliceAt (f); i >= 0) proc.selectSlice (i);
    }
    endParam();
    proc.editFinished();          // a moved marker: one step for the host's undo
    pressPending = false;
    drag = Drag::None;
    dragMarker = -1;
    repaint();
}

void WaveformView::mouseDoubleClick (const juce::MouseEvent& e)
{
    int idx = -1;
    const Drag at = whatIsAt (e.position, idx);
    if (proc.playMode() == 1)
    {
        // Chop: on a line deletes that chop, on the wave adds one, above the wave shows everything
        if (at == Drag::ChopEnd && idx >= 0)        proc.resetChopEnd (idx);
        else if (at == Drag::Marker && idx >= 0)    proc.removeManualSlice (idx);
        else if (at == Drag::ChopStart && idx >= 0) proc.deleteChop (idx);
        else if (plotArea().contains (e.position))
        {
            proc.addChop (xToFrac (e.position.x));
            if (const int i = proc.sliceAt (xToFrac (e.position.x)); i >= 0) proc.selectSlice (i);   // the new chop
        }
        else                                        setView (0.0f, 1.0f);
        pressPending = false;                      // the second click is not a click on the wave
    }
    else if (at == Drag::LoopEnd)
    {
        // END back to the end of the sample
        endParam();
        beginParam ("loopend");
        setParam ("loopend", 1.0f);
        endParam();
        drag = Drag::None;
        pressPending = false;
        repaint();
    }
    else if (plotArea().contains (e.position))
        setView (0.0f, 1.0f);
}

void WaveformView::mouseWheelMove (const juce::MouseEvent& e, const juce::MouseWheelDetails& w)
{
    if (proc.getBuiltSample() == nullptr || ! plotArea().contains (e.position)) return;
    if (std::abs (w.deltaX) > std::abs (w.deltaY))
        setView (view0 - w.deltaX * viewLen * 0.5f, viewLen);           // sideways: scroll
    else
        zoomAround (xToFrac (e.position.x), e.position.x, viewLen * std::exp (-2.0f * w.deltaY));
}
