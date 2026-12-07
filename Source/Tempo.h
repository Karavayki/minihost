#pragma once

#include <juce_core/juce_core.h>
#include <cmath>

// The tempo range all of MiniHost uses, in BPM
namespace tempo
{
    constexpr double slowest = 20.0, fastest = 300.0, standard = 120.0;

    // bpm within the range; anything that isn't a finite number gives the standard tempo
    inline double clamp (double bpm)
    {
        return std::isfinite (bpm) ? juce::jlimit (slowest, fastest, bpm) : standard;
    }
}
