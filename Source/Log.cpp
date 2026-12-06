#include "Log.h"
#include <juce_events/juce_events.h>
#include <iostream>
#include <unistd.h>

using namespace juce;

namespace
{
    CriticalSection writeLock;
    std::unique_ptr<FileOutputStream> stream;

    SpinLock activityLock;
    String activity { "starting" };

    std::atomic<uint32> lastTick { 0 };
    std::atomic<int> stallCount { 0 }, pluginLoadStallCount { 0 };
    std::atomic<int> abortAfterStallMs { 0 };

    String currentThreadName()
    {
        if (auto* mm = MessageManager::getInstanceWithoutCreating(); mm != nullptr && mm->isThisTheMessageThread())
            return "msg";
        if (auto* t = Thread::getCurrentThread(); t != nullptr && t->getThreadName().isNotEmpty())
            return t->getThreadName();
        return "thread-" + String::toHexString ((pointer_sized_int) Thread::getCurrentThreadId());
    }

    void flushNow()
    {
        const ScopedLock sl (writeLock);
        if (stream != nullptr)
            stream->flush();
    }

    // Sends JUCE's own log output (plugin load errors and so on) to our log
    struct JuceLogger final : public Logger
    {
        void logMessage (const String& m) override { mlog::write ("JUCE ", m); }
    };
    std::unique_ptr<JuceLogger> juceLogger;

    void onCrash (void*)
    {
        // Not async-signal-safe, but the process is going down anyway and this
        // gets the backtrace into the log almost every time.
        mlog::write ("FATAL", "crash while: " + mlog::getActivity());
        mlog::write ("FATAL", "backtrace:\n" + SystemStats::getStackBacktrace());
        flushNow();
        std::_Exit (139);
    }

    class StallWatchdog final : public Thread
    {
    public:
        StallWatchdog() : Thread ("stall-watchdog") {}

        void run() override
        {
            bool stalled = false;
            uint32 stallStart = 0;

            while (! threadShouldExit())
            {
                wait (250);
                const auto last = lastTick.load();
                if (last == 0)
                    continue; // the UI hasn't started ticking yet

                const auto now = Time::getMillisecondCounter();
                const auto gap = (int) (now - last);

                if (! stalled && gap > 1500)
                {
                    stalled = true;
                    stallStart = last;
                    ++stallCount;
                    if (mlog::getActivity().startsWith ("loading plugin"))
                        ++pluginLoadStallCount;
                    mlog::warn ("UI stall: no response for " + String (gap) + " ms, while: " + mlog::getActivity());
                }
                else if (stalled && gap < 500)
                {
                    stalled = false;
                    mlog::warn ("UI recovered after a " + String ((int) (now - stallStart)) + " ms stall");
                }

                if (stalled && abortAfterStallMs > 0 && gap > abortAfterStallMs)
                {
                    mlog::write ("FATAL", "UI frozen for " + String (gap / 1000) + " s while: " + mlog::getActivity()
                                          + ". Giving up.");
                    flushNow();
                    std::_Exit (3);
                }
            }
        }
    };
    std::unique_ptr<StallWatchdog> watchdog;
}

namespace mlog
{
    void init (const File& file, bool startStallWatchdog)
    {
        if (file != File())
        {
            file.getParentDirectory().createDirectory();
            if (file.getSize() > (int64) 4 * 1024 * 1024)
                file.moveFileTo (file.withFileExtension ("log.old")); // keep one old log

            const ScopedLock sl (writeLock);
            stream = std::make_unique<FileOutputStream> (file);
            if (! stream->openedOk())
                stream.reset();
        }

        juceLogger = std::make_unique<JuceLogger>();
        Logger::setCurrentLogger (juceLogger.get());
        SystemStats::setApplicationCrashHandler (onCrash);

        if (startStallWatchdog)
        {
            watchdog = std::make_unique<StallWatchdog>();
            watchdog->startThread();
        }
    }

    void shutdown()
    {
        if (watchdog != nullptr)
        {
            watchdog->stopThread (1000);
            watchdog.reset();
        }

        Logger::setCurrentLogger (nullptr);

        const ScopedLock sl (writeLock);
        stream.reset();
    }

    void write (const char* level, const String& message)
    {
        const auto now = Time::getCurrentTime();
        const auto line = now.formatted ("%Y-%m-%d %H:%M:%S.") + String (now.getMilliseconds()).paddedLeft ('0', 3)
                        + " [" + String ((int) getpid()) + ":" + currentThreadName() + "] " + level + " " + message;

        const ScopedLock sl (writeLock);
        std::cerr << line << '\n';
        if (stream != nullptr)
        {
            stream->writeText (line + "\n", false, false, nullptr);
            stream->flush();
        }
    }

    void setActivity (const String& what)
    {
        const SpinLock::ScopedLockType sl (activityLock);
        activity = what;
    }

    String getActivity()
    {
        const SpinLock::ScopedLockType sl (activityLock);
        return activity;
    }

    void messageThreadTick()                { lastTick = Time::getMillisecondCounter(); }
    int getStallCount (bool includePluginLoads)  { return stallCount.load() - (includePluginLoads ? 0 : pluginLoadStallCount.load()); }
    void resetStallCount()                       { stallCount = 0; pluginLoadStallCount = 0; }
    void setAbortAfterStallMs (int ms)      { abortAfterStallMs = ms; }
}
