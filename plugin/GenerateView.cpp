#include "GenerateView.h"
#include "RetroWidgets.h"
#include <cmath>

using namespace retro;

// ---- disclosure triangle --------------------------------------------------------------------

DisclosureButton::DisclosureButton (juce::String text) : label (std::move (text))
{
    setMouseCursor (juce::MouseCursor::PointingHandCursor);
}

void DisclosureButton::paint (juce::Graphics& g)
{
    const float h = (float) getHeight();
    const float cx = 7.0f, cy = h * 0.5f;
    juce::Path tri;
    if (open) tri.addTriangle (cx - 5.0f, cy - 3.0f, cx + 5.0f, cy - 3.0f, cx, cy + 4.0f);   // pointing down
    else      tri.addTriangle (cx - 3.0f, cy - 5.0f, cx - 3.0f, cy + 5.0f, cx + 4.0f, cy);   // pointing right
    g.setColour (ink);
    g.fillPath (tri);
    g.setFont (font (12.0f));
    g.drawText (label, getLocalBounds().withTrimmedLeft (18), juce::Justification::centredLeft, false);
}

// ---- step grid ------------------------------------------------------------------------------

StepGrid::StepGrid (SqrtSamplerProcessor& p) : proc (p)
{
    setOpaque (true);
    setTooltip ("CHOP: click = play / hold / rest, drag up or down (or wheel) = which chop.  "
                "PITCH: drag up or down, double-click = 0.  STRETCH, REVERSE: click, or drag across the steps.");
    startTimerHz (20);
}

StepGrid::~StepGrid() { stopTimer(); }

void StepGrid::timerCallback()
{
    const auto pat = proc.getPattern();
    const int step = proc.playingStep(), len = proc.genLength();
    if (step != shownStep || pat.get() != shownPattern || len != shownLength)
    {
        shownStep = step;
        shownPattern = pat.get();
        shownLength = len;
        repaint();
    }
}

juce::Rectangle<float> StepGrid::laneRect (Lane lane) const
{
    const float W = (float) getWidth(), H = (float) getHeight();
    constexpr float header = 12.0f, chop = 22.0f, flags = 14.0f, gap = 2.0f;
    const float pitch = juce::jmax (16.0f, H - header - chop - 2.0f * flags - 4.0f * gap);
    float y = 0.0f;
    auto take = [&] (float h) { auto r = juce::Rectangle<float> (0.0f, y, W, h); y += h + gap; return r; };
    const auto rh = take (header), rc = take (chop), rp = take (pitch), rs = take (flags), rr = take (flags);
    switch (lane)
    {
        case Lane::Header:  return rh;
        case Lane::Chop:    return rc;
        case Lane::Pitch:   return rp;
        case Lane::Stretch: return rs;
        case Lane::Reverse: return rr;
        case Lane::None:    break;
    }
    return {};
}

float StepGrid::cellWidth() const
{
    return ((float) getWidth() - (float) labelWidth) / (float) juce::jmax (1, proc.genLength());
}

juce::Rectangle<float> StepGrid::cellRect (Lane lane, int step) const
{
    const auto r = laneRect (lane);
    const float w = cellWidth();
    return { (float) labelWidth + w * (float) step, r.getY(), w, r.getHeight() };
}

StepGrid::Lane StepGrid::laneAt (float y) const
{
    for (auto lane : { Lane::Header, Lane::Chop, Lane::Pitch, Lane::Stretch, Lane::Reverse })
    {
        const auto r = laneRect (lane);
        if (y >= r.getY() - 1.0f && y < r.getBottom() + 1.0f) return lane;
    }
    return Lane::None;
}

int StepGrid::stepAt (float x) const
{
    if (x < (float) labelWidth) return -1;
    const int i = (int) std::floor ((x - (float) labelWidth) / cellWidth());
    return juce::isPositiveAndBelow (i, proc.genLength()) ? i : -1;
}

void StepGrid::paint (juce::Graphics& g)
{
    g.fillAll (paper);
    const auto pat = proc.getPattern();
    const int N = proc.genLength(), chops = proc.numChops(), playing = proc.playingStep();
    const float w = cellWidth();

    g.setColour (ink);
    g.setFont (font (10.0f));
    const std::pair<Lane, const char*> labels[] { { Lane::Header, "STEP" }, { Lane::Chop, "CHOP" }, { Lane::Pitch, "PITCH" },
                                                  { Lane::Stretch, "STRETCH" }, { Lane::Reverse, "REVERSE" } };
    for (const auto& [lane, text] : labels)
    {
        const auto r = laneRect (lane);
        g.drawText (text, r.withWidth ((float) labelWidth - 6.0f).toNearestInt(), juce::Justification::centredLeft, false);
        if (lane != Lane::Header)
            g.drawRect (r.withTrimmedLeft ((float) labelWidth).withTrimmedRight (0.0f), 1.0f);
    }

    // step lines: solid on the beat (every 4 steps), dotted in between
    const float top = laneRect (Lane::Chop).getY(), bottom = laneRect (Lane::Reverse).getBottom();
    for (int i = 1; i < N; ++i)
    {
        const float x = std::round ((float) labelWidth + w * (float) i);
        if (i % 4 == 0) g.fillRect (x, top, 1.0f, bottom - top);
        else
            for (auto lane : { Lane::Chop, Lane::Pitch, Lane::Stretch, Lane::Reverse })
            {
                const auto r = laneRect (lane);
                dottedLine (g, x, r.getY() + 1.0f, x, r.getBottom() - 1.0f);
            }
    }

    // header: step numbers on the beats, the playing step inverted
    g.setFont (font (9.0f));
    for (int i = 0; i < N; ++i)
    {
        const auto c = cellRect (Lane::Header, i);
        const bool now = i == playing;
        if (now) { g.setColour (ink); g.fillRect (c.reduced (0.0f, 1.0f)); }
        if (i % 4 == 0 || now)
        {
            g.setColour (now ? paper : ink);
            g.drawText (juce::String (i + 1), c.withWidth (juce::jmax (w, 18.0f)).toNearestInt().translated (1, 0),
                        juce::Justification::centredLeft, false);
        }
    }
    if (pat == nullptr) return;

    const auto pr = laneRect (Lane::Pitch);
    const float mid = std::round (pr.getCentreY());
    g.setColour (ink);
    dottedLine (g, (float) labelWidth + 2.0f, mid, pr.getRight() - 2.0f, mid);

    for (int i = 0; i < N && i < (int) pat->size(); ++i)
    {
        const auto& st = (*pat)[(size_t) i];
        const bool now = i == playing;
        // CHOP
        const auto c = cellRect (Lane::Chop, i);
        if (st.type == sqs::StepType::Play)
        {
            const auto box = c.reduced (juce::jmin (2.0f, w * 0.12f), 3.0f);
            const bool missing = st.chop >= chops;           // the chop is gone (fewer chops now)
            if (now) { g.setColour (ink); g.fillRect (box); }
            else if (missing) { g.setFillType (dither()); g.fillRect (box); }
            g.setColour (ink);
            g.drawRect (box, 1.0f);
            g.setColour (now ? paper : ink);
            g.setFont (font (w < 15.0f ? 8.0f : 9.0f));
            g.drawText (juce::String (st.chop + 1), box.toNearestInt(), juce::Justification::centred, false);
        }
        else if (st.type == sqs::StepType::Hold)
        {
            g.setColour (ink);
            g.fillRect (c.getX(), std::round (c.getCentreY()) - 1.0f, c.getWidth() + 1.0f, now ? 4.0f : 3.0f);
        }
        else
        {
            g.setColour (ink);
            g.fillRect (std::round (c.getCentreX()) - 1.0f, std::round (c.getCentreY()) - 1.0f, 2.0f, 2.0f);
        }
        if (st.type != sqs::StepType::Play) continue;

        // PITCH: a bar up or down from the middle
        if (st.pitch != 0)
        {
            const auto pc = cellRect (Lane::Pitch, i);
            const float half = pr.getHeight() * 0.5f - 2.0f;
            const float h = juce::jmax (1.0f, half * (float) std::abs (st.pitch) / 24.0f);
            const float bw = juce::jmax (2.0f, pc.getWidth() - 4.0f);
            g.setColour (ink);
            g.fillRect (pc.getCentreX() - bw * 0.5f, st.pitch > 0 ? mid - h : mid, bw, h);
        }
        // STRETCH: a square, REVERSE: a triangle pointing back; filled when on
        const float sz = juce::jmin (8.0f, w - 4.0f);
        const auto sc = cellRect (Lane::Stretch, i);
        const auto sq = juce::Rectangle<float> (sz, sz).withCentre (sc.getCentre());
        g.setColour (ink);
        if (st.stretch) g.fillRect (sq); else g.drawRect (sq, 1.0f);
        const auto rc = cellRect (Lane::Reverse, i).getCentre();
        juce::Path tri;
        tri.addTriangle (rc.x - sz * 0.5f, rc.y, rc.x + sz * 0.5f, rc.y - sz * 0.5f, rc.x + sz * 0.5f, rc.y + sz * 0.5f);
        if (st.reverse) g.fillPath (tri); else g.strokePath (tri, juce::PathStrokeType (1.0f));
    }
}

void StepGrid::edit (int step, const std::function<void (sqs::SeqStep&)>& change)
{
    const auto pat = proc.getPattern();
    if (pat == nullptr || ! juce::isPositiveAndBelow (step, (int) pat->size())) return;
    auto st = (*pat)[(size_t) step];
    change (st);
    proc.setPatternStep (step, st);
    repaint();
}

void StepGrid::mouseDown (const juce::MouseEvent& e)
{
    dragLane = laneAt (e.position.y);
    dragStep = stepAt (e.position.x);
    downAt = e.position;
    moved = false;
    lastPainted = -1;
    const auto pat = proc.getPattern();
    if (pat == nullptr || ! juce::isPositiveAndBelow (dragStep, (int) pat->size())) { dragLane = Lane::None; return; }
    orig = (*pat)[(size_t) dragStep];
    if ((dragLane == Lane::Stretch || dragLane == Lane::Reverse) && orig.type == sqs::StepType::Play)
    {
        paintValue = ! (dragLane == Lane::Stretch ? orig.stretch : orig.reverse);
        const bool stretchLane = dragLane == Lane::Stretch;
        edit (dragStep, [&] (sqs::SeqStep& s) { (stretchLane ? s.stretch : s.reverse) = paintValue; });
        lastPainted = dragStep;
    }
}

void StepGrid::mouseDrag (const juce::MouseEvent& e)
{
    const auto d = e.position - downAt;
    if (! moved && std::abs (d.x) < 3.0f && std::abs (d.y) < 3.0f) return;
    moved = true;
    switch (dragLane)
    {
        case Lane::Chop:
        {
            const int chops = juce::jmax (1, proc.numChops());
            const int delta = (int) std::lround (-d.y / 6.0f);
            edit (dragStep, [&] (sqs::SeqStep& s)
            {
                s.type = sqs::StepType::Play;
                s.chop = (int16_t) juce::jlimit (0, chops - 1, (int) orig.chop + delta);
            });
            break;
        }
        case Lane::Pitch:
            if (orig.type == sqs::StepType::Play)
                edit (dragStep, [&] (sqs::SeqStep& s) { s.pitch = (int8_t) juce::jlimit (-24, 24, (int) orig.pitch + (int) std::lround (-d.y / 3.0f)); });
            break;
        case Lane::Stretch:
        case Lane::Reverse:
        {
            const int i = stepAt (e.position.x);
            if (i >= 0 && i != lastPainted)
            {
                const bool stretchLane = dragLane == Lane::Stretch;
                const auto pat = proc.getPattern();
                if (pat != nullptr && i < (int) pat->size() && lastPainted < 0)
                    paintValue = ! (stretchLane ? (*pat)[(size_t) i].stretch : (*pat)[(size_t) i].reverse);
                edit (i, [&] (sqs::SeqStep& s) { if (s.type == sqs::StepType::Play) (stretchLane ? s.stretch : s.reverse) = paintValue; });
                lastPainted = i;
            }
            break;
        }
        case Lane::Header: case Lane::None: break;
    }
    hoverStep = stepAt (e.position.x);
    hoverLane = dragLane;
}

void StepGrid::mouseUp (const juce::MouseEvent&)
{
    if (dragLane == Lane::Chop && ! moved && dragStep >= 0)
    {
        // play -> hold -> rest -> play
        edit (dragStep, [] (sqs::SeqStep& s)
        {
            s.type = s.type == sqs::StepType::Play ? sqs::StepType::Hold
                   : s.type == sqs::StepType::Hold ? sqs::StepType::Rest : sqs::StepType::Play;
        });
    }
    dragLane = Lane::None;
    proc.editFinished();
}

void StepGrid::mouseDoubleClick (const juce::MouseEvent& e)
{
    if (laneAt (e.position.y) == Lane::Pitch)
    {
        edit (stepAt (e.position.x), [] (sqs::SeqStep& s) { s.pitch = 0; });
        proc.editFinished();
    }
}

void StepGrid::mouseMove (const juce::MouseEvent& e)
{
    const int s = stepAt (e.position.x);
    const auto lane = laneAt (e.position.y);
    if (s != hoverStep || lane != hoverLane) { hoverStep = s; hoverLane = lane; }
    setMouseCursor (lane == Lane::Chop || lane == Lane::Pitch ? juce::MouseCursor::UpDownResizeCursor
                                                             : juce::MouseCursor::NormalCursor);
}

void StepGrid::mouseExit (const juce::MouseEvent&) { hoverStep = -1; hoverLane = Lane::None; }

void StepGrid::mouseWheelMove (const juce::MouseEvent& e, const juce::MouseWheelDetails& w)
{
    if (laneAt (e.position.y) != Lane::Chop || std::abs (w.deltaY) < 1e-4f) return;
    const int chops = juce::jmax (1, proc.numChops());
    edit (stepAt (e.position.x), [&] (sqs::SeqStep& s)
    {
        s.type = sqs::StepType::Play;
        s.chop = (int16_t) juce::jlimit (0, chops - 1, (int) s.chop + (w.deltaY > 0 ? 1 : -1));
    });
    proc.editFinished();
}

juce::String StepGrid::hoverText() const
{
    const auto pat = proc.getPattern();
    if (pat == nullptr || ! juce::isPositiveAndBelow (hoverStep, (int) pat->size())) return {};
    const auto& st = (*pat)[(size_t) hoverStep];
    juce::String t = "STEP " + juce::String (hoverStep + 1) + "   ";
    if (st.type == sqs::StepType::Rest) return t + "REST";
    if (st.type == sqs::StepType::Hold) return t + "HOLD (the chop goes on)";
    t << "CHOP " << (st.chop + 1);
    if (st.chop >= proc.numChops()) t << " (gone)";
    t << "   " << (st.pitch > 0 ? "+" : "") << (int) st.pitch << " st";
    if (st.stretch) t << "   STRETCH";
    if (st.reverse) t << "   REVERSE";
    return t;
}
