#include "PatternPlayer.h"
#include <algorithm>
#include <tuple>
#include <utility>

using namespace juce;
using namespace pattern;

namespace
{
    constexpr int64 never = std::numeric_limits<int64>::max();

    // How far a step is delayed by swing, in steps. Swing delays every second step;
    // at 50% the steps are evenly spaced.
    double swingOffset (const Pattern& p, int step)
    {
        return step % 2 == 1 ? (jlimit (50, 80, p.swing) - 50) / 50.0 : 0.0;
    }

    // Steps from this one to the next trig that is on, or the pattern length if none is
    double untilNextTrig (const Pattern& p, int step)
    {
        for (int distance = 1; distance < p.length; ++distance)
            if (p.trigs[(size_t) ((step + distance) % p.length)].on)
                return distance;
        return p.length;
    }

    // How long a trig's retrigs go on, in steps: their own length, or up to the next trig
    double retrigSpan (const Pattern& p, int step)
    {
        const auto& retrig = p.trigs[(size_t) step].retrig;
        return retrig.length > 0.0 ? retrig.length : untilNextTrig (p, step);
    }
}

PatternPlayer::PatternPlayer (std::atomic<double>& t, const std::atomic<int>& s, std::atomic<uint64>& n)
    : tempo (t), scale (s), notesSent (n)
{
    decidedPass.fill (-1);
}

void PatternPlayer::setProject (const Project& p)
{
    for (size_t i = 0; i < p.patterns.size(); ++i)
        patternTempos[i] = p.patterns[i].bpm;
    firstInChain = p.chain.empty() ? -1 : p.chain.front();
    project.publish (std::make_unique<Project> (p));
}

double PatternPlayer::startingTempo() const
{
    const int chained = firstInChain.load();
    const int first = chained >= 0 ? chained : requestedPattern.load(); // as start() picks it
    return patternTempos[(size_t) jlimit (0, numPatterns - 1, first)].load();
}

void PatternPlayer::prepare (double newSampleRate)
{
    sampleRate = newSampleRate > 0.0 ? newSampleRate : 44100.0;
}

double PatternPlayer::samplesPerStep (const Pattern& p) const
{
    return sampleRate * 60.0 / blockTempo / 4.0 / speeds[jlimit (0, numSpeeds - 1, p.speedIndex)];
}

double PatternPlayer::stepsAt (int64 sampleInPattern) const
{
    return anchorSteps + (double) (sampleInPattern - anchorSample) / anchorSamplesPerStep;
}

int64 PatternPlayer::sampleOf (double steps) const
{
    return anchorSample + (int64) std::ceil ((steps - anchorSteps) * anchorSamplesPerStep - 1e-6);
}

//==============================================================================
void PatternPlayer::start()
{
    playing = project.acquire();
    now = 0;
    soundingNote = -1;
    started = true;
    chainPosition = -1;

    int first = seenRequest = requestedPattern.load();
    if (playing != nullptr && ! playing->chain.empty())
    {
        chainPosition = 0;
        first = playing->chain.front();
    }

    activate (first, 0);
}

void PatternPlayer::activate (int patternIndex, int64 atSample)
{
    active = jlimit (0, numPatterns - 1, patternIndex);
    activatedAt = atSample;
    anchorSample = 0;
    anchorSteps = 0.0;
    previousResult = false;
    decidedPass.fill (-1);

    playingPattern = active;
    // The request is now the pattern playing, unless the GUI has asked for another since
    // it was read: then that one stays, and is taken at the next change point
    int expected = seenRequest;
    requestedPattern.compare_exchange_strong (expected, active);
    currentPass = 1;

    if (playing != nullptr)
    {
        const auto& p = playing->patterns[(size_t) active];
        if (p.bpm > 0.0)
            tempo = tempo::clamp (p.bpm); // a pattern with its own tempo sets the GUI's tempo
        anchorSamplesPerStep = samplesPerStep (p);
    }
}

int PatternPlayer::nextPattern (bool advanceChain)
{
    // A pattern chosen in the GUI wins, and ends the chain
    const int requested = seenRequest = requestedPattern.load();
    if (requested != active)
    {
        if (advanceChain)
            chainPosition = -1;
        return requested;
    }

    if (playing != nullptr && ! playing->chain.empty())
    {
        // A chain made while playing starts with its first pattern
        const int current = chainPosition.load();
        const int position = current >= 0 ? (current + 1) % (int) playing->chain.size() : 0;
        if (advanceChain)
            chainPosition = position;
        return playing->chain[(size_t) position];
    }

    return active;
}

void PatternPlayer::render (MidiBuffer& midi, int numSamples, double bpm, int channel)
{
    blockTempo = tempo::clamp (bpm);
    numSegments = 0;
    playing = project.acquire();
    if (playing == nullptr || ! started)
        return;

    if (playing->chain.empty())
        chainPosition = -1; // so a chain built later starts from its first pattern

    const int64 blockStart = now, blockEnd = now + numSamples;

    for (int64 from = blockStart; from < blockEnd;)
    {
        const auto& p = playing->patterns[(size_t) active];

        // A tempo or speed change applies from here on, without moving the current position
        if (const double spsNow = samplesPerStep (p); ! exactlyEqual (spsNow, anchorSamplesPerStep))
        {
            anchorSteps = stepsAt (from - activatedAt);
            anchorSample = from - activatedAt;
            anchorSamplesPerStep = spsNow;
        }

        markSegment (from, p);

        // The pattern hands over at its next change point, if something else is due
        int64 boundary = never;
        if (nextPattern (false) != active || ! playing->chain.empty())
        {
            const double change = p.changeSteps();
            const double stepsNow = stepsAt (from - activatedAt);
            const double nextChange = (std::floor (stepsNow / change + 1e-9) + 1.0) * change;
            boundary = jmax (from + 1, activatedAt + sampleOf (nextChange));
        }

        const int64 to = jmin (blockEnd, boundary);
        collectEvents (p, from, to, boundary);
        playEvents (midi, blockStart, from, to, channel);
        from = to;

        if (to == boundary)
            activate (nextPattern (true), boundary);
    }

    now = blockEnd;

    const auto& p = playing->patterns[(size_t) active];
    const double steps = jmax (0.0, stepsAt (jmax ((int64) 0, blockEnd - 1 - activatedAt)));
    currentStep = (int) std::floor (steps) % p.length;
    currentPass = (int) std::floor (steps / p.length) + 1;
}

void PatternPlayer::markSegment (int64 from, const Pattern& p)
{
    const Segment segment { .from = from, .activatedAt = activatedAt, .anchorSample = anchorSample, .anchorSteps = anchorSteps,
                            .anchorSamplesPerStep = anchorSamplesPerStep, .pattern = active, .length = p.length };
    segments[(size_t) jmin (numSegments, (int) segments.size() - 1)] = segment;
    numSegments = jmin (numSegments + 1, (int) segments.size());
}

void PatternPlayer::collectEvents (const Pattern& p, int64 from, int64 to, int64 boundary)
{
    numEvents = 0;
    const int length = jlimit (1, maxSteps, p.length);

    // How far back a retrig can still be sounding from
    double longestRetrig = 0.0;
    for (int step = 0; step < length; ++step)
        if (const auto& t = p.trigs[(size_t) step]; t.on && t.retrig.on)
            longestRetrig = jmax (longestRetrig, retrigSpan (p, step));

    const double firstStep = stepsAt (from - activatedAt) - 2.0 - longestRetrig;
    const double lastStep = stepsAt (to - activatedAt) + 2.0;
    const double boundarySteps = boundary == never ? std::numeric_limits<double>::max() : stepsAt (boundary - activatedAt);

    const int firstPass = jmax (0, (int) std::floor (firstStep / length));
    const int lastPass = jmin (firstPass + 300, (int) std::floor (lastStep / length) + 1);

    for (int pass = firstPass; pass <= lastPass; ++pass)
    {
        for (int step = 0; step < length; ++step)
        {
            // A step at or after the change point belongs to the next pattern
            const double nominal = (double) pass * length + step;
            if (p.trigs[(size_t) step].on && nominal < boundarySteps)
                collectHits (p, step, pass, nominal, from, to);
        }
    }

    // In time order; at the same sample, in step order
    std::sort (events.begin(), events.begin() + numEvents, [] (const Event& a, const Event& b)
    {
        return std::tie (a.sample, a.pass, a.step, a.hit) < std::tie (b.sample, b.pass, b.step, b.hit);
    });
}

void PatternPlayer::collectHits (const Pattern& p, int step, int pass, double nominal, int64 from, int64 to)
{
    const auto& t = p.trigs[(size_t) step];
    const double onset = nominal + swingOffset (p, step) + t.nudge / 24.0;
    const double interval = retrigInterval (t.retrig.rateIndex);
    const double span = t.retrig.on ? retrigSpan (p, step) : 0.0;
    const int hits = t.retrig.on ? jmax (1, (int) std::ceil (span / interval - 1e-9)) : 1;

    for (int hit = 0; hit < hits; ++hit)
    {
        auto sample = activatedAt + sampleOf (onset + hit * interval);
        if (pass == 0 && sample < activatedAt)
            sample = activatedAt; // a first step nudged early plays at the start

        if (sample < from || sample >= to)
            continue;

        if (t.retrig.on)
            addEvent ({ .sample = sample, .step = step, .pass = pass, .hit = hit, .note = t.note, .velocity = (int) retrigVelocity (t.velocity, t.retrig.fade, hit * interval / span),
                        .length = t.length > 0.0 ? jmin (t.length, interval) : interval });
        else
            addEvent ({ .sample = sample, .step = step, .pass = pass, .hit = hit, .note = t.note, .velocity = t.velocity, .length = t.length });
    }
}

void PatternPlayer::addEvent (const Event& e)
{
    if (std::cmp_less (numEvents, events.size()))
        events[(size_t) numEvents++] = e;
    else
        droppedEvents.fetch_add (1, std::memory_order_relaxed); // logged by the engine
}

void PatternPlayer::playEvents (MidiBuffer& midi, int64 blockStart, int64 from, int64 to, int channel)
{
    const auto& p = playing->patterns[(size_t) active];
    const auto noteScale = notes::scaleFromInt (scale.load());

    for (int i = 0; i < numEvents; ++i)
    {
        const auto& e = events[(size_t) i];

        if (soundingNote >= 0 && soundingUntil <= e.sample)
            noteOff (midi, blockStart, jmax (from, soundingUntil), channel);

        // The trig decides once whether it plays; its retrigs follow that decision
        bool plays = false;
        if (e.hit == 0)
        {
            const auto& condition = p.trigs[(size_t) e.step].condition;
            if (condition.type == Condition::none)
            {
                plays = random.nextFloat() * 100.0f < (float) p.chance;
            }
            else
            {
                plays = evaluate (condition, { .pass = e.pass + 1, .fill = fill.load(), .previousResult = previousResult, .random = random.nextFloat() });
                if (updatesPrevious (condition.type))
                    previousResult = plays;
            }

            decidedPass[(size_t) e.step] = e.pass;
            decision[(size_t) e.step] = plays;
        }
        else
        {
            plays = decidedPass[(size_t) e.step] == e.pass && decision[(size_t) e.step];
        }

        if (! plays)
            continue;

        if (soundingNote >= 0)
            noteOff (midi, blockStart, e.sample, channel);

        soundingNote = notes::snap (e.note, noteScale, 0, notes::patternRange);
        midi.addEvent (MidiMessage::noteOn (channel, soundingNote, (uint8) jlimit (1, 127, e.velocity)), (int) (e.sample - blockStart));
        notesSent.fetch_add (1, std::memory_order_relaxed);
        soundingUntil = e.length > 0.0 ? e.sample + jmax ((int64) 1, (int64) std::ceil (e.length * anchorSamplesPerStep - 1e-6))
                                       : never;
    }

    if (soundingNote >= 0 && soundingUntil < to)
        noteOff (midi, blockStart, jmax (from, soundingUntil), channel);
}

void PatternPlayer::noteOff (MidiBuffer& midi, int64 blockStart, int64 at, int channel)
{
    midi.addEvent (MidiMessage::noteOff (channel, soundingNote), (int) (at - blockStart));
    soundingNote = -1;
}

PatternPlayer::Position PatternPlayer::positionOf (int sampleInBlock, int blockLength) const
{
    const int64 sample = now - blockLength + sampleInBlock;
    if (numSegments == 0)
        return { .pattern = active, .length = 16, .steps = 0.0 };

    // The last segment that had begun by that sample
    size_t index = 0;
    while (index + 1 < (size_t) numSegments && segments[index + 1].from <= sample)
        ++index;
    const auto& s = segments[index];
    const int64 inPattern = jmax ((int64) 0, sample - s.activatedAt);
    return { .pattern = s.pattern, .length = s.length, .steps = s.anchorSteps + (double) (inPattern - s.anchorSample) / s.anchorSamplesPerStep };
}

void PatternPlayer::stop (MidiBuffer& midi, int channel)
{
    if (soundingNote >= 0)
        midi.addEvent (MidiMessage::noteOff (channel, soundingNote), 0);

    soundingNote = -1;
    started = false;
    currentStep = -1;
    chainPosition = -1;
}
