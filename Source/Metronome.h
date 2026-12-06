#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
#include "Transport.h"
#include "Realtime.h"

// The click. A graph node mixed straight into the output, after the plugin chain.
// It clicks on every beat of the transport, including the count-in, with a higher,
// louder click on the first beat of each bar.
class Metronome final : public juce::AudioProcessor
{
public:
    explicit Metronome (const Transport& t)
        : AudioProcessor (BusesProperties().withOutput ("Out", juce::AudioChannelSet::stereo())), transport (t)
    {
    }

    std::atomic<bool> enabled { false };
    std::atomic<float> volume { 0.5f };   // 0..1
    std::atomic<juce::uint64> clicks { 0 }, accents { 0 }; // counted for the log and the tests

    void prepareToPlay (double newSampleRate, int) override
    {
        sampleRate = newSampleRate > 0.0 ? newSampleRate : 44100.0;
        decayPerSample = std::exp (-1.0 / (0.012 * sampleRate)); // 12 ms
    }

    void releaseResources() override {}

    using juce::AudioProcessor::processBlock; // the double-precision version stays the base class's

    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) MINIHOST_NONBLOCKING override
    {
        buffer.clear();
        const bool running = transport.isRunning();
        const bool on = running && enabled.load();
        const int perBar = juce::jlimit (1, 16, transport.beatsPerBar.load());
        const double beatsPerSample = transport.beatsPerSample();
        double beat = transport.beatsAtBlockStart();
        const auto gain = juce::jlimit (0.0f, 1.0f, volume.load());

        if (! running)
            lastBeat = notStarted;

        for (int i = 0; i < buffer.getNumSamples(); ++i, beat += beatsPerSample)
        {
            // A click starts on the first sample of each beat. Comparing whole beat numbers,
            // not distances, means rounding can't sound one beat twice.
            const auto beatNumber = (juce::int64) std::floor (beat + 1.0e-7);
            if (running && beatNumber != lastBeat)
            {
                lastBeat = beatNumber;
                if (on)
                    startClick (((beatNumber % perBar) + perBar) % perBar == 0);
            }

            if (level > 1.0e-4)
            {
                const auto sample = nextSample() * gain;
                for (int ch = 0; ch < buffer.getNumChannels(); ++ch)
                    buffer.setSample (ch, i, sample);
            }
        }
    }

    const juce::String getName() const override              { return "Metronome"; }
    double getTailLengthSeconds() const override              { return 0.1; }
    bool acceptsMidi() const override                         { return false; }
    bool producesMidi() const override                        { return false; }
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
    // The first beat of each bar is accented: higher and louder
    void startClick (bool accent)
    {
        frequency = accent ? 1760.0 : 1320.0;
        level = accent ? 1.0 : 0.6;
        phase = 0.0;
        clicks.fetch_add (1, std::memory_order_relaxed);
        if (accent)
            accents.fetch_add (1, std::memory_order_relaxed);
    }

    // A decaying sine
    float nextSample()
    {
        const auto sample = (float) (std::sin (phase) * level);
        phase += juce::MathConstants<double>::twoPi * frequency / sampleRate;
        level *= decayPerSample;
        return sample;
    }

    const Transport& transport;
    double sampleRate = 44100.0, decayPerSample = 0.99;
    double phase = 0.0, frequency = 1320.0, level = 0.0;
    static constexpr juce::int64 notStarted = std::numeric_limits<juce::int64>::min();
    juce::int64 lastBeat = notStarted;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (Metronome)
};
