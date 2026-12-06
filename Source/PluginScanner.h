#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
#include "PluginValidator.h"

// Finds the plugins in one file without putting the calling process at risk.
//  - VST3: a helper process (MiniHost --scan-one ...) loads the file and reports
//    what's in it. If it crashes or takes longer than timeoutMs, only the helper
//    dies, and JUCE blacklists the file.
//  - LV2: plugins are described by .ttl metadata, which is read in this process
//    without loading any plugin code.
class PluginFileScanner final : public juce::KnownPluginList::CustomScanner
{
public:
    bool findPluginTypesFor (juce::AudioPluginFormat&, juce::OwnedArray<juce::PluginDescription>& result,
                             const juce::String& fileOrIdentifier) override;
    void scanFinished() override;

    static inline std::atomic<int> timeoutMs { 30000 };

private:
    bool scanVst3InHelper (juce::AudioPluginFormat&, juce::OwnedArray<juce::PluginDescription>&, const juce::String& file);
    bool readLv2Metadata (juce::OwnedArray<juce::PluginDescription>&, const juce::String& bundle);

    // JUCE asks once per plugin, but LV2 metadata comes per bundle, so bundles are cached for the scan
    std::unique_ptr<juce::AudioPluginFormat> lv2;
    std::map<juce::String, juce::Array<juce::PluginDescription>> lv2Bundles;
};

// Scans the standard VST3 and LV2 folders in the background, then test-runs
// every plugin it hasn't seen before (see PluginValidator). Plugins that fail
// are removed from the list and added to the rejected list.
class ScanThread final : public juce::Thread
{
public:
    struct Callbacks
    {
        std::function<void()> saveResults; // on the scan thread, before the scan counts as finished
        std::function<void()> finished;    // on the message thread, afterwards
    };

    // overridePaths: scan these folders instead of the standard ones (VST3 only; used by tests)
    ScanThread (juce::AudioPluginFormatManager&, juce::KnownPluginList&, RejectedPlugins&,
                juce::File deadMansPedal, const juce::FileSearchPath& overridePaths, Callbacks);
    ~ScanThread() override;

    juce::String getStatus() const;

private:
    void run() override;
    juce::StringArray scanFiles();
    void testNewPlugins (const juce::StringArray& knownBefore, int& rejectedCount, int& untested);
    void setStatus (const juce::String&);

    juce::AudioPluginFormatManager& formats;
    juce::KnownPluginList& list;
    RejectedPlugins& rejected;
    juce::File deadMansPedal;
    juce::FileSearchPath overridePaths;
    Callbacks callbacks;

    mutable juce::CriticalSection statusLock;
    juce::String status;
};

// Entry point of the --scan-one helper process. Returns its exit code.
int runScanOneChild (const juce::StringArray& args);
