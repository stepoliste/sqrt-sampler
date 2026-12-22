#include "PluginEditor.h"

namespace
{
constexpr int margin = 8;
constexpr int gap = 6;
constexpr int titleBarHeight = 20;
constexpr int topBarBottom = 52;
constexpr int waveY = 58, waveH = 212;
constexpr int rowH = 90;
constexpr int rowY[3] { 276, 372, 468 };
const char* const productTitle = "SQRT SAMPLER";
} // namespace

template <typename T, typename... Args>
T& SqrtSamplerEditor::make (Args&&... args)
{
    auto component = std::make_unique<T> (std::forward<Args> (args)...);
    T& ref = *component;
    content.addAndMakeVisible (ref);
    owned.push_back (std::move (component));
    return ref;
}

juce::RangedAudioParameter& SqrtSamplerEditor::param (const char* id)
{
    auto* p = proc.apvts.getParameter (id);
    jassert (p != nullptr);
    return *p;
}

ValueBox& SqrtSamplerEditor::knob (const char* id, const char* label) { return make<ValueBox> (param (id), label); }
ToggleBox& SqrtSamplerEditor::toggle (const char* id, const char* label) { return make<ToggleBox> (param (id), label); }
ChoiceBox& SqrtSamplerEditor::choice (const char* id, const char* label) { return make<ChoiceBox> (param (id), label); }
Panel& SqrtSamplerEditor::panel (const char* title, bool inverted) { return make<Panel> (title, inverted); }

SqrtSamplerEditor::SqrtSamplerEditor (SqrtSamplerProcessor& p) : AudioProcessorEditor (p), proc (p)
{
    setLookAndFeel (&lookAndFeel);
    addAndMakeVisible (content);
    content.setBounds (0, 0, designWidth, designHeight);

    buildRows();
    buildGenerate();

    tooltips = std::make_unique<juce::TooltipWindow> (&content, 700);

    setResizable (true, true);
    setSize (designWidth, designHeight);
    setGenerateOpen (proc.generatePanelOpen());

    timerCallback();
    startTimerHz (15);
}

SqrtSamplerEditor::~SqrtSamplerEditor()
{
    stopTimer();
    tooltips.reset();
    setLookAndFeel (nullptr);
}

void SqrtSamplerEditor::paint (juce::Graphics& g)
{
    g.fillAll (retro::paper);
}

void SqrtSamplerEditor::resized()
{
    content.setTransform (juce::AffineTransform::scale ((float) getWidth() / (float) designWidth));
}

void SqrtSamplerEditor::buildRows()
{
    using Row = std::vector<PanelRow>;

    // ---- top bar
    loadButton = &make<RetroButton> ("LOAD", true);
    loadButton->onClick = [this] { openChooser(); };
    loadButton->setTooltip ("Load a sample (or drop a file on the window)");

    // ---- waveform panel with the play mode tabs and the stretch switch in its title bar
    wavePanel = &panel ("SAMPLE");
    wave = &make<WaveformView> (proc);
    normalTab = &make<RetroButton> ("NORMAL");
    normalTab->bindChoice (param ("playmode"), 0);
    normalTab->setTooltip ("Play the sample from Start, with its loop");
    chopTab = &make<RetroButton> ("CHOP");
    chopTab->bindChoice (param ("playmode"), 1);
    chopTab->setTooltip ("One chop per key, from the root key up; drag the chop starts and the END of the selected chop");
    holdTab = &make<RetroButton> ("HOLD");
    holdTab->bindToggle (param ("hold"));
    holdTab->setTooltip ("Hold: a key keeps playing after you let it go (the same key again starts it over)."
                         " Switch off to release the held notes");
    stretchTab = &make<RetroButton> ("STRETCH");
    stretchTab->bindToggle (param ("stretch"));
    stretchTab->setTooltip ("Time stretch on / off (works live)");

    // ---- row 1: Amiga, Sample, Pitch
    {
        auto& model = choice ("model", "MODEL");
        auto& voices = knob ("voices", "VOICES");
        voices.setTooltip ("Voices: how many Paula channels the notes may use (Smooth stretch uses two per note)");
        auto& rate = knob ("srate", "RATE Hz");
        rate.setTooltip ("Sampling rate in Hz, as ProTracker notes: C-1 4144 .. C-2 8287 .. C-3 16574 .. B-3 31388 (PAL)."
                         " Notes keep playing at the same pitch when you change it");
        auto& filter = choice ("quality", "INPUT FILTER");
        auto& format = choice ("format", "FORMAT");
        format.setTooltip ("Paula 8-bit: signed bytes, as on the Amiga.  S950 12-bit: 12-bit samples and DAC, like the Akai S950"
                           " (16 times finer steps, 24 dB less quantisation noise); everything else stays the same");
        auto& pitch = knob ("pitch", "PITCH");
        pitch.setTooltip ("Pitch in semitones, on top of the keys (chops too)");
        rows[0] = Row {
            { &panel ("Amiga"), { { &model, nullptr, 1.3f, true }, { &toggle ("led", "LED") }, { &voices }, { &knob ("gain", "GAIN dB") } } },
            { &panel ("Sample"), { { &rate }, { &filter, nullptr, 1.45f, true }, { &format, nullptr, 1.45f, true } } },
            { &panel ("Pitch"), { { &knob ("root", "ROOT") }, { &knob ("finetune", "FINETUNE") }, { &pitch } } },
        };
    }

    // ---- row 2: Play, Chops, Amp Env
    {
        auto& start = knob ("start", "START");
        auto& loop = toggle ("loop", "LOOP");
        auto& pp = toggle ("pingpong", "PING-PONG");
        pp.setTooltip ("Ping-pong: the loop plays forwards, then backwards");
        auto& ls = knob ("loopstart", "LOOP START");
        auto& le = knob ("loopend", "END");
        le.setTooltip ("END: where the sample stops (Gate and One shot), and the end of the loop when it loops."
                       " Also the END flag above the wave");
        auto& rev = toggle ("reverse", "REVERSE");
        rev.setTooltip ("Reverse: from the end down to Start, or the loop backwards (Chop: the chop backwards)");
        playControls = { &start, &loop, &pp, &ls, &le };
        loopControls = { &loop, &pp, &ls };
        pingPongControls = { &pp };

        auto& affect = choice ("affect", "AFFECT");
        affect.setTooltip ("Group: PITCH, REVERSE, STRETCH, SPEED, LENGTH set every chop."
                           "  Single: they set the chop you click on the wave, each chop keeps its own");
        auto& smode = choice ("slicemode", "CHOP MODE");
        auto& steps = choice ("slices", "STEPS");
        auto& thresh = knob ("thresh", "THRESH dB");
        auto& sens = knob ("sens", "SENS");
        thresh.setTooltip ("Auto slicing: level a hit must reach (also drag the dotted line on the wave)");
        sens.setTooltip ("Auto slicing: how small an energy jump above the threshold still starts a chop");
        sliceControls = { &affect, &smode, &steps, &thresh, &sens };
        autoControls = { &thresh, &sens };
        regularControls = { &steps };

        auto& note = choice ("notemode", "NOTE");
        note.setTooltip ("Gate: plays while the key is held.  One shot: plays the whole sample or chop");

        playPanel = &panel ("Play");
        slicePanel = &panel ("Chops");
        rows[1] = Row {
            { playPanel, { { &start }, { &loop }, { &pp }, { &ls }, { &le }, { &rev } } },
            { slicePanel, { { &affect, nullptr, 1.35f, true }, { &smode, &steps, 1.9f, true }, { &thresh }, { &sens } } },
            { &panel ("Amp Env"), { { &note, nullptr, 1.5f, true }, { &knob ("attack", "ATTACK") }, { &knob ("decay", "DECAY") }, { &knob ("sustain", "SUSTAIN") },
                                    { &knob ("release", "RELEASE") }, { &knob ("velsens", "VELO") } } },
        };
    }

    // ---- row 3: Time Stretch, S950 Filter
    {
        auto& on = toggle ("stretch", "STRETCH");
        auto& mode = choice ("stmode", "MODE");
        auto& dir = choice ("direction", "DIRECTION");
        auto& grains = knob ("grains", "GRAINS");
        auto& spray = knob ("spray", "SPRAY ms");
        grainControls = { &dir, &grains, &spray };
        auto& grit = knob ("grit", "GRIT");
        grit.setTooltip ("Hard: how the segments are cut. 0 = matched to the waveform (clean),"
                         " 1 = on a fixed grid like the Akai samplers (metallic, stuttering; short LENGTH = ring-mod tone)");
        hardControls = { &grit };
        stretchPanel = &panel ("Time Stretch");
        rows[2] = Row {
            { stretchPanel, { { &on }, { &mode, &dir, 1.9f, true }, { &knob ("speed", "SPEED") }, { &knob ("grain", "LENGTH ms") },
                              { &grit }, { &grains }, { &spray } } },
            { &panel ("S950 Filter"), { { &knob ("cutoff", "CUTOFF") }, { &knob ("reso", "RESO") }, { &knob ("keytrack", "KEY") },
                                        { &knob ("fvel", "VEL>CUT") } } },
        };
    }

    // panels sit behind their controls
    for (auto& component : owned)
        if (dynamic_cast<Panel*> (component.get()) != nullptr)
            component->toBack();

    layoutTop();
    for (int r = 0; r < 3; ++r)
        layoutRow (rows[r], rowY[r], rowH);
}

void SqrtSamplerEditor::layoutTop()
{
    loadButton->setBounds (12, 26, 72, 20);
    nameBox = { 96, 26, 260, 20 };
    infoArea = { nameBox.getRight() + 12, 22, designWidth - margin - 8 - nameBox.getRight() - 12, 28 };

    wavePanel->setBounds (margin, waveY, designWidth - 2 * margin, waveH);
    wave->setBounds (wavePanel->getBounds().withTrimmedTop (Panel::headerHeight + 2).reduced (6, 2));

    auto header = wavePanel->headerSpace().translated (wavePanel->getX(), wavePanel->getY());
    stretchTab->setBounds (header.removeFromRight (78).reduced (3, 1));
    header.removeFromRight (12);
    chopTab->setBounds (header.removeFromRight (78).reduced (3, 1));
    normalTab->setBounds (header.removeFromRight (78).reduced (3, 1));
    header.removeFromRight (12);
    holdTab->setBounds (header.removeFromRight (78).reduced (3, 1));
}

// ---- GENERATE: the chop sequencer, below everything, closed by default ---------------------

namespace
{
constexpr int stripY = 562, stripH = 18;
constexpr int genY = 582, genH = 186;
} // namespace

void SqrtSamplerEditor::buildGenerate()
{
    genDisclosure = &make<DisclosureButton> ("GENERATE");
    genDisclosure->setTooltip ("Show / hide the chop sequencer");
    juce::Component::SafePointer<SqrtSamplerEditor> safe (this);
    genDisclosure->onClick = [safe] { if (safe != nullptr) safe->setGenerateOpen (! safe->genOpen); };

    genPanel = &panel ("Generate");
    auto& on = toggle ("gen_on", "ON");
    on.setTooltip ("Generate on: the pattern plays the chops with the host's transport, in time"
                   " (standalone app: always, at 120 BPM)");
    generateButton = &make<RetroButton> ("GENERATE", true);
    generateButton->setTooltip ("A new random pattern from the settings (it replaces your edits)");
    generateButton->onClick = [safe] { if (safe != nullptr) safe->proc.generate(); };
    auto& temp = knob ("gen_temp", "TEMP");
    temp.setTooltip ("Temperature: how chaotic the chops get. 0 = the chops in their order (the sample as it was),"
                     " higher = repeats, other chops, rests, extra hits");
    auto& steps = choice ("gen_steps", "STEPS");
    steps.setTooltip ("How many steps the pattern loops");
    auto& rate = choice ("gen_rate", "RATE");
    rate.setTooltip ("Length of a step");
    auto& pitch = knob ("gen_pitch", "PITCH");
    pitch.setTooltip ("Chance that a step gets another pitch");
    auto& range = knob ("gen_range", "RANGE");
    range.setTooltip ("Largest pitch change, in semitones (octaves and fifths come first)");
    auto& stretch = knob ("gen_stretch", "STRETCH");
    stretch.setTooltip ("Chance that a step is time-stretched (with the Time Stretch panel's mode, speed and length)");
    auto& speed = knob ("gen_speed", "SPEED");
    speed.setTooltip ("Speed of the stretched steps (mode and length come from the Time Stretch panel)");
    auto& rev = knob ("gen_rev", "REVERSE");
    rev.setTooltip ("Chance that a step plays backwards");
    auto& gate = knob ("gen_gate", "GATE");
    gate.setTooltip ("How long a note lasts in its last step (1 = up to the next step)");
    grid = &make<StepGrid> (proc);

    genItems = { { &on, 1.0f }, { generateButton, 1.5f }, { &temp, 1.0f }, { &steps, 1.1f }, { &rate, 1.1f },
                 { &pitch, 1.0f }, { &range, 1.0f }, { &stretch, 1.0f }, { &speed, 1.0f }, { &rev, 1.0f }, { &gate, 1.0f } };
    genChoices = { &steps, &rate };
    layoutGenerate();
}

void SqrtSamplerEditor::layoutGenerate()
{
    genDisclosure->setBounds (12, stripY, 110, stripH);
    genPanel->setBounds (margin, genY, designWidth - 2 * margin, genH);
    constexpr int pad = 7;
    float units = 0.0f;
    for (auto& it : genItems) units += it.second;
    const float unit = (float) (genPanel->getWidth() - 2 * pad) / units;
    const int top = genY + Panel::headerHeight + 3;
    float x = (float) (margin + pad);
    for (auto& [c, u] : genItems)
    {
        const int w = juce::roundToInt (u * unit), ix = juce::roundToInt (x);
        const bool isChoice = std::find (genChoices.begin(), genChoices.end(), c) != genChoices.end();
        if (c == generateButton)        c->setBounds (ix + 6, top + 13, w - 12, 22);
        else if (isChoice)              c->setBounds (ix + 2, top + (ValueBox::preferredHeight - ChoiceBox::preferredHeight) / 2, w - 6, ChoiceBox::preferredHeight);
        else                            c->setBounds (ix, top, w, ValueBox::preferredHeight);
        x += (float) w;
    }
    const int gy = top + ValueBox::preferredHeight + 6;
    grid->setBounds (margin + 6, gy, designWidth - 2 * margin - 12, genY + genH - 6 - gy);
}

void SqrtSamplerEditor::setGenerateOpen (bool open)
{
    genOpen = open;
    proc.setGeneratePanelOpen (open);
    genDisclosure->setOpen (open);
    genPanel->setVisible (open);
    grid->setVisible (open);
    for (auto& it : genItems) it.first->setVisible (open);

    const int h = open ? expandedHeight : designHeight;
    const double scale = (double) getWidth() / (double) designWidth;
    content.setSize (designWidth, h);
    setResizeLimits (designWidth * 6 / 10, h * 6 / 10, designWidth * 2, h * 2);
    if (auto* c = getConstrainer())
        c->setFixedAspectRatio ((double) designWidth / (double) h);
    setSize (juce::roundToInt (designWidth * scale), juce::roundToInt (h * scale));
    content.repaint();
}

void SqrtSamplerEditor::layoutRow (std::vector<PanelRow>& row, int y, int height)
{
    constexpr int pad = 7;
    float totalUnits = 0.0f;
    for (auto& pr : row)
        for (auto& item : pr.items)
            totalUnits += item.units;

    const int panels = (int) row.size();
    const float unit = (float) (designWidth - 2 * margin - gap * (panels - 1) - 2 * pad * panels) / totalUnits;

    float x = (float) margin;
    for (int i = 0; i < panels; ++i)
    {
        auto& pr = row[(size_t) i];
        float units = 0.0f;
        for (auto& item : pr.items)
            units += item.units;

        int w = juce::roundToInt (units * unit) + 2 * pad;
        if (i == panels - 1)
            w = designWidth - margin - juce::roundToInt (x);
        pr.panel->setBounds (juce::roundToInt (x), y, w, height);

        const int top = y + Panel::headerHeight + 2;
        const int inner = height - Panel::headerHeight - 2 - 4;
        float cx = x + (float) pad;
        for (auto& item : pr.items)
        {
            const int iw = juce::roundToInt (item.units * unit);
            const int ix = juce::roundToInt (cx);
            if (! item.choice)
                item.first->setBounds (ix, top + (inner - ValueBox::preferredHeight) / 2, iw, ValueBox::preferredHeight);
            else if (item.second == nullptr)
                item.first->setBounds (ix + 2, top + (inner - ChoiceBox::preferredHeight) / 2, iw - 6, ChoiceBox::preferredHeight);
            else
            {
                const int h = inner / 2;
                item.first->setBounds (ix + 2, top + 1, iw - 6, h);
                item.second->setBounds (ix + 2, top + 1 + h, iw - 6, h);
            }
            cx += (float) iw;
        }
        x += (float) w + (float) gap;
    }
}

void SqrtSamplerEditor::timerCallback()
{
    const bool trigger = proc.playMode() == 1;
    const int slice = proc.sliceMode();
    const bool grain = proc.stretchMode() == 2;
    auto dimAll = [] (const std::vector<juce::Component*>& list, bool active)
    {
        for (auto* c : list)
            c->setAlpha (active ? 1.0f : 0.4f);
    };
    dimAll (playControls, ! trigger);
    if (! trigger)
    {
        const bool loopUsable = proc.paramValue ("notemode") < 0.5f;   // one shot plays straight to the end
        dimAll (loopControls, loopUsable);
        if (loopUsable)
            dimAll (pingPongControls, proc.loopOn());
    }
    dimAll (sliceControls, trigger);
    if (trigger)
    {
        dimAll (autoControls, slice == 0);
        dimAll (regularControls, slice == 1);
    }
    dimAll (grainControls, grain);
    dimAll (hardControls, proc.stretchMode() == 0);
    stretchPanel->setInverted (proc.stretchOn());
    playPanel->setInverted (! trigger);
    slicePanel->setInverted (trigger);

    // GENERATE: inverted title when on, status and the step under the mouse in the strip
    genPanel->setInverted (proc.paramValue ("gen_on") > 0.5f);
    juce::String status = proc.paramValue ("gen_on") > 0.5f ? "ON" : "OFF";
    status << "   " << proc.genLength() << " steps of " << param ("gen_rate").getCurrentValueAsText()
           << "   temperature " << juce::String (proc.paramValue ("gen_temp"), 2)
           << (proc.patternEdited() ? "   (edited)" : "");
    const auto hover = genOpen ? grid->hoverText() : juce::String();
    if (status != shownGenStatus || hover != shownHover)
    {
        shownGenStatus = status;
        shownHover = hover;
        content.repaint (0, stripY - 2, designWidth, stripH + 4);
    }

    // top bar: name and info
    const auto name = proc.getSampleName();
    const auto info = proc.getSampleInfo();
    if (name != shownName || info != shownInfo)
    {
        shownName = name;
        shownInfo = info;
        content.repaint (0, titleBarHeight, designWidth, topBarBottom - titleBarHeight);
    }
}

void SqrtSamplerEditor::openChooser()
{
    chooser = std::make_unique<juce::FileChooser> ("Load a sample", juce::File(), "*.wav;*.aif;*.aiff;*.flac;*.mp3;*.ogg");
    juce::Component::SafePointer<SqrtSamplerEditor> safe (this);
    chooser->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
                          [safe] (const juce::FileChooser& fc)
                          {
                              if (safe == nullptr) return;
                              const auto f = fc.getResult();
                              if (f.existsAsFile()) safe->proc.loadSampleFile (f);
                              safe->timerCallback();
                          });
}

void SqrtSamplerEditor::setDropHighlight (bool on)
{
    if (dropHighlight != on)
    {
        dropHighlight = on;
        content.repaint();
    }
}

void SqrtSamplerEditor::filesDropped (const juce::StringArray& files, int, int)
{
    setDropHighlight (false);
    for (const auto& path : files)
        if (proc.loadSampleFile (juce::File (path)))
            break;
    timerCallback();
}

// ---- static chrome: window title, top bar ------------------------------------

void SqrtSamplerEditor::Content::paint (juce::Graphics& g)
{
    using namespace retro;
    auto& e = owner;
    const auto all = getLocalBounds();

    g.fillAll (paper);
    g.setColour (ink);
    g.drawRect (all, 1);

    // window title bar
    auto title = all.withHeight (titleBarHeight);
    stripes (g, title.reduced (3, 4).withTrimmedTop (1));
    g.fillRect (0, titleBarHeight, all.getWidth(), 1);
    g.setFont (font (12.0f));
    const int tw = juce::GlyphArrangement::getStringWidthInt (font (12.0f), productTitle) + 20;
    auto titleBox = juce::Rectangle<int> (tw, titleBarHeight - 2).withCentre ({ all.getCentreX(), titleBarHeight / 2 });
    g.setColour (paper);
    g.fillRect (titleBox);
    g.setColour (ink);
    g.drawText (productTitle, titleBox, juce::Justification::centred, false);

    // top bar: sample name (inverted) and what Paula plays
    g.fillRect (0, topBarBottom, all.getWidth(), 1);
    g.fillRect (e.nameBox);
    g.setColour (paper);
    g.setFont (font (12.0f));
    g.drawText (e.shownName.isEmpty() ? "no sample" : e.shownName, e.nameBox.reduced (6, 0), juce::Justification::centredLeft, true);

    g.setColour (ink);
    g.drawText (e.shownInfo, e.infoArea, juce::Justification::centredLeft, true);
    g.drawText ("@square_____root", e.infoArea, juce::Justification::centredRight, false);

    // GENERATE strip: disclosure triangle (a component), status, step under the mouse
    g.setColour (ink);
    g.fillRect (0, stripY - 2, all.getWidth(), 1);
    g.setFont (font (10.0f));
    g.drawText (e.shownGenStatus, juce::Rectangle<int> (130, stripY, 420, stripH), juce::Justification::centredLeft, true);
    g.drawText (e.shownHover, juce::Rectangle<int> (designWidth - margin - 420, stripY, 420, stripH), juce::Justification::centredRight, true);

    if (e.dropHighlight)
    {
        g.setColour (ink);
        g.drawRect (e.wavePanel->getBounds().expanded (3), 3);
    }
}
