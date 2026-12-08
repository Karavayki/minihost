// MiniHost test runner.
//
//   MiniHostTests [--category unit|integration|gui] [--out <dir>] [--section-timeout <seconds>]
//
// Exits with 0 when every check passed, and with 77 (ctest's "skipped") when they did but quick
// mode left part of the run out. The full log, including the helper
// processes' logs, goes to <out>/tests.log; results and failures go to stdout.
// Like the app, this binary also acts as the scan and validation helper.

#include <juce_gui_basics/juce_gui_basics.h>
#include "TestHelpers.h"
#include "PluginScanner.h"
#include <cstdlib>
#include <iostream>

using namespace juce;

File& testutil::outDir()
{
    static File dir = File::getSpecialLocation (File::tempDirectory).getChildFile ("minihost-tests");
    return dir;
}

namespace
{
    UnitTestRunner* currentRunner = nullptr;
    StringArray partialRuns;
}

int testutil::numFailuresSoFar()
{
    int failures = 0;
    for (int i = 0; currentRunner != nullptr && i < currentRunner->getNumResults(); ++i)
        failures += currentRunner->getResult (i)->failures;
    return failures;
}

void testutil::notePartialRun (const String& what)
{
    partialRuns.add (what);
}

namespace
{
    // Gives up on a test section that runs past its time budget, naming the
    // section, instead of leaving the run hanging until ctest's timeout.
    class SectionWatchdog final : public Thread
    {
    public:
        explicit SectionWatchdog (int budgetSeconds) : Thread ("test-watchdog"), budgetMs (budgetSeconds * 1000) {}

        ~SectionWatchdog() override { stopThread (2000); }

        void sectionStarted (const String& name)
        {
            const ScopedLock sl (lock);
            section = name;
            startedAt = Time::getMillisecondCounter();
        }

        void run() override
        {
            while (! threadShouldExit())
            {
                wait (500);

                String name;
                uint32 started = 0;
                {
                    const ScopedLock sl (lock);
                    name = section;
                    started = startedAt;
                }

                if (name.isNotEmpty() && Time::getMillisecondCounter() - started > (uint32) budgetMs)
                {
                    const auto message = "test section '" + name + "' ran past its " + String (budgetMs / 1000)
                                       + " s budget, while: " + mlog::getActivity() + ". Giving up.";
                    mlog::write ("FATAL", message);
                    std::cout << "\nFATAL: " << message << '\n';
                    std::_Exit (4);
                }
            }
        }

    private:
        const int budgetMs;
        CriticalSection lock;
        String section;
        uint32 startedAt = 0;
    };

    class Runner final : public UnitTestRunner
    {
    public:
        explicit Runner (SectionWatchdog& w) : watchdog (w) {}

        void logMessage (const String& message) override
        {
            mlog::write ("TEST ", message);
            if (message.startsWith ("Starting tests in: "))
                watchdog.sectionStarted (message.fromFirstOccurrenceOf (": ", false, false).trimCharactersAtEnd ("."));
        }

    private:
        SectionWatchdog& watchdog;
    };

    // Everything that ran passed, but not everything ran
    void reportPartialRun()
    {
        std::cout << "===== partial run, so not reported as a pass =====\n";
        for (const auto& what : partialRuns)
            std::cout << "  skipped: " << what << "\n";
        mlog::info ("test: partial run, exiting 77");
    }

    // ctest reads 0 as passed, 77 as skipped (its SKIP_RETURN_CODE for these tests) and anything else as failed
    int exitCode (int numResults, int failed, bool partial)
    {
        if (numResults == 0 || failed > 0)
            return 1;
        return partial ? 77 : 0;
    }

    int argValue (const StringArray& args, const String& name, int fallback)
    {
        const auto i = args.indexOf (name);
        return i >= 0 && i + 1 < args.size() ? args[i + 1].getIntValue() : fallback;
    }
}

int main (int argc, char* argv[])
{
    StringArray args;
    for (int i = 1; i < argc; ++i)
        args.add (String::fromUTF8 (argv[i]));

    const ScopedJuceInitialiser_GUI juceInitialiser;

    if (args.contains ("--scan-one"))
        return runScanOneChild (args);
    if (args.contains ("--validate"))
        return runValidateChild (args);

    String category;
    if (const auto i = args.indexOf ("--category"); i >= 0 && i + 1 < args.size())
        category = args[i + 1];
    if (const auto i = args.indexOf ("--out"); i >= 0 && i + 1 < args.size())
        testutil::outDir() = File::getCurrentWorkingDirectory().getChildFile (args[i + 1]);

    // The integration tests also scan LV2 plugins built to crash, hang and output
    // NaN. The helper processes inherit this variable.
    if (category == "integration")
    {
        // NOLINTNEXTLINE(concurrency-mt-unsafe): no other thread has started yet
        setenv ("LV2_PATH", (String (MINIHOST_FIXTURE_DIR) + "/lv2").toRawUTF8(), 1);
    }

    testutil::outDir().createDirectory();
    const auto logFile = testutil::outDir().getChildFile ("tests.log");
    logFile.deleteFile();
    mlog::init (logFile, true);
    mlog::info ("test: category " + (category.isEmpty() ? String ("all") : category) + ", output in "
                + testutil::outDir().getFullPathName());

    // The GUI test keeps an engine (and so the UI heartbeat) alive the whole time,
    // so a frozen UI there means the run can't recover.
    if (category == "gui")
        mlog::setAbortAfterStallMs (30000);

    SectionWatchdog watchdog (argValue (args, "--section-timeout", 240));
    watchdog.startThread();

    Runner runner (watchdog);
    runner.setAssertOnFailure (false);
    runner.setPassesAreLogged (false);
    currentRunner = &runner;

    if (category.isEmpty())
        runner.runAllTests();
    else
        runner.runTestsInCategory (category);

    watchdog.stopThread (2000);

    int passed = 0, failed = 0;
    std::cout << "\n===== MiniHost tests (" << (category.isEmpty() ? "all" : category) << ") =====\n";
    for (int i = 0; i < runner.getNumResults(); ++i)
    {
        const auto* result = runner.getResult (i);
        passed += result->passes;
        failed += result->failures;
        std::cout << (result->failures == 0 ? "  PASS  " : "  FAIL  ") << result->unitTestName << " / "
                  << result->subcategoryName << "  (" << result->passes << " checks"
                  << (result->failures > 0 ? ", " + String (result->failures) + " failed" : String()) << ")\n";
        for (const auto& message : result->messages)
            std::cout << "        " << message << "\n";
    }
    std::cout << "===== " << passed << " checks passed, " << failed << " failed =====\n"
              << "log: " << logFile.getFullPathName() << "\n";

    mlog::info ("test: done, " + String (passed) + " passed, " + String (failed) + " failed");

    const bool partial = failed == 0 && ! partialRuns.isEmpty();
    if (partial)
        reportPartialRun();

    mlog::shutdown();
    currentRunner = nullptr;
    return exitCode (runner.getNumResults(), failed, partial);
}
