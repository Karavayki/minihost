# MiniHost v2: the pattern sequencer

Status: all three phases are built, and released as v2.0.0.

## Goal

A switch in MiniHost between the **Simple** sequencer (8 steps then, 16 since) and a **Pattern**
sequencer inspired by popular hardware sequencers, on **one track** driving the one synth.
Switching keeps both sequencers' data, so you can go back and forth.

## Constraints

- **One track.** MiniHost keeps one synth and one sequencer track. More tracks may come
  later, but nothing is built for them now beyond keeping the design clean.
- **Notes, not sound design.** The sequencer sends the synth only note on and off,
  velocity and note length, plus MIDI clock and the plugin play head as in v1. It doesn't
  touch plugin parameters. So these features are left out:
  - parameter locks (except note, velocity and length, which are just trig data);
  - lock trigs;
  - preset and machine locks;
  - LFOs;
  - track sound parameters.
- **Note range C0 to C7** (MIDI 24 to 108, middle C = C3), with the Chromatic and
  C major / A minor switch from v1. The Simple sequencer keeps C0 to C5.

## Features

**Pattern**
- 6 banks × 16 patterns. Choosing a pattern while playing queues it to start when the
  current one ends.
- Chains of up to 64 patterns, looping.
- Up to 64 steps, in pages of 16.
- Speed 1/8×, 1/4×, 1/2×, 3/4×, 1×, 3/2× or 2× of the tempo, for 32nd notes, triplets and so on.
- Change length (CHG): how long a pattern plays before a queued one takes over.
- Tempo per pattern, with tap tempo and decimal BPM.
- Temporary save and reload; copy, paste and clear for patterns, pages and trigs.

**Trigs** (per step)
- Note, velocity, and length from 1/8 step to 128 steps, or infinite.
- Micro-timing: nudge ahead of or behind the beat.
- Retrig: rate 1/1 to 1/80 (including triplet rates), length, velocity fade in or out.
- Condition: FILL / not FILL, PRE / not PRE, 1ST / not 1ST, X% and A:B (for example, 2:4
  plays on the 2nd, 6th and 10th pass). NEI needs a second track, so it's left out.
- Track-wide swing (50 to 80%) and chance (0 to 100%). A trig's own condition overrides chance.
- Fill mode, held or latched.

**Recording and playing**
- Grid recording: click steps to add or remove trigs. Select a step to edit it in the step inspector.
- Live recording from a MIDI keyboard or the computer keyboard, with optional
  quantize, and quantize afterwards with a strength control.
- Chromatic mode: play the synth from the keyboard, with transpose (KBT).
- Metronome: volume, time signature, and a one-bar count-in for live recording.

**MIDI**
- Switch patterns with MIDI program change.
- MIDI clock and the plugin play head, as in v1.

## Design

Data and timing are kept apart, and both are tested on their own:

- **Data** (plain structs, no JUCE audio types): `Trig` holds note, velocity, length,
  nudge, condition and retrig. `Pattern` holds trigs, length, speed, change length, swing,
  chance and tempo. `Project` holds the 96 patterns, in six banks, and the chain. These
  serialise to and from the session file and are copied for undo, paste and temporary save.
- **Engine** (audio thread): `PatternPlayer` turns the current `Pattern` into MIDI for one
  block. It handles nudge, swing, retrigs, conditions, fill and pattern changes at the
  right sample. It reads a snapshot of the pattern, swapped in without locks when you
  edit, so the audio thread never waits.
- **Conditions** are small pure functions of the play state (pass count, previous result,
  fill, random), so each can be unit-tested in isolation.
- **Sequencer interface:** `NotePlayer`, which `SimplePlayer` and `PatternPlayer`
  implement. `StepSequencer`, the sequencer node, owns one of each, and the Simple /
  Pattern switch picks which one feeds the synth. MIDI clock,
  the play head and the GUI don't care which one is active.
- **GUI:** a 16-step grid with page buttons and the playhead, a step inspector, pattern,
  bank and chain controls, and the Simple / Pattern switch.

None of this is shaped for multiple tracks. If tracks come later, a project would hold
several patterns per slot and the engine would run one player per track. Nothing above
blocks that.

## How it gets built

Each phase ends with a usable, tested release:

1. **Sequencer core** (built):
   - the data model, `PatternPlayer` and the sequencer interface;
   - steps, pages, length, speed, note, velocity and length;
   - nudge, swing, chance, conditions, fill and retrigs;
   - patterns, queued switching and chains;
   - the switch, the grid and the step inspector;
   - the session format.
2. **Recording and playing** (built): live recording from a MIDI or the computer keyboard, on or off the grid; quantize with a strength; chromatic play from the computer keyboard with transpose; a metronome with volume, beats per bar and a one-bar count-in; tap tempo.
3. **Editing and MIDI** (built): copy, paste and clear for patterns, pages and steps, with
   undo by repeating; temporary save and reload; MIDI program change in, on a chosen
   channel (out is left out: it would change the synth's preset, against the constraints);
   decimal BPM, which the features list asked for and no phase had claimed.

Tests carry on as in v1:
- unit tests for timing at every buffer size, every condition, retrig and nudge timing, and save and load;
- an integration test that plays patterns through a real synth;
- GUI tests that drive the real grid and inspector;
- the app smoke test.
