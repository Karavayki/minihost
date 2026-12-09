#include "LivePanel.h"
#include "Log.h"
#include "Palette.h"
#include "PatternPlayer.h"
#include "Metronome.h"
#include "StepSequencer.h"
#include "Transport.h"

using namespace juce;

namespace
{
    void setUpToggle (TextButton& b, Colour on, const String& tip)
    {
        b.setClickingTogglesState (true);
        b.setColour (TextButton::buttonOnColourId, on);
        b.setTooltip (tip);
        b.setWantsKeyboardFocus (false); // keys stay with the window, so they keep playing notes
    }

    void setUpSlider (Slider& s, double min, double max, double step, const String& suffix, const String& tip)
    {
        s.setSliderStyle (Slider::LinearHorizontal);
        s.setTextBoxStyle (Slider::TextBoxRight, false, 44, 22);
        s.setRange (min, max, step);
        s.setTextValueSuffix (suffix);
        s.setTooltip (tip);
        s.setWantsKeyboardFocus (false);
    }
}

LivePanel::LivePanel (HostEngine& e, ComputerKeyboard& k) : engine (e), keyboard (k)
{
    auto& seq = engine.sequencer();
    auto& transport = engine.transport();
    auto& click = engine.metronome();

    setUpToggle (recordButton, palette::recording, "Record what you play into the pattern while it plays (Pattern sequencer)");
    recordButton.onClick = [this]
    {
        engine.sequencer().recording = recordButton.getToggleState();
        mlog::info (String ("ui: record ") + (recordButton.getToggleState() ? "on" : "off"));
    };

    setUpToggle (countInButton, palette::liveOn, "Count in one bar before a recording starts");
    countInButton.onClick = [this, &transport]
    {
        transport.countIn = countInButton.getToggleState();
        mlog::info (String ("ui: count-in ") + (countInButton.getToggleState() ? "on" : "off"));
    };

    setUpToggle (onGridButton, palette::liveOn, "Record notes exactly on the steps, without their timing offset");
    onGridButton.onClick = [this, &seq]
    {
        seq.quantizeRecording = onGridButton.getToggleState();
        mlog::info (String ("ui: record on grid ") + (onGridButton.getToggleState() ? "on" : "off"));
    };

    setUpToggle (clockButton, palette::liveOn, "Send MIDI Start, Stop and Clock to the synth, for synths that sync to MIDI clock");
    clockButton.onClick = [this, &seq]
    {
        seq.sendMidiClock = clockButton.getToggleState();
        mlog::info (String ("ui: midi clock ") + (clockButton.getToggleState() ? "on" : "off"));
    };

    setUpToggle (keysButton, palette::liveOn, "Play from the computer keyboard: Z S X D C V G B H N J M , and Q 2 W 3 E R 5 T 6 Y 7 U I");
    keysButton.onClick = [this, &seq]
    {
        seq.keysEnabled = keysButton.getToggleState();
        if (! keysButton.getToggleState())
            keyboard.releaseAll();
        mlog::info (String ("ui: computer keyboard ") + (keysButton.getToggleState() ? "on" : "off"));
    };

    setUpSlider (transpose, -48, 48, 1, " st", "Transpose the computer keyboard, in semitones (Z plays C3 at 0)");
    transpose.onValueChange = [this, &seq] { seq.keysTranspose = (int) transpose.getValue(); };
    transpose.onDragEnd = [this] { mlog::info ("ui: keys transpose " + String ((int) transpose.getValue())); };

    tapButton.setTooltip ("Tap four times or more on the beat to set the tempo");
    tapButton.setWantsKeyboardFocus (false);
    tapButton.onClick = [this] { tap(); };

    setUpSlider (strength, 0, 100, 1, "%", "How far Apply pulls the pattern's notes toward the steps");
    strength.setValue (100, dontSendNotification);
    applyButton.setTooltip ("Quantize the pattern being edited");
    applyButton.setWantsKeyboardFocus (false);
    applyButton.onClick = [this] { applyQuantize(); };

    setUpToggle (clickButton, palette::liveOn, "Metronome click while playing");
    clickButton.onClick = [this, &click]
    {
        click.enabled = clickButton.getToggleState();
        mlog::info (String ("ui: click ") + (clickButton.getToggleState() ? "on" : "off"));
    };

    setUpSlider (volume, 0, 100, 1, "%", "Click volume");
    volume.onValueChange = [this, &click] { click.volume = (float) (volume.getValue() / 100.0); };
    volume.onDragEnd = [this] { mlog::info ("ui: click volume " + String ((int) volume.getValue()) + "%"); };

    setUpSlider (beats, 1, 16, 1, {}, "Beats per bar, for the click's accent and the count-in");
    beats.onValueChange = [this, &transport] { transport.beatsPerBar = (int) beats.getValue(); };
    beats.onDragEnd = [this] { mlog::info ("ui: beats per bar " + String ((int) beats.getValue())); };

    for (Component* c : std::initializer_list<Component*> { &recordButton, &countInButton, &onGridButton, &keysButton, &clockButton,
                                                            &transpose, &transposeLabel, &tapButton, &strength, &strengthLabel,
                                                            &applyButton, &clickButton, &volume, &volumeLabel, &beats, &beatsLabel })
        addAndMakeVisible (c);

    refresh();
}

void LivePanel::refresh()
{
    const auto& seq = engine.sequencer();
    const bool patternMode = seq.mode.load() == (int) StepSequencer::Mode::pattern;

    recordButton.setToggleState (seq.recording.load(), dontSendNotification);
    recordButton.setEnabled (patternMode);
    applyButton.setEnabled (patternMode);
    strength.setEnabled (patternMode);
    onGridButton.setToggleState (seq.quantizeRecording.load(), dontSendNotification);
    countInButton.setToggleState (engine.transport().countIn.load(), dontSendNotification);
    keysButton.setToggleState (seq.keysEnabled.load(), dontSendNotification);
    clockButton.setToggleState (seq.sendMidiClock.load(), dontSendNotification);
    transpose.setValue (seq.keysTranspose.load(), dontSendNotification);
    clickButton.setToggleState (engine.metronome().enabled.load(), dontSendNotification);
    volume.setValue (engine.metronome().volume.load() * 100.0, dontSendNotification);
    beats.setValue (engine.transport().beatsPerBar.load(), dontSendNotification);

    if (! patternMode && seq.recording.load())
        engine.sequencer().recording = false; // recording writes patterns only
}

void LivePanel::tap()
{
    const auto bpm = tapTempo.tap (Time::getMillisecondCounterHiRes());
    if (! bpm)
    {
        mlog::info ("ui: tap " + String (tapTempo.tapsSoFar()));
        return;
    }

    const double rounded = std::round (*bpm);
    engine.sequencer().bpm = rounded;
    mlog::info ("ui: tap tempo " + String (rounded) + " BPM");
    if (onTempoTapped != nullptr)
        onTempoTapped();
}

void LivePanel::applyQuantize()
{
    const int index = engine.sequencer().patternPlayer().requestedPattern.load();
    const int amount = (int) strength.getValue();
    pattern::quantize (engine.patternProject().patterns[(size_t) index], amount);
    mlog::info ("ui: quantize " + pattern::patternName (index) + " " + String (amount) + "%");
    engine.patternsChanged();
    engine.sendChangeMessage();
}

void LivePanel::resized()
{
    auto area = getLocalBounds();
    const int rowHeight = area.getHeight() / 2;

    auto row1 = area.removeFromTop (rowHeight).reduced (0, 2);
    recordButton.setBounds (row1.removeFromLeft (70));
    row1.removeFromLeft (4);
    countInButton.setBounds (row1.removeFromLeft (76));
    row1.removeFromLeft (4);
    onGridButton.setBounds (row1.removeFromLeft (86));
    row1.removeFromLeft (16);
    keysButton.setBounds (row1.removeFromLeft (50));
    row1.removeFromLeft (6);
    transposeLabel.setBounds (row1.removeFromLeft (66));
    transpose.setBounds (row1.removeFromLeft (170));
    tapButton.setBounds (row1.removeFromRight (90));
    row1.removeFromRight (6);
    clockButton.setBounds (row1.removeFromRight (54));

    auto row2 = area.reduced (0, 2);
    strengthLabel.setBounds (row2.removeFromLeft (62));
    strength.setBounds (row2.removeFromLeft (170));
    row2.removeFromLeft (4);
    applyButton.setBounds (row2.removeFromLeft (60));
    row2.removeFromLeft (16);
    clickButton.setBounds (row2.removeFromLeft (56));
    row2.removeFromLeft (6);
    volumeLabel.setBounds (row2.removeFromLeft (54));
    volume.setBounds (row2.removeFromLeft (150));
    row2.removeFromLeft (6);
    beatsLabel.setBounds (row2.removeFromLeft (44));
    beats.setBounds (row2);
}
