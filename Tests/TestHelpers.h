#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_events/juce_events.h>

#include <utility>
#include "Log.h"

namespace testutil
{
    // A MIDI buffer with room for a block's events, so handing it to the audio thread never
    // allocates there (RealtimeSanitizer checks this)
    inline juce::MidiBuffer presizedMidiBuffer()
    {
        juce::MidiBuffer midi;
        midi.ensureSize (4096);
        return midi;
    }

    // This run's output folder (set with --out)
    juce::File& outDir();

    // The checks that have failed so far in this run, so a section can tell whether its own
    // expectations held before it saves anything for later runs
    int numFailuresSoFar();

    // A run that skipped part of itself, as quick mode does, says what it skipped here. The
    // runner then exits 77 if everything else passed, and ctest shows "Skipped", not "Passed".
    void notePartialRun (const juce::String& what);

    // An empty folder inside outDir()
    inline juce::File freshDir (const juce::String& name)
    {
        auto dir = outDir().getChildFile (name);
        dir.deleteRecursively();
        dir.createDirectory();
        return dir;
    }

    // How long the message thread took to handle a single message while a test pumped it
    struct PumpStats
    {
        int maxGapMs = 0;     // excluding plugin instantiation
        int maxLoadGapMs = 0; // while a plugin was instantiating (VST3 plugins must load on the UI thread)
    };

    // Runs the message loop until done() is true or the time is up. A long gap
    // between iterations means one message blocked the UI for that long.
    inline bool pumpUntil (const std::function<bool()>& done, int timeoutMs, PumpStats* stats = nullptr,
                           const std::function<void()>& eachIteration = {})
    {
        auto* messageManager = juce::MessageManager::getInstance();
        const auto start = juce::Time::getMillisecondCounter();

        for (;;)
        {
            if (done())
                return true;
            if (std::cmp_greater (juce::Time::getMillisecondCounter() - start, timeoutMs))
                return false;

            const auto activity = mlog::getActivity();
            const auto before = juce::Time::getMillisecondCounter();
            messageManager->runDispatchLoopUntil (10);
            const int gap = (int) (juce::Time::getMillisecondCounter() - before);

            if (gap > 250)
                mlog::warn ("test: one UI message took " + juce::String (gap) + " ms, while: " + activity);

            if (stats != nullptr)
            {
                auto& worst = activity.startsWith ("loading plugin") ? stats->maxLoadGapMs : stats->maxGapMs;
                worst = juce::jmax (worst, gap);
            }

            if (eachIteration)
                eachIteration();
        }
    }

    inline void pumpFor (int ms, PumpStats* stats = nullptr, const std::function<void()>& eachIteration = {})
    {
        pumpUntil ([] { return false; }, ms, stats, eachIteration);
    }

    inline void mergeStats (PumpStats& into, const PumpStats& from)
    {
        into.maxGapMs = juce::jmax (into.maxGapMs, from.maxGapMs);
        into.maxLoadGapMs = juce::jmax (into.maxLoadGapMs, from.maxLoadGapMs);
    }

    inline bool hasDisplay()
    {
        return juce::SystemStats::getEnvironmentVariable ("DISPLAY", "").isNotEmpty()
            || juce::SystemStats::getEnvironmentVariable ("WAYLAND_DISPLAY", "").isNotEmpty();
    }

    // The first of the preferred plugins that's installed (VST3 before LV2), or any plugin of that kind
    inline std::optional<juce::PluginDescription> pickPlugin (const juce::KnownPluginList& list, bool instrument,
                                                              const juce::StringArray& preferred, bool allowAny = true)
    {
        const auto types = list.getTypes();
        for (const auto& name : preferred)
            for (const auto* format : { "VST3", "LV2" })
                for (const auto& d : types)
                    if (d.isInstrument == instrument && d.pluginFormatName == format && d.name.equalsIgnoreCase (name))
                        return d;

        if (allowAny)
            for (const auto& d : types)
                if (d.isInstrument == instrument)
                    return d;

        return std::nullopt;
    }

    const inline juce::StringArray& preferredSynths()
    {
        const static juce::StringArray names { "Nekobi", "Kars" };
        return names;
    }

    const inline juce::StringArray& preferredEffects()
    {
        const static juce::StringArray names { "ZamDelay", "ZamVerb", "ZamCompX2", "ZaMaximX2" };
        return names;
    }

    // True in a sanitizer build, which runs several times slower than a normal one
    constexpr bool sanitizedBuild()
    {
#if defined (__SANITIZE_ADDRESS__) || defined (__SANITIZE_THREAD__)
        return true;
#elif defined (__has_feature)
  #if __has_feature (address_sanitizer) || __has_feature (thread_sanitizer)
        return true;
  #else
        return false;
  #endif
#else
        return false;
#endif
    }

    // A wall-clock limit, stretched in sanitizer builds so it measures the code, not the sanitizer
    constexpr int timeLimitMs (int normalMs) { return sanitizedBuild() ? 3 * normalMs : normalMs; }

    // An environment variable that switches something on: set, and not 0 or false
    inline bool envFlag (const char* name)
    {
        const auto value = juce::SystemStats::getEnvironmentVariable (name, "").trim();
        return value.isNotEmpty() && value != "0" && ! value.equalsIgnoreCase ("false");
    }

    // MINIHOST_QUICK_TESTS=1: the integration and GUI suites skip scanning every installed
    // plugin, which is most of their time, and use the plugin list the last full scan saved.
    // Without a saved list, or with one older than the plugin folders, the full scan runs
    // anyway. Run without it before a release, and after changing the scanner or plugin loading.
    inline bool quickTests() { return envFlag ("MINIHOST_QUICK_TESTS"); }

    // Where a full scan saves its plugin list for quick runs. Each suite keeps its own:
    // the integration suite scans the broken test plugins and the GUI suite doesn't.
    inline juce::File savedScan()
    {
        return outDir().getChildFile ("last-full-scan.xml");
    }

    // The newest change anywhere under a plugin folder: a plugin installed, removed or
    // replaced, even inside a bundle, where only the files below it change
    inline juce::Time newestChange (const juce::File& folder)
    {
        auto newest = folder.getLastModificationTime();
        for (const auto& entry : juce::RangedDirectoryIterator (folder, true, "*", juce::File::findFilesAndDirectories))
            newest = juce::jmax (newest, entry.getModificationTime());
        return newest;
    }

    // The folders the scanner looks in: the usual ones, and any that the VST3_PATH and
    // LV2_PATH variables add
    inline juce::Array<juce::File> pluginFolders()
    {
        const auto home = juce::File::getSpecialLocation (juce::File::userHomeDirectory);
        juce::Array<juce::File> folders { home.getChildFile (".vst3"), home.getChildFile (".lv2"), juce::File ("/usr/lib/vst3"),
                                          juce::File ("/usr/lib/lv2"), juce::File ("/usr/local/lib/vst3"),
                                          juce::File ("/usr/local/lib/lv2") };
        for (const auto* variable : { "VST3_PATH", "LV2_PATH" })
            for (const auto& path : juce::StringArray::fromTokens (juce::SystemStats::getEnvironmentVariable (variable, ""), ":", ""))
                if (path.isNotEmpty())
                    folders.addIfNotAlreadyThere (juce::File (path));
        return folders;
    }

    // True if a quick run should skip the scans. It says so in the log, and the run
    // reports itself as partial, so ctest doesn't show it as a full pass.
    inline bool skipFullScan (juce::UnitTest& test)
    {
        if (! quickTests())
            return false;
        if (! savedScan().existsAsFile())
        {
            test.logMessage ("    MINIHOST_QUICK_TESTS is set, but no full scan has been saved yet: scanning");
            return false;
        }
        const auto savedAt = savedScan().getLastModificationTime();
        for (const auto& folder : pluginFolders())
            if (folder.isDirectory() && newestChange (folder) > savedAt)
            {
                test.logMessage ("    MINIHOST_QUICK_TESTS is set, but " + folder.getFullPathName()
                                 + " changed after the last full scan: scanning");
                return false;
            }
        test.logMessage ("    MINIHOST_QUICK_TESTS is set: using the plugin list from the last full scan ("
                         + savedAt.toString (true, true) + ")");
        notePartialRun (test.getName() + ": the scan and the scanner's own checks were skipped (quick mode)");
        return true;
    }

    // Set by the sanitizer and coverage test presets: tests that would try every installed
    // plugin use only the preferred ones, so a third-party plugin's own crash or leak doesn't
    // fail a run that checks MiniHost's code
    inline bool knownGoodPluginsOnly() { return envFlag ("MINIHOST_KNOWN_GOOD_PLUGINS_ONLY"); }

    inline bool isKnownGood (const juce::PluginDescription& d)
    {
        return preferredSynths().contains (d.name) || preferredEffects().contains (d.name);
    }
}
