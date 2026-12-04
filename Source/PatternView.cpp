#include "PatternView.h"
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

    void setUpBox (ComboBox& box, const StringArray& items)
    {
        for (int i = 0; i < items.size(); ++i)
            box.addItem (items[i], i + 1);
    }
}

// A step on the grid: its note, a velocity bar, and marks for selection and the playhead
class PatternView::StepButton final : public TextButton
{
public:
    bool hasTrig = false, selected = false, playingNow = false, outside = false, marked = false;
    int velocity = 0;

    void paintButton (Graphics& g, bool over, bool down) override
    {
        auto r = getLocalBounds().toFloat().reduced (2.0f);
        auto fill = outside ? outsideColour : hasTrig ? trigColour : emptyColour;
        if (over && ! outside) fill = fill.brighter (0.1f);
        if (down) fill = fill.darker (0.1f);
        g.setColour (fill);
        g.fillRoundedRectangle (r, 4.0f);

        if (hasTrig)
        {
            g.setColour (Colours::black.withAlpha (0.35f));
            g.fillRect (r.removeFromBottom (4.0f).withWidth (r.getWidth() * (float) velocity / 127.0f));
        }

        if (selected)
        {
            g.setColour (Colours::white);
            g.drawRoundedRectangle (getLocalBounds().toFloat().reduced (1.0f), 4.0f, 2.0f);
        }

        if (playingNow)
        {
            g.setColour (playheadColour);
            g.fillRect (getLocalBounds().toFloat().reduced (6.0f, 0.0f).removeFromTop (3.0f));
        }

        g.setColour (marked ? attention : outside ? Colours::white.withAlpha (0.3f) : Colours::white);
        g.setFont (FontOptions (12.0f));
        g.drawText (getButtonText(), getLocalBounds().reduced (2, 6), Justification::centred);
    }
};

//==============================================================================
PatternView::PatternView (HostEngine& e) : engine (e)
{
    auto& player = engine.sequencer().patternPlayer();
    bank = player.requestedPattern.load() / patternsPerBank;

    addAndMakeVisible (patternLabel);
    for (int i = 0; i < numBanks; ++i)
    {
        auto* b = bankButtons.add (new TextButton (String::charToString ((juce_wchar) ('A' + i))));
        b->setRadioGroupId (1001);
        b->setClickingTogglesState (true);
        b->onClick = [this, i] { bank = i; refreshPatternControls(); };
        addAndMakeVisible (b);
    }

    for (int i = 0; i < patternsPerBank; ++i)
    {
        auto* b = patternButtons.add (new TextButton (String (i + 1)));
        b->onClick = [this, i] { choosePattern (bank * patternsPerBank + i); };
        addAndMakeVisible (b);
    }

    for (int i = 0; i < maxSteps / stepsPerPage; ++i)
    {
        auto* b = pageButtons.add (new TextButton (String (i + 1)));
        b->setRadioGroupId (1002);
        b->setClickingTogglesState (true);
        b->setTooltip ("Show steps " + String (i * stepsPerPage + 1) + " to " + String ((i + 1) * stepsPerPage));
        b->onClick = [this, i] { page = i; refreshSteps(); };
        addAndMakeVisible (b);
    }

    auto setUpSlider = [this] (Slider& s, Slider::SliderStyle style, double lo, double hi, double step)
    {
        s.setSliderStyle (style);
        s.setTextBoxStyle (style == Slider::IncDecButtons ? Slider::TextBoxLeft : Slider::TextBoxRight, false, 44, 22);
        s.setRange (lo, hi, step);
        addAndMakeVisible (s);
    };

    setUpSlider (patternLength, Slider::IncDecButtons, 1, maxSteps, 1);
    patternLength.onValueChange = [this] { if (! updating) { edited().setLength ((int) patternLength.getValue()); changed(); } };

    setUpBox (speedBox, { "1/8x", "1/4x", "1/2x", "3/4x", "1x", "3/2x", "2x" });
    speedBox.setTooltip ("Playback speed relative to the tempo");
    speedBox.onChange = [this] { if (! updating) { edited().speedIndex = speedBox.getSelectedId() - 1; changed(); } };
    addAndMakeVisible (speedBox);

    setUpSlider (changeSlider, Slider::IncDecButtons, 0, 1024, 1);
    changeSlider.textFromValueFunction = [] (double v) { return v <= 0 ? String ("Off") : String ((int) v); };
    changeSlider.setTooltip ("Steps played before a queued pattern takes over. Off: the pattern's length.");
    changeSlider.onValueChange = [this] { if (! updating) { edited().changeLength = (int) changeSlider.getValue(); changed(); } };

    setUpSlider (tempoSlider, Slider::IncDecButtons, 0, 300, 1);
    tempoSlider.textFromValueFunction = [] (double v) { return v <= 0 ? String ("Same") : String ((int) v); };
    tempoSlider.setTooltip ("The tempo this pattern sets when it starts. Same: keep the current tempo.");
    tempoSlider.onValueChange = [this] { if (! updating) { edited().bpm = tempoSlider.getValue(); changed(); } };

    setUpSlider (swingSlider, Slider::LinearHorizontal, 50, 80, 1);
    swingSlider.setTextValueSuffix ("%");
    swingSlider.onValueChange = [this] { if (! updating) { edited().swing = (int) swingSlider.getValue(); changed(); } };

    setUpSlider (chanceSlider, Slider::LinearHorizontal, 0, 100, 1);
    chanceSlider.setTextValueSuffix ("%");
    chanceSlider.setTooltip ("Chance that a trig without a condition plays");
    chanceSlider.onValueChange = [this] { if (! updating) { edited().chance = (int) chanceSlider.getValue(); changed(); } };

    for (auto* s : { &changeSlider, &tempoSlider })
    {
        s->setTextBoxStyle (Slider::TextBoxLeft, false, 38, 22);
        s->updateText();
    }

    for (auto* l : { &lengthLabel, &speedLabel, &changeLabel, &swingLabel, &chanceLabel, &tempoLabel, &chainTitle })
        addAndMakeVisible (*l);

    auto updateFill = [this]
    {
        engine.sequencer().patternPlayer().fill = fillButton.isDown() || fillLatch.getToggleState();
    };
    fillButton.setTooltip ("Fill mode while held");
    fillButton.onStateChange = updateFill;
    fillLatch.setClickingTogglesState (true);
    fillLatch.setColour (TextButton::buttonOnColourId, attention.darker (0.4f));
    fillLatch.setTooltip ("Keep Fill mode on");
    fillLatch.onClick = updateFill;
    addAndMakeVisible (fillButton);
    addAndMakeVisible (fillLatch);

    chainAdd.setTooltip ("Add the selected pattern to the end of the chain");
    chainAdd.onClick = [this]
    {
        auto& chain = engine.patternProject().chain;
        if ((int) chain.size() < maxChainLength)
            chain.push_back (getEditedPattern());
        changed();
    };
    chainClear.onClick = [this] { engine.patternProject().chain.clear(); changed(); };
    addAndMakeVisible (chainAdd);
    addAndMakeVisible (chainClear);
    chainLabel.setMinimumHorizontalScale (0.6f);
    addAndMakeVisible (chainLabel);
    statusLabel.setJustificationType (Justification::centredRight);
    statusLabel.setFont (FontOptions (13.0f));
    statusLabel.setMinimumHorizontalScale (0.8f);
    statusLabel.setColour (Label::textColourId, Colour (0xffb8bec6));
    addAndMakeVisible (statusLabel);

    for (int i = 0; i < stepsPerPage; ++i)
    {
        auto* b = stepButtons.add (new StepButton());
        b->onClick = [this, i] { clickStep (i); };
        addAndMakeVisible (b);
    }

    // Inspector
    stepLabel.setFont (FontOptions (14.0f, Font::bold));
    addAndMakeVisible (stepLabel);
    for (auto* l : { &noteLabel, &velocityLabel, &trigLengthLabel, &nudgeLabel, &conditionLabel, &retrigLabel, &fadeLabel })
        addAndMakeVisible (*l);

    setUpSlider (noteSlider, Slider::IncDecButtons, notes::patternRange.lowest, notes::patternRange.highest, 1);
    noteSlider.setTextBoxStyle (Slider::TextBoxLeft, false, 48, 22);
    noteSlider.getScale = [this] { return notes::scaleFromInt (engine.sequencer().scale.load()); };
    noteSlider.textFromValueFunction = [] (double v) { return notes::toName ((int) v); };
    noteSlider.valueFromTextFunction = [this] (const String& typed)
    {
        const int note = notes::fromName (typed);
        return note < 0 ? noteSlider.getValue() : (double) notes::snap (note, noteSlider.getScale(), 0, notes::patternRange);
    };
    noteSlider.onValueChange = [this] { if (! updating) { selectedTrig().note = (int) noteSlider.getValue(); changed(); } };

    setUpSlider (velocitySlider, Slider::LinearBar, 1, 127, 1);
    velocitySlider.onValueChange = [this] { if (! updating) { selectedTrig().velocity = (int) velocitySlider.getValue(); changed(); } };

    StringArray lengths;
    for (double l : lengthChoices())
        lengths.add (lengthName (l));
    setUpBox (trigLength, lengths);
    trigLength.onChange = [this] { if (! updating) { selectedTrig().length = lengthChoices()[(size_t) trigLength.getSelectedId() - 1]; changed(); } };
    addAndMakeVisible (trigLength);

    setUpSlider (nudgeSlider, Slider::LinearBar, -maxNudge, maxNudge, 1);
    nudgeSlider.setTooltip ("Micro-timing: play early (negative) or late, in 1/24ths of a step");
    nudgeSlider.onValueChange = [this] { if (! updating) { selectedTrig().nudge = (int) nudgeSlider.getValue(); changed(); } };

    setUpBox (conditionBox, { "None", "Fill", "Not fill", "Previous", "Not previous", "First", "Not first", "Chance %", "A:B" });
    conditionBox.setTooltip ("When the trig plays. Previous: if the last condition on this track was true. "
                             "A:B: on pass A of every B.");
    conditionBox.onChange = [this] { if (! updating) { selectedTrig().condition.type = (Condition) (conditionBox.getSelectedId() - 1); changed(); } };
    addAndMakeVisible (conditionBox);

    setUpSlider (conditionValue, Slider::IncDecButtons, 1, 99, 1);
    conditionValue.onValueChange = [this]
    {
        if (updating)
            return;
        auto& c = selectedTrig().condition;
        if (c.type == Condition::percent)
            c.percent = (int) conditionValue.getValue();
        else
            c.a = jlimit (1, c.b, (int) conditionValue.getValue());
        changed();
    };
    conditionValue.setTextBoxStyle (Slider::TextBoxLeft, false, 34, 22);
    setUpSlider (conditionB, Slider::IncDecButtons, 1, 8, 1);
    conditionB.setTextBoxStyle (Slider::TextBoxLeft, false, 26, 22);
    conditionB.onValueChange = [this]
    {
        if (updating)
            return;
        auto& c = selectedTrig().condition;
        c.b = (int) conditionB.getValue();
        c.a = jmin (c.a, c.b);
        changed();
    };

    retrigOn.onClick = [this] { if (! updating) { selectedTrig().retrig.on = retrigOn.getToggleState(); changed(); } };
    addAndMakeVisible (retrigOn);

    StringArray rates;
    for (int r : retrigRates)
        rates.add ("1/" + String (r));
    setUpBox (retrigRate, rates);
    retrigRate.setTooltip ("Retrig rate: 1/16 is once per step, 1/32 twice, 1/12 and 1/24 are triplets");
    retrigRate.onChange = [this] { if (! updating) { selectedTrig().retrig.rateIndex = retrigRate.getSelectedId() - 1; changed(); } };
    addAndMakeVisible (retrigRate);

    setUpBox (retrigLength, lengths);
    retrigLength.setTooltip ("How long the retrigs continue. Infinite: until the next trig.");
    retrigLength.onChange = [this] { if (! updating) { selectedTrig().retrig.length = lengthChoices()[(size_t) retrigLength.getSelectedId() - 1]; changed(); } };
    addAndMakeVisible (retrigLength);

    setUpSlider (fadeSlider, Slider::LinearBar, -128, 127, 1);
    fadeSlider.setTooltip ("Retrig velocity: negative fades out, positive fades in");
    fadeSlider.onValueChange = [this] { if (! updating) { selectedTrig().retrig.fade = (int) fadeSlider.getValue(); changed(); } };

    refresh();
    startTimerHz (30);
}

PatternView::~PatternView() = default;

juce::Button& PatternView::getStepButton (int i)     { return *stepButtons[i]; }
String PatternView::getStepText (int i) const        { return stepButtons[i]->getButtonText(); }

//==============================================================================
Pattern& PatternView::edited()
{
    return engine.patternProject().patterns[(size_t) jlimit (0, numPatterns - 1, getEditedPattern())];
}

void PatternView::changed()
{
    engine.patternsChanged();
    refresh();
}

void PatternView::refresh()
{
    refreshPatternControls();
    refreshSteps();
    refreshInspector();
}

void PatternView::choosePattern (int index)
{
    auto& player = engine.sequencer().patternPlayer();
    player.requestedPattern = index;
    mlog::info ("ui: pattern " + patternName (index) + (engine.sequencer().playing.load() ? " queued" : " selected"));

    // Choosing a pattern by hand ends the chain
    if (! engine.patternProject().chain.empty())
    {
        engine.patternProject().chain.clear();
        engine.patternsChanged();
    }

    selectedStep = jmin (selectedStep, edited().length - 1);
    refresh();
}

void PatternView::clickStep (int indexOnPage)
{
    const int step = page * stepsPerPage + indexOnPage;
    if (step >= edited().length)
        return;

    auto& trig = edited().trigs[(size_t) step];
    if (! trig.on)
    {
        // A new trig takes the note and velocity of the step selected before
        const auto& previous = selectedTrig();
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
    }

    changed();
}

//==============================================================================
void PatternView::refreshPatternControls()
{
    const ScopedValueSetter<bool> busy (updating, true);
    const auto& player = engine.sequencer().patternPlayer();
    const int requested = player.requestedPattern.load();
    const int playingIndex = player.playingPattern.load();
    const bool isPlaying = engine.sequencer().playing.load() && engine.sequencer().mode.load() == (int) StepSequencer::Mode::pattern;
    const auto& project = engine.patternProject();

    bankButtons[bank]->setToggleState (true, dontSendNotification);
    for (int i = 0; i < patternsPerBank; ++i)
    {
        const int index = bank * patternsPerBank + i;
        auto* b = patternButtons[i];
        const bool isPlayingThis = isPlaying && index == playingIndex;
        const bool queued = isPlaying && index == requested && requested != playingIndex;

        b->setColour (TextButton::buttonColourId, isPlayingThis ? playingColour
                                                : queued ? attention.darker (0.3f)
                                                : ! project.patterns[(size_t) index].isEmpty() ? hasDataColour
                                                : emptyColour);
        b->setColour (TextButton::textColourOffId, index == requested ? Colours::white : Colours::white.withAlpha (0.65f));
        b->setTooltip (patternName (index) + (isPlayingThis ? ", playing" : queued ? ", starts when the current pattern ends" : ""));
    }

    pageButtons[page]->setToggleState (true, dontSendNotification);

    const auto& p = edited();
    patternLength.setValue (p.length, dontSendNotification);
    speedBox.setSelectedId (p.speedIndex + 1, dontSendNotification);
    changeSlider.setValue (p.changeLength, dontSendNotification);
    tempoSlider.setValue (p.bpm, dontSendNotification);
    swingSlider.setValue (p.swing, dontSendNotification);
    chanceSlider.setValue (p.chance, dontSendNotification);

    StringArray chainNames;
    for (size_t i = 0; i < project.chain.size(); ++i)
    {
        auto name = patternName (project.chain[i]);
        if (isPlaying && (int) i == player.chainPosition.load())
            name = "[" + name + "]";
        chainNames.add (name);
    }
    chainLabel.setText (chainNames.isEmpty() ? String ("none") : chainNames.joinIntoString (" "), dontSendNotification);
    chainClear.setEnabled (! project.chain.empty());

    String status = patternName (requested);
    if (isPlaying)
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
        b->playingNow = step == shownPlayStep;
        b->velocity = t.velocity;
        b->marked = t.on && played != t.note;
        b->setButtonText (t.on ? notes::toName (played) : String (step + 1));
        b->setTooltip (b->marked ? notes::toName (t.note) + " isn't in C major / A minor, so this step plays " + notes::toName (played)
                                 : t.on && t.condition.type != Condition::none ? "Condition: " + describe (t.condition)
                                 : String());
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
    auto& p = const_cast<PatternView*> (this)->edited();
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
    const auto& player = engine.sequencer().patternPlayer();
    const int requested = player.requestedPattern.load();
    const int playingIndex = player.playingPattern.load();
    const int pass = player.currentPass.load();

    if (requested != shownRequested)
    {
        // The chain moved on, or a session was loaded: show the new pattern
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
    place (row, patternLabel, 56);
    for (auto* b : bankButtons)
        place (row, *b, 26, 1);
    row.removeFromLeft (8);
    const int patternWidth = jmin (28, row.getWidth() / patternsPerBank);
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
    place (row, tempoSlider, 80, 4);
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
    chainAdd.setBounds (row.removeFromRight (44));
    row.removeFromRight (4);
    chainLabel.setBounds (row);
}
