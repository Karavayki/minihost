#pragma once

#include "HostEngine.h"
#include "ToolWindow.h"
#include "PatternView.h"
#include "SimpleView.h"
#include "LivePanel.h"
#include "TempoSlider.h"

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
    juce::ComboBox& getScaleBox()                   { return scaleBox; }
    juce::Button& getModeButton()                   { return modeButton; }
    SimpleView& getSimpleView()                     { return simpleView; }
    PatternView& getPatternView()                   { return patternView; }
    LivePanel& getLivePanel()                       { return livePanel; }
    ComputerKeyboard& getComputerKeyboard()         { return keyboard; }
    TempoSlider& getBpmSlider()                     { return bpmSlider; }
    juce::Button& getBypassButton (int slot)        { return slots[(size_t) slot].bypass; }
    juce::Button& getEditButton (int slot)          { return slots[(size_t) slot].edit; }
    juce::String getSlotButtonText (int slot) const { return slots[(size_t) slot].plugin.getButtonText(); }
    juce::String getStatusText() const              { return status.getText(); }
    juce::String getScaleNotice() const             { return scaleNotice.getText(); }

private:
    struct SlotRow
    {
        juce::Label label;
        juce::TextButton plugin, edit { "Edit" };
        juce::ToggleButton bypass { "Bypass" };
    };

    void changeListenerCallback (juce::ChangeBroadcaster*) override;
    void timerCallback() override;

    void refreshSequencer();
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
                     audioButton { "Audio setup..." }, modeButton;
    juce::ComboBox scaleBox;
    TempoSlider bpmSlider;
    juce::Label bpmLabel { {}, "BPM" }, scaleLabel { {}, "Notes" }, scaleNotice, status, audioStatus;

    std::array<SlotRow, HostEngine::numSlots> slots;
    SimpleView simpleView;
    PatternView patternView;
    ComputerKeyboard keyboard;
    LivePanel livePanel;
    std::unique_ptr<ToolWindow> pluginListWindow, audioSettingsWindow;

    juce::Rectangle<int> sequencerArea; // where the Simple or the Pattern sequencer's screen goes
    int timerTicks = 0;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (MainComponent)
};
