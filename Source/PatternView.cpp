#include "PatternView.h"

#include <algorithm>

#include <utility>
#include "Log.h"

using namespace juce;
using namespace pattern;

namespace
{
    const Colour trigColour      { 0xffe0893a }; // a step with a trig
    const Colour emptyColour     { 0xff3a3f47 };
    const Colour outsideColour   { 0xff2b2f36 }; // past the pattern's length
    const Colour playheadColour  { 0xff6fd3ff };
    const Colour attention       { 0xffffc857 };
    const Colour playingColour   { 0xff3aa35c };
    const Colour hasDataColour   { 0xff55606e };

    String describeProgramChangeChannel (int channel)
    {
        if (channel == StepSequencer::programChangeOff)
            return "off";
        if (channel == StepSequencer::programChangeAnyChannel)
            return "on any channel";
        return "on channel " + String (channel);
    }
}

// A step on the grid: its note, a velocity bar, and marks for selection and the playhead
class PatternView::StepButton final : public TextButton
{
public:
    bool hasTrig = false, selected = false, alsoSelected = false, playingNow = false, outside = false, marked = false;
    int velocity = 0;

    void paintButton (Graphics& g, bool over, bool down) override
    {
        auto r = getLocalBounds().toFloat().reduced (2.0f);
        auto fill = hasTrig ? trigColour : emptyColour;
        if (outside)
            fill = outsideColour;
        if (over && ! outside) fill = fill.brighter (0.1f);
        if (down) fill = fill.darker (0.1f);
        g.setColour (fill);
        g.fillRoundedRectangle (r, 4.0f);

        if (hasTrig)
        {
            g.setColour (Colours::black.withAlpha (0.35f));
            g.fillRect (r.removeFromBottom (4.0f).withWidth (r.getWidth() * (float) velocity / 127.0f));
        }

        if (selected || alsoSelected)
        {
            g.setColour (selected ? Colours::white : Colours::white.withAlpha (0.6f));
            g.drawRoundedRectangle (getLocalBounds().toFloat().reduced (1.0f), 4.0f, selected ? 2.0f : 1.5f);
        }

        if (playingNow)
        {
            g.setColour (playheadColour);
            g.fillRect (getLocalBounds().toFloat().reduced (6.0f, 0.0f).removeFromTop (3.0f));
        }

        auto textColour = outside ? Colours::white.withAlpha (0.3f) : Colours::white;
        if (marked)
            textColour = attention;
        g.setColour (textColour);
        g.setFont (FontOptions (12.0f));
        g.drawText (getButtonText(), getLocalBounds().reduced (2, 6), Justification::centred);
    }
};

//==============================================================================
PatternView::PatternView (HostEngine& e)
    : engine (e), bank (e.sequencer().patternPlayer().requestedPattern.load() / patternsPerBank)
{
    setUpPatternBar();
    setUpPatternSettings();
    setUpGrid();
    setUpInspector();
    setUpEditRow();

    refresh();
    rememberLoggedState();
    startTimerHz (30);
}

void PatternView::edit (const std::function<void()>& change)
{
    if (updating)
        return; // the control is being filled in from the data, not edited

    change();
    changed();
}

void PatternView::addSlider (Slider& s, Slider::SliderStyle style, double lowest, double highest, int textBoxWidth)
{
    s.setSliderStyle (style);
    s.setTextBoxStyle (style == Slider::IncDecButtons ? Slider::TextBoxLeft : Slider::TextBoxRight, false, textBoxWidth, 22);
    s.setRange (lowest, highest, 1.0);
    addAndMakeVisible (s);
}

void PatternView::addBox (ComboBox& box, const StringArray& items, const String& tooltip)
{
    for (int i = 0; i < items.size(); ++i)
        box.addItem (items[i], i + 1);
    box.setTooltip (tooltip);
    addAndMakeVisible (box);
}

// Banks, patterns, the chain and the play status
void PatternView::setUpPatternBar()
{
    addAndMakeVisible (patternLabel);

    for (int i = 0; i < numBanks; ++i)
    {
        const auto name = String::charToString ((juce_wchar) ('A' + i));
        auto* b = bankButtons.add (new TextButton (name));
        b->setRadioGroupId (1001);
        b->setClickingTogglesState (true);
        b->onClick = [this, i, name]
        {
            bank = i;
            mlog::info ("ui: bank " + name);
            refreshPatternControls();
        };
        addAndMakeVisible (b);
    }

    for (int i = 0; i < patternsPerBank; ++i)
    {
        auto* b = patternButtons.add (new TextButton (String (i + 1)));
        b->onClick = [this, i] { choosePattern (bank * patternsPerBank + i); };
        addAndMakeVisible (b);
    }

    // MIDI program change in. Item IDs are the channel setting + 2.
    programChangeBox.addItem ("PC: off", StepSequencer::programChangeOff + 2);
    programChangeBox.addItem ("PC: any", StepSequencer::programChangeAnyChannel + 2);
    for (int channel = 1; channel <= 16; ++channel)
        programChangeBox.addItem ("PC: " + String (channel), channel + 2);
    programChangeBox.setTooltip ("MIDI program change 0 to 95 from a MIDI controller selects A01 to F16, queued while playing. "
                                 "Listens on any channel, or the one chosen here. Off: program changes go to the synth instead.");
    programChangeBox.onChange = [this]
    {
        if (updating)
            return;
        const int channel = programChangeBox.getSelectedId() - 2;
        engine.sequencer().programChangeChannel = channel;
        mlog::info ("ui: program change in " + describeProgramChangeChannel (channel));
    };
    addAndMakeVisible (programChangeBox);

    // While Build is on, each pattern clicked joins the chain
    chainBuild.setClickingTogglesState (true);
    chainBuild.setColour (TextButton::buttonOnColourId, attention.darker (0.4f));
    chainBuild.setTooltip ("Build a new chain: while this is on, each pattern you click is added to its end");
    chainBuild.onClick = [this]
    {
        if (chainBuild.getToggleState())
            engine.patternProject().chain.clear();
        mlog::info (chainBuild.getToggleState() ? "ui: building a chain" : "ui: chain built");
        changed();
    };

    chainClear.onClick = [this]
    {
        chainBuild.setToggleState (false, dontSendNotification);
        engine.patternProject().chain.clear();
        changed();
    };

    chainLabel.setMinimumHorizontalScale (0.6f);
    statusLabel.setJustificationType (Justification::centredRight);
    statusLabel.setFont (FontOptions (13.0f));
    statusLabel.setMinimumHorizontalScale (0.8f);
    statusLabel.setColour (Label::textColourId, Colour (0xffb8bec6));

    for (Component* c : std::initializer_list<Component*> { &chainTitle, &chainBuild, &chainClear, &chainLabel, &statusLabel })
        addAndMakeVisible (c);
}

// Pages, length, speed, change length, tempo, swing, chance and Fill
void PatternView::setUpPatternSettings()
{
    for (int i = 0; i < maxSteps / stepsPerPage; ++i)
    {
        auto* b = pageButtons.add (new TextButton (String (i + 1)));
        b->setRadioGroupId (1002);
        b->setClickingTogglesState (true);
        b->setTooltip ("Show steps " + String (i * stepsPerPage + 1) + " to " + String ((i + 1) * stepsPerPage));
        b->onClick = [this, i]
        {
            page = i;
            mlog::info ("ui: page " + String (i + 1));
            scope = Scope::page; // Copy and Clear now act on this page
            refreshSteps();
            refreshEditRow();
        };
        addAndMakeVisible (b);
    }

    addSlider (patternLength, Slider::IncDecButtons, 1, maxSteps);
    patternLength.onValueChange = [this] { edit ([this] { edited().setLength ((int) patternLength.getValue()); }); };

    addBox (speedBox, { "1/8x", "1/4x", "1/2x", "3/4x", "1x", "3/2x", "2x" }, "Playback speed relative to the tempo");
    speedBox.onChange = [this] { edit ([this] { edited().speedIndex = speedBox.getSelectedId() - 1; }); };

    addSlider (changeSlider, Slider::IncDecButtons, 0, 1024, 38);
    changeSlider.textFromValueFunction = [] (double v) { return v <= 0 ? String ("Off") : String ((int) v); };
    changeSlider.setTooltip ("Steps played before a queued pattern takes over. Off: the pattern's length.");
    changeSlider.onValueChange = [this] { edit ([this] { edited().changeLength = (int) changeSlider.getValue(); }); };

    tempoSlider.setTextBoxStyle (Slider::TextBoxLeft, false, 42, 22);
    tempoSlider.currentTempo = [this] { return engine.sequencer().bpm.load(); };
    tempoSlider.setTooltip ("The tempo this pattern sets when it starts; type a value like 92.5 for decimals. "
                            "Same: keep the current tempo.");
    tempoSlider.onValueChange = [this] { edit ([this] { edited().bpm = tempoSlider.getValue(); }); };
    addAndMakeVisible (tempoSlider);

    changeSlider.updateText(); // its text format was set after its first value

    addSlider (swingSlider, Slider::LinearHorizontal, 50, 80);
    swingSlider.setTextValueSuffix ("%");
    swingSlider.onValueChange = [this] { edit ([this] { edited().swing = (int) swingSlider.getValue(); }); };

    addSlider (chanceSlider, Slider::LinearHorizontal, 0, 100);
    chanceSlider.setTextValueSuffix ("%");
    chanceSlider.setTooltip ("Chance that a trig without a condition plays");
    chanceSlider.onValueChange = [this] { edit ([this] { edited().chance = (int) chanceSlider.getValue(); }); };

    for (auto* l : { &lengthLabel, &speedLabel, &changeLabel, &swingLabel, &chanceLabel, &tempoLabel })
        addAndMakeVisible (*l);

    fillButton.setTooltip ("Fill mode while held");
    fillButton.onStateChange = [this] { updateFill(); };
    fillLatch.setClickingTogglesState (true);
    fillLatch.setColour (TextButton::buttonOnColourId, attention.darker (0.4f));
    fillLatch.setTooltip ("Keep Fill mode on");
    fillLatch.onClick = [this] { updateFill(); };
    addAndMakeVisible (fillButton);
    addAndMakeVisible (fillLatch);
}

void PatternView::setUpGrid()
{
    for (int i = 0; i < stepsPerPage; ++i)
    {
        auto* b = stepButtons.add (new StepButton());
        b->onClick = [this, i] { clickStep (i); };
        addAndMakeVisible (b);
    }
}

// The selected step's note, velocity, length, nudge, condition and retrig
void PatternView::setUpInspector()
{
    stepLabel.setFont (FontOptions (14.0f, Font::bold));
    addAndMakeVisible (stepLabel);
    for (auto* l : { &noteLabel, &velocityLabel, &trigLengthLabel, &nudgeLabel, &conditionLabel, &retrigLabel, &fadeLabel })
        addAndMakeVisible (*l);

    addSlider (noteSlider, Slider::IncDecButtons, notes::patternRange.lowest, notes::patternRange.highest, 48);
    noteSlider.getScale = [this] { return notes::scaleFromInt (engine.sequencer().scale.load()); };
    noteSlider.textFromValueFunction = [] (double v) { return notes::toName ((int) v); };
    noteSlider.valueFromTextFunction = [this] (const String& typed)
    {
        const int note = notes::fromName (typed);
        return note < 0 ? noteSlider.getValue() : (double) notes::snap (note, noteSlider.getScale(), 0, notes::patternRange);
    };
    noteSlider.onValueChange = [this] { edit ([this] { selectedTrig().note = (int) noteSlider.getValue(); }); };

    addSlider (velocitySlider, Slider::LinearBar, 1, 127);
    velocitySlider.onValueChange = [this] { edit ([this] { selectedTrig().velocity = (int) velocitySlider.getValue(); }); };

    StringArray lengths;
    for (const double length : lengthChoices())
        lengths.add (lengthName (length));

    addBox (trigLength, lengths, "How long the note is held. Infinite: until the next note.");
    trigLength.onChange = [this] { edit ([this] { selectedTrig().length = lengthChoices()[(size_t) trigLength.getSelectedId() - 1]; }); };

    addSlider (nudgeSlider, Slider::LinearBar, -maxNudge, maxNudge);
    nudgeSlider.setTooltip ("Micro-timing: play early (negative) or late, in 1/24ths of a step");
    nudgeSlider.onValueChange = [this] { edit ([this] { selectedTrig().nudge = (int) nudgeSlider.getValue(); }); };

    addBox (conditionBox, { "None", "Fill", "Not fill", "Previous", "Not previous", "First", "Not first", "Chance %", "A:B" },
            "When the trig plays. Previous: if the last condition on this track was true. A:B: on pass A of every B.");
    conditionBox.onChange = [this] { edit ([this] { selectedTrig().condition.type = (Condition) (conditionBox.getSelectedId() - 1); }); };

    addSlider (conditionValue, Slider::IncDecButtons, 1, 99, 34);
    conditionValue.onValueChange = [this]
    {
        edit ([this]
        {
            auto& c = selectedTrig().condition;
            if (c.type == Condition::percent)
                c.percent = (int) conditionValue.getValue();
            else
                c.a = jlimit (1, c.b, (int) conditionValue.getValue());
        });
    };

    addSlider (conditionB, Slider::IncDecButtons, 1, 8, 26);
    conditionB.onValueChange = [this]
    {
        edit ([this]
        {
            auto& c = selectedTrig().condition;
            c.b = (int) conditionB.getValue();
            c.a = jmin (c.a, c.b);
        });
    };

    retrigOn.onClick = [this] { edit ([this] { selectedTrig().retrig.on = retrigOn.getToggleState(); }); };
    addAndMakeVisible (retrigOn);

    StringArray rates;
    for (const int rate : retrigRates)
        rates.add ("1/" + String (rate));
    addBox (retrigRate, rates, "Retrig rate: 1/16 is once per step, 1/32 twice, 1/12 and 1/24 are triplets");
    retrigRate.onChange = [this] { edit ([this] { selectedTrig().retrig.rateIndex = retrigRate.getSelectedId() - 1; }); };

    addBox (retrigLength, lengths, "How long the retrigs continue. Infinite: until the next trig.");
    retrigLength.onChange = [this] { edit ([this] { selectedTrig().retrig.length = lengthChoices()[(size_t) retrigLength.getSelectedId() - 1]; }); };

    addSlider (fadeSlider, Slider::LinearBar, -128, 127);
    fadeSlider.setTooltip ("Retrig velocity: negative fades out, positive fades in");
    fadeSlider.onValueChange = [this] { edit ([this] { selectedTrig().retrig.fade = (int) fadeSlider.getValue(); }); };
}

PatternView::~PatternView()
{
    flushEditLog();
}

juce::Button& PatternView::getScopeButton (Scope s)
{
    switch (s)
    {
        case Scope::steps:   return scopeSteps;
        case Scope::page:    return scopePage;
        case Scope::pattern: return scopePattern;
    }
    return scopePattern;
}

juce::Button& PatternView::getStepButton (int i)     { return *stepButtons[i]; }
String PatternView::getStepText (int i) const        { return stepButtons[i]->getButtonText(); }

//==============================================================================
size_t PatternView::editedIndex() const
{
    return (size_t) jlimit (0, numPatterns - 1, getEditedPattern());
}

Pattern& PatternView::edited()
{
    return engine.patternProject().patterns[editedIndex()];
}

const Pattern& PatternView::edited() const
{
    return std::as_const (engine).patternProject().patterns[editedIndex()];
}

void PatternView::changed()
{
    editPending = true;
    lastEditTime = Time::getMillisecondCounter();
    engine.patternsChanged();
    refresh();
}

void PatternView::refresh()
{
    if (! editPending)
        rememberLoggedState(); // the data changed without an edit here (a session load, for example)

    refreshPatternControls();
    refreshInspector(); // keeps selectedStep inside the pattern
    const int length = edited().length;
    std::erase_if (selectedSteps, [length] (int step) { return step >= length; });
    if (std::ranges::find (selectedSteps, selectedStep) == selectedSteps.end())
        selectedSteps.insert (std::ranges::upper_bound (selectedSteps, selectedStep), selectedStep);
    refreshSteps();
    refreshEditRow();
}

void PatternView::rememberLoggedState()
{
    loggedIndex = getEditedPattern();
    loggedPattern = engine.patternProject().patterns[(size_t) loggedIndex];
    loggedChain = engine.patternProject().chain;
}

void PatternView::flushEditLog()
{
    if (! editPending)
        return;

    editPending = false;
    const auto& project = engine.patternProject();
    if (const auto changes = describeChanges (loggedPattern, project.patterns[(size_t) loggedIndex]); ! changes.isEmpty())
        mlog::info ("ui: " + patternName (loggedIndex) + " " + changes.joinIntoString ("; "));
    if (project.chain != loggedChain)
        mlog::info ("ui: chain " + describeChain (project.chain));

    rememberLoggedState();
}

void PatternView::updateFill()
{
    const bool on = fillButton.isDown() || fillLatch.getToggleState();
    engine.sequencer().patternPlayer().fill = on;

    if (on != loggedFill)
    {
        loggedFill = on;
        mlog::info (String ("ui: fill ") + (on ? "on" : "off") + (fillLatch.getToggleState() ? " (latched)" : ""));
    }
}

void PatternView::choosePattern (int index)
{
    if (chainBuild.getToggleState())
    {
        auto& chain = engine.patternProject().chain;
        if ((int) chain.size() < maxChainLength)
            chain.push_back (index);
        changed();
        return;
    }

    flushEditLog(); // edits so far belong to the pattern being left
    auto& player = engine.sequencer().patternPlayer();
    player.requestedPattern = index;
    mlog::info ("ui: pattern " + patternName (index) + (engine.sequencer().playing.load() ? " queued" : " selected"));

    // Choosing a pattern by hand ends the chain
    if (! engine.patternProject().chain.empty())
    {
        engine.patternProject().chain.clear();
        engine.patternsChanged();
        mlog::info ("ui: chain ended by choosing a pattern");
    }

    selectedStep = jmin (selectedStep, edited().length - 1);
    selectedSteps = { selectedStep };
    scope = Scope::pattern; // Copy and Clear now act on this pattern
    rememberLoggedState();
    refresh();
}

void PatternView::clickStep (int indexOnPage)
{
    if (ModifierKeys::currentModifiers.isShiftDown())
    {
        toggleStepInSelection (indexOnPage);
        return;
    }

    const int step = page * stepsPerPage + indexOnPage;
    if (step >= edited().length)
        return;

    auto& trig = edited().trigs[(size_t) step];
    if (! trig.on)
    {
        // A new trig takes the note and velocity of the step selected before
        const auto previous = selectedTrig();
        trig = Trig();
        trig.on = true;
        if (previous.on)
        {
            trig.note = previous.note;
            trig.velocity = previous.velocity;
        }
        selectedStep = step;
    }
    else if (selectedStep == step)
    {
        trig.on = false; // a second click on the selected trig removes it
    }
    else
    {
        selectedStep = step;
        mlog::info ("ui: " + patternName (getEditedPattern()) + " step " + String (step + 1) + " selected");
    }

    selectedSteps = { selectedStep };
    scope = Scope::steps; // Copy and Clear now act on this step
    changed();
}

void PatternView::toggleStepInSelection (int indexOnPage)
{
    const int step = page * stepsPerPage + indexOnPage;
    if (step >= edited().length)
        return;

    // The inspected step stays selected: it's where pasted steps start
    if (const auto it = std::ranges::find (selectedSteps, step); it == selectedSteps.end())
        selectedSteps.insert (std::ranges::upper_bound (selectedSteps, step), step);
    else if (step != selectedStep)
        selectedSteps.erase (it);

    scope = Scope::steps;
    mlog::info ("ui: " + patternName (getEditedPattern()) + " " + describeSteps (selectedSteps) + " selected");
    refreshSteps();
    refreshEditRow();
}

//==============================================================================
// The edit row
void PatternView::setUpEditRow()
{
    const auto scopeTip = [] (const String& what) { return "Copy and Clear act on " + what; };
    scopeSteps.setTooltip (scopeTip ("the selected steps. Shift-click steps to select more."));
    scopePage.setTooltip (scopeTip ("the page shown"));
    scopePattern.setTooltip (scopeTip ("the whole pattern. Clear removes its trigs and keeps its settings."));

    const std::array<std::pair<TextButton*, Scope>, 3> scopes { { { &scopeSteps, Scope::steps },
                                                                   { &scopePage, Scope::page },
                                                                   { &scopePattern, Scope::pattern } } };
    for (auto [button, s] : scopes)
    {
        button->setRadioGroupId (1003);
        button->setClickingTogglesState (true);
        button->setColour (TextButton::buttonOnColourId, Colour (0xff4a6a8a));
        button->onClick = [this, s] { setScope (s); };
        addAndMakeVisible (button);
    }

    copyButton.setTooltip ("Copy what's chosen on the left (Ctrl+C). The clipboard holds one thing at a time.");
    copyButton.onClick = [this] { copySelection(); };
    pasteButton.setTooltip ("Paste (Ctrl+V): a pattern into this pattern, a page into the page shown, or steps "
                            "starting at the selected step. Press again straight away to undo.");
    pasteButton.onClick = [this] { pasteClip(); };
    clearButton.setTooltip ("Remove the trigs of what's chosen on the left (Delete); a pattern keeps its settings. "
                            "Press again straight away to undo.");
    clearButton.onClick = [this] { clearSelection(); };
    saveButton.setTooltip ("Keep this pattern as it is now, to come back to with Reload. It isn't written to disk; "
                           "MiniHost saves the session when you quit.");
    saveButton.onClick = [this] { tempSave(); };
    reloadButton.setTooltip ("Bring this pattern back as it was at its last Temp save, or when MiniHost started. "
                             "Press again straight away to undo.");
    reloadButton.onClick = [this] { reload(); };

    clipLabel.setFont (FontOptions (13.0f));
    clipLabel.setMinimumHorizontalScale (0.6f);
    clipLabel.setColour (Label::textColourId, Colour (0xffb8bec6));

    for (Component* c : std::initializer_list<Component*> { &editLabel, &copyButton, &pasteButton, &clearButton,
                                                            &saveButton, &reloadButton, &clipLabel })
        addAndMakeVisible (c);
}

void PatternView::setScope (Scope s)
{
    scope = s;
    refreshEditRow();
}

Selection PatternView::getSelection() const
{
    return { .scope = scope, .pattern = getEditedPattern(), .page = page, .steps = selectedSteps, .target = selectedStep };
}

void PatternView::runCommand (const std::function<String()>& command)
{
    flushEditLog(); // edits before the command get their own log line
    mlog::info ("ui: " + command());
    engine.patternsChanged();
    rememberLoggedState(); // the command's line describes what it changed
    refresh();
}

void PatternView::copySelection()
{
    mlog::info ("ui: " + engine.patternEditor().copy (engine.patternProject(), getSelection()));
    refreshEditRow();
}

void PatternView::pasteClip()
{
    if (const auto kind = engine.patternEditor().clipScope())
        scope = *kind; // the scope buttons show what the paste replaced
    runCommand ([this] { return engine.patternEditor().paste (engine.patternProject(), getSelection()); });
}

void PatternView::clearSelection()
{
    runCommand ([this] { return engine.patternEditor().clear (engine.patternProject(), getSelection()); });
}

void PatternView::tempSave()
{
    mlog::info ("ui: " + engine.patternEditor().save (engine.patternProject(), getEditedPattern()));
    refreshEditRow();
}

void PatternView::reload()
{
    runCommand ([this] { return engine.patternEditor().reload (engine.patternProject(), getEditedPattern()); });
}

void PatternView::refreshEditRow()
{
    const auto& editor = engine.patternEditor();
    const auto& project = engine.patternProject();
    const auto selection = getSelection();
    using Command = Editor::Command;

    scopeSteps.setButtonText (selectedSteps.size() == 1 ? "Step " + String (selectedStep + 1)
                                                        : String ((int) selectedSteps.size()) + " steps");
    scopePage.setButtonText ("Page " + String (page + 1));
    scopePattern.setButtonText ("Pattern " + patternName (getEditedPattern()));
    getScopeButton (scope).setToggleState (true, dontSendNotification);

    pasteButton.setEnabled (editor.hasClip());
    pasteButton.setButtonText (editor.wouldUndo (Command::paste, project, selection) ? "Undo paste" : "Paste");
    clearButton.setButtonText (editor.wouldUndo (Command::clear, project, selection) ? "Undo clear" : "Clear");
    reloadButton.setButtonText (editor.wouldUndo (Command::reload, project, selection) ? "Undo reload" : "Reload");
    reloadButton.setTooltip (String ("Bring this pattern back as it was ")
                             + (editor.hasTempSave (getEditedPattern()) ? "at its last Temp save" : "when MiniHost started (it has no Temp save)")
                             + ". Press again straight away to undo.");

    const auto clip = editor.describeClip();
    clipLabel.setText (clip.isEmpty() ? String ("Clipboard empty") : "Copied: " + clip, dontSendNotification);
    clipLabel.setTooltip (clipLabel.getText());
}

//==============================================================================
bool PatternView::isPlayingPatterns() const
{
    const auto& sequencer = engine.sequencer();
    return sequencer.playing.load() && sequencer.mode.load() == (int) StepSequencer::Mode::pattern;
}

void PatternView::refreshPatternControls()
{
    const ScopedValueSetter<bool> busy (updating, true);

    refreshPatternButtons();
    pageButtons[page]->setToggleState (true, dontSendNotification);
    programChangeBox.setSelectedId (engine.sequencer().programChangeChannel.load() + 2, dontSendNotification);

    const auto& p = edited();
    patternLength.setValue (p.length, dontSendNotification);
    speedBox.setSelectedId (p.speedIndex + 1, dontSendNotification);
    changeSlider.setValue (p.changeLength, dontSendNotification);
    tempoSlider.setValue (p.bpm, dontSendNotification);
    swingSlider.setValue (p.swing, dontSendNotification);
    chanceSlider.setValue (p.chance, dontSendNotification);

    refreshChain();
    refreshStatus();
}

// The bank's pattern buttons: green while playing, amber while queued, grey with data
void PatternView::refreshPatternButtons()
{
    const auto& player = engine.sequencer().patternPlayer();
    const int requested = player.requestedPattern.load();
    const int playingIndex = player.playingPattern.load();
    const bool isPlaying = isPlayingPatterns();
    const auto& project = engine.patternProject();

    bankButtons[bank]->setToggleState (true, dontSendNotification);
    for (int i = 0; i < patternsPerBank; ++i)
    {
        const int index = bank * patternsPerBank + i;
        auto* b = patternButtons[i];
        const bool isPlayingThis = isPlaying && index == playingIndex;
        const bool queued = isPlaying && index == requested && requested != playingIndex;

        auto colour = project.patterns[(size_t) index].isEmpty() ? emptyColour : hasDataColour;
        auto tooltip = patternName (index);
        if (isPlayingThis)
        {
            colour = playingColour;
            tooltip << ", playing";
        }
        else if (queued)
        {
            colour = attention.darker (0.3f);
            tooltip << ", starts when the current pattern ends";
        }

        b->setColour (TextButton::buttonColourId, colour);
        b->setColour (TextButton::textColourOffId, index == requested ? Colours::white : Colours::white.withAlpha (0.65f));
        b->setTooltip (tooltip);
    }
}

// The chain, with the pattern playing in brackets
void PatternView::refreshChain()
{
    const auto& project = engine.patternProject();
    const int position = isPlayingPatterns() ? engine.sequencer().patternPlayer().chainPosition.load() : -1;

    StringArray chainNames;
    for (size_t i = 0; i < project.chain.size(); ++i)
    {
        const auto name = patternName (project.chain[i]);
        chainNames.add (std::cmp_equal (i, position) ? "[" + name + "]" : name);
    }
    chainLabel.setText (chainNames.isEmpty() ? String ("none") : chainNames.joinIntoString (" "), dontSendNotification);
    chainClear.setEnabled (! project.chain.empty());
}

void PatternView::refreshStatus()
{
    const auto& player = engine.sequencer().patternPlayer();
    const int requested = player.requestedPattern.load();
    const int playingIndex = player.playingPattern.load();

    String status = patternName (requested);
    if (chainBuild.getToggleState())
    {
        status = "Click patterns to add them";
    }
    else if (isPlayingPatterns())
    {
        status = patternName (playingIndex) + ", pass " + String (player.currentPass.load());
        if (requested != playingIndex)
            status << ", next " << patternName (requested);
    }
    statusLabel.setText (status, dontSendNotification);
}

void PatternView::refreshSteps()
{
    const auto& p = edited();
    const auto noteScale = notes::scaleFromInt (engine.sequencer().scale.load());
    const bool isPlaying = engine.sequencer().playing.load() && engine.sequencer().mode.load() == (int) StepSequencer::Mode::pattern
                        && engine.sequencer().patternPlayer().playingPattern.load() == getEditedPattern();
    shownPlayStep = isPlaying ? engine.sequencer().patternPlayer().currentStep.load() : -1;

    for (int i = 0; i < stepsPerPage; ++i)
    {
        const int step = page * stepsPerPage + i;
        const auto& t = p.trigs[(size_t) step];
        auto* b = stepButtons[i];
        const int played = notes::snap (t.note, noteScale, 0, notes::patternRange);

        b->hasTrig = t.on;
        b->outside = step >= p.length;
        b->selected = step == selectedStep;
        b->alsoSelected = step != selectedStep && std::ranges::find (selectedSteps, step) != selectedSteps.end();
        b->playingNow = step == shownPlayStep;
        b->velocity = t.velocity;
        b->marked = t.on && played != t.note;
        b->setButtonText (t.on ? notes::toName (played) : String (step + 1));
        String tooltip;
        if (b->marked)
            tooltip = notes::toName (t.note) + " isn't in C major / A minor, so this step plays " + notes::toName (played);
        else if (t.on && t.condition.type != Condition::none)
            tooltip = "Condition: " + describe (t.condition);
        b->setTooltip (tooltip);
        b->repaint();
    }

    // Pages past the pattern's length can't be shown; the playing page is marked
    for (int i = 0; i < pageButtons.size(); ++i)
    {
        pageButtons[i]->setEnabled (i * stepsPerPage < p.length);
        pageButtons[i]->setColour (TextButton::textColourOffId,
                                   shownPlayStep >= 0 && shownPlayStep / stepsPerPage == i ? playheadColour : Colours::white);
    }
}

void PatternView::refreshInspector()
{
    const ScopedValueSetter<bool> busy (updating, true);
    selectedStep = jlimit (0, edited().length - 1, selectedStep);
    const auto& t = selectedTrig();
    const auto noteScale = notes::scaleFromInt (engine.sequencer().scale.load());

    stepLabel.setText ("Step " + String (selectedStep + 1) + (t.on ? "" : " (empty)"), dontSendNotification);

    for (Component* c : std::initializer_list<Component*> { &noteSlider, &velocitySlider, &trigLength, &nudgeSlider, &conditionBox,
                                                            &conditionValue, &conditionB, &retrigOn, &retrigRate, &retrigLength, &fadeSlider })
        c->setEnabled (t.on);

    const int played = notes::snap (t.note, noteScale, 0, notes::patternRange);
    noteSlider.setValue (played, dontSendNotification);
    noteSlider.setColour (Slider::textBoxTextColourId, played != t.note ? attention : Colours::white);
    noteSlider.setTooltip (played != t.note ? notes::toName (t.note) + " isn't in C major / A minor, so it plays " + notes::toName (played) : String());

    velocitySlider.setValue (t.velocity, dontSendNotification);
    nudgeSlider.setValue (t.nudge, dontSendNotification);

    auto lengthId = [] (double length)
    {
        const auto& choices = lengthChoices();
        for (size_t i = 0; i < choices.size(); ++i)
            if (std::abs (choices[i] - length) < 1e-9 || (length <= 0.0 && choices[i] <= 0.0))
                return (int) i + 1;
        return 5; // 1 step
    };
    trigLength.setSelectedId (lengthId (t.length), dontSendNotification);

    conditionBox.setSelectedId ((int) t.condition.type + 1, dontSendNotification);
    const bool isPercent = t.condition.type == Condition::percent, isRatio = t.condition.type == Condition::ratio;
    conditionValue.setVisible (isPercent || isRatio);
    conditionB.setVisible (isRatio);
    conditionValue.setRange (1, isPercent ? 99 : 8, 1);
    conditionValue.textFromValueFunction = [isPercent] (double v) { return String ((int) v) + (isPercent ? "%" : ""); };
    conditionValue.setValue (isPercent ? t.condition.percent : t.condition.a, dontSendNotification);
    conditionValue.updateText();
    conditionB.setValue (t.condition.b, dontSendNotification);

    retrigOn.setToggleState (t.retrig.on, dontSendNotification);
    retrigRate.setSelectedId (t.retrig.rateIndex + 1, dontSendNotification);
    retrigLength.setSelectedId (lengthId (t.retrig.length), dontSendNotification);
    fadeSlider.setValue (t.retrig.fade, dontSendNotification);
    for (Component* c : std::initializer_list<Component*> { &retrigRate, &retrigLength, &fadeSlider })
        c->setEnabled (t.on && t.retrig.on);
}

String PatternView::getScaleNotice() const
{
    const auto& p = edited();
    const auto noteScale = notes::scaleFromInt (engine.sequencer().scale.load());

    StringArray changedSteps;
    for (int step = 0; step < p.length; ++step)
        if (const auto& t = p.trigs[(size_t) step]; t.on && notes::snap (t.note, noteScale, 0, notes::patternRange) != t.note)
            changedSteps.add (String (step + 1));

    if (changedSteps.isEmpty())
        return {};

    return (changedSteps.size() == 1 ? "Step " : "Steps ") + changedSteps.joinIntoString (", ")
         + " play the white key below their sharp. Chromatic brings the sharps back.";
}

void PatternView::timerCallback()
{
    if (editPending && Time::getMillisecondCounter() - lastEditTime > 300)
        flushEditLog();

    const auto& player = engine.sequencer().patternPlayer();
    const int requested = player.requestedPattern.load();
    const int playingIndex = player.playingPattern.load();
    const int pass = player.currentPass.load();

    if (requested != shownRequested)
    {
        // The chain moved on, or a session was loaded: show the new pattern
        flushEditLog();
        shownRequested = requested;
        bank = requested / patternsPerBank;
        refresh();
    }
    else if (playingIndex != shownPlayingPattern || pass != shownPass)
    {
        shownPlayingPattern = playingIndex;
        shownPass = pass;
        refreshPatternControls();
    }

    const bool isPlaying = engine.sequencer().playing.load() && playingIndex == requested;
    if (const int step = isPlaying ? player.currentStep.load() : -1; step != shownPlayStep)
        refreshSteps();
}

//==============================================================================
void PatternView::paint (Graphics& g)
{
    g.setColour (Colours::white.withAlpha (0.08f));
    g.drawHorizontalLine (stepButtons[0]->getBottom() + 4, 0.0f, (float) getWidth());
}

void PatternView::resized()
{
    auto area = getLocalBounds();
    constexpr int rowHeight = 24, gap = 6;

    auto place = [] (Rectangle<int>& row, Component& c, int width, int after = 4)
    {
        c.setBounds (row.removeFromLeft (width));
        row.removeFromLeft (after);
    };

    auto row = area.removeFromTop (rowHeight);
    place (row, patternLabel, 52);
    for (auto* b : bankButtons)
        place (row, *b, 24, 1);
    row.removeFromLeft (8);
    programChangeBox.setBounds (row.removeFromRight (88));
    row.removeFromRight (6);
    const int patternWidth = jmin (28, row.getWidth() / patternsPerBank); // 28 fits "16"
    for (auto* b : patternButtons)
        place (row, *b, patternWidth, 0);

    area.removeFromTop (gap);
    row = area.removeFromTop (rowHeight);
    for (auto* b : pageButtons)
        place (row, *b, 30, 1);
    row.removeFromLeft (8);
    place (row, lengthLabel, 40);
    place (row, patternLength, 86, 8);
    place (row, speedLabel, 44);
    place (row, speedBox, 64, 8);
    place (row, changeLabel, 50);
    place (row, changeSlider, 80, 8);
    place (row, tempoLabel, 44);
    place (row, tempoSlider, 84, 4);
    statusLabel.setBounds (row);

    area.removeFromTop (gap);
    auto grid = area.removeFromTop (40);
    const int stepWidth = grid.getWidth() / stepsPerPage;
    for (auto* b : stepButtons)
        b->setBounds (grid.removeFromLeft (stepWidth));

    area.removeFromTop (gap + 4);
    row = area.removeFromTop (rowHeight);
    place (row, stepLabel, 96);
    place (row, noteLabel, 36);
    place (row, noteSlider, 110, 8);
    place (row, velocityLabel, 28);
    place (row, velocitySlider, 110, 8);
    place (row, trigLengthLabel, 50);
    place (row, trigLength, 96, 8);
    place (row, nudgeLabel, 48);
    place (row, nudgeSlider, jmax (60, row.getWidth()));

    area.removeFromTop (gap);
    row = area.removeFromTop (rowHeight);
    place (row, conditionLabel, 68);
    place (row, conditionBox, 110);
    place (row, conditionValue, 84);
    place (row, conditionB, 76, 10);
    place (row, retrigLabel, 46);
    place (row, retrigOn, 46);
    place (row, retrigRate, 64);
    place (row, retrigLength, 96, 8);
    place (row, fadeLabel, 36);
    place (row, fadeSlider, jmax (60, row.getWidth()));

    area.removeFromTop (gap);
    row = area.removeFromTop (rowHeight);
    place (row, swingLabel, 44);
    place (row, swingSlider, 120, 8);
    place (row, chanceLabel, 50);
    place (row, chanceSlider, 120, 8);
    place (row, fillButton, 46, 2);
    place (row, fillLatch, 54, 12);
    place (row, chainTitle, 44);
    chainClear.setBounds (row.removeFromRight (50));
    row.removeFromRight (4);
    chainBuild.setBounds (row.removeFromRight (50));
    row.removeFromRight (4);
    chainLabel.setBounds (row);

    area.removeFromTop (gap);
    row = area.removeFromTop (rowHeight);
    place (row, editLabel, 34);
    place (row, scopeSteps, 66, 1);
    place (row, scopePage, 60, 1);
    place (row, scopePattern, 96, 10);
    place (row, copyButton, 50);
    place (row, pasteButton, 80);
    place (row, clearButton, 80, 10);
    reloadButton.setBounds (row.removeFromRight (88));
    row.removeFromRight (4);
    saveButton.setBounds (row.removeFromRight (78));
    row.removeFromRight (10);
    clipLabel.setBounds (row);
}
