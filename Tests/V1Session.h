#pragma once

#include "Notes.h"
#include <juce_core/juce_core.h>
#include <array>
#include <utility>
#include <vector>

// Tests/fixtures/session-v1.0.0.xml, saved by the MiniHost 1.0.0 app itself, and what it holds.
// The tempo, gate, channel and scale, and every step's switch, note and velocity, differ from a
// new session's, and each listed plugin setting from that plugin's default, so a check fails if
// one of them isn't restored. Only ZamDelay is bypassed, the one bypass that differs from a
// freshly loaded plugin's.
namespace v1session
{
    inline juce::File file()
    {
        return juce::File (MINIHOST_SOURCE_DIR).getChildFile ("Tests/fixtures/session-v1.0.0.xml");
    }

    constexpr double bpm = 97.0;
    constexpr double gate = 0.35;
    constexpr int midiChannel = 3;
    constexpr notes::Scale scale = notes::Scale::whiteKeys;

    struct Step
    {
        bool on;
        int note, velocity;
        int played; // what the C major / A minor scale makes of the note
    };

    constexpr std::array<Step, 8> steps { {
        { false, 36, 120, 36 },  // C1
        { true,  61,  45, 60 },  // C#3 plays C3
        { false, 44,  90, 43 },  // G#1 plays G1
        { true,  70,  70, 69 },  // A#3 plays A3
        { false, 52,  30, 52 },  // E2
        { true,  79, 110, 79 },  // G4
        { false, 50,  80, 50 },  // D2
        { false, 84,  64, 84 },  // C5
    } };

    // The plugins in slots 0 to 2, and the settings changed from their defaults,
    // named and written as the plugins store them
    struct Plugin
    {
        juce::String name;
        bool bypassed;
        std::vector<std::pair<juce::String, juce::String>> changedParameters;
    };

    inline const std::array<Plugin, 3> plugins { {
        { "Nekobi",   false, { { "cutoff", "63" }, { "waveform", "1" } } },
        { "ZamDelay", true,  { { "time", "333" }, { "drywet", "0.25" } } },
        { "ZamComp",  false, { { "thr", "-18" }, { "rat", "2" } } },
    } };
}
