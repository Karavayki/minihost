#include "SimpleView.h"
#include "Log.h"
#include "Palette.h"
#include "SimplePlayer.h"
#include "StepSequencer.h"

using namespace juce;

namespace
{
    constexpr int playheadStripHeight = 10;
    constexpr int knobModeGroup = 7101, buttonModeGroup = 7102; // radio groups

    constexpr const char* knobModeNames[] = { "note", "velocity", "gate length" };
    constexpr const char* buttonModeNames[] = { "on", "skip", "slide", "jump" };

    void setUpKnob (Slider& knob, double lowest, double highest)
    {
        knob.setSliderStyle (Slider::RotaryHorizontalVerticalDrag);
        knob.setTextBoxStyle (Slider::TextBoxBelow, false, 56, 18);
        knob.setRange (lowest, highest, 1.0);
    }

    String stepName (int step)
    {
        return "Simple step " + String (step + 1); // as the log names it
    }
}

SimpleView::SimpleView (HostEngine& e) : engine (e)
{
    for (size_t i = 0; i < knobModeButtons.size(); ++i)
    {
        auto& b = knobModeButtons[i];
        b.setRadioGroupId (knobModeGroup);
        b.setClickingTogglesState (true);
        b.setColour (TextButton::buttonOnColourId, palette::toggleOn);
        // A radio button that's turned off by another sends onClick too, so only the one turned on acts
        b.onClick = [this, i]
        {
            if (knobModeButtons[i].getToggleState())
                setKnobMode (static_cast<KnobMode> (i));
        };
        addAndMakeVisible (b);
    }
    knobModeButtons[0].setTooltip ("The knobs set each step's note");
    knobModeButtons[1].setTooltip ("The knobs set each step's velocity");
    knobModeButtons[2].setTooltip ("The knobs set how much of each step its note is held for");

    for (size_t i = 0; i < buttonModeButtons.size(); ++i)
    {
        auto& b = buttonModeButtons[i];
        b.setRadioGroupId (buttonModeGroup);
        b.setClickingTogglesState (true);
        b.setColour (TextButton::buttonOnColourId, palette::toggleOn);
        b.onClick = [this, i]
        {
            if (buttonModeButtons[i].getToggleState())
                setButtonMode (static_cast<ButtonMode> (i));
        };
        addAndMakeVisible (b);
    }
    buttonModeButtons[0].setTooltip ("A step's button turns its note on or off. Off is a rest: the step keeps its time.");
    buttonModeButtons[1].setTooltip ("A step's button skips the step, or brings it back");
    buttonModeButtons[2].setTooltip ("A step's button makes its note slide into the next note played");
    buttonModeButtons[3].setTooltip ("A step's button makes it the next step played. While stopped, Play starts there.");

    lengthSlider.setSliderStyle (Slider::LinearHorizontal);
    lengthSlider.setTextBoxStyle (Slider::TextBoxRight, false, 32, 22);
    lengthSlider.setRange (1.0, simple::maxSteps, 1.0);
    lengthSlider.setTooltip ("How many steps play, from step 1");
    lengthSlider.onValueChange = [this]
    {
        engine.simpleSequence().length = (int) lengthSlider.getValue();
        published();
    };
    lengthSlider.onDragEnd = [this] { mlog::info ("ui: Simple length " + String ((int) lengthSlider.getValue())); };

    for (int d = 0; d < simple::numDirections; ++d)
        directionBox.addItem (simple::directionName (static_cast<simple::Direction> (d)), d + 1);
    directionBox.setTooltip ("The order the steps play in");
    directionBox.onChange = [this]
    {
        const int index = directionBox.getSelectedId() - 1;
        if (! isPositiveAndBelow (index, simple::numDirections))
            return; // nothing chosen
        const auto direction = static_cast<simple::Direction> (index);
        engine.simpleSequence().direction = direction;
        published();
        mlog::info ("ui: Simple direction " + simple::directionName (direction));
    };

    for (int r = 0; r < simple::numResolutions; ++r)
        resolutionBox.addItem (simple::resolutionName (static_cast<simple::Resolution> (r)), r + 1);
    resolutionBox.setTooltip ("How long each step is: a quarter, an eighth or a sixteenth note");
    resolutionBox.onChange = [this]
    {
        const int index = resolutionBox.getSelectedId() - 1;
        if (! isPositiveAndBelow (index, simple::numResolutions))
            return; // nothing chosen
        const auto resolution = static_cast<simple::Resolution> (index);
        engine.simpleSequence().resolution = resolution;
        published();
        mlog::info ("ui: Simple step " + simple::resolutionName (resolution));
    };

    resetButton.setTooltip ("Turns every step on, removes the skips and the slides. Notes, velocities and gate lengths stay.");
    resetButton.onClick = [this]
    {
        engine.simpleSequence().reset();
        published();
        mlog::info ("ui: Simple reset: every step on, no skips, no slides");
    };

    for (Component* c : std::initializer_list<Component*> { &knobsLabel, &buttonsLabel, &lengthLabel, &directionLabel,
                                                            &resolutionLabel, &lengthSlider, &directionBox, &resolutionBox,
                                                            &resetButton })
        addAndMakeVisible (c);

    for (int i = 0; i < simple::maxSteps; ++i)
        setUpStep (i);

    setKnobMode (KnobMode::note);
    setButtonMode (ButtonMode::on);
    refresh();
    startTimerHz (30);
}

void SimpleView::setUpStep (int index)
{
    auto& column = columns[(size_t) index];

    column.button.setButtonText (String (index + 1));
    column.button.setColour (TextButton::buttonColourId, palette::stepOff);
    column.button.onClick = [this, index] { stepClicked (index); };
    addAndMakeVisible (column.button);

    setUpKnob (column.note, notes::lowest, notes::highest);
    column.note.getScale = [this] { return scale(); };
    column.note.textFromValueFunction = [] (double v) { return notes::toName ((int) v); };
    column.note.valueFromTextFunction = [&column] (const String& typed)
    {
        const int note = notes::fromName (typed);
        return note < 0 ? column.note.getValue() : (double) notes::snap (note, column.note.getScale());
    };
    column.note.onValueChange = [this, &column, index]
    {
        editStep (index, [&column] (simple::Step& s) { s.note = (int) column.note.getValue(); });
    };
    column.note.onDragEnd = [&column, index]
    {
        mlog::info ("ui: " + stepName (index) + " note " + notes::toName ((int) column.note.getValue()));
    };
    addChildComponent (column.note);

    setUpKnob (column.velocity, 1.0, 127.0);
    column.velocity.onValueChange = [this, &column, index]
    {
        editStep (index, [&column] (simple::Step& s) { s.velocity = (int) column.velocity.getValue(); });
    };
    column.velocity.onDragEnd = [&column, index]
    {
        mlog::info ("ui: " + stepName (index) + " velocity " + String ((int) column.velocity.getValue()));
    };
    addChildComponent (column.velocity);

    setUpKnob (column.gateLength, simple::shortestGate * 100.0, simple::longestGate * 100.0);
    column.gateLength.setTextValueSuffix ("%");
    column.gateLength.onValueChange = [this, &column, index]
    {
        editStep (index, [&column] (simple::Step& s) { s.gateLength = column.gateLength.getValue() / 100.0; });
    };
    column.gateLength.onDragEnd = [&column, index]
    {
        mlog::info ("ui: " + stepName (index) + " gate length " + String ((int) column.gateLength.getValue()) + "%");
    };
    addChildComponent (column.gateLength);

    column.details.setJustificationType (Justification::centred);
    column.details.setFont (FontOptions (12.0f));
    column.details.setColour (Label::textColourId, palette::quietText);
    column.details.setMinimumHorizontalScale (0.6f);
    addAndMakeVisible (column.details);
}

//==============================================================================
void SimpleView::setKnobMode (KnobMode mode)
{
    const bool changed = mode != knobMode;
    knobMode = mode;
    knobModeButtons[(size_t) mode].setToggleState (true, dontSendNotification);
    for (auto& column : columns)
    {
        column.note.setVisible (mode == KnobMode::note);
        column.velocity.setVisible (mode == KnobMode::velocity);
        column.gateLength.setVisible (mode == KnobMode::gateLength);
    }
    refresh();
    if (changed)
        mlog::info (String ("ui: Simple knobs set ") + knobModeNames[(size_t) mode]);
}

void SimpleView::setButtonMode (ButtonMode mode)
{
    const bool changed = mode != buttonMode;
    buttonMode = mode;
    buttonModeButtons[(size_t) mode].setToggleState (true, dontSendNotification);

    auto onColour = palette::stepOn;
    if (mode == ButtonMode::slide)
        onColour = palette::slide;
    else if (mode == ButtonMode::skip)
        onColour = palette::toggleOn;
    for (auto& column : columns)
    {
        column.button.setClickingTogglesState (mode != ButtonMode::jump);
        column.button.setColour (TextButton::buttonOnColourId, onColour);
    }
    refresh();
    if (changed)
        mlog::info (String ("ui: Simple buttons set ") + buttonModeNames[(size_t) mode]);
}

void SimpleView::editStep (int step, const std::function<void (simple::Step&)>& change)
{
    change (engine.simpleSequence().steps[(size_t) step]);
    engine.simpleSequenceChanged();
    refreshStep (step);
}

void SimpleView::stepClicked (int step)
{
    auto& s = engine.simpleSequence().steps[(size_t) step];
    const bool lit = columns[(size_t) step].button.getToggleState();

    switch (buttonMode)
    {
        case ButtonMode::on:
            s.on = lit;
            mlog::info ("ui: " + stepName (step) + (lit ? " on" : " off, a rest"));
            break;
        case ButtonMode::skip:
            s.active = ! lit;
            mlog::info ("ui: " + stepName (step) + (lit ? " skipped" : " no longer skipped"));
            break;
        case ButtonMode::slide:
            s.slide = lit;
            mlog::info ("ui: " + stepName (step) + (lit ? " slides" : " doesn't slide"));
            break;
        case ButtonMode::jump:
        {
            auto& seq = engine.sequencer();
            seq.simplePlayer().jumpTo = step;
            const bool wasPlaying = seq.playing.load();
            mlog::info ("ui: " + String (wasPlaying ? "jump to " : "play from ") + stepName (step));
            if (! wasPlaying && startPlaying != nullptr)
                startPlaying();
            return; // nothing in the sequence changed
        }
    }

    engine.simpleSequenceChanged();
    refreshStep (step);
}

// After a change to the whole sequence: publish it and show it again
void SimpleView::published()
{
    engine.simpleSequenceChanged();
    refresh();
}

//==============================================================================
notes::Scale SimpleView::scale() const
{
    return notes::scaleFromInt (engine.sequencer().scale.load());
}

void SimpleView::refresh()
{
    const auto& s = engine.simpleSequence();
    lengthSlider.setValue (s.length, dontSendNotification);
    directionBox.setSelectedId ((int) s.direction + 1, dontSendNotification);
    resolutionBox.setSelectedId ((int) s.resolution + 1, dontSendNotification);

    for (int i = 0; i < simple::maxSteps; ++i)
        refreshStep (i);
    repaint();
}

// The knobs show the step's values. A note knob shows the note the step plays; when
// that differs from the note entered, it turns amber and says why. Skipped steps are
// dimmed, and steps past the length more so.
void SimpleView::refreshStep (int index)
{
    const auto& sequence = engine.simpleSequence();
    const auto& step = sequence.steps[(size_t) index];
    auto& column = columns[(size_t) index];

    const int played = sequence.playedNote (index, scale());
    column.note.setValue (played, dontSendNotification);
    column.velocity.setValue (step.velocity, dontSendNotification);
    column.gateLength.setValue (juce::roundToInt (step.gateLength * 100.0), dontSendNotification);

    const bool marked = played != step.note;
    if (marked != column.marked)
    {
        column.marked = marked;
        for (auto id : { Slider::textBoxTextColourId, Slider::rotarySliderFillColourId })
        {
            if (marked)
                column.note.setColour (id, palette::attention);
            else
                column.note.removeColour (id);
        }
    }
    column.note.setTooltip (marked ? notes::describeSnap (step.note, played, scale()) + ". Chromatic plays "
                                         + notes::toName (step.note) + " again."
                                   : String());

    switch (buttonMode)
    {
        case ButtonMode::on:     column.button.setToggleState (step.on, dontSendNotification); break;
        case ButtonMode::skip:   column.button.setToggleState (! step.active, dontSendNotification); break;
        case ButtonMode::slide:  column.button.setToggleState (step.slide, dontSendNotification); break;
        case ButtonMode::jump:   column.button.setToggleState (false, dontSendNotification); break;
    }

    const bool inLength = index < sequence.length;
    column.button.setEnabled (inLength || buttonMode != ButtonMode::jump); // a jump past the length is ignored
    column.details.setText (describeOtherValues (index), dontSendNotification);

    // Steps past the length fade the most, skipped steps less
    float alpha = 1.0f;
    if (! inLength)
        alpha = 0.35f;
    else if (! step.active)
        alpha = 0.55f;
    for (Component* c : std::initializer_list<Component*> { &column.button, &column.note, &column.velocity,
                                                            &column.gateLength, &column.details })
        c->setAlpha (alpha);
}

// What the knob doesn't show, so every value can be read at once: "100, 50%, slide"
String SimpleView::describeOtherValues (int index) const
{
    const auto& sequence = engine.simpleSequence();
    const auto& step = sequence.steps[(size_t) index];

    StringArray parts;
    if (knobMode != KnobMode::note)
        parts.add (notes::toName (sequence.playedNote (index, scale())));
    if (knobMode != KnobMode::velocity)
        parts.add (String (step.velocity));
    if (knobMode != KnobMode::gateLength)
        parts.add (String (juce::roundToInt (step.gateLength * 100.0)) + "%");
    if (! step.on)
        parts.add ("rest");
    if (! step.active)
        parts.add ("skip");
    if (step.slide)
        parts.add ("slide");
    return parts.joinIntoString (", ");
}

String SimpleView::getScaleNotice() const
{
    const auto& sequence = engine.simpleSequence();
    StringArray changed;
    for (int i = 0; i < sequence.length; ++i)
        if (sequence.playedNote (i, scale()) != sequence.steps[(size_t) i].note)
            changed.add (String (i + 1));
    return notes::describeSnappedSteps (changed, scale());
}

//==============================================================================
void SimpleView::timerCallback()
{
    const auto& seq = engine.sequencer();
    const bool simpleMode = seq.mode.load() == (int) StepSequencer::Mode::simple;
    if (const int step = simpleMode ? seq.currentStep.load() : -1; step != shownStep)
    {
        shownStep = step;
        ++playheadRepaints;
        repaint (gridArea);
    }
}

Rectangle<int> SimpleView::getPlayheadBounds (int step) const
{
    if (! isPositiveAndBelow (step, simple::maxSteps))
        return {};

    const auto button = columns[(size_t) step].button.getBounds();
    return { button.getX(), button.getY() - playheadStripHeight + 2, button.getWidth(), playheadStripHeight - 5 };
}

// The playhead: a bar above the step playing now and a tint over its column. Both are
// inside gridArea, which is what the timer repaints.
void SimpleView::paint (Graphics& g)
{
    if (! isPositiveAndBelow (shownStep, simple::maxSteps))
        return;

    const auto& column = columns[(size_t) shownStep];
    g.setColour (palette::playhead);
    g.fillRoundedRectangle (getPlayheadBounds (shownStep).toFloat(), 2.0f);
    g.setColour (palette::playhead.withAlpha (0.12f));
    g.fillRoundedRectangle (column.button.getBounds().getUnion (column.details.getBounds()).expanded (3).toFloat(), 4.0f);
}

void SimpleView::resized()
{
    auto area = getLocalBounds();
    constexpr int rowHeight = 24;

    auto place = [] (Rectangle<int>& row, Component& c, int width, int after = 4)
    {
        c.setBounds (row.removeFromLeft (width));
        row.removeFromLeft (after);
    };

    auto row = area.removeFromTop (rowHeight);
    place (row, knobsLabel, 46);
    for (auto& b : knobModeButtons)
        place (row, b, 72, 2);
    row.removeFromLeft (18);
    place (row, buttonsLabel, 58);
    for (auto& b : buttonModeButtons)
        place (row, b, 62, 2);

    area.removeFromTop (6);
    row = area.removeFromTop (rowHeight);
    place (row, lengthLabel, 50);
    place (row, lengthSlider, 160, 14);
    place (row, directionLabel, 64);
    place (row, directionBox, 120, 14);
    place (row, resolutionLabel, 36);
    place (row, resolutionBox, 70, 14);
    place (row, resetButton, 70);

    area.removeFromTop (6);
    gridArea = area;
    const int stepRowHeight = area.getHeight() / 2;
    for (int r = 0; r < 2; ++r)
    {
        auto stepRow = area.removeFromTop (stepRowHeight);
        const int columnWidth = stepRow.getWidth() / simple::stepsPerRow;
        for (int c = 0; c < simple::stepsPerRow; ++c)
        {
            auto& column = columns[(size_t) (r * simple::stepsPerRow + c)];
            auto bounds = stepRow.removeFromLeft (columnWidth).reduced (5, 0);
            bounds.removeFromTop (playheadStripHeight);
            column.button.setBounds (bounds.removeFromTop (28));
            bounds.removeFromTop (2);
            column.details.setBounds (bounds.removeFromBottom (16));
            for (Component* knob : std::initializer_list<Component*> { &column.note, &column.velocity, &column.gateLength })
                knob->setBounds (bounds);
        }
    }
}
