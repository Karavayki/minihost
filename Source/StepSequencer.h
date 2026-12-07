#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
#include "BeatGrid.h"
#include "Notes.h"
#include "NotePlayer.h"
#include "PatternPlayer.h"
#include "SimplePlayer.h"
#include "LiveRecorder.h"
#include "Timeline.h"
#include "KeyboardQueue.h"
#include "Realtime.h"
#include <algorithm>
#include <atomic>

// The graph node that sequences the synth. It runs inside the audio callback, so
// every note and clock tick lands on the exact sample it belongs to.
//
// It has two sequencers, switched by `mode`:
//  - Simple: up to 16 steps in two rows of 8 (SimplePlayer);
//  - Pattern: banks of patterns, played singly or in chains (PatternPlayer).
// Whichever is active, this node sends MIDI clock and handles Play and Stop. A switch
// from one to the other while playing happens on the next beat.
//
// Live notes, from MIDI inputs (the graph routes them here) and the computer keyboard,
// pass through it to the synth, and are recorded into the pattern while recording.
// The GUI changes settings through atomics and hands the players their sequences
// through lock-free hand-overs, so the audio thread never waits on a lock.
class StepSequencer final : public juce::AudioProcessor
{
public:
    enum class Mode { simple = 0, pattern = 1 };
    static juce::String modeName (Mode m) { return m == Mode::pattern ? "Pattern" : "Simple"; }

    StepSequencer() : AudioProcessor (BusesProperties()) // MIDI in and out, no audio
    {
        live.ensureSize (4096);
        rendered.ensureSize (4096);
        kept.ensureSize (4096);
    }

    // Shared by both sequencers
    std::atomic<int> mode { 0 };         // Mode
    std::atomic<bool> playing { false };
    std::atomic<double> bpm { 120.0 };
    std::atomic<int> midiChannel { 1 };  // 1..16
    std::atomic<int> scale { 0 };        // notes::Scale
    std::atomic<int> currentStep { -1 }; // the active sequencer's step, -1 while stopped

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

    SimplePlayer& simplePlayer()   { return simpleSequencer; }
    PatternPlayer& patternPlayer() { return patternSequencer; }

    //==============================================================================
    void prepareToPlay (double newSampleRate, int) override
    {
        sampleRate = newSampleRate > 0 ? newSampleRate : 44100.0;
        keyboard.clear();
        grid.prepare (sampleRate);
        simpleSequencer.prepare (sampleRate);
        patternSequencer.prepare (sampleRate);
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
        // Always drained: with Keys off nothing new is queued, but the note-offs that turning
        // Keys off queues for held keys must still reach the synth
        keyboard.popInto (live, numSamples, sampleRate, juce::Time::getMillisecondCounterHiRes());
        takeProgramChanges();
        midi.clear();
        midi.addEvents (live, 0, numSamples, 0);

        // Play and the tempo hold for the whole block. With a transport they are the ones it
        // latched, so the play head, the count-in and the steps agree.
        const bool run = timeline != nullptr ? timeline->isRunning() : playing.load();
        const double blockTempo = timeline != nullptr ? timeline->getTempo() : tempo::clamp (bpm.load());

        if (! run)
        {
            if (wasPlaying)
            {
                // The sequencer's ends go first, so a live note at sample 0 isn't silenced by them
                rendered.clear();
                player().stop (rendered, channel);
                rendered.addEvent (juce::MidiMessage::allNotesOff (channel), 0);
                if (clock)
                    rendered.addEvent (juce::MidiMessage::midiStop(), 0);
                rendered.addEvents (midi, 0, -1, 0);
                midi.swapWith (rendered);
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
            grid.start();
            nextTick = 0;
            player().start();
            if (clock)
                midi.addEvent (juce::MidiMessage::midiStart(), startAt);
        }

        const int played = numSamples - startAt;
        grid.beginBlock (blockTempo);
        const juce::int64 blockStart = grid.getBlockStart();

        // A switch of sequencer waits for the next beat, so the new one starts on the grid
        int switchAt = played;
        if (wanted != activeMode)
        {
            const double nextBeat = std::ceil (grid.beatsAt (blockStart) - 1e-9);
            switchAt = (int) juce::jlimit ((juce::int64) 0, (juce::int64) played, grid.sampleAt (nextBeat) - blockStart);
        }

        // Clock ticks first, so at any sample they come before the notes
        for (;;)
        {
            const auto at = juce::jmax ((juce::int64) 0, grid.sampleAt ((double) nextTick / ticksPerBeat) - blockStart);
            if (at >= played)
                break;
            if (clock)
                midi.addEvent (juce::MidiMessage::midiClock(), startAt + (int) at);
            ++nextTick;
        }

        renderPlayer (midi, startAt, switchAt, blockTempo, channel);
        int activeFrom = 0; // where in the played part the active player took over
        if (switchAt < played)
        {
            rendered.clear();
            player().stop (rendered, channel);
            midi.addEvents (rendered, 0, -1, startAt + switchAt);
            activeMode = wanted;
            player().start();
            renderPlayer (midi, startAt + switchAt, played - switchAt, blockTempo, channel);
            activeFrom = switchAt;
        }
        grid.endBlock (played);
        currentStep = player().getCurrentStep();

        if (recording.load() && activeMode == Mode::pattern)
            record (startAt + activeFrom, played - activeFrom);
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
    static constexpr double ticksPerBeat = 24.0; // MIDI clock

    // Adds the active player's notes for `length` samples from `offset` in the block
    void renderPlayer (juce::MidiBuffer& midi, int offset, int length, double blockTempo, int channel)
    {
        if (length <= 0)
            return;
        rendered.clear();
        player().render (rendered, length, blockTempo, channel);
        midi.addEvents (rendered, 0, length, offset);
    }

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

            const auto at = patternSequencer.positionOf (meta.samplePosition - startAt, played);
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
                patternSequencer.requestedPattern = program; // the player takes it at the change point, as a click would
            lastProgramChange = program;
            programChanges.fetch_add (1, std::memory_order_relaxed);
        }
        live.swapWith (kept);
    }

    NotePlayer& player()
    {
        if (activeMode == Mode::pattern)
            return patternSequencer;
        return simpleSequencer;
    }

    KeyboardQueue keyboard; // computer-keyboard notes, from the message thread
    juce::MidiBuffer live, rendered, kept; // reused every block, so the audio thread doesn't allocate
    const Timeline* timeline = nullptr;

    SimplePlayer simpleSequencer { scale, notesSent };
    PatternPlayer patternSequencer { bpm, scale, notesSent };
    Mode activeMode = Mode::simple;
    double sampleRate = 44100.0;
    BeatGrid grid;            // beats since Play, for the clock and the switch between sequencers
    juce::int64 nextTick = 0; // the next MIDI clock tick, counted from Play
    bool wasPlaying = false;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (StepSequencer)
};
