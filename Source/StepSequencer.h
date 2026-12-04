#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
#include "Notes.h"
#include "NotePlayer.h"
#include "PatternPlayer.h"
#include <array>
#include <atomic>

// The graph node that sequences the synth. It runs inside the audio callback, so
// every note and clock tick lands on the exact sample it belongs to.
//
// It has two sequencers, switched by `mode`:
//  - Simple: the 8-step row (SimplePlayer below), with its data in this class;
//  - Pattern: banks of patterns, played singly or in chains (PatternPlayer).
// Whichever is active, this node sends MIDI clock and handles Play and Stop.
// The GUI changes everything through atomics, so the audio thread never waits on a lock.
class StepSequencer final : public juce::AudioProcessor
{
public:
    static constexpr int numSteps = 8;
    enum class Mode { simple = 0, pattern = 1 };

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

    // Shared by both sequencers
    std::atomic<int> mode { 0 };         // Mode
    std::atomic<bool> playing { false };
    std::atomic<double> bpm { 120.0 };
    std::atomic<int> midiChannel { 1 };  // 1..16
    std::atomic<int> scale { 0 };        // notes::Scale
    std::atomic<int> currentStep { -1 }; // the active sequencer's step, -1 while stopped

    // The Simple sequencer's data
    std::array<Step, numSteps> steps;
    std::atomic<double> gate { 0.5 };    // how much of a step a note is held for

    // MIDI Start, Stop and Clock (24 ticks per beat) to the synth, for synths that sync to MIDI clock
    std::atomic<bool> sendMidiClock { true };

    // Counters for the log heartbeat and the tests
    std::atomic<juce::uint64> blocksProcessed { 0 };
    std::atomic<juce::uint64> notesSent { 0 };

    // What the host play head told this node at its last block. Plugins see the
    // same play head, so the tests use this to check what they're told.
    std::atomic<double> playHeadBpm { 0.0 }, playHeadBeats { -1.0 };
    std::atomic<bool> playHeadPlaying { false };

    // The note a Simple step plays: its stored note, clamped to C0..C5 and moved into the scale
    int playedNote (int step) const
    {
        return notes::snap (steps[(size_t) step].note.load(), notes::scaleFromInt (scale.load()));
    }

    PatternPlayer& patternPlayer() { return patterns; }

    //==============================================================================
    void prepareToPlay (double newSampleRate, int) override
    {
        sampleRate = newSampleRate > 0 ? newSampleRate : 44100.0;
        simple.prepare (sampleRate);
        patterns.prepare (sampleRate);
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
        readPlayHead();

        if (! playing.load())
        {
            if (wasPlaying)
            {
                player().stop (midi, channel);
                midi.addEvent (juce::MidiMessage::allNotesOff (channel), 0);
                if (clock)
                    midi.addEvent (juce::MidiMessage::midiStop(), 0);
                wasPlaying = false;
                currentStep = -1;
            }
            return;
        }

        const auto wanted = mode.load() == (int) Mode::pattern ? Mode::pattern : Mode::simple;
        if (! wasPlaying)
        {
            wasPlaying = true;
            activeMode = wanted;
            clockPosition = 0.0;
            nextClockAt = 0.0;
            player().start();
            if (clock)
                midi.addEvent (juce::MidiMessage::midiStart(), 0);
        }
        else if (wanted != activeMode)
        {
            // Switching sequencers while playing: end the old one's note, start the new one from its first step
            player().stop (midi, channel);
            activeMode = wanted;
            player().start();
        }

        // Clock ticks first, so at any sample they come before the notes
        const double samplesPerTick = sampleRate * 60.0 / juce::jlimit (20.0, 300.0, bpm.load()) / 24.0;
        for (int i = 0; i < numSamples; ++i, clockPosition += 1.0)
        {
            if (clockPosition >= nextClockAt)
            {
                if (clock)
                    midi.addEvent (juce::MidiMessage::midiClock(), i);
                nextClockAt += samplesPerTick;
            }
        }

        player().render (midi, numSamples, channel);
        currentStep = player().getCurrentStep();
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
    // The 8-step row: 16th notes, every step the same length, held for `gate` of a step
    class SimplePlayer final : public NotePlayer
    {
    public:
        explicit SimplePlayer (StepSequencer& s) : seq (s) {}

        void prepare (double newSampleRate) override { sampleRate = newSampleRate; }

        void start() override
        {
            position = 0.0;
            nextStepAt = 0.0;
            stepIndex = -1;
            activeNote = -1;
        }

        void render (juce::MidiBuffer& midi, int numSamples, int channel) override
        {
            const double samplesPerStep = sampleRate * 60.0 / juce::jlimit (20.0, 300.0, seq.bpm.load()) / 4.0;
            const double gateLength = samplesPerStep * juce::jlimit (0.05, 1.0, seq.gate.load());

            for (int i = 0; i < numSamples; ++i, position += 1.0)
            {
                if (position >= nextStepAt)
                {
                    if (activeNote >= 0)
                        noteOff (midi, i, channel);

                    stepIndex = (stepIndex + 1) % numSteps;

                    if (seq.steps[(size_t) stepIndex].on.load())
                    {
                        activeNote = seq.playedNote (stepIndex);
                        const auto velocity = (juce::uint8) juce::jlimit (1, 127, seq.steps[(size_t) stepIndex].velocity.load());
                        midi.addEvent (juce::MidiMessage::noteOn (channel, activeNote, velocity), i);
                        seq.notesSent.fetch_add (1, std::memory_order_relaxed);
                        noteOffAt = position + gateLength;
                    }

                    nextStepAt += samplesPerStep;
                }

                if (activeNote >= 0 && position >= noteOffAt)
                    noteOff (midi, i, channel);
            }
        }

        void stop (juce::MidiBuffer& midi, int channel) override
        {
            if (activeNote >= 0)
                noteOff (midi, 0, channel);
            stepIndex = -1;
        }

        int getCurrentStep() const override { return stepIndex; }

    private:
        void noteOff (juce::MidiBuffer& midi, int at, int channel)
        {
            midi.addEvent (juce::MidiMessage::noteOff (channel, activeNote), at);
            activeNote = -1;
        }

        StepSequencer& seq;
        double sampleRate = 44100.0;
        double position = 0.0, nextStepAt = 0.0, noteOffAt = 0.0;
        int stepIndex = -1;
        int activeNote = -1;
    };

    void readPlayHead()
    {
        if (auto* host = getPlayHead())
        {
            if (const auto info = host->getPosition())
            {
                playHeadBpm = info->getBpm().orFallback (0.0);
                playHeadBeats = info->getPpqPosition().orFallback (-1.0);
                playHeadPlaying = info->getIsPlaying();
            }
        }
    }

    NotePlayer& player() { return activeMode == Mode::pattern ? static_cast<NotePlayer&> (patterns) : simple; }

    SimplePlayer simple { *this };
    PatternPlayer patterns { bpm, scale, notesSent };
    Mode activeMode = Mode::simple;
    double sampleRate = 44100.0;
    double clockPosition = 0.0, nextClockAt = 0.0;
    bool wasPlaying = false;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (StepSequencer)
};
