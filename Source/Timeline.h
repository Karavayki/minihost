#pragma once

#include "TransportControls.h"
#include "Tempo.h"

// The part of the transport the sequencer node needs: whether it runs, and at what
// tempo, as latched once at the start of the block, so the play head, the MIDI clock
// and the steps all see the same values. During a count-in the transport is running
// but playback hasn't started; the sequencer starts its first step exactly where the
// count-in ends, which can be part-way through a block.
class Timeline
{
public:
    virtual ~Timeline() = default;

    // Playing or counting in
    virtual bool isRunning() const = 0;

    // This block's tempo in BPM, within the tempo limits
    virtual double getTempo() const = 0;

    // How many samples at the start of the current block come before playback starts
    // (0 when already playing, numSamples when the whole block is still count-in)
    virtual int samplesBeforeStart (int numSamples) const = 0;
};

// The timeline of a sequencer that has no transport: Play and the tempo as the controls
// say now, and no count-in, so playback starts at once.
class FreeRunningTimeline final : public Timeline
{
public:
    explicit FreeRunningTimeline (const TransportControls& c) : controls (c) {}

    bool isRunning() const override                 { return controls.playing.load(); }
    double getTempo() const override                { return tempo::clamp (controls.bpm.load()); }
    int samplesBeforeStart (int) const override     { return 0; }

private:
    const TransportControls& controls;
};
