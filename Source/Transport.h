#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
#include "TransportControls.h"
#include "Timeline.h"
#include "Realtime.h"
#include "Tempo.h"

// MiniHost's timeline, and the play head every plugin sees: tempo, the time signature, the
// position in beats and whether MiniHost is playing. Tempo-synced plugins (delays,
// LFOs, arpeggiators) read it. Position 0 is where the sequencer starts step 1.
//
// With a count-in, pressing Play while recording starts the timeline one bar early:
// the position runs from minus one bar up to 0, the metronome counts in, and plugins
// see "not playing" until 0.
//
// advance() runs on the audio thread at the start of each block, before the graph;
// plugins and the other nodes read the position on that same thread while it renders.
// It latches Play and the tempo for the block, and the sequencer node uses the latched
// values. Beats are counted block by block at each block's tempo, so a tempo change
// keeps the beats already played.
class Transport final : public juce::AudioPlayHead,
                        public Timeline
{
public:
    explicit Transport (const TransportControls& c) : controls (c) {}

    // Settings, changed from the GUI
    std::atomic<bool> countIn { false };   // count in one bar when Play starts a recording
    std::atomic<int> beatsPerBar { 4 };    // for the count-in and the metronome's accents; read it through getBeatsPerBar()

    // For the message thread's log
    std::atomic<bool> countingIn { false };

    static constexpr int maxBeatsPerBar = 16;
    static int clampBeatsPerBar (int beats) { return juce::jlimit (1, maxBeatsPerBar, beats); }
    int getBeatsPerBar() const { return clampBeatsPerBar (beatsPerBar.load()); }

    void setSampleRate (double newRate) { sampleRate = newRate > 0.0 ? newRate : 44100.0; }

    void advance (int numSamples) MINIHOST_NONBLOCKING
    {
        const bool shouldRun = controls.playing.load();
        const double previousBeatsPerSample = blockBeatsPerSample; // as the last block played, even if the rate changed since
        bpm = tempo::clamp (controls.bpm.load());

        if (shouldRun && ! running)
        {
            // A count-in starts at exactly minus one bar of beats. Its length in samples is
            // rounded, so counting the beats back from the sample would start a hair before
            // that, and the metronome would click for the beat before it.
            const bool counting = countIn.load() && controls.recording.load();
            position = counting ? -barLength() : 0;
            beats = counting ? -(double) getBeatsPerBar() : 0.0;
        }
        else if (running)
        {
            const bool wasCountingIn = position < 0;
            position += blockLength;
            beats += blockLength * previousBeatsPerSample;
            if (wasCountingIn && position >= 0)
                beats = beatsAtSample (position); // the sequencer's grid starts here, at beat 0
            // During the count-in, a new tempo re-times the samples left until beat 0, so
            // the count carries on from the beats already counted and still ends on 0
            if (position < 0 && ! juce::exactlyEqual (beatsPerSample(), previousBeatsPerSample))
            {
                position = (juce::int64) std::round (beats / beatsPerSample());
                beats = beatsAtSample (position);
            }
        }

        running = shouldRun;
        blockLength = numSamples;
        blockBeatsPerSample = beatsPerSample();
        countingIn = running && position < 0;
    }

    bool isRunning() const override           { return running; }      // playing, or counting in
    double getTempo() const override          { return bpm; }
    double beatsAtBlockStart() const          { return beats; }
    double beatsPerSample() const             { return bpm / 60.0 / sampleRate; }

    int samplesBeforeStart (int numSamples) const override
    {
        return running && position < 0 ? (int) juce::jmin ((juce::int64) numSamples, -position) : 0;
    }

    juce::Optional<PositionInfo> getPosition() const override
    {
        const auto seconds = (double) position / sampleRate;
        const bool playing = running && position >= 0;
        const int perBar = getBeatsPerBar();

        PositionInfo info;
        info.setBpm (bpm);
        info.setTimeSignature (TimeSignature { .numerator = perBar, .denominator = 4 });
        info.setTimeInSamples (position);
        info.setTimeInSeconds (seconds);
        info.setPpqPosition (beats);
        info.setPpqPositionOfLastBarStart (std::floor (beats / perBar) * perBar);
        info.setBarCount ((juce::int64) std::floor (beats / perBar));
        info.setIsPlaying (playing);
        info.setIsRecording (playing && controls.recording.load());
        info.setIsLooping (false);
        return info;
    }

private:
    double beatsAtSample (juce::int64 sample) const { return (double) sample * beatsPerSample(); }

    juce::int64 barLength() const { return (juce::int64) std::round (getBeatsPerBar() * 60.0 / bpm * sampleRate); }

    const TransportControls& controls;
    double sampleRate = 44100.0, bpm = 120.0;
    juce::int64 position = 0; // samples since playback started; negative during a count-in
    double beats = 0.0;       // beats since playback started, at the start of this block
    int blockLength = 0;
    double blockBeatsPerSample = 0.0; // the tempo and sample rate this block plays at
    bool running = false;
};
