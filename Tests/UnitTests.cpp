// Unit tests: fast, no plugins, no audio device.
#include <algorithm>

#include "TestHelpers.h"
#include "StepSequencer.h"
#include "SampleGuard.h"
#include "HostEngine.h"
#include "Transport.h"
#include "V1Session.h"

using namespace juce;

namespace
{
    struct Event
    {
        int64 position;
        enum class Kind { on, off, allOff, clock, start, stop, other };
        using enum Kind;
        Kind kind;
        int note, velocity, channel;

        bool operator== (const Event&) const = default;
    };

    String describe (const Event& e)
    {
        static const char* const kinds[] = { "on", "off", "allOff", "clock", "start", "stop", "other" };
        return String (e.position) + ":" + kinds[(size_t) e.kind] + "(" + String (e.note) + "," + String (e.velocity)
             + ",ch" + String (e.channel) + ")";
    }

    // Runs the sequencer for totalSamples in blocks of nextBlockSize() samples and
    // returns every MIDI event it produced, with its position from the start.
    std::vector<Event> render (StepSequencer& seq, int64 totalSamples, const std::function<int()>& nextBlockSize,
                               double sampleRate = 48000.0, bool* producedAudio = nullptr)
    {
        seq.prepareToPlay (sampleRate, 4096);
        std::vector<Event> events;
        AudioBuffer<float> buffer;

        for (int64 position = 0; position < totalSamples;)
        {
            const int n = (int) jmin ((int64) nextBlockSize(), totalSamples - position);
            buffer.setSize (2, n, false, false, true);
            buffer.clear();
            buffer.setSample (0, 0, 1.0f); // input the sequencer must throw away
            MidiBuffer midi;

            seq.processBlock (buffer, midi);

            if (producedAudio != nullptr && buffer.getMagnitude (0, n) > 0.0f)
                *producedAudio = true;

            for (const auto meta : midi)
            {
                const auto m = meta.getMessage();
                Event e { .position = position + meta.samplePosition, .kind = Event::other, .note = m.getNoteNumber(), .velocity = m.getVelocity(), .channel = m.getChannel() };
                if (m.isNoteOn())             e.kind = Event::on;
                else if (m.isNoteOff())       { e.kind = Event::off; e.velocity = 0; }
                else if (m.isAllNotesOff())   { e.kind = Event::allOff; e.note = 0; e.velocity = 0; }
                else if (m.isMidiClock())     { e.kind = Event::clock; e.note = e.velocity = e.channel = 0; }
                else if (m.isMidiStart())     { e.kind = Event::start; e.note = e.velocity = e.channel = 0; }
                else if (m.isMidiStop())      { e.kind = Event::stop; e.note = e.velocity = e.channel = 0; }
                events.push_back (e);
            }

            position += n;
        }

        return events;
    }

    std::function<int()> blocksOf (int n) { return [n] { return n; }; }

    // Steps 1, 3, 5 and 7 on, each with its own note and velocity
    void setTestPattern (StepSequencer& seq)
    {
        for (int i = 0; i < StepSequencer::numSteps; ++i)
        {
            seq.steps[(size_t) i].on = (i % 2 == 0);
            seq.steps[(size_t) i].note = 60 + i;
            seq.steps[(size_t) i].velocity = 100 - i * 5;
        }
        seq.bpm = 120.0;
        seq.gate = 0.5;
        seq.midiChannel = 1;
        seq.scale = 0;
    }

    std::vector<Event> only (Event::Kind kind, const std::vector<Event>& events)
    {
        std::vector<Event> result;
        for (const auto& e : events)
            if (e.kind == kind)
                result.push_back (e);
        return result;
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
            StepSequencer seq; setTestPattern (seq); seq.gate = gate; seq.playing = true;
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
        StepSequencer seq; setTestPattern (seq);
        for (auto& step : seq.steps) step.on = true;
        seq.gate = 1.0; seq.playing = true;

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
        StepSequencer seq; setTestPattern (seq);
        for (auto& step : seq.steps) step.on = true;
        seq.gate = 1.0; seq.playing = true;
        const auto events = render (seq, 13000, blocksOf (6000));

        bool offThenOn = false;
        for (size_t i = 0; i + 1 < events.size(); ++i)
            offThenOn |= events[i].position == 6000 && events[i].kind == Event::off
                      && events[i + 1].position == 6000 && events[i + 1].kind == Event::on;
        expect (offThenOn);
    }

    void stopEndsNotes()
    {
        beginTest ("stopping ends the held note, sends all-notes-off and clears the playhead");
        StepSequencer seq; setTestPattern (seq); seq.gate = 1.0; seq.playing = true;
        render (seq, 1000, blocksOf (500)); // stop while step 1's note is held
        expectEquals (seq.currentStep.load(), 0);

        seq.playing = false;
        const auto events = render (seq, 512, blocksOf (512));
        expect (! only (Event::off, events).empty(), "note-off");
        expect (! only (Event::allOff, events).empty(), "all-notes-off");
        expectEquals (seq.currentStep.load(), -1);
        expect (render (seq, 48000, blocksOf (512)).empty(), "silent while stopped");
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
        expect (! ons.empty() && ons[0].position == 0 && ons[0].note == 60);
        expectEquals (seq.currentStep.load(), 0);
    }

    void tempoSetsStepLength()
    {
        beginTest ("tempo sets the step length");
        for (const double bpm : { 60.0, 90.0, 174.0 })
        {
            StepSequencer seq; setTestPattern (seq);
            for (auto& step : seq.steps) step.on = true;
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
        expect (ons.size() >= 2 && ons[1].position == (int64) std::ceil (2 * 44100.0 * 60.0 / 120.0 / 4.0));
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
        StepSequencer seq; setTestPattern (seq);
        for (auto& step : seq.steps) step.on = false;
        seq.playing = true;
        expect (only (Event::on, render (seq, 30000, blocksOf (512))).empty());
        expectEquals (seq.currentStep.load(), 4);
    }

    void notesStayInRange()
    {
        beginTest ("only C0 to C5 is played, whatever is stored");
        StepSequencer seq; setTestPattern (seq);
        seq.steps[0].note = 5;  seq.steps[2].note = 120;
        seq.steps[4].note = 23; seq.steps[6].note = 85;
        seq.playing = true;

        const auto ons = only (Event::on, render (seq, 48000, blocksOf (512)));
        expectEquals ((int) ons.size(), 4);
        const int expected[] = { 24, 84, 24, 84 };
        for (size_t i = 0; i < jmin ((size_t) 4, ons.size()); ++i)
            expectEquals (ons[i].note, expected[i]);
    }

    void whiteKeyModeSnapsSharps()
    {
        beginTest ("white-key mode plays sharps as the white key below and leaves the stored notes alone");
        StepSequencer seq; setTestPattern (seq);
        for (auto& step : seq.steps) step.on = true;
        seq.scale = (int) notes::Scale::whiteKeys;
        seq.playing = true;

        const auto ons = only (Event::on, render (seq, 48000, blocksOf (512)));
        expectEquals ((int) ons.size(), 8);
        const int expected[] = { 60, 60, 62, 62, 64, 65, 65, 67 }; // C3 to G3; C#3, D#3 and F#3 go down
        for (size_t i = 0; i < jmin ((size_t) 8, ons.size()); ++i)
            expectEquals (ons[i].note, expected[i]);

        for (int i = 0; i < 8; ++i)
            expectEquals (seq.steps[(size_t) i].note.load(), 60 + i, "stored note unchanged");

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
        expect (only (Event::clock, events).empty() && only (Event::start, events).empty());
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

        beginTest ("snap clamps to the range in both scales");
        for (auto s : { Scale::chromatic, Scale::whiteKeys })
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
        for (auto s : { Scale::chromatic, Scale::whiteKeys })
            for (int n = -5; n < 140; ++n)
                for (const int direction : { -1, 0, 1 })
                {
                    const int r = snap (n, s, direction);
                    expect (r >= lowest && r <= highest && inScale (r, s),
                            "snap (" + String (n) + ", " + scaleName (s) + ", " + String (direction) + ") = " + String (r));
                }

        beginTest ("turning a white-key knob up visits every white key and never sticks");
        {
            int n = lowest, visited = 1;
            while (n < highest)
            {
                const int next = snap (n + 1, Scale::whiteKeys, +1);
                expect (next > n, "stuck at " + toName (n));
                if (next <= n)
                    break;
                n = next;
                ++visited;
            }
            expectEquals (visited, 36);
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

        MidiBuffer midi;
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

        beginTest ("stopping and playing again starts from 0");
        seq.playing = false;
        transport.advance (480);
        seq.playing = true;
        transport.advance (480);
        expectEquals ((int) *transport.getPosition()->getTimeInSamples(), 0);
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

        beginTest ("the session keeps tempo, gate, channel, scale and the entered notes, sharps included");
        {
            const auto dir = testutil::freshDir ("engine-session");
            {
                HostEngine engine (offline (dir));
                auto& seq = engine.sequencer();
                seq.bpm = 133.0; seq.gate = 0.3; seq.midiChannel = 7;
                seq.scale = (int) notes::Scale::whiteKeys;
                for (int i = 0; i < 8; ++i)
                {
                    seq.steps[(size_t) i].on = (i == 1 || i == 6);
                    seq.steps[(size_t) i].note = 40 + i * 3; // includes sharps
                    seq.steps[(size_t) i].velocity = 10 + i * 9;
                }
                engine.saveSession();
            }
            {
                HostEngine engine (offline (dir));
                engine.restoreSession();
                const auto& seq = engine.sequencer();
                expectEquals (seq.bpm.load(), 133.0);
                expectWithinAbsoluteError (seq.gate.load(), 0.3, 1e-9);
                expectEquals (seq.midiChannel.load(), 7);
                expectEquals (seq.scale.load(), (int) notes::Scale::whiteKeys);
                for (int i = 0; i < 8; ++i)
                {
                    expect (seq.steps[(size_t) i].on.load() == (i == 1 || i == 6), "step " + String (i + 1) + " on/off");
                    expectEquals (seq.steps[(size_t) i].note.load(), 40 + i * 3);
                    expectEquals (seq.steps[(size_t) i].velocity.load(), 10 + i * 9);
                }
            }
        }

        beginTest ("notes outside C0 to C5 in an old session are pulled into range");
        {
            const auto dir = testutil::freshDir ("engine-old-range");
            dir.getChildFile ("session.xml").replaceWithText (
                "<MiniHostSession bpm='120'><Steps><Step on='1' note='0' velocity='100'/>"
                "<Step on='1' note='127' velocity='100'/><Step on='1' note='61' velocity='100'/></Steps></MiniHostSession>");
            HostEngine engine (offline (dir));
            engine.restoreSession();
            const auto& seq = engine.sequencer();
            expectEquals (seq.scale.load(), 0, "old sessions are chromatic");
            expectEquals (seq.steps[0].note.load(), 24);
            expectEquals (seq.steps[1].note.load(), 84);
            expectEquals (seq.steps[2].note.load(), 61);
        }

        beginTest ("a session saved by MiniHost 1.0.0 opens with its tempo, gate, channel, scale and steps, and plays them");
        {
            HostEngine engine (offline (copyV1SessionWithoutPlugins ("engine-v1-session")));
            engine.restoreSession();
            auto& seq = engine.sequencer();
            expectV1Sequencer (seq);

            // One pass: a note for each step that's on, with its velocity, on the session's channel
            seq.playing = true;
            const double rate = engine.getOptions().offlineSampleRate;
            const auto onePass = (int64) (v1session::steps.size() * rate * 60.0 / v1session::bpm / 4.0);
            const auto ons = only (Event::on, render (seq, onePass, blocksOf (512), rate));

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
                    if (v1File->getChildByName (element->getTagName()) != nullptr)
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
            expect (only (Event::on, render (seq, onePattern, blocksOf (512), rate)).empty(), "the Pattern sequencer plays nothing");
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
            expectV1Sequencer (reopened.sequencer());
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
            expect (engine.isSlotEmpty (0));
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
        }
        expect (true);
    }

private:
    // Tests/fixtures/session-v1.0.0.xml in a new data folder, without its plugins, which the
    // integration tests cover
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

    void expectV1Sequencer (const StepSequencer& seq)
    {
        expectEquals (seq.bpm.load(), v1session::bpm, "tempo");
        expectWithinAbsoluteError (seq.gate.load(), v1session::gate, 1e-9, "gate");
        expectEquals (seq.midiChannel.load(), v1session::midiChannel, "channel");
        expectEquals (seq.scale.load(), (int) v1session::scale, "scale");
        for (size_t i = 0; i < v1session::steps.size(); ++i)
        {
            const auto& want = v1session::steps[i];
            const auto step = "step " + String ((int) i + 1) + " ";
            expect (seq.steps[i].on.load() == want.on, step + "on/off");
            expectEquals (seq.steps[i].note.load(), want.note, step + "note");
            expectEquals (seq.steps[i].velocity.load(), want.velocity, step + "velocity");
            expectEquals (seq.playedNote ((int) i), want.played, step + "played note");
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
    EngineOfflineTests engineOfflineTests;
}
