#include "MainComponent.h"
#include "Log.h"
#include "StepSequencer.h"
#include <unistd.h>

// Command line:
//   MiniHost                         start normally
//   MiniHost --data-dir <dir>        keep settings, session and log in <dir> instead of ~/.config/MiniHost
//   MiniHost --autoplay              press Play 1.5 s after starting (used by the smoke test)
//   MiniHost --quit-after <seconds>  quit by itself (used by the smoke test)
//   MiniHost --scan-one ...          helper process: scan one plugin file
//   MiniHost --validate ...          helper process: test-run plugins
class MiniHostApplication final : public juce::JUCEApplication
{
public:
    const juce::String getApplicationName() override    { return JUCE_APPLICATION_NAME_STRING; }
    const juce::String getApplicationVersion() override { return JUCE_APPLICATION_VERSION_STRING; }
    bool moreThanOneInstanceAllowed() override          { return true; } // the helper processes are instances too

    void initialise (const juce::String&) override
    {
        const auto args = getCommandLineParameterArray();

        if (args.contains ("--scan-one") || args.contains ("--validate"))
        {
            setApplicationReturnValue (args.contains ("--scan-one") ? runScanOneChild (args) : runValidateChild (args));
            quit();
            return;
        }

        HostEngine::Options options;
        if (const auto i = args.indexOf ("--data-dir"); i >= 0 && i + 1 < args.size())
            options.dataDir = juce::File::getCurrentWorkingDirectory().getChildFile (args[i + 1]);

        const auto logFile = options.dataDir.getChildFile ("minihost.log");
        mlog::init (logFile, true);
        mlog::info ("app: MiniHost " + getApplicationVersion() + " starting, pid " + juce::String ((int) getpid())
                    + ", " + juce::SystemStats::getJUCEVersion() + ", " + juce::SystemStats::getOperatingSystemName());
        mlog::info ("app: arguments '" + args.joinIntoString (" ") + "', log " + logFile.getFullPathName());

        engine = std::make_unique<HostEngine> (options);
        mainWindow = std::make_unique<MainWindow> (*engine);
        engine->restoreSession();

        if (args.contains ("--autoplay"))
        {
            const juce::Component::SafePointer<juce::Component> content (mainWindow->getContentComponent());
            juce::Timer::callAfterDelay (1500, [content]
            {
                if (auto* main = dynamic_cast<MainComponent*> (content.getComponent()))
                {
                    mlog::info ("app: autoplay pressing Play");
                    main->getPlayButton().triggerClick();
                }
            });
        }

        if (const auto i = args.indexOf ("--quit-after"); i >= 0 && i + 1 < args.size())
            juce::Timer::callAfterDelay ((int) (args[i + 1].getDoubleValue() * 1000.0), [] { quit(); });
    }

    void shutdown() override
    {
        if (engine != nullptr)
        {
            engine->sequencer().playing = false;
            engine->saveSession();
        }

        mainWindow.reset();
        engine.reset();
        mlog::info ("app: exit");
        mlog::shutdown();
    }

    void systemRequestedQuit() override { quit(); }

private:
    class MainWindow final : public juce::DocumentWindow
    {
    public:
        explicit MainWindow (HostEngine& hostEngine)
            : DocumentWindow ("MiniHost", juce::Colour (0xff23272e), DocumentWindow::allButtons)
        {
            setUsingNativeTitleBar (true);
            setContentOwned (new MainComponent (hostEngine), true);
            setResizable (true, true);
            setResizeLimits (720, 640, 1600, 1200);
            centreWithSize (getWidth(), getHeight());
            setVisible (true);
        }

        void closeButtonPressed() override
        {
            juce::JUCEApplication::getInstance()->systemRequestedQuit();
        }
    };

    std::unique_ptr<HostEngine> engine;
    std::unique_ptr<MainWindow> mainWindow;
};

START_JUCE_APPLICATION (MiniHostApplication)
