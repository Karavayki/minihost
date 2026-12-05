#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include "StepSequencer.h"
#include <map>

// Plays the synth from the computer keyboard, laid out like a piano as in trackers:
//
//   lower octave:  Z S X D C V G B H N J M ,   = C3 .. C4
//   upper octave:  Q 2 W 3 E R 5 T 6 Y 7 U I   = C4 .. C5
//
// moved by the sequencer's transpose setting. Holding a key holds the note. Notes go to
// the sequencer node, which passes them to the synth and records them when recording.
class ComputerKeyboard
{
public:
    explicit ComputerKeyboard (StepSequencer& s) : seq (s) {}

    // Semitones above C3 that a key plays, or -1 if it isn't a note key
    static int semitoneOf (juce::juce_wchar key);
    static bool isNoteKey (juce::juce_wchar key) { return semitoneOf (key) >= 0; }

    // Compares the note keys held on the real keyboard with the notes sounding, and
    // starts or ends notes to match. Keys pressed with Ctrl or Alt are shortcuts and
    // start no notes. Call it from keyStateChanged().
    bool update();

    // Starts or ends the note of one key. update() uses these; so do the tests,
    // which can't hold real keys down. Return true if the key is a note key.
    bool press (juce::juce_wchar key);
    bool release (juce::juce_wchar key);
    void releaseAll();

    int velocity = 100;

private:
    StepSequencer& seq;
    std::map<juce::juce_wchar, int> sounding; // key -> note it started
};
