#pragma once

#include "Notes.h"
#include <juce_gui_basics/juce_gui_basics.h>
#include <functional>

// A knob or slider for a note. Values are MIDI note numbers within `range`. In a scale
// other than Chromatic, turning it or typing a note lands only on notes in the scale.
class NoteKnob final : public juce::Slider
{
public:
    explicit NoteKnob (notes::Range noteRange = notes::simpleRange) : range (noteRange) {}

    std::function<notes::Scale()> getScale = [] { return notes::Scale::chromatic; };
    const notes::Range range;

    // Mouse drags, the scroll wheel and typed values all go through this.
    // Public so the GUI tests can take the same path.
    double snapValue (double attempted, DragMode) override
    {
        const int target = juce::roundToInt (attempted);
        return notes::snap (target, getScale(), target > juce::roundToInt (getValue()) ? 1 : -1, range);
    }
};
