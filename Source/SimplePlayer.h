#pragma once

#include "BeatGrid.h"
#include "NotePlayer.h"
#include "SimpleSequence.h"
#include "SnapshotSlot.h"
#include <juce_core/juce_core.h>
#include <atomic>

// Plays the Simple sequencer: up to 16 steps in one of five directions, with per-step
// note, velocity, gate length, rests, skips and slides, at a quarter, eighth or
// sixteenth note per step.
//
// The GUI edits a simple::Sequence and publishes a copy with setSequence(); the audio
// thread plays the newest copy from the next step on. One note sounds at a time,
// except where a slide holds a note into the next one.
//
// Steps are timed in beats since Play, on a grid of the step length: a new step length
// takes effect at once, and the step playing ends on the new length's next multiple.
class SimplePlayer final : public NotePlayer
{
public:
    // scale and notesSent are the sequencer node's
    SimplePlayer (const std::atomic<int>& scale, std::atomic<juce::uint64>& notesSent);

    //==============================================================================
    // Message thread
    void setSequence (const simple::Sequence&);
    void collectGarbage() { sequence.collect(); }

    // A step to play next, or noJump. While playing, the jump happens at the next step,
    // so steps stay on the beat; while stopped, Play starts from it. The audio thread
    // only takes it (an exchange), so a choice made as playback stops isn't lost; the
    // message thread clears it when Stop is pressed.
    static constexpr int noJump = -1;
    std::atomic<int> jumpTo { noJump };

    //==============================================================================
    void prepare (double sampleRate) override;
    void start() override;
    void render (juce::MidiBuffer&, int numSamples, double bpm, int channel) override;
    void stop (juce::MidiBuffer&, int channel) override;
    int getCurrentStep() const override { return playhead.step; }

    // For tests: makes the Random direction repeatable
    void setRandomSeed (juce::int64 seed) { random.setSeed (seed); }

private:
    void startStep (juce::MidiBuffer&, int at, int channel, double stepBeats);
    void endNote (juce::MidiBuffer&, int at, int channel);
    void scheduleNextStep (double stepBeats);

    const std::atomic<int>& scale;
    std::atomic<juce::uint64>& notesSent;

    SnapshotSlot<simple::Sequence> sequence;
    const simple::Sequence* blockSequence = nullptr; // the copy used for this block

    juce::Random random;

    // Beats since Play, and the samples since Play they fall on
    BeatGrid grid;
    double stepBeat = 0.0, nextStepBeat = 0.0, noteOffBeat = 0.0;
    juce::int64 nextStepAt = 0, noteOffAt = 0;
    bool stepStarted = false; // false until the first step of a run starts
    simple::Playhead playhead;

    int soundingNote = -1;
    bool sliding = false; // the sounding note is held until the next step decides what follows it
};
