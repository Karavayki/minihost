// Integration tests: the plugins installed on this machine, the helper
// processes and offline rendering. No audio device needed.
#include "TestHelpers.h"
#include "HostEngine.h"
#include "PluginScanner.h"
#include "V1Session.h"
#include "PatternPlayer.h"
#include "StepSequencer.h"
#include <algorithm>
#include <sstream>

using namespace juce;

namespace
{
    HostEngine::Options offline (const File& dir)
    {
        HostEngine::Options o;
        o.dataDir = dir;
        o.openAudioDevice = false;
        return o;
    }

    // Renders this much audio offline and returns its peak level
    float renderSeconds (HostEngine& engine, double seconds, int blockSize = 512)
    {
        engine.meter.peak = 0.0f;
        AudioBuffer<float> buffer (2, blockSize);
        const int blocks = (int) std::ceil (seconds * engine.getOptions().offlineSampleRate / blockSize);
        for (int i = 0; i < blocks; ++i)
        {
            buffer.clear();
            engine.renderOffline (buffer);
        }
        return engine.meter.peak.load();
    }

    bool waitForLoads (HostEngine& engine, int timeoutMs = 20000)
    {
        return testutil::pumpUntil ([&] { return ! engine.isAnySlotLoading(); }, timeoutMs);
    }

    bool waitForScan (HostEngine& engine, int timeoutMs, testutil::PumpStats* stats = nullptr)
    {
        return testutil::pumpUntil ([&] { return ! engine.isScanning(); }, timeoutMs, stats);
    }

    AudioPluginFormat* findFormat (AudioPluginFormatManager& formats, const String& name)
    {
        for (auto* f : formats.getFormats())
            if (f->getName() == name)
                return f;
        return nullptr;
    }

    // A parameter of a DPF plugin (Nekobi, the ZAM plugins) as a session's <Slot> stores it.
    // <State> holds JUCE's VST3 state; its <IComponent> is the plugin's own: names and values
    // separated by nulls, between __dpf_parameters_begin__ and __dpf_parameters_end__.
    String dpfParameter (const XmlElement& slot, const String& name)
    {
        MemoryBlock state, component;
        state.fromBase64Encoding (slot.getChildElementAllSubText ("State", {}));
        if (const auto vst3 = AudioProcessor::getXmlFromBinary (state.getData(), (int) state.getSize()))
            component.fromBase64Encoding (vst3->getChildElementAllSubText ("IComponent", {}));

        std::istringstream bytes (std::string (static_cast<const char*> (component.getData()), component.getSize()));
        std::vector<std::string> fields;
        for (std::string field; std::getline (bytes, field, '\0');)
            fields.push_back (field);

        const auto begin = std::ranges::find (fields, "__dpf_parameters_begin__");
        const auto end = std::ranges::find (begin, fields.end(), "__dpf_parameters_end__");
        if (end == fields.end())
            return {};
        for (auto it = std::next (begin); std::distance (it, end) >= 2; it += 2)
            if (*it == name.toStdString())
                return { *std::next (it) };
        return {};
    }

    const File fixtureDir { MINIHOST_FIXTURE_DIR };
}

class IntegrationTests final : public UnitTest
{
public:
    IntegrationTests() : UnitTest ("Integration", "integration") {}

    void runTest() override
    {
        scanDir = testutil::freshDir ("scanned");
        PluginValidator::perPluginTimeoutMs = 5000; // the hanging fixture costs one timeout per scan

        scanCrashingPlugin();
        scanHangingPlugin();
        scanInBackground();
        quitDuringScan();
        if (testutil::skipFullScan (*this))
            testutil::savedScan().copyFileTo (scanDir.getChildFile ("settings.xml"));
        else
        {
            scanEverything();
            restartWithoutScanning();
            rescanSkipsRejected();
            compareParallelValidation();
            playEveryPlugin();
        }
        containNaN();
        playSynthAndEffects();
        playSimpleSequence();
        playPatterns();
        recordLive();
        pasteAndProgramChange();
        restoreChain();
        loadOldSessionPath();
        loadVersion1Session();
        loadAndClearQuickly();
    }

private:
    void scanCrashingPlugin()
    {
        beginTest ("the scanner survives a plugin that crashes when loaded");
        AudioPluginFormatManager formats;
        addDefaultFormatsToManager (formats);
        const auto bundle = fixtureDir.getChildFile ("CrashTest.vst3");
        expect (bundle.isDirectory(), "fixture built: " + bundle.getFullPathName());

        PluginFileScanner scanner;
        OwnedArray<PluginDescription> found;
        const auto start = Time::getMillisecondCounter();
        expect (! scanner.findPluginTypesFor (*findFormat (formats, "VST3"), found, bundle.getFullPathName()),
                "reported as failed");
        expectEquals (found.size(), 0);
        expect (Time::getMillisecondCounter() - start < 10000, "noticed quickly");
    }

    void scanHangingPlugin()
    {
        beginTest ("the scanner kills a plugin that hangs when loaded, and moves on");
        AudioPluginFormatManager formats;
        addDefaultFormatsToManager (formats);
        PluginFileScanner::timeoutMs = 3000;
        PluginFileScanner scanner;
        OwnedArray<PluginDescription> found;
        const auto start = Time::getMillisecondCounter();
        const bool ok = scanner.findPluginTypesFor (*findFormat (formats, "VST3"), found,
                                                    fixtureDir.getChildFile ("HangTest.vst3").getFullPathName());
        const auto took = (int) (Time::getMillisecondCounter() - start);
        PluginFileScanner::timeoutMs = 30000;
        expect (! ok, "reported as failed");
        expect (took >= 2900 && took < 8000, "gave up after about 3 s (took " + String (took) + " ms)");
    }

    void scanInBackground()
    {
        beginTest ("a background scan blacklists those plugins and keeps the UI responsive");
        PluginFileScanner::timeoutMs = 3000;
        HostEngine engine (offline (testutil::freshDir ("scan-fixtures")));
        testutil::PumpStats stats;
        engine.startScan (FileSearchPath (fixtureDir.getFullPathName()));
        expect (waitForScan (engine, 60000, &stats), "scan finished");
        PluginFileScanner::timeoutMs = 30000;

        const auto blacklisted = engine.knownPlugins.getBlacklistedFiles().joinIntoString ("|");
        expect (blacklisted.contains ("CrashTest.vst3"), "crashing plugin blacklisted: " + blacklisted);
        expect (blacklisted.contains ("HangTest.vst3"), "hanging plugin blacklisted: " + blacklisted);
        expectEquals (engine.knownPlugins.getNumTypes(), 0);
        expect (stats.maxGapMs < 500, "longest UI message " + String (stats.maxGapMs) + " ms");
        expect (engine.getScanStatus().contains ("2 files failed"), engine.getScanStatus());
    }

    void quitDuringScan()
    {
        beginTest ("quitting while a hanging plugin is being scanned doesn't wait for its timeout");
        auto engine = std::make_unique<HostEngine> (offline (testutil::freshDir ("scan-quit")));
        engine->startScan (FileSearchPath (fixtureDir.getFullPathName())); // the helper timeout is 30 s here
        expect (testutil::pumpUntil ([&] { return engine->getScanStatus().contains ("HangTest"); }, 10000),
                "scan reached the hanging plugin");
        testutil::pumpFor (500); // its helper is running and stuck

        const auto start = Time::getMillisecondCounter();
        engine.reset();
        const auto took = (int) (Time::getMillisecondCounter() - start);
        expect (took < 3000, "shutting down took " + String (took) + " ms");
    }

    void scanEverything()
    {
        beginTest ("a full scan of this machine finds plugins, rejects the broken fixtures and saves at once");
        const int failuresBefore = testutil::numFailuresSoFar();
        HostEngine engine (offline (scanDir));
        testutil::PumpStats stats;
        const auto start = Time::getMillisecondCounter();
        engine.startScan();
        expect (waitForScan (engine, 600000, &stats), "scan finished");

        int synths = 0, effects = 0;
        for (auto& d : engine.knownPlugins.getTypes())
            ++(d.isInstrument ? synths : effects);
        expectedUsable = synths + effects;

        logMessage ("    " + String ((Time::getMillisecondCounter() - start) / 1000.0, 1) + " s: " + String (synths)
                    + " synths, " + String (effects) + " effects. " + engine.getScanStatus());
        expect (synths > 0, "a synth was found (dpf-plugins provides Nekobi and Kars)");
        expect (effects > 0, "an effect was found");
        expect (stats.maxGapMs < 500, "longest UI message " + String (stats.maxGapMs) + " ms");

        // Saved before the scan reported finished, not later
        const auto saved = XmlDocument::parse (scanDir.getChildFile ("settings.xml"));
        expect (saved != nullptr && saved->toString().contains ("rejectedPlugins"), "plugin list and rejections saved");

        auto reasonFor = [&] (const String& pluginName)
        {
            for (const auto& r : engine.getRejected().getAll())
                if (r.name == pluginName)
                    return r.reason;
            return String();
        };
        expect (reasonFor ("MiniHost Test Crash").startsWith ("crashed"), "crash fixture: " + reasonFor ("MiniHost Test Crash"));
        expect (reasonFor ("MiniHost Test Hang").startsWith ("hung"), "hang fixture: " + reasonFor ("MiniHost Test Hang"));
        expect (reasonFor ("MiniHost Test NaN").startsWith ("nan"), "NaN fixture: " + reasonFor ("MiniHost Test NaN"));
        for (auto& d : engine.knownPlugins.getTypes())
            expect (! d.name.startsWith ("MiniHost Test"), "broken fixture offered: " + d.name);

        for (const auto& r : engine.getRejected().getAll())
            logMessage ("    rejected " + r.format + " '" + r.name + "': " + r.reason);

        // For quick runs, but only a scan that met every expectation above is worth reusing
        if (testutil::numFailuresSoFar() == failuresBefore)
            scanDir.getChildFile ("settings.xml").copyFileTo (testutil::savedScan());
        else
            logMessage ("    the scan failed checks, so its plugin list is not saved for quick runs");
    }

    void restartWithoutScanning()
    {
        beginTest ("the plugin list and rejections are there after a restart, without scanning");
        const HostEngine engine (offline (scanDir));
        expectEquals (engine.knownPlugins.getNumTypes(), expectedUsable);
        expect (engine.getRejected().size() >= 3);
    }

    void rescanSkipsRejected()
    {
        beginTest ("a rescan doesn't test rejected plugins again, until the rejected list is cleared");
        HostEngine engine (offline (scanDir));
        const int rejectedBefore = engine.getRejected().size();

        // A retest would end in the same verdict, so the list and the timing can't tell. The
        // log can: the validator logs "validate: <format> '<name>'" for each plugin it tests.
        // (The scan's own "found '<name>'" lines name the fixtures too, so they don't count.)
        const auto testingLog = [] { return testutil::outDir().getChildFile ("tests.log").loadFileAsString(); };
        const auto wasTested = [] (const String& log, const char* fixture) { return log.contains (String ("validate: LV2 '") + fixture + "'"); };
        const auto fixtures = { "MiniHost Test Crash", "MiniHost Test Hang", "MiniHost Test NaN" };

        const auto logLength = testingLog().length();
        engine.startScan();
        expect (waitForScan (engine, 300000), "rescan finished");
        const auto rescanLog = testingLog().substring (logLength);
        expectEquals (engine.getRejected().size(), rejectedBefore);
        expectEquals (engine.knownPlugins.getNumTypes(), expectedUsable);
        for (const auto* fixture : fixtures)
            expect (! wasTested (rescanLog, fixture), String (fixture) + " was tested again by the rescan");

        const auto clearedAt = testingLog().length();
        engine.clearRejected();
        expectEquals (engine.getRejected().size(), 0);
        engine.startScan();
        expect (waitForScan (engine, 300000), "scan after clearing finished");
        expect (engine.getRejected().size() >= 3, "fixtures rejected again: " + String (engine.getRejected().size()));
        const auto clearedLog = testingLog().substring (clearedAt);
        for (const auto* fixture : fixtures)
            expect (wasTested (clearedLog, fixture), String (fixture) + " was tested after the list was cleared");
    }

    void compareParallelValidation()
    {
        beginTest ("testing plugins in parallel gives the same verdicts as one helper at a time");
        HostEngine engine (offline (scanDir));
        Array<PluginDescription> sample;
        for (auto& d : engine.knownPlugins.getTypes())
            if (sample.size() < 16)
                sample.add (d);

        if (auto* lv2 = findFormat (engine.formatManager, "LV2"))
        {
            for (const auto* uri : { "urn:minihost:test:crash", "urn:minihost:test:hang", "urn:minihost:test:nan" })
            {
                OwnedArray<PluginDescription> found;
                lv2->findAllTypesForFile (found, uri);
                for (auto* d : found)
                    sample.add (*d);
            }
        }
        expectEquals (sample.size(), 19, "16 plugins and 3 broken fixtures");

        // What the run said it did: "validate: testing N plugins in M parallel helper processes"
        String lanesSaid;
        auto runWith = [&] (int helpers, int& milliseconds)
        {
            const auto logLength = testutil::outDir().getChildFile ("tests.log").loadFileAsString().length();
            PluginValidator::numHelpers = helpers;
            const auto start = Time::getMillisecondCounter();
            auto outcomes = PluginValidator::validate (sample, [] { return false; }, {});
            milliseconds = (int) (Time::getMillisecondCounter() - start);
            PluginValidator::numHelpers = 0;
            const auto added = testutil::outDir().getChildFile ("tests.log").loadFileAsString().substring (logLength);
            lanesSaid = added.fromFirstOccurrenceOf ("validate: testing ", false, false).fromFirstOccurrenceOf (" in ", false, false)
                             .upToFirstOccurrenceOf (" parallel", false, false);
            return outcomes;
        };

        int oneMs = 0, fourMs = 0;
        const auto one = runWith (1, oneMs);
        expectEquals (lanesSaid, String ("1"), "the first run used one helper");
        const auto four = runWith (4, fourMs);
        expectEquals (lanesSaid, String ("4"), "the second run used four helpers at once");
        logMessage ("    1 helper: " + String (oneMs) + " ms, 4 helpers: " + String (fourMs) + " ms");

        expectEquals ((int) four.size(), sample.size(), "every plugin got a verdict");
        for (auto& d : sample)
        {
            const auto id = d.createIdentifierString();
            const auto a = one.contains (id) ? one.at (id).status : String ("missing");
            const auto b = four.contains (id) ? four.at (id).status : String ("missing");
            expectEquals (b, a, d.name);
        }
        // No comparison of the two times: the second run finds everything in the file cache and the
        // machine may have two cores, so it says nothing about the helpers. The lane counts above
        // are what shows the work was split.
    }

    void playEveryPlugin()
    {
        beginTest ("every usable plugin loads, plays half a second and unloads, with no invalid output");
        HostEngine engine (offline (scanDir));
        const auto synth = testutil::pickPlugin (engine.knownPlugins, true, testutil::preferredSynths());
        int tested = 0;

        if (testutil::knownGoodPluginsOnly())
            logMessage ("    MINIHOST_KNOWN_GOOD_PLUGINS_ONLY is set: only the preferred synths and effects");

        for (auto& d : engine.knownPlugins.getTypes())
        {
            if (testutil::knownGoodPluginsOnly() && ! testutil::isKnownGood (d))
                continue;

            const int slot = d.isInstrument ? 0 : 1;
            mlog::setActivity ("integration test: " + d.name);

            if (! d.isInstrument && synth && engine.isSlotEmpty (0))
            {
                engine.loadPlugin (0, *synth);
                waitForLoads (engine);
            }

            engine.loadPlugin (slot, d);
            expect (waitForLoads (engine), d.name + " finished loading");
            expect (! engine.isSlotEmpty (slot), d.name + " loaded: " + engine.getSlotProblem (slot));
            if (engine.isSlotEmpty (slot))
                continue;

            engine.meter.nonFiniteSamples = 0;
            engine.meter.peakEver = 0.0f;
            engine.sequencer().playing = true;
            renderSeconds (engine, 0.5);
            engine.sequencer().playing = false;
            renderSeconds (engine, 0.05);

            expectEquals ((int) engine.meter.nonFiniteSamples.load(), 0, d.name + ": invalid samples reached the output");
            if (const auto bad = engine.getBadSampleCount (slot); bad > 0)
                logMessage ("    " + d.name + " produced " + String ((int64) bad) + " invalid samples; its guard silenced them");

            if (d.isInstrument)
                expect (engine.meter.peakEver.load() > 0.0f || d.name.containsIgnoreCase ("geonkick"),
                        d.name + " made a sound");

            engine.clearSlot (slot);
            ++tested;
        }

        logMessage ("    " + String (tested) + " plugins tested");
        expect (tested > 0);
    }

    void containNaN()
    {
        beginTest ("a plugin that outputs NaN is contained in its slot and reported");
        const auto dir = testutil::freshDir ("nan-chain");
        scanDir.getChildFile ("settings.xml").copyFileTo (dir.getChildFile ("settings.xml"));
        HostEngine engine (offline (dir));
        const auto synth = testutil::pickPlugin (engine.knownPlugins, true, testutil::preferredSynths());
        const auto delay = testutil::pickPlugin (engine.knownPlugins, false, { "ZamDelay" });

        OwnedArray<PluginDescription> found;
        if (auto* lv2 = findFormat (engine.formatManager, "LV2"))
            lv2->findAllTypesForFile (found, "urn:minihost:test:nan");

        expect (synth && delay && found.size() == 1, "Nekobi, ZamDelay and the NaN fixture are available");
        if (synth && delay && found.size() == 1)
        {
            engine.loadPlugin (0, *synth);
            engine.loadPlugin (1, *found[0]);
            engine.loadPlugin (2, *delay);
            expect (waitForLoads (engine));

            engine.sequencer().playing = true;
            renderSeconds (engine, 1.0);
            testutil::pumpFor (1200);
            expectEquals ((int) engine.meter.nonFiniteSamples.load(), 0, "no NaN reached the output");
            expect (engine.getSlotProblem (1).contains ("invalid samples"), "FX 1 reports: " + engine.getSlotProblem (1));
            expect (engine.getLastError().contains ("MiniHost Test NaN"), engine.getLastError());

            engine.clearSlot (1);
            expect (renderSeconds (engine, 1.0) > 0.001f, "the delay after it still works once it's removed");
        }
    }

    void playSynthAndEffects()
    {
        beginTest ("a synth and five effects play three seconds of the sequencer");
        HostEngine engine (offline (scanDir));
        const auto synth = testutil::pickPlugin (engine.knownPlugins, true, testutil::preferredSynths());
        expect (synth.has_value(), "a synth is available");
        if (! synth)
            return;

        engine.loadPlugin (0, *synth);
        StringArray chain { synth->name };
        int slot = 1;
        for (const auto& effectName : testutil::preferredEffects())
        {
            if (auto fx = testutil::pickPlugin (engine.knownPlugins, false, { effectName }, false); fx && slot < 6)
            {
                engine.loadPlugin (slot++, *fx);
                chain.add (fx->name);
            }
        }
        while (slot < 6)
        {
            auto fx = testutil::pickPlugin (engine.knownPlugins, false, {});
            if (! fx)
                break;
            engine.loadPlugin (slot++, *fx);
            chain.add (fx->name);
        }

        expect (waitForLoads (engine), "all loaded");
        logMessage ("    " + chain.joinIntoString (" -> "));
        for (int i = 0; i < slot; ++i)
            expect (! engine.isSlotEmpty (i), "slot " + String (i) + " loaded");

        auto& seq = engine.sequencer();
        for (auto& step : engine.simpleSequence().steps)
        {
            step.on = true;
            step.velocity = 110;
        }
        engine.simpleSequenceChanged();
        const auto notesBefore = seq.notesSent.load();
        seq.playing = true;
        const float peak = renderSeconds (engine, 3.0);
        const auto notes = (int) (seq.notesSent.load() - notesBefore);
        logMessage ("    peak " + String (Decibels::gainToDecibels (peak), 1) + " dB, " + String (notes) + " notes");

        // 3 s rounds up to whole 512-sample blocks; a note every 6000 samples from sample 0
        const int samples = (int) std::ceil (3.0 * 48000.0 / 512.0) * 512;
        expectEquals (notes, (samples - 1) / 6000 + 1);
        expect (peak > 0.001f, "audible (peak " + String (peak) + ")");
        expect (peak < 4.0f, "no runaway gain");
        expectEquals ((int) engine.meter.nonFiniteSamples.load(), 0);

        for (int i = 1; i < slot; ++i) engine.setBypassed (i, true);
        expect (renderSeconds (engine, 1.0) > 0.001f, "audible with every effect bypassed");
        for (int i = 1; i < slot; ++i) engine.setBypassed (i, false);

        engine.saveSession();

        seq.playing = false;
        engine.clearSlot (0);
        renderSeconds (engine, 0.1);
        expectEquals (renderSeconds (engine, 0.5), 0.0f, "silent without a synth");
        expect (! engine.isChainConnected());
    }

    void playSimpleSequence()
    {
        beginTest ("the Simple sequencer plays a real synth: 16 steps in Ping-pong, with a rest, a skip, and slides, one onto the same note");
        HostEngine engine (offline (scanDir));
        const auto synth = testutil::pickPlugin (engine.knownPlugins, true, testutil::preferredSynths());
        expect (synth.has_value());
        if (! synth)
            return;

        engine.loadPlugin (0, *synth);
        expect (waitForLoads (engine));

        auto& sequence = engine.simpleSequence();
        sequence = {};
        sequence.direction = simple::Direction::pingPong;
        for (int i = 0; i < simple::maxSteps; ++i)
        {
            auto& step = sequence.steps[(size_t) i];
            step.note = 48 + i;
            step.velocity = 110;
        }
        sequence.steps[4].on = false;    // a rest
        sequence.steps[9].active = false;  // skipped
        sequence.steps[2].slide = true;    // into step 4's note
        sequence.steps[6].slide = true;    // into step 8, the same note, so it's held
        sequence.steps[7].note = sequence.steps[6].note;
        engine.simpleSequenceChanged();

        auto& seq = engine.sequencer();
        seq.mode = (int) StepSequencer::Mode::simple;
        seq.bpm = 120.0;
        const auto notesBefore = seq.notesSent.load();
        seq.playing = true;
        const float peak = renderSeconds (engine, 4.0); // 32 steps: 15 forward, 13 back, then steps 1 to 4
        const int notes = (int) (seq.notesSent.load() - notesBefore);

        logMessage ("    " + String (notes) + " notes, peak " + String (Decibels::gainToDecibels (peak), 1) + " dB");
        expect (peak > 0.001f, "audible");
        expectEquals (notes, 13 + 12 + 4, "forward: 15 steps less the rest and the held same note; back: 13 less the rest; then 4");
        expectEquals ((int) engine.meter.nonFiniteSamples.load(), 0);
    }

    void playPatterns()
    {
        beginTest ("the Pattern sequencer plays a real synth: notes, retrigs and a chain");
        HostEngine engine (offline (scanDir));
        const auto synth = testutil::pickPlugin (engine.knownPlugins, true, testutil::preferredSynths());
        expect (synth.has_value());
        if (synth)
        {
            engine.loadPlugin (0, *synth);
            expect (waitForLoads (engine));

            auto& project = engine.patternProject();
            for (int step = 0; step < 16; step += 2)
                project.patterns[0].trigs[(size_t) step] = { .on = true, .note = 48 + step, .velocity = 110 };
            project.patterns[0].trigs[6].retrig = { .on = true, .rateIndex = 12, .length = 2.0, .fade = -64 };
            project.patterns[1].length = 8;
            project.patterns[1].trigs[0] = { .on = true, .note = 72, .velocity = 120, .length = 4.0 };
            project.chain = { 0, 1 };
            engine.patternsChanged();

            auto& seq = engine.sequencer();
            seq.mode = (int) StepSequencer::Mode::pattern;
            seq.bpm = 120.0;
            const auto notesBefore = seq.notesSent.load();
            seq.playing = true;
            const float peak = renderSeconds (engine, 4.0); // pattern 0 (2 s), pattern 1 (1 s), pattern 0 again
            const int notes = (int) (seq.notesSent.load() - notesBefore);

            logMessage ("    " + String (notes) + " notes, peak " + String (Decibels::gainToDecibels (peak), 1) + " dB");
            expect (peak > 0.001f, "audible");
            expectEquals (notes, 8 + 3 + 1 + 4 + 3, "A: 8 trigs and 3 retrigs; B: 1 note; A again for 8 steps: 4 trigs and 3 retrigs");
            expectEquals ((int) engine.meter.nonFiniteSamples.load(), 0);
        }
    }

    void recordLive()
    {
        beginTest ("a phrase recorded live through a real synth is heard while recording, and plays back");
        HostEngine engine (offline (scanDir));
        const auto synth = testutil::pickPlugin (engine.knownPlugins, true, testutil::preferredSynths());
        expect (synth.has_value());
        if (synth)
        {
            engine.loadPlugin (0, *synth);
            expect (waitForLoads (engine));

            auto& seq = engine.sequencer();
            seq.mode = (int) StepSequencer::Mode::pattern;
            seq.bpm = 120.0;
            seq.recording = true;
            seq.playing = true;

            // One pass of A01 (2 s), playing four notes a beat apart as from a MIDI keyboard
            const int step = 6000, block = 512;
            AudioBuffer<float> buffer (2, block);
            float peakWhileRecording = 0.0f;
            for (int64 at = 0; at < 16 * step; at += block)
            {
                MidiBuffer in;
                for (int n = 0; n < 4; ++n)
                {
                    const int64 noteAt = (int64) n * 4 * step + 1000; // 4/24 of a step late
                    if (noteAt >= at && noteAt < at + block)
                        in.addEvent (MidiMessage::noteOn (1, 48 + 5 * n, (uint8) 100), (int) (noteAt - at));
                    if (noteAt + 2 * step >= at && noteAt + 2 * step < at + block)
                        in.addEvent (MidiMessage::noteOff (1, 48 + 5 * n), (int) (noteAt + 2 * step - at));
                }
                buffer.clear();
                engine.renderOffline (buffer, in);
                peakWhileRecording = jmax (peakWhileRecording, buffer.getMagnitude (0, block));
            }
            engine.applyRecordedNotes();
            seq.recording = false;

            const auto& p = engine.patternProject().patterns[0];
            int recorded = 0;
            for (int n = 0; n < 4; ++n)
            {
                const auto& t = p.trigs[(size_t) (n * 4)];
                recorded += t.on && t.note == 48 + 5 * n && t.nudge == 4 && exactlyEqual (t.length, 2.0) ? 1 : 0;
            }
            expectEquals (recorded, 4, "four notes on steps 1, 5, 9 and 13, nudged 4/24 late, two steps long");
            expect (peakWhileRecording > 0.001f, "the synth was heard while recording");

            const auto notesBefore = seq.notesSent.load();
            const float peak = renderSeconds (engine, 2.0);
            expectEquals ((int) (seq.notesSent.load() - notesBefore), 4, "the take plays back");
            expect (peak > 0.001f, "audible");
            expectEquals ((int) engine.meter.nonFiniteSamples.load(), 0);
        }
    }

    void pasteAndProgramChange()
    {
        beginTest ("steps copied into another pattern, switched to by program change, play through a real synth");
        HostEngine engine (offline (scanDir));
        const auto synth = testutil::pickPlugin (engine.knownPlugins, true, testutil::preferredSynths());
        expect (synth.has_value());
        if (synth)
        {
            engine.loadPlugin (0, *synth);
            expect (waitForLoads (engine));

            // A01: eight notes; copy steps 1 and 3 to A02 starting at step 5
            auto& project = engine.patternProject();
            for (int step = 0; step < 16; step += 2)
            {
                auto& t = project.patterns[0].trigs[(size_t) step];
                t.on = true;
                t.note = 48 + step;
            }
            auto& editor = engine.patternEditor();
            editor.copy (project, { .scope = pattern::Scope::steps, .pattern = 0, .page = 0, .steps = { 0, 2 }, .target = 0 });
            const auto pasted = editor.paste (project, { .scope = pattern::Scope::steps, .pattern = 1, .page = 0, .steps = {}, .target = 4 });
            expectEquals (pasted, String ("paste A01 steps 1, 3 at A02 steps 5, 7"));
            engine.patternsChanged();

            auto& seq = engine.sequencer();
            seq.mode = (int) StepSequencer::Mode::pattern;
            seq.bpm = 120.0;
            const auto notesBefore = seq.notesSent.load();
            seq.playing = true;

            // Six seconds: one pass of A01 (2 s), then two of A02, chosen by a program change half way through A01
            constexpr int block = 512;
            AudioBuffer<float> buffer (2, block);
            float peak = 0.0f;
            bool sent = false;
            for (int64 at = 0; at < 6 * 48000; at += block)
            {
                MidiBuffer in;
                if (! sent && at >= 48000)
                {
                    in.addEvent (MidiMessage::programChange (1, 1), 0);
                    sent = true;
                }
                buffer.clear();
                engine.renderOffline (buffer, in);
                peak = jmax (peak, buffer.getMagnitude (0, block));
            }
            engine.applyProgramChange();

            const int notes = (int) (seq.notesSent.load() - notesBefore);
            logMessage ("    " + String (notes) + " notes, peak " + String (Decibels::gainToDecibels (peak), 1) + " dB");
            expectEquals (notes, 8 + 2 + 2, "A01's eight, then A02's two on each of its two passes");
            expectEquals (seq.patternPlayer().playingPattern.load(), 1);
            expect (peak > 0.001f, "audible");
            expectEquals ((int) engine.meter.nonFiniteSamples.load(), 0);
        }
    }

    void restoreChain()
    {
        beginTest ("the saved chain comes back after a restart, and plays");
        HostEngine engine (offline (scanDir));
        engine.restoreSession();
        expect (waitForLoads (engine), "restored plugins loaded");

        int slotsInFile = 0;
        if (const auto xml = XmlDocument::parse (scanDir.getChildFile ("session.xml")))
        {
            for (auto* e : xml->getChildWithTagNameIterator ("Slot"))
            {
                ++slotsInFile;
                const int slot = e->getIntAttribute ("index");
                const auto* plugin = e->getChildByName ("PLUGIN");
                expect (plugin != nullptr && engine.getSlotName (slot) == plugin->getStringAttribute ("name"),
                        "slot " + String (slot) + " is " + engine.getSlotName (slot));
            }
        }
        expect (slotsInFile >= 2, "the session had a synth and effects");

        engine.sequencer().playing = true;
        expect (renderSeconds (engine, 1.0) > 0.001f, "audible");
    }

    void loadOldSessionPath()
    {
        beginTest ("a session from an older version, with the .so path inside the VST3 bundle, still loads");
        const auto dir = testutil::freshDir ("old-session");
        scanDir.getChildFile ("settings.xml").copyFileTo (dir.getChildFile ("settings.xml"));
        const HostEngine probe (offline (dir));
        const auto synth = testutil::pickPlugin (probe.knownPlugins, true, testutil::preferredSynths());
        expect (synth && synth->pluginFormatName == "VST3", "a VST3 synth is available");

        if (synth && synth->pluginFormatName == "VST3")
        {
            const File bundle (synth->fileOrIdentifier);
            auto old = *synth;
            old.fileOrIdentifier = bundle.getChildFile ("Contents/x86_64-linux/" + bundle.getFileNameWithoutExtension() + ".so")
                                       .getFullPathName();

            XmlElement session ("MiniHostSession");
            auto* slot = session.createNewChildElement ("Slot");
            slot->setAttribute ("index", 0);
            slot->addChildElement (old.createXml().release());
            session.writeTo (dir.getChildFile ("session.xml"));

            HostEngine engine (offline (dir));
            engine.restoreSession();
            expect (waitForLoads (engine));
            expectEquals (engine.getSlotName (0), synth->name, engine.getLastError());
        }
    }

    void loadVersion1Session()
    {
        beginTest ("a session saved by MiniHost 1.0.0 opens with its plugins and their settings, and plays its steps");
        const auto dir = testutil::freshDir ("v1-session");
        const auto file = dir.getChildFile ("session.xml");
        expect (v1session::file().copyFileTo (file), "fixture copied from " + v1session::file().getFullPathName());
        // The scan finds the plugins wherever they're installed, not only at the session's paths
        scanDir.getChildFile ("settings.xml").copyFileTo (dir.getChildFile ("settings.xml"));

        HostEngine engine (offline (dir));
        engine.restoreSession();
        expect (waitForLoads (engine), "the plugins loaded");
        for (size_t slot = 0; slot < v1session::plugins.size(); ++slot)
        {
            const auto& want = v1session::plugins[slot];
            expectEquals (engine.getSlotName ((int) slot), want.name,
                          want.name + " didn't load: " + engine.getSlotProblem ((int) slot));
            expect (engine.isBypassed ((int) slot) == want.bypassed, want.name + (want.bypassed ? " is bypassed" : " isn't bypassed"));
        }

        // Two passes: the 16th step starts half a step before the end, so each step that's on sounds twice.
        // Steps that aren't restored would change the count, as a new session has other steps on.
        auto& seq = engine.sequencer();
        const auto notesBefore = seq.notesSent.load();
        seq.playing = true;
        const float peak = renderSeconds (engine, 15.5 * 60.0 / v1session::bpm / 4.0);
        seq.playing = false;
        const auto stepsOn = std::count_if (v1session::steps.begin(), v1session::steps.end(),
                                            [] (const v1session::Step& s) { return s.on; });
        const auto notes = (int) (seq.notesSent.load() - notesBefore);
        logMessage ("    " + String (notes) + " notes, peak " + String (Decibels::gainToDecibels (peak), 1) + " dB");
        expectEquals (notes, 2 * (int) stepsOn);
        expect (peak > 0.001f, "audible (peak " + String (peak) + ")");
        expectEquals ((int) engine.meter.nonFiniteSamples.load(), 0);

        // The plugins kept the settings made in v1.0.0: saving the session writes them back
        engine.saveSession();
        const auto saved = XmlDocument::parse (file);
        expect (saved != nullptr, "saved again");
        int slotsSaved = 0;
        if (saved != nullptr)
        {
            for (auto* slot : saved->getChildWithTagNameIterator ("Slot"))
            {
                const int index = slot->getIntAttribute ("index", -1);
                if (! isPositiveAndBelow (index, (int) v1session::plugins.size()))
                    continue;
                ++slotsSaved;
                const auto& want = v1session::plugins[(size_t) index];
                for (const auto& [parameter, value] : want.changedParameters)
                    expectEquals (dpfParameter (*slot, parameter), value, want.name + " " + parameter);
            }
        }
        expectEquals (slotsSaved, (int) v1session::plugins.size(), "every plugin saved again");
    }

    void loadAndClearQuickly()
    {
        beginTest ("loading and clearing a slot quickly ends with the last request");
        HostEngine engine (offline (scanDir));
        const auto synth = testutil::pickPlugin (engine.knownPlugins, true, testutil::preferredSynths());
        const auto fx = testutil::pickPlugin (engine.knownPlugins, false, testutil::preferredEffects());
        expect (synth && fx);

        if (synth && fx)
        {
            for (int i = 0; i < 10; ++i)
            {
                engine.loadPlugin (1, *fx);
                if (i % 3 == 0)
                    engine.clearSlot (1);
            }
            engine.loadPlugin (1, *fx);
            engine.loadPlugin (0, *synth);
            engine.clearSlot (0);
            engine.loadPlugin (0, *synth);

            expect (waitForLoads (engine));
            expect (! engine.isSlotEmpty (0) && ! engine.isSlotEmpty (1), "both slots ended up loaded");
            engine.sequencer().playing = true;
            expect (renderSeconds (engine, 0.5) > 0.0f);
        }
    }

    File scanDir;           // the full scan's settings, which later sections start from
    int expectedUsable = 0; // plugins the full scan accepted
};

namespace
{
    IntegrationTests integrationTests;
}
