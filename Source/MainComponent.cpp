#include "MainComponent.h"
#include "PluginListView.h"
#include "Log.h"

using namespace juce;

namespace
{
    // Colour only where it carries meaning
    const Colour background  { 0xff23272e };
    const Colour stepOn      { 0xffe0893a }; // the step plays
    const Colour stepOff     { 0xff3a3f47 };
    const Colour playhead    { 0xff6fd3ff }; // the step playing now
    const Colour playing     { 0xff3aa35c }; // Play is on
    const Colour whiteKeys   { 0xff4a6fa5 }; // C major / A minor is on
    const Colour attention   { 0xffffc857 }; // a note or plugin behaves differently than set
    const Colour quietText   { 0xffb8bec6 };
    const Colour audioDown   { 0xffff6b4a }; // audio isn't running

    constexpr int playheadStripHeight = 12;

    void setUpKnob (Slider& knob, int lowest, int highest)
    {
        knob.setSliderStyle (Slider::RotaryHorizontalVerticalDrag);
        knob.setTextBoxStyle (Slider::TextBoxBelow, false, 56, 18);
        knob.setRange (lowest, highest, 1.0);
    }
}

MainComponent::MainComponent (HostEngine& e) : engine (e), patternView (e), keyboard (e.sequencer()), livePanel (e, keyboard)
{
    auto& seq = engine.sequencer();

    playButton.setClickingTogglesState (true);
    playButton.setColour (TextButton::buttonOnColourId, playing);
    playButton.onClick = [this] { setPlaying (playButton.getToggleState()); };
    addAndMakeVisible (playButton);

    bpmSlider.setTextBoxStyle (Slider::TextBoxLeft, false, 46, 24);
    bpmSlider.setTooltip ("Tempo. Type a value like 92.5 for decimals; - and + step by 1.");
    bpmSlider.onValueChange = [this] { engine.sequencer().bpm = bpmSlider.getValue(); };
    bpmSlider.onDragEnd = [this] { mlog::info ("ui: tempo " + pattern::tempoName (bpmSlider.getValue()) + " BPM"); };
    addAndMakeVisible (bpmSlider);
    addAndMakeVisible (bpmLabel);

    gateSlider.setSliderStyle (Slider::LinearHorizontal);
    gateSlider.setTextBoxStyle (Slider::TextBoxRight, false, 44, 24);
    gateSlider.setRange (5.0, 100.0, 1.0);
    gateSlider.setTextValueSuffix ("%");
    gateSlider.setTooltip ("How much of each step a note is held for");
    gateSlider.onValueChange = [this] { engine.sequencer().gate = gateSlider.getValue() / 100.0; };
    gateSlider.onDragEnd = [this] { mlog::info ("ui: gate " + String (gateSlider.getValue()) + "%"); };
    addAndMakeVisible (gateSlider);
    addAndMakeVisible (gateLabel);

    scaleButton.setClickingTogglesState (true);
    scaleButton.setColour (TextButton::buttonOnColourId, whiteKeys);
    scaleButton.setTooltip ("Switch between all 12 notes and the white keys only (C major / A minor). "
                            "Notes you entered are kept and come back when you switch to Chromatic.");
    scaleButton.onClick = [this]
    {
        setScale (scaleButton.getToggleState() ? notes::Scale::whiteKeys : notes::Scale::chromatic);
    };
    addAndMakeVisible (scaleButton);
    addAndMakeVisible (scaleLabel);

    modeButton.setClickingTogglesState (true);
    modeButton.setColour (TextButton::buttonOnColourId, whiteKeys);
    modeButton.setTooltip ("Switch between the 8-step Simple sequencer and the Pattern sequencer. Both keep their notes.");
    modeButton.onClick = [this]
    {
        setMode (modeButton.getToggleState() ? StepSequencer::Mode::pattern : StepSequencer::Mode::simple);
    };
    addAndMakeVisible (modeButton);
    addChildComponent (patternView);
    addAndMakeVisible (livePanel);

    scaleNotice.setColour (Label::textColourId, attention);
    scaleNotice.setMinimumHorizontalScale (0.7f);
    addAndMakeVisible (scaleNotice);

    scanButton.onClick = [this]
    {
        mlog::info ("ui: scan plugins");
        engine.startScan();
        refreshStatus();
    };
    pluginListButton.onClick = [this] { showPluginList(); };
    audioButton.onClick = [this] { showAudioSettings(); };
    addAndMakeVisible (scanButton);
    addAndMakeVisible (pluginListButton);
    addAndMakeVisible (audioButton);

    for (int i = 0; i < StepSequencer::numSteps; ++i)
    {
        auto& column = steps[(size_t) i];
        auto& step = seq.steps[(size_t) i];

        column.gate.setButtonText (String (i + 1));
        column.gate.setClickingTogglesState (true);
        column.gate.setColour (TextButton::buttonColourId, stepOff);
        column.gate.setColour (TextButton::buttonOnColourId, stepOn);
        column.gate.onClick = [&step, &column, i]
        {
            step.on = column.gate.getToggleState();
            mlog::info ("ui: step " + String (i + 1) + (step.on.load() ? " on" : " off"));
        };
        addAndMakeVisible (column.gate);

        setUpKnob (column.note, notes::lowest, notes::highest);
        column.note.getScale = [&seq] { return notes::scaleFromInt (seq.scale.load()); };
        column.note.textFromValueFunction = [] (double v) { return notes::toName ((int) v); };
        column.note.valueFromTextFunction = [&column] (const String& typed)
        {
            const int note = notes::fromName (typed);
            return note < 0 ? column.note.getValue() : (double) notes::snap (note, column.note.getScale());
        };
        column.note.onValueChange = [this, &step, &column, i]
        {
            step.note = (int) column.note.getValue();
            refreshNote (i);
            refreshScaleNotice();
        };
        column.note.onDragEnd = [&column, i]
        {
            mlog::info ("ui: step " + String (i + 1) + " note " + notes::toName ((int) column.note.getValue()));
        };
        addAndMakeVisible (column.note);

        setUpKnob (column.velocity, 1, 127);
        column.velocity.onValueChange = [&step, &column] { step.velocity = (int) column.velocity.getValue(); };
        column.velocity.onDragEnd = [&column, i]
        {
            mlog::info ("ui: step " + String (i + 1) + " velocity " + String ((int) column.velocity.getValue()));
        };
        addAndMakeVisible (column.velocity);
    }

    for (int i = 0; i < HostEngine::numSlots; ++i)
    {
        auto& row = slots[(size_t) i];
        row.label.setText (i == HostEngine::synthSlot ? "Synth" : "FX " + String (i), dontSendNotification);
        row.label.setFont (FontOptions (15.0f, Font::bold));
        addAndMakeVisible (row.label);

        row.plugin.onClick = [this, i] { showSlotMenu (i); };
        addAndMakeVisible (row.plugin);

        row.edit.onClick = [this, i] { engine.showEditor (i); };
        addAndMakeVisible (row.edit);

        row.bypass.onClick = [this, i] { engine.setBypassed (i, slots[(size_t) i].bypass.getToggleState()); };
        if (i != HostEngine::synthSlot)
            addAndMakeVisible (row.bypass);
    }

    status.setColour (Label::textColourId, quietText);
    audioStatus.setJustificationType (Justification::centredRight);
    addAndMakeVisible (status);
    addAndMakeVisible (audioStatus);

    engine.addChangeListener (this);
    refreshPattern();
    refreshSlots();

    // Buttons and combo boxes leave the keys to the window, so the computer keyboard keeps
    // playing notes after a click. Text boxes still take focus while they're edited.
    std::function<void (Component&)> leaveKeysToWindow = [&] (Component& parent)
    {
        for (auto* child : parent.getChildren())
        {
            if (dynamic_cast<Button*> (child) != nullptr || dynamic_cast<ComboBox*> (child) != nullptr)
                child->setWantsKeyboardFocus (false);
            leaveKeysToWindow (*child); // NOLINT(clang-analyzer-core.NonNullParamChecker): children are never null
        }
    };
    leaveKeysToWindow (*this);

    setWantsKeyboardFocus (true);
    setSize (780, 680 + LivePanel::preferredHeight + 8);
    startTimerHz (30);
}

MainComponent::~MainComponent()
{
    engine.removeChangeListener (this);
}

//==============================================================================
void MainComponent::setPlaying (bool shouldPlay)
{
    engine.sequencer().playing = shouldPlay;
    playButton.setButtonText (shouldPlay ? "Stop" : "Play");
    mlog::info (String ("ui: ") + (shouldPlay ? "play" : "stop") + ", " + engine.getAudioStatus());

    if (shouldPlay && engine.getOptions().openAudioDevice && ! engine.isAudioRunning())
        mlog::error ("ui: Play pressed, but the audio device isn't running, so the sequencer can't advance");

    refreshStatus();
}

void MainComponent::setScale (notes::Scale scale)
{
    engine.sequencer().scale = (int) scale;
    mlog::info ("ui: notes " + notes::scaleName (scale));
    refreshPattern();

    if (scaleNotice.getText().isNotEmpty())
        mlog::info ("ui: " + scaleNotice.getText());
}

bool MainComponent::patternMode() const
{
    return engine.sequencer().mode.load() == (int) StepSequencer::Mode::pattern;
}

void MainComponent::setMode (StepSequencer::Mode mode)
{
    engine.sequencer().mode = (int) mode;
    mlog::info ("ui: " + StepSequencer::modeName (mode) + " sequencer");
    refreshPattern();
}

bool MainComponent::keyPressed (const KeyPress& key)
{
    // The Pattern sequencer's edit shortcuts
    if (patternMode())
    {
        // KeyPress comparison ignores letter case, and the modifiers must match exactly
        if (key == KeyPress ('c', ModifierKeys::commandModifier, 0)) { patternView.copySelection(); return true; }
        if (key == KeyPress ('v', ModifierKeys::commandModifier, 0)) { patternView.pasteClip(); return true; }
        if (key == KeyPress (KeyPress::deleteKey) || key == KeyPress (KeyPress::backspaceKey))
        {
            patternView.clearSelection();
            return true;
        }
    }

    if (ComputerKeyboard::isNoteKey (key.getTextCharacter()) && ! key.getModifiers().isCommandDown()
        && ! key.getModifiers().isAltDown() && engine.sequencer().keysEnabled.load())
        return true; // keyStateChanged() plays it; don't let it reach anything else

    if (key != KeyPress::spaceKey)
        return false;

    playButton.setToggleState (! playButton.getToggleState(), sendNotification);
    return true;
}

bool MainComponent::keyStateChanged (bool)
{
    return keyboard.update();
}

void MainComponent::focusLost (FocusChangeType)
{
    keyboard.releaseAll(); // a key let go in another window would otherwise hang
}

void MainComponent::handleCommandMessage (int)
{
    refreshPattern(); // tap tempo changed the tempo
}

//==============================================================================
void MainComponent::refreshPattern()
{
    const auto& seq = engine.sequencer();
    const bool whiteKeysOnly = notes::scaleFromInt (seq.scale.load()) == notes::Scale::whiteKeys;

    bpmSlider.setValue (seq.bpm.load(), dontSendNotification);
    gateSlider.setValue (seq.gate.load() * 100.0, dontSendNotification);
    scaleButton.setToggleState (whiteKeysOnly, dontSendNotification);
    scaleButton.setButtonText (whiteKeysOnly ? "C major / A minor (white keys)" : "Chromatic (all 12 notes)");

    const bool pattern = patternMode();
    modeButton.setToggleState (pattern, dontSendNotification);
    modeButton.setButtonText (pattern ? "Pattern sequencer" : "Simple sequencer");
    patternView.setVisible (pattern);
    for (auto& column : steps)
        for (Component* c : std::initializer_list<Component*> { &column.gate, &column.note, &column.velocity })
            c->setVisible (! pattern);
    patternView.refresh();
    livePanel.refresh();
    repaint();

    for (int i = 0; i < StepSequencer::numSteps; ++i)
    {
        steps[(size_t) i].gate.setToggleState (seq.steps[(size_t) i].on.load(), dontSendNotification);
        steps[(size_t) i].velocity.setValue (seq.steps[(size_t) i].velocity.load(), dontSendNotification);
        refreshNote (i);
    }

    refreshScaleNotice();
}

// The knob shows the note the step plays. When that differs from the note
// entered (a sharp in white-key mode), the knob turns amber and says why.
void MainComponent::refreshNote (int i)
{
    const auto& seq = engine.sequencer();
    auto& column = steps[(size_t) i];
    const int entered = seq.steps[(size_t) i].note.load();
    const int played = seq.playedNote (i);

    column.note.setValue (played, dontSendNotification);

    const bool marked = played != entered;
    if (marked != column.marked)
    {
        column.marked = marked;
        for (auto id : { Slider::textBoxTextColourId, Slider::rotarySliderFillColourId })
        {
            if (marked)
                column.note.setColour (id, attention);
            else
                column.note.removeColour (id);
        }
    }

    column.note.setTooltip (marked ? notes::toName (entered) + " isn't in C major / A minor, so this step plays "
                                         + notes::toName (played) + ". Switch to Chromatic to hear "
                                         + notes::toName (entered) + " again."
                                   : String());
}

void MainComponent::refreshScaleNotice()
{
    if (patternMode())
    {
        scaleNotice.setText (patternView.getScaleNotice(), dontSendNotification);
        scaleNotice.setTooltip (scaleNotice.getText());
        return;
    }

    const auto& seq = engine.sequencer();
    StringArray changed;
    for (int i = 0; i < StepSequencer::numSteps; ++i)
    {
        const int entered = seq.steps[(size_t) i].note.load();
        if (const int played = seq.playedNote (i); played != entered)
            changed.add ("step " + String (i + 1) + " plays " + notes::toName (played) + " instead of " + notes::toName (entered));
    }

    String text;
    if (changed.size() > 0 && changed.size() <= 3)
        text = changed.joinIntoString (", ") + ". Chromatic brings the sharps back.";
    else if (changed.size() > 3)
        text = String (changed.size()) + " steps play the white key below their sharp. Chromatic brings the sharps back.";

    if (text.isNotEmpty())
        text = text.substring (0, 1).toUpperCase() + text.substring (1);

    scaleNotice.setText (text, dontSendNotification);
    scaleNotice.setTooltip (changed.joinIntoString ("\n"));
}

void MainComponent::refreshSlots()
{
    for (int i = 0; i < HostEngine::numSlots; ++i)
    {
        auto& row = slots[(size_t) i];
        const auto name = engine.getSlotName (i);
        const auto problem = engine.getSlotProblem (i);
        const bool loaded = ! engine.isSlotEmpty (i);

        String text = name;
        if (name.isEmpty() && problem.isNotEmpty())
            text = "Didn't load. Click to choose another plugin";
        else if (name.isEmpty())
            text = i == HostEngine::synthSlot ? "Empty. Click to choose a synth" : "Empty. Click to choose an effect";

        row.plugin.setButtonText (text);
        row.plugin.setTooltip (problem);
        if (problem.isNotEmpty())
            row.plugin.setColour (TextButton::textColourOffId, attention);
        else
            row.plugin.removeColour (TextButton::textColourOffId);

        row.edit.setEnabled (loaded);
        row.bypass.setEnabled (loaded);
        row.bypass.setToggleState (engine.isBypassed (i), dontSendNotification);
    }

    refreshStatus();
}

void MainComponent::refreshStatus()
{
    const bool deviceMode = engine.getOptions().openAudioDevice;
    scanButton.setEnabled (! engine.isScanning());
    audioStatus.setText (engine.getAudioStatus(), dontSendNotification);
    audioStatus.setColour (Label::textColourId, ! deviceMode || engine.isAudioRunning() ? quietText : audioDown);

    status.setText (chooseStatusText(), dontSendNotification);
}

// The most useful thing to tell the user now: a scan's progress first, its result last
String MainComponent::chooseStatusText() const
{
    if (engine.isScanning())
        return engine.getScanStatus();

    if (engine.getLastError().isNotEmpty())
        return engine.getLastError();

    if (engine.getOptions().openAudioDevice && ! engine.isAudioRunning())
        return "Audio isn't running. Choose an output in Audio setup.";

    if (engine.knownPlugins.getNumTypes() == 0)
        return "No plugins yet. Click Scan plugins.";

    if (engine.isSlotEmpty (HostEngine::synthSlot))
        return "Choose a synth in the Synth row, then press Play or Space.";

    if (const auto scanResult = engine.getScanStatus(); scanResult.isNotEmpty())
        return scanResult;

    return "Space starts and stops. Click a step number to turn it on or off.";
}

void MainComponent::changeListenerCallback (ChangeBroadcaster*)
{
    patternView.refresh();
    refreshPattern(); // also picks up a restored session
    refreshSlots();
}

void MainComponent::timerCallback()
{
    if (const int step = patternMode() ? -1 : engine.sequencer().currentStep.load(); step != shownStep)
    {
        shownStep = step;
        ++playheadRepaints;
        repaint (stepArea);
    }

    if (++timerTicks % 10 == 0) // about three times a second
    {
        refreshStatus();
        refreshScaleNotice();

        // A pattern can set its own tempo when it starts
        if (const auto bpm = engine.sequencer().bpm.load(); std::abs (bpm - bpmSlider.getValue()) > 1e-9 && ! bpmSlider.isMouseButtonDown())
            bpmSlider.setValue (bpm, dontSendNotification);
    }
}

//==============================================================================
void MainComponent::showSlotMenu (int slot)
{
    const bool wantSynths = slot == HostEngine::synthSlot;

    Array<PluginDescription> choices;
    for (auto& d : engine.knownPlugins.getTypes())
        if (d.isInstrument == wantSynths)
            choices.add (d);

    if (choices.isEmpty()) // nothing reported itself as that kind: offer everything
        choices = engine.knownPlugins.getTypes();

    PopupMenu menu;
    if (choices.isEmpty())
        menu.addItem (2, "Scan for plugins");
    else
        KnownPluginList::addToMenu (menu, choices, KnownPluginList::sortByManufacturer);

    menu.addSeparator();
    menu.addItem (1, "Clear slot", ! engine.isSlotEmpty (slot));

    const SafePointer<MainComponent> safeThis (this);
    menu.showMenuAsync (PopupMenu::Options().withTargetComponent (slots[(size_t) slot].plugin),
                        [safeThis, slot, choices] (int result)
                        {
                            if (safeThis == nullptr || result == 0)
                                return;

                            auto& host = safeThis->engine;
                            if (result == 1)
                                host.clearSlot (slot);
                            else if (result == 2)
                                host.startScan();
                            else if (const auto index = KnownPluginList::getIndexChosenByMenu (choices, result); index >= 0)
                                host.loadPlugin (slot, choices.getReference (index));
                        });
}

void MainComponent::showPluginList()
{
    if (pluginListWindow == nullptr)
        pluginListWindow = std::make_unique<ToolWindow> ("Plugin list", new PluginListView (engine), true);
    pluginListWindow->show();
}

void MainComponent::showAudioSettings()
{
    if (audioSettingsWindow == nullptr)
    {
        auto* selector = new AudioDeviceSelectorComponent (engine.deviceManager, 0, 0, 2, 2,
                                                           true,   // MIDI inputs, to play the synth from a keyboard
                                                           false,  // no MIDI output
                                                           true,   // outputs as stereo pairs
                                                           false);
        selector->setSize (500, 450);
        audioSettingsWindow = std::make_unique<ToolWindow> ("Audio setup", selector, true);
    }
    audioSettingsWindow->show();
}

//==============================================================================
Rectangle<int> MainComponent::getPlayheadBounds (int step) const
{
    if (! isPositiveAndBelow (step, StepSequencer::numSteps))
        return {};

    const auto gate = steps[(size_t) step].gate.getBounds();
    return { gate.getX(), stepArea.getY() + 2, gate.getWidth(), playheadStripHeight - 6 };
}

void MainComponent::paint (Graphics& g)
{
    g.fillAll (background);

    if (patternMode())
        return;

    g.setColour (Colours::white.withAlpha (0.6f));
    g.setFont (FontOptions (13.0f));
    const auto noteRow = steps[0].note.getBounds();
    const auto velocityRow = steps[0].velocity.getBounds();
    g.drawText ("Note", Rectangle<int> (12, noteRow.getY(), 60, noteRow.getHeight()), Justification::centredLeft);
    g.drawText ("Velocity", Rectangle<int> (12, velocityRow.getY(), 60, velocityRow.getHeight()), Justification::centredLeft);

    // The playhead: a bar above the step playing now and a tint over its column.
    // Both are inside stepArea, which is what the timer repaints.
    if (isPositiveAndBelow (shownStep, StepSequencer::numSteps))
    {
        const auto& column = steps[(size_t) shownStep];
        g.setColour (playhead);
        g.fillRoundedRectangle (getPlayheadBounds (shownStep).toFloat(), 2.0f);
        g.setColour (playhead.withAlpha (0.12f));
        g.fillRoundedRectangle (column.gate.getBounds().getUnion (column.velocity.getBounds()).expanded (3).toFloat(), 4.0f);
    }

    g.setColour (Colours::white.withAlpha (0.12f));
    g.drawHorizontalLine (stepArea.getBottom() + 8, 12.0f, (float) getWidth() - 12.0f);
}

void MainComponent::resized()
{
    auto area = getLocalBounds().reduced (12);

    auto top = area.removeFromTop (30);
    playButton.setBounds (top.removeFromLeft (70));
    top.removeFromLeft (12);
    bpmLabel.setBounds (top.removeFromLeft (34));
    bpmSlider.setBounds (top.removeFromLeft (110));
    top.removeFromLeft (8);
    gateLabel.setBounds (top.removeFromLeft (38));
    gateSlider.setBounds (top.removeFromLeft (120));
    audioButton.setBounds (top.removeFromRight (100));
    top.removeFromRight (6);
    pluginListButton.setBounds (top.removeFromRight (95));
    top.removeFromRight (6);
    scanButton.setBounds (top.removeFromRight (95));

    area.removeFromTop (6);
    auto scaleRow = area.removeFromTop (28);
    modeButton.setBounds (scaleRow.removeFromLeft (150));
    scaleRow.removeFromLeft (12);
    scaleLabel.setBounds (scaleRow.removeFromLeft (50));
    scaleButton.setBounds (scaleRow.removeFromLeft (230));
    scaleRow.removeFromLeft (12);
    scaleNotice.setBounds (scaleRow);

    area.removeFromTop (6);
    livePanel.setBounds (area.removeFromTop (LivePanel::preferredHeight));

    auto bottom = area.removeFromBottom (24);
    audioStatus.setBounds (bottom.removeFromRight (300));
    status.setBounds (bottom);

    area.removeFromTop (10);
    stepArea = area.removeFromTop (playheadStripHeight + 230);
    patternView.setBounds (stepArea.withTrimmedTop (4));
    auto grid = stepArea.withTrimmedLeft (60).withTrimmedTop (playheadStripHeight);
    const int columnWidth = grid.getWidth() / StepSequencer::numSteps;
    for (auto& column : steps)
    {
        auto bounds = grid.removeFromLeft (columnWidth).reduced (5, 0);
        column.gate.setBounds (bounds.removeFromTop (34));
        bounds.removeFromTop (6);
        column.note.setBounds (bounds.removeFromTop (86));
        bounds.removeFromTop (4);
        column.velocity.setBounds (bounds.removeFromTop (86));
    }

    area.removeFromTop (20);
    const int rowHeight = jmin (36, area.getHeight() / HostEngine::numSlots);
    for (auto& row : slots)
    {
        auto bounds = area.removeFromTop (rowHeight).reduced (0, 3);
        row.label.setBounds (bounds.removeFromLeft (60));
        row.bypass.setBounds (bounds.removeFromRight (80));
        bounds.removeFromRight (6);
        row.edit.setBounds (bounds.removeFromRight (60));
        bounds.removeFromRight (6);
        row.plugin.setBounds (bounds);
    }
}
