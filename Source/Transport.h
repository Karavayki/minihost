#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
#include "StepSequencer.h"
#include "Timeline.h"
#include "Realtime.h"

// MiniHost's timeline, and the play head every plugin sees: tempo, 4/4 time, the
// position in beats and whether MiniHost is playing. Tempo-synced plugins (delays,
// LFOs, arpeggiators) read it. Position 0 is where the sequencer starts step 1.
//
// With a count-in, pressing Play while recording starts the timeline one bar early:
// the position runs from minus one bar up to 0, the metronome counts in, and plugins
// see "not playing" until 0.
//
// advance() runs on the audio thread at the start of each block, before the graph;
// plugins and the other nodes read the position on that same thread while it renders.
class Transport final : public juce::AudioPlayHead,
                        public Timeline
{
public:
    explicit Transport (const StepSequencer& s) : sequencer (s) {}

    // Settings, changed from the GUI
    std::atomic<bool> countIn { false };   // count in one bar when Play starts a recording
    std::atomic<int> beatsPerBar { 4 };    // for the count-in and the metronome's accents

    // For the message thread's log
    std::atomic<bool> countingIn { false };

    void setSampleRate (double newRate) { sampleRate = newRate > 0.0 ? newRate : 44100.0; }

    void advance (int numSamples) MINIHOST_NONBLOCKING
    {
        const bool shouldRun = sequencer.playing.load();
        bpm = juce::jlimit (20.0, 300.0, sequencer.bpm.load());

        if (shouldRun && ! running)
            position = countIn.load() && sequencer.recording.load() ? -barLength() : 0;
        else if (running)
            position += blockLength;

        running = shouldRun;
        blockLength = numSamples;
        countingIn = running && position < 0;
    }

    bool isRunning() const                    { return running; }      // playing, or counting in
    double beatsAtBlockStart() const          { return (double) position / sampleRate * bpm / 60.0; }
    double beatsPerSample() const             { return bpm / 60.0 / sampleRate; }

    int samplesBeforeStart (int numSamples) const override
    {
        return running && position < 0 ? (int) juce::jmin ((juce::int64) numSamples, -position) : 0;
    }

    juce::Optional<PositionInfo> getPosition() const override
    {
        const auto seconds = (double) position / sampleRate;
        const auto beats = seconds * bpm / 60.0;
        const bool playing = running && position >= 0;
        const int perBar = juce::jlimit (1, 16, beatsPerBar.load());

        PositionInfo info;
        info.setBpm (bpm);
        info.setTimeSignature (TimeSignature { .numerator = perBar, .denominator = 4 });
        info.setTimeInSamples (position);
        info.setTimeInSeconds (seconds);
        info.setPpqPosition (beats);
        info.setPpqPositionOfLastBarStart (std::floor (beats / perBar) * perBar);
        info.setBarCount ((juce::int64) std::floor (beats / perBar));
        info.setIsPlaying (playing);
        info.setIsRecording (playing && sequencer.recording.load());
        info.setIsLooping (false);
        return info;
    }

private:
    juce::int64 barLength() const
    {
        return (juce::int64) std::round (juce::jlimit (1, 16, beatsPerBar.load()) * 60.0 / bpm * sampleRate);
    }

    const StepSequencer& sequencer;
    double sampleRate = 44100.0, bpm = 120.0;
    juce::int64 position = 0; // samples since playback started; negative during a count-in
    int blockLength = 0;
    bool running = false;
};
