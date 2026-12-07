#pragma once

#include "HostEngine.h"
#include "NoteKnob.h"
#include <array>
#include <functional>

// The Simple sequencer's screen: what the knobs and the step buttons edit, the length,
// direction, step length and Reset, then two rows of eight steps, each with a button,
// a knob and a line of its other values. Edits go to HostEngine::simpleSequence() and
// are published to the audio thread.
class SimpleView final : public juce::Component,
                         private juce::Timer
{
public:
    static constexpr int preferredHeight = 310;

    enum class KnobMode { note, velocity, gateLength };
    enum class ButtonMode { gate, active, slide, jump };

    explicit SimpleView (HostEngine&);

    void resized() override;
    void paint (juce::Graphics&) override;

    // Re-reads the sequence and the scale, after a session load for example
    void refresh();

    // A line about steps that play another note than the one entered, because of the scale, or empty
    juce::String getScaleNotice() const;

    void setKnobMode (KnobMode);
    void setButtonMode (ButtonMode);

    // Called when a step is chosen with the buttons on Jump while stopped, so Play starts there
    std::function<void()> startPlaying;

    //==============================================================================
    // For the GUI tests
    juce::Button& getStepButton (int step)               { return columns[(size_t) step].button; }
    NoteKnob& getNoteKnob (int step)                     { return columns[(size_t) step].note; }
    juce::Slider& getVelocityKnob (int step)             { return columns[(size_t) step].velocity; }
    juce::Slider& getGateKnob (int step)                 { return columns[(size_t) step].gateLength; }
    juce::String getStepDetails (int step) const         { return columns[(size_t) step].details.getText(); }
    bool isNoteMarked (int step) const                   { return columns[(size_t) step].marked; }
    juce::Button& getKnobModeButton (KnobMode m)         { return knobModeButtons[(size_t) m]; }
    juce::Button& getButtonModeButton (ButtonMode m)     { return buttonModeButtons[(size_t) m]; }
    juce::Slider& getLengthSlider()                      { return lengthSlider; }
    juce::ComboBox& getDirectionBox()                    { return directionBox; }
    juce::ComboBox& getResolutionBox()                   { return resolutionBox; }
    juce::Button& getResetButton()                       { return resetButton; }
    int getShownStep() const                             { return shownStep; }
    juce::Rectangle<int> getPlayheadBounds (int step) const;
    juce::Rectangle<int> getPlayheadRepaintArea() const  { return gridArea; }
    juce::uint64 getPlayheadRepaints() const             { return playheadRepaints; }

private:
    struct StepColumn
    {
        juce::TextButton button;
        NoteKnob note;
        juce::Slider velocity, gateLength;
        juce::Label details;  // the values the knob doesn't show now, and rest, skip and slide
        bool marked = false;  // its stored note isn't in the scale, so it plays another one
    };

    void timerCallback() override;

    void setUpStep (int index);
    void editStep (int step, const std::function<void (simple::Step&)>& change);
    void stepClicked (int step);
    void published();
    void refreshStep (int index);
    juce::String describeOtherValues (int index) const;
    notes::Scale scale() const;

    HostEngine& engine;

    std::array<juce::TextButton, 3> knobModeButtons { juce::TextButton ("Note"), juce::TextButton ("Velocity"),
                                                      juce::TextButton ("Gate") };
    std::array<juce::TextButton, 4> buttonModeButtons { juce::TextButton ("Gate"), juce::TextButton ("Active"),
                                                        juce::TextButton ("Slide"), juce::TextButton ("Jump") };
    juce::Label knobsLabel { {}, "Knobs" }, buttonsLabel { {}, "Buttons" }, lengthLabel { {}, "Length" },
                directionLabel { {}, "Direction" }, resolutionLabel { {}, "Step" };
    juce::Slider lengthSlider;
    juce::ComboBox directionBox, resolutionBox;
    juce::TextButton resetButton { "Reset" };
    std::array<StepColumn, simple::maxSteps> columns;

    KnobMode knobMode = KnobMode::note;
    ButtonMode buttonMode = ButtonMode::gate;
    juce::Rectangle<int> gridArea; // the two rows of steps, with the playhead strips above them
    int shownStep = -1;
    juce::uint64 playheadRepaints = 0;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (SimpleView)
};
