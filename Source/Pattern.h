#pragma once

#include <juce_core/juce_core.h>
#include <array>
#include <vector>

// Data for the Pattern sequencer.
// Plain values only: the audio thread plays a copy (see PatternPlayer), and the
// GUI edits the original.
namespace pattern
{
    constexpr int maxSteps = 64;
    constexpr int stepsPerPage = 16;
    constexpr int numBanks = 6;
    constexpr int patternsPerBank = 16;
    constexpr int numPatterns = numBanks * patternsPerBank;
    constexpr int maxChainLength = 64;
    constexpr int maxNudge = 23;            // micro-timing in 1/24ths of a step
    constexpr double infinite = -1.0;       // a note or retrig length that lasts until the next note

    //==============================================================================
    // Trig conditions decide whether a trig plays.
    enum class Condition { none, fill, notFill, pre, notPre, first, notFirst, percent, ratio };

    struct TrigCondition
    {
        Condition type = Condition::none;
        int percent = 50;  // for Condition::percent, 1..99
        int a = 1, b = 2;  // for Condition::ratio: plays on pass a of every b, 1 <= a <= b <= 8

        bool operator== (const TrigCondition& o) const { return type == o.type && percent == o.percent && a == o.a && b == o.b; }
    };

    // What a condition is judged against
    struct ConditionContext
    {
        int pass = 1;                     // how many times the pattern has played, counting this time
        bool fill = false;                // Fill mode is on
        bool previousResult = false;      // result of the last condition on this track (PRE ignores PRE)
        float random = 0.0f;              // 0..1, a fresh random number for this trig
    };

    bool evaluate (const TrigCondition&, const ConditionContext&);
    bool updatesPrevious (Condition); // false for PRE and not-PRE, which are not counted as "the previous condition"
    juce::String describe (const TrigCondition&);

    //==============================================================================
    // Retrig rates: 1/16 is one note per step, 1/32 two, 1/12 is triplets
    constexpr int retrigRates[] = { 1, 2, 3, 4, 5, 6, 8, 10, 12, 16, 20, 24, 32, 40, 48, 64, 80 };
    constexpr int numRetrigRates = (int) std::size (retrigRates);
    inline double retrigInterval (int rateIndex) { return 16.0 / retrigRates[juce::jlimit (0, numRetrigRates - 1, rateIndex)]; } // in steps

    struct Retrig
    {
        bool on = false;
        int rateIndex = 9;    // 1/16
        double length = 1.0;  // in steps, or infinite
        int fade = 0;         // -128 fades out completely over the length, 127 fades in completely

        bool operator== (const Retrig& o) const { return on == o.on && rateIndex == o.rateIndex && juce::exactlyEqual (length, o.length) && fade == o.fade; }
    };

    // Velocity of a retrig `position` (0..1) of the way through its length
    float retrigVelocity (int velocity, int fade, double position);

    //==============================================================================
    struct Trig
    {
        bool on = false;
        int note = 60;          // MIDI note; played clamped to C0..C7 and moved into the scale
        int velocity = 100;     // 1..127
        double length = 1.0;    // in steps, 0.125..128, or infinite
        int nudge = 0;          // -23..23 in 1/24ths of a step
        TrigCondition condition {};
        Retrig retrig {};

        bool operator== (const Trig& o) const
        {
            return on == o.on && note == o.note && velocity == o.velocity && juce::exactlyEqual (length, o.length)
                && nudge == o.nudge && condition == o.condition && retrig == o.retrig;
        }
    };

    // Playback speeds relative to the tempo
    constexpr double speeds[] = { 0.125, 0.25, 0.5, 0.75, 1.0, 1.5, 2.0 };
    constexpr int numSpeeds = (int) std::size (speeds);
    constexpr int normalSpeed = 4;
    juce::String speedName (int speedIndex);

    // Note and retrig lengths offered in the GUI, in steps
    const std::vector<double>& lengthChoices();
    juce::String lengthName (double steps);

    // Tempos have one decimal place: "120", "120.5", or "Same" for 0
    // (a pattern that keeps the current tempo)
    juce::String tempoName (double bpm);

    struct Pattern
    {
        std::array<Trig, maxSteps> trigs;
        int length = 16;            // steps, 1..64
        int speedIndex = normalSpeed;
        int changeLength = 0;       // steps before a queued pattern takes over; 0 means the pattern length
        double bpm = 0.0;           // 0 means keep the current tempo
        int swing = 50;             // 50..80 %
        int chance = 100;           // 0..100 %, for trigs without a condition

        bool isEmpty() const;
        int changeSteps() const { return changeLength > 0 ? changeLength : length; }

        // Sets the length. Steps that become audible for the first time copy the
        // existing pages.
        void setLength (int newLength);

        bool operator== (const Pattern& o) const;
    };

    struct Project
    {
        std::array<Pattern, numPatterns> patterns;
        std::vector<int> chain;     // pattern indices played in turn, looping; empty means no chain

        std::unique_ptr<juce::XmlElement> toXml() const;
        void fromXml (const juce::XmlElement&);
    };

    juce::String patternName (int index); // "A01" .. "F16"

    //==============================================================================
    // Live recording and quantizing

    // Where a note played `stepsIntoPattern` steps after the pattern started lands: the
    // nearest step, and how far off it was in 1/24ths of a step (0 when quantizing).
    // A note just before the end lands on step 1 of the next pass, played early.
    struct Placement
    {
        int step, nudge;
        bool operator== (const Placement& o) const { return step == o.step && nudge == o.nudge; }
    };
    Placement placeNote (double stepsIntoPattern, int patternLength, bool quantize);

    // The note length offered in the inspector that is closest to `steps`
    double nearestLength (double steps);

    // Pulls every trig's nudge toward the grid by `strengthPercent` (100 = exactly on it)
    void quantize (Pattern&, int strengthPercent);

    // What changed between two versions of a pattern, as "before -> after" phrases for
    // the log, for example "swing 50% -> 66%" or "step 13: note G3 -> C4, velocity 100 -> 55"
    juce::StringArray describeChanges (const Pattern& before, const Pattern& after);
    juce::String describeChain (const std::vector<int>& chain); // "A01 A04 A01", or "empty"
}
