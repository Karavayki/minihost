#pragma once

#include "HostEngine.h"
#include "ToolWindow.h"
#include "PatternView.h"
#include "LivePanel.h"
#include "TempoSlider.h"

// Knob for a step's note. Values are MIDI note numbers from C0 to C5. In
// C major / A minor mode, turning the knob or typing a note lands on white keys only.
class NoteKnob final : public juce::Slider
{
public:
    std::function<notes::Scale()> getScale = [] { return notes::Scale::chromatic; };
    notes::Range range = notes::simpleRange;

    // Mouse drags, the scroll wheel and typed values all go through this.
    // Public so the GUI tests can take the same path.
    double snapValue (double attempted, DragMode) override
    {
        const int target = juce::roundToInt (attempted);
        return notes::snap (target, getScale(), target > juce::roundToInt (getValue()) ? 1 : -1, range);
    }
};

class MainComponent final : public juce::Component,
                            private juce::ChangeListener,
                            private juce::Timer
{
public:
    explicit MainComponent (HostEngine&);
    ~MainComponent() override;

    void paint (juce::Graphics&) override;
    void resized() override;
    bool keyPressed (const juce::KeyPress&) override;
    bool keyStateChanged (bool isKeyDown) override;
    void focusLost (FocusChangeType) override;
    void handleCommandMessage (int) override;

    // The GUI tests drive the real controls through these
    juce::Button& getPlayButton()                   { return playButton; }
    juce::Button& getScanButton()                   { return scanButton; }
    juce::Button& getScaleButton()                  { return scaleButton; }
    juce::Button& getModeButton()                   { return modeButton; }
    PatternView& getPatternView()                   { return patternView; }
    LivePanel& getLivePanel()                       { return livePanel; }
    ComputerKeyboard& getComputerKeyboard()         { return keyboard; }
    juce::Button& getStepButton (int step)          { return steps[(size_t) step].gate; }
    NoteKnob& getNoteKnob (int step)                { return steps[(size_t) step].note; }
    juce::Slider& getVelocityKnob (int step)        { return steps[(size_t) step].velocity; }
    TempoSlider& getBpmSlider()                     { return bpmSlider; }
    juce::Button& getBypassButton (int slot)        { return slots[(size_t) slot].bypass; }
    juce::Button& getEditButton (int slot)          { return slots[(size_t) slot].edit; }
    juce::String getSlotButtonText (int slot) const { return slots[(size_t) slot].plugin.getButtonText(); }
    juce::String getStatusText() const              { return status.getText(); }
    juce::String getScaleNotice() const             { return scaleNotice.getText(); }
    bool isNoteMarked (int step) const              { return steps[(size_t) step].marked; }
    int getShownStep() const                        { return shownStep; }
    juce::Rectangle<int> getPlayheadBounds (int step) const;
    juce::Rectangle<int> getPlayheadRepaintArea() const { return stepArea; }
    juce::uint64 getPlayheadRepaints() const        { return playheadRepaints; }

private:
    struct StepColumn
    {
        juce::TextButton gate;
        NoteKnob note;
        juce::Slider velocity;
        bool marked = false; // its stored note isn't in the scale, so it plays a different one
    };

    struct SlotRow
    {
        juce::Label label;
        juce::TextButton plugin, edit { "Edit" };
        juce::ToggleButton bypass { "Bypass" };
    };

    void changeListenerCallback (juce::ChangeBroadcaster*) override;
    void timerCallback() override;

    void refreshPattern();
    void refreshNote (int i);
    juce::String chooseStatusText() const;
    void refreshScaleNotice();
    void refreshSlots();
    void refreshStatus();
    void setPlaying (bool);
    void setScale (notes::Scale);
    void setMode (StepSequencer::Mode);
    bool patternMode() const;
    void showSlotMenu (int slot);
    void showPluginList();
    void showAudioSettings();

    HostEngine& engine;
    juce::TooltipWindow tooltips { this, 400 };

    juce::TextButton playButton { "Play" }, scanButton { "Scan plugins" }, pluginListButton { "Plugin list..." },
                     audioButton { "Audio setup..." }, scaleButton, modeButton;
    TempoSlider bpmSlider;
    juce::Slider gateSlider;
    juce::Label bpmLabel { {}, "BPM" }, gateLabel { {}, "Gate" }, scaleLabel { {}, "Notes" },
                scaleNotice, status, audioStatus;

    std::array<StepColumn, StepSequencer::numSteps> steps;
    std::array<SlotRow, HostEngine::numSlots> slots;
    PatternView patternView;
    ComputerKeyboard keyboard;
    LivePanel livePanel;
    std::unique_ptr<ToolWindow> pluginListWindow, audioSettingsWindow;

    juce::Rectangle<int> stepArea; // the step columns plus the playhead strip above them
    int shownStep = -1;
    juce::uint64 playheadRepaints = 0;
    int timerTicks = 0;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (MainComponent)
};
