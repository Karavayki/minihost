// Unit tests: fast, no plugins, no audio device.
#include <algorithm>
#include <set>

#include "TestHelpers.h"
#include "StepSequencer.h"
#include "SampleGuard.h"
#include "HostEngine.h"
#include "Transport.h"
#include "V1Session.h"
#include "SequencerCapture.h"
#include "PatternPlayer.h"
#include "SimplePlayer.h"
#include "Metronome.h"

using namespace juce;
using namespace capture;

namespace
{
    // Eight steps, held for half a step; steps 1, 3, 5 and 7 play, each with its own note and velocity
    simple::Sequence testSequence()
    {
        simple::Sequence s;
        s.length = 8;
        for (int i = 0; i < s.length; ++i)
        {
            auto& step = s.steps[(size_t) i];
            step.on = i % 2 == 0;
            step.note = 60 + i;
            step.velocity = 100 - i * 5;
            step.gateLength = 0.5;
        }
        return s;
    }

    simple::Sequence allGatesOn (simple::Sequence s)
    {
        for (auto& step : s.steps)
            step.on = true;
        return s;
    }

    simple::Sequence withGateLength (simple::Sequence s, double gateLength)
    {
        for (auto& step : s.steps)
            step.gateLength = gateLength;
        return s;
    }

    void setTestPattern (StepSequencer& seq, const simple::Sequence& sequence = testSequence())
    {
        seq.simplePlayer().setSequence (sequence);
        seq.bpm = 120.0;
        seq.midiChannel = 1;
        seq.scale = 0;
    }

    HostEngine::Options offline (const File& dir)
    {
        HostEngine::Options o;
        o.dataDir = dir;
        o.openAudioDevice = false;
        return o;
    }

    // What a session holds that MiniHost 1.0.0 didn't save, by name, as text so one list covers every type
    std::vector<std::pair<String, String>> settingsAddedInV2 (HostEngine& engine)
    {
        auto& seq = engine.sequencer();
        const auto& project = engine.patternProject();
        StringArray chain;
        for (const int index : project.chain)
            chain.add (pattern::patternName (index));
        const auto changedPatterns = std::count_if (project.patterns.begin(), project.patterns.end(),
                                                    [] (const pattern::Pattern& p) { return ! (p == pattern::Pattern()); });
        return {
            { "quantized recording",    String ((int) seq.quantizeRecording.load()) },
            { "computer keys",          String ((int) seq.keysEnabled.load()) },
            { "keys transpose",         String (seq.keysTranspose.load()) },
            { "count-in",               String ((int) engine.transport().countIn.load()) },
            { "beats per bar",          String (engine.transport().beatsPerBar.load()) },
            { "click",                  String ((int) engine.metronome().enabled.load()) },
            { "click volume",           String (engine.metronome().volume.load()) },
            { "program change channel", String (seq.programChangeChannel.load()) },
            { "sequencer",              StepSequencer::modeName ((StepSequencer::Mode) seq.mode.load()) },
            { "pattern",                pattern::patternName (seq.patternPlayer().requestedPattern.load()) },
            { "chain",                  chain.joinIntoString (" ") },
            { "changed patterns",       String ((int) changedPatterns) },
        };
    }
}

//==============================================================================
class StepSequencerTests final : public UnitTest
{
public:
    StepSequencerTests() : UnitTest ("Step sequencer", "unit") {}

    // At 120 BPM and 48 kHz a step (a 16th note) is 6000 samples, and 8 steps are 48000
    void runTest() override
    {
        notesStartOnSteps();
        gateSetsNoteLength();
        timingIsBlockSizeIndependent();
        noStuckNotes();
        fullGateEndsBeforeNextNote();
        stopEndsNotes();
        liveNoteSurvivesStop();
        playStartsAtStepOne();
        tempoSetsStepLength();
        sampleRateIsRespected();
        midiChannelIsUsed();
        playheadFollowsSteps();
        noAudioOutput();
        emptyStepsStillMovePlayhead();
        notesStayInRange();
        whiteKeyModeSnapsSharps();
        midiClockFollowsTransport();
        midiClockCanBeOff();
        countersCount();
        tempoChangeKeepsStepsOnTheClock();
        stopBlockOrder();
        modeSwitchWaitsForTheBeat();
        modeSwitchLandsOnABeatBetweenSamples();
        patternStepsAndClockAreExactEverywhere();
        modeSwitchIsOnTheNextBeatEverywhere();
        patternTempoHoldsFromTheFirstBlock();
        patternSpeedChangeKeepsThePosition();
        emptyBlocksAndOutOfRangePatternTempos();
        nothingPlaysBeforeTheTransportStarts();
    }

private:
    void notesStartOnSteps()
    {
        beginTest ("notes start exactly on step boundaries with the step's note and velocity");
        StepSequencer seq; setTestPattern (seq); seq.playing = true;
        const auto ons = only (Event::on, render (seq, 96000, blocksOf (512)));
        expectEquals ((int) ons.size(), 8, "4 steps on, 2 loops");
        for (size_t i = 0; i < jmin ((size_t) 8, ons.size()); ++i)
        {
            const int step = (int) (i % 4) * 2;
            expectEquals ((int) ons[i].position, (int) i * 12000, "position of note " + String ((int) i));
            expectEquals (ons[i].note, 60 + step);
            expectEquals (ons[i].velocity, 100 - step * 5);
            expectEquals (ons[i].channel, 1);
        }
    }

    void gateSetsNoteLength()
    {
        beginTest ("each note ends gate x step length after it starts");
        for (const double gate : { 0.25, 0.5, 0.9 })
        {
            StepSequencer seq; setTestPattern (seq, withGateLength (testSequence(), gate)); seq.playing = true;
            const auto events = render (seq, 48000, blocksOf (256));
            const auto ons = only (Event::on, events);
            const auto offs = only (Event::off, events);
            expectEquals ((int) offs.size(), (int) ons.size(), "one note-off per note-on at gate " + String (gate));
            for (size_t i = 0; i < jmin (ons.size(), offs.size()); ++i)
            {
                expectEquals ((int) (offs[i].position - ons[i].position), (int) std::ceil (6000.0 * gate));
                expectEquals (offs[i].note, ons[i].note);
            }
        }
    }

    void timingIsBlockSizeIndependent()
    {
        beginTest ("timing is the same for every block size");
        StepSequencer reference; setTestPattern (reference); reference.playing = true;
        const auto expected = render (reference, 100000, blocksOf (512));

        Random random (1234);
        const std::vector<std::pair<String, std::function<int()>>> blockSizes {
            { "1", blocksOf (1) }, { "64", blocksOf (64) }, { "480", blocksOf (480) }, { "1000", blocksOf (1000) },
            { "4096", blocksOf (4096) }, { "random", [&random] { return 1 + random.nextInt (3000); } } };

        for (const auto& [label, sizes] : blockSizes)
        {
            StepSequencer seq; setTestPattern (seq); seq.playing = true;
            const auto got = render (seq, 100000, sizes);
            expect (got == expected, "blocks of " + label + " gave " + String ((int) got.size()) + " events, expected "
                                     + String ((int) expected.size())
                                     + (got.empty() ? String() : ", first " + describe (got.front())));
        }
    }

    void noStuckNotes()
    {
        beginTest ("one note at a time and no stuck notes");
        StepSequencer seq; setTestPattern (seq, withGateLength (allGatesOn (testSequence()), 1.0));
        seq.playing = true;

        int held = 0, mostHeld = 0;
        for (const auto& e : render (seq, 200000, blocksOf (333)))
        {
            if (e.kind == Event::on)
                ++held;
            else if (e.kind == Event::off)
                --held;
            mostHeld = jmax (mostHeld, held);
            expect (held >= 0, "note-off without a note-on at " + describe (e));
        }
        expectEquals (mostHeld, 1);
    }

    void fullGateEndsBeforeNextNote()
    {
        beginTest ("at 100% gate the note-off comes before the next note-on on the same sample");
        StepSequencer seq; setTestPattern (seq, withGateLength (allGatesOn (testSequence()), 1.0));
        seq.playing = true;
        const auto events = render (seq, 13000, blocksOf (6000));

        bool offThenOn = false;
        for (size_t i = 0; i + 1 < events.size(); ++i)
            offThenOn |= events[i].position == 6000 && events[i].kind == Event::off
                      && events[i + 1].position == 6000 && events[i + 1].kind == Event::on;
        expect (offThenOn, "a note-off then a note-on at sample 6000");
    }

    void stopEndsNotes()
    {
        beginTest ("stopping ends the held note, sends all-notes-off and clears the playhead");
        StepSequencer seq; setTestPattern (seq, withGateLength (testSequence(), 1.0)); seq.playing = true;
        render (seq, 1000, blocksOf (500)); // stop while step 1's note is held
        expectEquals (seq.currentStep.load(), 0);

        seq.playing = false;
        const auto events = render (seq, 512, blocksOf (512));
        expect (! only (Event::off, events).empty(), "note-off");
        expect (! only (Event::allOff, events).empty(), "all-notes-off");
        expectEquals (seq.currentStep.load(), -1);
        expect (render (seq, 48000, blocksOf (512)).empty(), "silent while stopped");
    }

    void liveNoteSurvivesStop()
    {
        beginTest ("a live note played in the block that stops comes after the all-notes-off, so it sounds");
        StepSequencer seq; setTestPattern (seq); seq.playing = true;
        render (seq, 1000, blocksOf (500));
        seq.playing = false;

        AudioBuffer<float> audio (2, 512);
        auto midi = testutil::presizedMidiBuffer();
        midi.addEvent (MidiMessage::noteOn (1, 50, (uint8) 100), 0);
        seq.processBlock (audio, midi);

        int allOff = -1, liveOn = -1, index = 0;
        for (const auto meta : midi)
        {
            const auto m = meta.getMessage();
            if (m.isAllNotesOff()) allOff = index;
            if (m.isNoteOn() && m.getNoteNumber() == 50) liveOn = index;
            ++index;
        }
        expect (allOff >= 0 && liveOn > allOff, "all-notes-off at " + String (allOff) + ", live note-on at " + String (liveOn));
    }

    void playStartsAtStepOne()
    {
        beginTest ("playing again starts at step 1 on the first sample");
        StepSequencer seq; setTestPattern (seq); seq.playing = true;
        render (seq, 30000, blocksOf (512));
        seq.playing = false;
        render (seq, 512, blocksOf (512));
        seq.playing = true;

        const auto ons = only (Event::on, render (seq, 512, blocksOf (512)));
        expect (! ons.empty() && ons[0].position == 0 && ons[0].note == 60, "note 60 first, at sample 0");
        expectEquals (seq.currentStep.load(), 0);
    }

    void tempoSetsStepLength()
    {
        beginTest ("tempo sets the step length");
        for (const double bpm : { 60.0, 90.0, 174.0 })
        {
            StepSequencer seq; setTestPattern (seq, allGatesOn (testSequence()));
            seq.bpm = bpm; seq.playing = true;

            const auto ons = only (Event::on, render (seq, 100000, blocksOf (512)));
            expect (ons.size() >= 3, "notes at " + String (bpm) + " BPM");
            if (ons.size() >= 3)
                expectEquals ((int) ons[2].position, (int) std::ceil (2.0 * 48000.0 * 60.0 / bpm / 4.0));
        }
    }

    void sampleRateIsRespected()
    {
        beginTest ("the sample rate is respected");
        StepSequencer seq; setTestPattern (seq); seq.playing = true;
        const auto ons = only (Event::on, render (seq, 50000, blocksOf (512), 44100.0));
        expect (ons.size() >= 2 && ons[1].position == (int64) std::ceil (2 * 44100.0 * 60.0 / 120.0 / 4.0),
                "the second note two sixteenths in, at 44.1 kHz");
    }

    void midiChannelIsUsed()
    {
        beginTest ("the MIDI channel setting is used");
        StepSequencer seq; setTestPattern (seq); seq.midiChannel = 5; seq.playing = true;
        for (auto& e : only (Event::on, render (seq, 20000, blocksOf (512))))
            expectEquals (e.channel, 5);
    }

    void playheadFollowsSteps()
    {
        beginTest ("the playhead follows the steps and wraps after step 8");
        StepSequencer seq; setTestPattern (seq); seq.playing = true;
        render (seq, 6000 * 3 + 1, blocksOf (100));
        expectEquals (seq.currentStep.load(), 3);
        render (seq, 6000 * 5, blocksOf (100));
        expectEquals (seq.currentStep.load(), 0);
    }

    void noAudioOutput()
    {
        beginTest ("the sequencer outputs no audio");
        StepSequencer seq; setTestPattern (seq); seq.playing = true;
        bool producedAudio = false;
        render (seq, 20000, blocksOf (512), 48000.0, &producedAudio);
        expect (! producedAudio);
    }

    void emptyStepsStillMovePlayhead()
    {
        beginTest ("with every step off, nothing plays but the playhead still moves");
        auto rests = testSequence();
        for (auto& step : rests.steps)
            step.on = false;
        StepSequencer seq; setTestPattern (seq, rests);
        seq.playing = true;
        expect (only (Event::on, render (seq, 30000, blocksOf (512))).empty());
        expectEquals (seq.currentStep.load(), 4);
    }

    void notesStayInRange()
    {
        beginTest ("only C0 to C5 is played, whatever is stored");
        auto outOfRange = testSequence();
        outOfRange.steps[0].note = 5;  outOfRange.steps[2].note = 120;
        outOfRange.steps[4].note = 23; outOfRange.steps[6].note = 85;
        StepSequencer seq; setTestPattern (seq, outOfRange);
        seq.playing = true;

        const auto ons = only (Event::on, render (seq, 48000, blocksOf (512)));
        expectEquals ((int) ons.size(), 4);
        const int expected[] = { 24, 84, 24, 84 };
        for (size_t i = 0; i < jmin ((size_t) 4, ons.size()); ++i)
            expectEquals (ons[i].note, expected[i]);
    }

    void whiteKeyModeSnapsSharps()
    {
        beginTest ("white-key mode plays sharps as the white key below, and Chromatic plays them again");
        StepSequencer seq; setTestPattern (seq, allGatesOn (testSequence()));
        seq.scale = (int) notes::Scale::whiteKeys;
        seq.playing = true;

        const auto ons = only (Event::on, render (seq, 48000, blocksOf (512)));
        expectEquals ((int) ons.size(), 8);
        const int expected[] = { 60, 60, 62, 62, 64, 65, 65, 67 }; // C3 to G3; C#3, D#3 and F#3 go down
        for (size_t i = 0; i < jmin ((size_t) 8, ons.size()); ++i)
            expectEquals (ons[i].note, expected[i]);

        seq.scale = (int) notes::Scale::chromatic;
        seq.playing = false;
        render (seq, 512, blocksOf (512));
        seq.playing = true;
        const auto chromatic = only (Event::on, render (seq, 48000, blocksOf (512)));
        for (size_t i = 0; i < jmin ((size_t) 8, chromatic.size()); ++i)
            expectEquals (chromatic[i].note, 60 + (int) i, "chromatic plays the sharps again");
    }

    void midiClockFollowsTransport()
    {
        beginTest ("MIDI clock: Start on play, 24 ticks per beat timed to the sample, Stop on stop");
        StepSequencer seq; setTestPattern (seq); seq.playing = true;
        const auto events = render (seq, 48000, blocksOf (333)); // 1 s at 120 BPM: 2 beats
        const auto starts = only (Event::start, events);
        const auto clocks = only (Event::clock, events);
        expect (starts.size() == 1 && starts[0].position == 0, "one Start at sample 0");
        expectEquals ((int) clocks.size(), 48, "2 beats x 24 ticks");
        for (size_t i = 0; i < clocks.size(); ++i)
            expectEquals ((int) clocks[i].position, (int) i * 1000, "tick " + String ((int) i));

        seq.playing = false;
        const auto stopped = render (seq, 512, blocksOf (512));
        expectEquals ((int) only (Event::stop, stopped).size(), 1, "Stop");
        expect (only (Event::clock, stopped).empty(), "no ticks while stopped");
    }

    void midiClockCanBeOff()
    {
        beginTest ("MIDI clock can be turned off");
        StepSequencer seq; setTestPattern (seq); seq.sendMidiClock = false; seq.playing = true;
        const auto events = render (seq, 48000, blocksOf (512));
        expect (only (Event::clock, events).empty() && only (Event::start, events).empty(), "no clock ticks and no Start");
        expectEquals ((int) only (Event::on, events).size(), 4, "notes still play");
    }

    void countersCount()
    {
        beginTest ("the counters count blocks and notes");
        StepSequencer seq; setTestPattern (seq); seq.playing = true;
        render (seq, 48000, blocksOf (480));
        expectEquals ((int) seq.blocksProcessed.load(), 100);
        expectEquals ((int) seq.notesSent.load(), 4);
    }

    // Every note-on falls on a clock tick that starts a sixteenth (ticks 0, 6, 12 and so on)
    void expectNotesOnSixteenthTicks (const std::vector<Event>& events, const String& what)
    {
        const auto clocks = only (Event::clock, events);
        const auto ons = only (Event::on, events);
        expect (ons.size() > 4, what + ": enough notes to judge");
        for (const auto& on : ons)
        {
            const auto tick = std::ranges::find_if (clocks, [&] (const Event& c) { return c.position == on.position; });
            expect (tick != clocks.end() && (tick - clocks.begin()) % 6 == 0,
                    what + ": the note at " + String (on.position) + " is on a sixteenth's tick");
        }
    }

    void tempoChangeKeepsStepsOnTheClock()
    {
        beginTest ("a tempo change part-way through a step keeps the steps on the MIDI clock");
        StepSequencer seq; setTestPattern (seq); seq.playing = true;
        int64 done = 0;
        const auto events = render (seq, 96000, [&]
        {
            if (done == 2000)
                seq.bpm = 100.0; // two ticks into step 1
            done += 500;
            return 500;
        });
        expectNotesOnSixteenthTicks (events, "120 to 100 BPM");

        // The change applies from the block at 2000: ticks 1000 apart until then, 1200 after
        const auto clocks = only (Event::clock, events);
        expectEquals ((int) clocks.size(), 81, "2 ticks at 120 BPM, then 79 at 100 BPM before sample 96000");
        for (size_t i = 0; i < clocks.size(); ++i)
            expectEquals ((int) clocks[i].position, i < 2 ? (int) i * 1000 : 2000 + ((int) i - 2) * 1200,
                          "tick " + String ((int) i));
    }

    void stopBlockOrder()
    {
        beginTest ("the stop block: the sequencer's note-off, All Notes Off, then Stop, all at sample 0, before a live note");
        StepSequencer seq;
        setTestPattern (seq, allGatesOn (testSequence()));
        seq.prepareToPlay (48000.0, 512);
        AudioBuffer<float> audio (2, 512);
        auto midi = testutil::presizedMidiBuffer();
        seq.playing = true;
        seq.processBlock (audio, midi); // the first step's note is sounding
        seq.playing = false;
        midi.clear();
        midi.addEvent (MidiMessage::noteOn (1, 64, (uint8) 100), 0);
        seq.processBlock (audio, midi);

        const auto describe = [] (const MidiMessage& m)
        {
            if (m.isNoteOff())     return "off " + String (m.getNoteNumber());
            if (m.isAllNotesOff()) return String ("allNotesOff");
            if (m.isMidiStop())    return String ("stop");
            if (m.isNoteOn())      return "on " + String (m.getNoteNumber());
            return m.getDescription();
        };
        StringArray order;
        for (const auto meta : midi)
            order.add (String (meta.samplePosition) + ":" + describe (meta.getMessage()));
        expectEquals (order.joinIntoString (", "), String ("0:off 60, 0:allNotesOff, 0:stop, 0:on 64"));
    }

    void modeSwitchWaitsForTheBeat()
    {
        beginTest ("switching sequencers while playing hands over on the next beat");
        StepSequencer seq; setTestPattern (seq);
        pattern::Project project;
        project.patterns[0].trigs[0].on = true;
        project.patterns[0].trigs[0].note = 72;
        seq.patternPlayer().setProject (project);
        seq.playing = true;

        int64 done = 0;
        const auto events = render (seq, 72000, [&]
        {
            if (done == 7200)
                seq.mode = (int) StepSequencer::Mode::pattern; // 0.3 of a beat in
            done += 400;
            return 400;
        });

        const auto ons = only (Event::on, events);
        const auto first = std::ranges::find_if (ons, [] (const Event& e) { return e.note == 72; });
        expect (first != ons.end(), "the Pattern sequencer plays");
        if (first != ons.end())
            expectEquals ((int) first->position, 24000, "its first step is on beat 2");
        for (const auto& e : ons)
            expect (e.note == 72 || e.position < 24000, "the Simple sequencer plays until then, and not after");
    }

    void modeSwitchLandsOnABeatBetweenSamples()
    {
        beginTest ("a switch of sequencers lands on the next beat even when that beat falls between samples");
        // 64 BPM at 44.1 kHz: a beat is 41343.75 samples, so beat 2 is at 82687.5, which
        // the sample 82688 reaches. The block that starts there opens just past the beat.
        StepSequencer seq; setTestPattern (seq);
        seq.bpm = 64.0;
        pattern::Project project;
        project.patterns[0].trigs[0].on = true;
        project.patterns[0].trigs[0].note = 72;
        seq.patternPlayer().setProject (project);
        seq.playing = true;

        int64 done = 0;
        const auto events = render (seq, 130000, [&]
        {
            if (done == 51200)
                seq.mode = (int) StepSequencer::Mode::pattern; // in the middle of beat 2 (beats count from 1)
            done += 256;
            return 256;
        }, 44100.0);

        const auto ons = only (Event::on, events);
        const auto first = std::ranges::find_if (ons, [] (const Event& e) { return e.note == 72; });
        expect (first != ons.end(), "the Pattern sequencer plays");
        if (first != ons.end())
            expectEquals ((int) first->position, 82688, "its first step is at the first sample of the next beat");
    }

    void patternTempoHoldsFromTheFirstBlock()
    {
        beginTest ("a pattern with its own tempo plays at it from the first block, at any buffer size");
        // The GUI's tempo is 60 BPM; pattern A01 says 120, where a sixteenth is 6000 samples
        for (const int block : { 64, 512, 4096 })
        {
            StepSequencer seq; setTestPattern (seq);
            Transport transport (seq);
            transport.setSampleRate (48000.0);
            seq.setTimeline (&transport);
            seq.bpm = 60.0;
            seq.mode = (int) StepSequencer::Mode::pattern;
            pattern::Project project;
            project.patterns[0].bpm = 120.0;
            for (const int step : { 0, 1, 2 })
            {
                project.patterns[0].trigs[(size_t) step].on = true;
                project.patterns[0].trigs[(size_t) step].note = 60 + step;
            }
            seq.patternPlayer().setProject (project);
            seq.play();

            const auto ons = only (Event::on, render (seq, 24000, blocksOf (block, transport)));
            StringArray got;
            for (const auto& e : ons)
                got.add (String (e.position));
            expectEquals (got.joinIntoString (" "), String ("0 6000 12000"), "note positions with blocks of " + String (block));
            expectEquals (seq.bpm.load(), 120.0, "the tempo is the pattern's");
        }
    }

    void emptyBlocksAndOutOfRangePatternTempos()
    {
        beginTest ("a block of no samples plays nothing and loses nothing, and the next block carries on");
        {
            StepSequencer seq; setTestPattern (seq);
            seq.prepareToPlay (48000.0, 512);
            seq.playing = true;
            AudioBuffer<float> empty (2, 0);
            auto midi = testutil::presizedMidiBuffer();
            seq.processBlock (empty, midi);
            expect (midi.isEmpty(), "no events in a block of no samples");

            AudioBuffer<float> audio (2, 512);
            seq.processBlock (audio, midi);
            bool step1AtZero = false;
            for (const auto meta : midi)
                step1AtZero = step1AtZero || (meta.getMessage().isNoteOn() && meta.samplePosition == 0);
            expect (step1AtZero, "step 1 plays on the first sample of the next block");
        }

        beginTest ("a pattern's tempo outside 20 to 300 BPM is kept in range");
        for (const auto [patternBpm, stepSamples] : { std::pair { 1000.0, 2400 }, std::pair { 5.0, 36000 } })
        {
            StepSequencer seq; setTestPattern (seq);
            seq.mode = (int) StepSequencer::Mode::pattern;
            pattern::Project project;
            project.patterns[0].bpm = patternBpm;
            project.patterns[0].trigs[0].on = project.patterns[0].trigs[1].on = true;
            seq.patternPlayer().setProject (project);
            seq.play();
            expectEquals (seq.bpm.load(), patternBpm > 300.0 ? 300.0 : 20.0, "the tempo Play sets for a pattern at " + String (patternBpm));
            const auto ons = only (Event::on, render (seq, 2 * stepSamples, blocksOf (512)));
            expect (ons.size() == 2 && ons[1].position == stepSamples,
                    "a pattern at " + String (patternBpm) + " BPM: the second step at " + String (stepSamples) + ", got " + String ((int) ons.size()) + " notes");
        }
    }

    // The first sample at or after a point `beats` into the song, worked out from the
    // tempo and sample rate alone, as the tests' expected values
    static int64 sampleOfBeat (double beats, double bpm, double sampleRate)
    {
        return (int64) std::ceil (beats * 60.0 * sampleRate / bpm - 1e-6);
    }

    // Plays 16 Pattern steps and their MIDI clock; says what is wrong, or nothing
    static String patternAndClockProblem (double bpm, double rate, int block)
    {
        StepSequencer seq; setTestPattern (seq);
        seq.mode = (int) StepSequencer::Mode::pattern;
        seq.bpm = bpm;
        pattern::Project project;
        for (size_t step = 0; step < 16; ++step)
        {
            project.patterns[0].trigs[step].on = true;
            project.patterns[0].trigs[step].note = 36 + (int) step;
        }
        seq.patternPlayer().setProject (project);
        seq.playing = true;

        constexpr int numSteps = 16, numTicks = 24 * 4;
        const auto events = render (seq, sampleOfBeat (numSteps / 4.0, bpm, rate), blocksOf (block), rate);
        const auto ons = only (Event::on, events);
        const auto ticks = only (Event::clock, events);

        bool good = (int) ons.size() == numSteps && (int) ticks.size() == numTicks;
        for (int n = 0; good && n < numSteps; ++n)
            good = ons[(size_t) n].position == sampleOfBeat (n / 4.0, bpm, rate) && ons[(size_t) n].note == 36 + n;
        for (int k = 0; good && k < numTicks; ++k)
            good = ticks[(size_t) k].position == sampleOfBeat (k / 24.0, bpm, rate);
        if (good)
            return {};
        return String (bpm) + " BPM, " + String (rate) + " Hz, blocks of " + String (block) + ": " + String ((int) ons.size())
             + " of " + String (numSteps) + " steps and " + String ((int) ticks.size()) + " of " + String (numTicks)
             + " ticks, or one off its sample";
    }

    void patternStepsAndClockAreExactEverywhere()
    {
        beginTest ("Pattern steps and MIDI clock ticks are on their own samples across tempos, sample rates and buffer sizes");
        int cases = 0, wrong = 0;
        for (const double bpm : { 20.0, 37.5, 64.0, 97.0, 113.0, 120.0, 133.0, 150.25, 199.0, 300.0 })
            for (const double rate : { 44100.0, 48000.0, 96000.0 })
                for (const int block : { 37, 512, 4096 })
                {
                    ++cases;
                    if (const auto problem = patternAndClockProblem (bpm, rate, block); problem.isNotEmpty())
                    {
                        ++wrong;
                        expect (false, problem);
                    }
                }
        logMessage ("    " + String (cases) + " combinations, " + String (wrong) + " wrong");
        expectEquals (cases, 90, "the grid was run in full");
        expectEquals (wrong, 0, "combinations with a step or a tick off its sample");
    }

    // Asks for the Pattern sequencer in the first block that starts at or after 1.3 beats, and says
    // what is wrong with where it started, or nothing
    static String switchProblem (double bpm, double rate, int block)
    {
        StepSequencer seq; setTestPattern (seq);
        seq.bpm = bpm;
        pattern::Project project;
        project.patterns[0].trigs[0].on = true;
        project.patterns[0].trigs[0].note = 24; // below anything the Simple sequencer plays
        seq.patternPlayer().setProject (project);
        seq.playing = true;

        int64 done = 0, requestedAt = -1;
        const auto ons = only (Event::on, render (seq, sampleOfBeat (4.0, bpm, rate), [&]
        {
            if (requestedAt < 0 && done >= sampleOfBeat (1.3, bpm, rate))
            {
                requestedAt = done;
                seq.mode = (int) StepSequencer::Mode::pattern;
            }
            done += block;
            return block;
        }, rate));

        int beat = 0;
        while (sampleOfBeat (beat, bpm, rate) < requestedAt)
            ++beat;
        const auto expectedAt = sampleOfBeat (beat, bpm, rate);
        const auto first = std::ranges::find_if (ons, [] (const Event& e) { return e.note == 24; });
        if (requestedAt >= 0 && first != ons.end() && first->position == expectedAt)
            return {};
        return String (bpm) + " BPM, " + String (rate) + " Hz, blocks of " + String (block) + ": asked at " + String (requestedAt)
             + ", expected the Pattern sequencer at " + String (expectedAt) + ", got "
             + (first != ons.end() ? String (first->position) : String ("no note"));
    }

    void modeSwitchIsOnTheNextBeatEverywhere()
    {
        beginTest ("a switch of sequencers starts the new one on the first beat at or after the request, at every tempo, rate and buffer size");
        int cases = 0, wrong = 0;
        for (const double bpm : { 20.0, 64.0, 97.0, 113.0, 133.0, 199.0, 300.0 })
            for (const double rate : { 44100.0, 48000.0, 96000.0 })
                for (const int block : { 37, 256, 512, 1000, 4096 })
                {
                    ++cases;
                    if (const auto problem = switchProblem (bpm, rate, block); problem.isNotEmpty())
                    {
                        ++wrong;
                        expect (false, problem);
                    }
                }
        logMessage ("    " + String (cases) + " combinations, " + String (wrong) + " wrong");
        expectEquals (cases, 105, "the grid was run in full");
        expectEquals (wrong, 0, "combinations where the switch missed its beat");
    }

    void patternSpeedChangeKeepsThePosition()
    {
        beginTest ("a Pattern speed change while playing applies from there on, without moving the position");
        // Sixteenths are 6000 samples at 120 BPM. At 9000, a step and a half in, the speed doubles
        // (3000 per step): the next step is half a step later at the new rate, and the rest follow.
        StepSequencer seq; setTestPattern (seq);
        seq.mode = (int) StepSequencer::Mode::pattern;
        pattern::Project project;
        for (auto& trig : project.patterns[0].trigs)
        {
            trig.on = true;
            trig.note = 40;
        }
        project.patterns[0].speedIndex = 4; // 1x
        seq.patternPlayer().setProject (project);
        seq.playing = true;

        int64 done = 0;
        const auto ons = only (Event::on, render (seq, 18000, [&]
        {
            if (done == 9000)
            {
                project.patterns[0].speedIndex = 6; // 2x
                seq.patternPlayer().setProject (project);
            }
            done += 500;
            return 500;
        }));
        StringArray got;
        for (const auto& e : ons)
            got.add (String (e.position));
        expectEquals (got.joinIntoString (" "), String ("0 6000 10500 13500 16500"), "step positions around the speed change");
    }

    void nothingPlaysBeforeTheTransportStarts()
    {
        beginTest ("Play pressed between the transport and the sequencer waits for the count-in");
        StepSequencer seq; setTestPattern (seq);
        Transport transport (seq);
        transport.setSampleRate (48000.0);
        transport.countIn = true;
        seq.setTimeline (&transport);
        seq.prepareToPlay (48000.0, 512);

        AudioBuffer<float> audio (2, 512);
        auto midi = testutil::presizedMidiBuffer();
        transport.advance (512); // stopped
        seq.recording = true;
        seq.playing = true;      // pressed now, as the graph starts this block
        seq.processBlock (audio, midi);
        expect (midi.isEmpty(), "no note and no MIDI Start in the block the transport saw as stopped");

        int64 before = 512, firstNote = -1, firstStart = -1, firstTick = -1;
        while (firstNote < 0 && before < 200000)
        {
            transport.advance (512);
            midi.clear();
            seq.processBlock (audio, midi);
            for (const auto meta : midi)
            {
                const auto m = meta.getMessage();
                const auto keepFirst = [&] (int64& first) { if (first < 0) first = before + meta.samplePosition; };
                if (m.isNoteOn())          keepFirst (firstNote);
                else if (m.isMidiStart())  keepFirst (firstStart);
                else if (m.isMidiClock())  keepFirst (firstTick);
            }
            before += 512;
        }
        expectEquals ((int) firstNote, 512 + 96000, "the first note comes one bar (4 beats) after the count-in starts");
        expectEquals ((int) firstStart, 512 + 96000, "MIDI Start goes out with the first note, not at the count-in");
        expectEquals ((int) firstTick, 512 + 96000, "the first clock tick too");
    }
};

//==============================================================================
class NotesTests final : public UnitTest
{
public:
    NotesTests() : UnitTest ("Notes", "unit") {}

    void runTest() override
    {
        using namespace notes;

        beginTest ("names put middle C at C3");
        expectEquals (toName (60), String ("C3"));
        expectEquals (toName (0), String ("C-2"));
        expectEquals (toName (127), String ("G8"));
        expectEquals (toName (61), String ("C#3"));

        beginTest ("names and numbers are parsed");
        expectEquals (fromName ("C3"), 60);
        expectEquals (fromName ("c3"), 60);
        expectEquals (fromName ("C#3"), 61);
        expectEquals (fromName ("Bb2"), 58);
        expectEquals (fromName ("A 3"), 69);
        expectEquals (fromName ("C-2"), 0);
        expectEquals (fromName ("G8"), 127);
        expectEquals (fromName ("60"), 60);
        expectEquals (fromName (" 0 "), 0);

        beginTest ("every note's name parses back to it");
        for (int n = 0; n < 128; ++n)
            expectEquals (fromName (toName (n)), n);

        beginTest ("anything else is -1");
        for (const auto* text : { "", "H3", "C", "128", "-1", "G#8", "C-3", "3C", "C3x", "##", "C--1" })
            expectEquals (fromName (text), -1, String ("'") + text + "'");

        auto countInScale = [] (Scale s)
        {
            int count = 0;
            for (int n = lowest; n <= highest; ++n)
                count += inScale (n, s) ? 1 : 0;
            return count;
        };

        beginTest ("the range is C0 to C5");
        expectEquals (toName (lowest), String ("C0"));
        expectEquals (toName (highest), String ("C5"));
        expectEquals (countInScale (Scale::chromatic), 61);
        expectEquals (countInScale (Scale::whiteKeys), 36, "5 octaves of 7 white keys, plus the top C");

        beginTest ("white keys are C D E F G A B");
        for (int n = lowest; n <= highest; ++n)
            expect (inScale (n, Scale::whiteKeys) == ! toName (n).contains ("#"), toName (n));

        beginTest ("C minor is C D Eb F G Ab Bb");
        {
            const std::set<String> minor { "C", "D", "D#", "F", "G", "G#", "A#" }; // E flat, A flat and B flat
            for (int n = lowest; n <= highest; ++n)
                expect (inScale (n, Scale::cMinor) == minor.contains (toName (n).trimCharactersAtEnd ("-0123456789")), toName (n));
            expectEquals (countInScale (Scale::cMinor), 36, "5 octaves of 7 notes, plus the top C");
            expectEquals (snap (64, Scale::cMinor), 63, "E plays E flat");
            expectEquals (snap (64, Scale::cMinor, +1), 65, "turning up from E flat gives F");
            expectEquals (snap (69, Scale::cMinor), 68, "A plays A flat");
            expectEquals (snap (71, Scale::cMinor), 70, "B plays B flat");
        }

        beginTest ("snap clamps to the range in every scale");
        for (auto s : { Scale::chromatic, Scale::whiteKeys, Scale::cMinor })
        {
            expectEquals (snap (0, s), lowest);
            expectEquals (snap (23, s), lowest);
            expectEquals (snap (127, s), highest);
            expectEquals (snap (85, s, +1), highest);
            expectEquals (snap (24, s, -1), lowest);
        }

        beginTest ("snap moves sharps to a white key in the direction asked, down by default");
        expectEquals (snap (61, Scale::whiteKeys), 60);
        expectEquals (snap (61, Scale::whiteKeys, +1), 62);
        expectEquals (snap (61, Scale::whiteKeys, -1), 60);
        expectEquals (snap (70, Scale::whiteKeys, +1), 71);
        expectEquals (snap (61, Scale::chromatic), 61);

        beginTest ("every snapped note is in range and in the scale");
        for (auto s : { Scale::chromatic, Scale::whiteKeys, Scale::cMinor })
            for (int n = -5; n < 140; ++n)
                for (const int direction : { -1, 0, 1 })
                {
                    const int r = snap (n, s, direction);
                    expect (r >= lowest && r <= highest && inScale (r, s),
                            "snap (" + String (n) + ", " + scaleName (s) + ", " + String (direction) + ") = " + String (r));
                }

        beginTest ("turning a knob up in a scale visits every note in it and never sticks");
        for (auto s : { Scale::whiteKeys, Scale::cMinor })
        {
            int n = lowest, visited = 1;
            while (n < highest)
            {
                const int next = snap (n + 1, s, +1);
                expect (next > n, scaleName (s) + ": stuck at " + toName (n));
                if (next <= n)
                    break;
                n = next;
                ++visited;
            }
            expectEquals (visited, 36, scaleName (s));
        }
    }
};

//==============================================================================
class SampleGuardTests final : public UnitTest
{
public:
    SampleGuardTests() : UnitTest ("Sample guard", "unit") {}

    void runTest() override
    {
        beginTest ("NaN and infinity become silence and are counted; other samples pass unchanged");
        SampleGuard guard;
        AudioBuffer<float> buffer (2, 8);
        for (int i = 0; i < 8; ++i)
        {
            buffer.setSample (0, i, 0.1f * (float) i);
            buffer.setSample (1, i, -0.2f);
        }
        buffer.setSample (0, 3, std::numeric_limits<float>::quiet_NaN());
        buffer.setSample (1, 5, std::numeric_limits<float>::infinity());
        buffer.setSample (1, 6, -std::numeric_limits<float>::infinity());

        auto midi = testutil::presizedMidiBuffer();
        guard.processBlock (buffer, midi);

        expectEquals ((int) guard.badSamples.load(), 3);
        expectEquals (buffer.getSample (0, 3), 0.0f);
        expectEquals (buffer.getSample (1, 5), 0.0f);
        expectEquals (buffer.getSample (1, 6), 0.0f);
        expectEquals (buffer.getSample (0, 7), 0.7f);
        expectEquals (buffer.getSample (1, 0), -0.2f);
    }
};

//==============================================================================
class TransportTests final : public UnitTest
{
public:
    TransportTests() : UnitTest ("Transport (play head)", "unit") {}

    void runTest() override
    {
        StepSequencer seq;
        Transport transport (seq);
        transport.setSampleRate (48000.0);
        seq.bpm = 120.0;

        beginTest ("stopped: position 0, not playing, but tempo and time signature are given");
        transport.advance (512);
        auto info = transport.getPosition();
        expect (info.hasValue());
        expect (! info->getIsPlaying());
        expectEquals (*info->getBpm(), 120.0);
        expectEquals (info->getTimeSignature()->numerator, 4);
        expectEquals ((int) *info->getTimeInSamples(), 0);

        beginTest ("playing: the position counts up from 0 in samples, seconds and beats");
        seq.playing = true;
        transport.advance (512);
        expect (transport.getPosition()->getIsPlaying());
        expectEquals ((int) *transport.getPosition()->getTimeInSamples(), 0, "the first block starts at 0");
        for (int i = 0; i < 100; ++i)
            transport.advance (480);
        info = transport.getPosition();
        // 512 + 99 x 480 = 48032 samples before this block
        expectEquals ((int) *info->getTimeInSamples(), 48032);
        expectWithinAbsoluteError (*info->getPpqPosition(), 48032.0 / 24000.0, 1e-9);
        expectEquals (*info->getPpqPositionOfLastBarStart(), 0.0);

        beginTest ("bar starts are every 4 beats");
        for (int i = 0; i < 500; ++i)
            transport.advance (480); // about 5 more seconds: past beat 10
        info = transport.getPosition();
        expectEquals (*info->getPpqPositionOfLastBarStart(), std::floor (*info->getPpqPosition() / 4.0) * 4.0);
        expect (*info->getPpqPositionOfLastBarStart() >= 8.0);

        beginTest ("tempo changes are passed on");
        seq.bpm = 87.0;
        transport.advance (480);
        expectEquals (*transport.getPosition()->getBpm(), 87.0);

        beginTest ("a tempo change keeps the beat count: the beats so far stay, and the new tempo counts on from there");
        {
            StepSequencer s2;
            Transport t2 (s2);
            t2.setSampleRate (48000.0);
            s2.bpm = 120.0;
            s2.playing = true;
            for (int i = 0; i <= 100; ++i)
                t2.advance (480); // 100 blocks played: 1 s, 2 beats
            expectWithinAbsoluteError (*t2.getPosition()->getPpqPosition(), 2.0, 1e-9);
            s2.bpm = 60.0;
            t2.advance (480);     // the block from 2 beats played at 120 BPM
            expectWithinAbsoluteError (*t2.getPosition()->getPpqPosition(), 2.0 + 480.0 / 24000.0, 1e-9);
            t2.advance (480);     // and the next at 60
            expectWithinAbsoluteError (*t2.getPosition()->getPpqPosition(), 2.0 + 480.0 / 24000.0 + 480.0 / 48000.0, 1e-9);

            t2.setSampleRate (96000.0); // the device restarts at another rate while playing
            t2.advance (480);           // the block before played at 48 kHz
            expectWithinAbsoluteError (*t2.getPosition()->getPpqPosition(), 2.0 + 480.0 / 24000.0 + 2 * 480.0 / 48000.0, 1e-9,
                                       "a block is counted at the sample rate it played at");
        }

        beginTest ("a tempo change during the count-in keeps the beats counted, and the rest of the bar is at the new tempo");
        {
            StepSequencer s2;
            Transport t2 (s2);
            t2.setSampleRate (48000.0);
            t2.countIn = true;
            s2.bpm = 120.0;
            s2.recording = true;
            s2.playing = true;
            for (int i = 0; i <= 100; ++i)
                t2.advance (480); // half the 4-beat bar at 120 BPM: 48000 samples
            expectWithinAbsoluteError (*t2.getPosition()->getPpqPosition(), -2.0, 1e-9);

            s2.bpm = 240.0;
            double last = -2.0;
            int64 samplesLeft = 0;
            bool backwards = false;
            for (int i = 0; i < 200 && t2.samplesBeforeStart (480) > 0; ++i)
            {
                samplesLeft += t2.samplesBeforeStart (480);
                t2.advance (480);
                const double beat = *t2.getPosition()->getPpqPosition();
                backwards = backwards || beat < last;
                last = beat;
            }
            expect (! backwards, "the beat never goes backwards during the count-in");
            expect (std::abs (samplesLeft - (480 + 23760)) <= 1,
                    "one more block at 120 BPM, then the last 1.98 beats at 240 BPM; got " + String (samplesLeft) + " samples");
            expectWithinAbsoluteError (*t2.getPosition()->getPpqPosition(), 0.0, 480.0 / 12000.0, "playing starts at about beat 0");
        }

        beginTest ("stopping and playing again starts from 0");
        seq.playing = false;
        transport.advance (480);
        seq.playing = true;
        transport.advance (480);
        expectEquals ((int) *transport.getPosition()->getTimeInSamples(), 0);
    }
};

//==============================================================================
class BeatGridTests final : public UnitTest
{
public:
    BeatGridTests() : UnitTest ("Beat grid", "unit") {}

    void runTest() override
    {
        beginTest ("beats and samples convert both ways, and a beat between samples falls on the next one");
        BeatGrid grid;
        grid.prepare (48000.0);
        grid.start();
        grid.beginBlock (120.0);
        expectEquals ((int) grid.sampleAt (1.0), 24000);
        expectWithinAbsoluteError (grid.beatsAt (24000), 1.0, 1e-12);
        grid.prepare (44100.0);
        grid.start();
        grid.beginBlock (120.0);
        expectEquals ((int) grid.sampleAt (1.0 / 24.0), 919, "a clock tick at 918.75 samples is on sample 919");
        expectEquals ((int) grid.sampleAt (1.0), 22050, "a whole beat isn't pushed late by rounding");

        beginTest ("the first grid point at or after a sample, for a point between samples and one on a sample");
        {
            BeatGrid g;
            g.prepare (48000.0);
            g.start();
            g.beginBlock (133.0); // a sixteenth is 5413.53 samples; step 75, beat 18.75, is at 406015.04
            auto point = g.firstPointAtOrAfter (406016, 0.25);
            expectEquals ((int) point.sample, 406016, "the block that opens just past the point still has it");
            expectWithinAbsoluteError (point.beats, 18.75, 1e-12);
            point = g.firstPointAtOrAfter (406017, 0.25);
            expectEquals ((int) point.sample, 411429, "one sample later, the next point (beat 19, at 411428.57)");
            expectWithinAbsoluteError (point.beats, 19.0, 1e-12);

            g.beginBlock (120.0);
            expectEquals ((int) g.firstPointAtOrAfter (0, 1.0).sample, 0, "beat 0 is at sample 0");
            expectEquals ((int) g.firstPointAtOrAfter (24000, 1.0).sample, 24000, "a point on the sample");
            expectEquals ((int) g.firstPointAtOrAfter (24001, 1.0).sample, 48000, "one sample later, the next");
        }

        beginTest ("a tempo change at a block start keeps the beats counted so far");
        {
            BeatGrid g;
            g.prepare (48000.0);
            g.start();
            g.beginBlock (120.0);
            g.endBlock (12000);   // half a beat
            g.beginBlock (60.0);  // one beat is now 48000 samples
            expectWithinAbsoluteError (g.beatsAt (12000), 0.5, 1e-12);
            expectEquals ((int) g.sampleAt (1.0), 12000 + 24000);
        }

        beginTest ("a tempo that isn't a number, or is out of range, gives exactly the clamped tempo's beats");
        for (const double bad : { std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::infinity(), -5.0, 0.0, 1000.0 })
        {
            BeatGrid g;
            g.prepare (48000.0);
            g.start();
            g.beginBlock (bad);
            const double clamped = tempo::clamp (bad);
            expect (clamped >= tempo::slowest && clamped <= tempo::fastest, "the clamp of " + String (bad) + " is a tempo: " + String (clamped));
            expectEquals ((int) g.sampleAt (1.0), (int) std::ceil (48000.0 * 60.0 / clamped - 1e-6),
                          "beat 1 for " + String (bad) + ", clamped to " + String (clamped) + " BPM");
        }
        expectEquals (tempo::clamp (std::numeric_limits<double>::quiet_NaN()), tempo::standard);
        expectEquals (tempo::clamp (std::numeric_limits<double>::infinity()), tempo::standard, "not a finite number: the standard tempo");
        expectEquals (tempo::clamp (1000.0), tempo::fastest);
        expectEquals (tempo::clamp (1.0), tempo::slowest);

        beginTest ("the next multiple of a step length is strictly after the step's start");
        expectEquals (BeatGrid::nextMultiple (0.9, 0.25), 1.0);
        expectEquals (BeatGrid::nextMultiple (1.0, 0.25), 1.25);
        expectEquals (BeatGrid::nextMultiple (0.75 - 1e-12, 0.25), 1.0, "a start a hair before a grid point counts as on it");
    }
};

//==============================================================================
class EngineOfflineTests final : public UnitTest
{
public:
    EngineOfflineTests() : UnitTest ("Engine without plugins", "unit") {}

    void runTest() override
    {
        beginTest ("with no synth nothing is wired and the output is silent, but the playhead runs");
        {
            HostEngine engine (offline (testutil::freshDir ("engine-empty")));
            expect (! engine.isChainConnected());
            engine.sequencer().playing = true;

            AudioBuffer<float> buffer (2, 512);
            std::set<int> stepsSeen;
            for (int i = 0; i < 200; ++i)
            {
                buffer.clear();
                engine.renderOffline (buffer);
                stepsSeen.insert (engine.sequencer().currentStep.load());
            }
            expectEquals ((int) stepsSeen.size(), 8);
            expectEquals (engine.meter.peakEver.load(), 0.0f);
        }

        beginTest ("the session keeps tempo, channel, scale and every step value, sharps included");
        {
            const auto dir = testutil::freshDir ("engine-session");
            {
                HostEngine engine (offline (dir));
                auto& seq = engine.sequencer();
                seq.bpm = 133.0; seq.midiChannel = 7;
                seq.scale = (int) notes::Scale::cMinor;
                engine.simpleSequence() = savedSequence();
                engine.simpleSequenceChanged();
                engine.saveSession();
            }
            {
                HostEngine engine (offline (dir));
                engine.restoreSession();
                const auto& seq = engine.sequencer();
                expectEquals (seq.bpm.load(), 133.0);
                expectEquals (seq.midiChannel.load(), 7);
                expectEquals (seq.scale.load(), (int) notes::Scale::cMinor);
                expect (engine.simpleSequence() == savedSequence(), "every step, the length, direction and step length");
            }
        }

        sessionKeepsTheClockSetting();

        beginTest ("a session's tempo and click volume are brought into range, and NaN becomes the default");
        for (const auto& [text, bpm] : { std::pair { "nan", 120.0 }, std::pair { "inf", 120.0 },
                                         std::pair { "1000", 300.0 }, std::pair { "0", 20.0 } })
        {
            const auto dir = testutil::freshDir ("engine-damaged-tempo");
            dir.getChildFile ("session.xml").replaceWithText ("<MiniHostSession bpm='" + String (text) + "' clickVolume='nan'/>");
            HostEngine engine (offline (dir));
            engine.restoreSession();
            expectEquals (engine.sequencer().bpm.load(), bpm, "bpm='" + String (text) + "'");
            expectEquals (engine.metronome().volume.load(), 0.5f, "click volume");
        }

        beginTest ("notes outside C0 to C5 in an old session are pulled into range");
        {
            const auto dir = testutil::freshDir ("engine-old-range");
            dir.getChildFile ("session.xml").replaceWithText (
                "<MiniHostSession bpm='120'><Steps><Step on='1' note='0' velocity='100'/>"
                "<Step on='1' note='127' velocity='100'/><Step on='1' note='61' velocity='100'/></Steps></MiniHostSession>");
            HostEngine engine (offline (dir));
            engine.restoreSession();
            expectEquals (engine.sequencer().scale.load(), 0, "old sessions are chromatic");
            const auto& steps = engine.simpleSequence().steps;
            expectEquals (steps[0].note, 24);
            expectEquals (steps[1].note, 84);
            expectEquals (steps[2].note, 61);
        }

        beginTest ("a session saved by MiniHost 1.0.0 opens with its tempo, gate, channel, scale and steps, and plays them");
        {
            HostEngine engine (offline (copyV1SessionWithoutPlugins ("engine-v1-session")));
            engine.restoreSession();
            expectV1Sequencer (engine);
            auto& seq = engine.sequencer();

            // One pass: a note for each step that's on, with its velocity, on the session's channel
            seq.playing = true;
            const double rate = engine.getOptions().offlineSampleRate;
            const auto onePass = (int64) (v1session::steps.size() * rate * 60.0 / v1session::bpm / 4.0);
            const auto ons = only (Event::on, render (seq, onePass, blocksOf (512, engine.transport()), rate));

            std::vector<v1session::Step> stepsOn;
            std::ranges::copy_if (v1session::steps, std::back_inserter (stepsOn),
                          [] (const v1session::Step& s) { return s.on; });
            expectEquals ((int) ons.size(), (int) stepsOn.size(), "notes in one pass");
            for (size_t i = 0; i < std::min (ons.size(), stepsOn.size()); ++i)
            {
                expectEquals (ons[i].note, stepsOn[i].played);
                expectEquals (ons[i].velocity, stepsOn[i].velocity);
                expectEquals (ons[i].channel, v1session::midiChannel);
            }
        }

        beginTest ("a session saved by MiniHost 1.0.0 sets what it doesn't have as a new session does");
        {
            HostEngine fresh (offline (testutil::freshDir ("engine-new-session")));
            HostEngine engine (offline (copyV1SessionWithoutPlugins ("engine-v1-new-settings")));
            auto& seq = engine.sequencer();

            // Everything MiniHost 1.0.0 didn't save, set to what a new session doesn't have
            seq.quantizeRecording = true;
            seq.keysEnabled = false;
            seq.keysTranspose = 12;
            engine.transport().countIn = true;
            engine.transport().beatsPerBar = 3;
            engine.metronome().enabled = true;
            engine.metronome().volume = 0.9f;
            seq.programChangeChannel = 9;
            seq.mode = (int) StepSequencer::Mode::pattern;
            seq.patternPlayer().requestedPattern = 21;
            engine.patternProject().patterns[0].trigs[0].on = true; // A01, which a new session plays
            engine.patternProject().patterns[21].trigs[5].on = true;
            engine.patternProject().chain = { 21, 3 };
            engine.patternsChanged();

            const auto asNew = settingsAddedInV2 (fresh);
            const auto changed = settingsAddedInV2 (engine);
            for (size_t i = 0; i < asNew.size(); ++i)
                expect (changed[i].second != asNew[i].second, asNew[i].first + " needs a value a new session doesn't have");

            engine.restoreSession();

            const auto restored = settingsAddedInV2 (engine);
            for (size_t i = 0; i < asNew.size(); ++i)
                expectEquals (restored[i].second, asNew[i].second, asNew[i].first);

            // Saved, it's a new session's file but for what MiniHost 1.0.0 saved, which also covers
            // anything added to sessions later
            fresh.saveSession();
            engine.saveSession();
            const auto v1File = XmlDocument::parse (v1session::file());
            const auto newFile = XmlDocument::parse (fresh.getOptions().dataDir.getChildFile ("session.xml"));
            const auto upgradedFile = XmlDocument::parse (engine.getOptions().dataDir.getChildFile ("session.xml"));
            expect (v1File != nullptr && newFile != nullptr && upgradedFile != nullptr, "sessions readable");
            if (v1File != nullptr && newFile != nullptr && upgradedFile != nullptr)
            {
                for (int i = 0; i < newFile->getNumAttributes(); ++i)
                    if (const auto& attribute = newFile->getAttributeName (i); ! v1File->hasAttribute (attribute))
                        expectEquals (upgradedFile->getStringAttribute (attribute), newFile->getAttributeValue (i), "saved " + attribute);
                for (auto* element : newFile->getChildIterator())
                {
                    // The 1.0.0 <Steps> are saved as <SimpleSequence>, which expectV1Sequencer() checks
                    if (v1File->getChildByName (element->getTagName()) != nullptr || element->hasTagName ("SimpleSequence"))
                        continue;
                    const auto* saved = upgradedFile->getChildByName (element->getTagName());
                    expect (saved != nullptr && saved->isEquivalentTo (element, false), "saved <" + element->getTagName() + ">");
                }
            }

            // The audio thread has the empty patterns too
            seq.mode = (int) StepSequencer::Mode::pattern;
            seq.playing = true;
            const double rate = engine.getOptions().offlineSampleRate;
            const auto onePattern = (int64) std::ceil (pattern::Pattern().length * rate * 60.0 / v1session::bpm / 4.0);
            const auto events = render (seq, onePattern, blocksOf (512, engine.transport()), rate);
            expect (! only (Event::clock, events).empty(), "the sequencer runs");
            expect (only (Event::on, events).empty(), "the Pattern sequencer plays nothing");
        }

        beginTest ("a session saved by MiniHost 1.0.0 is saved again in the v2 format, which opens the same");
        {
            const auto dir = copyV1SessionWithoutPlugins ("engine-v1-saved-again");
            const auto file = dir.getChildFile ("session.xml");
            {
                HostEngine engine (offline (dir));
                engine.restoreSession();
                engine.saveSession();
            }
            const auto upgraded = file.loadFileAsString();
            expect (upgraded.contains ("<Patterns") && upgraded.contains ("mode=\"simple\""), "saved in the v2 format");

            HostEngine reopened (offline (dir));
            reopened.restoreSession();
            expectV1Sequencer (reopened);
            reopened.saveSession();
            expectEquals (file.loadFileAsString(), upgraded, "the same after opening and saving it again");
        }

        beginTest ("a damaged session file is ignored");
        {
            const auto dir = testutil::freshDir ("engine-damaged");
            dir.getChildFile ("session.xml").replaceWithText (
                "<MiniHostSession bpm='abc'><Slot index='99'/><Slot index='0'><PLUGIN/></Slot><Steps><Step/>");
            HostEngine engine (offline (dir));
            engine.restoreSession();
            testutil::pumpFor (200);
            for (int slot = 0; slot < HostEngine::numSlots; ++slot)
                expect (engine.isSlotEmpty (slot), "slot " + String (slot + 1) + " is empty");
            expectEquals (engine.sequencer().bpm.load(), tempo::standard, "a tempo that isn't a number leaves the default");
            expect (engine.simpleSequence() == simple::Sequence::starter() || engine.simpleSequence() == simple::Sequence(),
                    "the steps are still a valid sequence");
        }

        beginTest ("a plugin that can't be loaded leaves the slot empty and says why");
        {
            HostEngine engine (offline (testutil::freshDir ("engine-missing")));
            PluginDescription missing;
            missing.name = "DoesNotExist";
            missing.pluginFormatName = "VST3";
            missing.fileOrIdentifier = "/nonexistent/DoesNotExist.vst3";
            engine.loadPlugin (0, missing);

            expect (testutil::pumpUntil ([&] { return ! engine.isAnySlotLoading(); }, 5000));
            expect (engine.isSlotEmpty (0));
            expect (engine.getSlotProblem (0).contains ("DoesNotExist"), engine.getSlotProblem (0));
            expect (engine.getLastError().isNotEmpty());
        }

        beginTest ("nodes in the engine's graph see the tempo, the beat position and the play state");
        {
            HostEngine engine (offline (testutil::freshDir ("engine-playhead")));
            auto& seq = engine.sequencer();
            seq.bpm = 133.0;
            AudioBuffer<float> buffer (2, 512);

            engine.renderOffline (buffer);
            expectEquals (seq.playHeadBpm.load(), 133.0, "tempo while stopped");
            expect (! seq.playHeadPlaying.load());

            seq.playing = true;
            for (int i = 0; i < 95; ++i) // just under a second at 48 kHz
                engine.renderOffline (buffer);
            expect (seq.playHeadPlaying.load(), "playing");
            expectWithinAbsoluteError (seq.playHeadBeats.load(), 94.0 * 512.0 / 48000.0 * 133.0 / 60.0, 1e-6);
        }

        beginTest ("the engine can be created and destroyed repeatedly");
        for (int i = 0; i < 5; ++i)
        {
            HostEngine engine (offline (testutil::freshDir ("engine-repeat")));
            AudioBuffer<float> buffer (2, 256);
            engine.sequencer().playing = true;
            engine.renderOffline (buffer);
            expectEquals ((int) engine.sequencer().blocksProcessed.load(), 1, "engine " + String (i + 1) + " rendered its block");
            expect (engine.sequencer().notesSent.load() > 0, "engine " + String (i + 1) + " played its first step");
        }
    }

private:
    // Its own function, with the engines on the heap: runTest holds a dozen HostEngine locals already,
    // and under AddressSanitizer each one keeps its own stack slot, so four more overran the 8 MB stack
    void sessionKeepsTheClockSetting()
    {
        beginTest ("the session keeps whether MIDI clock is sent, and a session from before the switch sends it");
        const auto dir = testutil::freshDir ("engine-session-clock");
        {
            auto engine = std::make_unique<HostEngine> (offline (dir));
            expect (engine->sequencer().sendMidiClock.load(), "clock is on in a new session");
            engine->sequencer().sendMidiClock = false;
            engine->saveSession();
        }
        {
            auto engine = std::make_unique<HostEngine> (offline (dir));
            engine->restoreSession();
            expect (! engine->sequencer().sendMidiClock.load(), "Clock off survives a restart");
            engine->sequencer().sendMidiClock = true;
            engine->saveSession();
        }
        {
            auto engine = std::make_unique<HostEngine> (offline (dir));
            engine->sequencer().sendMidiClock = false; // restoring must turn it back on, not leave it
            engine->restoreSession();
            expect (engine->sequencer().sendMidiClock.load(), "Clock on survives a restart");
        }
        {
            const auto oldDir = testutil::freshDir ("engine-session-no-clock");
            oldDir.getChildFile ("session.xml").replaceWithText ("<MiniHostSession bpm='120'/>");
            auto engine = std::make_unique<HostEngine> (offline (oldDir));
            engine->sequencer().sendMidiClock = false;
            engine->restoreSession();
            expect (engine->sequencer().sendMidiClock.load(), "a session with no clock setting sends clock, as before");
        }
    }

    // Tests/fixtures/session-v1.0.0.xml in a new data folder, without its plugins, which the
    // integration tests cover
    // Every field away from a new sequence's: sharps, rests, skips, slides, gate lengths, an odd length.
    // The notes stay within C0 to C5, and the gate lengths are exact in binary, so they read back the same.
    static simple::Sequence savedSequence()
    {
        simple::Sequence s;
        s.length = 11;
        s.direction = simple::Direction::pingPong;
        s.resolution = simple::Resolution::eighth;
        for (int i = 0; i < simple::maxSteps; ++i)
        {
            auto& step = s.steps[(size_t) i];
            step.note = 40 + i * 2;
            step.velocity = 10 + i * 7;
            step.gateLength = (i + 1) / 16.0;
            step.on = i % 3 != 0;
            step.active = i != 4;
            step.slide = i % 5 == 2;
        }
        return s;
    }

    File copyV1SessionWithoutPlugins (const String& folderName)
    {
        const auto dir = testutil::freshDir (folderName);
        const auto session = XmlDocument::parse (v1session::file());
        expect (session != nullptr, "fixture readable: " + v1session::file().getFullPathName());
        if (session != nullptr)
        {
            session->deleteAllChildElementsWithTagName ("Slot");
            expect (session->writeTo (dir.getChildFile ("session.xml")), "fixture copied to " + dir.getFullPathName());
        }
        return dir;
    }

    // A 1.0.0 session opens as eight steps, each held for the old global gate, with no slides or skips
    void expectV1Sequencer (HostEngine& engine)
    {
        const auto& seq = engine.sequencer();
        const auto& simple = engine.simpleSequence();
        expectEquals (seq.bpm.load(), v1session::bpm, "tempo");
        expectEquals (seq.midiChannel.load(), v1session::midiChannel, "channel");
        expectEquals (seq.scale.load(), (int) v1session::scale, "scale");
        expectEquals (simple.length, 8, "length");
        expect (simple.direction == simple::Direction::forward, "direction");
        expect (simple.resolution == simple::Resolution::sixteenth, "step length");
        for (size_t i = 0; i < v1session::steps.size(); ++i)
        {
            const auto& want = v1session::steps[i];
            const auto& got = simple.steps[i];
            const auto step = "step " + String ((int) i + 1) + " ";
            expect (got.on == want.on, step + "gate");
            expectEquals (got.note, want.note, step + "note");
            expectEquals (got.velocity, want.velocity, step + "velocity");
            expectWithinAbsoluteError (got.gateLength, v1session::gate, 1e-9, step + "gate length");
            expect (got.active && ! got.slide, step + "active, no slide");
            expectEquals (simple.playedNote ((int) i, v1session::scale), want.played, step + "played note");
        }
    }
};

//==============================================================================
// Keeps the README honest about the things a test can check
class ReadmeTests final : public UnitTest
{
public:
    ReadmeTests() : UnitTest ("README matches the code", "unit") {}

    void runTest() override
    {
        const File root { MINIHOST_SOURCE_DIR };
        const auto readme = root.getChildFile ("README.md").loadFileAsString();

        beginTest ("every source file and document is in the README");
        expect (readme.isNotEmpty(), "README.md found");
        for (auto& file : root.getChildFile ("Source").findChildFiles (File::findFiles, false, "*.h;*.cpp"))
            expect (readme.contains ("Source/" + file.getFileNameWithoutExtension() + "."), file.getFileName() + " isn't in the README");
        for (auto& file : root.getChildFile ("docs").findChildFiles (File::findFiles, false))
            expect (readme.contains ("docs/" + file.getFileName()), file.getFileName() + " isn't in the README");

        beginTest ("every command-line option the app reads is documented");
        {
            const auto main = root.getChildFile ("Source/Main.cpp").loadFileAsString();
            StringArray options;
            for (int at = main.indexOf ("\"--"); at >= 0; at = main.indexOf (at + 1, "\"--"))
                options.addIfNotAlreadyThere (main.substring (at + 1, main.indexOf (at + 1, "\"")));

            options.removeString ("--scan-one"); // helper processes, not for people
            options.removeString ("--validate");
            expect (options.size() >= 3, "options found in Main.cpp: " + options.joinIntoString (" "));
            for (const auto& option : options)
                expect (readme.contains ("`" + option), option + " isn't documented in the README");
        }

        beginTest ("the README gives the note ranges the code uses");
        for (auto range : { notes::simpleRange, notes::patternRange })
        {
            const auto text = notes::toName (range.lowest) + " to " + notes::toName (range.highest);
            expect (readme.contains (text), "the README doesn't mention " + text);
        }
    }
};

namespace
{
    ReadmeTests readmeTests;
    StepSequencerTests stepSequencerTests;
    NotesTests notesTests;
    SampleGuardTests sampleGuardTests;
    TransportTests transportTests;
    BeatGridTests beatGridTests;
    EngineOfflineTests engineOfflineTests;
}
