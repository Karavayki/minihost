#include "PluginValidator.h"
#include "Log.h"
#include <csignal>
#include <sys/prctl.h>
#include <unistd.h>

using namespace juce;

namespace
{
    // Two overlapping notes, both released before the silent second half of the test
    void addTestNotes (MidiBuffer& midi, int block, int numBlocks)
    {
        if (block == 0)
            midi.addEvent (MidiMessage::noteOn (1, 60, (uint8) 100), 0);

        if (block == numBlocks / 10)
            midi.addEvent (MidiMessage::noteOn (1, 64, (uint8) 80), 100);

        if (block == numBlocks * 4 / 10)
        {
            midi.addEvent (MidiMessage::noteOff (1, 60), 0);
            midi.addEvent (MidiMessage::noteOff (1, 64), 1);
        }
    }

    // A 440 Hz sine into the first numChannels channels, continuing from phase
    void writeSine (AudioBuffer<float>& buffer, int numChannels, double sampleRate, double& phase)
    {
        for (int i = 0; i < buffer.getNumSamples(); ++i)
        {
            const auto value = 0.5f * (float) std::sin (phase);
            phase += MathConstants<double>::twoPi * 440.0 / sampleRate;
            for (int ch = 0; ch < numChannels; ++ch)
                buffer.setSample (ch, i, value);
        }
    }

    // Raises peak to the loudest finite sample in the first numChannels channels, and
    // returns how many samples weren't finite
    int64 checkOutput (const AudioBuffer<float>& buffer, int numChannels, float& peak)
    {
        int64 nonFinite = 0;
        for (int ch = 0; ch < numChannels; ++ch)
        {
            for (int i = 0; i < buffer.getNumSamples(); ++i)
            {
                const auto value = buffer.getSample (ch, i);
                if (std::isfinite (value))
                    peak = jmax (peak, std::abs (value));
                else
                    ++nonFinite;
            }
        }
        return nonFinite;
    }

    // One test round on a fresh instance. Runs in the helper process: a crash or
    // hang in here is caught by the parent watching it.
    String testOnce (AudioPluginFormatManager& formats, const PluginDescription& d,
                     double sampleRate, int blockSize, float& peak)
    {
        String error;
        auto plugin = formats.createPluginInstance (d, sampleRate, blockSize, error);
        if (plugin == nullptr)
            return "load-failed " + error;

        requestStereoLayout (*plugin);
        plugin->setRateAndBufferSizeDetails (sampleRate, blockSize);
        plugin->prepareToPlay (sampleRate, blockSize);

        const int ins = plugin->getTotalNumInputChannels();
        const int outs = plugin->getTotalNumOutputChannels();
        const int numBlocks = (int) sampleRate / blockSize; // about one second
        const bool sendNotes = d.isInstrument || plugin->acceptsMidi();

        AudioBuffer<float> buffer (jmax (1, ins, outs), blockSize);
        MidiBuffer midi;
        int64 nonFinite = 0;
        double phase = 0.0;

        for (int block = 0; block < numBlocks; ++block)
        {
            buffer.clear();
            midi.clear();

            if (sendNotes)
                addTestNotes (midi, block, numBlocks);

            // A sine into every input for the first half, then silence to exercise tails
            if (block < numBlocks / 2)
                writeSine (buffer, ins, sampleRate, phase);

            plugin->processBlock (buffer, midi);
            nonFinite += checkOutput (buffer, outs, peak);
        }

        // Saving and restoring state is a common place for plugins to crash
        MemoryBlock state;
        plugin->getStateInformation (state);
        if (state.getSize() > 0)
            plugin->setStateInformation (state.getData(), (int) state.getSize());

        plugin->releaseResources();
        plugin = nullptr;

        return nonFinite > 0 ? "nan " + String (nonFinite) + " non-finite output samples" : String ("ok");
    }

    // Two rounds with different settings: intermittent bugs such as heap
    // corruption are much more likely to show up in the second one.
    String testPlugin (AudioPluginFormatManager& formats, const PluginDescription& d, float& peak)
    {
        for (auto [sampleRate, blockSize] : { std::pair { 48000.0, 512 }, std::pair { 44100.0, 256 } })
            if (auto result = testOnce (formats, d, sampleRate, blockSize, peak); result != "ok")
                return result;
        return "ok";
    }
}

//==============================================================================
void exitWithParent()
{
    prctl (PR_SET_PDEATHSIG, SIGKILL);
    if (getppid() == 1) // the parent died before prctl took effect
        std::_Exit (1);
}

int runValidateChild (const StringArray& args)
{
    // --validate <list.xml> <first index> <results.txt> <log file>
    const auto i = args.indexOf ("--validate");
    if (i < 0 || args.size() < i + 5)
        return 2;

    exitWithParent();

    const File listFile (args[i + 1]);
    const int first = args[i + 2].getIntValue();
    const File resultFile (args[i + 3]);
    mlog::init (File (args[i + 4]), false);

    Array<PluginDescription> plugins;
    if (auto xml = XmlDocument::parse (listFile))
    {
        for (auto* e : xml->getChildWithTagNameIterator ("PLUGIN"))
        {
            PluginDescription d;
            if (d.loadFromXml (*e))
                plugins.add (d);
        }
    }

    AudioPluginFormatManager formats;
    addDefaultFormatsToManager (formats);

    FileOutputStream results (resultFile);
    if (! results.openedOk())
        return 3;

    // The parent reads this file while we run: BEGIN n before testing plugin n, END n <result> after.
    for (int n = first; n < plugins.size(); ++n)
    {
        const auto& d = plugins.getReference (n);
        results << "BEGIN " << n << "\n";
        results.flush();

        mlog::setActivity ("testing " + d.pluginFormatName + " '" + d.name + "'");
        mlog::info ("validate: " + d.pluginFormatName + " '" + d.name + "' " + d.fileOrIdentifier);

        const auto start = Time::getMillisecondCounter();
        float peak = 0.0f;
        const auto result = testPlugin (formats, d, peak);

        mlog::info ("validate:   " + result + " in " + String (Time::getMillisecondCounter() - start) + " ms, peak "
                    + (peak > 0.0f ? String (Decibels::gainToDecibels (peak), 1) + " dB" : String ("silent")));
        results << "END " << n << " " << result.replace ("\n", " ") << "\n";
        results.flush();
    }

    mlog::shutdown();
    return 0;
}

//==============================================================================
namespace
{
    // Results shared by the lanes below
    struct SharedResults
    {
        CriticalSection lock;
        std::map<String, ValidationOutcome> outcomes;
        std::atomic<int> started { 0 }, helperRuns { 0 };
    };

    // Tests one share of the plugins, one helper process at a time. When a
    // helper crashes or hangs, the plugin it was on fails and a new helper
    // carries on with the next one.
    class Lane
    {
    public:
        Lane (const Array<PluginDescription>& share, String laneTag, int numPluginsInAllLanes,
              SharedResults& sharedResults, const std::function<bool()>& exitRequested,
              const PluginValidator::Progress& progressCallback)
            : plugins (share), tag (std::move (laneTag)), totalPlugins (numPluginsInAllLanes), shared (sharedResults),
              shouldExit (exitRequested), progress (progressCallback)
        {
        }

        void run()
        {
            XmlElement listXml ("LIST");
            for (const auto& d : plugins)
                listXml.addChildElement (d.createXml().release());
            listXml.writeTo (listFile);

            while (next < plugins.size() && ! shouldExit())
                if (! runHelper())
                    break;

            listFile.deleteFile();
        }

    private:
        // Runs one helper process, starting at the next untested plugin, until it
        // exits, hangs or is stopped. False if the helper couldn't be started.
        bool runHelper()
        {
            const auto runNumber = String (++shared.helperRuns);
            resultFile = tempDir.getChildFile (tag + "-" + runNumber + ".txt");
            const auto helperLog = tempDir.getChildFile (tag + "-" + runNumber + ".log");
            const auto exe = File::getSpecialLocation (File::currentExecutableFile).getFullPathName();

            ChildProcess helper;
            if (! helper.start (StringArray { exe, "--validate", listFile.getFullPathName(), String (next),
                                              resultFile.getFullPathName(), helperLog.getFullPathName() }, 0))
            {
                mlog::error ("validate: couldn't start the helper process");
                return false;
            }

            current = -1;
            linesRead = 0;
            helperStarted = false;
            lastProgress = Time::getMillisecondCounter();
            watch (helper);

            // Copy the helper's log into ours so everything is in one place
            for (const auto& line : StringArray::fromLines (helperLog.loadFileAsString()))
                if (line.isNotEmpty())
                    mlog::write ("CHILD", line);

            helperLog.deleteFile();
            resultFile.deleteFile();
            return true;
        }

        // Reads the helper's results as they come, until it exits, stops responding
        // or the validation is stopped
        void watch (ChildProcess& helper)
        {
            for (;;)
            {
                const bool exited = helper.waitForProcessToFinish (50);
                readResults();

                if (exited)
                {
                    helperExited ((int) helper.getExitCode());
                    return;
                }

                if (const auto limit = getTimeLimitMs(); Time::getMillisecondCounter() - lastProgress > limit)
                {
                    helper.kill();
                    helperHung (limit);
                    return;
                }

                if (shouldExit())
                {
                    helper.kill();
                    return;
                }
            }
        }

        void helperExited (int exitCode)
        {
            if (current >= 0)
            {
                fail ("crashed", "helper died (exit " + String (exitCode) + ")");
            }
            else if (exitCode != 0 && ! helperStarted)
            {
                mlog::error ("validate: helper failed before testing anything (exit " + String (exitCode) + "), giving up");
                next = plugins.size();
            }
        }

        void helperHung (uint32 limitMs)
        {
            if (current >= 0)
            {
                fail ("hung", "no response for " + String (limitMs / 1000) + " s");
            }
            else
            {
                mlog::error ("validate: helper stuck while starting, giving up");
                next = plugins.size();
            }
        }

        // How long the helper may go without reporting: loading the plugin list and
        // the first plugin takes longer than moving on to the next one
        uint32 getTimeLimitMs() const
        {
            return (uint32) (helperStarted ? PluginValidator::perPluginTimeoutMs.load()
                                           : PluginValidator::startupTimeoutMs.load());
        }

        void readResults()
        {
            auto lines = StringArray::fromLines (resultFile.loadFileAsString());
            lines.removeEmptyStrings();

            for (int n = linesRead; n < lines.size(); ++n)
                readLine (lines[n]);

            linesRead = lines.size();
        }

        // "BEGIN n" before the helper tests plugin n, "END n <status> <detail>" after
        void readLine (const String& line)
        {
            const auto afterKeyword = line.fromFirstOccurrenceOf (" ", false, false);
            const auto index = afterKeyword.getIntValue();
            if (! isPositiveAndBelow (index, plugins.size()))
                return;

            if (line.startsWith ("BEGIN "))
            {
                current = index;
                helperStarted = true;
                if (progress)
                    progress (shared.started++, totalPlugins, plugins.getReference (index).name);
            }
            else if (line.startsWith ("END "))
            {
                const auto result = afterKeyword.fromFirstOccurrenceOf (" ", false, false);
                record (index, { .status = result.upToFirstOccurrenceOf (" ", false, false), .detail = result.fromFirstOccurrenceOf (" ", false, false) });
                current = -1;
                next = index + 1;
            }

            lastProgress = Time::getMillisecondCounter();
        }

        // The plugin the helper was on failed; the next helper starts after it
        void fail (const String& status, const String& detail)
        {
            const auto& d = plugins.getReference (current);
            record (current, { .status = status, .detail = detail });
            mlog::error ("validate: " + d.pluginFormatName + " '" + d.name + "' " + status + " (" + detail + ")");
            next = current + 1;
        }

        void record (int index, ValidationOutcome outcome)
        {
            const ScopedLock sl (shared.lock);
            shared.outcomes[plugins.getReference (index).createIdentifierString()] = std::move (outcome);
        }

        const Array<PluginDescription>& plugins;
        const String tag;
        const int totalPlugins;
        SharedResults& shared;
        const std::function<bool()>& shouldExit;
        const PluginValidator::Progress& progress;

        const File tempDir { File::getSpecialLocation (File::tempDirectory) };
        const File listFile { tempDir.getChildFile (tag + ".xml") };
        File resultFile;

        int next = 0;          // the first plugin not yet tested
        int current = -1;      // the plugin the helper is on: BEGIN seen, END not yet
        int linesRead = 0;     // of the helper's result file
        bool helperStarted = false;
        uint32 lastProgress = 0;
    };

    // Runs one lane on its own thread, so lanes can wait on their helpers side by side
    class LaneThread final : public Thread
    {
    public:
        LaneThread (int number, std::function<void()> body)
            : Thread ("validate-" + String (number)), work (std::move (body)) {}

        void run() override { work(); }

    private:
        std::function<void()> work;
    };
}

std::map<String, ValidationOutcome> PluginValidator::validate (const Array<PluginDescription>& plugins,
                                                               const std::function<bool()>& shouldExit,
                                                               const Progress& progress)
{
    if (plugins.isEmpty())
        return {};

    const int requested = numHelpers.load() > 0 ? numHelpers.load() : SystemStats::getNumCpus();
    const int numLanes = jlimit (1, jmin (8, plugins.size()), requested);
    const auto tag = "minihost-validate-" + String::toHexString (Random::getSystemRandom().nextInt64());
    const auto start = Time::getMillisecondCounter();

    mlog::info ("validate: testing " + String (plugins.size()) + " plugins in " + String (numLanes) + " parallel helper processes");

    // Plugins are dealt out in turn, so slow plugins that sit next to each other
    // in the list end up in different lanes
    std::vector<Array<PluginDescription>> shares ((size_t) numLanes);
    for (int i = 0; i < plugins.size(); ++i)
        shares[(size_t) (i % numLanes)].add (plugins.getReference (i));

    SharedResults shared;
    OwnedArray<LaneThread> lanes;
    for (int lane = 0; lane < numLanes; ++lane)
    {
        const auto& share = shares[(size_t) lane];
        const auto laneTag = tag + "-" + String (lane);
        lanes.add (new LaneThread (lane + 1, [&share, laneTag, &plugins, &shared, &shouldExit, &progress]
        {
            Lane (share, laneTag, plugins.size(), shared, shouldExit, progress).run();
        }))->startThread();
    }

    for (auto* lane : lanes)
        while (! lane->waitForThreadToExit (100)) {} // each lane stops promptly once shouldExit() is true

    int passed = 0;
    for (auto& [id, outcome] : shared.outcomes)
        if (outcome.isOk())
            ++passed;

    mlog::info ("validate: " + String (passed) + " passed, " + String ((int) shared.outcomes.size() - passed) + " failed, "
                + String (plugins.size() - (int) shared.outcomes.size()) + " not tested, "
                + String (shared.helperRuns.load()) + " helper runs, " + String ((Time::getMillisecondCounter() - start) / 1000.0, 1) + " s");
    return shared.outcomes;
}
