#include "SimplePlayer.h"

using namespace juce;

SimplePlayer::SimplePlayer (const std::atomic<double>& t, const std::atomic<int>& s, std::atomic<uint64>& sent)
    : tempo (t), scale (s), notesSent (sent)
{
    sequence.publish (std::make_unique<simple::Sequence>());
}

void SimplePlayer::setSequence (const simple::Sequence& s)
{
    sequence.publish (std::make_unique<simple::Sequence> (s));
}

void SimplePlayer::prepare (double newSampleRate)
{
    sampleRate = newSampleRate;
}

void SimplePlayer::start()
{
    position = 0.0;
    nextStepAt = 0.0;
    playhead = {};
    soundingNote = -1;
    sliding = false;
}

void SimplePlayer::render (MidiBuffer& midi, int numSamples, int channel)
{
    playing = sequence.acquire();
    const double samplesPerStep = sampleRate * 60.0 / jlimit (20.0, 300.0, tempo.load())
                                / simple::stepsPerBeat (playing->resolution);

    for (int i = 0; i < numSamples; ++i, position += 1.0)
    {
        if (position >= nextStepAt)
        {
            startStep (midi, i, channel, samplesPerStep);
            nextStepAt += samplesPerStep;
        }

        if (soundingNote >= 0 && ! sliding && position >= noteOffAt)
            endNote (midi, i, channel);
    }
}

// Moves the playhead on, then plays the step it lands on. A note held by a slide ends
// just after the next note starts, so the two overlap and a mono synth glides; if the
// next note has the same pitch, the held note carries on into it.
void SimplePlayer::startStep (MidiBuffer& midi, int at, int channel, double samplesPerStep)
{
    const auto& s = *playing;

    if (const int jump = jumpTo.exchange (noJump); isPositiveAndBelow (jump, s.length))
        playhead = { .step = jump, .backwards = false };
    else
        playhead = simple::next (s, playhead, random.nextFloat());

    const bool plays = playhead.step >= 0 && s.steps[(size_t) playhead.step].gate;
    const int note = plays ? s.playedNote (playhead.step, notes::scaleFromInt (scale.load())) : -1;

    if (soundingNote >= 0 && ! sliding)
        endNote (midi, at, channel); // at a gate of 100%, the note-off comes first

    if (! plays)
    {
        if (soundingNote >= 0)
            endNote (midi, at, channel); // a slide into a rest ends here
        return;
    }

    const auto& step = s.steps[(size_t) playhead.step];
    if (note != soundingNote)
    {
        const int held = soundingNote;
        midi.addEvent (MidiMessage::noteOn (channel, note, (uint8) jlimit (1, 127, step.velocity)), at);
        notesSent.fetch_add (1, std::memory_order_relaxed);
        if (held >= 0)
            midi.addEvent (MidiMessage::noteOff (channel, held), at);
        soundingNote = note;
    }

    sliding = step.slide;
    noteOffAt = position + samplesPerStep * jlimit (simple::shortestGate, simple::longestGate, step.gateLength);
}

void SimplePlayer::endNote (MidiBuffer& midi, int at, int channel)
{
    midi.addEvent (MidiMessage::noteOff (channel, soundingNote), at);
    soundingNote = -1;
    sliding = false;
}

void SimplePlayer::stop (MidiBuffer& midi, int channel)
{
    if (soundingNote >= 0)
        endNote (midi, 0, channel);
    playhead = {};
    jumpTo = noJump;
}
