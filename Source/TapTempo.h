#pragma once

#include "Tempo.h"
#include <juce_core/juce_core.h>
#include <optional>
#include <vector>

// Tap tempo: after four taps the tempo is the average of the intervals, and it keeps
// updating as you carry on tapping. A pause of two seconds starts a new count.
class TapTempo
{
public:
    static constexpr int tapsNeeded = 4;
    static constexpr size_t tapsAveraged = 8;
    static constexpr double restartAfterMs = 2000.0;

    // timeMs: when the tap happened. Returns the tempo once there are enough taps.
    std::optional<double> tap (double timeMs)
    {
        if (! taps.empty() && timeMs - taps.back() > restartAfterMs)
            taps.clear();

        taps.push_back (timeMs);
        if (taps.size() > tapsAveraged)
            taps.erase (taps.begin());

        if ((int) taps.size() < tapsNeeded)
            return std::nullopt;

        const double averageMs = (taps.back() - taps.front()) / (double) (taps.size() - 1);
        return juce::jlimit (tempo::slowest, tempo::fastest, 60000.0 / averageMs);
    }

    int tapsSoFar() const { return (int) taps.size(); }

private:
    std::vector<double> taps;
};
