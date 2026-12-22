// Headless check of the plugin: audio, live stretch toggle, file loading, state round trip.
//   plugin_check [some.wav]
#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_gui_basics/juce_gui_basics.h>
#include "../plugin/PluginProcessor.h"
#include "../plugin/WaveformView.h"
#include "../plugin/RetroWidgets.h"
#include "../plugin/GenerateView.h"
#include "../plugin/PluginEditor.h"
#include <cmath>
#include <cstdio>
#include <set>

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter();

static float render (juce::AudioProcessor& p, double seconds, std::function<void (int, juce::MidiBuffer&)> events)
{
    const int block = 512;
    juce::AudioBuffer<float> buffer (2, block);
    juce::MidiBuffer midi;
    float peak = 0.0f;
    const int blocks = (int) (seconds * 48000.0 / block);
    for (int b = 0; b < blocks; ++b)
    {
        midi.clear();
        events (b, midi);
        buffer.clear();
        p.processBlock (buffer, midi);
        for (int c = 0; c < 2; ++c)
            for (int i = 0; i < block; ++i)
            {
                const float v = buffer.getSample (c, i);
                if (! std::isfinite (v)) return -1.0f;
                peak = std::max (peak, std::abs (v));
            }
    }
    return peak;
}

static void setParam (juce::AudioProcessor& p, const char* id, float plain)
{
    auto& s = dynamic_cast<SqrtSamplerProcessor&> (p).apvts;
    auto* prm = s.getParameter (id);
    prm->setValueNotifyingHost (prm->convertTo0to1 (plain));
}

// ---- simulated mouse on the waveform ----
static WaveformView* findWave (juce::Component& c)
{
    if (auto* w = dynamic_cast<WaveformView*> (&c)) return w;
    for (auto* ch : c.getChildren())
        if (auto* w = findWave (*ch)) return w;
    return nullptr;
}

static juce::MouseEvent mouseEv (WaveformView* wv, juce::Point<float> at, juce::Point<float> down, bool dragged, int clicks = 1)
{
    const auto now = juce::Time::getCurrentTime();
    return juce::MouseEvent (juce::Desktop::getInstance().getMainMouseSource(), at, juce::ModifierKeys::leftButtonModifier,
                             0.0f, 0.0f, 0.0f, 0.0f, 0.0f, wv, wv, now, down, now, clicks, dragged);
}

static void mouseDrag (WaveformView* wv, juce::Point<float> from, juce::Point<float> delta)
{
    wv->mouseDown (mouseEv (wv, from, from, false));
    for (int k = 1; k <= 10; ++k) wv->mouseDrag (mouseEv (wv, from + delta * ((float) k / 10.0f), from, true));
    wv->mouseUp (mouseEv (wv, from + delta, from, true));
}

static void mouseClick (WaveformView* wv, juce::Point<float> at)
{
    wv->mouseDown (mouseEv (wv, at, at, false));
    wv->mouseUp (mouseEv (wv, at, at, false));
}

template <typename T>
static T* findChild (juce::Component& c)
{
    if (auto* w = dynamic_cast<T*> (&c)) return w;
    for (auto* ch : c.getChildren())
        if (auto* w = findChild<T> (*ch)) return w;
    return nullptr;
}

// a host transport for the GENERATE sequencer
struct TestPlayHead : public juce::AudioPlayHead
{
    double ppq = 0.0, bpm = 120.0;
    bool playing = true;
    juce::Optional<PositionInfo> getPosition() const override
    {
        PositionInfo info;
        info.setIsPlaying (playing);
        info.setBpm (bpm);
        info.setPpqPosition (ppq);
        return info;
    }
};

static void collectButtons (juce::Component& c, juce::StringArray& texts)
{
    if (auto* b = dynamic_cast<RetroButton*> (&c)) texts.add (b->getButtonText());
    for (auto* ch : c.getChildren()) collectButtons (*ch, texts);
}

static void snapshot (juce::Component& ed, const char* name)
{
    auto img = ed.createComponentSnapshot (ed.getLocalBounds());
    juce::File out = juce::File::getCurrentWorkingDirectory().getChildFile (name);
    out.deleteFile();
    juce::FileOutputStream os (out);
    juce::PNGImageFormat().writeImageToStream (img, os);
    std::printf ("editor %dx%d -> %s\n", ed.getWidth(), ed.getHeight(), out.getFullPathName().toRawUTF8());
}

int main (int argc, char** argv)
{
    juce::ScopedJuceInitialiser_GUI gui;
    std::unique_ptr<juce::AudioProcessor> proc (createPluginFilter());
    proc->setPlayConfigDetails (0, 2, 48000.0, 512);
    proc->prepareToPlay (48000.0, 512);
    int failures = 0;
    auto chord = [] (int b, juce::MidiBuffer& m) {
        if (b == 0) for (int n : { 48, 55, 60, 63 }) m.addEvent (juce::MidiMessage::noteOn (1, n, (juce::uint8) 100), 10);
        if (b == 150) for (int n : { 48, 55, 60, 63 }) m.addEvent (juce::MidiMessage::noteOff (1, n), 0);
    };

    {
        auto* sp = dynamic_cast<SqrtSamplerProcessor*> (proc.get());
        juce::MessageManager::getInstance()->runDispatchLoopUntil (300);
        const auto modeName = sp->apvts.getParameter ("playmode")->getText (1.0f, 0);
        const bool okDefaults = sp->paramValue ("model") == 1.0f && sp->getSampleInfo().startsWith ("24803")
                             && sp->paramValue ("voices") == 1.0f && modeName == "Chop" && sp->getSampleName() == "built-in break";
        std::printf ("defaults: model %s, %d voice, modes Normal / %s, %s, %s: %s\n", sp->paramValue ("model") > 0.5f ? "A1200" : "A500",
                     (int) sp->paramValue ("voices"), modeName.toRawUTF8(), sp->getSampleName().toRawUTF8(),
                     sp->getSampleInfo().toRawUTF8(), okDefaults ? "ok" : "FAILED");
        if (! okDefaults) ++failures;
    }
    float peak = render (*proc, 4.0, chord);
    std::printf ("default sample, chord: peak %.3f\n", peak);
    if (peak <= 0.01f || peak > 4.0f) ++failures;

    setParam (*proc, "stmode", 1);    // smooth
    setParam (*proc, "speed", 0.3f);
    peak = render (*proc, 4.0, [&] (int b, juce::MidiBuffer& m) {
        chord (b, m);
        if (b == 40) setParam (*proc, "stretch", 1.0f);
        if (b == 120) setParam (*proc, "stretch", 0.0f);
    });
    std::printf ("smooth stretch toggled live: peak %.3f\n", peak);
    if (peak <= 0.01f || peak > 4.0f) ++failures;

    // grain mode: cursor clicks while notes are held, grains must show up in the GUI snapshot
    setParam (*proc, "stmode", 2);
    setParam (*proc, "grains", 6);
    setParam (*proc, "spray", 40.0f);
    setParam (*proc, "stretch", 1.0f);
    setParam (*proc, "speed", 0.0f);
    auto* sp0 = dynamic_cast<SqrtSamplerProcessor*> (proc.get());
    int maxGrains = 0;
    peak = render (*proc, 3.0, [&] (int b, juce::MidiBuffer& m) {
        chord (b, m);
        if (b == 30) sp0->setCursor (0.25f);
        if (b == 80) sp0->setCursor (0.7f);
        for (auto& v : sp0->getVis().vo) maxGrains = std::max (maxGrains, v.grains.load());
    });
    std::printf ("grain mode, speed 0, cursor moved twice: peak %.3f, grains visible %d\n", peak, maxGrains);
    if (peak <= 0.01f || peak > 4.0f || maxGrains < 2) ++failures;
    setParam (*proc, "stretch", 0.0f);

    // sample conversion settings are applied by the message-thread timer
    setParam (*proc, "format", 1);
    setParam (*proc, "srate", 0);
    juce::MessageManager::getInstance()->runDispatchLoopUntil (300);
    peak = render (*proc, 2.0, chord);
    std::printf ("S950 12-bit, lowest rate rebuild (%s): peak %.3f\n", sp0->getSampleInfo().toRawUTF8(), peak);
    if (peak <= 0.01f) ++failures;
    setParam (*proc, "srate", 3);

    // trigger mode: regular 16 steps, then manual markers
    setParam (*proc, "playmode", 1);
    setParam (*proc, "slices", 1);
    juce::MessageManager::getInstance()->runDispatchLoopUntil (300);
    const auto nReg = sp0->getSlices() ? sp0->getSlices()->size() : 0;
    peak = render (*proc, 1.0, [&] (int b, juce::MidiBuffer& m) {
        if (b == 0) for (int n = 60; n < 64; ++n) m.addEvent (juce::MidiMessage::noteOn (1, n, (juce::uint8) 100), 0);
    });
    std::printf ("trigger regular: %d slices, peak %.3f\n", (int) nReg, peak);
    if (nReg != 16 || peak <= 0.01f) ++failures;
    setParam (*proc, "slicemode", 2);
    sp0->addManualSlice (0.5f);
    sp0->addManualSlice (0.2f);
    sp0->moveManualSlice (0, 0.3f);
    juce::MessageManager::getInstance()->runDispatchLoopUntil (300);
    const auto nMan = sp0->getSlices() ? sp0->getSlices()->size() : 0;
    std::printf ("trigger manual: %d slices\n", (int) nMan);
    if (nMan != 3) ++failures;
    setParam (*proc, "slicemode", 0);
    juce::MessageManager::getInstance()->runDispatchLoopUntil (300);
    std::printf ("trigger auto: %d slices\n", (int) (sp0->getSlices() ? sp0->getSlices()->size() : 0));

    if (argc > 1)
    {
        auto* sp = dynamic_cast<SqrtSamplerProcessor*> (proc.get());
        const bool ok = sp->loadSampleFile (juce::File (juce::String (argv[1])));
        std::printf ("load %s: %s  (%s)\n", argv[1], ok ? "ok" : "FAILED", sp->getSampleInfo().toRawUTF8());
        if (! ok) ++failures;
        peak = render (*proc, 2.0, chord);
        std::printf ("loaded sample, chord: peak %.3f\n", peak);
        if (peak <= 0.001f) ++failures;
    }

    juce::MemoryBlock state;
    proc->getStateInformation (state);
    std::unique_ptr<juce::AudioProcessor> proc2 (createPluginFilter());
    proc2->setPlayConfigDetails (0, 2, 48000.0, 512);
    proc2->setStateInformation (state.getData(), (int) state.getSize());
    proc2->prepareToPlay (48000.0, 512);
    auto* a = dynamic_cast<SqrtSamplerProcessor*> (proc.get());
    auto* b = dynamic_cast<SqrtSamplerProcessor*> (proc2.get());
    const bool same = a->getSampleInfo() == b->getSampleInfo() && a->getSampleName() == b->getSampleName()
                   && b->apvts.getRawParameterValue ("format")->load() == 1.0f;
    std::printf ("state round trip (%d bytes): %s\n", (int) state.getSize(), same ? "ok" : "FAILED");
    if (! same) ++failures;

    // editor snapshots: trigger view, then grain view while a note plays
    setParam (*proc, "format", 0);
    setParam (*proc, "thresh", -12.0f);
    juce::MessageManager::getInstance()->runDispatchLoopUntil (300);
    for (int pass = 0; pass < 3; ++pass)
    {
        if (pass == 2)
        {
            setParam (*proc, "stretch", 0.0f);
            setParam (*proc, "start", 0.3f);
            setParam (*proc, "loopstart", 0.3f);
            setParam (*proc, "loopend", 0.6f);
            setParam (*proc, "pingpong", 1.0f);
            render (*proc, 0.3, [&] (int bb, juce::MidiBuffer& m) {
                if (bb == 0) { m.addEvent (juce::MidiMessage::allNotesOff (1), 0); m.addEvent (juce::MidiMessage::noteOn (1, 60, (juce::uint8) 100), 1); m.addEvent (juce::MidiMessage::noteOn (1, 67, (juce::uint8) 100), 1); }
            });
        }
        if (pass == 1)
        {
            setParam (*proc, "playmode", 0);
            setParam (*proc, "stretch", 1.0f);
            setParam (*proc, "stmode", 2);
            setParam (*proc, "spray", 120.0f);
            juce::MessageManager::getInstance()->runDispatchLoopUntil (300);
            render (*proc, 0.5, [&] (int bb, juce::MidiBuffer& m) {
                if (bb == 0) m.addEvent (juce::MidiMessage::noteOn (1, 60, (juce::uint8) 100), 0);
                if (bb == 20) sp0->setCursor (0.4f);
            });
        }
        std::unique_ptr<juce::AudioProcessorEditor> ed (proc->createEditor());
        ed->setVisible (true);
        juce::MessageManager::getInstance()->runDispatchLoopUntil (200);
        snapshot (*ed, pass == 0 ? "editor_trigger.png" : pass == 1 ? "editor_grain.png" : "editor_normal.png");

        if (pass == 2)
        {
            // drag the END flag, the LOOP flag and the S flag with the mouse, as a user would
            WaveformView* wv = findWave (*ed);
            auto dragFlag = [&] (juce::Point<float> from, float dx) { mouseDrag (wv, from, { dx, 0.0f }); };
            auto value = [&] (const char* id) { return sp0->paramValue (id); };
            const float w = (float) wv->getWidth() - 2.0f;
            auto xOf = [&] (float f) { return 1.0f + f * w; };
            const float band = WaveformView::bandHeight * 0.5f;
            bool okDrag = wv != nullptr;
            if (okDrag)
            {
                dragFlag ({ xOf (0.6f) - 8.0f, band }, -0.1f * w);                       // END: 0.6 -> 0.5
                const float e1 = value ("loopend");
                dragFlag ({ xOf (0.3f) + 10.0f, band }, 0.05f * w);                      // LOOP: 0.3 -> 0.35
                const float l1 = value ("loopstart");
                dragFlag ({ xOf (0.3f) + 3.0f, WaveformView::bandHeight + 8.0f }, -0.2f * w);   // S (inside the wave): 0.3 -> 0.1
                const float s1 = value ("start");
                okDrag = std::abs (e1 - 0.5f) < 0.01f && std::abs (l1 - 0.35f) < 0.01f && std::abs (s1 - 0.1f) < 0.01f;
                std::printf ("mouse: END -> %.3f, LOOP -> %.3f, S -> %.3f: %s\n", e1, l1, s1, okDrag ? "ok" : "FAILED");

                // without the loop END stays: its flag is there, it drags, double-click puts it back at the end
                setParam (*proc, "loop", 0.0f);
                setParam (*proc, "notemode", 1);          // One shot
                juce::MessageManager::getInstance()->runDispatchLoopUntil (100);
                dragFlag ({ xOf (0.5f) - 8.0f, band }, 0.2f * w);                        // END: 0.5 -> 0.7
                const float e2 = value ("loopend");
                wv->repaint();
                juce::MessageManager::getInstance()->runDispatchLoopUntil (100);
                snapshot (*ed, "editor_end.png");
                wv->mouseDoubleClick (mouseEv (wv, { xOf (e2) - 8.0f, band }, { xOf (e2) - 8.0f, band }, false, 2));
                const float e3 = value ("loopend");
                const bool okEnd = std::abs (e2 - 0.7f) < 0.01f && e3 > 0.999f && std::abs (value ("grain") - 50.0f) < 0.01f;
                std::printf ("END without the loop (One shot): dragged -> %.3f, double-click -> %.3f, LENGTH default %.0f ms: %s\n",
                             e2, e3, value ("grain"), okEnd ? "ok" : "FAILED");
                okDrag = okDrag && okEnd;
                setParam (*proc, "loop", 1.0f);
                setParam (*proc, "notemode", 0);
            }
            if (! okDrag) ++failures;
        }
    }

    // Trigger Regular + Affect Single: drag a slice line, click slices to select them, per-slice
    // pitch, zoom by dragging down / up and with the wheel, double-click shows everything again
    {
        auto pump = [] { juce::MessageManager::getInstance()->runDispatchLoopUntil (300); };
        setParam (*proc, "pingpong", 0.0f);
        setParam (*proc, "playmode", 1);
        setParam (*proc, "slicemode", 1);
        setParam (*proc, "slices", 0);           // 8 slices
        pump();
        std::unique_ptr<juce::AudioProcessorEditor> ed (proc->createEditor());
        ed->setVisible (true);
        juce::MessageManager::getInstance()->runDispatchLoopUntil (200);
        WaveformView* wv = findWave (*ed);
        auto smp = sp0->getBuiltSample();
        const float total = (float) smp->data.size();
        const float w = (float) wv->getWidth() - 2.0f;
        auto xOf = [&] (float f) { return 1.0f + (f - wv->viewStart()) / wv->viewLength() * w; };
        auto sliceF = [&] (int i) { return (float) (*sp0->getSlices())[(size_t) i] * 2.0f / total; };
        const float y = WaveformView::bandHeight + 30.0f;

        const auto before = *sp0->getSlices();
        mouseDrag (wv, { xOf (sliceF (2)) + 1.0f, y }, { 0.04f * w, 0.0f });     // slice 3 line 4 % to the right
        const auto after = *sp0->getSlices();
        bool okReg = after.size() == 8 && before.size() == 8;
        float moved = 0.0f;
        if (okReg)
        {
            moved = (float) ((double) after[2] - (double) before[2]) * 2.0f / total;
            okReg = std::abs (moved - 0.04f) < 0.004f;
            for (int i = 0; i < 8; ++i) if (i != 2 && after[(size_t) i] != before[(size_t) i]) okReg = false;
        }
        std::printf ("regular slice 3 dragged: moved %.4f of the sample: %s\n", moved, okReg ? "ok" : "FAILED");
        if (! okReg) ++failures;

        setParam (*proc, "affect", 1);          // Single
        pump();
        auto mid = [&] (int i) { return juce::Point<float> (0.5f * (xOf (sliceF (i)) + xOf (i + 1 < 8 ? sliceF (i + 1) : 1.0f)), y); };
        mouseClick (wv, mid (4));
        const int sel5 = sp0->getSelectedSlice();
        setParam (*proc, "pitch", 7);
        pump();
        mouseClick (wv, mid (1));
        const int sel2 = sp0->getSelectedSlice();
        const float pitch2 = sp0->paramValue ("pitch");
        mouseClick (wv, mid (4));
        pump();
        const float pitch5 = sp0->paramValue ("pitch");
        const bool okSingle = sel5 == 4 && sel2 == 1 && pitch2 == 0.0f && pitch5 == 7.0f && sp0->getSelectedSlice() == 4;
        std::printf ("single: click selects slice %d then %d, pitch there %.0f / %.0f: %s\n", sel5 + 1, sel2 + 1, pitch2, pitch5,
                     okSingle ? "ok" : "FAILED");
        if (! okSingle) ++failures;

        // slice 5 with its own pitch and reverse plays
        setParam (*proc, "reverse", 1.0f);
        pump();
        const int root = (int) sp0->paramValue ("root");
        peak = render (*proc, 1.0, [&] (int bb, juce::MidiBuffer& m) {
            if (bb == 0) { m.addEvent (juce::MidiMessage::allNotesOff (1), 0); m.addEvent (juce::MidiMessage::noteOn (1, root + 4, (juce::uint8) 100), 1); }
        });
        std::printf ("single slice 5, +7 and reversed: peak %.3f\n", peak);
        if (peak <= 0.01f || peak > 4.0f) ++failures;
        snapshot (*ed, "editor_single.png");

        // zoom: drag down zooms in around the pointer (here right on the line of slice 5, which
        // must stay put), wheel zooms, double-click away from a line resets
        const auto lines = *sp0->getSlices();
        const juce::Point<float> at (xOf (0.5f), y);
        mouseDrag (wv, at, { 0.0f, 100.0f });
        const float len1 = wv->viewLength();
        const float under = wv->viewStart() + (at.x - 1.0f) / w * wv->viewLength();
        wv->mouseWheelMove (mouseEv (wv, at, at, false), juce::MouseWheelDetails { 0.0f, 0.35f, false, false, false });
        const float len2 = wv->viewLength();
        snapshot (*ed, "editor_zoom.png");
        float dx = 4.0f;
        for (float x = 20.0f; x < w - 20.0f; x += 3.0f)
        {
            bool clear = true;
            for (int i = 0; i < 8; ++i) clear &= std::abs (xOf (sliceF (i)) - x) > 12.0f;
            if (clear) { dx = x; break; }
        }
        // in Chop mode a double-click on the wave adds a chop: above the wave shows everything again
        const float yBand = WaveformView::bandHeight * 0.5f;
        wv->mouseDoubleClick (mouseEv (wv, { dx, yBand }, { dx, yBand }, false, 2));
        const float len3 = wv->viewLength();
        mouseDrag (wv, at, { 0.0f, -100.0f });  // up: zooms out (already whole)
        const bool okZoom = len1 < 0.3f && std::abs (under - 0.5f) < 0.01f && len2 < len1 * 0.6f && len3 == 1.0f
                         && wv->viewLength() == 1.0f && lines == *sp0->getSlices();
        std::printf ("zoom: drag down -> %.3f (%.3f stays under the pointer), wheel -> %.3f, double-click -> %.1f: %s\n",
                     len1, under, len2, len3, okZoom ? "ok" : "FAILED");
        if (! okZoom) ++failures;

        // state round trip with moved slices and per-slice settings
        juce::MemoryBlock st1, st2;
        proc->getStateInformation (st1);
        std::unique_ptr<juce::AudioProcessor> proc3 (createPluginFilter());
        proc3->setPlayConfigDetails (0, 2, 48000.0, 512);
        proc3->setStateInformation (st1.getData(), (int) st1.getSize());
        proc3->getStateInformation (st2);
        auto* c = dynamic_cast<SqrtSamplerProcessor*> (proc3.get());
        const bool okState = st1 == st2 && c->getSelectedSlice() == 4 && c->paramValue ("pitch") == 7.0f
                          && c->getSlices() != nullptr && *c->getSlices() == *sp0->getSlices();
        std::printf ("state round trip with slice settings: %s\n", okState ? "ok" : "FAILED");
        if (! okState) ++failures;
        setParam (*proc, "reverse", 0.0f);
    }


    // Chop Auto: drag a chop start and the END of the selected chop with the mouse; every edit is
    // one step of "edits", and the host stepping it back (its undo) brings the chops back
    {
        auto pump = [] { juce::MessageManager::getInstance()->runDispatchLoopUntil (300); };
        setParam (*proc, "affect", 0);
        setParam (*proc, "playmode", 1);
        setParam (*proc, "slicemode", 0);
        setParam (*proc, "thresh", -12.0f);
        pump();
        std::unique_ptr<juce::AudioProcessorEditor> ed (proc->createEditor());
        ed->setVisible (true);
        juce::MessageManager::getInstance()->runDispatchLoopUntil (200);
        juce::StringArray buttons;
        collectButtons (*ed, buttons);
        const bool okButtons = buttons.contains ("CHOP") && ! buttons.contains ("TRIGGER") && ! buttons.contains ("REVERSE");
        std::printf ("title bar buttons: %s: %s\n", buttons.joinIntoString (" ").toRawUTF8(), okButtons ? "ok" : "FAILED");
        if (! okButtons) ++failures;

        WaveformView* wv = findWave (*ed);
        auto smp = sp0->getBuiltSample();
        const float total = (float) smp->data.size();
        const float w = (float) wv->getWidth() - 2.0f;
        auto xOf = [&] (float f) { return 1.0f + (f - wv->viewStart()) / wv->viewLength() * w; };
        auto frac = [&] (uint32_t word) { return (float) word * 2.0f / total; };
        const float y = WaveformView::bandHeight + 30.0f, band = WaveformView::bandHeight * 0.5f;
        auto edits = [&] { return (int) sp0->paramValue ("edits"); };
        const int e0 = edits();

        // the chop with the most room after it, its line moved 30 % of the way to the next one
        const auto before = *sp0->getSlices();
        const int n = (int) before.size();
        int k = 1;
        for (int i = 1; i + 1 < n; ++i)
            if (before[(size_t) i + 1] - before[(size_t) i] > before[(size_t) k + 1] - before[(size_t) k]) k = i;
        const float dxF = 0.3f * (frac (before[(size_t) k + 1]) - frac (before[(size_t) k]));
        mouseDrag (wv, { xOf (frac (before[(size_t) k])) + 1.0f, y }, { dxF * w, 0.0f });
        const auto after = *sp0->getSlices();
        bool okStart = n >= 4 && (int) after.size() == n && edits() == e0 + 1;
        float moved = 0.0f;
        if (okStart)
        {
            moved = frac (after[(size_t) k]) - frac (before[(size_t) k]);
            okStart = std::abs (moved - dxF) < 0.003f;
            for (int i = 0; i < n; ++i) if (i != k && after[(size_t) i] != before[(size_t) i]) okStart = false;
        }
        std::printf ("auto chop %d of %d dragged %.4f (wanted %.4f), edits %d -> %d: %s\n", k + 1, n, moved, dxF, e0, edits(),
                     okStart ? "ok" : "FAILED");
        if (! okStart) ++failures;

        // select chop k, drag its END flag to the middle of the chop
        mouseClick (wv, { 0.5f * (xOf (frac (after[(size_t) k])) + xOf (frac (after[(size_t) k + 1]))), y });
        const float endF = frac ((*sp0->getSliceEnds())[(size_t) k]);
        const float target = 0.5f * (frac (after[(size_t) k]) + endF);
        mouseDrag (wv, { xOf (endF) - 8.0f, band }, { (target - endF) * w, 0.0f });
        const float endF2 = frac ((*sp0->getSliceEnds())[(size_t) k]);
        const bool okEnd = sp0->getSelectedSlice() == k && sp0->chopEndMoved (k) && std::abs (endF2 - target) < 0.003f
                        && edits() == e0 + 2 && *sp0->getSlices() == after;
        std::printf ("chop %d END dragged %.4f -> %.4f (wanted %.4f), edits -> %d: %s\n", k + 1, endF, endF2, target, edits(),
                     okEnd ? "ok" : "FAILED");
        if (! okEnd) ++failures;
        snapshot (*ed, "editor_chop_end.png");

        // the chop now stops at its END: one shot, the note sounds about half as long
        auto playLen = [&]
        {
            setParam (*proc, "notemode", 1);
            setParam (*proc, "release", 0.0f);
            const int root = (int) sp0->paramValue ("root");
            int last = 0, block = 0;
            render (*proc, 1.5, [&] (int bb, juce::MidiBuffer& m) {
                if (bb == 0) { m.addEvent (juce::MidiMessage::allNotesOff (1), 0); m.addEvent (juce::MidiMessage::noteOn (1, root + k, (juce::uint8) 127), 1); }
                block = bb;
            });
            juce::ignoreUnused (block);
            // measure in a second pass, block by block
            render (*proc, 0.05, [&] (int bb, juce::MidiBuffer& m) { if (bb == 0) m.addEvent (juce::MidiMessage::allNotesOff (1), 0); });
            juce::AudioBuffer<float> buf (2, 512);
            juce::MidiBuffer midi;
            midi.addEvent (juce::MidiMessage::noteOn (1, root + k, (juce::uint8) 127), 0);
            for (int b = 0; b < 140; ++b)
            {
                buf.clear();
                proc->processBlock (buf, midi);
                midi.clear();
                if (buf.getMagnitude (0, 0, 512) > 0.002f) last = b;
            }
            setParam (*proc, "notemode", 0);
            setParam (*proc, "release", 0.3f);
            return (float) (last + 1) * 512.0f / 48000.0f;
        };
        const float cutLen = playLen();
        const float wantLen = (endF2 - frac (after[(size_t) k])) * (total - 2.0f) / (float) smp->rate;

        // host undo: "edits" back one step -> END back, chop start still moved; two steps -> as detected;
        // redo -> both again
        setParam (*proc, "edits", (float) (e0 + 1));
        pump();
        const bool u1 = ! sp0->chopEndMoved (k) && *sp0->getSlices() == after;
        setParam (*proc, "edits", (float) e0);
        pump();
        const bool u0 = *sp0->getSlices() == before;
        setParam (*proc, "edits", (float) (e0 + 2));
        pump();
        const bool r2 = sp0->chopEndMoved (k) && *sp0->getSlices() == after;
        const bool okUndo = u1 && u0 && r2 && std::abs (cutLen - wantLen) < 0.03f;
        std::printf ("chop %d plays %.3f s (END says %.3f s); host undo: END back %s, start back %s, redo %s: %s\n", k + 1,
                     cutLen, wantLen, u1 ? "yes" : "no", u0 ? "yes" : "no", r2 ? "yes" : "no", okUndo ? "ok" : "FAILED");
        if (! okUndo) ++failures;

        // state round trip keeps the moved chop and its END
        juce::MemoryBlock st1, st2;
        proc->getStateInformation (st1);
        std::unique_ptr<juce::AudioProcessor> proc4 (createPluginFilter());
        proc4->setPlayConfigDetails (0, 2, 48000.0, 512);
        proc4->setStateInformation (st1.getData(), (int) st1.getSize());
        proc4->getStateInformation (st2);
        auto* d = dynamic_cast<SqrtSamplerProcessor*> (proc4.get());
        const bool okChopState = st1 == st2 && d->getSlices() != nullptr && *d->getSlices() == after
                              && d->getSliceEnds() != nullptr && *d->getSliceEnds() == *sp0->getSliceEnds() && d->chopEndMoved (k);
        std::printf ("state round trip with moved chop starts and ENDs: %s\n", okChopState ? "ok" : "FAILED");
        if (! okChopState) ++failures;

        // double-click the END: back to the next chop; a new threshold detects the chops again
        wv->mouseDoubleClick (mouseEv (wv, { xOf (endF2) - 8.0f, band }, { xOf (endF2) - 8.0f, band }, false, 2));
        const bool resetEnd = ! sp0->chopEndMoved (k) && edits() == e0 + 3;
        setParam (*proc, "thresh", -13.0f);
        pump();
        setParam (*proc, "thresh", -12.0f);
        pump();
        const bool redetect = *sp0->getSlices() == before;
        std::printf ("double-click END: back %s; new threshold: chops detected again %s: %s\n", resetEnd ? "yes" : "no",
                     redetect ? "yes" : "no", resetEnd && redetect ? "ok" : "FAILED");
        if (! (resetEnd && redetect)) ++failures;

        // loading a sample is a step too: the host's undo brings the previous sample back
        {
            juce::File wav = juce::File::getCurrentWorkingDirectory().getChildFile ("check_tone.wav");
            wav.deleteFile();
            {
                juce::WavAudioFormat fmt;
                std::unique_ptr<juce::AudioFormatWriter> wr (fmt.createWriterFor (new juce::FileOutputStream (wav), 44100.0, 1, 16, {}, 0));
                juce::AudioBuffer<float> tone (1, 44100);
                for (int i = 0; i < 44100; ++i) tone.setSample (0, i, 0.5f * std::sin ((float) i * 0.05f));
                wr->writeFromAudioSampleBuffer (tone, 0, 44100);
            }
            const auto prevName = sp0->getSampleName();
            const int eBefore = edits();
            const bool loaded = sp0->loadSampleFile (wav);
            const bool stepped = edits() == (eBefore + 1) % 10000 && sp0->getSampleName() == "check_tone";
            setParam (*proc, "edits", (float) eBefore);
            pump();
            const bool back = sp0->getSampleName() == prevName && *sp0->getSlices() == before;
            setParam (*proc, "edits", (float) (eBefore + 1));
            pump();
            const bool fwd = sp0->getSampleName() == "check_tone";
            const bool okLoad = loaded && stepped && back && fwd;
            std::printf ("load = one step; host undo -> \"%s\" again %s, redo -> tone %s: %s\n", prevName.toRawUTF8(),
                         back ? "yes" : "no", fwd ? "yes" : "no", okLoad ? "ok" : "FAILED");
            if (! okLoad) ++failures;
            wav.deleteFile();
        }
    }

    // every Chop mode: double-click on the wave adds a chop, on a chop line deletes it
    {
        auto pump = [] { juce::MessageManager::getInstance()->runDispatchLoopUntil (300); };
        std::unique_ptr<juce::AudioProcessorEditor> ed (proc->createEditor());
        ed->setVisible (true);
        WaveformView* wv = findWave (*ed);
        const float w = (float) wv->getWidth() - 2.0f;
        auto xOf = [&] (float f) { return 1.0f + (f - wv->viewStart()) / wv->viewLength() * w; };
        const float y = WaveformView::bandHeight + 30.0f;
        auto dbl = [&] (float x) { wv->mouseDoubleClick (mouseEv (wv, { x, y }, { x, y }, false, 2)); };
        juce::String report;
        bool okAll = true;
        for (int mode : { 1, 0, 2 })
        {
            setParam (*proc, "slicemode", (float) mode);
            if (mode == 1) setParam (*proc, "slices", 0);
            pump();
            auto smp = sp0->getBuiltSample();
            const float total = (float) smp->data.size();
            const auto before = *sp0->getSlices();
            const int e0 = (int) sp0->paramValue ("edits");
            // a new chop in the middle of the widest chop
            int k = 0;
            for (int i = 0; i + 1 < (int) before.size(); ++i)
                if (before[(size_t) i + 1] - before[(size_t) i] > before[(size_t) k + 1] - before[(size_t) k]) k = i;
            if (before.size() == 1) k = 0;
            const uint32_t endK = k + 1 < (int) before.size() ? before[(size_t) k + 1] : (uint32_t) (total / 2);
            const float fNew = (float) (before[(size_t) k] + endK) / total;     // midpoint, as a fraction of the bytes
            dbl (xOf (fNew));
            const auto added = *sp0->getSlices();
            const bool okAdd = added.size() == before.size() + 1 && sp0->getSelectedSlice() == k + 1
                            && (int) sp0->paramValue ("edits") == e0 + 1;
            // double-click on that new line deletes it again
            dbl (xOf ((float) added[(size_t) k + 1] * 2.0f / total));
            const auto removed = *sp0->getSlices();
            bool okDel = removed.size() == before.size();
            for (size_t i = 0; okDel && i < removed.size(); ++i) okDel = (int64_t) removed[i] - (int64_t) before[i] <= 1 && (int64_t) before[i] - (int64_t) removed[i] <= 1;
            report << (mode == 0 ? "auto" : mode == 1 ? "regular" : "manual") << " " << (int) before.size() << " -> "
                   << (int) added.size() << " -> " << (int) removed.size() << (okAdd && okDel ? "" : " (!)") << "; ";
            okAll = okAll && okAdd && okDel;
        }
        std::printf ("double-click adds a chop, on its line deletes it: %s%s\n", report.toRawUTF8(), okAll ? "ok" : "FAILED");
        if (! okAll) ++failures;
        setParam (*proc, "slicemode", 1);
        setParam (*proc, "slices", 0);
        pump();
    }

    // GENERATE: closed by default; open it, the pattern follows the chops in order at temperature 0,
    // plays with the host transport, can be edited with the mouse, GENERATE makes a new one
    {
        auto pump = [] { juce::MessageManager::getInstance()->runDispatchLoopUntil (300); };
        std::unique_ptr<juce::AudioProcessorEditor> edp (proc->createEditor());
        auto* ed = dynamic_cast<SqrtSamplerEditor*> (edp.get());
        ed->setVisible (true);
        const int h0 = ed->getHeight();
        auto* grid = findChild<StepGrid> (*ed);
        auto* disc = findChild<DisclosureButton> (*ed);
        const bool closed = ! ed->generateOpen() && grid != nullptr && ! grid->isVisible() && h0 == SqrtSamplerEditor::designHeight;
        disc->mouseDown (mouseEv (nullptr, {}, {}, false));
        pump();
        const bool opened = ed->generateOpen() && grid->isVisible() && ed->getHeight() == SqrtSamplerEditor::expandedHeight;
        std::printf ("generate panel: closed at start %s (height %d), opens to %d: %s\n", closed ? "yes" : "no", h0, ed->getHeight(),
                     closed && opened ? "ok" : "FAILED");
        if (! (closed && opened)) ++failures;

        // temperature 0, 8 regular chops of a 16-beat break at 1/16: chop k on step 8k, holds between
        setParam (*proc, "gen_temp", 0.0f);
        setParam (*proc, "gen_pitch", 0.0f);
        setParam (*proc, "gen_stretch", 0.0f);
        setParam (*proc, "gen_rev", 0.0f);
        setParam (*proc, "notemode", 0);
        pump();
        auto pat = *sp0->getPattern();
        // the sample (the test tone loaded above: 1 s) lasts SB beats at 120 BPM: each of the 8 chops SB / 8 beats
        auto smpNow = sp0->getBuiltSample();
        const double SB = sqs::estimateSampleBeats ((double) (smpNow->data.size() - 2) / smpNow->rate, 120.0);
        const int perChop = juce::jmax (1, (int) std::lround (SB / 8.0 / 0.25));
        bool inOrder = pat.size() == 64 && ! sp0->patternEdited() && sp0->numChops() == 8;
        for (int i = 0; i < 64 && inOrder; ++i)
        {
            const int chop = (i / perChop) % 8;
            inOrder = (i % perChop == 0) ? (pat[(size_t) i].type == sqs::StepType::Play && pat[(size_t) i].chop == chop)
                                         : pat[(size_t) i].type == sqs::StepType::Hold;
        }
        setParam (*proc, "gen_temp", 0.8f);
        pump();
        auto hot = *sp0->getPattern();
        int diff = 0;
        for (int i = 0; i < 64; ++i) diff += hot[(size_t) i] != pat[(size_t) i];
        std::printf ("generate: temperature 0 = the 8 chops in order (%d steps each) %s, temperature 0.8 changes %d steps: %s\n",
                     perChop, inOrder ? "yes" : "no", diff, inOrder && diff > 5 ? "ok" : "FAILED");
        if (! (inOrder && diff > 5)) ++failures;

        // play it with a host transport at 136 BPM: steps advance, it sounds, stops with the transport
        TestPlayHead ph;
        ph.bpm = 136.0;
        proc->setPlayHead (&ph);
        setParam (*proc, "gen_on", 1.0f);
        pump();
        float genPeak = 0.0f;
        std::set<int> stepsSeen;
        {
            const double ppqPerBlock = 512.0 / 48000.0 * ph.bpm / 60.0;
            juce::AudioBuffer<float> buf (2, 512);
            juce::MidiBuffer midi;
            for (int b = 0; b < 200; ++b)
            {
                buf.clear();
                proc->processBlock (buf, midi);
                ph.ppq += ppqPerBlock;
                genPeak = std::max (genPeak, buf.getMagnitude (0, 0, 512));
                stepsSeen.insert (sp0->playingStep());
            }
            ph.playing = false;
            buf.clear();
            proc->processBlock (buf, midi);
        }
        const int stoppedStep = sp0->playingStep();
        const bool okPlay = genPeak > 0.01f && stepsSeen.size() >= 18 && stoppedStep == -1 && proc->getParameters().size() > 0
                         && sp0->playMode() == 1;
        std::printf ("generate plays with the transport: peak %.3f, %d different steps, stops with it %s, Chop mode %s: %s\n",
                     genPeak, (int) stepsSeen.size(), stoppedStep == -1 ? "yes" : "no", sp0->playMode() == 1 ? "yes" : "no",
                     okPlay ? "ok" : "FAILED");
        if (! okPlay) ++failures;
        snapshot (*ed, "editor_generate.png");

        // edit with the mouse: click step 2's CHOP cell (hold -> rest), drag step 1's chop up, pitch drag on step 1
        const int e0 = (int) sp0->paramValue ("edits");
        auto cellCentre = [&] (StepGrid::Lane lane, int i) { return grid->cellRect (lane, i).getCentre(); };
        auto gridEv = [&] (juce::Point<float> at, juce::Point<float> down, bool dragged, int clicks = 1)
        {
            const auto now = juce::Time::getCurrentTime();
            return juce::MouseEvent (juce::Desktop::getInstance().getMainMouseSource(), at, juce::ModifierKeys::leftButtonModifier,
                                     0.0f, 0.0f, 0.0f, 0.0f, 0.0f, grid, grid, now, down, now, clicks, dragged);
        };
        auto gclick = [&] (juce::Point<float> at) { grid->mouseDown (gridEv (at, at, false)); grid->mouseUp (gridEv (at, at, false)); };
        auto gdrag = [&] (juce::Point<float> from, juce::Point<float> delta)
        {
            grid->mouseDown (gridEv (from, from, false));
            for (int k = 1; k <= 8; ++k) grid->mouseDrag (gridEv (from + delta * ((float) k / 8.0f), from, true));
            grid->mouseUp (gridEv (from + delta, from, true));
        };
        const auto before = *sp0->getPattern();
        const auto t1 = before[1].type;
        gclick (cellCentre (StepGrid::Lane::Chop, 1));
        const auto afterClick = (*sp0->getPattern())[1];
        gdrag (cellCentre (StepGrid::Lane::Chop, 0), { 0.0f, -18.0f });          // 3 chops up
        const auto afterDrag = (*sp0->getPattern())[0];
        gdrag (cellCentre (StepGrid::Lane::Pitch, 0), { 0.0f, -21.0f });         // +7 semitones
        const auto afterPitch = (*sp0->getPattern())[0];
        gclick (cellCentre (StepGrid::Lane::Stretch, 0));
        const auto afterStretch = (*sp0->getPattern())[0];
        auto nextType = [] (sqs::StepType t) { return t == sqs::StepType::Play ? sqs::StepType::Hold : t == sqs::StepType::Hold ? sqs::StepType::Rest : sqs::StepType::Play; };
        const bool okEdit = afterClick.type == nextType (t1) && afterDrag.type == sqs::StepType::Play
                         && afterDrag.chop == std::min (before[0].chop + 3, sp0->numChops() - 1) && afterPitch.pitch == 7
                         && afterStretch.stretch != before[0].stretch && sp0->patternEdited()
                         && (int) sp0->paramValue ("edits") == e0 + 4;
        std::printf ("grid edits: step 2 %d -> %d, step 1 chop %d -> %d, pitch %+d, stretch %s, edits %d -> %d: %s\n",
                     (int) t1, (int) afterClick.type, before[0].chop + 1, afterDrag.chop + 1, (int) afterPitch.pitch,
                     afterStretch.stretch ? "on" : "off", e0, (int) sp0->paramValue ("edits"), okEdit ? "ok" : "FAILED");
        if (! okEdit) ++failures;

        // an edited pattern stays when the settings move; host undo takes the last edit back
        setParam (*proc, "gen_temp", 0.2f);
        pump();
        const bool kept = (*sp0->getPattern())[0] == afterStretch;
        setParam (*proc, "edits", (float) (e0 + 3));
        pump();
        const bool undone = (*sp0->getPattern())[0] == afterPitch;
        setParam (*proc, "edits", (float) (e0 + 4));
        pump();

        // state round trip keeps the edited pattern and the open panel
        juce::MemoryBlock st1, st2;
        proc->getStateInformation (st1);
        std::unique_ptr<juce::AudioProcessor> proc5 (createPluginFilter());
        proc5->setPlayConfigDetails (0, 2, 48000.0, 512);
        proc5->setStateInformation (st1.getData(), (int) st1.getSize());
        proc5->getStateInformation (st2);
        auto* q = dynamic_cast<SqrtSamplerProcessor*> (proc5.get());
        const bool okGenState = st1 == st2 && q->patternEdited() && *q->getPattern() == *sp0->getPattern() && q->generatePanelOpen();

        // GENERATE button: a new pattern, not edited any more
        const auto edited = *sp0->getPattern();
        auto* genButton = [&]() -> juce::Button*
        {
            std::function<juce::Button* (juce::Component&)> find = [&] (juce::Component& c) -> juce::Button*
            {
                if (auto* b = dynamic_cast<RetroButton*> (&c); b != nullptr && b->getButtonText() == "GENERATE") return b;
                for (auto* ch : c.getChildren()) if (auto* r = find (*ch)) return r;
                return nullptr;
            };
            return find (*ed);
        }();
        if (genButton != nullptr) genButton->triggerClick();
        pump();
        const bool fresh = genButton != nullptr && ! sp0->patternEdited() && *sp0->getPattern() != edited;
        std::printf ("edited pattern kept when TEMP moves %s, host undo %s, state round trip %s, GENERATE -> new pattern %s: %s\n",
                     kept ? "yes" : "no", undone ? "yes" : "no", okGenState ? "yes" : "no", fresh ? "yes" : "no",
                     kept && undone && okGenState && fresh ? "ok" : "FAILED");
        if (! (kept && undone && okGenState && fresh)) ++failures;

        disc->mouseDown (mouseEv (nullptr, {}, {}, false));
        const bool closedAgain = ! ed->generateOpen() && ed->getHeight() == SqrtSamplerEditor::designHeight;
        std::printf ("generate panel closes again: %s\n", closedAgain ? "ok" : "FAILED");
        if (! closedAgain) ++failures;
        setParam (*proc, "gen_on", 0.0f);
        proc->setPlayHead (nullptr);
    }

    // a picture of GENERATE on the built-in break, playing
    {
        std::unique_ptr<juce::AudioProcessor> p6 (createPluginFilter());
        p6->setPlayConfigDetails (0, 2, 48000.0, 512);
        p6->prepareToPlay (48000.0, 512);
        auto* s6 = dynamic_cast<SqrtSamplerProcessor*> (p6.get());
        s6->setGeneratePanelOpen (true);
        setParam (*p6, "gen_temp", 0.45f);
        setParam (*p6, "gen_pitch", 0.35f);
        setParam (*p6, "gen_stretch", 0.25f);
        setParam (*p6, "gen_on", 1.0f);
        juce::MessageManager::getInstance()->runDispatchLoopUntil (300);
        TestPlayHead ph;
        ph.bpm = 136.0;
        p6->setPlayHead (&ph);
        juce::AudioBuffer<float> buf (2, 512);
        juce::MidiBuffer midi;
        for (int b = 0; b < 150; ++b) { buf.clear(); p6->processBlock (buf, midi); ph.ppq += 512.0 / 48000.0 * ph.bpm / 60.0; }
        std::unique_ptr<juce::AudioProcessorEditor> ed (p6->createEditor());
        ed->setVisible (true);
        juce::MessageManager::getInstance()->runDispatchLoopUntil (200);
        snapshot (*ed, "editor_generate_break.png");
        p6->setPlayHead (nullptr);
    }

    std::printf (failures ? "%d FAILED\n" : "all plugin checks passed\n", failures);
    return failures ? 1 : 0;
}
