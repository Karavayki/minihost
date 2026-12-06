#include "PluginScanner.h"
#include "Log.h"

using namespace juce;

namespace
{
    // Which LV2 bundle each plugin URI came from. Plugins in one bundle share a
    // binary, so when one of them crashes, the others are rejected too.
    CriticalSection bundleLock;
    std::map<String, String> bundleOfUri;

    void rememberBundle (const String& uri, const String& bundle)
    {
        const ScopedLock sl (bundleLock);
        bundleOfUri[uri] = bundle;
    }

    // The file a plugin's code lives in: the VST3 file, or the LV2 bundle
    String binaryOf (const PluginDescription& d)
    {
        if (d.pluginFormatName == "LV2")
        {
            const ScopedLock sl (bundleLock);
            if (auto it = bundleOfUri.find (d.fileOrIdentifier); it != bundleOfUri.end())
                return it->second;
        }
        return d.fileOrIdentifier;
    }

    void logFound (const PluginDescription& d)
    {
        mlog::info ("scan:   found '" + d.name + "' by " + d.manufacturerName
                    + (d.isInstrument ? " (instrument" : " (effect") + ", " + String (d.numInputChannels)
                    + " in, " + String (d.numOutputChannels) + " out)");
    }
}

//==============================================================================
bool PluginFileScanner::findPluginTypesFor (AudioPluginFormat& format, OwnedArray<PluginDescription>& result,
                                            const String& fileOrIdentifier)
{
    if (format.getName() == "LV2")
        return readLv2Metadata (result, fileOrIdentifier);

    return scanVst3InHelper (format, result, fileOrIdentifier);
}

bool PluginFileScanner::scanVst3InHelper (AudioPluginFormat& format, OwnedArray<PluginDescription>& result,
                                          const String& file)
{
    const auto tempDir = File::getSpecialLocation (File::tempDirectory);
    const auto tag = "minihost-scan-" + String::toHexString (Random::getSystemRandom().nextInt64());
    const auto resultFile = tempDir.getChildFile (tag + ".xml");
    const auto helperLog = tempDir.getChildFile (tag + ".log");

    mlog::info ("scan: " + format.getName() + " " + file);
    mlog::setActivity ("scanning " + file);

    const auto start = Time::getMillisecondCounter();
    ChildProcess helper;
    if (! helper.start (StringArray { File::getSpecialLocation (File::currentExecutableFile).getFullPathName(),
                                      "--scan-one", format.getName(), file,
                                      resultFile.getFullPathName(), helperLog.getFullPathName() }, 0))
    {
        mlog::error ("scan: couldn't start the helper process");
        return false;
    }

    bool timedOut = false;
    while (! helper.waitForProcessToFinish (100))
    {
        // JUCE's shouldExit() only covers thread-pool scans; ScanThread is a plain thread
        if (shouldExit() || Thread::currentThreadShouldExit())
        {
            helper.kill();
            return true; // stopped by us, not the plugin's fault
        }

        if (Time::getMillisecondCounter() - start > (uint32) timeoutMs.load())
        {
            helper.kill();
            timedOut = true;
            break;
        }
    }

    for (auto& line : StringArray::fromLines (helperLog.loadFileAsString()))
        if (line.isNotEmpty())
            mlog::write ("CHILD", line);
    helperLog.deleteFile();

    bool helperSucceeded = false;
    if (auto xml = XmlDocument::parse (resultFile); xml != nullptr && xml->hasTagName ("SCAN"))
    {
        for (auto* e : xml->getChildWithTagNameIterator ("PLUGIN"))
        {
            auto d = std::make_unique<PluginDescription>();
            if (d->loadFromXml (*e))
            {
                logFound (*d);
                result.add (d.release());
            }
        }
        helperSucceeded = xml->getBoolAttribute ("ok");
    }
    resultFile.deleteFile();
    mlog::setActivity ("idle");

    if (timedOut)
    {
        mlog::error ("scan: no answer after " + String (timeoutMs.load() / 1000) + " s, helper killed: " + file);
        return false;
    }

    if (const auto exitCode = (int) helper.getExitCode(); exitCode != 0)
    {
        mlog::error ("scan: helper crashed or failed (exit " + String (exitCode) + "): " + file);
        return false;
    }

    mlog::info ("scan:   " + String (result.size()) + " plugins in " + String (Time::getMillisecondCounter() - start) + " ms");
    return helperSucceeded;
}

bool PluginFileScanner::readLv2Metadata (OwnedArray<PluginDescription>& result, const String& bundle)
{
    if (auto it = lv2Bundles.find (bundle); it != lv2Bundles.end())
    {
        for (auto& d : it->second)
            result.add (new PluginDescription (d));
        return true;
    }

    if (lv2 == nullptr)
    {
        const auto start = Time::getMillisecondCounter();
        lv2 = std::make_unique<LV2PluginFormat>();
        mlog::info ("scan: LV2 metadata loaded in " + String (Time::getMillisecondCounter() - start) + " ms");
    }

    mlog::info ("scan: LV2 " + bundle);
    OwnedArray<PluginDescription> found;
    lv2->findAllTypesForFile (found, bundle);

    auto& cached = lv2Bundles[bundle];
    for (auto* d : found)
    {
        logFound (*d);
        rememberBundle (d->fileOrIdentifier, bundle);
        cached.add (*d);
        result.add (new PluginDescription (*d));
    }
    return true;
}

void PluginFileScanner::scanFinished()
{
    lv2Bundles.clear();
    lv2.reset(); // so the next scan sees newly installed LV2 bundles
}

//==============================================================================
ScanThread::ScanThread (AudioPluginFormatManager& f, KnownPluginList& l, RejectedPlugins& r,
                        File pedal, const FileSearchPath& paths, Callbacks c)
    : Thread ("plugin-scan"), formats (f), list (l), rejected (r),
      deadMansPedal (std::move (pedal)), overridePaths (paths), callbacks (std::move (c))
{
}

ScanThread::~ScanThread()
{
    stopThread (jmax (PluginFileScanner::timeoutMs.load(), PluginValidator::perPluginTimeoutMs.load()) + 2000);
}

String ScanThread::getStatus() const
{
    const ScopedLock sl (statusLock);
    return status;
}

void ScanThread::setStatus (const String& s)
{
    const ScopedLock sl (statusLock);
    status = s;
}

void ScanThread::run()
{
    mlog::info ("scan: started");
    const int usableBefore = list.getNumTypes();
    StringArray knownBefore;
    for (auto& d : list.getTypes())
        knownBefore.add (d.createIdentifierString());

    const auto failedFiles = scanFiles();

    int rejectedCount = 0, untested = 0;
    testNewPlugins (knownBefore, rejectedCount, untested);

    if (callbacks.saveResults)
        callbacks.saveResults();

    const int usable = list.getNumTypes();
    auto summary = "Scan finished: " + String (usable) + " plugins usable (" + String (jmax (0, usable - usableBefore)) + " new)";
    if (rejectedCount > 0)  summary << ", " << rejectedCount << " rejected (see Plugin list)";
    if (! failedFiles.isEmpty()) summary << ", " << failedFiles.size() << " files failed to scan";
    if (untested > 0)       summary << ", " << untested << " not tested because the scan was stopped";

    mlog::info ("scan: " + summary);
    for (const auto& f : failedFiles)
        mlog::warn ("scan: blacklisted " + f);

    setStatus (summary);
    if (callbacks.finished)
        MessageManager::callAsync (callbacks.finished);
}

StringArray ScanThread::scanFiles()
{
    const auto blacklistBefore = list.getBlacklistedFiles();

    for (auto* format : formats.getFormats())
    {
        if (threadShouldExit() || ! format->canScanForPlugins())
            continue;

        // JUCE's LV2 support always reads the standard LV2 folders, whatever paths it's given
        if (overridePaths.getNumPaths() > 0 && format->getName() == "LV2")
            continue;

        const auto paths = overridePaths.getNumPaths() > 0 ? overridePaths : format->getDefaultLocationsToSearch();
        mlog::info ("scan: " + format->getName() + " folders: " + paths.toString());

        PluginDirectoryScanner scanner (list, *format, paths, true, deadMansPedal, true);
        while (! threadShouldExit())
        {
            String fileName = scanner.getNextPluginFileThatWillBeScanned(); // scanNextFile() also writes to it
            setStatus ("Scanning " + format->getName() + " (" + String (roundToInt (scanner.getProgress() * 100.0f))
                       + "%): " + fileName);
            if (! scanner.scanNextFile (true, fileName))
                break;
        }

        for (const auto& f : scanner.getFailedFiles())
            list.addToBlacklist (f);
    }

    // Files whose helper crashed or timed out end up on the blacklist
    StringArray failed;
    for (const auto& f : list.getBlacklistedFiles())
        if (! blacklistBefore.contains (f))
            failed.add (f);
    return failed;
}

void ScanThread::testNewPlugins (const StringArray& knownBefore, int& rejectedCount, int& untested)
{
    Array<PluginDescription> toTest;
    for (auto& d : list.getTypes())
    {
        const auto id = d.createIdentifierString();
        if (knownBefore.contains (id))
            continue;

        if (rejected.contains (id))
        {
            list.removeType (d); // failed before; don't test it again
            ++rejectedCount;
        }
        else
        {
            toTest.add (d);
        }
    }

    if (toTest.isEmpty() || threadShouldExit())
        return;

    setStatus ("Testing " + String (toTest.size()) + " new plugins");
    auto outcomes = PluginValidator::validate (toTest, [this] { return threadShouldExit(); },
                                               [this] (int index, int total, const String& name)
                                               {
                                                   setStatus ("Testing plugins (" + String (index + 1) + " of "
                                                              + String (total) + "): " + name);
                                               });

    // Plugins sharing a binary share its bugs: if one crashed or hung, reject the rest too
    StringArray badBinaries;
    for (auto& d : toTest)
        if (auto it = outcomes.find (d.createIdentifierString());
            it != outcomes.end() && (it->second.status == "crashed" || it->second.status == "hung"))
            badBinaries.addIfNotAlreadyThere (binaryOf (d));

    for (auto& d : toTest)
    {
        auto it = outcomes.find (d.createIdentifierString());
        if (it == outcomes.end())
        {
            list.removeType (d); // not reached: test it on the next scan
            ++untested;
            continue;
        }

        auto outcome = it->second;
        if (outcome.isOk() && badBinaries.contains (binaryOf (d)))
            outcome = { .status = "crashed", .detail = "another plugin in " + binaryOf (d) + " crashed or hung" };

        if (! outcome.isOk())
        {
            list.removeType (d);
            rejected.add (d, outcome.status + ": " + outcome.detail);
            ++rejectedCount;
            mlog::warn ("scan: rejected " + d.pluginFormatName + " '" + d.name + "': " + outcome.status + ", " + outcome.detail);
        }
    }
}

//==============================================================================
int runScanOneChild (const StringArray& args)
{
    // --scan-one <format> <file> <result.xml> <log file>
    const auto i = args.indexOf ("--scan-one");
    if (i < 0 || args.size() < i + 5)
        return 2;

    exitWithParent();

    const auto& formatName = args[i + 1];
    const auto& file = args[i + 2];
    const File resultFile (args[i + 3]);
    mlog::init (File (args[i + 4]), false);
    mlog::setActivity ("scanning " + file);

    AudioPluginFormatManager formats;
    addDefaultFormatsToManager (formats);

    XmlElement result ("SCAN");
    AudioPluginFormat* format = nullptr;
    for (auto* f : formats.getFormats())
        if (f->getName() == formatName)
            format = f;

    if (format == nullptr)
    {
        mlog::error ("scan helper: unknown format " + formatName);
        result.setAttribute ("ok", 0);
        result.writeTo (resultFile);
        mlog::shutdown();
        return 3;
    }

    OwnedArray<PluginDescription> found;
    format->findAllTypesForFile (found, file);
    for (auto* d : found)
        result.addChildElement (d->createXml().release());

    result.setAttribute ("ok", 1);
    result.writeTo (resultFile);
    mlog::info ("scan helper: " + String (found.size()) + " plugins in " + file);
    mlog::shutdown();
    return 0;
}
