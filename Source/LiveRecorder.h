#pragma once

#include <juce_core/juce_core.h>
#include "Pattern.h"
#include <array>
#include <vector>

// Live recording, audio-thread side. The sequencer node reports each note played while
// recording; the recorder works out the step and nudge and queues the note, without
// locks, for the message thread, which writes it into the pattern
// (HostEngine::applyRecordedNotes). Releasing the key queues the note's length.
class LiveRecorder
{
public:
    struct Note
    {
        int pattern = 0, step = 0, nudge = 0, note = 60, velocity = 100;
        double length = 1.0;   // in steps
        bool released = false; // true: sets the length of the note recorded on that step
    };

    //==============================================================================
    // Audio thread
    void noteOn (int pattern, double stepsIntoPattern, int patternLength, int note, int velocity, bool quantize)
    {
        const auto place = pattern::placeNote (stepsIntoPattern, patternLength, quantize);
        push ({ .pattern = pattern, .step = place.step, .nudge = place.nudge, .note = note, .velocity = velocity, .length = 1.0, .released = false });
        held[(size_t) (note & 127)] = { .down = true, .pattern = pattern, .step = place.step, .startSteps = stepsIntoPattern };
    }

    void noteOff (int pattern, double stepsIntoPattern, int note)
    {
        auto& h = held[(size_t) (note & 127)];
        if (! h.down)
            return;

        h.down = false;
        const double length = stepsIntoPattern - h.startSteps;
        if (h.pattern == pattern && length > 0.0) // across a pattern change the length is unknown; keep 1 step
            push ({ .pattern = pattern, .step = h.step, .nudge = 0, .note = note, .velocity = 0, .length = pattern::nearestLength (length), .released = true });
    }

    void forgetHeldNotes()
    {
        for (auto& h : held)
            h.down = false;
    }

    //==============================================================================
    // Message thread: the queued notes, oldest first
    std::vector<Note> takeAll()
    {
        const auto scope = fifo.read (fifo.getNumReady());
        std::vector<Note> notes;
        notes.reserve ((size_t) (scope.blockSize1 + scope.blockSize2));
        scope.forEach ([&] (int index) { notes.push_back (queue[(size_t) index]); });
        return notes;
    }

    std::atomic<juce::uint64> overflows { 0 }; // notes lost because the queue was full

private:
    void push (const Note& n)
    {
        const auto scope = fifo.write (1);
        if (scope.blockSize1 > 0)
            queue[(size_t) scope.startIndex1] = n;
        else
            overflows.fetch_add (1, std::memory_order_relaxed);
    }

    static constexpr int capacity = 512;
    juce::AbstractFifo fifo { capacity };
    std::array<Note, capacity> queue;

    struct Held
    {
        bool down = false;
        int pattern = 0, step = 0;
        double startSteps = 0.0;
    };
    std::array<Held, 128> held;
};
