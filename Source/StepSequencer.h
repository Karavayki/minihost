#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
#include "Notes.h"
#include <array>
#include <atomic>

// Graph node that turns the 8-step pattern into MIDI. It runs inside the audio
// callback, so each note lands on the exact sample where its step starts.
// The GUI changes the pattern through atomics, so the audio thread never waits on a lock.
class StepSequencer final : public juce::AudioProcessor
{
public:
    static constexpr int numSteps = 8;

    struct Step
    {
        std::atomic<bool> on { false };
        std::atomic<int> note { 60 };      // as entered; playedNote() applies the scale
        std::atomic<int> velocity { 100 }; // 1..127
    };

    StepSequencer() : AudioProcessor (BusesProperties()) // MIDI out only, no audio
    {
        // Something to hear the first time Play is pressed
        const int pattern[numSteps] = { 48, 55, 60, 55, 51, 55, 58, 55 };
        for (int i = 0; i < numSteps; ++i)
        {
            steps[(size_t) i].note = pattern[i];
            steps[(size_t) i].on = (i % 2 == 0) || i == 7;
        }
    }

    std::array<Step, numSteps> steps;
    std::atomic<bool> playing { false };
    std::atomic<double> bpm { 120.0 };
    std::atomic<double> gate { 0.5 };    // how much of a step a note is held for
    std::atomic<int> midiChannel { 1 };  // 1..16
    std::atomic<int> scale { 0 };        // notes::Scale
    std::atomic<int> currentStep { -1 }; // -1 while stopped; the GUI draws the playhead from it

    // MIDI Start, Stop and Clock (24 ticks per beat) to the synth, for synths that sync to MIDI clock
    std::atomic<bool> sendMidiClock { true };

    // Counters for the log heartbeat and the tests
    std::atomic<juce::uint64> blocksProcessed { 0 };
    std::atomic<juce::uint64> notesSent { 0 };

    // What the host play head told this node at its last block. Plugins see the
    // same play head, so the tests use this to check what they're told.
    std::atomic<double> playHeadBpm { 0.0 }, playHeadBeats { -1.0 };
    std::atomic<bool> playHeadPlaying { false };

    // The note a step plays: its stored note, clamped to C0..C5 and moved into the scale
    int playedNote (int step) const
    {
        return notes::snap (steps[(size_t) step].note.load(), notes::scaleFromInt (scale.load()));
    }

    //==============================================================================
    void prepareToPlay (double newSampleRate, int) override
    {
        sampleRate = newSampleRate > 0 ? newSampleRate : 44100.0;
    }

    void releaseResources() override {}

    void processBlock (juce::AudioBuffer<float>& audio, juce::MidiBuffer& midi) override
    {
        audio.clear();
        midi.clear();
        blocksProcessed.fetch_add (1, std::memory_order_relaxed);

        const int numSamples = audio.getNumSamples();
        const int channel = juce::jlimit (1, 16, midiChannel.load());
        const bool clock = sendMidiClock.load();

        if (auto* host = getPlayHead())
        {
            if (const auto info = host->getPosition())
            {
                playHeadBpm = info->getBpm().orFallback (0.0);
                playHeadBeats = info->getPpqPosition().orFallback (-1.0);
                playHeadPlaying = info->getIsPlaying();
            }
        }

        if (! playing.load())
        {
            if (wasPlaying)
            {
                if (activeNote >= 0)
                    midi.addEvent (juce::MidiMessage::noteOff (channel, activeNote), 0);
                midi.addEvent (juce::MidiMessage::allNotesOff (channel), 0);
                if (clock)
                    midi.addEvent (juce::MidiMessage::midiStop(), 0);
                activeNote = -1;
                wasPlaying = false;
                currentStep = -1;
            }
            return;
        }

        if (! wasPlaying)
        {
            // Start at step 1 on the first sample of this block
            wasPlaying = true;
            position = 0.0;
            nextStepAt = 0.0;
            nextClockAt = 0.0;
            stepIndex = -1;
            if (clock)
                midi.addEvent (juce::MidiMessage::midiStart(), 0);
        }

        // Steps are 16th notes: four per beat
        const double samplesPerStep = sampleRate * 60.0 / juce::jlimit (20.0, 300.0, bpm.load()) / 4.0;
        const double gateLength = samplesPerStep * juce::jlimit (0.05, 1.0, gate.load());

        for (int i = 0; i < numSamples; ++i)
        {
            if (position >= nextClockAt)
            {
                if (clock)
                    midi.addEvent (juce::MidiMessage::midiClock(), i);
                nextClockAt += samplesPerStep / 6.0; // 24 ticks per beat, 6 per step
            }

            if (position >= nextStepAt)
            {
                if (activeNote >= 0)
                {
                    midi.addEvent (juce::MidiMessage::noteOff (channel, activeNote), i);
                    activeNote = -1;
                }

                stepIndex = (stepIndex + 1) % numSteps;
                currentStep = stepIndex;

                if (steps[(size_t) stepIndex].on.load())
                {
                    activeNote = playedNote (stepIndex);
                    const auto velocity = (juce::uint8) juce::jlimit (1, 127, steps[(size_t) stepIndex].velocity.load());
                    midi.addEvent (juce::MidiMessage::noteOn (channel, activeNote, velocity), i);
                    notesSent.fetch_add (1, std::memory_order_relaxed);
                    noteOffAt = position + gateLength;
                }

                nextStepAt += samplesPerStep;
            }

            if (activeNote >= 0 && position >= noteOffAt)
            {
                midi.addEvent (juce::MidiMessage::noteOff (channel, activeNote), i);
                activeNote = -1;
            }

            position += 1.0;
        }
    }

    //==============================================================================
    const juce::String getName() const override              { return "Step sequencer"; }
    bool acceptsMidi() const override                         { return false; }
    bool producesMidi() const override                        { return true; }
    bool isMidiEffect() const override                        { return true; }
    double getTailLengthSeconds() const override              { return 0.0; }
    juce::AudioProcessorEditor* createEditor() override       { return nullptr; }
    bool hasEditor() const override                           { return false; }
    int getNumPrograms() override                             { return 1; }
    int getCurrentProgram() override                          { return 0; }
    void setCurrentProgram (int) override                     {}
    const juce::String getProgramName (int) override          { return {}; }
    void changeProgramName (int, const juce::String&) override {}
    void getStateInformation (juce::MemoryBlock&) override    {}
    void setStateInformation (const void*, int) override      {}

private:
    double sampleRate = 44100.0;
    double position = 0.0, nextStepAt = 0.0, nextClockAt = 0.0, noteOffAt = 0.0;
    int stepIndex = -1;
    int activeNote = -1;
    bool wasPlaying = false;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (StepSequencer)
};
