#pragma once

#include "Tempo.h"
#include <juce_core/juce_core.h>
#include <cmath>

// Where the beats fall, counted in samples since playback started. The tempo changes
// only at the start of a block, and a change keeps the beats already counted, so the
// MIDI clock and the steps stay on one grid at any block size and through any number of
// tempo changes. The Transport counts the play head's beats by the same rule, block by
// block, because its count-in runs before sample 0. Audio thread only.
class BeatGrid
{
public:
    void prepare (double newSampleRate) { sampleRate = newSampleRate > 0.0 ? newSampleRate : 44100.0; }

    // Beat 0 is at sample 0, which is the first sample of the next block
    void start()
    {
        blockStart = anchorSample = 0;
        anchorBeats = 0.0;
    }

    // Before each block: the tempo the block plays at
    void beginBlock (double bpm)
    {
        if (const double perSample = tempo::clamp (bpm) / 60.0 / sampleRate; ! juce::exactlyEqual (perSample, beatsPerSample))
        {
            anchorBeats = beatsAt (blockStart);
            anchorSample = blockStart;
            beatsPerSample = perSample;
        }
    }

    // After each block, with its length
    void endBlock (int numSamples) { blockStart += numSamples; }

    juce::int64 getBlockStart() const { return blockStart; }

    double beatsAt (juce::int64 sample) const { return anchorBeats + (double) (sample - anchorSample) * beatsPerSample; }

    // The first sample at or after a beat position
    juce::int64 sampleAt (double beats) const
    {
        return anchorSample + (juce::int64) std::ceil ((beats - anchorBeats) / beatsPerSample - 1e-6);
    }

    struct Point
    {
        double beats = 0.0;
        juce::int64 sample = 0;
    };

    // The first multiple of `length` beats whose sample is `sample` or later: the next grid
    // point a player has not passed when a block starts there. A point between samples
    // belongs to the sample after it, so it is judged by sampleAt(), never by comparing
    // beats, where rounding could put it a hair on either side.
    Point firstPointAtOrAfter (juce::int64 sample, double length) const
    {
        auto index = (juce::int64) std::floor (beatsAt (sample) / length) - 1; // a point surely before
        while (sampleAt ((double) index * length) < sample)
            ++index;
        const double beats = (double) index * length;
        return { .beats = beats, .sample = sampleAt (beats) };
    }

    // The first multiple of `length` beats after `beats`: where a step that started at
    // `beats` ends, on the grid of steps that are `length` long
    static double nextMultiple (double beats, double length)
    {
        return (std::floor (beats / length + 1e-9) + 1.0) * length;
    }

private:
    double sampleRate = 44100.0;
    double beatsPerSample = tempo::standard / 60.0 / 44100.0;
    juce::int64 blockStart = 0, anchorSample = 0; // samples since playback started
    double anchorBeats = 0.0;                      // the beat at anchorSample
};
