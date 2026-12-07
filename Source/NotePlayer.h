#pragma once

#include <juce_audio_basics/juce_audio_basics.h>

// Something that turns a sequence into MIDI notes for the synth. The sequencer
// node (StepSequencer) owns one of each kind, sends MIDI clock, handles start and
// stop, and asks the active player for the notes of each block. All of these run on
// the audio thread.
class NotePlayer
{
public:
    virtual ~NotePlayer() = default;

    virtual void prepare (double sampleRate) = 0;

    // Play from the beginning; the first step lands on the first sample of the next block
    virtual void start() = 0;

    // Adds this block's note-on and note-off events, at the block's tempo
    virtual void render (juce::MidiBuffer&, int numSamples, double bpm, int channel) = 0;

    // Ends any sounding note at sample 0
    virtual void stop (juce::MidiBuffer&, int channel) = 0;

    // The step playing now, for the playhead, or -1
    virtual int getCurrentStep() const = 0;
};
