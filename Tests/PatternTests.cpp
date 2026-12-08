// Unit tests for the Pattern sequencer: its data, conditions and the PatternPlayer.
#include "TestHelpers.h"
#include "Pattern.h"
#include "PatternPlayer.h"
#include "SnapshotSlot.h"
#include "StepSequencer.h"
#include "HostEngine.h"
#include <thread>

using namespace juce;
using namespace pattern;

namespace
{
    constexpr double rate = 48000.0;
    constexpr int stepSamples = 6000; // one step at 120 BPM and 48 kHz

    struct Note
    {
        int64 at;
        bool on;
        int note, velocity;
        bool operator== (const Note&) const = default;
    };

    String describe (const std::vector<Note>& notes, size_t count = 6)
    {
        StringArray s;
        for (size_t i = 0; i < jmin (count, notes.size()); ++i)
            s.add (String (notes[i].at) + (notes[i].on ? " on " : " off ") + String (notes[i].note) + "/" + String (notes[i].velocity));
        return s.joinIntoString (", ");
    }

    // A PatternPlayer with its own tempo, scale and counter
    struct Rig
    {
        std::atomic<double> tempo { 120.0 };
        std::atomic<int> scale { 0 };
        std::atomic<uint64> notesSent { 0 };
        PatternPlayer player { tempo, scale, notesSent };
        Project project;
        int64 position = 0;

        Rig() { player.prepare (rate); player.setRandomSeed (42); }

        void start()
        {
            player.setProject (project);
            player.start();
            position = 0;
        }

        // Renders this many samples in blocks from nextBlock() and returns the notes
        std::vector<Note> run (int64 samples, const std::function<int()>& nextBlock = [] { return 512; })
        {
            std::vector<Note> notes;
            for (int64 done = 0; done < samples;)
            {
                const int n = (int) jmin ((int64) nextBlock(), samples - done);
                auto midi = testutil::presizedMidiBuffer();
                player.render (midi, n, tempo.load(), 1);
                for (const auto meta : midi)
                {
                    const auto m = meta.getMessage();
                    if (m.isNoteOnOrOff())
                        notes.push_back ({ position + meta.samplePosition, m.isNoteOn(), m.getNoteNumber(), m.isNoteOn() ? m.getVelocity() : 0 });
                }
                done += n;
                position += n;
            }
            return notes;
        }

        Trig& trig (int patternIndex, int step, int note = 60)
        {
            auto& t = project.patterns[(size_t) patternIndex].trigs[(size_t) step];
            t.on = true;
            t.note = note;
            return t;
        }
    };

    std::vector<Note> onsOnly (const std::vector<Note>& notes)
    {
        std::vector<Note> ons;
        for (const auto& n : notes)
            if (n.on)
                ons.push_back (n);
        return ons;
    }

    std::vector<int64> onTimes (const std::vector<Note>& notes)
    {
        std::vector<int64> times;
        for (const auto& n : notes)
            if (n.on)
                times.push_back (n.at);
        return times;
    }
}

//==============================================================================
class PatternDataTests final : public UnitTest
{
public:
    PatternDataTests() : UnitTest ("Pattern data and conditions", "unit") {}

    void runTest() override
    {
        conditions();
        ratioConditions();
        retrigVelocityFades();
        retrigRates();
        longerPatternCopiesPages();
        projectSurvivesSaving();
        damagedProjectIsRepaired();
        changesAreDescribed();
        snapshotSlotHandsOver();
        snapshotSlotAcrossThreads();
    }

private:
    void conditions()
    {
        beginTest ("each trig condition");
        auto check = [this] (Condition type, ConditionContext c, bool expected, const String& what)
        {
            TrigCondition condition;
            condition.type = type;
            condition.percent = 30;
            expect (evaluate (condition, c) == expected, what);
        };
        check (Condition::none, {}, true, "none always plays");
        check (Condition::fill, { .pass = 1, .fill = true }, true, "fill when filling");
        check (Condition::fill, { .pass = 1, .fill = false }, false, "fill when not");
        check (Condition::notFill, { .pass = 1, .fill = false }, true, "not fill");
        check (Condition::pre, { .pass = 1, .fill = false, .previousResult = true }, true, "previous true");
        check (Condition::notPre, { .pass = 1, .fill = false, .previousResult = true }, false, "not previous");
        check (Condition::first, { .pass = 1 }, true, "first pass");
        check (Condition::first, { .pass = 2 }, false, "second pass");
        check (Condition::notFirst, { .pass = 3 }, true, "not first");
        check (Condition::percent, { .pass = 1, .fill = false, .previousResult = false, .random = 0.29f }, true, "under 30%");
        check (Condition::percent, { .pass = 1, .fill = false, .previousResult = false, .random = 0.31f }, false, "over 30%");
        expect (! updatesPrevious (Condition::pre) && ! updatesPrevious (Condition::notPre) && ! updatesPrevious (Condition::none));
        expect (updatesPrevious (Condition::ratio) && updatesPrevious (Condition::fill));
    }

    void ratioConditions()
    {
        beginTest ("A:B plays on pass A of every B");
        auto passes = [] (int a, int b)
        {
            Array<int> result;
            TrigCondition c;
            c.type = Condition::ratio; c.a = a; c.b = b;
            for (int pass = 1; pass <= 20; ++pass)
                if (evaluate (c, { .pass = pass }))
                    result.add (pass);
            return result;
        };
        expect (passes (1, 2) == Array<int> { 1, 3, 5, 7, 9, 11, 13, 15, 17, 19 });
        expect (passes (2, 2) == Array<int> { 2, 4, 6, 8, 10, 12, 14, 16, 18, 20 });
        expect (passes (2, 4) == Array<int> { 2, 6, 10, 14, 18 });
        expect (passes (4, 7) == Array<int> { 4, 11, 18 });
    }

    void retrigVelocityFades()
    {
        beginTest ("retrig velocity fades");
        expectEquals ((int) retrigVelocity (100, 0, 0.5), 100, "flat");
        expectEquals ((int) retrigVelocity (100, -128, 0.0), 100, "fade out starts full");
        expectEquals ((int) retrigVelocity (100, -128, 0.5), 50, "half way");
        expectEquals ((int) retrigVelocity (100, -64, 1.0), 50, "-64 ends at half");
        expectEquals ((int) retrigVelocity (100, 64, 0.0), 50, "64 starts at half");
        expectEquals ((int) retrigVelocity (100, 64, 1.0), 100, "and ends full");
    }

    void retrigRates()
    {
        beginTest ("retrig rates and names");
        expectEquals (retrigInterval (9), 1.0, "1/16 is one step");
        expectEquals (retrigInterval (12), 0.5, "1/32 is half a step");
        expectWithinAbsoluteError (retrigInterval (8), 16.0 / 12.0, 1e-12);
        expectEquals (patternName (0), String ("A01"));
        expectEquals (patternName (95), String ("F16"));
        expectEquals (speedName (normalSpeed), String ("1x"));
        expectEquals (lengthName (infinite), String ("Infinite"));
        expectEquals (lengthName (0.125), String ("0.125 steps"));
    }

    void longerPatternCopiesPages()
    {
        beginTest ("making a pattern longer copies its pages");
        Pattern p;
        p.trigs[0].on = true;
        p.trigs[5].on = true;
        p.setLength (48);
        expect (p.trigs[16].on && p.trigs[21].on && p.trigs[32].on && p.trigs[37].on);
        expect (! p.trigs[1].on);
        p.setLength (8);
        expectEquals (p.length, 8);
        expect (p.trigs[16].on, "shortening keeps the data");
    }

    void projectSurvivesSaving()
    {
        beginTest ("a project survives saving and loading");
        Project project;
        auto& p = project.patterns[17];
        p.length = 24; p.speedIndex = 6; p.changeLength = 32; p.bpm = 133.5; p.swing = 66; p.chance = 70;
        auto& t = p.trigs[3];
        t.on = true; t.note = 107; t.velocity = 33; t.length = infinite; t.nudge = -7;
        t.condition = { .type = Condition::ratio, .a = 2, .b = 5 };
        t.retrig = { .on = true, .rateIndex = 14, .length = 2.0, .fade = -100 };
        project.patterns[40].trigs[63].on = true;
        project.chain = { 17, 40, 17 };

        const auto xml = project.toXml();
        expectEquals (xml->getNumChildElements(), 2, "only changed patterns are written");

        Project loaded;
        loaded.fromXml (*xml);
        expect (loaded.patterns[17] == p, "pattern 17");
        expect (loaded.patterns[40] == project.patterns[40], "pattern 40");
        expect (loaded.patterns[0] == Pattern(), "untouched pattern");
        expect (loaded.chain == project.chain, "chain");
    }

    void damagedProjectIsRepaired()
    {
        beginTest ("lengths and tempos in a damaged project are brought into range, and NaN becomes the default");
        const auto xml = parseXML ("<Patterns><Pattern index='0' bpm='nan'>"
                                   "<Trig step='0' len='1e300' rtOn='1' rtLen='nan'/>"
                                   "<Trig step='1' len='0.001' rtOn='1' rtLen='inf'/>"
                                   "<Trig step='2' len='-1' rtOn='1' rtLen='-7'/>"
                                   "</Pattern></Patterns>");
        Project loaded;
        loaded.fromXml (*xml);
        const auto& p = loaded.patterns[0];
        expectEquals (p.bpm, 0.0, "a NaN tempo is Same");
        expectEquals (p.trigs[0].length, 128.0, "a huge length is the longest");
        expectEquals (p.trigs[0].retrig.length, 1.0, "a NaN retrig length is the default");
        expectEquals (p.trigs[1].length, 0.125, "a tiny length is the shortest");
        expectEquals (p.trigs[1].retrig.length, 1.0, "an infinite number is the default");
        expectEquals (p.trigs[2].length, infinite, "-1 means infinite");
        expectEquals (p.trigs[2].retrig.length, infinite, "any negative length means infinite");
    }

    void changesAreDescribed()
    {
        beginTest ("changes are described as before and after, for the log");
        Pattern before;
        before.trigs[12] = { .on = true, .note = 60, .velocity = 100 };
        auto after = before;
        expect (describeChanges (before, after).isEmpty(), "no change, nothing to say");

        after.swing = 66;
        after.bpm = 130.0;
        after.trigs[0] = { .on = true, .note = 62, .velocity = 90 };
        after.trigs[12].note = 67;
        after.trigs[12].velocity = 55;
        after.trigs[12].condition = { .type = Condition::ratio, .a = 1, .b = 4 };
        after.trigs[12].retrig.on = true;
        const auto text = describeChanges (before, after).joinIntoString ("; ");
        for (const auto* expected : { "tempo Same -> 130", "swing 50% -> 66%", "step 1 added: D3, velocity 90",
                               "step 13: note C3 -> G3, velocity 100 -> 55, condition None -> 1:4, retrig off -> on" })
            expect (text.contains (expected), "'" + String (expected) + "' in: " + text);

        auto removed = before;
        removed.trigs[12].on = false;
        expectEquals (describeChanges (before, removed).joinIntoString ("; "), String ("step 13 removed"));

        Pattern longer = before;
        longer.setLength (64); // copies the trig into 3 more pages
        for (int i = 0; i < 16; ++i)
            longer.trigs[(size_t) (16 + i)].on = true;
        const auto many = describeChanges (before, longer);
        expect (many[0] == "steps 16 -> 64" && many[many.size() - 1].startsWith ("and "), "long lists are cut short: " + many.joinIntoString ("; "));

        expectEquals (describeChain ({ 0, 3, 0 }), String ("A01 A04 A01"));
        expectEquals (describeChain ({}), String ("empty"));
    }

    void snapshotSlotHandsOver()
    {
        beginTest ("the snapshot slot hands over the newest copy and frees old ones");
        struct Counted
        {
            explicit Counted (int v, std::atomic<int>& l) : value (v), live (l) { ++live; }
            ~Counted() { --live; }
            int value;
            std::atomic<int>& live;
        };

        std::atomic<int> live { 0 };
        {
            SnapshotSlot<Counted> slot;
            expect (slot.acquire() == nullptr);
            slot.publish (std::make_unique<Counted> (1, live));
            expectEquals (slot.acquire()->value, 1);
            slot.publish (std::make_unique<Counted> (2, live));
            slot.publish (std::make_unique<Counted> (3, live)); // 2 was never taken
            expectEquals (live.load(), 2, "an untaken copy is freed when replaced");
            expectEquals (slot.acquire()->value, 3);
            slot.collect();
            expectEquals (live.load(), 1, "the copy the audio thread let go of is freed");
            expectEquals (slot.acquire()->value, 3, "acquire without a new copy keeps the current one");
        }
        expectEquals (live.load(), 0, "everything freed at the end");
    }

    void snapshotSlotAcrossThreads()
    {
        beginTest ("the snapshot slot hands whole copies to another thread, never an older one");
        // This thread publishes numbered copies while a second thread takes them, as the
        // audio thread does. In a ThreadSanitizer build this also checks the hand-over
        // for data races.
        struct Numbered
        {
            Numbered (int n, std::atomic<int>& l) : live (l) { values.fill (n); ++live; }
            ~Numbered() { --live; }
            std::array<int, 64> values {};
            std::atomic<int>& live;
        };

        constexpr int numCopies = 20000;
        std::atomic<int> live { 0 }, newest { 0 }, torn { 0 }, older { 0 };
        {
            SnapshotSlot<Numbered> slot;
            std::atomic<bool> finished { false };
            std::thread audio ([&]
            {
                while (! finished)
                {
                    if (const auto* copy = slot.acquire())
                    {
                        const int n = copy->values.front();
                        if (std::ranges::any_of (copy->values, [n] (int v) { return v != n; }))
                            ++torn;
                        if (n < newest)
                            ++older;
                        newest = n;
                    }
                }
            });

            for (int n = 1; n <= numCopies; ++n)
                slot.publish (std::make_unique<Numbered> (n, live));

            // The thread takes the last copy once the one before it has been freed
            const auto deadline = Time::getMillisecondCounter() + 5000;
            while (newest != numCopies && Time::getMillisecondCounter() < deadline)
                slot.collect();

            finished = true;
            audio.join();
        }
        expectEquals (newest.load(), numCopies, "the newest copy arrives");
        expectEquals (torn.load(), 0, "no copy is seen half-written");
        expectEquals (older.load(), 0, "copies never go back in time");
        expectEquals (live.load(), 0, "every copy is freed");
    }
};

//==============================================================================
class PatternPlayerTests final : public UnitTest
{
public:
    PatternPlayerTests() : UnitTest ("Pattern player", "unit") {}

    void runTest() override
    {
        trigsPlayAndLoop();
        noteVelocityAndNoteOff();
        timingIsBlockSizeIndependent();
        tempoChangeKeepsTheStepGrid();
        speedSetsStepLength();
        swingDelaysOddSteps();
        nudgeMovesTrigs();
        lengths();
        oneNoteAtATime();
        retrigs();
        chanceAppliesWithoutCondition();
        conditionsOverPasses();
        fillMode();
        chosenPatternWaitsForChangePoint();
        chainPlaysInTurn();
        chainStartsAtChangePoint();
        overflowIsCounted();
        patternTempo();
        notesFollowRangeAndScale();
        stopEndsHeldNote();
        editIsHeardNextBlock();
    }

private:
    void trigsPlayAndLoop()
    {
        beginTest ("trigs play on their steps, and the pattern loops");
        Rig rig;
        for (const int step : { 0, 4, 8, 12 })
            rig.trig (0, step, 60 + step).velocity = 90 + step;
        rig.start();
        const auto times = onTimes (rig.run (2 * 16 * stepSamples));
        expect (times == std::vector<int64> { 0, 24000, 48000, 72000, 96000, 120000, 144000, 168000 }, "note times");
        expectEquals ((int) rig.notesSent.load(), 8);
    }

    void noteVelocityAndNoteOff()
    {
        beginTest ("note, velocity and note-off");
        Rig rig;
        rig.trig (0, 2, 62).velocity = 77;
        rig.project.patterns[0].trigs[2].length = 0.5;
        rig.start();
        const auto notes = rig.run (16 * stepSamples);
        expect (notes.size() == 2 && notes[0] == Note { .at = 12000, .on = true, .note = 62, .velocity = 77 } && notes[1] == Note { .at = 15000, .on = false, .note = 62, .velocity = 0 },
                describe (notes));
    }

    void timingIsBlockSizeIndependent()
    {
        beginTest ("timing is the same for every block size");
        auto build = [] (Rig& rig)
        {
            auto& p = rig.project.patterns[0];
            p.length = 12;
            p.swing = 63;
            rig.trig (0, 0).nudge = -5;
            rig.trig (0, 1, 64).length = 0.25;
            rig.trig (0, 5, 67).nudge = 11;
            auto& r = rig.trig (0, 7, 70);
            r.retrig = { .on = true, .rateIndex = 11, .length = 2.0, .fade = -64 };
            rig.trig (0, 10, 72).length = infinite;
        };

        Rig reference;
        build (reference);
        reference.start();
        const auto expected = reference.run (200000);

        Random random (7);
        const std::vector<std::pair<String, std::function<int()>>> blockSizes {
            { "1", [] { return 1; } },
            { "64", [] { return 64; } },
            { "480", [] { return 480; } },
            { "4096", [] { return 4096; } },
            { "random", [&random] { return 1 + random.nextInt (3000); } },
        };
        for (const auto& [label, nextBlockSize] : blockSizes)
        {
            Rig rig;
            build (rig);
            rig.start();
            const auto got = rig.run (200000, nextBlockSize);
            expect (got == expected, "blocks of " + label + ": " + describe (got) + " vs " + describe (expected));
        }
    }

    void tempoChangeKeepsTheStepGrid()
    {
        beginTest ("a tempo change part-way through keeps the steps counted, and the rest play at the new tempo");
        Rig rig;
        for (const int step : { 0, 4, 8, 12 })
            rig.trig (0, step);
        rig.start();
        int64 done = 0;
        const auto times = onTimes (rig.run (90000, [&]
        {
            if (done == 12000)
                rig.tempo = 100.0; // at step 2: 6000 samples a step until here, 7200 after
            done += 500;
            return 500;
        }));
        expect (times == std::vector<int64> { 0, 26400, 55200, 84000 }, "note times");
    }

    void speedSetsStepLength()
    {
        beginTest ("speed changes the step length");
        for (auto [speedIndex, factor] : { std::pair { 6, 0.5 }, std::pair { 3, 4.0 / 3.0 }, std::pair { 2, 2.0 } })
        {
            Rig rig;
            rig.project.patterns[0].speedIndex = speedIndex;
            rig.trig (0, 0);
            rig.trig (0, 4);
            rig.start();
            const auto times = onTimes (rig.run (300000));
            expect (times.size() >= 2 && times[1] == (int64) std::ceil (4 * stepSamples * factor - 1e-6),
                    speedName (speedIndex) + ": " + String (times.size() > 1 ? times[1] : -1));
        }
    }

    void swingDelaysOddSteps()
    {
        beginTest ("swing delays every second step");
        Rig rig;
        rig.project.patterns[0].swing = 75; // half a step late
        rig.trig (0, 0);
        rig.trig (0, 1);
        rig.trig (0, 2);
        rig.start();
        expect (onTimes (rig.run (3 * stepSamples)) == std::vector<int64> { 0, 9000, 12000 });
    }

    void nudgeMovesTrigs()
    {
        beginTest ("nudge moves a trig early or late, and an early first step wraps to the end of the pass");
        Rig rig;
        rig.trig (0, 0).nudge = -12;
        rig.trig (0, 4).nudge = 12;
        rig.trig (0, 8).nudge = -12;
        rig.start();
        const auto times = onTimes (rig.run (2 * 16 * stepSamples));
        expect (times == std::vector<int64> { 0, 27000, 45000, 93000, 123000, 141000, 189000 },
                "times: " + describe (rig.run (0)));
    }

    void lengths()
    {
        beginTest ("lengths: fractions of a step, and infinite until the next note");
        Rig rig;
        rig.trig (0, 0).length = 0.125;
        rig.trig (0, 2).length = infinite;
        rig.trig (0, 9, 65);
        rig.start();
        const auto notes = rig.run (16 * stepSamples);
        expect (notes.size() >= 4 && notes[1] == Note { .at = 750, .on = false, .note = 60, .velocity = 0 }, "0.125 step");
        expect (notes.size() >= 5 && notes[3] == Note { .at = 54000, .on = false, .note = 60, .velocity = 0 } && notes[4].at == 54000 && notes[4].on,
                "infinite held until the next note: " + describe (notes, 8));
    }

    void oneNoteAtATime()
    {
        beginTest ("one note at a time: a new note ends the one before at the same sample");
        Rig rig;
        rig.trig (0, 0).length = 8;
        rig.trig (0, 2, 67);
        rig.start();
        const auto notes = rig.run (4 * stepSamples);
        expect (notes.size() >= 3 && notes[1] == Note { .at = 12000, .on = false, .note = 60, .velocity = 0 } && notes[2] == Note { .at = 12000, .on = true, .note = 67, .velocity = 100 }, describe (notes));
    }

    void retrigs()
    {
        beginTest ("retrigs: rate, length, and velocity fade");
        Rig rig;
        auto& t = rig.trig (0, 0);
        t.retrig = { .on = true, .rateIndex = 12, .length = 1.0, .fade = -128 }; // 1/32 over one step, fading out
        rig.start();
        const auto ons = onsOnly (rig.run (stepSamples));
        expect (ons.size() == 2 && ons[0].at == 0 && ons[1].at == 3000, describe (ons));
        expect (ons.size() == 2 && ons[0].velocity == 100 && ons[1].velocity == 50, "fade");

        Rig triplets;
        triplets.trig (0, 0).retrig = { .on = true, .rateIndex = 8, .length = 4.0 }; // 1/12 over four steps
        triplets.start();
        expect (onTimes (triplets.run (4 * stepSamples)) == std::vector<int64> { 0, 8000, 16000 }, "triplet retrigs");

        Rig untilNext;
        untilNext.trig (0, 0).retrig = { .on = true, .rateIndex = 9, .length = infinite };
        untilNext.trig (0, 3, 64);
        untilNext.start();
        expect (onTimes (untilNext.run (4 * stepSamples)) == std::vector<int64> { 0, 6000, 12000, 18000 }, "infinite: until the next trig");
    }

    void chanceAppliesWithoutCondition()
    {
        beginTest ("chance applies to trigs without a condition");
        Rig never;
        never.project.patterns[0].chance = 0;
        never.trig (0, 0);
        never.start();
        expect (onsOnly (never.run (10 * 16 * stepSamples)).empty(), "0%");

        Rig half;
        half.project.patterns[0].chance = 50;
        half.project.patterns[0].length = 1;
        half.trig (0, 0);
        half.start();
        const auto played = (int) onsOnly (half.run (400 * stepSamples)).size();
        expect (played > 150 && played < 250, "about half of 400: " + String (played));

        Rig conditioned;
        conditioned.project.patterns[0].chance = 0;
        conditioned.trig (0, 0).condition.type = Condition::first;
        conditioned.start();
        expectEquals ((int) onsOnly (conditioned.run (3 * 16 * stepSamples)).size(), 1, "a condition overrides chance");
    }

    void conditionsOverPasses()
    {
        beginTest ("conditions over passes: first, not first, A:B and previous");
        Rig rig;
        rig.project.patterns[0].length = 4;
        rig.trig (0, 0, 60).condition.type = Condition::first;
        rig.trig (0, 1, 61).condition.type = Condition::notFirst;
        rig.trig (0, 2, 62).condition = { .type = Condition::ratio, .a = 1, .b = 2 };
        rig.trig (0, 3, 63).condition.type = Condition::pre; // follows step 3's A:B
        rig.start();

        Array<int> notesPerPass[4];
        for (auto& n : onsOnly (rig.run (4 * 4 * stepSamples)))
            notesPerPass[n.at / (4 * stepSamples)].add (n.note);

        expect (notesPerPass[0] == Array<int> { 60, 62, 63 }, "pass 1");
        expect (notesPerPass[1] == Array<int> { 61 }, "pass 2");
        expect (notesPerPass[2] == Array<int> { 61, 62, 63 }, "pass 3");
        expect (notesPerPass[3] == Array<int> { 61 }, "pass 4");
    }

    void fillMode()
    {
        beginTest ("Fill mode switches fill and not-fill trigs");
        Rig rig;
        rig.project.patterns[0].length = 2;
        rig.trig (0, 0, 60).condition.type = Condition::fill;
        rig.trig (0, 1, 61).condition.type = Condition::notFill;
        rig.start();
        auto normal = onsOnly (rig.run (2 * stepSamples));
        rig.player.fill = true;
        auto filling = onsOnly (rig.run (2 * stepSamples));
        expect (normal.size() == 1 && normal[0].note == 61, "without fill");
        expect (filling.size() == 1 && filling[0].note == 60, "with fill");
    }

    void chosenPatternWaitsForChangePoint()
    {
        beginTest ("a chosen pattern starts when the current one ends, or at its change length");
        Rig rig;
        rig.trig (0, 0, 60);
        rig.trig (1, 0, 72);
        rig.start();
        rig.run (stepSamples);
        rig.player.requestedPattern = 1;
        const auto notes = onsOnly (rig.run (2 * 16 * stepSamples));
        expect (notes.size() >= 2 && notes[0] == Note { .at = 96000, .on = true, .note = 72, .velocity = 100 }, describe (notes));
        expectEquals (rig.player.playingPattern.load(), 1);

        Rig early;
        early.project.patterns[0].changeLength = 8;
        early.trig (0, 0, 60);
        early.trig (1, 0, 72);
        early.start();
        early.player.requestedPattern = 1;
        const auto earlyNotes = onsOnly (early.run (16 * stepSamples));
        expect (earlyNotes.size() >= 2 && earlyNotes[1] == Note { .at = 48000, .on = true, .note = 72, .velocity = 100 }, "CHG 8: " + describe (earlyNotes));
    }

    void chainPlaysInTurn()
    {
        beginTest ("a chain plays its patterns in turn and loops");
        Rig rig;
        for (const int i : { 0, 1, 2 })
        {
            rig.project.patterns[(size_t) i].length = 4;
            rig.trig (i, 0, 60 + i);
        }
        rig.project.chain = { 2, 0, 1 };
        rig.start();
        Array<int> order;
        for (auto& n : onsOnly (rig.run (5 * 4 * stepSamples)))
            order.add (n.note);
        expect (order == Array<int> { 62, 60, 61, 62, 60 }, "order");
    }

    void chainStartsAtChangePoint()
    {
        beginTest ("a chain built while playing starts at the next change point");
        Rig rig;
        for (const int i : { 0, 1, 2 })
        {
            rig.project.patterns[(size_t) i].length = 4;
            rig.trig (i, 0, 60 + i);
        }
        rig.start();
        rig.run (stepSamples); // playing pattern A01, no chain yet

        rig.project.chain = { 1, 2 };
        rig.player.setProject (rig.project);
        Array<int> order;
        for (auto& n : onsOnly (rig.run (4 * 4 * stepSamples)))
            order.add (n.note);
        expect (order == Array<int> { 61, 62, 61, 62 }, "the chain took over: " + String (order.size()));

        rig.project.chain.clear();
        rig.player.setProject (rig.project);
        rig.run (512);
        expectEquals (rig.player.chainPosition.load(), -1, "clearing the chain forgets its position");
    }

    void overflowIsCounted()
    {
        beginTest ("notes that don't fit in one block are counted, not lost silently");
        Rig rig;
        auto& p = rig.project.patterns[0];
        p.length = 64;
        for (int step = 0; step < 64; ++step)
            rig.trig (0, step).retrig = { .on = true, .rateIndex = 16, .length = 1.0 }; // 1/80: 5 notes per step, 320 per pass
        rig.start();
        rig.run (2 * 64 * stepSamples, [] { return 2 * 64 * stepSamples; }); // two passes in one huge block
        expectEquals ((int) rig.player.droppedEvents.load(), 640 - 512, "the block holds 512 notes");
        expectEquals ((int) rig.notesSent.load(), 512);

        Rig normal;
        normal.project.patterns[0] = p;
        normal.start();
        normal.run (2 * 64 * stepSamples);
        expectEquals ((int) normal.player.droppedEvents.load(), 0, "none dropped with normal block sizes");
    }

    void patternTempo()
    {
        beginTest ("a pattern with its own tempo sets it when it starts");
        Rig rig;
        rig.project.patterns[1].bpm = 60.0;
        rig.trig (1, 0);
        rig.trig (1, 1);
        rig.player.requestedPattern = 1;
        rig.start();
        const auto times = onTimes (rig.run (4 * stepSamples));
        expectEquals (rig.tempo.load(), 60.0);
        expect (times.size() == 2 && times[1] == 2 * stepSamples, "steps twice as long at 60 BPM");
    }

    void notesFollowRangeAndScale()
    {
        beginTest ("notes stay within C0 to C7 and follow the scale switch");
        Rig rig;
        rig.project.patterns[0].length = 3;
        rig.trig (0, 0, 120);
        rig.trig (0, 1, 10);
        rig.trig (0, 2, 106); // A#6
        rig.scale = (int) notes::Scale::whiteKeys;
        rig.start();
        const auto ons = onsOnly (rig.run (3 * stepSamples));
        expect (ons.size() == 3 && ons[0].note == 108 && ons[1].note == 24 && ons[2].note == 105, describe (ons));
    }

    void stopEndsHeldNote()
    {
        beginTest ("stop ends a held note and clears the playhead");
        Rig rig;
        rig.trig (0, 0).length = infinite;
        rig.start();
        rig.run (stepSamples * 3);
        expectEquals (rig.player.getCurrentStep(), 2);
        auto midi = testutil::presizedMidiBuffer();
        rig.player.stop (midi, 1);
        expectEquals (midi.getNumEvents(), 1);
        expectEquals (rig.player.getCurrentStep(), -1);
    }

    void editIsHeardNextBlock()
    {
        beginTest ("an edit made while playing is heard from the next block");
        Rig rig;
        rig.trig (0, 0);
        rig.start();
        rig.run (stepSamples);
        rig.trig (0, 4, 67);
        rig.player.setProject (rig.project);
        const auto ons = onsOnly (rig.run (4 * stepSamples));
        expect (ons.size() == 1 && ons[0] == Note { .at = 24000, .on = true, .note = 67, .velocity = 100 }, describe (ons));
    }
};

//==============================================================================
class SequencerModeTests final : public UnitTest
{
public:
    SequencerModeTests() : UnitTest ("Sequencer modes", "unit") {}

    void runTest() override
    {
        beginTest ("the node plays the Pattern sequencer in pattern mode, with MIDI clock");
        {
            StepSequencer seq;
            seq.prepareToPlay (rate, 512);
            Project project;
            project.patterns[0].trigs[0] = { .on = true, .note = 72, .velocity = 99 };
            seq.patternPlayer().setProject (project);
            seq.mode = (int) StepSequencer::Mode::pattern;
            seq.playing = true;

            AudioBuffer<float> audio (2, 512);
            auto midi = testutil::presizedMidiBuffer();
            seq.processBlock (audio, midi);
            bool sawNote = false, sawClock = false;
            for (const auto meta : midi)
            {
                sawNote |= meta.getMessage().isNoteOn() && meta.getMessage().getNoteNumber() == 72;
                sawClock |= meta.getMessage().isMidiClock();
            }
            expect (sawNote, "the pattern's note 72");
            expect (sawClock, "a clock tick");
        }

        beginTest ("switching mode while playing ends the old note and starts the other sequencer on the next beat");
        {
            StepSequencer seq;
            seq.prepareToPlay (rate, 512);
            Project project;
            project.patterns[0].trigs[0] = { .on = true, .note = 72, .velocity = 99, .length = infinite };
            seq.patternPlayer().setProject (project);
            seq.mode = (int) StepSequencer::Mode::pattern;
            seq.playing = true;

            AudioBuffer<float> audio (2, 512);
            auto midi = testutil::presizedMidiBuffer();
            seq.processBlock (audio, midi);
            seq.mode = (int) StepSequencer::Mode::simple; // part-way through beat 1

            int64 endedPattern = -1, startedSimple = -1;
            for (int64 blockStart = 512; blockStart < (int64) rate; blockStart += 512)
            {
                midi.clear();
                seq.processBlock (audio, midi);
                for (const auto meta : midi)
                {
                    const auto m = meta.getMessage();
                    if (m.isNoteOff() && m.getNoteNumber() == 72 && endedPattern < 0)
                        endedPattern = blockStart + meta.samplePosition;
                    if (m.isNoteOn() && m.getNoteNumber() == simple::Sequence().steps[0].note && startedSimple < 0)
                        startedSimple = blockStart + meta.samplePosition;
                }
            }
            const auto beat = (int64) (rate / 2.0); // at 120 BPM
            expectEquals ((int) endedPattern, (int) beat, "the pattern's note ends on beat 2");
            expectEquals ((int) startedSimple, (int) beat, "and Simple step 1 starts there");
        }

        beginTest ("the session keeps the mode, the chosen pattern and the patterns");
        {
            const auto dir = testutil::freshDir ("pattern-session");
            HostEngine::Options options;
            options.dataDir = dir;
            options.openAudioDevice = false;
            {
                HostEngine engine (options);
                engine.sequencer().mode = (int) StepSequencer::Mode::pattern;
                engine.sequencer().patternPlayer().requestedPattern = 21;
                engine.patternProject().patterns[21].trigs[5] = { .on = true, .note = 99, .velocity = 44 };
                engine.patternProject().chain = { 21, 3 };
                engine.patternsChanged();
                engine.saveSession();
            }
            {
                HostEngine engine (options);
                engine.restoreSession();
                expectEquals (engine.sequencer().mode.load(), (int) StepSequencer::Mode::pattern);
                expectEquals (engine.sequencer().patternPlayer().requestedPattern.load(), 21);
                expect (engine.patternProject().patterns[21].trigs[5].on && engine.patternProject().patterns[21].trigs[5].note == 99);
                expect (engine.patternProject().chain == std::vector<int> { 21, 3 });
            }
        }
    }
};

namespace
{
    PatternDataTests patternDataTests;
    PatternPlayerTests patternPlayerTests;
    SequencerModeTests sequencerModeTests;
}
