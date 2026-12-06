#pragma once

#include "HostEngine.h"
#include "TempoSlider.h"

// Note entry for the Pattern sequencer's step inspector. Values are MIDI note numbers;
// in white-key mode, turning it or typing a note lands on white keys only.
class PatternNoteSlider final : public juce::Slider
{
public:
    std::function<notes::Scale()> getScale = [] { return notes::Scale::chromatic; };

    double snapValue (double attempted, DragMode) override
    {
        const int target = juce::roundToInt (attempted);
        return notes::snap (target, getScale(), target > juce::roundToInt (getValue()) ? 1 : -1, notes::patternRange);
    }
};

// The Pattern sequencer's screen: pattern and chain selection, pattern settings,
// the 16-step grid for the page shown, the inspector for the selected step, and the
// edit row (copy, paste, clear, temp save, reload). Edits go to
// HostEngine::patternProject() and are published to the audio thread.
class PatternView final : public juce::Component,
                          private juce::Timer
{
public:
    explicit PatternView (HostEngine&);
    ~PatternView() override;

    void resized() override;
    void paint (juce::Graphics&) override;

    // Re-reads the project, after a session load for example
    void refresh();

    // A line about steps that play a different note because of the white-key scale, or empty
    juce::String getScaleNotice() const;

    // The edit row's commands, also on Ctrl+C, Ctrl+V and Delete. Copy and Clear act on
    // what the scope buttons show: the selected steps, the page or the pattern.
    void copySelection();
    void pasteClip();
    void clearSelection();
    void tempSave();
    void reload();
    pattern::Selection getSelection() const;

    // Shift-click on a step: adds it to the selected steps, or takes it out. Public so the
    // GUI tests take the same path; their clicks carry no modifier keys.
    void toggleStepInSelection (int indexOnPage);

    //==============================================================================
    // For the GUI tests
    int getEditedPattern() const                     { return engine.sequencer().patternPlayer().requestedPattern.load(); }
    int getSelectedStep() const                      { return selectedStep; }
    int getShownPage() const                         { return page; }
    juce::Button& getStepButton (int i);
    juce::Button& getPatternButton (int i)           { return *patternButtons[i]; }
    juce::Button& getBankButton (int i)              { return *bankButtons[i]; }
    juce::Button& getPageButton (int i)              { return *pageButtons[i]; }
    juce::Button& getChainBuildButton()              { return chainBuild; }
    juce::Button& getChainClearButton()              { return chainClear; }
    juce::Button& getFillLatch()                     { return fillLatch; }
    juce::Button& getRetrigButton()                  { return retrigOn; }
    PatternNoteSlider& getNoteSlider()               { return noteSlider; }
    juce::Slider& getVelocitySlider()                { return velocitySlider; }
    juce::Slider& getNudgeSlider()                   { return nudgeSlider; }
    juce::Slider& getLengthSlider()                  { return patternLength; }
    juce::Slider& getSwingSlider()                   { return swingSlider; }
    juce::Slider& getChanceSlider()                  { return chanceSlider; }
    juce::Slider& getConditionValue()                { return conditionValue; }
    TempoSlider& getTempoSlider()                    { return tempoSlider; }
    juce::Button& getScopeButton (pattern::Scope);
    juce::Button& getCopyButton()                    { return copyButton; }
    juce::Button& getPasteButton()                   { return pasteButton; }
    juce::Button& getClearButton()                   { return clearButton; }
    juce::Button& getTempSaveButton()                { return saveButton; }
    juce::Button& getReloadButton()                  { return reloadButton; }
    juce::ComboBox& getProgramChangeBox()            { return programChangeBox; }
    juce::String getClipText() const                 { return clipLabel.getText(); }
    pattern::Scope getScope() const                  { return scope; }
    juce::Slider& getConditionB()                    { return conditionB; }
    juce::ComboBox& getConditionBox()                { return conditionBox; }
    juce::ComboBox& getSpeedBox()                    { return speedBox; }
    juce::ComboBox& getTrigLengthBox()               { return trigLength; }
    juce::ComboBox& getRetrigRateBox()               { return retrigRate; }
    juce::String getStepText (int i) const;
    juce::String getChainText() const                { return chainLabel.getText(); }
    juce::String getStatusText() const               { return statusLabel.getText(); }
    int getPlayheadStep() const                      { return shownPlayStep; }

private:
    class StepButton;

    pattern::Pattern& edited();
    const pattern::Pattern& edited() const;
    size_t editedIndex() const;
    pattern::Trig& selectedTrig() { return edited().trigs[(size_t) selectedStep]; }
    void changed();               // publish and refresh after an edit
    void clickStep (int indexOnPage);
    void updateFill();

    void setUpPatternBar();
    void setUpPatternSettings();
    void setUpGrid();
    void setUpInspector();
    void setUpEditRow();
    void setScope (pattern::Scope);
    void runCommand (const std::function<juce::String()>&); // a paste, clear or reload: logs it and publishes
    void refreshEditRow();
    void addSlider (juce::Slider&, juce::Slider::SliderStyle, double lowest, double highest, int textBoxWidth = 44);
    void addBox (juce::ComboBox&, const juce::StringArray& items, const juce::String& tooltip);

    // Applies an edit made in a control, unless the control is only being filled in from the data
    void edit (const std::function<void()>& change);

    // Edits are logged as "before -> after" once they settle, so a slider drag is one entry
    void flushEditLog();
    void rememberLoggedState();
    void choosePattern (int index);
    void refreshSteps();
    void refreshInspector();
    void refreshPatternControls();
    void refreshPatternButtons();
    void refreshChain();
    void refreshStatus();
    bool isPlayingPatterns() const;
    void timerCallback() override;

    HostEngine& engine;
    int bank = 0, page = 0, selectedStep = 0;
    std::vector<int> selectedSteps { 0 };            // includes selectedStep; more with Shift-click
    pattern::Scope scope = pattern::Scope::steps;    // what Copy and Clear act on
    int shownPlayStep = -1, shownPlayingPattern = -1, shownRequested = -1, shownPass = 0;
    bool updating = false; // true while controls are set from the data, so their callbacks don't write back

    pattern::Pattern loggedPattern;  // the edited pattern as last logged
    int loggedIndex = 0;
    std::vector<int> loggedChain;
    juce::uint32 lastEditTime = 0;
    bool editPending = false, loggedFill = false;

    juce::Label patternLabel { {}, "Pattern" }, chainTitle { {}, "Chain" }, chainLabel, statusLabel;
    juce::OwnedArray<juce::TextButton> bankButtons, patternButtons, pageButtons;
    juce::TextButton chainBuild { "Build" }, chainClear { "Clear" }, fillButton { "Fill" }, fillLatch { "Latch" };

    juce::Label lengthLabel { {}, "Steps" }, speedLabel { {}, "Speed" }, changeLabel { {}, "Change" },
                swingLabel { {}, "Swing" }, chanceLabel { {}, "Chance" }, tempoLabel { {}, "Tempo" };
    juce::Slider patternLength, changeSlider, swingSlider, chanceSlider;
    TempoSlider tempoSlider { true };
    juce::ComboBox speedBox, programChangeBox;

    juce::OwnedArray<StepButton> stepButtons;

    juce::Label stepLabel, noteLabel { {}, "Note" }, velocityLabel { {}, "Vel" }, trigLengthLabel { {}, "Length" },
                nudgeLabel { {}, "Nudge" }, conditionLabel { {}, "Condition" }, retrigLabel { {}, "Retrig" },
                fadeLabel { {}, "Fade" };
    PatternNoteSlider noteSlider;
    juce::Slider velocitySlider, nudgeSlider, conditionValue, conditionB, fadeSlider;
    juce::ComboBox trigLength, conditionBox, retrigRate, retrigLength;
    juce::ToggleButton retrigOn { "On" };

    juce::Label editLabel { {}, "Edit" }, clipLabel;
    juce::TextButton scopeSteps, scopePage, scopePattern, copyButton { "Copy" }, pasteButton { "Paste" },
                     clearButton { "Clear" }, saveButton { "Temp save" }, reloadButton { "Reload" };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (PatternView)
};
