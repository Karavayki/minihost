#pragma once

#include "HostEngine.h"
#include "ComputerKeyboard.h"
#include "TapTempo.h"
#include <functional>

// The live controls, in two rows under the sequencer switch:
//   Record, Count-in, Rec on grid | Keys, Transpose | Tap tempo
//   Quantize strength and Apply   | Click, Volume, Beats
// Recording and quantizing work on the Pattern sequencer.
class LivePanel final : public juce::Component
{
public:
    LivePanel (HostEngine&, ComputerKeyboard&);

    void resized() override;
    void refresh(); // from the engine's state, after a session load or a mode change

    static constexpr int preferredHeight = 52;

    // Called after tap tempo has set the tempo, so the window can show it
    std::function<void()> onTempoTapped;

    // For the GUI tests
    juce::Button& getRecordButton()      { return recordButton; }
    juce::Button& getCountInButton()     { return countInButton; }
    juce::Button& getOnGridButton()      { return onGridButton; }
    juce::Button& getKeysButton()        { return keysButton; }
    juce::Button& getClockButton()       { return clockButton; }
    juce::Button& getTapButton()         { return tapButton; }
    juce::Button& getApplyButton()       { return applyButton; }
    juce::Button& getClickButton()       { return clickButton; }
    juce::Slider& getTransposeSlider()   { return transpose; }
    juce::Slider& getStrengthSlider()    { return strength; }
    juce::Slider& getVolumeSlider()      { return volume; }
    juce::Slider& getBeatsSlider()       { return beats; }

private:
    void tap();
    void applyQuantize();

    HostEngine& engine;
    ComputerKeyboard& keyboard;
    TapTempo tapTempo;

    juce::TextButton recordButton { "Record" }, countInButton { "Count-in" }, onGridButton { "Rec on grid" },
                     keysButton { "Keys" }, clockButton { "Clock" }, tapButton { "Tap tempo" }, applyButton { "Apply" }, clickButton { "Click" };
    juce::Slider transpose, strength, volume, beats;
    juce::Label transposeLabel { {}, "Transpose" }, strengthLabel { {}, "Quantize" },
                volumeLabel { {}, "Volume" }, beatsLabel { {}, "Beats" };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (LivePanel)
};
