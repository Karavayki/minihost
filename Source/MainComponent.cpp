#include "MainComponent.h"
#include "PluginListView.h"
#include "Log.h"
#include "Palette.h"
#include "SimplePlayer.h"
#include "StepSequencer.h"

using namespace juce;

MainComponent::MainComponent (HostEngine& e) : engine (e), simpleView (e), patternView (e), keyboard (e.sequencer()), livePanel (e, keyboard)
{
    playButton.setClickingTogglesState (true);
    playButton.setColour (TextButton::buttonOnColourId, palette::playing);
    playButton.onClick = [this] { setPlaying (playButton.getToggleState()); };
    addAndMakeVisible (playButton);

    bpmSlider.setTextBoxStyle (Slider::TextBoxLeft, false, 46, 24);
    bpmSlider.setTooltip ("Tempo. Type a value like 92.5 for decimals; - and + step by 1.");
    bpmSlider.onValueChange = [this] { engine.sequencer().bpm = bpmSlider.getValue(); };
    bpmSlider.onDragEnd = [this] { mlog::info ("ui: tempo " + pattern::tempoName (bpmSlider.getValue()) + " BPM"); };
    addAndMakeVisible (bpmSlider);
    addAndMakeVisible (bpmLabel);

    for (int i = 0; i < notes::numScales; ++i)
        scaleBox.addItem (notes::scaleName (notes::scaleFromInt (i)), i + 1);
    scaleBox.setTooltip ("The notes the sequencers play. In a scale, a note entered outside it plays the nearest note "
                         "below that's in it. Notes you entered are kept and come back in Chromatic.");
    scaleBox.onChange = [this] { setScale (notes::scaleFromInt (scaleBox.getSelectedId() - 1)); };
    addAndMakeVisible (scaleBox);
    addAndMakeVisible (scaleLabel);

    modeButton.setClickingTogglesState (true);
    modeButton.setColour (TextButton::buttonOnColourId, palette::toggleOn);
    modeButton.setTooltip ("Switch between the 16-step Simple sequencer and the Pattern sequencer. Both keep their notes.");
    modeButton.onClick = [this]
    {
        setMode (modeButton.getToggleState() ? StepSequencer::Mode::pattern : StepSequencer::Mode::simple);
    };
    addAndMakeVisible (modeButton);
    simpleView.startPlaying = [this] { playButton.setToggleState (true, sendNotification); };
    addChildComponent (simpleView);
    addChildComponent (patternView);
    addAndMakeVisible (livePanel);

    scaleNotice.setColour (Label::textColourId, palette::attention);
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

    status.setColour (Label::textColourId, palette::quietText);
    audioStatus.setJustificationType (Justification::centredRight);
    addAndMakeVisible (status);
    addAndMakeVisible (audioStatus);

    engine.addChangeListener (this);
    refreshSequencer();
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
    setSize (780, 450 + SimpleView::preferredHeight + LivePanel::preferredHeight);
    startTimerHz (30);
}

MainComponent::~MainComponent()
{
    engine.removeChangeListener (this);
}

//==============================================================================
void MainComponent::setPlaying (bool shouldPlay)
{
    if (! shouldPlay)
        engine.sequencer().simplePlayer().jumpTo = SimplePlayer::noJump; // a jump not yet taken doesn't carry over
    if (shouldPlay)
        engine.sequencer().play();
    else
        engine.sequencer().playing = false;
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
    refreshSequencer();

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
    refreshSequencer();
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
    refreshSequencer(); // tap tempo changed the tempo
}

//==============================================================================
void MainComponent::refreshSequencer()
{
    const auto& seq = engine.sequencer();
    bpmSlider.setValue (seq.bpm.load(), dontSendNotification);
    scaleBox.setSelectedId (seq.scale.load() + 1, dontSendNotification);

    const bool pattern = patternMode();
    modeButton.setToggleState (pattern, dontSendNotification);
    modeButton.setButtonText (pattern ? "Pattern sequencer" : "Simple sequencer");
    simpleView.setVisible (! pattern);
    patternView.setVisible (pattern);
    simpleView.refresh();
    patternView.refresh();
    livePanel.refresh();
    refreshScaleNotice();
}

void MainComponent::refreshScaleNotice()
{
    const auto notice = patternMode() ? patternView.getScaleNotice() : simpleView.getScaleNotice();
    scaleNotice.setText (notice, dontSendNotification);
    scaleNotice.setTooltip (notice);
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
            row.plugin.setColour (TextButton::textColourOffId, palette::attention);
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
    audioStatus.setColour (Label::textColourId, ! deviceMode || engine.isAudioRunning() ? palette::quietText : palette::audioDown);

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

    return patternMode() ? "Space starts and stops. Click an empty step to add a trig, and a selected trig to remove it."
                         : "Space starts and stops. Knobs and Buttons choose what the step controls set.";
}

void MainComponent::changeListenerCallback (ChangeBroadcaster*)
{
    refreshSequencer(); // also picks up a restored session
    refreshSlots();
}

void MainComponent::timerCallback()
{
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
void MainComponent::paint (Graphics& g)
{
    g.fillAll (palette::background);
    g.setColour (Colours::white.withAlpha (0.12f));
    g.drawHorizontalLine (sequencerArea.getBottom() + 8, 12.0f, (float) getWidth() - 12.0f);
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
    scaleBox.setBounds (scaleRow.removeFromLeft (180));
    scaleRow.removeFromLeft (12);
    scaleNotice.setBounds (scaleRow);

    area.removeFromTop (6);
    livePanel.setBounds (area.removeFromTop (LivePanel::preferredHeight));

    auto bottom = area.removeFromBottom (24);
    audioStatus.setBounds (bottom.removeFromRight (300));
    status.setBounds (bottom);

    area.removeFromTop (10);
    sequencerArea = area.removeFromTop (SimpleView::preferredHeight);
    simpleView.setBounds (sequencerArea);
    patternView.setBounds (sequencerArea);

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
