#pragma once

#include <juce_audio_basics/juce_audio_basics.h>
#include <algorithm>
#include <array>
#include <atomic>

// Notes from the computer keyboard, handed from the message thread to the audio thread
// without locks. Each note carries the time it was played, and the audio thread places
// it as far before the end of its block as the note is old. Notes keep their spacing
// and arrive one block late, as with juce::MidiMessageCollector, which takes a lock on
// both threads.
class KeyboardQueue
{
public:
    static constexpr int capacity = 256; // notes waiting for the audio thread

    //==============================================================================
    // Message thread: a note played at timeMs on Time::getMillisecondCounterHiRes()'s
    // clock. A note that doesn't fit in the queue is counted in dropped.
    void push (const juce::MidiMessage& note, double timeMs)
    {
        jassert (note.isNoteOnOrOff());

        const auto scope = fifo.write (1);
        if (scope.blockSize1 == 0)
        {
            dropped.fetch_add (1, std::memory_order_relaxed);
            return;
        }

        auto& event = events[(size_t) scope.startIndex1];
        event.size = std::min (note.getRawDataSize(), (int) event.bytes.size());
        std::copy_n (note.getRawData(), event.size, event.bytes.begin());
        event.timeMs = timeMs;
    }

    std::atomic<juce::uint64> dropped { 0 };

    //==============================================================================
    // Audio thread: moves the queued notes into a block of numSamples that ends at
    // nowMs. Notes older than the block go on its first sample, in the order played.
    void popInto (juce::MidiBuffer& block, int numSamples, double sampleRate, double nowMs)
    {
        const auto scope = fifo.read (fifo.getNumReady());
        scope.forEach ([&] (int index)
        {
            const auto& event = events[(size_t) index];
            const auto age = juce::roundToInt ((nowMs - event.timeMs) * 0.001 * sampleRate);
            block.addEvent (event.bytes.data(), event.size, juce::jlimit (0, numSamples - 1, numSamples - age));
        });
    }

    // Audio thread, or while the audio thread is stopped: forgets the queued notes
    void clear()
    {
        fifo.read (fifo.getNumReady());
    }

private:
    struct Event
    {
        std::array<juce::uint8, 3> bytes {};
        int size = 0;
        double timeMs = 0.0;
    };

    juce::AbstractFifo fifo { capacity };
    std::array<Event, capacity> events {};
};
