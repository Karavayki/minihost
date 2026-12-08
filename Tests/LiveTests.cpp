// Unit tests for playing live: recording, quantize, the computer keyboard, the click,
// the count-in and tap tempo. No plugins and no audio device; the engine runs offline.
#include "TestHelpers.h"
#include "HostEngine.h"
#include "ComputerKeyboard.h"
#include "Metronome.h"
#include "TapTempo.h"
#include "LiveRecorder.h"
#include "KeyboardQueue.h"
#include "PatternPlayer.h"
#include "StepSequencer.h"
#include "Transport.h"
#include <thread>

using namespace juce;

namespace
{
    constexpr double rate = 48000.0;
    constexpr int stepSamples = 6000;   // a 16th at 120 BPM and 48 kHz
    constexpr int barSamples = 96000;   // four beats
    constexpr int block = 512;

    HostEngine::Options offlineIn (const String& name)
    {
        HostEngine::Options o;
        o.dataDir = testutil::freshDir (name);
        o.openAudioDevice = false;
        return o;
    }

    // Plays the engine for `samples`, feeding in `live` events at their absolute sample
    // positions, as a MIDI keyboard would. Returns the loudest output sample.
    float play (HostEngine& engine, int64& clock, int64 samples, const std::vector<std::pair<int64, MidiMessage>>& live = {})
    {
        AudioBuffer<float> buffer (2, block);
        float peak = 0.0f;
        for (const int64 end = clock + samples; clock < end; clock += block)
        {
            MidiBuffer in;
            for (const auto& [at, m] : live)
                if (at >= clock && at < clock + block)
                    in.addEvent (m, (int) (at - clock));
            buffer.clear();
            engine.renderOffline (buffer, in);
            peak = jmax (peak, buffer.getMagnitude (0, block));
        }
        return peak;
    }

    void startRecording (HostEngine& engine)
    {
        auto& seq = engine.sequencer();
        seq.mode = (int) StepSequencer::Mode::pattern;
        seq.bpm = 120.0;
        seq.recording = true;
        seq.playing = true;
    }

    const pattern::Pattern& firstPattern (HostEngine& engine) { return engine.patternProject().patterns[0]; }

    MidiMessage on (int note, int velocity = 100) { return MidiMessage::noteOn (1, note, (uint8) velocity); }
    MidiMessage off (int note)                    { return MidiMessage::noteOff (1, note); }

    // Each event's sample position and note number
    std::vector<std::pair<int, int>> placed (const MidiBuffer& midi)
    {
        std::vector<std::pair<int, int>> events;
        for (const auto metadata : midi)
            events.emplace_back (metadata.samplePosition, metadata.getMessage().getNoteNumber());
        return events;
    }

    String describe (const MidiBuffer& midi)
    {
        StringArray events;
        for (const auto& [position, note] : placed (midi))
            events.add (String (note) + " at " + String (position));
        return events.joinIntoString (", ");
    }

    // The first sample on the left channel that isn't silent, or -1
    int firstSound (const AudioBuffer<float>& buffer)
    {
        for (int i = 0; i < buffer.getNumSamples(); ++i)
            if (! exactlyEqual (buffer.getSample (0, i), 0.0f))
                return i;
        return -1;
    }
}

//==============================================================================
class LiveTimingTests final : public UnitTest
{
public:
    LiveTimingTests() : UnitTest ("Live timing: tap tempo, placing notes, quantize", "unit") {}

    void runTest() override
    {
        beginTest ("tap tempo needs four taps, averages the gaps, and starts again after a pause");
        {
            TapTempo tap;
            expect (! tap.tap (0).has_value());
            expect (! tap.tap (500).has_value());
            expect (! tap.tap (1000).has_value());
            expectWithinAbsoluteError (tap.tap (1500).value_or (0), 120.0, 0.001);
            expectWithinAbsoluteError (tap.tap (1900).value_or (0), 60000.0 / 475.0, 0.001, "keeps averaging");

            expect (! tap.tap (5000).has_value(), "a 2 s pause starts a new count");
            expectEquals (tap.tapsSoFar(), 1);
            for (const double t : { 5010.0, 5020.0 }) tap.tap (t);
            expectEquals (tap.tap (5030).value_or (0), 300.0, "clamped to 300 BPM");
        }

        beginTest ("a played note lands on the nearest step, with the rest as nudge");
        {
            using pattern::placeNote;
            expect (placeNote (3.0, 16, false) == pattern::Placement { .step = 3, .nudge = 0 });
            expect (placeNote (3.25, 16, false) == pattern::Placement { .step = 3, .nudge = 6 }, "a quarter step late");
            expect (placeNote (3.6, 16, false) == pattern::Placement { .step = 4, .nudge = -10 }, "early for the next step");
            expect (placeNote (3.25, 16, true) == pattern::Placement { .step = 3, .nudge = 0 }, "on the grid when quantizing");
            expect (placeNote (15.8, 16, false) == pattern::Placement { .step = 0, .nudge = -5 }, "just before the loop: step 1, early");
            expect (placeNote (21.0, 16, false) == pattern::Placement { .step = 5, .nudge = 0 }, "the second pass wraps");
        }

        beginTest ("a held note's length is rounded to the nearest length the trig can have");
        {
            expectEquals (pattern::nearestLength (0.9), 1.0);
            expectEquals (pattern::nearestLength (2.2), 2.0);
            expectEquals (pattern::nearestLength (3.8), 4.0);
            expectEquals (pattern::nearestLength (0.1), 0.125);
        }

        beginTest ("notes recorded on the audio thread reach the message thread whole and in order");
        {
            // A second thread records notes, as the audio thread does, while this one takes
            // them, as the engine's timer does. A note that doesn't fit in the queue is
            // counted, never lost silently. The pattern number carries each note's place in
            // the sequence. In a ThreadSanitizer build this also checks the queue for data races.
            constexpr int numNotes = 20000;
            LiveRecorder recorder;
            std::atomic<bool> finished { false };
            std::thread audio ([&]
            {
                for (int i = 0; i < numNotes; ++i)
                    recorder.noteOn (i, 0.0, 16, 60, 1 + i % 127, true);
                finished = true;
            });

            std::vector<LiveRecorder::Note> taken;
            auto take = [&]
            {
                for (const auto& note : recorder.takeAll())
                    taken.push_back (note);
            };
            while (! finished)
                take();
            audio.join();
            take();

            expectEquals ((int) taken.size() + (int) recorder.overflows.load(), numNotes, "every note taken or counted as lost");
            bool inOrder = true, whole = true;
            for (size_t i = 0; i < taken.size(); ++i)
            {
                inOrder = inOrder && (i == 0 || taken[i].pattern > taken[i - 1].pattern);
                whole = whole && taken[i].note == 60 && taken[i].velocity == 1 + taken[i].pattern % 127;
            }
            expect (inOrder, "notes arrive in the order they were played");
            expect (whole, "every note arrives with its own values");
        }

        beginTest ("quantize pulls nudges toward the grid by its strength");
        {
            pattern::Pattern p;
            p.trigs[0].nudge = 12; p.trigs[1].nudge = -20; p.trigs[2].nudge = 0;
            auto half = p;
            pattern::quantize (half, 50);
            expectEquals (half.trigs[0].nudge, 6);
            expectEquals (half.trigs[1].nudge, -10);
            auto none = p;
            pattern::quantize (none, 0);
            expect (none.trigs == p.trigs, "0% changes nothing");
            pattern::quantize (p, 100);
            for (auto& t : p.trigs) expectEquals (t.nudge, 0);
        }
    }
};

//==============================================================================
class TransportAndClickTests final : public UnitTest
{
public:
    TransportAndClickTests() : UnitTest ("Transport, count-in and click", "unit") {}

    void runTest() override
    {
        beginTest ("the count-in is one bar before the play head starts, only when recording");
        {
            StepSequencer seq;
            Transport transport (seq);
            transport.setSampleRate (rate);
            transport.countIn = true;
            seq.playing = true;

            transport.advance (block);
            expect (! transport.countingIn.load(), "no count-in without Record");
            expectEquals (transport.samplesBeforeStart (block), 0);

            seq.playing = false; transport.advance (block);
            seq.recording = true; seq.playing = true; transport.advance (block);
            expect (transport.countingIn.load());
            expectEquals (transport.samplesBeforeStart (block), block);
            expect (! transport.getPosition()->getIsPlaying(), "plugins see a stopped play head while counting in");
            expectWithinAbsoluteError (*transport.getPosition()->getPpqPosition(), -4.0, 1e-9);

            int64 counted = block;
            while (transport.samplesBeforeStart (block) == block) { transport.advance (block); counted += block; }
            expectEquals (counted + transport.samplesBeforeStart (block), (int64) barSamples + block,
                          "playback starts exactly one bar in, inside a block");
            transport.advance (block);
            expect (transport.getPosition()->getIsPlaying());
            expect (transport.getPosition()->getIsRecording());
        }

        beginTest ("the play head reports the beats per bar");
        {
            StepSequencer seq;
            Transport transport (seq);
            transport.setSampleRate (rate);
            transport.beatsPerBar = 3;
            seq.playing = true;
            transport.advance (block);
            expectEquals (transport.getPosition()->getTimeSignature()->numerator, 3);
        }

        beginTest ("the click sounds on every beat, accented on each bar's first");
        {
            for (const int perBar : { 4, 3 })
            {
                StepSequencer seq;
                Transport transport (seq);
                Metronome click (transport);
                transport.setSampleRate (rate);
                transport.beatsPerBar = perBar;
                click.prepareToPlay (rate, block);
                click.enabled = true;
                seq.playing = true;

                AudioBuffer<float> buffer (2, block);
                auto midi = testutil::presizedMidiBuffer();
                int64 firstSoundAfterBeatOne = -1;
                for (int64 at = 0; at < 2 * barSamples; at += block)
                {
                    transport.advance (block);
                    click.processBlock (buffer, midi);
                    if (at > 12000 && firstSoundAfterBeatOne < 0)
                        if (const int sample = firstSound (buffer); sample >= 0)
                            firstSoundAfterBeatOne = at + sample;
                }
                expectEquals ((int) click.clicks.load(), 8, "eight beats in two 4/4 bars' time");
                expectEquals ((int) click.accents.load(), perBar == 4 ? 2 : 3);
                expect (firstSoundAfterBeatOne >= 24000 && firstSoundAfterBeatOne <= 24001,
                        "beat 2 at sample 24000, got " + String (firstSoundAfterBeatOne));
            }
        }

        countInClicksOnEveryBeat();

        beginTest ("the click is silent when off, and its volume scales it");
        {
            StepSequencer seq;
            Transport transport (seq);
            Metronome click (transport);
            transport.setSampleRate (rate);
            click.prepareToPlay (rate, block);
            seq.playing = true;

            AudioBuffer<float> buffer (2, block);
            auto midi = testutil::presizedMidiBuffer();
            transport.advance (block);
            click.processBlock (buffer, midi);
            expectEquals (buffer.getMagnitude (0, block), 0.0f);

            seq.playing = false; transport.advance (block);
            click.enabled = true; click.volume = 1.0f; seq.playing = true;
            transport.advance (block); click.processBlock (buffer, midi);
            const auto loud = buffer.getMagnitude (0, block);

            seq.playing = false; transport.advance (block);
            click.volume = 0.25f; seq.playing = true;
            transport.advance (block); click.processBlock (buffer, midi);
            expectWithinAbsoluteError (buffer.getMagnitude (0, block), loud * 0.25f, 1e-4f);
        }
    }

private:
    void countInClicksOnEveryBeat()
    {
        beginTest ("a count-in clicks once per beat, starting on the accent, with no extra click before it, at any tempo");
        {
            // At 113 BPM and 48 kHz the bar is 101946.9 samples, rounded up to 101947, so a
            // count-in that began at -101947 samples would begin 0.0000039 beats before -4.
            // Tempos from 20 to 300, two rates, bars of three and four beats.
            std::vector<double> tempos { 37.5, 64.0, 97.0, 113.0, 133.0, 150.25, 199.0 };
            for (int tens = 2; tens <= 30; ++tens)
                tempos.push_back (10.0 * tens);

            int cases = 0, wrong = 0;
            for (const double bpm : tempos)
                for (const double sampleRate : { 44100.0, 48000.0 })
                    for (const int perBar : { 3, 4 })
                    {
                        StepSequencer seq;
                        Transport transport (seq);
                        Metronome click (transport);
                        transport.setSampleRate (sampleRate);
                        transport.countIn = true;
                        transport.beatsPerBar = perBar;
                        click.prepareToPlay (sampleRate, block);
                        click.enabled = true;
                        seq.bpm = bpm;
                        seq.recording = true;
                        seq.playing = true;

                        // Two bars: the count-in, then the first bar after it, less one sample
                        const auto barSamples = (int64) std::llround (perBar * 60.0 / bpm * sampleRate);
                        const int64 total = 2 * barSamples - 1;
                        AudioBuffer<float> buffer (2, block);
                        auto midi = testutil::presizedMidiBuffer();
                        bool firstBlockRight = true;
                        for (int64 done = 0; done < total; done += block)
                        {
                            const int n = (int) jmin ((int64) block, total - done);
                            buffer.setSize (2, n, false, false, true);
                            transport.advance (n);
                            click.processBlock (buffer, midi);
                            if (done == 0)
                                firstBlockRight = click.clicks.load() == 1 && click.accents.load() == 1
                                               && *transport.getPosition()->getBarCount() == -1
                                               && *transport.getPosition()->getPpqPosition() >= -(double) perBar;
                        }

                        ++cases;
                        const bool good = firstBlockRight && (int) click.clicks.load() == 2 * perBar && (int) click.accents.load() == 2;
                        if (! good)
                        {
                            ++wrong;
                            expect (false, String (bpm) + " BPM, " + String (sampleRate) + " Hz, " + String (perBar) + " beats: "
                                               + (firstBlockRight ? "" : "the first block didn't have one accented click in bar -1; ")
                                               + String ((int) click.clicks.load()) + " clicks (expected " + String (2 * perBar) + "), "
                                               + String ((int) click.accents.load()) + " accents (expected 2)");
                        }
                    }
            logMessage ("    " + String (cases) + " combinations, " + String (wrong) + " wrong");
            expectEquals (cases, (int) tempos.size() * 2 * 2, "the grid was run in full");
            expectEquals (wrong, 0, "count-ins with a missing, extra or misplaced click");
        }
    }
};

//==============================================================================
class LiveRecordingTests final : public UnitTest
{
public:
    LiveRecordingTests() : UnitTest ("Live play and recording", "unit") {}

    void runTest() override
    {
        beginTest ("notes from a MIDI keyboard pass through the sequencer, playing or not");
        {
            StepSequencer seq;
            seq.prepareToPlay (rate, block);
            for (const bool playing : { false, true })
            {
                seq.playing = playing;
                AudioBuffer<float> audio (2, block);
                auto midi = testutil::presizedMidiBuffer();
                midi.addEvent (on (64), 100);
                seq.processBlock (audio, midi);
                bool found = false;
                for (const auto meta : midi)
                    found |= meta.getMessage().isNoteOn() && meta.getMessage().getNoteNumber() == 64 && meta.samplePosition == 100;
                expect (found, playing ? "while playing" : "while stopped");
            }
        }

        beginTest ("recording writes notes on their steps, with nudge, velocity and length");
        {
            HostEngine engine (offlineIn ("record-basic"));
            startRecording (engine);
            int64 clock = 0;
            play (engine, clock, barSamples, {
                { 4 * stepSamples, on (62, 90) },              // step 5, on time
                { 4 * stepSamples + 2 * stepSamples, off (62) },
                { 9 * stepSamples + 1500, on (67, 110) },      // step 10, a quarter step late
                { 9 * stepSamples + 1500 + 4 * stepSamples, off (67) },
            });
            engine.applyRecordedNotes();

            const auto& p = firstPattern (engine);
            expect (p.trigs[4].on && p.trigs[4].note == 62 && p.trigs[4].velocity == 90, "step 5 recorded as note 62, velocity 90");
            expectEquals (p.trigs[4].nudge, 0);
            expectEquals (p.trigs[4].length, 2.0);
            expect (p.trigs[9].on && p.trigs[9].note == 67, "step 10 recorded as note 67");
            expectEquals (p.trigs[9].nudge, 6);
            expectEquals (p.trigs[9].length, 4.0);
            int trigsOn = 0;
            for (const auto& t : p.trigs) trigsOn += t.on ? 1 : 0;
            expectEquals (trigsOn, 2, "nothing else recorded");
            expectEquals ((int) engine.sequencer().recorder.overflows.load(), 0);
        }

        beginTest ("Rec on grid records without nudge, and Apply quantizes afterwards");
        {
            HostEngine engine (offlineIn ("record-grid"));
            engine.sequencer().quantizeRecording = true;
            startRecording (engine);
            int64 clock = 0;
            play (engine, clock, stepSamples * 4, { { stepSamples + 1500, on (60) } });
            engine.applyRecordedNotes();
            expect (firstPattern (engine).trigs[1].on);
            expectEquals (firstPattern (engine).trigs[1].nudge, 0);
        }

        noteBeforeAPatternChangeIsRecordedWhereItWasPlayed();

        beginTest ("the second pass overdubs, and recording off records nothing");
        {
            HostEngine engine (offlineIn ("record-overdub"));
            startRecording (engine);
            int64 clock = 0;
            play (engine, clock, 16 * stepSamples, { { 0, on (60) } });
            play (engine, clock, 16 * stepSamples, { { 16 * stepSamples + 8 * stepSamples, on (72) } });
            engine.sequencer().recording = false;
            play (engine, clock, 16 * stepSamples, { { 32 * stepSamples + 12 * stepSamples, on (48) } });
            engine.applyRecordedNotes();
            const auto& p = firstPattern (engine);
            expect (p.trigs[0].on && p.trigs[8].on);
            expect (! p.trigs[12].on);
        }

        beginTest ("with count-in, the click counts one bar and the first note lands on step 1");
        {
            HostEngine engine (offlineIn ("record-countin"));
            engine.transport().countIn = true;
            engine.metronome().enabled = true;
            startRecording (engine);
            int64 clock = 0;
            const auto peak = play (engine, clock, barSamples - block, { { 50000, on (55) } }); // played during the count-in
            expectEquals (engine.sequencer().currentStep.load(), -1, "the sequencer waits for the count-in");
            expect (peak > 0.05f, "the count-in clicks");
            expectEquals ((int) engine.metronome().clicks.load(), 4);
            expectEquals ((int) engine.metronome().accents.load(), 1);

            play (engine, clock, 4 * stepSamples, { { barSamples, on (60) } });
            engine.applyRecordedNotes();
            const auto& p = firstPattern (engine);
            expect (p.trigs[0].on && p.trigs[0].note == 60, "the note on the bar line is step 1");
            expectEquals (p.trigs[0].nudge, 0, "exactly one bar late, not a sample more");
            int trigsOn = 0;
            for (const auto& t : p.trigs) trigsOn += t.on ? 1 : 0;
            expectEquals (trigsOn, 1, "the note played while counting in isn't recorded");
        }

        beginTest ("the Simple sequencer is never recorded into");
        {
            HostEngine engine (offlineIn ("record-simple"));
            startRecording (engine);
            engine.sequencer().mode = (int) StepSequencer::Mode::simple;
            int64 clock = 0;
            play (engine, clock, barSamples, { { 1000, on (60) } });
            engine.applyRecordedNotes();
            expect (firstPattern (engine).isEmpty());
        }
    }

private:
    void noteBeforeAPatternChangeIsRecordedWhereItWasPlayed()
    {
        beginTest ("a note played just before a pattern changes is recorded into the pattern it was played in, at any buffer size");
        {
            // A01 chains to A02 at sample 96000. A key pressed at 95000 and let go at 95500 is
            // 1000 samples early for step 1 of the next loop: A01, step 1, nudge -4.
            std::vector<String> recorded;
            for (const int size : { 512, 4096 })
            {
                StepSequencer seq;
                seq.prepareToPlay (rate, size);
                seq.mode = (int) StepSequencer::Mode::pattern;
                seq.bpm = 120.0;
                seq.recording = true;
                pattern::Project project;
                project.chain = { 0, 1 };
                seq.patternPlayer().setProject (project);
                seq.playing = true;

                AudioBuffer<float> audio (2, size);
                StringArray notes;
                for (int64 at = 0; at < 98304; at += size)
                {
                    auto midi = testutil::presizedMidiBuffer();
                    if (95000 >= at && 95000 < at + size)
                        midi.addEvent (on (70), (int) (95000 - at));
                    if (95500 >= at && 95500 < at + size)
                        midi.addEvent (off (70), (int) (95500 - at));
                    seq.processBlock (audio, midi);
                    for (const auto& n : seq.recorder.takeAll())
                        notes.add (pattern::patternName (n.pattern) + " step " + String (n.step + 1) + " nudge " + String (n.nudge)
                                   + (n.released ? " released, length " + String (n.length) : String()));
                }
                recorded.push_back (notes.joinIntoString ("; "));
            }
            expectEquals (recorded[0], String ("A01 step 1 nudge -4; A01 step 1 nudge 0 released, length 0.125"), "blocks of 512");
            expectEquals (recorded[1], recorded[0], "blocks of 4096 record the same");
        }
    }
};

//==============================================================================
class ComputerKeyboardTests final : public UnitTest
{
public:
    ComputerKeyboardTests() : UnitTest ("Computer keyboard", "unit") {}

    void runTest() override
    {
        beginTest ("the keys are laid out like a piano, two octaves from Z");
        {
            expectEquals (ComputerKeyboard::semitoneOf ('z'), 0);
            expectEquals (ComputerKeyboard::semitoneOf ('s'), 1);
            expectEquals (ComputerKeyboard::semitoneOf (','), 12);
            expectEquals (ComputerKeyboard::semitoneOf ('q'), 12);
            expectEquals (ComputerKeyboard::semitoneOf ('Q'), 12, "caps lock doesn't matter");
            expectEquals (ComputerKeyboard::semitoneOf ('i'), 24);
            expectEquals (ComputerKeyboard::semitoneOf ('a'), -1);
            expectEquals (ComputerKeyboard::semitoneOf (' '), -1, "space stays Play");
        }

        beginTest ("pressed keys play and record notes, moved by the transpose");
        {
            HostEngine engine (offlineIn ("keys-record"));
            ComputerKeyboard keys (engine.sequencer());
            engine.sequencer().keysTranspose = 12;
            startRecording (engine);
            int64 clock = 0;
            play (engine, clock, block);

            expect (keys.press ('z'));
            expect (keys.press ('z'), "holding it again changes nothing");
            play (engine, clock, block);
            expect (keys.release ('z'));
            expect (! keys.release ('z'));
            play (engine, clock, block);
            engine.applyRecordedNotes();

            const auto& t = firstPattern (engine).trigs[0];
            expect (t.on, "recorded on step 1");
            expectEquals (t.note, 72, "Z plays C4 with +12");
        }

        beginTest ("turning Keys off while a key is held ends its note");
        {
            StepSequencer seq;
            seq.prepareToPlay (48000.0, block);
            ComputerKeyboard keys (seq);
            AudioBuffer<float> audio (2, block);
            const auto renderBlocks = [&] (int count)
            {
                std::vector<MidiMessage> sent;
                for (int i = 0; i < count; ++i)
                {
                    auto midi = testutil::presizedMidiBuffer();
                    seq.processBlock (audio, midi);
                    for (const auto meta : midi)
                        sent.push_back (meta.getMessage());
                }
                return sent;
            };

            expect (keys.press ('z'));
            const auto pressed = renderBlocks (4);
            expect (std::ranges::any_of (pressed, [] (const MidiMessage& m) { return m.isNoteOn(); }), "the note started");

            seq.keysEnabled = false; // as the Keys button does, before it releases the keys
            keys.releaseAll();
            const auto released = renderBlocks (4);
            expect (std::ranges::any_of (released, [] (const MidiMessage& m) { return m.isNoteOff(); }), "the note ended");
        }

        beginTest ("with Keys off nothing plays; releaseAll ends every held note");
        {
            HostEngine engine (offlineIn ("keys-off"));
            ComputerKeyboard keys (engine.sequencer());
            engine.sequencer().keysEnabled = false;
            expect (! keys.press ('x'));
            engine.sequencer().keysEnabled = true;
            expect (keys.press ('x'));
            expect (keys.press ('i'));
            keys.releaseAll();
            expect (! keys.release ('x') && ! keys.release ('i'));
        }

        beginTest ("keyboard notes keep their spacing and order, a block late");
        {
            // At 48 kHz a millisecond is 48 samples. Each note goes as far before the end
            // of the block as it is old; a note older than the block goes on its first sample.
            KeyboardQueue queue;
            const double now = 10000.0;
            queue.push (MidiMessage::noteOn (1, 60, (uint8) 100), now - 10.0);
            queue.push (MidiMessage::noteOff (1, 60), now - 5.0);
            queue.push (MidiMessage::noteOn (1, 62, (uint8) 90), now);
            queue.push (MidiMessage::noteOn (1, 64, (uint8) 80), now + 1.0); // a clock running ahead
            auto midi = testutil::presizedMidiBuffer();
            queue.popInto (midi, 512, rate, now);
            expect (placed (midi) == std::vector<std::pair<int, int>> { { 32, 60 }, { 272, 60 }, { 511, 62 }, { 511, 64 } },
                    describe (midi));

            midi.clear();
            queue.popInto (midi, 512, rate, now + 20.0);
            expect (midi.isEmpty(), "each note is taken once");

            for (const int note : { 70, 71, 72 })
                queue.push (MidiMessage::noteOn (1, note, (uint8) 100), now - 1000.0 + note);
            queue.popInto (midi, 512, rate, now);
            expect (placed (midi) == std::vector<std::pair<int, int>> { { 0, 70 }, { 0, 71 }, { 0, 72 } }, describe (midi));
        }

        beginTest ("a full keyboard queue counts the notes it drops, and clear forgets the rest");
        {
            KeyboardQueue queue;
            for (int i = 0; i < KeyboardQueue::capacity + 10; ++i)
                queue.push (MidiMessage::noteOn (1, i % 128, (uint8) 100), 0.0);
            expectEquals ((int) queue.dropped.load(), 11, "the queue holds one note fewer than its capacity");

            auto midi = testutil::presizedMidiBuffer();
            queue.popInto (midi, 512, rate, 0.0);
            expectEquals (midi.getNumEvents(), KeyboardQueue::capacity - 1);

            queue.push (MidiMessage::noteOn (1, 60, (uint8) 100), 0.0);
            queue.clear();
            midi.clear();
            queue.popInto (midi, 512, rate, 0.0);
            expect (midi.isEmpty(), "cleared");
        }

        beginTest ("keyboard notes reach the audio thread whole and in order");
        {
            // A second thread takes notes, as the audio thread does, while this one plays
            // them. Each note's number and velocity hold its place in the sequence. In a
            // ThreadSanitizer build this also checks the queue for data races.
            constexpr int numNotes = 16384; // 14 bits: 7 in the note number, 7 in the velocity
            KeyboardQueue queue;
            std::atomic<bool> finished { false };
            std::vector<int> received;
            received.reserve ((size_t) numNotes);

            std::thread audio ([&]
            {
                auto midi = testutil::presizedMidiBuffer();
                auto take = [&]
                {
                    midi.clear();
                    queue.popInto (midi, 512, rate, Time::getMillisecondCounterHiRes());
                    for (const auto metadata : midi)
                    {
                        const auto m = metadata.getMessage();
                        received.push_back (m.getNoteNumber() | (m.getVelocity() << 7));
                    }
                };
                while (! finished)
                    take();
                take();
            });

            for (int i = 0; i < numNotes; ++i)
                queue.push (MidiMessage::noteOn (1, i & 127, (uint8) (i >> 7)), Time::getMillisecondCounterHiRes());
            finished = true;
            audio.join();

            expectEquals ((int) received.size() + (int) queue.dropped.load(), numNotes, "every note taken or counted as dropped");
            expect (std::ranges::is_sorted (received) && std::ranges::adjacent_find (received) == received.end(),
                    "notes arrive in the order played, each once");
        }
    }
};

namespace
{
    LiveTimingTests liveTimingTests;
    TransportAndClickTests transportAndClickTests;
    LiveRecordingTests liveRecordingTests;
    ComputerKeyboardTests computerKeyboardTests;
}
