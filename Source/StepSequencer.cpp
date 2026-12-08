#include "StepSequencer.h"
#include "PatternPlayer.h"
#include "SimplePlayer.h"
#include <algorithm>

StepSequencer::StepSequencer()
    : AudioProcessor (BusesProperties()), // MIDI in and out, no audio
      simpleSequencer (std::make_unique<SimplePlayer> (scale, notesSent)),
      patternSequencer (std::make_unique<PatternPlayer> (bpm, scale, notesSent))
{
    live.ensureSize (4096);
    rendered.ensureSize (4096);
    kept.ensureSize (4096);
}

StepSequencer::~StepSequencer() = default;

SimplePlayer& StepSequencer::simplePlayer()   { return *simpleSequencer; }
PatternPlayer& StepSequencer::patternPlayer() { return *patternSequencer; }

//==============================================================================
void StepSequencer::prepareToPlay (double newSampleRate, int)
{
    sampleRate = newSampleRate > 0 ? newSampleRate : 44100.0;
    keyboard.clear();
    grid.prepare (sampleRate);
    simpleSequencer->prepare (sampleRate);
    patternSequencer->prepare (sampleRate);
}

void StepSequencer::processBlock (juce::AudioBuffer<float>& audio, juce::MidiBuffer& midi) MINIHOST_NONBLOCKING
{
    audio.clear();
    blocksProcessed.fetch_add (1, std::memory_order_relaxed);

    const int numSamples = audio.getNumSamples();
    if (numSamples <= 0)
        return; // nothing to place events in; the keyboard queue waits for the next block
    const int channel = juce::jlimit (1, 16, midiChannel.load());
    const bool clock = sendMidiClock.load();
    readPlayHead();

    // Live notes always reach the synth, playing or not
    live.clear();
    live.addEvents (midi, 0, numSamples, 0);
    // Always drained: with Keys off nothing new is queued, but the note-offs that turning
    // Keys off queues for held keys must still reach the synth
    keyboard.popInto (live, numSamples, sampleRate, juce::Time::getMillisecondCounterHiRes());
    takeProgramChanges();
    midi.clear();
    midi.addEvents (live, 0, numSamples, 0);

    // Play and the tempo hold for the whole block. With a transport they are the ones it
    // latched, so the play head, the count-in and the steps agree.
    const bool run = timeline != nullptr ? timeline->isRunning() : playing.load();
    const double blockTempo = timeline != nullptr ? timeline->getTempo() : tempo::clamp (bpm.load());

    if (! run)
    {
        if (wasPlaying)
        {
            // The sequencer's ends go first, so a live note at sample 0 isn't silenced by them
            rendered.clear();
            player().stop (rendered, channel);
            rendered.addEvent (juce::MidiMessage::allNotesOff (channel), 0);
            if (clock)
                rendered.addEvent (juce::MidiMessage::midiStop(), 0);
            rendered.addEvents (midi, 0, -1, 0);
            // Copied back, not swapped: a swap would trade our reserved buffer for the
            // graph's smaller one, and a busy block could then allocate
            midi.clear();
            midi.addEvents (rendered, 0, -1, 0);
            wasPlaying = false;
            currentStep = -1;
            recorder.forgetHeldNotes();
        }
        return;
    }

    const auto wanted = mode.load() == (int) Mode::pattern ? Mode::pattern : Mode::simple;
    int startAt = 0; // where in this block playback starts, after a count-in
    if (! wasPlaying)
    {
        startAt = timeline != nullptr ? timeline->samplesBeforeStart (numSamples) : 0;
        if (startAt >= numSamples)
            return; // still counting in

        wasPlaying = true;
        activeMode = wanted;
        grid.start();
        nextTick = 0;
        player().start();
        if (clock)
            midi.addEvent (juce::MidiMessage::midiStart(), startAt);
    }

    const int played = numSamples - startAt;
    grid.beginBlock (blockTempo);
    const juce::int64 blockStart = grid.getBlockStart();

    // A switch of sequencer waits for the next beat, so the new one starts on the grid
    int switchAt = played;
    if (wanted != activeMode)
    {
        const double nextBeat = std::ceil (grid.beatsAt (blockStart) - 1e-9);
        switchAt = (int) juce::jlimit ((juce::int64) 0, (juce::int64) played, grid.sampleAt (nextBeat) - blockStart);
    }

    // Clock ticks first, so at any sample they come before the notes
    for (;;)
    {
        const auto at = juce::jmax ((juce::int64) 0, grid.sampleAt ((double) nextTick / ticksPerBeat) - blockStart);
        if (at >= played)
            break;
        if (clock)
            midi.addEvent (juce::MidiMessage::midiClock(), startAt + (int) at);
        ++nextTick;
    }

    renderPlayer (midi, startAt, switchAt, blockTempo, channel);
    int activeFrom = 0; // where in the played part the active player took over
    if (switchAt < played)
    {
        rendered.clear();
        player().stop (rendered, channel);
        midi.addEvents (rendered, 0, -1, startAt + switchAt);
        activeMode = wanted;
        player().start();
        renderPlayer (midi, startAt + switchAt, played - switchAt, blockTempo, channel);
        activeFrom = switchAt;
    }
    grid.endBlock (played);
    currentStep = player().getCurrentStep();

    if (recording.load() && activeMode == Mode::pattern)
        record (startAt + activeFrom, played - activeFrom);
}

void StepSequencer::renderPlayer (juce::MidiBuffer& midi, int offset, int length, double blockTempo, int channel)
{
    if (length <= 0)
        return;
    rendered.clear();
    player().render (rendered, length, blockTempo, channel);
    midi.addEvents (rendered, 0, length, offset);
}

void StepSequencer::record (int startAt, int played)
{
    const bool onGrid = quantizeRecording.load();
    for (const auto meta : live)
    {
        if (meta.samplePosition < startAt)
            continue; // played during the count-in

        const auto m = meta.getMessage();
        if (! m.isNoteOnOrOff())
            continue;

        const auto at = patternSequencer->positionOf (meta.samplePosition - startAt, played);
        if (m.isNoteOn())
            recorder.noteOn (at.pattern, at.steps, at.length, m.getNoteNumber(), m.getVelocity(), onGrid);
        else
            recorder.noteOff (at.pattern, at.steps, m.getNoteNumber());
    }
}

void StepSequencer::readPlayHead()
{
    if (auto* host = getPlayHead())
    {
        if (const auto info = host->getPosition())
        {
            playHeadBpm = info->getBpm().orFallback (0.0);
            playHeadBeats = info->getPpqPosition().orFallback (-1.0);
            playHeadPlaying = info->getIsPlaying();
        }
    }
}

bool StepSequencer::isOurProgramChange (const juce::MidiMessage& m) const
{
    const int listen = programChangeChannel.load();
    return listen != programChangeOff && m.isProgramChange() && (listen == programChangeAnyChannel || m.getChannel() == listen);
}

void StepSequencer::takeProgramChanges()
{
    if (std::ranges::none_of (live, [this] (const auto& meta) { return isOurProgramChange (meta.getMessage()); }))
        return; // the usual block: nothing to take, nothing copied

    kept.clear();
    for (const auto meta : live)
    {
        const auto m = meta.getMessage();
        if (! isOurProgramChange (m))
        {
            kept.addEvent (m, meta.samplePosition);
            continue;
        }

        const int program = m.getProgramChangeNumber();
        if (program < pattern::numPatterns)
            patternSequencer->requestedPattern = program; // the player takes it at the change point, as a click would
        lastProgramChange = program;
        programChanges.fetch_add (1, std::memory_order_relaxed);
    }
    live.swapWith (kept);
}

NotePlayer& StepSequencer::player()
{
    if (activeMode == Mode::pattern)
        return *patternSequencer;
    return *simpleSequencer;
}
