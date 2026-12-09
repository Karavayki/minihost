#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
#include "BeatGrid.h"
#include "NotePlayer.h"
#include "LiveRecorder.h"
#include "Timeline.h"
#include "TransportControls.h"
#include "KeyboardQueue.h"
#include "Realtime.h"
#include <atomic>
#include <memory>
#include <optional>

class SimplePlayer;
class PatternPlayer;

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
class StepSequencer final : public juce::AudioProcessor, public TransportControls
{
public:
    enum class Mode { simple = 0, pattern = 1 };
    static juce::String modeName (Mode m) { return m == Mode::pattern ? "Pattern" : "Simple"; }

    StepSequencer();
    ~StepSequencer() override;

    // Shared by both sequencers, with playing, bpm and recording from TransportControls
    std::atomic<int> mode { 0 };         // Mode
    std::atomic<int> midiChannel { 1 };  // 1..16, kept in range by getMidiChannel()
    std::atomic<int> scale { 0 };        // notes::Scale
    std::atomic<int> currentStep { -1 }; // the active sequencer's step, -1 while stopped

    // MIDI Start, Stop and Clock (24 ticks per beat) to the synth, for synths that sync to MIDI clock.
    // The Clock button sets it, and the session saves it.
    std::atomic<bool> sendMidiClock { true };

    int getMidiChannel() const { return juce::jlimit (1, 16, midiChannel.load()); }

    // Message thread: starts playing. If the Pattern sequencer will start a pattern with its own
    // tempo, the tempo is set first, so the transport latches it for the very first block.
    void play();

    // Live playing and recording
    std::atomic<bool> quantizeRecording { false };  // record live notes on the grid, without nudge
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

    // The transport, for the count-in. Without one (or with nullptr), the sequencer follows its
    // own controls, and playback starts at once.
    void setTimeline (const Timeline* t) { timeline = t != nullptr ? t : &freeRunning; }

    // Counters for the log heartbeat and the tests
    std::atomic<juce::uint64> blocksProcessed { 0 };
    std::atomic<juce::uint64> notesSent { 0 };

    // What the host play head told this node at its last block. Plugins see the
    // same play head, so the tests use this to check what they're told.
    std::atomic<double> playHeadBpm { 0.0 }, playHeadBeats { -1.0 };
    std::atomic<bool> playHeadPlaying { false };

    SimplePlayer& simplePlayer();
    PatternPlayer& patternPlayer();

    //==============================================================================
    void prepareToPlay (double newSampleRate, int) override;

    void releaseResources() override {}

    using juce::AudioProcessor::processBlock; // the double-precision version stays the base class's

    void processBlock (juce::AudioBuffer<float>&, juce::MidiBuffer&) MINIHOST_NONBLOCKING override;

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

    // The parts of processBlock, once the live notes are in `midi`
    void stopPlaying (juce::MidiBuffer&, int channel, bool clock);
    // Where in the block playback starts, or nothing while the count-in covers all of it
    std::optional<int> startPlaying (juce::MidiBuffer&, int numSamples, Mode wanted, bool clock);
    int switchPoint (Mode wanted, int played) const;
    void addClockTicks (juce::MidiBuffer&, int startAt, int played, bool clock);
    int renderSequencers (juce::MidiBuffer&, int startAt, int played, int switchAt, Mode wanted, double blockTempo,
                          int channel);

    // Adds the active player's notes for `length` samples from `offset` in the block
    void renderPlayer (juce::MidiBuffer&, int offset, int length, double blockTempo, int channel);

    // Hands this block's live notes to the recorder, with where in the pattern each fell
    void record (int startAt, int played);

    void readPlayHead();

    bool isOurProgramChange (const juce::MidiMessage&) const;

    // Program changes for us select a pattern; everything else in the live input stays
    void takeProgramChanges();

    NotePlayer& player();

    KeyboardQueue keyboard; // computer-keyboard notes, from the message thread
    juce::MidiBuffer live, rendered, kept; // reused every block, so the audio thread doesn't allocate
    FreeRunningTimeline freeRunning { *this };
    const Timeline* timeline = &freeRunning;

    // Held by pointer, so a change to either player's header rebuilds only the files that use it
    std::unique_ptr<SimplePlayer> simpleSequencer;
    std::unique_ptr<PatternPlayer> patternSequencer;
    Mode activeMode = Mode::simple;
    double sampleRate = 44100.0;
    BeatGrid grid;            // beats since Play, for the clock and the switch between sequencers
    juce::int64 nextTick = 0; // the next MIDI clock tick, counted from Play
    bool wasPlaying = false;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (StepSequencer)
};
