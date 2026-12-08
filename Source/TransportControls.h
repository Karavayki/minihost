#pragma once

#include <atomic>

// The settings the GUI changes that start, stop and time playback. The transport reads
// them at the start of each block and the sequencer is where they live, so the transport
// depends on these three and not on the whole sequencer.
struct TransportControls
{
    std::atomic<bool> playing { false };
    std::atomic<double> bpm { 120.0 };    // also set by the audio thread when a pattern with its own tempo starts
    std::atomic<bool> recording { false }; // record live notes into the playing pattern
};
