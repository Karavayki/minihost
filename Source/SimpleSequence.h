#pragma once

#include "Notes.h"
#include <juce_core/juce_core.h>
#include <array>
#include <memory>
#include <optional>

// Data for the Simple sequencer: up to 16 steps in two rows of 8, played in one of
// five directions, each step a quarter, eighth or sixteenth note long.
// Plain values only: the audio thread plays a copy (see SimplePlayer), and the GUI
// edits the original.
namespace simple
{
    constexpr int maxSteps = 16;
    constexpr int stepsPerRow = 8;
    constexpr double shortestGate = 0.05, longestGate = 1.0; // gate lengths, as parts of a step

    enum class Direction { forward, reverse, pingPong, alternate, random };
    constexpr int numDirections = 5;
    juce::String directionName (Direction); // "Forward", "Reverse", "Ping-pong", "Alternate", "Random"

    enum class Resolution { quarter, eighth, sixteenth };
    constexpr int numResolutions = 3;
    int stepsPerBeat (Resolution);           // 1, 2 or 4
    juce::String resolutionName (Resolution); // "1/4", "1/8" or "1/16"

    struct Step
    {
        int note = 60;           // as entered; Sequence::playedNote() applies the range and the scale
        int velocity = 100;      // 1..127
        double gateLength = 0.5; // how much of the step the note is held for, shortestGate..longestGate
        bool on = true;          // off: a rest, the step keeps its time and plays nothing
        bool active = true;      // off: the step is skipped, as if it weren't there
        bool slide = false;      // the note is held into the next note played, and a next note
                                 // at the same pitch doesn't start again

        bool operator== (const Step&) const = default;
    };

    struct Sequence
    {
        std::array<Step, maxSteps> steps {};
        int length = maxSteps;   // steps played, 1..16
        Direction direction = Direction::forward;
        Resolution resolution = Resolution::sixteenth;

        // Something to hear the first time Play is pressed: eight steps, of which 1, 3, 5, 7
        // and 8 play and the others rest
        static Sequence starter();

        // The note a step plays: its stored note, clamped to C0..C5 and moved into the scale
        int playedNote (int step, notes::Scale) const;

        // Every gate on, every step active, no slides. Notes, velocities and gate lengths stay.
        void reset();

        std::unique_ptr<juce::XmlElement> toXml() const;

        bool operator== (const Sequence&) const = default;
    };

    // Reads the sequence from a saved session: its <SimpleSequence>, or, in a session
    // saved by an older MiniHost, the eight <Steps> and the one gate length they shared.
    // Values out of range are brought into range. Empty if the session has neither.
    std::optional<Sequence> readSession (const juce::XmlElement& session);

    //==============================================================================
    // Which step plays next. The step order depends only on the sequence, where the
    // playhead is now and, for Random, a number from 0 to 1.
    struct Playhead
    {
        int step = -1;          // the step played last, or -1 before the first
        bool backwards = false; // Ping-pong only: on its way back to the first step

        bool operator== (const Playhead&) const = default;
    };

    // The step after `from`, skipping inactive steps:
    //  - Forward and Reverse wrap around at the ends;
    //  - Ping-pong turns at the ends, playing each end once;
    //  - Alternate plays the first half and the second half of the length in turn,
    //    1 9 2 10 ... 8 16 when all 16 steps play;
    //  - Random picks any active step, `random` choosing which.
    // A playhead past the length starts again from the beginning. With no step
    // active the result is step -1, and nothing plays.
    Playhead next (const Sequence&, Playhead from, float random);
}
