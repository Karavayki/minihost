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

void StepSequencer::play()
{
    if (mode.load() == (int) Mode::pattern)
        if (const double patternTempo = patternSequencer->startingTempo(); patternTempo > 0.0)
            bpm = tempo::clamp (patternTempo);
    playing = true;
}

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
    const int channel = getMidiChannel();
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
    const bool run = timeline->isRunning();
    const double blockTempo = timeline->getTempo();

    if (! run)
    {
        if (wasPlaying)
            stopPlaying (midi, channel, clock);
        return;
    }

    const auto wanted = mode.load() == (int) Mode::pattern ? Mode::pattern : Mode::simple;
    int startAt = 0; // where in this block playback starts, after a count-in
    if (! wasPlaying)
    {
        const auto startsAt = startPlaying (midi, numSamples, wanted, clock);
        if (! startsAt.has_value())
            return; // still counting in
        startAt = *startsAt;
    }

    const int played = numSamples - startAt;
    grid.beginBlock (blockTempo);
    addClockTicks (midi, startAt, played, clock);
    const int activeFrom = renderSequencers (midi, startAt, played, switchPoint (wanted, played), wanted, blockTempo, channel);
    grid.endBlock (played);
    currentStep = player().getCurrentStep();

    if (recording.load() && activeMode == Mode::pattern)
        record (startAt + activeFrom, played - activeFrom);
}

void StepSequencer::stopPlaying (juce::MidiBuffer& midi, int channel, bool clock)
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

std::optional<int> StepSequencer::startPlaying (juce::MidiBuffer& midi, int numSamples, Mode wanted, bool clock)
{
    const int startAt = timeline->samplesBeforeStart (numSamples);
    if (startAt >= numSamples)
        return std::nullopt;

    wasPlaying = true;
    activeMode = wanted;
    grid.start();
    nextTick = 0;
    player().start();
    if (clock)
        midi.addEvent (juce::MidiMessage::midiStart(), startAt);
    return startAt;
}

// A switch of sequencer waits for the next beat, so the new one starts on the grid.
// Returns where in the played part it happens: `played` if not in this block.
int StepSequencer::switchPoint (Mode wanted, int played) const
{
    if (wanted == activeMode)
        return played;
    const juce::int64 blockStart = grid.getBlockStart();
    const auto nextBeat = grid.firstPointAtOrAfter (blockStart, 1.0);
    return (int) juce::jlimit ((juce::int64) 0, (juce::int64) played, nextBeat.sample - blockStart);
}

// Clock ticks go in before the notes, so at any sample they come first
void StepSequencer::addClockTicks (juce::MidiBuffer& midi, int startAt, int played, bool clock)
{
    const juce::int64 blockStart = grid.getBlockStart();
    for (;;)
    {
        const auto at = juce::jmax ((juce::int64) 0, grid.sampleAt ((double) nextTick / ticksPerBeat) - blockStart);
        if (at >= played)
            break;
        if (clock)
            midi.addEvent (juce::MidiMessage::midiClock(), startAt + (int) at);
        ++nextTick;
    }
}

// The active player up to the switch point; there, it ends its notes and the wanted one
// starts. Returns where in the played part the player active at the end took over.
int StepSequencer::renderSequencers (juce::MidiBuffer& midi, int startAt, int played, int switchAt,
                                     Mode wanted, double blockTempo, int channel)
{
    renderPlayer (midi, startAt, switchAt, blockTempo, channel);
    if (switchAt >= played)
        return 0;

    rendered.clear();
    player().stop (rendered, channel);
    midi.addEvents (rendered, 0, -1, startAt + switchAt);
    activeMode = wanted;
    player().start();
    renderPlayer (midi, startAt + switchAt, played - switchAt, blockTempo, channel);
    return switchAt;
}

void StepSequencer::renderPlayer (juce::MidiBuffer& midi, int offset, int length, double blockTempo, int channel)
{
    if (length <= 0)
        return;
    rendered.clear();
    player().render (rendered, length, blockTempo, channel);
    // Known exception to "no allocation on the audio thread": the graph's MIDI buffer holds about
    // 85 events, and this call grows it for a denser block (see docs/coding-standards.md)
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
