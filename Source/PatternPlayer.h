#pragma once

#include "NotePlayer.h"
#include "Pattern.h"
#include "SnapshotSlot.h"
#include "Notes.h"
#include "Tempo.h"
#include <juce_core/juce_core.h>

// Plays the Pattern sequencer: one track of up to 64 steps, with per-trig note,
// velocity, length, micro-timing, retrigs and conditions, track swing and chance,
// Fill mode, queued pattern changes and chains.
//
// The GUI edits a pattern::Project and publishes a copy with setProject(); the audio
// thread plays from the newest copy. Event times are computed from sample counts
// rather than accumulated per block, so timing is the same for any buffer size.
class PatternPlayer final : public NotePlayer
{
public:
    // tempo and scale are the sequencer node's. A pattern with its own tempo sets it when
    // the pattern starts; like any tempo change, it applies from the next block, so the
    // MIDI clock and the play head change with it.
    PatternPlayer (std::atomic<double>& tempo, const std::atomic<int>& scale, std::atomic<juce::uint64>& notesSent);

    //==============================================================================
    // Message thread
    void setProject (const pattern::Project&);
    void collectGarbage() { project.collect(); }

    // The pattern to play: when stopped it's where Play starts; while playing it
    // takes over at the current pattern's change point
    std::atomic<int> requestedPattern { 0 };
    std::atomic<bool> fill { false };

    // Message thread: the tempo of the pattern Play would start, or 0 when that pattern keeps the
    // current tempo. Setting it before Play puts the pattern's tempo in the first block.
    double startingTempo() const;

    // State for the GUI, written by the audio thread
    std::atomic<int> playingPattern { 0 };
    std::atomic<int> currentStep { -1 };
    std::atomic<int> currentPass { 0 };
    std::atomic<int> chainPosition { -1 }; // index into the chain, or -1 when no chain plays
    std::atomic<juce::uint64> droppedEvents { 0 }; // notes that didn't fit in one block's event list

    //==============================================================================
    void prepare (double sampleRate) override;
    void start() override;
    void render (juce::MidiBuffer&, int numSamples, double bpm, int channel) override;
    void stop (juce::MidiBuffer&, int channel) override;
    int getCurrentStep() const override { return currentStep.load(); }

    // Where a sample of the block just rendered fell: the pattern, how many steps after
    // it started, and its length. For live recording; audio thread, after render().
    struct Position { int pattern = 0, length = 16; double steps = 0.0; };
    Position positionOf (int sampleInBlock, int blockLength) const;

    // For tests: makes chance and percentage conditions repeatable
    void setRandomSeed (juce::int64 seed) { random.setSeed (seed); }

private:
    struct Event
    {
        juce::int64 sample = 0;      // since Play was pressed
        int step = 0, pass = 0, hit = 0; // hit 0 is the trig itself, 1.. are its retrigs
        int note = 60, velocity = 100;
        double length = 1.0;         // in steps, or pattern::infinite
    };

    // Which pattern played from which sample of the block being rendered, with the position
    // arithmetic it used, so a live note before a change point is placed in the pattern it
    // was played in. positionOf(), from the audio thread after render(), reads them.
    struct Segment
    {
        juce::int64 from = 0, activatedAt = 0, anchorSample = 0;
        double anchorSteps = 0.0, anchorSamplesPerStep = 1.0;
        int pattern = 0, length = 16;
    };

    void markSegment (juce::int64 from, const pattern::Pattern&);
    void activate (int patternIndex, juce::int64 atSample);
    int nextPattern (bool advanceChain);
    double samplesPerStep (const pattern::Pattern&) const;
    double stepsAt (juce::int64 sampleInPattern) const;
    juce::int64 sampleOf (double steps) const;
    void collectEvents (const pattern::Pattern&, juce::int64 from, juce::int64 to, juce::int64 boundary);
    void collectHits (const pattern::Pattern&, int step, int pass, double nominal, juce::int64 from, juce::int64 to);
    void addEvent (const Event&);
    void playEvents (juce::MidiBuffer&, juce::int64 blockStart, juce::int64 from, juce::int64 to, int channel);
    void noteOff (juce::MidiBuffer&, juce::int64 blockStart, juce::int64 at, int channel);

    std::atomic<double>& tempo;
    const std::atomic<int>& scale;
    std::atomic<juce::uint64>& notesSent;

    SnapshotSlot<pattern::Project> project;
    std::array<std::atomic<double>, pattern::numPatterns> patternTempos {}; // each pattern's bpm, for startingTempo()
    std::atomic<int> firstInChain { -1 };                                  // -1 when there is no chain
    const pattern::Project* playing = nullptr; // the copy used for this block

    double sampleRate = 44100.0;
    double blockTempo = tempo::standard; // the tempo of the block being rendered
    juce::Random random;
    std::array<Segment, 8> segments {}; // when a block has more changes than that, the last one is kept
    int numSegments = 0;

    // Position. Sample counts are since Play was pressed; steps are since the
    // current pattern started. stepsAt() maps one to the other.
    juce::int64 now = 0;               // first sample of the next block
    juce::int64 activatedAt = 0;       // when the current pattern started
    juce::int64 anchorSample = 0;      // sampleInPattern where anchorSteps was measured
    double anchorSteps = 0.0;
    double anchorSamplesPerStep = 1.0;
    int active = 0;
    int seenRequest = 0;               // requestedPattern as last read here
    bool started = false;

    // Monophonic: one note sounds at a time
    int soundingNote = -1;
    juce::int64 soundingUntil = 0;     // std::numeric_limits<int64>::max() for infinite

    // Conditions: the previous result on this track, and each step's latest decision
    bool previousResult = false;
    std::array<int, pattern::maxSteps> decidedPass {};
    std::array<bool, pattern::maxSteps> decision {};

    std::array<Event, 512> events {};
    int numEvents = 0;
};
