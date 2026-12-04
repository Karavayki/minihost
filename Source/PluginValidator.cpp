#include "PluginValidator.h"
#include "Log.h"
#include <csignal>
#include <sys/prctl.h>
#include <unistd.h>

using namespace juce;

namespace
{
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
        int64 badSamples = 0;
        double phase = 0.0;

        for (int block = 0; block < numBlocks; ++block)
        {
            buffer.clear();
            midi.clear();

            if (sendNotes)
            {
                if (block == 0)                 midi.addEvent (MidiMessage::noteOn (1, 60, (uint8) 100), 0);
                if (block == numBlocks / 10)    midi.addEvent (MidiMessage::noteOn (1, 64, (uint8) 80), 100);
                if (block == numBlocks * 4 / 10)
                {
                    midi.addEvent (MidiMessage::noteOff (1, 60), 0);
                    midi.addEvent (MidiMessage::noteOff (1, 64), 1);
                }
            }

            // A sine into every input for the first half, then silence to exercise tails
            if (block < numBlocks / 2)
            {
                for (int i = 0; i < blockSize; ++i)
                {
                    const auto value = 0.5f * (float) std::sin (phase);
                    phase += MathConstants<double>::twoPi * 440.0 / sampleRate;
                    for (int ch = 0; ch < ins; ++ch)
                        buffer.setSample (ch, i, value);
                }
            }

            plugin->processBlock (buffer, midi);

            for (int ch = 0; ch < outs; ++ch)
            {
                for (int i = 0; i < blockSize; ++i)
                {
                    const auto value = buffer.getSample (ch, i);
                    if (std::isfinite (value))
                        peak = jmax (peak, std::abs (value));
                    else
                        ++badSamples;
                }
            }
        }

        // Saving and restoring state is a common place for plugins to crash
        MemoryBlock state;
        plugin->getStateInformation (state);
        if (state.getSize() > 0)
            plugin->setStateInformation (state.getData(), (int) state.getSize());

        plugin->releaseResources();
        plugin.reset();

        return badSamples > 0 ? "nan " + String (badSamples) + " non-finite output samples" : String ("ok");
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
    void runLane (const Array<PluginDescription>& plugins, const String& tag, int totalPlugins, SharedResults& shared,
                  const std::function<bool()>& shouldExit, const PluginValidator::Progress& progress)
    {
        const auto tempDir = File::getSpecialLocation (File::tempDirectory);
        const auto listFile = tempDir.getChildFile (tag + ".xml");
        const auto exe = File::getSpecialLocation (File::currentExecutableFile).getFullPathName();
        const int total = plugins.size();

        XmlElement listXml ("LIST");
        for (auto& d : plugins)
            listXml.addChildElement (d.createXml().release());
        listXml.writeTo (listFile);

        auto record = [&] (int index, ValidationOutcome outcome)
        {
            const ScopedLock sl (shared.lock);
            shared.outcomes[plugins.getReference (index).createIdentifierString()] = std::move (outcome);
        };

        int next = 0;
        while (next < total && ! shouldExit())
        {
            const auto run = String (++shared.helperRuns);
            const auto resultFile = tempDir.getChildFile (tag + "-" + run + ".txt");
            const auto helperLog = tempDir.getChildFile (tag + "-" + run + ".log");

            ChildProcess helper;
            if (! helper.start (StringArray { exe, "--validate", listFile.getFullPathName(), String (next),
                                              resultFile.getFullPathName(), helperLog.getFullPathName() }, 0))
            {
                mlog::error ("validate: couldn't start the helper process");
                break;
            }

            int current = -1; // the plugin the helper is on: BEGIN seen, END not yet
            int linesRead = 0;
            bool helperStarted = false;
            auto lastProgress = Time::getMillisecondCounter();

            auto readResults = [&]
            {
                auto lines = StringArray::fromLines (resultFile.loadFileAsString());
                lines.removeEmptyStrings();

                for (int n = linesRead; n < lines.size(); ++n)
                {
                    const auto& line = lines[n];
                    const auto index = line.fromFirstOccurrenceOf (" ", false, false).getIntValue();
                    if (! isPositiveAndBelow (index, total))
                        continue;

                    if (line.startsWith ("BEGIN "))
                    {
                        current = index;
                        helperStarted = true;
                        if (progress)
                            progress (shared.started++, totalPlugins, plugins.getReference (index).name);
                    }
                    else if (line.startsWith ("END "))
                    {
                        const auto result = line.fromFirstOccurrenceOf (" ", false, false).fromFirstOccurrenceOf (" ", false, false);
                        record (index, { result.upToFirstOccurrenceOf (" ", false, false), result.fromFirstOccurrenceOf (" ", false, false) });
                        current = -1;
                        next = index + 1;
                    }

                    lastProgress = Time::getMillisecondCounter();
                }

                linesRead = lines.size();
            };

            auto fail = [&] (const String& status, const String& detail)
            {
                const auto& d = plugins.getReference (current);
                record (current, { status, detail });
                mlog::error ("validate: " + d.pluginFormatName + " '" + d.name + "' " + status + " (" + detail + ")");
                next = current + 1;
            };

            for (;;)
            {
                const bool exited = helper.waitForProcessToFinish (50);
                readResults();

                if (exited)
                {
                    const auto exitCode = (int) helper.getExitCode();
                    if (current >= 0)
                    {
                        fail ("crashed", "helper died (exit " + String (exitCode) + ")");
                    }
                    else if (exitCode != 0 && ! helperStarted)
                    {
                        mlog::error ("validate: helper failed before testing anything (exit " + String (exitCode) + "), giving up");
                        next = total;
                    }
                    break;
                }

                const auto limit = (uint32) (helperStarted ? PluginValidator::perPluginTimeoutMs.load()
                                                           : PluginValidator::startupTimeoutMs.load());
                if (Time::getMillisecondCounter() - lastProgress > limit)
                {
                    helper.kill();
                    if (current >= 0)
                    {
                        fail ("hung", "no response for " + String (limit / 1000) + " s");
                    }
                    else
                    {
                        mlog::error ("validate: helper stuck while starting, giving up");
                        next = total;
                    }
                    break;
                }

                if (shouldExit())
                {
                    helper.kill();
                    break;
                }
            }

            // Copy the helper's log into ours so everything is in one place
            for (auto& line : StringArray::fromLines (helperLog.loadFileAsString()))
                if (line.isNotEmpty())
                    mlog::write ("CHILD", line);

            helperLog.deleteFile();
            resultFile.deleteFile();
        }

        listFile.deleteFile();
    }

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
            runLane (share, laneTag, plugins.size(), shared, shouldExit, progress);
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
