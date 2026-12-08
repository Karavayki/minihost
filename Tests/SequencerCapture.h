#pragma once

// Runs a StepSequencer without an audio device and records the MIDI it sends, each
// event with its position in samples from the start, for the sequencer unit tests.

#include "StepSequencer.h"
#include "Transport.h"
#include "TestHelpers.h"
#include <juce_audio_basics/juce_audio_basics.h>
#include <functional>
#include <vector>

namespace capture
{
    using juce::int64;

    struct Event
    {
        enum class Kind { on, off, allOff, clock, start, stop, other };
        using enum Kind;

        int64 position = 0;
        Kind kind = other;
        int note = 0, velocity = 0, channel = 0;

        bool operator== (const Event&) const = default;
    };

    inline juce::String describe (const Event& e)
    {
        static const char* const kinds[] = { "on", "off", "allOff", "clock", "start", "stop", "other" };
        return juce::String (e.position) + ":" + kinds[(size_t) e.kind] + "(" + juce::String (e.note) + "," + juce::String (e.velocity)
             + ",ch" + juce::String (e.channel) + ")";
    }

    // Runs the sequencer for totalSamples in blocks of nextBlockSize() samples and
    // returns every MIDI event it produced, with its position from the start.
    inline std::vector<Event> render (StepSequencer& seq, int64 totalSamples, const std::function<int()>& nextBlockSize,
                                      double sampleRate = 48000.0, bool* producedAudio = nullptr)
    {
        seq.prepareToPlay (sampleRate, 4096);
        std::vector<Event> events;
        juce::AudioBuffer<float> buffer;

        for (int64 position = 0; position < totalSamples;)
        {
            const int n = (int) juce::jmin ((int64) juce::jmax (1, nextBlockSize()), totalSamples - position); // never 0: it would not advance
            buffer.setSize (2, n, false, false, true);
            buffer.clear();
            buffer.setSample (0, 0, 1.0f); // input the sequencer must throw away
            auto midi = testutil::presizedMidiBuffer();

            seq.processBlock (buffer, midi);

            if (producedAudio != nullptr && buffer.getMagnitude (0, n) > 0.0f)
                *producedAudio = true;

            for (const auto meta : midi)
            {
                const auto m = meta.getMessage();
                // Only note events carry a note and a velocity; every other kind has zeros
                Event e { .position = position + meta.samplePosition, .kind = Event::other };
                if (m.isNoteOn())             e = { .position = e.position, .kind = Event::on, .note = m.getNoteNumber(), .velocity = m.getVelocity(), .channel = m.getChannel() };
                else if (m.isNoteOff())       e = { .position = e.position, .kind = Event::off, .note = m.getNoteNumber(), .velocity = 0, .channel = m.getChannel() };
                else if (m.isAllNotesOff())   e.kind = Event::allOff, e.channel = m.getChannel();
                else if (m.isMidiClock())     e.kind = Event::clock;
                else if (m.isMidiStart())     e.kind = Event::start;
                else if (m.isMidiStop())      e.kind = Event::stop;
                events.push_back (e);
            }

            position += n;
        }

        return events;
    }

    inline std::function<int()> blocksOf (int n) { return [n] { return n; }; }

    // Blocks of n samples for a sequencer that follows a transport, as the engine's does:
    // the transport advances before each block
    inline std::function<int()> blocksOf (int n, Transport& transport)
    {
        return [n, &transport] { transport.advance (n); return n; };
    }

    inline std::vector<Event> only (Event::Kind kind, const std::vector<Event>& events)
    {
        std::vector<Event> result;
        for (const auto& e : events)
            if (e.kind == kind)
                result.push_back (e);
        return result;
    }
}
