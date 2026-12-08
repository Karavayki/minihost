#include "SimplePlayer.h"

using namespace juce;

SimplePlayer::SimplePlayer (const std::atomic<int>& s, std::atomic<uint64>& sent)
    : scale (s), notesSent (sent)
{
    sequence.publish (std::make_unique<simple::Sequence>());
}

void SimplePlayer::setSequence (const simple::Sequence& s)
{
    sequence.publish (std::make_unique<simple::Sequence> (s));
}

void SimplePlayer::prepare (double sampleRate)
{
    grid.prepare (sampleRate);
}

void SimplePlayer::start()
{
    grid.start();
    stepBeat = nextStepBeat = noteOffBeat = 0.0;
    nextStepAt = noteOffAt = 0;
    stepStarted = false;
    playhead = {};
    soundingNote = -1;
    sliding = false;
}

void SimplePlayer::render (MidiBuffer& midi, int numSamples, double bpm, int channel)
{
    blockSequence = sequence.acquire();
    grid.beginBlock (bpm);
    const double stepBeats = 1.0 / simple::stepsPerBeat (blockSequence->resolution);

    // The tempo or the step length may have changed since the last block. A shorter
    // step length can put grid points behind us; the next step is the first one ahead.
    if (stepStarted)
    {
        scheduleNextStep (stepBeats);
        if (nextStepAt < grid.getBlockStart())
        {
            const auto point = grid.firstPointAtOrAfter (grid.getBlockStart(), stepBeats);
            nextStepBeat = point.beats;
            nextStepAt = point.sample;
        }
    }
    noteOffAt = grid.sampleAt (noteOffBeat);

    const int64 blockStart = grid.getBlockStart();
    for (int i = 0; i < numSamples; ++i)
    {
        const int64 sample = blockStart + i;
        if (sample >= nextStepAt)
            startStep (midi, i, channel, stepBeats);

        if (soundingNote >= 0 && ! sliding && sample >= noteOffAt)
            endNote (midi, i, channel);
    }

    grid.endBlock (numSamples);
}

void SimplePlayer::scheduleNextStep (double stepBeats)
{
    nextStepBeat = BeatGrid::nextMultiple (stepBeat, stepBeats);
    nextStepAt = grid.sampleAt (nextStepBeat);
}

// Moves the playhead on, then plays the step it lands on. A note held by a slide ends
// just after the next note starts, so the two overlap and a mono synth glides; if the
// next note has the same pitch, the held note carries on into it.
void SimplePlayer::startStep (MidiBuffer& midi, int at, int channel, double stepBeats)
{
    const auto& s = *blockSequence;
    stepBeat = nextStepBeat;
    stepStarted = true;
    scheduleNextStep (stepBeats);

    if (const int jump = jumpTo.exchange (noJump); isPositiveAndBelow (jump, s.length))
        playhead = { .step = jump, .backwards = false };
    else
        playhead = simple::next (s, playhead, random.nextFloat());

    const bool plays = playhead.step >= 0 && s.steps[(size_t) playhead.step].on;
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
    noteOffBeat = stepBeat + (nextStepBeat - stepBeat) * jlimit (simple::shortestGate, simple::longestGate, step.gateLength);
    noteOffAt = grid.sampleAt (noteOffBeat);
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
    playhead = {}; // jumpTo stays: a step chosen while stopping is where Play starts
}
