#pragma once

#include <juce_core/juce_core.h>

// Logging for the app, its helper processes and the tests.
//
// Lines go to stderr and to a file, flushed one at a time so a crash loses
// nothing. Each line has a timestamp, the process id and the thread name.
// Don't log from the audio thread: writing takes a lock and does file I/O.
// Audio-thread state reaches the log through atomic counters instead.
namespace mlog
{
    // An empty file means stderr only. The stall watchdog only makes sense in a process with a UI.
    void init (const juce::File& file, bool startStallWatchdog);
    void shutdown();

    void write (const char* level, const juce::String& message);
    inline void info  (const juce::String& m) { write ("INFO ", m); }
    inline void warn  (const juce::String& m) { write ("WARN ", m); }
    inline void error (const juce::String& m) { write ("ERROR", m); }

    // What the process is doing right now. Stall and crash reports include it.
    void setActivity (const juce::String&);
    juce::String getActivity();

    // Call this regularly on the message thread. If the calls stop for 1.5 s,
    // the watchdog logs a UI stall, and logs again when the UI recovers.
    void messageThreadTick();

    // Stalls seen by the watchdog. VST3 plugins must load on the UI thread, so a slow
    // plugin can stall it; those stalls are counted apart from the rest.
    int getStallCount (bool includePluginLoads = true);
    void resetStallCount();

    // For tests: exit the process if the UI stays frozen this long, rather
    // than leaving it hanging until the test runner's timeout.
    void setAbortAfterStallMs (int milliseconds);
}
