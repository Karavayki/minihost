// Unit tests for the Simple sequencer: the step order in each direction, the sequence's
// session format, and how SimplePlayer plays rests, skips, gate lengths, slides, step
// lengths and jumps, to the sample.
#include "TestHelpers.h"
#include "HostEngine.h"
#include "SequencerCapture.h"
#include "SimpleSequence.h"
#include "StepSequencer.h"
#include "SimplePlayer.h"
#include <algorithm>
#include <map>
#include <set>

using namespace juce;
using namespace capture;

namespace
{
    constexpr int sixteenth = 6000; // samples in a sixteenth note at 120 BPM and 48 kHz

    // `length` steps, all on, playing 60, 61, 62 and so on, each held for half a step
    simple::Sequence steps (int length)
    {
        simple::Sequence s;
        s.length = length;
        for (int i = 0; i < simple::maxSteps; ++i)
            s.steps[(size_t) i].note = 60 + i;
        return s;
    }

    // The next `count` steps from the start, with Random given numbers from `random`
    std::vector<int> order (const simple::Sequence& s, int count, const std::function<float()>& random = [] { return 0.0f; })
    {
        std::vector<int> result;
        simple::Playhead playhead;
        for (int i = 0; i < count; ++i)
        {
            playhead = simple::next (s, playhead, random());
            result.push_back (playhead.step);
        }
        return result;
    }

    String toString (const std::vector<int>& values)
    {
        StringArray text;
        for (const int v : values)
            text.add (String (v + 1)); // step numbers as the screen shows them; 0 means none
        return text.joinIntoString (" ");
    }

    void play (StepSequencer& seq, const simple::Sequence& s)
    {
        seq.simplePlayer().setSequence (s);
        seq.bpm = 120.0;
        seq.midiChannel = 1;
        seq.scale = (int) notes::Scale::chromatic;
        seq.playing = true;
    }

    Event on (int64 at, int note, int velocity = 100)  { return { .position = at, .kind = Event::on, .note = note, .velocity = velocity, .channel = 1 }; }
    Event off (int64 at, int note)                     { return { .position = at, .kind = Event::off, .note = note, .velocity = 0, .channel = 1 }; }

    // The note-ons and note-offs, in order, as text that shows where two lists part
    String notesIn (const std::vector<Event>& events)
    {
        StringArray text;
        for (const auto& e : events)
            if (e.kind == Event::on || e.kind == Event::off)
                text.add (describe (e));
        return text.joinIntoString (" ");
    }
}

//==============================================================================
class SimpleStepOrderTests final : public UnitTest
{
public:
    SimpleStepOrderTests() : UnitTest ("Simple sequencer data: step order, Reset, the starter sequence and sessions", "unit") {}

    void runTest() override
    {
        using enum simple::Direction;

        beginTest ("each direction's order over several passes, with odd and even lengths");
        expectOrder (steps (5), forward,   "1 2 3 4 5 1 2 3 4 5 1 2");
        expectOrder (steps (5), reverse,   "5 4 3 2 1 5 4 3 2 1 5 4");
        expectOrder (steps (5), pingPong,  "1 2 3 4 5 4 3 2 1 2 3 4 5 4");
        expectOrder (steps (2), pingPong,  "1 2 1 2 1");
        expectOrder (steps (1), pingPong,  "1 1 1");
        expectOrder (steps (16), alternate, "1 9 2 10 3 11 4 12 5 13 6 14 7 15 8 16 1 9");
        expectOrder (steps (5), alternate, "1 4 2 5 3 1 4 2 5 3"); // the first half has the middle step

        beginTest ("inactive steps are left out in every direction");
        auto skips = steps (6);
        skips.steps[1].active = false;
        skips.steps[4].active = false;
        expectOrder (skips, forward,   "1 3 4 6 1 3");
        expectOrder (skips, reverse,   "6 4 3 1 6 4");
        expectOrder (skips, pingPong,  "1 3 4 6 4 3 1 3");
        expectOrder (skips, alternate, "1 4 3 6 1 4");

        beginTest ("Ping-pong turns at the last active step at each end, and plays it once");
        auto ends = steps (5);
        ends.steps[0].active = false;
        ends.steps[4].active = false;
        expectOrder (ends, pingPong, "2 3 4 3 2 3 4");

        beginTest ("one active step plays every time; none plays nothing");
        auto single = steps (4);
        for (auto& step : single.steps)
            step.active = false;
        single.steps[2].active = true;
        for (int d = 0; d < simple::numDirections; ++d)
            expectOrder (single, static_cast<simple::Direction> (d), "3 3 3");
        single.steps[2].active = false;
        for (int d = 0; d < simple::numDirections; ++d)
            expectOrder (single, static_cast<simple::Direction> (d), "0 0 0");

        beginTest ("a playhead past a shortened length starts again from step 1");
        auto shortened = steps (4);
        expectEquals (simple::next (shortened, { .step = 10 }, 0.0f).step, 0, "Forward");
        shortened.direction = pingPong;
        expect (simple::next (shortened, { .step = 10, .backwards = true }, 0.0f) == simple::Playhead { .step = 0 }, "Ping-pong");

        beginTest ("Random plays every active step within the length, and nothing else");
        auto randomOrder = steps (8);
        randomOrder.direction = random;
        randomOrder.steps[3].active = false;
        Random numbers (42);
        const auto played = order (randomOrder, 400, [&numbers] { return numbers.nextFloat(); });
        const std::set<int> seen (played.begin(), played.end());
        expect (seen == std::set<int> { 0, 1, 2, 4, 5, 6, 7 }, "steps played: " + toString ({ seen.begin(), seen.end() }));
        for (const float edge : { 0.0f, 0.99999f })
        {
            const int step = simple::next (randomOrder, {}, edge).step;
            expect (isPositiveAndBelow (step, 8) && step != 3, "random " + String (edge) + " gives step " + String (step + 1));
        }

        beginTest ("step lengths in beats");
        expectEquals (simple::stepsPerBeat (simple::Resolution::quarter), 1);
        expectEquals (simple::stepsPerBeat (simple::Resolution::eighth), 2);
        expectEquals (simple::stepsPerBeat (simple::Resolution::sixteenth), 4);

        beginTest ("Reset turns every step on, removes the skips and the slides, and keeps the rest");
        auto edited = steps (16);
        for (auto& step : edited.steps)
        {
            step.on = false;
            step.active = false;
            step.slide = true;
            step.velocity = 7;
            step.gateLength = 0.2;
        }
        auto expected = edited;
        for (auto& step : expected.steps)
        {
            step.on = true;
            step.active = true;
            step.slide = false;
        }
        edited.reset();
        expect (edited == expected, "every step on, none skipped, no slides; notes, velocities and gate lengths kept");

        beginTest ("the starter sequence is eight steps, of which 1, 3, 5, 7 and 8 play");
        const auto starter = simple::Sequence::starter();
        expectEquals (starter.length, simple::stepsPerRow);
        std::vector<int> playing;
        for (int i = 0; i < starter.length; ++i)
            if (starter.steps[(size_t) i].on)
                playing.push_back (i);
        expectEquals (toString (playing), String ("1 3 5 7 8"));
        expect (std::ranges::all_of (starter.steps, [] (const simple::Step& step) { return step.active && ! step.slide; }),
                "no skips or slides");

        sessions();
    }

private:
    void expectOrder (simple::Sequence s, simple::Direction d, const String& expected)
    {
        s.direction = d;
        expectEquals (toString (order (s, StringArray::fromTokens (expected, false).size())), expected,
                      simple::directionName (d) + ", length " + String (s.length));
    }

    void sessions()
    {
        beginTest ("a sequence reads back from a session as it was saved");
        auto saved = steps (13);
        saved.direction = simple::Direction::alternate;
        saved.resolution = simple::Resolution::quarter;
        saved.steps[2] = { .note = 49, .velocity = 3, .gateLength = 0.75, .on = false, .active = false, .slide = true };
        XmlElement session ("MiniHostSession");
        session.addChildElement (saved.toXml().release());
        expect (simple::readSession (session) == saved);

        beginTest ("values out of range in a session are brought into range");
        const auto damaged = parseXML ("<MiniHostSession><SimpleSequence length='40' direction='sideways' resolution='1/3'>"
                                       "<Step note='0' velocity='0' gateLength='3'/><Step note='127' velocity='500' gateLength='0'/>"
                                       "</SimpleSequence></MiniHostSession>");
        const auto repaired = simple::readSession (*damaged);
        expect (repaired.has_value(), "read");
        if (repaired)
        {
            expectEquals (repaired->length, simple::maxSteps);
            expect (repaired->direction == simple::Direction::forward, "unknown direction: Forward");
            expect (repaired->resolution == simple::Resolution::sixteenth, "unknown step length: 1/16");
            expect (repaired->steps[0] == simple::Step { .note = 24, .velocity = 1, .gateLength = simple::longestGate }, "step 1");
            expect (repaired->steps[1] == simple::Step { .note = 84, .velocity = 127, .gateLength = simple::shortestGate }, "step 2");
        }

        beginTest ("a session with more than 16 steps keeps the first 16");
        String many = "<MiniHostSession><SimpleSequence length='16'>";
        for (int i = 0; i < 20; ++i)
            many << "<Step note='" << (40 + i) << "'/>";
        const auto tooMany = simple::readSession (*parseXML (many + "</SimpleSequence></MiniHostSession>"));
        expect (tooMany.has_value(), "read");
        if (tooMany)
        {
            expectEquals (tooMany->length, simple::maxSteps);
            expectEquals (tooMany->steps[0].note, 40, "step 1");
            expectEquals (tooMany->steps[15].note, 55, "step 16 is the 16th in the file");
        }

        beginTest ("a gate length that isn't a number becomes the default");
        const auto notANumber = parseXML ("<MiniHostSession gate='nan'><SimpleSequence><Step gateLength='nan'/></SimpleSequence>"
                                          "</MiniHostSession>");
        const auto olderNotANumber = parseXML ("<MiniHostSession gate='inf'><Steps><Step on='1'/></Steps></MiniHostSession>");
        for (const auto& [xml, format] : { std::pair { notANumber.get(), "new format" }, std::pair { olderNotANumber.get(), "older format" } })
        {
            const auto read = simple::readSession (*xml);
            expect (read.has_value(), String (format) + ": read");
            if (read)
                expectEquals (read->steps[0].gateLength, simple::Step {}.gateLength, format);
        }

        beginTest ("an older session's eight steps open with its one gate length, and its off steps as rests");
        const auto older = parseXML ("<MiniHostSession gate='0.3'><Steps><Step on='1' note='61' velocity='45'/>"
                                     "<Step on='0' note='50' velocity='80'/></Steps></MiniHostSession>");
        const auto upgraded = simple::readSession (*older);
        expect (upgraded.has_value(), "read");
        if (upgraded)
        {
            expectEquals (upgraded->length, simple::stepsPerRow);
            expect (upgraded->steps[0] == simple::Step { .note = 61, .velocity = 45, .gateLength = 0.3 }, "step 1");
            expect (upgraded->steps[1] == simple::Step { .note = 50, .velocity = 80, .gateLength = 0.3, .on = false }, "step 2, a rest");
            expect (std::ranges::all_of (upgraded->steps, [] (const simple::Step& s) { return s.active && ! s.slide; }),
                    "no skips or slides");
        }

        beginTest ("a session without the Simple sequencer gives nothing");
        expect (! simple::readSession (XmlElement ("MiniHostSession")).has_value());
    }
};

//==============================================================================
class SimplePlayerTests final : public UnitTest
{
public:
    SimplePlayerTests() : UnitTest ("Simple sequencer playback", "unit") {}

    // At 120 BPM and 48 kHz a sixteenth-note step is 6000 samples
    void runTest() override
    {
        restsKeepTheirTime();
        skippedStepsTakeNoTime();
        gateLengthPerStep();
        slides();
        stepLengths();
        stepLengthChangeStaysOnTheBeat();
        stepLengthChangeEdgeCases();
        constantTempoNeverSkipsAStep();
        stepsAreExactAtEveryTempoRateAndBlockSize();
        velocityAndGateAreKeptInRange();
        tempoIsKeptInRange();
        jumps();
        noStuckNotes();
        clockAndPlayheadIgnoreTheStepOrder();
    }

private:
    void expectNotes (const simple::Sequence& s, int64 samples, const std::vector<Event>& expected, const String& what)
    {
        StepSequencer seq;
        play (seq, s);
        expectEquals (notesIn (render (seq, samples, blocksOf (512))), notesIn (expected), what);
    }

    void restsKeepTheirTime()
    {
        beginTest ("a rest keeps its time and plays nothing");
        auto s = steps (4);
        s.steps[1].on = false;
        expectNotes (s, 4 * sixteenth,
                     { on (0, 60), off (3000, 60), on (12000, 62), off (15000, 62), on (18000, 63), off (21000, 63) }, "step 2 rests");
    }

    void skippedStepsTakeNoTime()
    {
        beginTest ("a skipped step is left out, and the next one plays in its place");
        auto s = steps (4);
        s.steps[1].active = false;
        expectNotes (s, 4 * sixteenth,
                     { on (0, 60), off (3000, 60), on (6000, 62), off (9000, 62), on (12000, 63), off (15000, 63),
                       on (18000, 60), off (21000, 60) }, "step 2 skipped");
    }

    void gateLengthPerStep()
    {
        beginTest ("each step's gate length ends its note on the exact sample, at any buffer size");
        auto s = steps (4);
        const double lengths[] = { simple::shortestGate, 0.25, 0.5, simple::longestGate };
        for (size_t i = 0; i < std::size (lengths); ++i)
            s.steps[i].gateLength = lengths[i];

        const std::vector expected { on (0, 60), off (300, 60), on (6000, 61), off (7500, 61), on (12000, 62), off (15000, 62),
                                     on (18000, 63), off (24000, 63), on (24000, 60) }; // at 100%, the off comes first
        for (const int block : { 1, 64, 333, 4096 })
        {
            StepSequencer seq;
            play (seq, s);
            expectEquals (notesIn (render (seq, 4 * sixteenth + 1, blocksOf (block))), notesIn (expected), "blocks of " + String (block));
        }
    }

    void slides()
    {
        beginTest ("a slide holds its note until just after the next one starts");
        auto s = steps (3);
        s.steps[0].slide = true;
        expectNotes (s, 3 * sixteenth,
                     { on (0, 60), on (6000, 61), off (6000, 60), off (9000, 61), on (12000, 62), off (15000, 62) }, "one slide");

        beginTest ("slides chain from note to note");
        s.steps[1].slide = true;
        expectNotes (s, 3 * sixteenth,
                     { on (0, 60), on (6000, 61), off (6000, 60), on (12000, 62), off (12000, 61), off (15000, 62) }, "two slides");

        beginTest ("a slide onto the same note holds it instead of playing it again");
        s = steps (3);
        s.steps[0].slide = true;
        s.steps[1].note = 60;
        expectNotes (s, 3 * sixteenth, { on (0, 60), off (9000, 60), on (12000, 62), off (15000, 62) }, "a slide onto the same note holds it");

        beginTest ("a slide into a rest ends at the rest; into a skipped step, it slides to the step played");
        s = steps (3);
        s.steps[0].slide = true;
        s.steps[1].on = false;
        expectNotes (s, 3 * sixteenth, { on (0, 60), off (6000, 60), on (12000, 62), off (15000, 62) }, "into a rest");
        s.steps[1].on = true;
        s.steps[1].active = false;
        expectNotes (s, 2 * sixteenth, { on (0, 60), on (6000, 62), off (6000, 60), off (9000, 62) }, "over a skipped step");
    }

    void stepLengths()
    {
        beginTest ("a step is a quarter, an eighth or a sixteenth note long");
        for (const auto [resolution, length] : { std::pair { simple::Resolution::quarter, 24000 },
                                                 std::pair { simple::Resolution::eighth, 12000 },
                                                 std::pair { simple::Resolution::sixteenth, 6000 } })
        {
            auto s = steps (2);
            s.resolution = resolution;
            expectNotes (s, 2 * length,
                         { on (0, 60), off (length / 2, 60), on (length, 61), off (length + length / 2, 61) },
                         simple::resolutionName (resolution));
        }
    }

    void velocityAndGateAreKeptInRange()
    {
        beginTest ("each step plays its own velocity, and velocity and gate length are kept in range");
        auto s = steps (3);
        s.steps[0].velocity = 0;   s.steps[0].gateLength = 0.0;
        s.steps[1].velocity = 500; s.steps[1].gateLength = 5.0;
        s.steps[2].velocity = 64;
        expectNotes (s, 3 * sixteenth,
                     { on (0, 60, 1), off (300, 60),                // the shortest gate, 5% of a step
                       on (6000, 61, 127), off (12000, 61),         // the longest, 100%, ends as the next note starts
                       on (12000, 62, 64), off (15000, 62) },
                     "velocities 0, 500 and 64; gate lengths 0 and 5");
    }

    void tempoIsKeptInRange()
    {
        beginTest ("the tempo is kept within 20 to 300 BPM");
        for (const auto [bpm, stepLength] : { std::pair { 1000.0, 2400 }, std::pair { 1.0, 36000 } })
        {
            StepSequencer seq;
            play (seq, steps (2));
            seq.bpm = bpm;
            const auto ons = only (Event::on, render (seq, 2 * stepLength, blocksOf (512)));
            expect (ons.size() == 2 && ons[1].position == stepLength,
                    String (bpm) + " BPM: the second step at " + String (stepLength) + ": " + notesIn (ons));
        }
    }

    void stepLengthChangeStaysOnTheBeat()
    {
        beginTest ("changing the step length while playing moves the next step onto the new length's grid");
        StepSequencer seq;
        play (seq, steps (8));
        auto quarters = steps (8);
        quarters.resolution = simple::Resolution::quarter;

        int64 done = 0;
        const auto ons = only (Event::on, render (seq, 57000, [&]
        {
            if (done == 9000)
                seq.simplePlayer().setSequence (quarters); // half-way through step 2
            done += 500;
            return 500;
        }));

        std::vector<int64> at;
        StringArray got;
        for (const auto& e : ons)
        {
            at.push_back (e.position);
            got.add (String (e.position));
        }
        expect (at == std::vector<int64> { 0, 6000, 24000, 48000 },
                "sixteenths at 0 and 6000, then quarter notes on the beat; got " + got.joinIntoString (" "));

        // Shorter: the grid points the long step has already passed are not played late
        StepSequencer shorter;
        play (shorter, quarters);
        done = 0;
        const auto shortened = only (Event::on, render (shorter, 37000, [&]
        {
            if (done == 21500)
                shorter.simplePlayer().setSequence (steps (8)); // near the end of step 1
            done += 500;
            return 500;
        }));
        StringArray shortGot;
        for (const auto& e : shortened)
            shortGot.add (String (e.position));
        expect (shortGot.joinIntoString (" ") == "0 24000 30000 36000",
                "a quarter note at 0, then sixteenths from the next beat; got " + shortGot.joinIntoString (" "));
    }

    // Where a point `beats` into the song falls: the first sample at or after it
    static int64 sampleOfBeat (double beats, double bpm, double sampleRate)
    {
        return (int64) std::ceil (beats * 60.0 * sampleRate / bpm - 1e-6);
    }

    void constantTempoNeverSkipsAStep()
    {
        beginTest ("at a constant tempo every step plays, on its own sample, at any buffer size");
        struct Case { double bpm, sampleRate; int block; };
        // 133 BPM, 512 samples: step 75 is at 406015.04, which the block starting at 406016
        // opens just past. 64 BPM, 44.1 kHz, 256: a beat at 82687.5.
        for (const auto [bpm, sampleRate, block] : { Case { .bpm = 133.0, .sampleRate = 48000.0, .block = 512 },
                                                     Case { .bpm = 64.0, .sampleRate = 44100.0, .block = 256 },
                                                     Case { .bpm = 133.0, .sampleRate = 48000.0, .block = 64 },
                                                     Case { .bpm = 97.0, .sampleRate = 44100.0, .block = 1000 } })
        {
            constexpr int numSteps = 150;
            StepSequencer seq;
            play (seq, steps (16));
            seq.bpm = bpm;
            const int64 total = sampleOfBeat (numSteps / 4.0, bpm, sampleRate);
            const auto ons = only (Event::on, render (seq, total, blocksOf (block), sampleRate));

            std::vector<std::pair<int64, int>> expected, got;
            for (int n = 0; n < numSteps; ++n)
                expected.emplace_back (sampleOfBeat (n / 4.0, bpm, sampleRate), 60 + n % 16);
            for (const auto& e : ons)
                got.emplace_back (e.position, e.note);

            const String what = String (bpm) + " BPM, " + String (sampleRate) + " Hz, blocks of " + String (block);
            expectEquals ((int) got.size(), numSteps, what + ": number of steps played");
            for (size_t i = 0; i < std::min (got.size(), expected.size()); ++i)
                if (got[i] != expected[i])
                {
                    expect (false, what + ": step " + String (i + 1) + " expected note " + String (expected[i].second) + " at "
                                       + String (expected[i].first) + ", got note " + String (got[i].second) + " at " + String (got[i].first));
                    break;
                }
        }
    }

    // The R1 and R2 bugs came from where a step falls between two samples, which depends on
    // the tempo, the sample rate and where the blocks happen to start. A few examples can't
    // show that the whole class is gone, so this runs a grid of all three.
    void stepsAreExactAtEveryTempoRateAndBlockSize()
    {
        beginTest ("every step is on its own sample across tempos, sample rates, buffer sizes and step lengths");
        const double tempos[] = { 20.0, 37.5, 64.0, 90.0, 97.0, 113.0, 120.0, 133.0, 150.25, 199.0, 240.0, 300.0 };
        const double rates[] = { 44100.0, 48000.0, 96000.0 };
        const int blocks[] = { 37, 256, 512, 1000, 4096 };
        using simple::Resolution;
        int cases = 0, wrong = 0;

        for (const auto resolution : { Resolution::quarter, Resolution::eighth, Resolution::sixteenth })
            for (const double bpm : tempos)
                for (const double rate : rates)
                    for (const int block : blocks)
                    {
                        // About 12 seconds of music at most, so the slowest cases stay quick
                        const int perBeat = simple::stepsPerBeat (resolution);
                        const int numSteps = jmin (48, (int) (12.0 * bpm / 60.0 * perBeat));
                        auto sequence = steps (16);
                        sequence.resolution = resolution;
                        StepSequencer seq;
                        play (seq, sequence);
                        seq.bpm = bpm;
                        const auto ons = only (Event::on, render (seq, sampleOfBeat ((double) numSteps / perBeat, bpm, rate),
                                                                  blocksOf (block), rate));
                        ++cases;
                        bool good = ons.size() == (size_t) numSteps;
                        for (int n = 0; good && n < numSteps; ++n)
                            good = ons[(size_t) n].position == sampleOfBeat ((double) n / perBeat, bpm, rate) && ons[(size_t) n].note == 60 + n % 16;
                        if (! good)
                        {
                            ++wrong;
                            expect (false, simple::resolutionName (resolution) + " steps, " + String (bpm) + " BPM, " + String (rate)
                                               + " Hz, blocks of " + String (block) + ": " + String ((int) ons.size()) + " of "
                                               + String (numSteps) + " steps, off the grid or out of order");
                        }
                    }
        logMessage ("    " + String (cases) + " combinations, " + String (wrong) + " wrong");
        expectEquals (cases, 3 * 12 * 3 * 5, "the grid was run in full");
        expectEquals (wrong, 0, "combinations with a step off its sample");
    }

    void stepLengthChangeEdgeCases()
    {
        beginTest ("a step length change on a grid point keeps that step, and one during a note lets the note end on time");
        // Sixteenths, then eighths from exactly sample 12000, where a sixteenth step is due and an eighth one is too
        {
            StepSequencer seq;
            play (seq, steps (8));
            auto eighths = steps (8);
            eighths.resolution = simple::Resolution::eighth;
            int64 done = 0;
            const auto ons = only (Event::on, render (seq, 40000, [&]
            {
                if (done == 12000)
                    seq.simplePlayer().setSequence (eighths);
                done += 500;
                return 500;
            }));
            StringArray got;
            for (const auto& e : ons)
                got.add (String (e.position));
            expectEquals (got.joinIntoString (" "), String ("0 6000 12000 24000 36000"), "the step due at 12000 plays there, then eighths");
        }

        // A note sounding when the length changes ends where its own gate says, not on the new grid
        {
            StepSequencer seq;
            auto sequence = steps (4);
            sequence.steps[0].gateLength = 0.9; // off at 5400
            play (seq, sequence);
            auto quarters = sequence;
            quarters.resolution = simple::Resolution::quarter;
            int64 done = 0;
            const auto events = render (seq, 30000, [&]
            {
                if (done == 3000)
                    seq.simplePlayer().setSequence (quarters);
                done += 500;
                return 500;
            });
            expectEquals (notesIn (events), notesIn ({ on (0, 60), off (5400, 60), on (24000, 61) }),
                          "the first note ends at 5400, the next quarter step starts at 24000");
        }
    }

    void jumps()
    {
        beginTest ("a jump while playing happens at the next step, which keeps the timing");
        {
            StepSequencer seq;
            play (seq, steps (8));
            int blocks = 0;
            const auto events = render (seq, 3 * sixteenth, [&]
            {
                if (++blocks == 2)
                    seq.simplePlayer().jumpTo = 5; // during step 1
                return 1000;
            });
            expectEquals (notesIn (events), notesIn ({ on (0, 60), off (3000, 60), on (6000, 65), off (9000, 65),
                                                       on (12000, 66), off (15000, 66) }));
        }

        beginTest ("a jump onto a skipped step plays it; a negative jump is ignored");
        {
            StepSequencer seq;
            auto s = steps (8);
            s.steps[5].active = false;
            play (seq, s);
            int blocks = 0;
            const auto ons = only (Event::on, render (seq, 3 * sixteenth, [&]
            {
                if (++blocks == 2)
                    seq.simplePlayer().jumpTo = 5; // step 6, skipped
                return 1000;
            }));
            expect (ons.size() == 3 && ons[1].note == 65 && ons[2].note == 66, "step 1, then the skipped step 6, then 7: " + notesIn (ons));

            StepSequencer negative;
            play (negative, steps (8));
            negative.simplePlayer().jumpTo = -3;
            const auto plain = only (Event::on, render (negative, 2 * sixteenth, blocksOf (512)));
            expect (plain.size() == 2 && plain[0].note == 60 && plain[1].note == 61, notesIn (plain));
        }

        beginTest ("a jump past the length is ignored");
        {
            StepSequencer seq;
            play (seq, steps (4));
            seq.simplePlayer().jumpTo = 6;
            const auto ons = only (Event::on, render (seq, 2 * sixteenth, blocksOf (512)));
            expect (ons.size() == 2 && ons[0].note == 60 && ons[1].note == 61, notesIn (ons));
        }

        beginTest ("a step chosen while stopped is where Play starts");
        {
            StepSequencer seq;
            seq.simplePlayer().setSequence (steps (8));
            seq.bpm = 120.0;
            seq.simplePlayer().jumpTo = 3;
            seq.playing = true;
            const auto ons = only (Event::on, render (seq, 2 * sixteenth, blocksOf (512)));
            expect (ons.size() == 2 && ons[0] == on (0, 63) && ons[1].note == 64, notesIn (ons));
        }

        beginTest ("a step chosen just after Stop, before the audio thread has stopped, is still where Play starts");
        {
            StepSequencer seq;
            play (seq, steps (8));
            render (seq, 1000, blocksOf (500));
            seq.playing = false;
            seq.simplePlayer().jumpTo = 3; // chosen before the next block stops the sequencer
            render (seq, 512, blocksOf (512));
            seq.playing = true;
            const auto ons = only (Event::on, render (seq, sixteenth, blocksOf (512)));
            expect (ons.size() == 1 && ons[0] == on (0, 63), "Play starts on step 4: " + notesIn (ons));
        }
    }

    void noStuckNotes()
    {
        beginTest ("no stuck notes across slides, ties, jumps, edits, scale changes and Stop");
        StepSequencer seq;
        auto s = steps (16);
        s.direction = simple::Direction::random;
        for (int i = 0; i < simple::maxSteps; ++i)
        {
            s.steps[(size_t) i].slide = i % 2 == 1;
            s.steps[(size_t) i].note = 60 + i % 3; // repeated notes, so some slides tie
        }
        play (seq, s);
        seq.simplePlayer().setRandomSeed (7);

        Random choices (11);
        int blocks = 0;
        auto events = render (seq, 48000 * 60, [&] // a minute: 480 steps
        {
            if (++blocks % 5 == 0)
            {
                switch (choices.nextInt (4))
                {
                    case 0: s.direction = static_cast<simple::Direction> (choices.nextInt (simple::numDirections)); break;
                    case 1: s.length = 1 + choices.nextInt (simple::maxSteps); break;
                    case 2: s.steps[(size_t) choices.nextInt (simple::maxSteps)].slide ^= true; break;
                    default: seq.simplePlayer().jumpTo = choices.nextInt (simple::maxSteps); break;
                }
                seq.simplePlayer().setSequence (s);
            }
            if (blocks % 37 == 0)
                seq.scale = choices.nextInt (notes::numScales);
            return 333;
        });

        seq.playing = false;
        const auto afterStop = render (seq, 512, blocksOf (512));
        events.insert (events.end(), afterStop.begin(), afterStop.end());

        std::map<int, int> held;
        int mostHeld = 0, notesPlayed = 0;
        for (const auto& e : events)
        {
            if (e.kind == Event::on)
            {
                ++notesPlayed;
                expectEquals (++held[e.note], 1, "a note started twice at " + describe (e));
            }
            else if (e.kind == Event::off)
            {
                expectEquals (--held[e.note], 0, "a note-off without a note-on at " + describe (e));
            }
            int total = 0;
            for (const auto& [note, count] : held)
                total += count;
            mostHeld = jmax (mostHeld, total);
        }
        expect (notesPlayed > 240, String (notesPlayed) + " notes played in 480 steps, some of them tied");
        expect (mostHeld <= 2, "at most two notes at once, while a slide overlaps: " + String (mostHeld));
        expect (std::ranges::all_of (held, [] (const auto& entry) { return entry.second == 0; }), "nothing held after Stop");
    }

    void clockAndPlayheadIgnoreTheStepOrder()
    {
        beginTest ("MIDI clock and Start don't change with the direction, step length or jumps");
        const auto clockFor = [] (simple::Direction direction, simple::Resolution resolution, bool jumping)
        {
            StepSequencer seq;
            auto s = steps (5);
            s.direction = direction;
            s.resolution = resolution;
            play (seq, s);
            int blocks = 0;
            std::vector<Event> clock;
            for (const auto& e : render (seq, 48000, [&]
                 {
                     if (jumping && ++blocks % 9 == 0)
                         seq.simplePlayer().jumpTo = blocks % 5;
                     return 512;
                 }))
                if (e.kind == Event::clock || e.kind == Event::start)
                    clock.push_back (e);
            return clock;
        };
        const auto plain = clockFor (simple::Direction::forward, simple::Resolution::sixteenth, false);
        expectEquals ((int) plain.size(), 1 + 48, "Start, then 24 clocks a beat for two beats");
        expect (! plain.empty() && plain.front().kind == Event::start && plain.front().position == 0, "Start at Play");
        expect (clockFor (simple::Direction::pingPong, simple::Resolution::quarter, true) == plain, "Ping-pong, quarter notes, jumps");
        expect (clockFor (simple::Direction::random, simple::Resolution::eighth, true) == plain, "Random, eighth notes, jumps");

        beginTest ("the play head plugins read counts time since Play, whatever the step order");
        HostEngine::Options options;
        options.dataDir = testutil::freshDir ("simple-playhead");
        options.openAudioDevice = false;
        HostEngine engine (options);
        engine.simpleSequence().direction = simple::Direction::reverse;
        engine.simpleSequence().resolution = simple::Resolution::quarter;
        engine.simpleSequenceChanged();
        auto& seq = engine.sequencer();
        seq.bpm = 120.0;
        seq.playing = true;

        AudioBuffer<float> buffer (2, 512);
        const double beatsPerBlock = 512 * 120.0 / 60.0 / options.offlineSampleRate;
        double previous = -1.0;
        int steady = 0;
        constexpr int blocks = 200;
        for (int i = 0; i < blocks; ++i)
        {
            if (i % 50 == 25)
                seq.simplePlayer().jumpTo = i % 8;
            engine.renderOffline (buffer);
            const auto position = engine.transport().getPosition();
            const double beats = position.hasValue() ? position->getPpqPosition().orFallback (-1.0) : -1.0;
            if (previous >= 0.0 && std::abs (beats - previous - beatsPerBlock) < 1e-9)
                ++steady;
            previous = beats;
        }
        expectEquals (steady, blocks - 1, "blocks after which the play head moved on by exactly one block");
    }
};

namespace
{
    SimpleStepOrderTests simpleStepOrderTests;
    SimplePlayerTests simplePlayerTests;
}
