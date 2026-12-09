#include "HostEngine.h"
#include "ToolWindow.h"
#include "Log.h"
#include "SessionValues.h"
#include "Tempo.h"
#include "PatternPlayer.h"
#include "SimplePlayer.h"
#include "Metronome.h"
#include "StepSequencer.h"
#include "Transport.h"
#include <algorithm>

using namespace juce;
using NodeID = AudioProcessorGraph::NodeID;
using UpdateKind = AudioProcessorGraph::UpdateKind;

namespace
{
    String toDb (float gain)
    {
        return gain > 0.0f ? String (Decibels::gainToDecibels (gain), 1) + " dB" : String ("-inf dB");
    }

    // "1 plugin", "3 plugins"
    String countOf (int64 n, const String& noun)
    {
        return String (n) + " " + noun + (n == 1 ? "" : "s");
    }
}

//==============================================================================
File HostEngine::defaultDataDir()
{
    return File::getSpecialLocation (File::userApplicationDataDirectory).getChildFile ("MiniHost");
}

String HostEngine::slotLabel (int slot)
{
    return slot == synthSlot ? String ("Synth") : "FX " + String (slot);
}

HostEngine::HostEngine (Options o) : options (std::move (o))
{
    options.dataDir.createDirectory();
    mlog::info ("engine: data folder " + options.dataDir.getFullPathName()
                + (options.openAudioDevice ? String() : " (offline, no audio device)"));

    addDefaultFormatsToManager (formatManager);

    PropertiesFile::Options fileOptions;
    fileOptions.applicationName = "MiniHost";
    fileOptions.storageFormat = PropertiesFile::storeAsXML;
    settings = std::make_unique<PropertiesFile> (options.dataDir.getChildFile ("settings.xml"), fileOptions);

    if (auto xml = settings->getXmlValue ("pluginList"))
        knownPlugins.recreateFromXml (*xml);
    if (auto xml = settings->getXmlValue ("rejectedPlugins"))
        rejected.fromXml (*xml);
    mlog::info ("engine: " + String (knownPlugins.getNumTypes()) + " known plugins, " + String (rejected.size()) + " rejected");

    knownPlugins.setCustomScanner (std::make_unique<PluginFileScanner>());
    knownPlugins.addChangeListener (this);

    using IO = AudioProcessorGraph::AudioGraphIOProcessor;
    audioOutNode = graph.addNode (std::make_unique<IO> (IO::audioOutputNode));
    midiInNode = graph.addNode (std::make_unique<IO> (IO::midiInputNode));

    auto seq = std::make_unique<StepSequencer>();
    sequencerProcessor = seq.get();
    sequencerNode = graph.addNode (std::move (seq));
    sequencerProcessor->simplePlayer().setSequence (simpleSteps);
    sequencerProcessor->patternPlayer().setProject (patterns);

    // The graph hands this play head to every plugin. Without it JUCE's player
    // supplies one with no tempo or bar position, so tempo-synced plugins can't follow.
    timeline = std::make_unique<Transport> (*sequencerProcessor);
    timeline->setSampleRate (options.offlineSampleRate);
    graph.setPlayHead (timeline.get());
    sequencerProcessor->setTimeline (timeline.get());
    deviceCallback.transport = timeline.get();

    auto metronomeProcessor = std::make_unique<Metronome> (*timeline);
    click = metronomeProcessor.get();
    metronomeNode = graph.addNode (std::move (metronomeProcessor));

    if (options.openAudioDevice)
    {
        openAudioDevice();
    }
    else
    {
        graph.setPlayConfigDetails (0, 2, options.offlineSampleRate, options.offlineBlockSize);
        graph.prepareToPlay (options.offlineSampleRate, options.offlineBlockSize);
    }

    rebuildConnections();
    startTimer (100);
}

HostEngine::~HostEngine()
{
    stopTimer();
    scanThread.reset(); // stops a running scan, which still saves what it found
    alive.reset();

    deviceManager.removeChangeListener (this);
    knownPlugins.removeChangeListener (this);

    for (auto& s : slots)
        s.editorWindow.reset(); // editors go before their plugins

    if (options.openAudioDevice)
    {
        deviceManager.removeMidiInputDeviceCallback ({}, &player);
        deviceManager.removeAudioCallback (&deviceCallback);
        player.setProcessor (nullptr);
        deviceManager.closeAudioDevice();
    }
    else
    {
        graph.releaseResources();
    }

    graph.clear();
    graph.setPlayHead (nullptr);
    mlog::info ("engine: shut down");
}

void HostEngine::openAudioDevice()
{
    for (auto* type : deviceManager.getAvailableDeviceTypes())
    {
        type->scanForDevices();
        mlog::info ("audio: " + type->getTypeName() + " outputs: " + type->getDeviceNames (false).joinIntoString (" | "));
    }

    const auto saved = settings->getXmlValue ("audioDevice");
    if (const auto error = deviceManager.initialise (0, 2, saved.get(), true); error.isNotEmpty())
    {
        lastError = "Audio device: " + error;
        mlog::error ("audio: " + error);
    }

    player.setProcessor (&graph);
    deviceManager.addAudioCallback (&deviceCallback);
    deviceManager.addMidiInputDeviceCallback ({}, &player); // every enabled MIDI input
    deviceManager.addChangeListener (this);

    if (deviceManager.getCurrentAudioDevice() == nullptr)
        mlog::error ("audio: no output device is open. Choose one in Audio settings.");
}

void HostEngine::changeListenerCallback (ChangeBroadcaster* source)
{
    if (source == &knownPlugins)
    {
        if (! isScanning()) // a scan changes the list once per plugin; it notifies once when done
            sendChangeMessage();
    }
    else if (source == &deviceManager)
    {
        if (auto xml = deviceManager.createStateXml())
        {
            settings->setValue ("audioDevice", xml.get());
            settings->saveIfNeeded();
        }

        mlog::info ("audio: settings changed: " + getAudioStatus());
        rebuildConnections(); // the number of output channels may have changed
        sendChangeMessage();
    }
}

//==============================================================================
// Audio thread: no locks, no allocation, no logging.
void HostEngine::cleanAndMeasure (Meter& m, float* const* channels, int numChannels, int numSamples) MINIHOST_NONBLOCKING
{
    float peak = 0.0f;
    uint64 bad = 0;

    for (int ch = 0; ch < numChannels; ++ch)
    {
        if (auto* samples = channels[ch])
        {
            for (int i = 0; i < numSamples; ++i)
            {
                if (std::isfinite (samples[i]))
                {
                    peak = jmax (peak, std::abs (samples[i]));
                }
                else
                {
                    samples[i] = 0.0f; // never send NaN or infinity to the sound card
                    ++bad;
                }
            }
        }
    }

    if (bad > 0)
        m.nonFiniteSamples.fetch_add (bad, std::memory_order_relaxed);

    for (auto* target : { &m.peak, &m.peakEver })
    {
        auto previous = target->load (std::memory_order_relaxed);
        while (peak > previous && ! target->compare_exchange_weak (previous, peak, std::memory_order_relaxed)) {}
    }
}

void HostEngine::DeviceCallback::audioDeviceIOCallbackWithContext (const float* const* in, int numIn,
                                                                   float* const* out, int numOut, int numSamples,
                                                                   const AudioIODeviceCallbackContext& context)
{
    transport->advance (numSamples);
    player.audioDeviceIOCallbackWithContext (in, numIn, out, numOut, numSamples, context);
    meter.callbacks.fetch_add (1, std::memory_order_relaxed);
    meter.blockSize.store (numSamples, std::memory_order_relaxed);
    meter.numOutputChannels.store (numOut, std::memory_order_relaxed);
    cleanAndMeasure (meter, out, numOut, numSamples);
}

void HostEngine::DeviceCallback::audioDeviceAboutToStart (AudioIODevice* device)
{
    mlog::info ("audio: device started: " + device->getTypeName() + " '" + device->getName() + "', "
                + String (device->getCurrentSampleRate()) + " Hz, block " + String (device->getCurrentBufferSizeSamples())
                + ", outputs " + device->getActiveOutputChannels().toString (2)
                + ", latency " + String (device->getOutputLatencyInSamples()) + " samples");
    transport->setSampleRate (device->getCurrentSampleRate());
    player.audioDeviceAboutToStart (device);
}

void HostEngine::DeviceCallback::audioDeviceStopped()
{
    mlog::warn ("audio: device stopped");
    player.audioDeviceStopped();
}

void HostEngine::DeviceCallback::audioDeviceError (const String& error)
{
    mlog::error ("audio: device error: " + error);
    player.audioDeviceError (error);
}

//==============================================================================
void HostEngine::timerCallback()
{
    mlog::messageThreadTick();
    ++timerTicks;
    sequencer().simplePlayer().collectGarbage();
    sequencer().patternPlayer().collectGarbage();

    reportBadAudio();
    reportPatternChanges();
    reportCountIn();
    applyRecordedNotes();
    applyProgramChange();

    const bool playing = sequencer().playing.load();
    const bool audioRunning = isAudioRunning();
    const bool changed = playing != wasPlaying || audioRunning != audioWasRunning;
    wasPlaying = playing;
    audioWasRunning = audioRunning;

    // Heartbeat: right away when something changes, every 2 s while playing, every 30 s otherwise
    if (changed || (playing && timerTicks % 20 == 0) || timerTicks % 300 == 0)
        logHeartbeat (changed);

    if (timerTicks % 20 == 0)
    {
        const auto blocks = sequencer().blocksProcessed.load();
        if (playing && options.openAudioDevice && blocks == blocksAtLastCheck)
            mlog::error ("Play is on but no audio blocks were processed in 2 s, so the audio device isn't running. "
                         + getAudioStatus());
        blocksAtLastCheck = blocks;
    }
}

void HostEngine::reportBadAudio()
{
    for (int i = 0; i < numSlots; ++i)
    {
        auto& s = slots[(size_t) i];
        if (s.guard == nullptr)
            continue;

        const auto bad = s.guard->badSamples.load();
        if (bad == s.badSamplesReported || timerTicks - s.lastReportTick < 10) // at most once a second
            continue;

        s.badSamplesReported = bad;
        s.lastReportTick = timerTicks;
        s.problem = "Produced " + String (bad) + " invalid samples (NaN or infinity), replaced with silence";
        lastError = slotLabel (i) + " '" + s.desc.name + "' produced invalid audio. MiniHost replaced it with silence.";
        mlog::warn ("audio: " + slotLabel (i) + " '" + s.desc.name + "' has produced " + String (bad) + " invalid samples");
        sendChangeMessage();
    }
}

// The audio thread changes patterns (a queued pattern taking over, a chain moving on);
// it can't log, so the timer logs what it sees.
void HostEngine::reportPatternChanges()
{
    auto& seq = sequencer();
    auto& patternPlayer = seq.patternPlayer();
    const bool patternPlaying = seq.playing.load() && seq.mode.load() == (int) StepSequencer::Mode::pattern;

    if (const int playingNow = patternPlaying ? patternPlayer.playingPattern.load() : -1; playingNow != loggedPlayingPattern)
    {
        loggedPlayingPattern = playingNow;
        if (playingNow >= 0)
        {
            const int chainPosition = patternPlayer.chainPosition.load();
            mlog::info ("pattern: playing " + pattern::patternName (playingNow)
                        + (chainPosition >= 0 ? ", chain position " + String (chainPosition + 1) : String())
                        + ", tempo " + String (seq.bpm.load()));
        }
    }

    if (const auto dropped = patternPlayer.droppedEvents.load(); dropped != loggedDroppedEvents)
    {
        mlog::error ("pattern: " + String ((int64) (dropped - loggedDroppedEvents))
                     + " notes dropped because too many fell in one audio block");
        loggedDroppedEvents = dropped;
    }
}

void HostEngine::reportCountIn()
{
    if (const bool countingIn = timeline->countingIn.load(); countingIn != loggedCountingIn)
    {
        loggedCountingIn = countingIn;
        mlog::info (countingIn ? "transport: counting in " + String (timeline->beatsPerBar.load()) + " beats"
                               : String ("transport: count-in done"));
    }
}

// Notes recorded on the audio thread, written into the pattern here
void HostEngine::applyRecordedNotes()
{
    const auto recorded = sequencer().recorder.takeAll();
    if (recorded.empty())
        return;

    for (const auto& r : recorded)
    {
        auto& trig = patterns.patterns[(size_t) jlimit (0, pattern::numPatterns - 1, r.pattern)].trigs[(size_t) r.step];
        const auto where = pattern::patternName (r.pattern) + " step " + String (r.step + 1);

        if (r.released)
        {
            if (trig.on && trig.note == r.note)
            {
                trig.length = r.length;
                mlog::info ("record: " + where + " length " + pattern::lengthName (r.length));
            }
            continue;
        }

        if (! trig.on)
            trig = pattern::Trig(); // a fresh trig; an existing one keeps its condition and retrig
        trig.on = true;
        trig.note = r.note;
        trig.velocity = jlimit (1, 127, r.velocity);
        trig.nudge = r.nudge;
        trig.length = 1.0;
        mlog::info ("record: " + where + " " + notes::toName (r.note) + ", velocity " + String (r.velocity)
                    + (r.nudge != 0 ? ", nudge " + String (r.nudge) : String()));
    }

    if (const auto lost = sequencer().recorder.overflows.load(); lost > 0)
        mlog::error ("record: " + String ((int64) lost) + " notes lost because the recording queue was full");

    patternsChanged();
    sendChangeMessage();
}

void HostEngine::applyProgramChange()
{
    const int program = sequencer().lastProgramChange.exchange (-1);
    if (program < 0)
        return;

    if (program >= pattern::numPatterns)
    {
        mlog::info ("midi: program change " + String (program) + " ignored: 0 to 95 select A01 to F16");
        return;
    }

    const bool queued = sequencer().playing.load() && sequencer().mode.load() == (int) StepSequencer::Mode::pattern;
    mlog::info ("midi: program change " + String (program) + " " + (queued ? "queues " : "selects ") + pattern::patternName (program));

    if (! patterns.chain.empty())
    {
        patterns.chain.clear();
        patternsChanged();
        mlog::info ("midi: chain ended by the program change");
    }
    sendChangeMessage();
}

void HostEngine::receiveMidi (MidiMessage m)
{
    m.setTimeStamp (Time::getMillisecondCounterHiRes() * 0.001); // the time base the player's collector expects
    player.getMidiMessageCollector().addMessageToQueue (m);
}

bool HostEngine::isChainConnected() const
{
    const auto& synth = slots[synthSlot].node;
    return synth != nullptr && graph.isConnected (sequencerNode->nodeID, synth->nodeID);
}

void HostEngine::logHeartbeat (bool stateChanged)
{
    auto& seq = sequencer();
    const auto callbacks = meter.callbacks.load();
    const auto notesSent = seq.notesSent.load();

    String chain;
    for (int i = 0; i < numSlots; ++i)
    {
        const auto& s = slots[(size_t) i];
        const auto name = getSlotName (i);
        chain << (i == synthSlot ? "synth=" : " fx" + String (i) + "=") << (name.isEmpty() ? String ("-") : name.quoted())
              << (isBypassed (i) ? "(bypassed)" : "")
              << (s.badSamplesReported > 0 ? "(bad samples " + String (s.badSamplesReported) + ")" : "");
    }

    auto* device = deviceManager.getCurrentAudioDevice();

    mlog::info (String (stateChanged ? "STATE " : "HB ")
                + "audio{" + getAudioStatus()
                + ", callbacks=" + String (callbacks) + " (+" + String (callbacks - callbacksAtLastHeartbeat) + ")"
                + ", block=" + String (meter.blockSize.load()) + ", outs=" + String (meter.numOutputChannels.load())
                + ", peak=" + toDb (meter.peak.exchange (0.0f))
                + ", xruns=" + String (device != nullptr ? device->getXRunCount() : -1)
                + ", nonFinite=" + String (meter.nonFiniteSamples.load()) + "}"
                + " seq{playing=" + String ((int) seq.playing.load()) + ", step=" + String (seq.currentStep.load())
                + ", notes=" + String (notesSent) + " (+" + String (notesSent - notesAtLastHeartbeat) + ")"
                + ", mode=" + String (seq.mode.load() == (int) StepSequencer::Mode::pattern
                                          ? "pattern " + pattern::patternName (seq.patternPlayer().playingPattern.load())
                                          : String ("simple"))
                + (seq.recording.load() ? String (", recording") : String())
                + (click->enabled.load() ? ", clicks=" + String ((int64) click->clicks.load()) : String())
                + (seq.programChanges.load() > 0 ? ", programChanges=" + String ((int64) seq.programChanges.load()) : String())
                + ", bpm=" + pattern::tempoName (seq.bpm.load()) + ", scale=" + notes::scaleName (notes::scaleFromInt (seq.scale.load())) + "}"
                + " chain{" + chain + "}");

    callbacksAtLastHeartbeat = callbacks;
    notesAtLastHeartbeat = notesSent;
}

String HostEngine::getAudioStatus() const
{
    if (! options.openAudioDevice)
        return "Offline, " + String (options.offlineSampleRate) + " Hz";

    auto* device = deviceManager.getCurrentAudioDevice();
    if (device == nullptr)
        return "No audio device. Choose one in Audio settings.";

    return device->getTypeName() + " '" + device->getName() + "' " + String (roundToInt (device->getCurrentSampleRate()))
         + " Hz / " + String (device->getCurrentBufferSizeSamples()) + (device->isPlaying() ? "" : " (not running)");
}

bool HostEngine::isAudioRunning() const
{
    auto* device = deviceManager.getCurrentAudioDevice();
    return device != nullptr && device->isPlaying();
}

void HostEngine::renderOffline (AudioBuffer<float>& buffer, const MidiBuffer& liveInput)
{
    jassert (! options.openAudioDevice);
    MidiBuffer midi (liveInput);
    jassert (buffer.getNumSamples() <= options.offlineBlockSize);
    timeline->advance (buffer.getNumSamples());
    graph.processBlock (buffer, midi);
    meter.callbacks.fetch_add (1);
    cleanAndMeasure (meter, buffer.getArrayOfWritePointers(), buffer.getNumChannels(), buffer.getNumSamples());
}

//==============================================================================
void HostEngine::loadPlugin (int slot, const PluginDescription& desc, const MemoryBlock& state, bool bypassed)
{
    jassert (isPositiveAndBelow (slot, numSlots));
    auto& s = slots[(size_t) slot];
    const int generation = ++s.generation;
    s.loading = true;
    s.problem.clear();
    sendChangeMessage();

    double sampleRate = options.offlineSampleRate;
    int blockSize = options.offlineBlockSize;
    if (auto* device = deviceManager.getCurrentAudioDevice())
    {
        sampleRate = device->getCurrentSampleRate();
        blockSize = device->getCurrentBufferSizeSamples();
    }

    mlog::info ("load: " + slotLabel (slot) + " <- " + desc.pluginFormatName + " '" + desc.name + "' " + desc.fileOrIdentifier
                + (state.getSize() > 0 ? " with " + String ((int) state.getSize()) + " bytes of saved state" : String()));
    ++pendingLoads;
    mlog::setActivity ("loading plugin " + desc.name);
    const auto start = Time::getMillisecondCounter();

    const std::weak_ptr<int> engineAlive = alive;
    formatManager.createPluginInstanceAsync (desc, sampleRate, blockSize,
        [this, engineAlive, slot, generation, desc, state, bypassed, start] (std::unique_ptr<AudioPluginInstance> plugin,
                                                                             const String& error)
        {
            if (engineAlive.expired())
                return;

            --pendingLoads;
            mlog::setActivity (pendingLoads > 0 ? String ("loading plugin") : String ("idle"));

            auto& sl = slots[(size_t) slot];
            if (generation != sl.generation)
            {
                mlog::info ("load: dropped '" + desc.name + "', " + slotLabel (slot) + " was changed while it loaded");
                return;
            }

            sl.loading = false;

            if (plugin == nullptr)
            {
                sl.problem = "Couldn't load " + desc.name + ": " + error;
                lastError = sl.problem;
                mlog::error ("load: " + sl.problem);
                sendChangeMessage();
                return;
            }

            if (const auto took = Time::getMillisecondCounter() - start; took > 1000)
                mlog::warn ("load: '" + desc.name + "' took " + String (took) + " ms; the window can't respond while a VST3 plugin loads");

            const bool stereo = requestStereoLayout (*plugin);
            mlog::info ("load: '" + desc.name + "' instantiated in " + String (Time::getMillisecondCounter() - start) + " ms, "
                        + String (plugin->getTotalNumInputChannels()) + " in / " + String (plugin->getTotalNumOutputChannels())
                        + " out" + (stereo ? "" : " (refused stereo)") + ", latency " + String (plugin->getLatencySamples())
                        + ", " + String (plugin->getParameters().size()) + " parameters");

            if (state.getSize() > 0)
                plugin->setStateInformation (state.getData(), (int) state.getSize());

            removeSlotNodes (slot);
            sl.node = graph.addNode (std::move (plugin), {}, UpdateKind::none);
            if (sl.node == nullptr)
            {
                sl.problem = "Couldn't add " + desc.name + " to the audio graph";
                lastError = sl.problem;
                mlog::error ("load: " + sl.problem);
                rebuildConnections();
                sendChangeMessage();
                return;
            }

            auto guard = std::make_unique<SampleGuard>();
            sl.guard = guard.get();
            sl.guardNode = graph.addNode (std::move (guard), {}, UpdateKind::none);
            sl.node->setBypassed (bypassed);
            sl.desc = desc;
            sl.badSamplesReported = 0;

            lastError.clear();
            rebuildConnections();
            sendChangeMessage();
        });
}

void HostEngine::removeSlotNodes (int slot)
{
    auto& s = slots[(size_t) slot];
    s.editorWindow.reset();

    if (s.node != nullptr)
    {
        mlog::info ("unload: " + slotLabel (slot) + " '" + s.desc.name + "'");
        graph.removeNode (s.node->nodeID, UpdateKind::none);
        graph.removeNode (s.guardNode->nodeID, UpdateKind::none);
    }

    s.node = nullptr;
    s.guardNode = nullptr;
    s.guard = nullptr;
}

void HostEngine::clearSlot (int slot)
{
    auto& s = slots[(size_t) slot];
    ++s.generation;
    s.loading = false;
    s.problem.clear();
    removeSlotNodes (slot);
    rebuildConnections();
    sendChangeMessage();
}

bool HostEngine::isAnySlotLoading() const
{
    return std::ranges::any_of (slots, &Slot::loading);
}

String HostEngine::getSlotName (int slot) const
{
    const auto& s = slots[(size_t) slot];
    if (s.loading)
        return "Loading...";
    return s.node != nullptr ? s.node->getProcessor()->getName() : String();
}

String HostEngine::getSlotProblem (int slot) const
{
    return slots[(size_t) slot].problem;
}

uint64 HostEngine::getBadSampleCount (int slot) const
{
    const auto* guard = slots[(size_t) slot].guard;
    return guard != nullptr ? guard->badSamples.load() : 0;
}

void HostEngine::setBypassed (int slot, bool shouldBypass)
{
    if (auto& node = slots[(size_t) slot].node)
    {
        node->setBypassed (shouldBypass);
        mlog::info (slotLabel (slot) + (shouldBypass ? " bypassed" : " no longer bypassed"));
    }
}

bool HostEngine::isBypassed (int slot) const
{
    const auto& node = slots[(size_t) slot].node;
    return node != nullptr && node->isBypassed();
}

void HostEngine::showEditor (int slot)
{
    auto& s = slots[(size_t) slot];
    if (s.node == nullptr)
        return;

    if (auto* window = dynamic_cast<ToolWindow*> (s.editorWindow.get()))
    {
        window->show();
        return;
    }

    auto* plugin = s.node->getProcessor();
    mlog::setActivity ("opening the editor of " + plugin->getName());
    const auto start = Time::getMillisecondCounter();

    AudioProcessorEditor* editor = plugin->hasEditor() ? plugin->createEditorAndMakeActive() : nullptr;
    const bool generic = editor == nullptr;
    if (generic)
    {
        editor = new GenericAudioProcessorEditor (*plugin);
        editor->setSize (500, jmin (600, editor->getHeight()));
    }

    s.editorWindow = std::make_unique<ToolWindow> (plugin->getName(), editor, editor->isResizable());
    mlog::setActivity ("idle");
    mlog::info ("editor: opened " + slotLabel (slot) + " '" + plugin->getName() + "' in "
                + String (Time::getMillisecondCounter() - start) + " ms, " + String (editor->getWidth()) + "x"
                + String (editor->getHeight()) + (generic ? ", generic sliders (the plugin has no editor)" : ""));
}

void HostEngine::closeEditor (int slot)
{
    slots[(size_t) slot].editorWindow.reset();
}

//==============================================================================
void HostEngine::connectAudio (NodeID from, NodeID to)
{
    const int outs = graph.getNodeForId (from)->getProcessor()->getTotalNumOutputChannels();
    const int ins = graph.getNodeForId (to)->getProcessor()->getTotalNumInputChannels();

    // Up to two channels. A mono output feeds both inputs of a stereo plugin.
    for (int ch = 0; ch < jmin (2, ins) && outs > 0; ++ch)
        graph.addConnection ({ { .nodeID = from, .channelIndex = jmin (ch, outs - 1) }, { .nodeID = to, .channelIndex = ch } }, UpdateKind::none);
}

void HostEngine::rebuildConnections()
{
    for (auto& c : graph.getConnections())
        graph.removeConnection (c, UpdateKind::none);

    // Live MIDI goes through the sequencer, which passes it on and can record it.
    // The metronome goes straight to the output.
    constexpr int midi = AudioProcessorGraph::midiChannelIndex;
    graph.addConnection ({ { .nodeID = midiInNode->nodeID, .channelIndex = midi }, { .nodeID = sequencerNode->nodeID, .channelIndex = midi } }, UpdateKind::none);
    connectAudio (metronomeNode->nodeID, audioOutNode->nodeID);

    StringArray chain;
    if (const auto& synth = slots[synthSlot]; synth.node != nullptr)
    {
        graph.addConnection ({ { .nodeID = sequencerNode->nodeID, .channelIndex = midi }, { .nodeID = synth.node->nodeID, .channelIndex = midi } }, UpdateKind::none);

        std::optional<NodeID> previous;
        for (auto& s : slots)
        {
            if (s.node == nullptr)
                continue;

            if (previous)
                connectAudio (*previous, s.node->nodeID);
            connectAudio (s.node->nodeID, s.guardNode->nodeID);
            previous = s.guardNode->nodeID;
            chain.add (s.node->getProcessor()->getName());
        }

        if (previous)
            connectAudio (*previous, audioOutNode->nodeID);
    }

    graph.rebuild();
    mlog::info ("wiring: " + (chain.isEmpty() ? String ("no synth, nothing connected")
                                              : "sequencer -> " + chain.joinIntoString (" -> ") + " -> out")
                + " (" + String (getNumConnections()) + " connections)");
}

//==============================================================================
bool HostEngine::isScanning() const
{
    return scanThread != nullptr && scanThread->isThreadRunning();
}

String HostEngine::getScanStatus() const
{
    return scanThread != nullptr ? scanThread->getStatus() : String();
}

void HostEngine::startScan (const FileSearchPath& overridePaths)
{
    if (isScanning())
        return;

    const std::weak_ptr<int> engineAlive = alive;
    ScanThread::Callbacks callbacks;
    callbacks.saveResults = [this] { saveScanResults(); };
    callbacks.finished = [this, engineAlive]
    {
        if (! engineAlive.expired())
            sendChangeMessage();
    };

    scanThread = std::make_unique<ScanThread> (formatManager, knownPlugins, rejected,
                                               options.dataDir.getChildFile ("scan-crash-guard.txt"),
                                               overridePaths, std::move (callbacks));
    scanThread->startThread();
    sendChangeMessage();
}

// Runs on the scan thread. PropertiesFile, KnownPluginList and RejectedPlugins lock internally.
void HostEngine::saveScanResults()
{
    if (auto xml = knownPlugins.createXml())
        settings->setValue ("pluginList", xml.get());
    settings->setValue ("rejectedPlugins", rejected.toXml().get());
    settings->saveIfNeeded();
    mlog::info ("scan: saved " + String (knownPlugins.getNumTypes()) + " plugins and " + String (rejected.size()) + " rejections");
}

void HostEngine::clearRejected()
{
    mlog::info ("cleared " + String (rejected.size()) + " rejected plugins; the next scan tests them again");
    rejected.clear();
    settings->setValue ("rejectedPlugins", rejected.toXml().get());
    settings->saveIfNeeded();
    sendChangeMessage();
}

void HostEngine::simpleSequenceChanged()
{
    sequencer().simplePlayer().setSequence (simpleSteps);
}

void HostEngine::patternsChanged()
{
    sequencer().patternPlayer().setProject (patterns);
}

//==============================================================================
void HostEngine::saveSession()
{
    auto& seq = sequencer();
    XmlElement root ("MiniHostSession");
    root.setAttribute ("bpm", seq.bpm.load());
    root.setAttribute ("channel", seq.midiChannel.load());
    root.setAttribute ("scale", seq.scale.load());
    root.setAttribute ("quantizeRecording", (int) seq.quantizeRecording.load());
    root.setAttribute ("keys", (int) seq.keysEnabled.load());
    root.setAttribute ("keysTranspose", seq.keysTranspose.load());
    root.setAttribute ("clock", (int) seq.sendMidiClock.load());
    root.setAttribute ("countIn", (int) timeline->countIn.load());
    root.setAttribute ("beatsPerBar", timeline->beatsPerBar.load());
    root.setAttribute ("click", (int) click->enabled.load());
    root.setAttribute ("clickVolume", (double) click->volume.load());
    root.setAttribute ("programChangeChannel", seq.programChangeChannel.load());
    root.setAttribute ("mode", seq.mode.load() == (int) StepSequencer::Mode::pattern ? "pattern" : "simple");
    root.setAttribute ("pattern", seq.patternPlayer().requestedPattern.load());
    root.addChildElement (simpleSteps.toXml().release());
    root.addChildElement (patterns.toXml().release());

    for (int i = 0; i < numSlots; ++i)
    {
        const auto& s = slots[(size_t) i];
        if (s.node == nullptr)
            continue;

        auto* e = root.createNewChildElement ("Slot");
        e->setAttribute ("index", i);
        e->setAttribute ("bypassed", (int) s.node->isBypassed());
        // The description we loaded from. The instance's own points at the .so
        // inside a VST3 bundle, which can't be loaded again.
        e->addChildElement (s.desc.createXml().release());

        MemoryBlock state;
        s.node->getProcessor()->getStateInformation (state);
        e->createNewChildElement ("State")->addTextElement (state.toBase64Encoding());
    }

    const auto file = options.dataDir.getChildFile ("session.xml");
    if (root.writeTo (file))
        mlog::info ("session: saved to " + file.getFullPathName());
    else
        mlog::error ("session: couldn't write " + file.getFullPathName());
}

PluginDescription HostEngine::findInstalledPlugin (const PluginDescription& saved) const
{
    for (const auto& d : knownPlugins.getTypes())
        if (d.pluginFormatName == saved.pluginFormatName && d.name == saved.name
            && (d.uniqueId == saved.uniqueId || d.deprecatedUid == saved.deprecatedUid))
            return d;

    // Sessions from older versions saved the .so inside the VST3 bundle; load the bundle instead
    auto fixed = saved;
    if (saved.pluginFormatName == "VST3" && ! saved.fileOrIdentifier.endsWithIgnoreCase (".vst3"))
    {
        for (File f (saved.fileOrIdentifier); f != File() && f.getParentDirectory() != f; f = f.getParentDirectory())
        {
            if (f.getFileName().endsWithIgnoreCase (".vst3"))
            {
                fixed.fileOrIdentifier = f.getFullPathName();
                break;
            }
        }
    }
    return fixed;
}

void HostEngine::restoreSession()
{
    const auto file = options.dataDir.getChildFile ("session.xml");
    const auto xml = XmlDocument::parse (file);
    if (xml == nullptr || ! xml->hasTagName ("MiniHostSession"))
    {
        mlog::info ("session: nothing to restore from " + file.getFullPathName());
        return;
    }

    auto& seq = sequencer();
    seq.bpm = saved::readNumber (*xml, "bpm", tempo::standard, tempo::slowest, tempo::fastest);
    seq.midiChannel = xml->getIntAttribute ("channel", 1);
    seq.scale = (int) notes::scaleFromInt (xml->getIntAttribute ("scale"));
    seq.quantizeRecording = xml->getBoolAttribute ("quantizeRecording");
    seq.keysEnabled = xml->getBoolAttribute ("keys", true);
    seq.keysTranspose = jlimit (-48, 48, xml->getIntAttribute ("keysTranspose"));
    seq.sendMidiClock = xml->getBoolAttribute ("clock", true); // sessions from before the switch sent it
    timeline->countIn = xml->getBoolAttribute ("countIn");
    timeline->beatsPerBar = Transport::clampBeatsPerBar (xml->getIntAttribute ("beatsPerBar", 4));
    click->enabled = xml->getBoolAttribute ("click");
    click->volume = (float) saved::readNumber (*xml, "clickVolume", 0.5, 0.0, 1.0);
    seq.programChangeChannel = jlimit (StepSequencer::programChangeOff, 16,
                                       xml->getIntAttribute ("programChangeChannel", StepSequencer::programChangeAnyChannel));
    seq.mode = (int) (xml->getStringAttribute ("mode") == "pattern" ? StepSequencer::Mode::pattern : StepSequencer::Mode::simple);
    seq.patternPlayer().requestedPattern = jlimit (0, pattern::numPatterns - 1, xml->getIntAttribute ("pattern"));
    if (auto* patternsXml = xml->getChildByName ("Patterns"))
        patterns.fromXml (*patternsXml);
    else
    {
        patterns = pattern::Project();
        mlog::info ("session: saved before v2, so it has no patterns; they all start empty");
    }
    patternsChanged();
    patternEditing.setSavedState (patterns); // Reload goes back to this

    const auto restoredSteps = simple::readSession (*xml);
    if (restoredSteps)
    {
        simpleSteps = *restoredSteps;
        simpleSequenceChanged();
    }

    int loadsStarted = 0;
    for (auto* e : xml->getChildWithTagNameIterator ("Slot"))
    {
        const int slot = e->getIntAttribute ("index", -1);
        PluginDescription saved;
        if (! isPositiveAndBelow (slot, numSlots) || e->getChildByName ("PLUGIN") == nullptr
            || ! saved.loadFromXml (*e->getChildByName ("PLUGIN")))
        {
            mlog::warn ("session: skipped an unreadable slot");
            continue;
        }

        const auto desc = findInstalledPlugin (saved);
        if (rejected.contains (desc.createIdentifierString()))
        {
            slots[(size_t) slot].problem = desc.name + " failed the plugin test, so it wasn't loaded";
            lastError = slotLabel (slot) + ": " + slots[(size_t) slot].problem + " (see Plugin list)";
            mlog::warn ("session: " + lastError);
            continue;
        }

        MemoryBlock state;
        if (auto* stateXml = e->getChildByName ("State"))
            state.fromBase64Encoding (stateXml->getAllSubText());

        loadPlugin (slot, desc, state, e->getBoolAttribute ("bypassed"));
        ++loadsStarted;
    }

    const auto patternsWithTrigs = std::count_if (patterns.patterns.begin(), patterns.patterns.end(),
                                                  [] (const pattern::Pattern& p) { return ! p.isEmpty(); });
    mlog::info ("session: restored " + (restoredSteps ? countOf (simpleSteps.length, "Simple step") : String ("no Simple steps"))
                + ", " + countOf (patternsWithTrigs, "pattern") + " with trigs and the "
                + StepSequencer::modeName ((StepSequencer::Mode) seq.mode.load()) + " sequencer; loading " + countOf (loadsStarted, "plugin"));
    sendChangeMessage();
}
