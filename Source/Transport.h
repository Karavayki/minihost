#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
#include "StepSequencer.h"

// The play head every plugin sees: tempo, 4/4 time, the position in beats and
// whether MiniHost is playing. Tempo-synced plugins (delays, LFOs, arpeggiators)
// read it. Position 0 is where the sequencer starts step 1.
//
// advance() runs on the audio thread at the start of each block, before the
// graph; getPosition() is called by plugins on that same thread while it renders.
class Transport final : public juce::AudioPlayHead
{
public:
    explicit Transport (const StepSequencer& s) : sequencer (s) {}

    void setSampleRate (double newRate) { sampleRate = newRate > 0.0 ? newRate : 44100.0; }

    void advance (int numSamples)
    {
        const bool shouldPlay = sequencer.playing.load();
        if (shouldPlay && ! playing)
            position = 0;
        else if (playing)
            position += blockLength;

        playing = shouldPlay;
        blockLength = numSamples;
        bpm = juce::jlimit (20.0, 300.0, sequencer.bpm.load());
    }

    juce::Optional<PositionInfo> getPosition() const override
    {
        const auto seconds = (double) position / sampleRate;
        const auto beats = seconds * bpm / 60.0;

        PositionInfo info;
        info.setBpm (bpm);
        info.setTimeSignature (TimeSignature { 4, 4 });
        info.setTimeInSamples (position);
        info.setTimeInSeconds (seconds);
        info.setPpqPosition (beats);
        info.setPpqPositionOfLastBarStart (std::floor (beats / 4.0) * 4.0);
        info.setBarCount ((juce::int64) std::floor (beats / 4.0));
        info.setIsPlaying (playing);
        info.setIsRecording (false);
        info.setIsLooping (false);
        return info;
    }

private:
    const StepSequencer& sequencer;
    double sampleRate = 44100.0, bpm = 120.0;
    juce::int64 position = 0;
    int blockLength = 0;
    bool playing = false;
};
