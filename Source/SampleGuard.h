#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
#include "Realtime.h"

// Sits after each plugin in the chain. A NaN or infinite sample from one plugin
// can get stuck in the feedback path of a later delay or reverb and silence
// everything after it, so such samples are replaced with 0 here and counted.
class SampleGuard final : public juce::AudioProcessor
{
public:
    SampleGuard()
        : AudioProcessor (BusesProperties().withInput ("In", juce::AudioChannelSet::stereo())
                                           .withOutput ("Out", juce::AudioChannelSet::stereo()))
    {
    }

    std::atomic<juce::uint64> badSamples { 0 };

    using juce::AudioProcessor::processBlock; // the double-precision version stays the base class's


    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) MINIHOST_NONBLOCKING override
    {
        juce::uint64 bad = 0;
        for (int ch = 0; ch < buffer.getNumChannels(); ++ch)
        {
            auto* samples = buffer.getWritePointer (ch);
            for (int i = 0; i < buffer.getNumSamples(); ++i)
            {
                if (! std::isfinite (samples[i]))
                {
                    samples[i] = 0.0f;
                    ++bad;
                }
            }
        }

        if (bad > 0)
            badSamples.fetch_add (bad, std::memory_order_relaxed);
    }

    const juce::String getName() const override              { return "Sample guard"; }
    void prepareToPlay (double, int) override                 {}
    void releaseResources() override                          {}
    double getTailLengthSeconds() const override              { return 0.0; }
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
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (SampleGuard)
};
