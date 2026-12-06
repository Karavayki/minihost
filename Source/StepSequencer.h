#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
#include "Notes.h"
#include "NotePlayer.h"
#include "PatternPlayer.h"
#include "LiveRecorder.h"
#include "Timeline.h"
#include "KeyboardQueue.h"
#include "Realtime.h"
#include <algorithm>
#include <array>
#include <atomic>

// The graph node that sequences the synth. It runs inside the audio callback, so
// every note and clock tick lands on the exact sample it belongs to.
//
// It has two sequencers, switched by `mode`:
//  - Simple: the 8-step row (SimplePlayer below), with its data in this class;
//  - Pattern: banks of patterns, played singly or in chains (PatternPlayer).
// Whichever is active, this node sends MIDI clock and handles Play and Stop.
//
// Live notes, from MIDI inputs (the graph routes them here) and the computer keyboard,
// pass through it to the synth, and are recorded into the pattern while recording.
// The GUI changes everything through atomics, so the audio thread never waits on a lock.
class StepSequencer final : public juce::AudioProcessor
{
public:
    static constexpr int numSteps = 8;
    enum class Mode { simple = 0, pattern = 1 };
    static juce::String modeName (Mode m) { return m == Mode::pattern ? "Pattern" : "Simple"; }

    struct Step
    {
        std::atomic<bool> on { false };
        std::atomic<int> note { 60 };      // as entered; playedNote() applies the scale
        std::atomic<int> velocity { 100 }; // 1..127
    };

    StepSequencer() : AudioProcessor (BusesProperties()) // MIDI in and out, no audio
    {
        live.ensureSize (4096);
        rendered.ensureSize (4096);
        kept.ensureSize (4096);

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

    // Live playing and recording
    std::atomic<bool> recording { false };          // record live notes into the playing pattern
    std::atomic<bool> quantizeRecording { false };  // record them on the grid, without nudge
    std::atomic<bool> keysEnabled { true };         // the computer keyboard plays the synth
    std::atomic<int> keysTranspose { 0 };           // semitones, for the computer keyboard
    LiveRecorder recorder;

    // MIDI program change 0..95 from the MIDI input selects pattern A01..F16, queued while
    // playing like a click on the pattern. Taken program changes don't go on to the synth.
    static constexpr int programChangeOff = -1, programChangeAnyChannel = 0;
    std::atomic<int> programChangeChannel { programChangeAnyChannel }; // or 1..16
    std::atomic<int> lastProgramChange { -1 };        // the newest one taken, for the message thread; it resets it
    std::atomic<juce::uint64> programChanges { 0 };   // taken, counted for the log and the tests

    // Message thread: a note from the computer keyboard, played now
    void addKeyboardNote (const juce::MidiMessage& m) { keyboard.push (m, juce::Time::getMillisecondCounterHiRes()); }

    // The transport, for the count-in. Without one, playback starts at once.
    void setTimeline (const Timeline* t) { timeline = t; }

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
        keyboard.clear();
        simple.prepare (sampleRate);
        patterns.prepare (sampleRate);
    }

    void releaseResources() override {}

    using juce::AudioProcessor::processBlock; // the double-precision version stays the base class's


    void processBlock (juce::AudioBuffer<float>& audio, juce::MidiBuffer& midi) MINIHOST_NONBLOCKING override
    {
        audio.clear();
        blocksProcessed.fetch_add (1, std::memory_order_relaxed);

        const int numSamples = audio.getNumSamples();
        const int channel = juce::jlimit (1, 16, midiChannel.load());
        const bool clock = sendMidiClock.load();
        readPlayHead();

        // Live notes always reach the synth, playing or not
        live.clear();
        live.addEvents (midi, 0, numSamples, 0);
        if (keysEnabled.load())
            keyboard.popInto (live, numSamples, sampleRate, juce::Time::getMillisecondCounterHiRes());
        else
            keyboard.clear();
        takeProgramChanges();
        midi.clear();
        midi.addEvents (live, 0, numSamples, 0);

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
                recorder.forgetHeldNotes();
            }
            return;
        }

        const auto wanted = mode.load() == (int) Mode::pattern ? Mode::pattern : Mode::simple;
        int startAt = 0; // where in this block playback starts, after a count-in
        if (! wasPlaying)
        {
            startAt = timeline != nullptr ? timeline->samplesBeforeStart (numSamples) : 0;
            if (startAt >= numSamples)
                return; // still counting in

            wasPlaying = true;
            activeMode = wanted;
            clockPosition = 0.0;
            nextClockAt = 0.0;
            player().start();
            if (clock)
                midi.addEvent (juce::MidiMessage::midiStart(), startAt);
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
        for (int i = startAt; i < numSamples; ++i, clockPosition += 1.0)
        {
            if (clockPosition >= nextClockAt)
            {
                if (clock)
                    midi.addEvent (juce::MidiMessage::midiClock(), i);
                nextClockAt += samplesPerTick;
            }
        }

        const int played = numSamples - startAt;
        rendered.clear();
        player().render (rendered, played, channel);
        midi.addEvents (rendered, 0, played, startAt);
        currentStep = player().getCurrentStep();

        if (recording.load() && activeMode == Mode::pattern)
            record (startAt, played);
    }

    //==============================================================================
    const juce::String getName() const override              { return "Step sequencer"; }
    bool acceptsMidi() const override                         { return true; }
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

    // Hands this block's live notes to the recorder, with where in the pattern each fell
    void record (int startAt, int played)
    {
        const bool onGrid = quantizeRecording.load();
        for (const auto meta : live)
        {
            if (meta.samplePosition < startAt)
                continue; // played during the count-in

            const auto m = meta.getMessage();
            if (! m.isNoteOnOrOff())
                continue;

            const auto at = patterns.positionOf (meta.samplePosition - startAt, played);
            if (m.isNoteOn())
                recorder.noteOn (at.pattern, at.steps, at.length, m.getNoteNumber(), m.getVelocity(), onGrid);
            else
                recorder.noteOff (at.pattern, at.steps, m.getNoteNumber());
        }
    }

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

    bool isOurProgramChange (const juce::MidiMessage& m) const
    {
        const int listen = programChangeChannel.load();
        return listen != programChangeOff && m.isProgramChange() && (listen == programChangeAnyChannel || m.getChannel() == listen);
    }

    // Program changes for us select a pattern; everything else in the live input stays
    void takeProgramChanges()
    {
        if (std::ranges::none_of (live, [this] (const auto& meta) { return isOurProgramChange (meta.getMessage()); }))
            return; // the usual block: nothing to take, nothing copied

        kept.clear();
        for (const auto meta : live)
        {
            const auto m = meta.getMessage();
            if (! isOurProgramChange (m))
            {
                kept.addEvent (m, meta.samplePosition);
                continue;
            }

            const int program = m.getProgramChangeNumber();
            if (program < pattern::numPatterns)
                patterns.requestedPattern = program; // the player takes it at the change point, as a click would
            lastProgramChange = program;
            programChanges.fetch_add (1, std::memory_order_relaxed);
        }
        live.swapWith (kept);
    }

    NotePlayer& player()
    {
        if (activeMode == Mode::pattern)
            return patterns;
        return simple;
    }

    KeyboardQueue keyboard; // computer-keyboard notes, from the message thread
    juce::MidiBuffer live, rendered, kept; // reused every block, so the audio thread doesn't allocate
    const Timeline* timeline = nullptr;

    SimplePlayer simple { *this };
    PatternPlayer patterns { bpm, scale, notesSent };
    Mode activeMode = Mode::simple;
    double sampleRate = 44100.0;
    double clockPosition = 0.0, nextClockAt = 0.0;
    bool wasPlaying = false;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (StepSequencer)
};
