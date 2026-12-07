#pragma once

#include "Tempo.h"
#include <juce_gui_basics/juce_gui_basics.h>
#include "Pattern.h"

// A tempo control. Tempos have one decimal place: type 120.5 into the box, while
// the - and + buttons and the scroll wheel step by whole BPM.
//
// With allowSame, 0 means "Same": a pattern that keeps the current tempo. + from Same
// starts at the current tempo, and - below 20 BPM goes back to Same.
class TempoSlider final : public juce::Slider
{
public:
    explicit TempoSlider (bool withSame = false) : allowSame (withSame)
    {
        setSliderStyle (IncDecButtons);
        // No interval: the slider would snap to start + n * 0.1, which isn't exact in binary
        // (92.60000000000001). toTenths() rounds instead, so values are exactly what's shown.
        setRange (allowSame ? 0.0 : lowest, highest, 0.0);
        textFromValueFunction = [] (double v) { return pattern::tempoName (v); };
        valueFromTextFunction = [] (const juce::String& typed)
        {
            return typed.trim().equalsIgnoreCase ("same") ? 0.0 : typed.getDoubleValue();
        };
        updateText(); // the box was filled in before the text format above was set
    }

    static constexpr double lowest = tempo::slowest, highest = tempo::fastest;

    std::function<double()> currentTempo = [] { return 120.0; }; // where + starts from Same

    // What the - and + buttons do. Public so the GUI tests take the same path as a click.
    // Sends drag start and end like a click on a normal slider, so onDragEnd can log it.
    void step (int direction)
    {
        const double value = getValue();
        double next = toTenths (juce::jlimit (lowest, highest, value + direction));
        if (allowSame && value < lowest)
            next = direction > 0 ? juce::jlimit (lowest, highest, std::round (currentTempo())) : 0.0;
        else if (allowSame && direction < 0 && value - 1.0 < lowest)
            next = 0.0;

        const ScopedDragNotification drag (*this);
        setValue (next, juce::sendNotificationSync);
    }

    // Typed values: one decimal place, within 20..300; with allowSame, "Same" or anything below 10 is Same
    double snapValue (double attempted, DragMode) override
    {
        if (allowSame && attempted < 10.0)
            return 0.0;
        return toTenths (juce::jlimit (lowest, highest, attempted));
    }

    static double toTenths (double bpm) { return std::round (bpm * 10.0) / 10.0; }

    void mouseWheelMove (const juce::MouseEvent&, const juce::MouseWheelDetails& wheel) override
    {
        if (! juce::exactlyEqual (wheel.deltaY, 0.0f))
            step (wheel.deltaY > 0.0f ? 1 : -1);
    }

    // The slider makes new buttons whenever its style or look changes; they step by whole BPM
    void lookAndFeelChanged() override
    {
        Slider::lookAndFeelChanged();
        for (auto* child : getChildren())
            if (auto* button = dynamic_cast<juce::Button*> (child))
            {
                const int direction = button->getButtonText() == "-" ? -1 : 1;
                button->onClick = [this, direction] { step (direction); };
            }
    }

private:
    const bool allowSame;
};
