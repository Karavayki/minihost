// Unit tests for editing patterns (copy, paste, clear, temp save, reload), MIDI program
// change and decimal tempos. No plugins and no audio device.
#include "TestHelpers.h"
#include "HostEngine.h"
#include "TempoSlider.h"
#include "PatternPlayer.h"
#include "StepSequencer.h"

using namespace juce;
using namespace pattern;

namespace
{
    Trig trig (int note, int velocity = 100)
    {
        Trig t;
        t.on = true;
        t.note = note;
        t.velocity = velocity;
        return t;
    }

    Selection steps (int patternIndex, std::vector<int> selected, int target)
    {
        return { .scope = Scope::steps, .pattern = patternIndex, .page = target / stepsPerPage, .steps = std::move (selected), .target = target };
    }

    Selection page (int patternIndex, int pageIndex)   { return { .scope = Scope::page, .pattern = patternIndex, .page = pageIndex, .steps = {}, .target = pageIndex * stepsPerPage }; }
    Selection whole (int patternIndex)                 { return { .scope = Scope::pattern, .pattern = patternIndex, .page = 0, .steps = {}, .target = 0 }; }

    std::vector<int> stepsOn (const Pattern& p)
    {
        std::vector<int> on;
        for (int i = 0; i < maxSteps; ++i)
            if (p.trigs[(size_t) i].on)
                on.push_back (i);
        return on;
    }

    String testLog() { return testutil::outDir().getChildFile ("tests.log").loadFileAsString(); }

    HostEngine::Options offlineIn (const String& name)
    {
        HostEngine::Options o;
        o.dataDir = testutil::freshDir (name);
        o.openAudioDevice = false;
        return o;
    }

    // One block through the sequencer node; returns what it sent on
    MidiBuffer process (StepSequencer& seq, const std::vector<std::pair<int, MidiMessage>>& in, int numSamples = 512)
    {
        AudioBuffer<float> audio (2, numSamples);
        auto midi = testutil::presizedMidiBuffer();
        for (const auto& [at, m] : in)
            midi.addEvent (m, at);
        seq.processBlock (audio, midi);
        return midi;
    }

    bool contains (const MidiBuffer& midi, const std::function<bool (const MidiMessage&, int)>& match)
    {
        return std::ranges::any_of (midi, [&match] (const MidiMessageMetadata& meta)
        {
            return match (meta.getMessage(), meta.samplePosition);
        });
    }
}

//==============================================================================
class PatternEditingTests final : public UnitTest
{
public:
    PatternEditingTests() : UnitTest ("Pattern editing: copy, paste, clear, temp save, reload", "unit") {}

    void runTest() override
    {
        beginTest ("a pattern pastes into another, and pasting again straight away undoes it");
        {
            auto project = std::make_unique<Project>();
            Editor editor;
            auto& a01 = project->patterns[0];
            a01.trigs[0] = trig (48); a01.trigs[4] = trig (55, 90);
            a01.length = 24; a01.swing = 60; a01.bpm = 92.5;

            expectEquals (editor.copy (*project, whole (0)), String ("copy A01"));
            expectEquals (editor.describeClip(), String ("A01"));
            expectEquals (editor.paste (*project, whole (2)), String ("paste A01 into A03"));
            expect (project->patterns[2] == a01, "everything comes along: trigs, length, swing, tempo");
            expect (editor.wouldUndo (Editor::Command::paste, *project, whole (2)), "the Paste button can say Undo");

            expectEquals (editor.paste (*project, whole (2)), String ("undo paste A01 into A03"));
            expect (project->patterns[2] == Pattern(), "back as it was");
            expect (! editor.wouldUndo (Editor::Command::paste, *project, whole (2)));
            editor.paste (*project, whole (2));
            expect (project->patterns[2] == a01, "a third press pastes again");
        }

        beginTest ("a page pastes into the page shown, in this pattern or another");
        {
            auto project = std::make_unique<Project>();
            Editor editor;
            auto& a01 = project->patterns[0];
            a01.setLength (32);
            a01.trigs[1] = trig (60); a01.trigs[15] = trig (72);
            a01.trigs[16] = trig (40); // page 2, which the paste replaces

            editor.copy (*project, page (0, 0));
            expectEquals (editor.paste (*project, page (0, 1)), String ("paste A01 page 1 into A01 page 2"));
            expect (stepsOn (a01) == std::vector<int> { 1, 15, 17, 31 }, "page 2 is a copy of page 1, its old trig gone");

            project->patterns[5].setLength (64);
            editor.paste (*project, page (5, 3));
            expect (stepsOn (project->patterns[5]) == std::vector<int> { 49, 63 });
            expectEquals (project->patterns[5].trigs[63].note, 72);
        }

        beginTest ("steps paste with their spacing from the selected step; any past the end are left out");
        {
            auto project = std::make_unique<Project>();
            Editor editor;
            auto& p = project->patterns[0];
            p.trigs[0] = trig (60); p.trigs[3] = trig (64);
            p.trigs[9] = trig (99); // an empty copied step clears it

            expectEquals (editor.copy (*project, steps (0, { 0, 1, 3 }, 0)), String ("copy A01 steps 1-2, 4"));
            expectEquals (editor.paste (*project, steps (0, {}, 8)), String ("paste A01 steps 1-2, 4 at A01 steps 9-10, 12"));
            expect (stepsOn (p) == std::vector<int> { 0, 3, 8, 11 });
            expectEquals (p.trigs[11].note, 64);

            const auto told = editor.paste (*project, steps (0, {}, 14));
            expect (told.contains ("at A01 steps 15-16") && told.contains ("1 past the pattern's end left out"), told);
            expect (p.trigs[14].on && ! p.trigs[15].on, "step 15 gets the first copied step, step 16 the empty second one");
        }

        beginTest ("the clipboard holds one thing at a time");
        {
            auto project = std::make_unique<Project>();
            Editor editor;
            expect (! editor.hasClip());
            expect (editor.paste (*project, whole (1)).startsWith ("nothing to paste"));
            editor.copy (*project, page (0, 0));
            expect (editor.clipScope() == Scope::page);
            editor.copy (*project, steps (0, { 2 }, 2));
            expect (editor.clipScope() == Scope::steps, "copying steps replaced the page");
            expectEquals (editor.describeClip(), String ("A01 step 3"));
        }

        beginTest ("clear removes trigs and keeps the pattern's settings; clearing again undoes it");
        {
            auto project = std::make_unique<Project>();
            Editor editor;
            auto& p = project->patterns[3];
            p.setLength (32);
            for (const int i : { 0, 3, 8, 16, 20 })
                p.trigs[(size_t) i] = trig (60 + i);
            p.swing = 70;
            const auto original = p;

            expectEquals (editor.clear (*project, steps (3, { 0, 3 }, 0)), String ("clear A04 steps 1, 4"));
            expect (stepsOn (p) == std::vector<int> { 8, 16, 20 });
            expectEquals (editor.clear (*project, steps (3, { 0, 3 }, 0)), String ("undo clear A04 steps 1, 4"));
            expect (p == original);

            expectEquals (editor.clear (*project, page (3, 1)), String ("clear A04 page 2"));
            expect (stepsOn (p) == std::vector<int> { 0, 3, 8 });

            expectEquals (editor.clear (*project, whole (3)), String ("clear A04"));
            expect (stepsOn (p).empty(), "no trigs left");
            expect (p.length == 32 && p.swing == 70, "length and swing kept");
            expect (editor.clear (*project, whole (3)).startsWith ("undo clear A04"));
            expect (stepsOn (p) == std::vector<int> { 0, 3, 8 }, "the undo goes back one clear");
        }

        beginTest ("pressing Paste or Clear again after an edit runs it again instead of undoing");
        {
            auto project = std::make_unique<Project>();
            Editor editor;
            project->patterns[0].trigs[0] = trig (60);
            editor.copy (*project, whole (0));
            editor.paste (*project, whole (1));
            project->patterns[1].trigs[5] = trig (70); // an edit in between
            expect (! editor.wouldUndo (Editor::Command::paste, *project, whole (1)));
            expectEquals (editor.paste (*project, whole (1)), String ("paste A01 into A02"), "a new paste, not an undo");
            expect (! project->patterns[1].trigs[5].on);

            editor.clear (*project, whole (1));
            editor.copy (*project, whole (0)); // copying something new: the next press is a fresh command
            expect (! editor.wouldUndo (Editor::Command::clear, *project, whole (1)));

            editor.copy (*project, page (0, 0));
            editor.paste (*project, page (1, 0));
            expect (editor.wouldUndo (Editor::Command::paste, *project, page (1, 0)));
            expect (! editor.wouldUndo (Editor::Command::paste, *project, page (1, 1)), "a different place isn't the same paste");
        }

        beginTest ("temp save and reload, with undo, and reload without a save goes back to the pattern as loaded");
        {
            auto project = std::make_unique<Project>();
            project->patterns[2].trigs[0] = trig (50);
            Editor editor;
            editor.setSavedState (*project); // as loaded

            project->patterns[2].trigs[1] = trig (51);
            expectEquals (editor.reload (*project, 2), String ("reload A03 as it was loaded"));
            expect (stepsOn (project->patterns[2]) == std::vector<int> { 0 });
            expectEquals (editor.reload (*project, 2), String ("undo reload A03 as it was loaded"));
            expect (stepsOn (project->patterns[2]) == std::vector<int> { 0, 1 });

            expectEquals (editor.save (*project, 2), String ("temp save A03"));
            expect (editor.hasTempSave (2) && ! editor.hasTempSave (3));
            project->patterns[2].trigs[7] = trig (57);
            expectEquals (editor.reload (*project, 2), String ("reload A03 from its temp save"));
            expect (stepsOn (project->patterns[2]) == std::vector<int> { 0, 1 });
            expect (editor.reload (*project, 2).startsWith ("undo reload"));
            expect (project->patterns[2].trigs[7].on, "the undo brings the edit back");

            editor.reload (*project, 2);
            expectEquals (editor.reload (*project, 2), String ("undo reload A03 from its temp save"));
            editor.reload (*project, 2);
            expect (editor.reload (*project, 2).startsWith ("undo"), "reload and undo alternate");
            editor.save (*project, 2);
            expectEquals (editor.reload (*project, 2), String ("reload A03: no changes since its temp save"));

            editor.setSavedState (*project);
            expect (! editor.hasTempSave (2), "loading a session drops the temp saves");
        }

        beginTest ("steps are named in ranges for the log");
        {
            expectEquals (describeSteps ({ 4 }), String ("step 5"));
            expectEquals (describeSteps ({ 0, 1, 2, 3, 8 }), String ("steps 1-4, 9"));
            expectEquals (describeSteps ({ 0, 2, 4 }), String ("steps 1, 3, 5"));
            expectEquals (describeSteps ({}), String ("no steps"));
        }

        beginTest ("the engine keeps the editor, and a loaded session is what Reload goes back to");
        {
            const auto options = offlineIn ("editing-session");
            {
                HostEngine engine (options);
                engine.patternProject().patterns[4].trigs[2] = trig (62);
                engine.sequencer().programChangeChannel = 9;
                engine.sequencer().bpm = 92.5;
                engine.saveSession();
            }
            HostEngine engine (options);
            engine.restoreSession();
            expectEquals (engine.sequencer().programChangeChannel.load(), 9, "program change channel saved");
            expectEquals (engine.sequencer().bpm.load(), 92.5, "decimal tempo saved");

            engine.patternProject().patterns[4].trigs[3] = trig (63);
            engine.patternEditor().reload (engine.patternProject(), 4);
            expect (stepsOn (engine.patternProject().patterns[4]) == std::vector<int> { 2 }, "back to the pattern as loaded");
        }
    }
};

//==============================================================================
class ProgramChangeTests final : public UnitTest
{
public:
    ProgramChangeTests() : UnitTest ("MIDI program change", "unit") {}

    void runTest() override
    {
        const auto isProgramChange = [] (const MidiMessage& m, int) { return m.isProgramChange(); };

        beginTest ("program change 0 to 95 selects A01 to F16 and doesn't reach the synth");
        {
            StepSequencer seq;
            seq.prepareToPlay (48000.0, 512);
            const auto out = process (seq, { { 10, MidiMessage::noteOn (1, 60, (uint8) 100) },
                                             { 20, MidiMessage::programChange (3, 37) },
                                             { 30, MidiMessage::controllerEvent (1, 1, 64) } });
            expectEquals (seq.patternPlayer().requestedPattern.load(), 37);
            expectEquals (patternName (37), String ("C06"));
            expect (! contains (out, isProgramChange), "taken, not passed on");
            expect (contains (out, [] (auto& m, int at) { return m.isNoteOn() && at == 10; }), "the note still passes");
            expect (contains (out, [] (auto& m, int at) { return m.isController() && at == 30; }), "the controller still passes");
            expectEquals ((int) seq.programChanges.load(), 1);
            expectEquals (seq.lastProgramChange.load(), 37);
        }

        beginTest ("program change 96 to 127 is taken but selects nothing");
        {
            StepSequencer seq;
            seq.prepareToPlay (48000.0, 512);
            seq.patternPlayer().requestedPattern = 4;
            const auto out = process (seq, { { 0, MidiMessage::programChange (1, 100) } });
            expectEquals (seq.patternPlayer().requestedPattern.load(), 4);
            expect (! contains (out, isProgramChange));
            expectEquals (seq.lastProgramChange.load(), 100, "the engine logs it as ignored");
        }

        beginTest ("with program change off, or on another channel, it goes on to the synth");
        {
            StepSequencer seq;
            seq.prepareToPlay (48000.0, 512);
            seq.programChangeChannel = StepSequencer::programChangeOff;
            expect (contains (process (seq, { { 5, MidiMessage::programChange (1, 7) } }), isProgramChange));
            expectEquals (seq.patternPlayer().requestedPattern.load(), 0);

            seq.programChangeChannel = 2;
            expect (contains (process (seq, { { 5, MidiMessage::programChange (1, 7) } }), isProgramChange), "channel 1 isn't listened to");
            expectEquals (seq.patternPlayer().requestedPattern.load(), 0);
            expect (! contains (process (seq, { { 5, MidiMessage::programChange (2, 7) } }), isProgramChange), "channel 2 is");
            expectEquals (seq.patternPlayer().requestedPattern.load(), 7);
        }

        // A01 is 16 steps of 6000 samples at 120 BPM; the program change comes half way through
        constexpr int block = 500, pass = 16 * 6000;

        beginTest ("while playing, the chosen pattern's first note comes exactly when the current pattern ends");
        {
            StepSequencer seq;
            seq.prepareToPlay (48000.0, block);
            auto project = std::make_unique<Project>();
            project->patterns[0].trigs[0] = trig (48);
            project->patterns[1].trigs[0] = trig (60);
            seq.patternPlayer().setProject (*project);
            seq.mode = (int) StepSequencer::Mode::pattern;
            seq.bpm = 120.0;
            seq.sendMidiClock = false;
            seq.playing = true;

            std::vector<std::pair<int64, int>> noteOns;
            for (int64 at = 0; at < 2 * pass; at += block)
            {
                std::vector<std::pair<int, MidiMessage>> in;
                if (at == pass / 2)
                    in.emplace_back (123, MidiMessage::programChange (1, 1));
                for (const auto meta : process (seq, in, block))
                    if (meta.getMessage().isNoteOn())
                        noteOns.emplace_back (at + meta.samplePosition, meta.getMessage().getNoteNumber());
            }

            expect (noteOns == std::vector<std::pair<int64, int>> { { 0, 48 }, { pass, 60 } },
                    "A01 at sample 0, then A02 at sample " + String (pass) + ", not when the message came");
        }

        beginTest ("in the engine, a program change ends the chain, with log lines");
        {
            HostEngine engine (offlineIn ("program-change-engine"));
            auto& project = engine.patternProject();
            project.patterns[0].trigs[0] = trig (48);
            project.patterns[1].trigs[0] = trig (60);
            project.patterns[2].trigs[0] = trig (72);
            project.chain = { 0, 2 };
            engine.patternsChanged();

            auto& seq = engine.sequencer();
            seq.mode = (int) StepSequencer::Mode::pattern;
            seq.bpm = 120.0;
            seq.playing = true;

            AudioBuffer<float> buffer (2, block);
            for (int64 at = 0; at < 3 * pass; at += block)
            {
                MidiBuffer in;
                if (at == pass / 2)
                    in.addEvent (MidiMessage::programChange (1, 1), 0);
                buffer.clear();
                engine.renderOffline (buffer, in);
                if (at == pass / 2)
                    engine.applyProgramChange(); // what the engine's timer does
            }

            expect (project.chain.empty(), "the chain ended");
            expectEquals (seq.patternPlayer().playingPattern.load(), 1, "A02 keeps playing: the chain didn't come back after it");
            expectEquals (seq.patternPlayer().chainPosition.load(), -1);
            const auto log = testLog();
            expect (log.contains ("midi: program change 1 queues A02"), "logged");
            expect (log.contains ("midi: chain ended by the program change"), "the chain's end logged");
        }
    }
};

//==============================================================================
class DecimalTempoTests final : public UnitTest
{
public:
    DecimalTempoTests() : UnitTest ("Decimal tempo", "unit") {}

    static Button* findButton (Component& parent, const String& text)
    {
        for (auto* child : parent.getChildren())
            if (auto* b = dynamic_cast<Button*> (child); b != nullptr && b->getButtonText() == text)
                return b;
        return nullptr;
    }

    static void type (Slider& slider, const String& text)
    {
        for (auto* child : slider.getChildren())
            if (auto* box = dynamic_cast<Label*> (child))
                box->setText (text, sendNotificationSync); // what pressing Return in the box does
    }

    void runTest() override
    {
        beginTest ("tempos are shown with one decimal place when they have one");
        {
            expectEquals (tempoName (120.0), String ("120"));
            expectEquals (tempoName (92.5), String ("92.5"));
            expectEquals (tempoName (99.96), String ("100"));
            expectEquals (tempoName (0.0), String ("Same"));
        }

        beginTest ("the tempo box takes decimals; - and + step by whole BPM");
        {
            TempoSlider slider;
            slider.setTextBoxStyle (Slider::TextBoxLeft, false, 46, 24); // makes new buttons, which must still step by 1
            slider.setValue (120.0);
            type (slider, "92.55");
            expectEquals (slider.getValue(), 92.6, "rounded to one decimal place");
            expectEquals (slider.getTextFromValue (slider.getValue()), String ("92.6"));

            auto* plus = findButton (slider, "+");
            auto* minus = findButton (slider, "-");
            expect (plus != nullptr && minus != nullptr && plus->onClick && minus->onClick);
            if (plus != nullptr && minus != nullptr)
            {
                plus->onClick();
                expectEquals (slider.getValue(), 93.6, "+ keeps the decimal");
                minus->onClick(); minus->onClick();
                expectEquals (slider.getValue(), 91.6);
            }

            type (slider, "500");
            expectEquals (slider.getValue(), 300.0, "clamped to 300");
            type (slider, "5");
            expectEquals (slider.getValue(), 20.0, "clamped to 20");
        }

        beginTest ("a pattern's tempo can be Same: + starts at the current tempo, - below 20 goes back to Same");
        {
            TempoSlider slider (true);
            for (auto* child : slider.getChildren())
                if (auto* box = dynamic_cast<Label*> (child))
                    expectEquals (box->getText(), String ("Same"), "a new control shows Same, not 0.0000000");
            slider.currentTempo = [] { return 97.4; };
            slider.setValue (0.0);
            expectEquals (slider.getTextFromValue (0.0), String ("Same"));
            slider.step (1);
            expectEquals (slider.getValue(), 97.0, "from Same, + starts at the current tempo");
            slider.setValue (20.5);
            slider.step (-1);
            expectEquals (slider.getValue(), 0.0, "below 20 is Same");
            type (slider, "same");
            expectEquals (slider.getValue(), 0.0);
            type (slider, "88.8");
            expectEquals (slider.getValue(), 88.8);
        }

        beginTest ("a decimal tempo times the steps exactly");
        {
            StepSequencer seq;
            seq.prepareToPlay (48000.0, 512); // a new sequence plays every step
            seq.bpm = 92.5;
            seq.playing = true;

            std::vector<int64> starts;
            for (int64 at = 0; at < 48000 * 2; at += 512)
                for (const auto meta : process (seq, {}))
                    if (meta.getMessage().isNoteOn())
                        starts.push_back (at + meta.samplePosition);

            const double stepLength = 48000.0 * 60.0 / 92.5 / 4.0; // 7783.78 samples
            expect (starts.size() >= 10);
            for (size_t k = 0; k < starts.size(); ++k)
                expect (std::abs ((double) starts[k] - std::ceil ((double) k * stepLength)) <= 1.0,
                        "step " + String ((int) k + 1) + " at " + String (starts[k]));
        }
    }
};

namespace
{
    PatternEditingTests patternEditingTests;
    ProgramChangeTests programChangeTests;
    DecimalTempoTests decimalTempoTests;
}
