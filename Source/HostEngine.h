#pragma once

#include <juce_audio_utils/juce_audio_utils.h>
#include "PluginScanner.h"
#include "SampleGuard.h"
#include "SimpleSequence.h"
#include "Pattern.h"
#include "PatternEditor.h"
#include "Realtime.h"

// Held by pointer, so a change to one of their headers rebuilds only the files that use them
class StepSequencer;
class Transport;
class Metronome;

// The audio side of MiniHost: the device, the known plugins and this graph:
//
//   sequencer --MIDI--> synth -> guard -> FX1 -> guard -> ... -> FX5 -> guard -> out
//   MIDI in   --MIDI--^
//
// Empty slots are left out of the wiring. Each guard is a SampleGuard.
// Call everything on the message thread.
class HostEngine final : public juce::ChangeBroadcaster,
                         private juce::ChangeListener,
                         private juce::Timer
{
public:
    static constexpr int numSlots = 6; // slot 0 holds the synth, 1 to 5 the effects
    static constexpr int synthSlot = 0;

    struct Options
    {
        juce::File dataDir = defaultDataDir(); // settings.xml, session.xml and minihost.log
        bool openAudioDevice = true;           // false: no device; drive the graph with renderOffline()
        double offlineSampleRate = 48000.0;
        int offlineBlockSize = 512;
    };

    static juce::File defaultDataDir();

    explicit HostEngine (Options);
    ~HostEngine() override;

    juce::AudioDeviceManager deviceManager;
    juce::AudioPluginFormatManager formatManager;
    juce::KnownPluginList knownPlugins;

    StepSequencer& sequencer()          { return *sequencerProcessor; }

    // The Simple sequencer's steps. Edit them here, then call simpleSequenceChanged()
    // so the audio thread plays the new version.
    simple::Sequence& simpleSequence()  { return simpleSteps; }
    const simple::Sequence& simpleSequence() const { return simpleSteps; }
    void simpleSequenceChanged();

    // The Pattern sequencer's patterns. Edit them here, then call patternsChanged()
    // so the audio thread plays the new version.
    pattern::Project& patternProject()  { return patterns; }
    const pattern::Project& patternProject() const { return patterns; }
    void patternsChanged();

    // Copy, paste, clear, temporary save and reload for the patterns above
    pattern::Editor& patternEditor()    { return patternEditing; }
    const Options& getOptions() const   { return options; }

    //==============================================================================
    // Slots. Loading is asynchronous; a later load or clear of the same slot wins.
    void loadPlugin (int slot, const juce::PluginDescription&, const juce::MemoryBlock& state = {}, bool bypassed = false);
    void clearSlot (int slot);
    bool isSlotEmpty (int slot) const   { return slots[(size_t) slot].node == nullptr; }
    bool isAnySlotLoading() const;
    juce::String getSlotName (int slot) const;    // empty when nothing is loaded
    juce::String getSlotProblem (int slot) const; // why the last load failed, or bad audio the plugin produced
    juce::uint64 getBadSampleCount (int slot) const; // NaN or infinite samples the plugin has produced
    void setBypassed (int slot, bool);
    bool isBypassed (int slot) const;

    // Editor windows belong to the engine because they must close before their plugin is removed
    void showEditor (int slot);
    void closeEditor (int slot);
    juce::DocumentWindow* getEditorWindow (int slot) const { return slots[(size_t) slot].editorWindow.get(); }

    //==============================================================================
    // Scanning
    void startScan (const juce::FileSearchPath& overridePaths = {});
    bool isScanning() const;
    juce::String getScanStatus() const;
    const RejectedPlugins& getRejected() const { return rejected; }
    void clearRejected(); // they're tested again on the next scan

    //==============================================================================
    // Audio
    juce::String getAudioStatus() const;
    bool isAudioRunning() const;
    // Offline mode only, with at most offlineBlockSize samples: the graph would split a
    // longer buffer, and its second part would see the first part's play head.
    // liveInput plays as if from a MIDI keyboard, at its sample positions.
    void renderOffline (juce::AudioBuffer<float>&, const juce::MidiBuffer& liveInput = {});
    int getNumConnections() const { return (int) graph.getConnections().size(); }
    bool isChainConnected() const; // the sequencer reaches a synth

    // Writes the notes recorded on the audio thread into the patterns. The engine's timer
    // calls it; the offline tests call it directly.
    void applyRecordedNotes();

    // Follows up a program change the sequencer took: logs it and ends the chain, as
    // choosing a pattern does. The timer calls it; the offline tests call it directly.
    void applyProgramChange();

    // A MIDI message as if from an enabled MIDI input device. For the GUI tests, which
    // have no MIDI hardware.
    void receiveMidi (juce::MidiMessage);

    Transport& transport()   { return *timeline; }
    Metronome& metronome()   { return *click; }

    //==============================================================================
    // The session (pattern, chain and plugin states) is saved on quit and restored on start
    void saveSession();
    void restoreSession();

    // The latest problem worth showing in the status bar, or empty
    juce::String getLastError() const { return lastError; }

    // Written by the audio thread
    struct Meter
    {
        std::atomic<juce::uint64> callbacks { 0 };
        std::atomic<float> peak { 0.0f };     // highest level since the last heartbeat
        std::atomic<float> peakEver { 0.0f }; // highest level since the tests last reset it
        std::atomic<juce::uint64> nonFiniteSamples { 0 };
        std::atomic<int> numOutputChannels { 0 };
        std::atomic<int> blockSize { 0 };
    };
    Meter meter;

private:
    struct Slot
    {
        juce::AudioProcessorGraph::Node::Ptr node, guardNode;
        SampleGuard* guard = nullptr;          // owned by guardNode
        juce::PluginDescription desc;          // what was loaded; the session stores this
        std::unique_ptr<juce::DocumentWindow> editorWindow;
        juce::String problem;
        juce::uint64 badSamplesReported = 0;
        int lastReportTick = -1000;
        bool loading = false;
        int generation = 0;                    // lets a newer load or clear win over an older async load
    };

    // Between the device and the graph player: measures the output and logs device events
    struct DeviceCallback final : public juce::AudioIODeviceCallback
    {
        DeviceCallback (juce::AudioProcessorPlayer& p, Meter& m) : player (p), meter (m) {}
        void audioDeviceIOCallbackWithContext (const float* const* in, int numIn, float* const* out, int numOut,
                                               int numSamples, const juce::AudioIODeviceCallbackContext&) override;
        void audioDeviceAboutToStart (juce::AudioIODevice*) override;
        void audioDeviceStopped() override;
        void audioDeviceError (const juce::String&) override;

        juce::AudioProcessorPlayer& player;
        Meter& meter;
        Transport* transport = nullptr; // set once by the engine, before the device opens
    };

    void openAudioDevice();
    void changeListenerCallback (juce::ChangeBroadcaster*) override;
    void timerCallback() override;
    void reportBadAudio();
    void reportPatternChanges();
    void reportCountIn();
    void logHeartbeat (bool stateChanged);
    void rebuildConnections();
    void connectAudio (juce::AudioProcessorGraph::NodeID from, juce::AudioProcessorGraph::NodeID to);
    void removeSlotNodes (int slot);
    void saveScanResults();
    juce::PluginDescription findInstalledPlugin (const juce::PluginDescription& saved) const;
    static juce::String slotLabel (int slot);
    static void cleanAndMeasure (Meter&, float* const* channels, int numChannels, int numSamples) MINIHOST_NONBLOCKING;

    Options options;
    std::shared_ptr<int> alive = std::make_shared<int> (0); // async callbacks check this before touching the engine

    juce::AudioProcessorGraph graph;
    juce::AudioProcessorPlayer player;
    std::unique_ptr<Transport> timeline; // the play head plugins see; made once the sequencer exists
    DeviceCallback deviceCallback { player, meter };
    juce::AudioProcessorGraph::Node::Ptr audioOutNode, midiInNode, sequencerNode, metronomeNode;
    Metronome* click = nullptr; // owned by the graph
    StepSequencer* sequencerProcessor = nullptr; // owned by the graph

    simple::Sequence simpleSteps = simple::Sequence::starter();
    pattern::Project patterns;
    pattern::Editor patternEditing;
    std::array<Slot, numSlots> slots;
    RejectedPlugins rejected;
    std::unique_ptr<juce::PropertiesFile> settings;
    std::unique_ptr<ScanThread> scanThread;
    juce::String lastError;

    int timerTicks = 0, pendingLoads = 0;
    int loggedPlayingPattern = -1;
    bool loggedCountingIn = false;
    juce::uint64 loggedDroppedEvents = 0;
    juce::uint64 callbacksAtLastHeartbeat = 0, notesAtLastHeartbeat = 0, blocksAtLastCheck = 0;
    bool wasPlaying = false, audioWasRunning = false;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (HostEngine)
};
