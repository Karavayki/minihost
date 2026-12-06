#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
#include <algorithm>

// Test-runs plugins in helper processes before MiniHost offers them.
//
// Several helpers (MiniHost --validate ...) run side by side, one per CPU core,
// each taking its share of the plugins one after another. For
// each it creates two fresh instances, at 48 kHz / 512 and at 44.1 kHz / 256,
// plays about a second of notes into instruments or a sine into effects,
// checks the output for NaN and infinity, saves and restores the plugin's
// state, and deletes the instance. If the helper crashes or stops reporting,
// the plugin it was on is marked crashed or hung, and a new helper continues
// with the next plugin.
struct ValidationOutcome
{
    juce::String status; // "ok", "crashed", "hung", "load-failed" or "nan"
    juce::String detail;
    bool isOk() const { return status == "ok"; }
};

class PluginValidator
{
public:
    using Progress = std::function<void (int index, int total, const juce::String& name)>;

    // Keyed by PluginDescription::createIdentifierString(). Plugins that weren't
    // reached because shouldExit() turned true are missing from the result.
    static std::map<juce::String, ValidationOutcome> validate (const juce::Array<juce::PluginDescription>&,
                                                               const std::function<bool()>& shouldExit,
                                                               const Progress&);

    static inline std::atomic<int> perPluginTimeoutMs { 15000 };
    static inline std::atomic<int> startupTimeoutMs { 60000 };
    static inline std::atomic<int> numHelpers { 0 }; // helpers running side by side; 0 means one per CPU core, up to 8
};

// Plugins that failed validation, with the reason. They're removed from the
// plugin list and skipped by later scans until the list is cleared.
// Thread-safe: the scan thread adds to it.
class RejectedPlugins
{
public:
    struct Entry { juce::String id, name, format, reason; };

    bool contains (const juce::String& id) const
    {
        const juce::ScopedLock sl (lock);
        return std::ranges::any_of (entries, [&id] (const Entry& e) { return e.id == id; });
    }

    void add (const juce::PluginDescription& d, const juce::String& reason)
    {
        const juce::ScopedLock sl (lock);
        const auto id = d.createIdentifierString();
        for (auto& e : entries)
        {
            if (e.id == id)
            {
                e.reason = reason;
                return;
            }
        }
        entries.push_back ({ id, d.name, d.pluginFormatName, reason });
    }

    std::vector<Entry> getAll() const { const juce::ScopedLock sl (lock); return entries; }
    int size() const                  { const juce::ScopedLock sl (lock); return (int) entries.size(); }
    void clear()                      { const juce::ScopedLock sl (lock); entries.clear(); }

    std::unique_ptr<juce::XmlElement> toXml() const
    {
        auto xml = std::make_unique<juce::XmlElement> ("REJECTED");
        for (auto& e : getAll())
        {
            auto* child = xml->createNewChildElement ("P");
            child->setAttribute ("id", e.id);
            child->setAttribute ("name", e.name);
            child->setAttribute ("format", e.format);
            child->setAttribute ("reason", e.reason);
        }
        return xml;
    }

    void fromXml (const juce::XmlElement& xml)
    {
        const juce::ScopedLock sl (lock);
        entries.clear();
        for (auto* child : xml.getChildWithTagNameIterator ("P"))
            entries.push_back ({ child->getStringAttribute ("id"), child->getStringAttribute ("name"),
                                 child->getStringAttribute ("format"), child->getStringAttribute ("reason") });
    }

private:
    juce::CriticalSection lock;
    std::vector<Entry> entries;
};

// Asks for stereo on the plugin's main buses and keeps its default layout if it
// refuses. The host uses this too, so plugins are tested the way they'll run.
inline bool requestStereoLayout (juce::AudioPluginInstance& plugin)
{
    auto layout = plugin.getBusesLayout();
    if (! layout.inputBuses.isEmpty())  layout.inputBuses.getReference (0)  = juce::AudioChannelSet::stereo();
    if (! layout.outputBuses.isEmpty()) layout.outputBuses.getReference (0) = juce::AudioChannelSet::stereo();
    return plugin.setBusesLayout (layout);
}

// Entry point of the --validate helper process. Returns its exit code.
int runValidateChild (const juce::StringArray& args);

// For helper processes: make Linux kill this process when its parent dies, so a
// crashed or killed MiniHost (or test run) can't leave a hung helper behind.
// Linux ties this to the thread that started the helper, so that thread must
// wait for the helper to finish, as the scanner and validator do.
void exitWithParent();
