#pragma once

#include <juce_audio_basics/juce_audio_basics.h>

// Note names, the sequencers' note ranges, and their three scales.
//
// Names use the convention where middle C (MIDI 60) is C3, so the range
// C0..C5 is MIDI 24..84.
namespace notes
{
    struct Range
    {
        int lowest, highest;
    };

    constexpr Range simpleRange { .lowest = 24, .highest = 84 };   // C0..C5, the Simple sequencer
    constexpr Range patternRange { .lowest = 24, .highest = 108 }; // C0..C7, the Pattern sequencer

    constexpr int lowest = simpleRange.lowest;
    constexpr int highest = simpleRange.highest;

    // C major and A minor use the same seven notes: the white keys. C minor is the
    // natural minor: C D Eb F G Ab Bb. The values are saved in sessions.
    enum class Scale { chromatic = 0, whiteKeys = 1, cMinor = 2 };
    constexpr int numScales = 3;

    inline Scale scaleFromInt (int value)
    {
        return juce::isPositiveAndBelow (value, numScales) ? static_cast<Scale> (value) : Scale::chromatic;
    }

    inline juce::String scaleName (Scale s)
    {
        switch (s)
        {
            case Scale::whiteKeys: return "C major / A minor";
            case Scale::cMinor:    return "C minor";
            case Scale::chromatic: break;
        }
        return "Chromatic";
    }

    inline juce::String toName (int midiNote)
    {
        return juce::MidiMessage::getMidiNoteName (juce::jlimit (0, 127, midiNote), true, true, 3);
    }

    // Accepts "60", "C3", "c#3", "Bb2", "F#-1" or "A 4". Returns -1 for anything else.
    inline int fromName (const juce::String& text)
    {
        const auto t = text.trim().removeCharacters (" ");
        if (t.isEmpty())
            return -1;

        if (t.containsOnly ("0123456789"))
        {
            const int value = t.getIntValue();
            return juce::isPositiveAndBelow (value, 128) ? value : -1;
        }

        const auto letter = juce::CharacterFunctions::toUpperCase (t[0]);
        if (letter < 'A' || letter > 'G')
            return -1;

        static constexpr int semitoneOf[] = { 9, 11, 0, 2, 4, 5, 7 }; // A B C D E F G
        int note = semitoneOf[letter - 'A'];
        int pos = 1;
        for (; pos < t.length() && (t[pos] == '#' || t[pos] == 'b'); ++pos)
            note += t[pos] == '#' ? 1 : -1;

        const auto octave = t.substring (pos);
        if (octave.isEmpty() || ! octave.containsOnly ("-0123456789") || octave.lastIndexOfChar ('-') > 0)
            return -1;

        const int midi = (octave.getIntValue() + 2) * 12 + note;
        return juce::isPositiveAndBelow (midi, 128) ? midi : -1;
    }

    inline bool inScale (int note, Scale s)
    {
        //                                     C      C#     D      D#     E      F      F#     G      G#     A      A#     B
        static constexpr bool whiteKey[12] = { true,  false, true,  false, true,  true,  false, true,  false, true,  false, true };
        static constexpr bool inCMinor[12] = { true,  false, true,  true,  false, true,  false, true,  true,  false, true,  false };

        const int pitchClass = ((note % 12) + 12) % 12;
        switch (s)
        {
            case Scale::whiteKeys: return whiteKey[pitchClass];
            case Scale::cMinor:    return inCMinor[pitchClass];
            case Scale::chromatic: break;
        }
        return true;
    }

    // Clamps a note to the range, then moves it into the scale if needed: up one
    // semitone if direction > 0, otherwise down one. In each scale, every note outside
    // it sits between two notes in it, and both ends of each range are C, so the
    // result is always in range and in the scale.
    inline int snap (int note, Scale s, int direction = 0, Range range = simpleRange)
    {
        note = juce::jlimit (range.lowest, range.highest, note);
        if (inScale (note, s))
            return note;
        return direction > 0 ? note + 1 : note - 1;
    }

    // Why a step plays another note than the one entered, for tooltips:
    // "C#3 isn't in C minor, so this step plays C3"
    inline juce::String describeSnap (int entered, int played, Scale s)
    {
        return toName (entered) + " isn't in " + scaleName (s) + ", so this step plays " + toName (played);
    }

    // The line under the scale switch about steps that play another note than the one
    // entered, or empty: "Steps 2 and 5 play the nearest note below in C minor. ..."
    inline juce::String describeSnappedSteps (const juce::StringArray& stepNumbers, Scale s)
    {
        if (stepNumbers.isEmpty())
            return {};

        const bool one = stepNumbers.size() == 1;
        auto list = stepNumbers.joinIntoString (", ");
        if (! one)
            list = list.upToLastOccurrenceOf (", ", false, false) + " and " + stepNumbers[stepNumbers.size() - 1];
        return (one ? "Step " : "Steps ") + list + (one ? " plays" : " play") + " the nearest note below in "
             + scaleName (s) + ". Chromatic plays the notes as entered.";
    }
}
