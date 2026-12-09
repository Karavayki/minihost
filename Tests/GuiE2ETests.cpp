// GUI end-to-end test: the real main window on the desktop, the real audio
// device and real plugins. It drives the real controls and fails if the UI
// stalls, the playhead doesn't move or no sound comes out.
#include "TestHelpers.h"
#include "HostEngine.h"
#include "MainComponent.h"
#include "PatternPlayer.h"
#include "Metronome.h"
#include "StepSequencer.h"
#include "Transport.h"
#include <algorithm>

using namespace juce;

class GuiE2ETests final : public UnitTest
{
public:
    GuiE2ETests() : UnitTest ("GUI end-to-end", "gui") {}

    // The test window ignores the real mouse and keyboard, so someone using the
    // desktop while the test runs can't change what it's checking.
    class TestWindow final : public DocumentWindow
    {
    public:
        explicit TestWindow (HostEngine& hostEngine)
            : DocumentWindow ("MiniHost automated test (mouse and keyboard ignored)", Colours::black, DocumentWindow::minimiseButton),
              content (new MainComponent (hostEngine))
        {
            setUsingNativeTitleBar (true);
            content->setInterceptsMouseClicks (false, false);
            setContentOwned (content, true);
            centreWithSize (getWidth(), getHeight());
            setVisible (true);
        }

        int getDesktopWindowStyleFlags() const override
        {
            return DocumentWindow::getDesktopWindowStyleFlags() | ComponentPeer::windowIgnoresKeyPresses;
        }

        MainComponent* const content; // owned by the window
    };

    // Visible with a native window. Whether the window manager shows it
    // depends on the desktop (workspace, screen lock), so that's only logged.
    static bool onScreen (Component* c)
    {
        if (c == nullptr || c->getPeer() == nullptr)
            return false;
        if (c->getPeer()->isMinimised())
            mlog::info ("test: the window manager reports '" + c->getName() + "' as minimised");
        return c->isVisible();
    }

    void runTest() override
    {
        beginTest ("a display is available");
        expect (testutil::hasDisplay(), "no DISPLAY or WAYLAND_DISPLAY; the GUI test needs a desktop session");
        if (! testutil::hasDisplay())
            return;

        PluginValidator::perPluginTimeoutMs = 5000;

        HostEngine::Options options;
        options.dataDir = testutil::freshDir ("gui-data");
        const bool quick = testutil::skipFullScan (*this);
        if (quick)
            testutil::savedScan().copyFileTo (options.dataDir.getChildFile ("settings.xml"));
        engine = std::make_unique<HostEngine> (options);
        window = std::make_unique<TestWindow> (*engine);
        mlog::resetStallCount();

        // One user story, told in order: each chapter starts where the one before left the app
        if (openWindow() && (quick ? pickPlugins() : scanPlugins()))
        {
            loadPlugins();
            playSimpleSequencer();
            toggleSteps();
            editSteps();
            noteRange();
            whiteKeyMode();
            shapeSimpleSequence();
            patternSequencer();
            playLive();
            editPatterns();
            bypass();
            spaceBar();
            openEditors();
            reopenEditor();
            removeSynth();
            checkStalls();
        }
        closeWhilePlaying();
    }

private:
    bool openWindow()
    {
        beginTest ("the window opens and the audio device runs");
        expect (onScreen (window.get()), "window visible");
        // Opening the window (first paint, fonts) is timed on its own; everything after is interaction
        testutil::PumpStats startup;
        const bool audioRuns = testutil::pumpUntil ([&] { return engine->isAudioRunning() && engine->meter.callbacks.load() > 20; },
                                                    8000, &startup);
        expect (startup.maxGapMs < 3000, "the window took " + String (startup.maxGapMs) + " ms to start responding");
        expect (audioRuns, "audio device running: " + engine->getAudioStatus());
        logMessage ("    " + engine->getAudioStatus());
        if (! audioRuns)
        {
            logMessage ("    stopping here: every later check needs sound");
            return false;
        }
        return true;
    }

    bool scanPlugins()
    {
        beginTest ("Scan plugins runs in the background without blocking the UI");
        const int failuresBefore = testutil::numFailuresSoFar();
        auto& ui = *window->content;
        testutil::PumpStats scanStats;
        ui.getScanButton().triggerClick();
        expect (testutil::pumpUntil ([&] { return engine->isScanning(); }, 3000, &scanStats), "scan started");
        expect (! ui.getScanButton().isEnabled(), "Scan plugins is disabled during the scan");

        int statusChanges = 0;
        String lastStatus;
        expect (testutil::pumpUntil ([&] { return ! engine->isScanning(); }, 600000, &scanStats, [&]
        {
            if (ui.getStatusText() != lastStatus)
            {
                lastStatus = ui.getStatusText();
                ++statusChanges;
            }
        }), "scan finished");
        testutil::pumpFor (500, &scanStats);

        expect (scanStats.maxGapMs < 500, "longest UI message " + String (scanStats.maxGapMs) + " ms");
        expect (statusChanges >= 2, "the status bar showed progress (" + String (statusChanges) + " changes)");
        expect (engine->getScanStatus().contains ("Scan finished"), engine->getScanStatus());
        expect (engine->knownPlugins.getNumTypes() > 0, "plugins found");
        testutil::mergeStats (overall, scanStats);
        // For quick runs, but only a scan that met every expectation above is worth reusing
        if (testutil::numFailuresSoFar() == failuresBefore)
            engine->getOptions().dataDir.getChildFile ("settings.xml").copyFileTo (testutil::savedScan());
        else
            logMessage ("    the scan failed checks, so its plugin list is not saved for quick runs");
        return pickPlugins();
    }

    // The synth and effects the later chapters use
    bool pickPlugins()
    {
        beginTest ("a synth and effects are available");
        const auto foundSynth = testutil::pickPlugin (engine->knownPlugins, true, testutil::preferredSynths());
        delay = testutil::pickPlugin (engine->knownPlugins, false, { "ZamDelay" });
        reverb = testutil::pickPlugin (engine->knownPlugins, false, { "ZamVerb" });
        expect (foundSynth.has_value(), "a synth is available");
        if (! foundSynth)
            return false;

        synth = *foundSynth;
        return true;
    }

    void loadPlugins()
    {
        beginTest ("loaded plugins show in their slot rows");
        auto& ui = *window->content;
        engine->loadPlugin (0, synth);
        if (delay)  engine->loadPlugin (1, *delay);
        if (reverb) engine->loadPlugin (2, *reverb);
        expect (testutil::pumpUntil ([&] { return ! engine->isAnySlotLoading(); }, 20000, &overall), "loads finished");
        testutil::pumpFor (200, &overall);
        expectEquals (ui.getSlotButtonText (0), synth.name);
        if (delay)  expectEquals (ui.getSlotButtonText (1), delay->name);
        if (reverb) expectEquals (ui.getSlotButtonText (2), reverb->name);
        expect (ui.getEditButton (0).isEnabled(), "Edit enabled for a loaded slot");
        expect (! ui.getEditButton (5).isEnabled(), "Edit disabled for an empty slot");
        expect (ui.getSlotButtonText (5).startsWith ("Empty"), ui.getSlotButtonText (5));
    }

    void playSimpleSequencer()
    {
        beginTest ("Play moves the playhead through every step and sound comes out");
        auto& ui = *window->content;
        auto& view = ui.getSimpleView();
        auto& seq = engine->sequencer();
        expect (! seq.playing.load(), "not playing before Play is pressed");
        for (auto& step : engine->simpleSequence().steps)
            step.on = true;
        engine->simpleSequenceChanged();
        view.refresh();
        engine->meter.peakEver = 0.0f;
        const auto notesBefore = seq.notesSent.load();
        const auto repaintsBefore = view.getPlayheadRepaints();

        ui.getPlayButton().triggerClick();
        std::set<int> stepsShown;
        const auto everyStep = (size_t) engine->simpleSequence().length;
        const auto played = [&]
        {
            return stepsShown.size() == everyStep && view.getPlayheadRepaints() - repaintsBefore >= 16
                && seq.notesSent.load() - notesBefore >= 16;
        };
        testutil::pumpUntil (played, 6000, &overall, [&] { if (view.getShownStep() >= 0) stepsShown.insert (view.getShownStep()); });

        expect (ui.getPlayButton().getToggleState() && seq.playing.load(), "playing");
        expectEquals ((int) stepsShown.size(), (int) everyStep, "steps the playhead showed");
        expect (view.getPlayheadRepaints() - repaintsBefore >= 16, "the playhead was redrawn as it moved");
        expect (seq.notesSent.load() - notesBefore >= 16, "notes were sent");
        expect (engine->meter.peakEver.load() > 0.001f, "sound reached the output (peak " + String (engine->meter.peakEver.load()) + ")");
        expectEquals ((int) engine->meter.nonFiniteSamples.load(), 0);

        for (int s = 0; s < simple::maxSteps; ++s)
            expect (view.getPlayheadRepaintArea().contains (view.getPlayheadBounds (s)),
                    "step " + String (s + 1) + "'s playhead is inside the area that gets redrawn");

        // Check that the playhead is drawn: sample one of its pixels
        if (const int shown = view.getShownStep(); shown >= 0)
        {
            const auto bounds = view.getPlayheadBounds (shown);
            const auto pixel = view.createComponentSnapshot (bounds, true, 1.0f).getPixelAt (bounds.getWidth() / 2, bounds.getHeight() / 2);
            expect (pixel.getBlue() > 200 && pixel.getRed() < 160, "playhead pixel " + pixel.toDisplayString (true));
        }
    }

    void toggleSteps()
    {
        beginTest ("step buttons turn notes on and off");
        auto& view = window->content->getSimpleView();
        const auto& steps = engine->simpleSequence().steps;
        const bool before = steps[2].on;
        view.getStepButton (2).triggerClick();
        testutil::pumpFor (200, &overall);
        expect (steps[2].on != before, "toggled");
        expect (view.getStepDetails (2).contains ("rest") == before, "details: " + view.getStepDetails (2));
        view.getStepButton (2).triggerClick();
        testutil::pumpFor (200, &overall);
        expect (steps[2].on == before, "toggled back");
    }

    void editSteps()
    {
        beginTest ("note, velocity, gate and tempo controls change the sequencer");
        auto& ui = *window->content;
        auto& view = ui.getSimpleView();
        const auto& steps = engine->simpleSequence().steps;
        view.getNoteKnob (3).setValue (72.0, sendNotificationSync);
        view.getVelocityKnob (3).setValue (33.0, sendNotificationSync);
        view.getGateKnob (3).setValue (25.0, sendNotificationSync);
        ui.getBpmSlider().setValue (140.0, sendNotificationSync);
        expectEquals (steps[3].note, 72);
        expectEquals (steps[3].velocity, 33);
        expectWithinAbsoluteError (steps[3].gateLength, 0.25, 1e-9);
        expectEquals (engine->sequencer().bpm.load(), 140.0);
        expectEquals (view.getStepDetails (3), String ("33, 25%"), "the values the knobs don't show");
        expectEquals (view.getNoteKnob (3).getTextFromValue (72.0), String ("C4"));
        expectEquals ((int) view.getNoteKnob (3).getValueFromText ("D#2"), 51);
    }

    void noteRange()
    {
        beginTest ("note knobs go from C0 to C5");
        auto& knob = window->content->getSimpleView().getNoteKnob (0);
        expectEquals ((int) knob.getMinimum(), 24);
        expectEquals ((int) knob.getMaximum(), 84);
        expectEquals (knob.getTextFromValue (knob.getMinimum()), String ("C0"));
        expectEquals (knob.getTextFromValue (knob.getMaximum()), String ("C5"));
        expectEquals ((int) knob.getValueFromText ("C8"), 84, "a typed note above C5");
        expectEquals ((int) knob.getValueFromText ("C-2"), 24, "a typed note below C0");
    }

    // Button::triggerClick() posts the click, so the message loop has to run before it lands
    void click (Button& b)
    {
        b.triggerClick();
        testutil::pumpFor (60, &overall);
    }

    void chooseScale (notes::Scale s)
    {
        window->content->getScaleBox().setSelectedId ((int) s + 1, sendNotificationSync);
        testutil::pumpFor (200, &overall);
    }

    void whiteKeyMode()
    {
        beginTest ("a scale shows which steps play another note, and Chromatic brings the sharps back");
        auto& ui = *window->content;
        auto& view = ui.getSimpleView();
        auto& seq = engine->sequencer();
        const auto& steps = engine->simpleSequence().steps;
        for (int i = 0; i < 8; ++i)
            view.getNoteKnob (i).setValue (60 + i, sendNotificationSync); // C3 to G3, with sharps
        expectEquals (ui.getScaleBox().getText(), String ("Chromatic"));
        expect (ui.getScaleNotice().isEmpty(), "no notice in chromatic mode");

        chooseScale (notes::Scale::whiteKeys);
        expectEquals (seq.scale.load(), (int) notes::Scale::whiteKeys);
        expectEquals (ui.getScaleBox().getText(), String ("C major / A minor"));

        for (int i = 0; i < 8; ++i)
        {
            const bool sharp = ! notes::inScale (60 + i, notes::Scale::whiteKeys);
            expectEquals (steps[(size_t) i].note, 60 + i, "the entered note is kept");
            expectEquals ((int) view.getNoteKnob (i).getValue(), engine->simpleSequence().playedNote (i, notes::Scale::whiteKeys),
                          "the knob shows the note played");
            expect (view.isNoteMarked (i) == sharp, "step " + String (i + 1) + (sharp ? " is marked" : " is not marked"));
            const auto tooltip = view.getNoteKnob (i).getTooltip();
            expect (sharp ? tooltip.contains (notes::toName (60 + i)) : tooltip.isEmpty(), "tooltip: " + tooltip);
        }

        const auto notice = ui.getScaleNotice();
        logMessage ("    notice: " + notice);
        for (const auto* text : { "Steps 2, 4 and 7 play", "C major / A minor", "Chromatic" })
            expect (notice.contains (text), "notice mentions '" + String (text) + "': " + notice);

        // Dragging, the scroll wheel and typing all go through snapValue
        auto& knob = view.getNoteKnob (0);
        knob.setValue (60, sendNotificationSync);
        expectEquals ((int) knob.snapValue (61, Slider::absoluteDrag), 62, "turning up from C3 skips C#3");
        knob.setValue (62, sendNotificationSync);
        expectEquals ((int) knob.snapValue (61, Slider::absoluteDrag), 60, "turning down from D3 skips C#3");
        expectEquals ((int) knob.getValueFromText ("F#2"), 53, "typing F#2 gives F2");
        knob.setValue (60, sendNotificationSync);

        chooseScale (notes::Scale::cMinor);
        expectEquals (seq.scale.load(), (int) notes::Scale::cMinor);
        expectEquals ((int) view.getNoteKnob (4).getValue(), 63, "E3 plays D#3 in C minor");
        expect (view.isNoteMarked (4) && ! view.isNoteMarked (3), "E3 is marked, D#3 isn't");
        expectEquals ((int) view.getNoteKnob (0).snapValue (61, Slider::absoluteDrag), 62, "C minor knobs skip C#3 too");

        const auto notesBefore = seq.notesSent.load();
        testutil::pumpFor (1000, &overall);
        expect (seq.notesSent.load() > notesBefore, "still playing");

        chooseScale (notes::Scale::chromatic);
        expectEquals (seq.scale.load(), (int) notes::Scale::chromatic);
        expect (ui.getScaleNotice().isEmpty(), "notice cleared: " + ui.getScaleNotice());
        expectEquals ((int) view.getNoteKnob (1).getValue(), 61, "step 2 shows C#3 again");
        expect (! view.isNoteMarked (1), "and is no longer marked");
        expectEquals ((int) view.getNoteKnob (1).snapValue (63, Slider::absoluteDrag), 63, "chromatic knobs don't skip");
    }

    // A user story through the Simple sequencer's own controls, while it plays
    void shapeSimpleSequence()
    {
        beginTest ("the knob and button selectors, length, direction, a jump while playing, and Reset");
        auto& ui = *window->content;
        auto& view = ui.getSimpleView();
        const auto& sequence = engine->simpleSequence();
        using KnobMode = SimpleView::KnobMode;
        using ButtonMode = SimpleView::ButtonMode;

        click (view.getKnobModeButton (KnobMode::gateLength));
        expect (! view.getKnobModeButton (KnobMode::note).getToggleState(), "Note is no longer lit");
        expect (view.getGateKnob (0).isVisible() && ! view.getNoteKnob (0).isVisible(), "the knobs set gate lengths");
        view.getGateKnob (0).setValue (80.0, sendNotificationSync);
        expectWithinAbsoluteError (sequence.steps[0].gateLength, 0.8, 1e-9);
        expect (view.getStepDetails (0).startsWith ("C3, "), "details show the note: " + view.getStepDetails (0));

        click (view.getButtonModeButton (ButtonMode::slide));
        expect (! view.getButtonModeButton (ButtonMode::on).getToggleState(), "On is no longer lit");
        click (view.getStepButton (1));
        expect (sequence.steps[1].slide, "step 2 slides");
        expect (view.getStepDetails (1).endsWith ("slide"), "details: " + view.getStepDetails (1));

        click (view.getButtonModeButton (ButtonMode::skip));
        expect (! view.getStepButton (1).getToggleState(), "the buttons light only skipped steps");
        click (view.getStepButton (3));
        expect (! sequence.steps[3].active && view.getStepButton (3).getToggleState(), "step 4 is skipped, and lit");

        view.getLengthSlider().setValue (12.0, sendNotificationSync);
        view.getDirectionBox().setSelectedId ((int) simple::Direction::pingPong + 1, sendNotificationSync);
        view.getResolutionBox().setSelectedId ((int) simple::Resolution::eighth + 1, sendNotificationSync);
        expectEquals (sequence.length, 12);
        expect (sequence.direction == simple::Direction::pingPong, "ping-pong");
        expect (sequence.resolution == simple::Resolution::eighth, "eighth notes");
        expect (view.getStepButton (12).getAlpha() < 0.5f, "steps past the length are dimmed");

        std::set<int> stepsShown;
        const std::set<int> playable { 0, 1, 2, 4, 5, 6, 7, 8, 9, 10, 11 };
        expect (testutil::pumpUntil ([&] { return std::ranges::includes (stepsShown, playable); }, 8000, &overall,
                                     [&] { stepsShown.insert (view.getShownStep()); }),
                "the playhead reached every step within the length except the skipped one");
        expect (! stepsShown.contains (3), "the skipped step never plays");
        expect (! stepsShown.contains (12), "nothing past the length plays");

        click (view.getButtonModeButton (ButtonMode::jump));
        expect (! view.getStepButton (12).isEnabled(), "no jumping past the length");
        click (view.getStepButton (9));
        expect (testutil::pumpUntil ([&] { return view.getShownStep() == 9; }, 1000, &overall), "jumped to step 10");

        // A picture of the window in this state, for people checking the result
        const auto screenshot = testutil::outDir().getChildFile ("simple-sequencer.png");
        screenshot.deleteFile();
        if (FileOutputStream out (screenshot); out.openedOk())
            PNGImageFormat().writeImageToStream (ui.createComponentSnapshot (ui.getLocalBounds()), out);
        expect (screenshot.getSize() > 0, "screenshot saved");

        click (view.getResetButton());
        expect (std::ranges::all_of (sequence.steps, [] (const simple::Step& s) { return s.on && s.active && ! s.slide; }),
                "Reset: every step on, no skips, no slides");
        expectWithinAbsoluteError (sequence.steps[0].gateLength, 0.8, 1e-9, "gate lengths stay");

        // Back to how the later stories expect it
        view.getLengthSlider().setValue (8.0, sendNotificationSync);
        view.getDirectionBox().setSelectedId ((int) simple::Direction::forward + 1, sendNotificationSync);
        view.getResolutionBox().setSelectedId ((int) simple::Resolution::sixteenth + 1, sendNotificationSync);
        click (view.getKnobModeButton (KnobMode::note));
        click (view.getButtonModeButton (ButtonMode::on));
        expect (view.getNoteKnob (0).isVisible(), "the knobs set notes again");
    }

    void patternSequencer()
    {
        beginTest ("the Pattern sequencer: switch to it, enter trigs, edit a step, queue a pattern, switch back");
        auto& ui = *window->content;
        auto& seq = engine->sequencer();
        auto& view = ui.getPatternView();
        auto& project = engine->patternProject();
        auto& player = seq.patternPlayer();

        ui.getModeButton().triggerClick();
        testutil::pumpFor (300, &overall);
        expectEquals (seq.mode.load(), (int) StepSequencer::Mode::pattern);
        expect (view.isVisible() && ! ui.getSimpleView().isVisible(), "the pattern screen replaces the Simple sequencer");
        expect (ui.getModeButton().getButtonText().startsWith ("Pattern"), ui.getModeButton().getButtonText());

        // Enter trigs on steps 1, 5, 9 and 13 by clicking the grid
        for (const int step : { 0, 4, 8, 12 })
        {
            view.getStepButton (step).triggerClick();
            testutil::pumpFor (60, &overall);
        }
        const auto& edited = project.patterns[(size_t) view.getEditedPattern()];
        int trigs = 0;
        for (const auto& t : edited.trigs)
            trigs += t.on ? 1 : 0;
        expectEquals (trigs, 4, "four trigs entered");
        expectEquals (view.getSelectedStep(), 12, "the last one is selected");
        testutil::pumpFor (400, &overall); // lets the additions reach the log on their own

        // Edit the selected step in the inspector
        view.getNoteSlider().setValue (67, sendNotificationSync);
        view.getVelocitySlider().setValue (55, sendNotificationSync);
        view.getConditionBox().setSelectedId ((int) pattern::Condition::ratio + 1, sendNotificationSync);
        view.getConditionB().setValue (4, sendNotificationSync);
        view.getRetrigButton().setToggleState (true, sendNotificationSync);
        testutil::pumpFor (100, &overall);
        const auto& t = edited.trigs[12];
        expect (t.note == 67 && t.velocity == 55, "note and velocity");
        expect (t.condition.type == pattern::Condition::ratio && t.condition.b == 4, "condition 1:4");
        expect (t.retrig.on, "retrig on");
        expectEquals (view.getStepText (4 % pattern::stepsPerPage), String ("C3"), "grid shows the step's note");

        // Every edit reaches the log as before -> after, once it settles
        testutil::pumpFor (500, &overall);
        auto log = testutil::outDir().getChildFile ("tests.log").loadFileAsString();
        for (const auto* text : { "ui: A01 step 1 added: C3, velocity 100", "step 13 added: C3",
                           "ui: A01 step 13: note C3 -> G3, velocity 100 -> 55, condition None -> 1:4, retrig off -> on" })
            expect (log.contains (text), "the log has '" + String (text) + "'");

        // Clicking the selected trig again removes it
        view.getStepButton (12).triggerClick();
        testutil::pumpFor (60, &overall);
        expect (! edited.trigs[12].on, "removed");

        // It plays: the playhead moves along the grid and notes are sent
        const auto notesBefore = seq.notesSent.load();
        std::set<int> stepsShown;
        testutil::pumpFor (2500, &overall, [&] { stepsShown.insert (view.getPlayheadStep()); });
        stepsShown.erase (-1);
        expect (seq.notesSent.load() - notesBefore >= 3, "pattern notes were sent");
        expect (stepsShown.size() >= 10, "the playhead moved over the grid (" + String ((int) stepsShown.size()) + " steps)");

        // Choosing another pattern while playing queues it until the current one ends
        const int first = view.getEditedPattern();
        view.getPatternButton (3).triggerClick();
        testutil::pumpFor (100, &overall);
        expectEquals (player.requestedPattern.load(), 3);
        expect (view.getStatusText().contains ("next A04"), view.getStatusText()); // shown while queued
        expect (testutil::pumpUntil ([&] { return player.playingPattern.load() == 3; }, 3000, &overall), "it took over");
        testutil::pumpFor (300, &overall);
        log = testutil::outDir().getChildFile ("tests.log").loadFileAsString();
        expect (log.contains ("ui: pattern A04 queued") && log.contains ("pattern: playing A04"),
                "the log shows the pattern being queued and taking over");
        view.getPatternButton (first).triggerClick();
        testutil::pumpUntil ([&] { return player.playingPattern.load() == first; }, 3000, &overall);

        // Build a chain the way a user would: Build on, click the patterns in order, Build off
        view.getChainBuildButton().triggerClick();
        for (const int index : { first, 3, first })
            view.getPatternButton (index).triggerClick();
        view.getChainBuildButton().triggerClick();
        testutil::pumpFor (200, &overall);
        expect (project.chain == std::vector<int> { first, 3, first }, "chain: " + view.getChainText());
        expect (view.getChainText().contains ("A01") && view.getChainText().contains ("A04"), view.getChainText());

        // It plays while playing: A04 comes round in turn
        expect (testutil::pumpUntil ([&] { return player.chainPosition.load() == 1 && player.playingPattern.load() == 3; },
                                     8000, &overall), "the chain moved on to A04");
        testutil::pumpFor (400, &overall);
        log = testutil::outDir().getChildFile ("tests.log").loadFileAsString();
        expect (log.contains ("ui: chain A01 A04 A01") && log.contains ("pattern: playing A04, chain position 2"),
                "the log shows the chain and its progress");

        view.getChainClearButton().triggerClick();
        testutil::pumpFor (100, &overall);
        expect (project.chain.empty(), "chain cleared");
        view.getPatternButton (first).triggerClick();
        testutil::pumpFor (100, &overall);

        // A picture of the pattern screen
        const auto screenshot = testutil::outDir().getChildFile ("pattern-mode.png");
        screenshot.deleteFile();
        if (FileOutputStream out (screenshot); out.openedOk())
            PNGImageFormat().writeImageToStream (ui.createComponentSnapshot (ui.getLocalBounds()), out);

        ui.getModeButton().triggerClick();
        testutil::pumpFor (300, &overall);
        expectEquals (seq.mode.load(), (int) StepSequencer::Mode::simple);
        expect (ui.getSimpleView().isVisible() && ! view.isVisible(), "back to the Simple sequencer");
    }

    void playLive()
    {
        beginTest ("playing live: record a phrase from the computer keys with count-in and click, quantize it, tap the tempo");
        auto& ui = *window->content;
        auto& seq = engine->sequencer();
        auto& live = ui.getLivePanel();
        auto& keys = ui.getComputerKeyboard();
        auto& view = ui.getPatternView();
        auto& project = engine->patternProject();
        const auto readLog = [] { return testutil::outDir().getChildFile ("tests.log").loadFileAsString(); };
        const int target = 5; // A06, empty

        if (seq.playing.load()) { ui.getPlayButton().triggerClick(); testutil::pumpFor (200, &overall); }
        ui.getModeButton().triggerClick();
        testutil::pumpFor (200, &overall);
        view.getPatternButton (target).triggerClick();
        testutil::pumpFor (100, &overall);
        expect (project.patterns[target].isEmpty(), "starting from an empty pattern");
        expect (live.getRecordButton().isEnabled(), "Record is available in the Pattern sequencer");

        for (auto* b : { &live.getCountInButton(), &live.getClickButton(), &live.getRecordButton() })
            b->triggerClick();
        testutil::pumpFor (150, &overall);
        expect (seq.recording.load() && engine->transport().countIn.load() && engine->metronome().enabled.load(),
                "Record, Count-in and Click are on");

        seq.bpm = 120.0;
        const auto clicksBefore = engine->metronome().clicks.load();
        ui.getPlayButton().triggerClick();
        expect (testutil::pumpUntil ([&] { return engine->transport().countingIn.load(); }, 1000, &overall), "counting in");
        expectEquals (seq.currentStep.load(), -1, "the pattern waits for the count-in");
        expect (testutil::pumpUntil ([&] { return seq.currentStep.load() >= 0; }, 4000, &overall), "the count-in ended");
        expect (engine->metronome().clicks.load() - clicksBefore >= 4, "the click counted the bar in");

        // A phrase on the computer keyboard: C3, E3, G3, a beat apart, each held briefly
        for (auto key : { 'z', 'c', 'b' })
        {
            expect (keys.press ((juce_wchar) key));
            testutil::pumpFor (150, &overall);
            keys.release ((juce_wchar) key);
            testutil::pumpFor (350, &overall);
        }
        testutil::pumpFor (300, &overall); // the engine's timer writes the notes

        std::vector<int> recorded;
        for (auto& t : project.patterns[target].trigs)
            if (t.on) recorded.push_back (t.note);
        expect (recorded == std::vector<int> { 60, 64, 67 }, "recorded " + String ((int) recorded.size()) + " notes");

        auto log = readLog();
        for (const auto* text : { "ui: record on", "ui: count-in on", "ui: click on", "transport: counting in 4 beats",
                           "transport: count-in done", "ui: key Z plays C3", "record: A06 step", " G3, velocity 100" })
            expect (log.contains (text), "the log has '" + String (text) + "'");

        // Quantize the take fully
        live.getRecordButton().triggerClick();
        live.getStrengthSlider().setValue (100, sendNotificationSync);
        live.getApplyButton().triggerClick();
        testutil::pumpFor (200, &overall);
        for (auto& t : project.patterns[target].trigs)
            expectEquals (t.nudge, 0);
        expect (readLog().contains ("ui: quantize A06 100%"), "the quantize is logged");

        // The take plays back
        const auto notesBefore = seq.notesSent.load();
        testutil::pumpFor (2200, &overall);
        expect (seq.notesSent.load() - notesBefore >= 3, "the recorded notes play");

        // Tap tempo: four taps 250 ms apart is about 240 BPM
        for (int i = 0; i < 4; ++i)
        {
            live.getTapButton().triggerClick();
            testutil::pumpFor (250, &overall);
        }
        expect (seq.bpm.load() > 190.0 && seq.bpm.load() < 290.0, "tapped " + String (seq.bpm.load()));
        expectEquals (ui.getBpmSlider().getValue(), seq.bpm.load(), "the BPM control shows it");
        expect (readLog().contains ("ui: tap tempo "), "the tapped tempo is logged");

        // The Clock button: on at the start, off and on again with a click, and the choice is logged
        expect (live.getClockButton().getToggleState() && seq.sendMidiClock.load(), "Clock starts on");
        live.getClockButton().triggerClick();
        testutil::pumpFor (100, &overall);
        expect (! seq.sendMidiClock.load() && ! live.getClockButton().getToggleState(), "Clock off");
        expect (readLog().contains ("ui: midi clock off"), "turning Clock off is logged");
        live.getClockButton().triggerClick();
        testutil::pumpFor (100, &overall);
        expect (seq.sendMidiClock.load() && readLog().contains ("ui: midi clock on"), "Clock on again");

        // A screenshot of the live controls
        const auto screenshot = testutil::outDir().getChildFile ("live-recording.png");
        screenshot.deleteFile();
        if (FileOutputStream out (screenshot); out.openedOk())
            PNGImageFormat().writeImageToStream (ui.createComponentSnapshot (ui.getLocalBounds()), out);

        // Back to where the next tests expect: Simple sequencer playing at 120 BPM, no click
        for (auto* b : { &live.getCountInButton(), &live.getClickButton() })
            b->triggerClick();
        ui.getBpmSlider().setValue (120.0, sendNotificationSync);
        view.getPatternButton (0).triggerClick();
        ui.getModeButton().triggerClick();
        testutil::pumpFor (300, &overall);
        expect (seq.playing.load() && seq.mode.load() == (int) StepSequencer::Mode::simple && ! engine->metronome().enabled.load(),
                "back to the Simple sequencer, playing, without the click");
    }

    void editPatterns()
    {
        beginTest ("editing patterns: copy, paste, undo, clear, temp save, reload, shortcuts, program change, decimal tempo");
        auto& ui = *window->content;
        auto& seq = engine->sequencer();
        using pattern::Scope;
        auto& view = ui.getPatternView();
        auto& project = engine->patternProject();
        const auto readLog = [] { return testutil::outDir().getChildFile ("tests.log").loadFileAsString(); };
        const auto press = [&] (const KeyPress& k) { ui.keyPressed (k); testutil::pumpFor (60, &overall); };
        const auto stepsOn = [&] (int index)
        {
            std::vector<int> on;
            for (int i = 0; i < pattern::maxSteps; ++i)
                if (project.patterns[(size_t) index].trigs[(size_t) i].on)
                    on.push_back (i);
            return on;
        };
        const int a09 = 8, a10 = 9;

        ui.getModeButton().triggerClick(); // the Pattern sequencer, still playing
        testutil::pumpFor (200, &overall);
        click (view.getPatternButton (a09));
        click (view.getPageButton (0));
        expect (project.patterns[a09].isEmpty(), "A09 starts empty");

        // Steps: two trigs, Shift-click to select both, copy, paste at step 9, paste again to undo
        click (view.getStepButton (0));
        click (view.getStepButton (2));
        view.toggleStepInSelection (0);
        expectEquals (view.getScopeButton (Scope::steps).getButtonText(), String ("2 steps"));
        click (view.getCopyButton());
        expectEquals (view.getClipText(), String ("Copied: A09 steps 1, 3"));
        click (view.getStepButton (8)); // a click on an empty step adds a trig and selects it
        click (view.getPasteButton());
        expect (stepsOn (a09) == std::vector<int> { 0, 2, 8, 10 }, "pasted at steps 9 and 11");
        expectEquals (view.getPasteButton().getButtonText(), String ("Undo paste"));
        click (view.getPasteButton());
        expect (stepsOn (a09) == std::vector<int> { 0, 2, 8 }, "the paste undone");
        expectEquals (view.getPasteButton().getButtonText(), String ("Paste"));

        // The keyboard: Ctrl+V pastes, Delete clears the selected step
        press (KeyPress ('v', ModifierKeys::commandModifier, 0));
        expect (stepsOn (a09) == std::vector<int> { 0, 2, 8, 10 }, "Ctrl+V pasted");
        press (KeyPress (KeyPress::deleteKey));
        expect (stepsOn (a09) == std::vector<int> { 0, 2, 10 }, "Delete cleared step 9");

        // Pages: a longer pattern copies its pages; clear page 2, then paste page 1 into it
        view.getLengthSlider().setValue (32, sendNotificationSync);
        click (view.getPageButton (1));
        expect (view.getScope() == Scope::page, "clicking a page makes it what Copy and Clear act on");
        click (view.getClearButton());
        expect (stepsOn (a09) == std::vector<int> { 0, 2, 10 }, "page 2 cleared");
        click (view.getPageButton (0));
        press (KeyPress ('c', ModifierKeys::commandModifier, 0));
        click (view.getPageButton (1));
        click (view.getPasteButton());
        expect (stepsOn (a09) == std::vector<int> { 0, 2, 10, 16, 18, 26 }, "page 2 is page 1 again");

        // Patterns: copy A09 into A10, clear A10, clear again to undo
        click (view.getScopeButton (Scope::pattern));
        click (view.getCopyButton());
        click (view.getPatternButton (a10));
        click (view.getPasteButton());
        expect (project.patterns[a10] == project.patterns[a09], "A10 is a copy of A09");
        click (view.getClearButton());
        expect (stepsOn (a10).empty() && project.patterns[a10].length == 32, "A10's trigs gone, its length kept");
        expectEquals (view.getClearButton().getButtonText(), String ("Undo clear"));
        click (view.getClearButton());
        expect (project.patterns[a10] == project.patterns[a09], "the clear undone");

        // Temp save, an edit, Reload brings the save back, Reload again brings the edit back
        click (view.getTempSaveButton());
        click (view.getStepButton (15)); // step 32, on page 2
        expect (project.patterns[a10].trigs[31].on, "a new trig on step 32");
        click (view.getReloadButton());
        expect (project.patterns[a10] == project.patterns[a09], "back to the temp save");
        expectEquals (view.getReloadButton().getButtonText(), String ("Undo reload"));
        click (view.getReloadButton());
        expect (project.patterns[a10].trigs[31].on, "the edit is back");

        auto log = readLog();
        for (const auto* text : { "ui: copy A09 steps 1, 3", "ui: paste A09 steps 1, 3 at A09 steps 9, 11",
                           "ui: undo paste A09 steps 1, 3 at A09 steps 9, 11", "ui: clear A09 step 9", "ui: clear A09 page 2",
                           "ui: copy A09 page 1", "ui: paste A09 page 1 into A09 page 2", "ui: copy A09", "ui: paste A09 into A10",
                           "ui: clear A10", "ui: undo clear A10", "ui: temp save A10", "ui: reload A10 from its temp save",
                           "ui: undo reload A10 from its temp save" })
            expect (log.contains (text), "the log has '" + String (text) + "'");

        // A program change from a MIDI controller queues A09, which takes over when A10's pass ends
        engine->receiveMidi (MidiMessage::programChange (1, a09));
        expect (testutil::pumpUntil ([&] { return view.getEditedPattern() == a09; }, 1000, &overall), "A09 chosen");
        expect (testutil::pumpUntil ([&] { return seq.patternPlayer().playingPattern.load() == a09; }, 6000, &overall),
                "A09 took over");
        expect (testutil::pumpUntil ([&] { return readLog().contains ("midi: program change 8 queues A09"); }, 1000, &overall),
                "the program change is logged (by the engine's timer, up to 100 ms later)");

        auto& programChange = view.getProgramChangeBox();
        expectEquals (programChange.getText(), String ("PC: any"));
        for (int i = 0; i < pattern::patternsPerBank; ++i)
            expect (view.getPatternButton (i).getWidth() >= 28, "pattern button " + String (i + 1) + " is wide enough for its number");
        for (auto* child : view.getTempoSlider().getChildren())
            if (auto* box = dynamic_cast<Label*> (child))
                expectEquals (box->getText(), String ("Same"), "the pattern's tempo box shows Same");
        programChange.setSelectedId (2 + 2, sendNotificationSync);
        expectEquals (seq.programChangeChannel.load(), 2);
        programChange.setSelectedId (StepSequencer::programChangeAnyChannel + 2, sendNotificationSync);
        expect (readLog().contains ("ui: program change in on channel 2"), "the channel change is logged");

        // A decimal tempo: type it, then + steps by one
        auto& bpm = ui.getBpmSlider();
        for (auto* child : bpm.getChildren())
            if (auto* box = dynamic_cast<Label*> (child))
                box->setText ("92.5", sendNotificationSync); // typed, then Return
        expectEquals (seq.bpm.load(), 92.5);
        for (auto* child : bpm.getChildren())
            if (auto* b = dynamic_cast<Button*> (child); b != nullptr && b->getButtonText() == "+")
                click (*b);
        expectEquals (seq.bpm.load(), 93.5);
        log = readLog();
        expect (log.contains ("ui: tempo 92.5 BPM") && log.contains ("ui: tempo 93.5 BPM"), "both tempo changes logged");

        const auto screenshot = testutil::outDir().getChildFile ("pattern-editing.png");
        screenshot.deleteFile();
        if (FileOutputStream out (screenshot); out.openedOk())
            PNGImageFormat().writeImageToStream (ui.createComponentSnapshot (ui.getLocalBounds()), out);

        // Back to where the next tests expect: the Simple sequencer at 120 BPM
        bpm.setValue (120.0, sendNotificationSync);
        click (view.getPatternButton (0));
        ui.getModeButton().triggerClick();
        testutil::pumpFor (300, &overall);
        expect (seq.playing.load() && seq.mode.load() == (int) StepSequencer::Mode::simple, "back to the Simple sequencer, playing");
    }

    void bypass()
    {
        beginTest ("Bypass bypasses the effect and sound continues");
        if (delay)
        {
            auto& ui = *window->content;
            ui.getBypassButton (1).triggerClick();
            testutil::pumpFor (300, &overall);
            expect (engine->isBypassed (1));
            engine->meter.peakEver = 0.0f;
            testutil::pumpFor (1000, &overall);
            expect (engine->meter.peakEver.load() > 0.001f, "sound with the delay bypassed");
            ui.getBypassButton (1).triggerClick();
            testutil::pumpFor (200, &overall);
            expect (! engine->isBypassed (1));
        }
    }

    void spaceBar()
    {
        beginTest ("Space stops and starts playback");
        auto& ui = *window->content;
        auto& seq = engine->sequencer();
        ui.keyPressed (KeyPress (KeyPress::spaceKey));
        testutil::pumpFor (400, &overall);
        expect (! seq.playing.load() && ! ui.getPlayButton().getToggleState(), "stopped");
        expectEquals (ui.getSimpleView().getShownStep(), -1, "playhead cleared");

        ui.keyPressed (KeyPress (KeyPress::spaceKey));
        testutil::pumpFor (400, &overall);
        expect (seq.playing.load(), "playing again");
    }

    void openEditors()
    {
        beginTest ("each plugin's editor opens without stalling the UI and closes cleanly");
        auto& ui = *window->content;
        for (int slot = 0; slot < HostEngine::numSlots; ++slot)
        {
            if (engine->isSlotEmpty (slot))
                continue;

            testutil::PumpStats editorStats;
            ui.getEditButton (slot).triggerClick();
            expect (testutil::pumpUntil ([&] { return onScreen (engine->getEditorWindow (slot)); }, 3000, &editorStats),
                    engine->getSlotName (slot) + "'s editor opened");
            testutil::pumpFor (500, &editorStats);
            expect (editorStats.maxGapMs < 1000, engine->getSlotName (slot) + "'s editor blocked the UI for "
                                                   + String (editorStats.maxGapMs) + " ms");
            expect (engine->isAudioRunning(), "audio kept running");

            engine->closeEditor (slot);
            testutil::pumpFor (300, &editorStats);
            testutil::mergeStats (overall, editorStats);
        }
    }

    void reopenEditor()
    {
        beginTest ("pressing Edit again shows the same editor window");
        auto& ui = *window->content;
        ui.getEditButton (0).triggerClick();
        testutil::pumpUntil ([&] { return engine->getEditorWindow (0) != nullptr; }, 3000, &overall);
        auto* first = engine->getEditorWindow (0);
        expect (first != nullptr, "editor created");

        if (first != nullptr)
        {
            first->setVisible (false); // as if closed by the user
            ui.getEditButton (0).triggerClick();
            testutil::pumpUntil ([&] { return onScreen (first); }, 3000, &overall);
            expect (engine->getEditorWindow (0) == first && onScreen (first), "same window shown again");
        }
        engine->closeEditor (0);
    }

    void removeSynth()
    {
        beginTest ("removing the synth while playing is safe and silences the output");
        const auto& ui = *window->content;
        engine->clearSlot (0);
        testutil::pumpFor (300, &overall);
        engine->meter.peak = 0.0f;
        testutil::pumpFor (500, &overall);
        expectEquals (engine->meter.peak.load(), 0.0f, "silent");
        expect (ui.getSlotButtonText (0).startsWith ("Empty"), ui.getSlotButtonText (0));

        engine->loadPlugin (0, synth);
        testutil::pumpUntil ([&] { return ! engine->isAnySlotLoading(); }, 20000, &overall);
        engine->saveSession(); // the app smoke test plays this session
    }

    void checkStalls()
    {
        beginTest ("the UI never stalled");
        expectEquals (mlog::getStallCount (false), 0, "stalls seen by the watchdog outside plugin loads (see the log)");
        expect (overall.maxGapMs < 1000, "longest UI message, not counting plugin loading: " + String (overall.maxGapMs) + " ms");
        expect (overall.maxLoadGapMs < 3000, "longest plugin load on the UI thread: " + String (overall.maxLoadGapMs) + " ms");
        logMessage ("    longest UI message " + String (overall.maxGapMs) + " ms, longest plugin load "
                    + String (overall.maxLoadGapMs) + " ms");
    }

    void closeWhilePlaying()
    {
        beginTest ("closing while playing is clean");
        window.reset();
        engine.reset();
        testutil::pumpFor (200);
        expectEquals (mlog::getStallCount (false), 0, "closing the window and the engine stalled the UI");
    }

    std::unique_ptr<HostEngine> engine;
    std::unique_ptr<TestWindow> window;
    testutil::PumpStats overall;
    PluginDescription synth;                         // found by the scan
    std::optional<PluginDescription> delay, reverb;  // used when installed
};

namespace
{
    GuiE2ETests guiE2ETests;
}
