#pragma once

#include <juce_graphics/juce_graphics.h>

// The window's colours. Colour is used only where it carries meaning.
namespace palette
{
    inline const juce::Colour background { 0xff23272e };
    inline const juce::Colour stepOn     { 0xffe0893a }; // a step that plays: a Simple step that is on, or a trig
    inline const juce::Colour stepOff    { 0xff3a3f47 };
    inline const juce::Colour outside    { 0xff2b2f36 }; // past the sequence's length
    inline const juce::Colour hasData    { 0xff55606e }; // a pattern with trigs
    inline const juce::Colour playhead   { 0xff6fd3ff }; // the step playing now
    inline const juce::Colour playing    { 0xff3aa35c }; // Play is on
    inline const juce::Colour toggleOn   { 0xff4a6fa5 }; // a switch that is on
    inline const juce::Colour slide      { 0xffa77fd6 }; // a step that slides into the next
    inline const juce::Colour attention  { 0xffffc857 }; // a note or plugin behaves differently than set
    inline const juce::Colour quietText  { 0xffb8bec6 };
    inline const juce::Colour audioDown  { 0xffff6b4a }; // audio isn't running
    inline const juce::Colour recording  { 0xffd23c3c };
    inline const juce::Colour liveOn     { 0xff3c8cd2 };
}
