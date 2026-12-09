# MiniHost

A small Linux plugin host. It plays one synth through up to five effects, driven by a
simple 16-step sequencer or a more complex pattern sequencer, both inspired by popular
hardware sequencers. It hosts VST3 and LV2 plugins and is built with JUCE 8.

```
sequencer      --MIDI--> synth -> FX 1 -> FX 2 -> FX 3 -> FX 4 -> FX 5 -> audio out
MIDI keyboard  --MIDI--^
```

## Build

Install the build tools and libraries once (Ubuntu or Debian):

```bash
sudo apt install cmake ninja-build libasound2-dev libjack-jackd2-dev libfreetype-dev libfontconfig1-dev libx11-dev libxrandr-dev libxinerama-dev libxcursor-dev libxext-dev libgtk-3-dev
```

MiniHost needs CMake 3.25 or newer and a C++20 compiler. It's built and tested with
GCC 15 and Clang 21.

JUCE 8.0.15 lives in `external/JUCE`. If that folder is missing:

```bash
git clone --depth 1 --branch 8.0.15 https://github.com/juce-framework/JUCE.git external/JUCE
```

Build and start:

```bash
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
./build/MiniHost_artefacts/Release/MiniHost
```

If [ccache](https://ccache.dev) is installed, compiles go through it, so files that compile the
same as in an earlier build come from its cache. To let build folders share it, so a new folder
with the same settings doesn't compile JUCE again, run `ccache --set-config base_dir=$HOME` once.
`-DMINIHOST_CCACHE=OFF` turns ccache off.

Our files share JUCE's headers precompiled, which halves the time to rebuild after a change
to a header many files include. `-DMINIHOST_PCH=OFF` turns that off; the `clang` preset does,
for clang-tidy.

## Use

1. Click **Scan plugins**. The window stays usable while it runs, and the status bar shows
   progress. The first scan takes under a minute; later scans only test new plugins.
2. Click the **Synth** row and choose a synth. Click an **FX** row to add an effect.
3. Press **Play** or Space. In the Simple sequencer, click a step number to turn its note
   on or off, and drag a knob to change its note, or double-click the value and type, for
   example `C3` or `60`. Both sequencers are described below.
4. **Edit** opens a plugin's own window, or a panel of sliders if it has none.
5. **Audio setup** picks the output device. On a typical desktop PipeWire provides both
   ALSA and JACK. You can enable a MIDI keyboard there too; it plays the synth through
   the sequencer, so it can be recorded.

When you quit, MiniHost saves both sequencers' notes, which sequencer is active, the
selected pattern and chain, the live and program change settings, and the plugins with
their settings. It restores them when you start it again. A session saved by
MiniHost 1.0.0 opens too, in the Simple sequencer and with every pattern empty.

### Simple sequencer

Up to 16 steps in two rows of eight. Each step has a note, a velocity, a gate length and
three switches. A line under each step shows the values its knob doesn't.

- **Knobs** chooses what the step knobs set: **Note**, **Velocity**, or **Gate**, how much of
  the step the note is held for, from 5% to 100%.
- **Buttons** chooses what the step buttons do:
  - **On** turns the note on or off. A step that's off is a rest: it keeps its time.
  - **Skip** leaves a step out, as if it weren't there, or brings it back. A skipped
    step's button is lit.
  - **Slide** holds the note into the next note played, so a synth set to legato or
    portamento glides. A slide onto the same note holds it instead of playing it again.
  - **Jump** makes the step clicked the next one played, on the next step boundary, so the
    timing holds. While stopped, Play starts from it.
- **Length** sets how many steps play, from step 1. Steps past it are dimmed.
- **Direction**: **Forward**, **Reverse**, **Ping-pong** (the end steps play once),
  **Alternate** (steps 1, 9, 2, 10 and so on, interleaving the two halves of the length)
  or **Random** among the active steps.
- **Step** sets each step's length: **1/4**, **1/8** or **1/16** of a note.
- **Reset** turns every step on and removes the skips and the slides. Notes, velocities
  and gate lengths stay.

A session from MiniHost 1.x or 2.0 opens as eight steps, each held for the old global gate,
with no skips or slides.

### Pattern sequencer

The button left of **Notes** switches between the **Simple sequencer** (16 steps) and
the **Pattern sequencer**. Both keep their notes when you switch. If you switch while
playing, the other sequencer takes over on the next beat, from its first step. The Pattern sequencer plays one
track on the synth and sends it notes, velocities, note lengths and clock, nothing else.

- **Patterns:** 96 of them, in banks **A** to **F** with **1** to **16** in each. Choosing a
  pattern while playing queues it: it starts when the current pattern ends, or after
  **Change** steps if set ("Off" means the pattern's length). The line at the right shows
  the playing pattern, its pass, and the queued pattern.
- **Program change:** a MIDI controller can choose patterns too. Program change 0 to 95
  selects A01 to F16, queued the same way. The **PC** menu at the end of the pattern row
  picks the MIDI channel it listens on (any, by default), or turns it off so program
  changes go to the synth instead.
- **Chains:** turn **Build** on and click patterns in the order they should play (up to 64),
  then turn it off. The chain plays in turn and loops, starting at the next change point if
  MiniHost is already playing; the playing pattern is shown in brackets. Choosing a pattern
  by hand or by program change ends the chain, and **Clear** empties it.
- **Pattern settings:**
  - up to 64 **Steps** in pages of 16; making a pattern longer copies its pages, and pages past its length can't be opened;
  - **Speed** from 1/8x to 2x of the tempo;
  - **Tempo**: the tempo the pattern sets when it starts, to one decimal place ("Same" keeps the current one);
  - **Swing**, from 50 to 80%;
  - **Chance**, from 0 to 100%, for trigs without a condition.
- **Steps:** click an empty step to add a trig, click a trig to select it, and click the
  selected trig again to remove it. A new trig takes the note and velocity of the trig
  selected before it. The playhead runs along the top of the grid, and the page being
  played is marked. The selected step's settings sit below the grid:
  - **Note** (C0 to C7), **Vel**, and **Length**: 1/8 step to 128 steps, or infinite, which holds until the next note;
  - **Nudge**, for micro-timing in 1/24ths of a step;
  - **Condition**:
    - Fill or Not fill;
    - Previous or Not previous, which follows the last condition on the track, not counting other Previous conditions;
    - First or Not first, for the pattern's first pass;
    - a percentage chance;
    - A:B, which plays on pass A of every B.
    A condition overrides **Chance**.
  - **Retrig**, with rate (1/1 to 1/80, including triplet rates), length, and velocity fade.
- **Fill** turns Fill mode on while held; **Latch** keeps it on.

### Editing patterns

The **Edit** row under the pattern settings copies, pastes and clears:

- The three buttons after **Edit** choose what **Copy** and **Clear** act on: the selected
  steps, the page shown, or the whole pattern. They follow what you click last: a step,
  a page or a pattern. Shift-click steps to select several.
- **Copy** (Ctrl+C) puts it on the clipboard, which holds one thing at a time; the text
  next to the buttons shows what's on it. **Paste** (Ctrl+V) puts it back where that kind of
  thing goes: a pattern into the pattern being edited, a page into the page shown, or
  steps starting at the selected step, spaced as they were.
- **Clear** (Delete) removes trigs. Clearing a pattern keeps its settings, such as its
  length and swing.
- **Temp save** keeps the pattern as it is now, without writing anything to disk, and
  **Reload** brings that back. A pattern without a temp save reloads as it was when
  MiniHost started.
- Pressing **Paste**, **Clear** or **Reload** again straight away undoes it. The button says
  **Undo** while it can.

### Playing live

The two rows under the sequencer switch:

- **Keys** plays the synth from the computer keyboard, laid out like a piano:
  `Z S X D C V G B H N J M ,` is C3 to C4 and `Q 2 W 3 E R 5 T 6 Y 7 U I` is C4 to C5.
  **Transpose** moves it by up to four octaves either way. Holding a key holds the note.
  Buttons don't take the keyboard away, so you can click and carry on playing; Space is
  still Play.
- **Record** (Pattern sequencer only) writes what you play, from the computer keyboard or
  a MIDI keyboard, into the playing pattern: each note lands on the nearest step with its
  velocity, its timing offset as nudge, and the length you held it for. Further passes add
  to the pattern. **Rec on grid** records without the nudge.
- **Count-in** counts one bar on the click before a recording starts; notes played while
  counting in aren't recorded.
- **Quantize** and **Apply** pull the edited pattern's trigs toward the steps: 100% puts
  them exactly on the grid, 50% halves their nudge.
- **Click** turns on the metronome, with its **Volume** and the **Beats** per bar. The
  first beat of each bar is higher and louder. Beats per bar is also the count-in's length
  and the time signature plugins see.
- **Tap tempo**: tap four times or more on the beat; a pause of two seconds starts again.
  It sets a whole number of BPM.

### Tempo sync

The **BPM** box takes one decimal place, such as 92.5, typed in; - and + step by whole BPM.
Plugins get the tempo, the time signature (Beats per bar over 4), the position in beats
and bars, and whether MiniHost is playing, so tempo-synced delays, LFOs and arpeggiators
follow the BPM control. Beat 1 is where step 1 starts. The synth also receives MIDI
Start, Stop and Clock (24 ticks per beat), timed to the sample like the notes; turn **Clock**
off in the live panel to stop sending them, and the choice is saved with the session. A tempo
change takes effect at the start of the next audio block, for the steps, the clock and the
play head together, so they stay on the same beat. When a pattern sets its own tempo, the
BPM control changes with it.

### Notes and scales

The Simple sequencer's notes go from C0 to C5, the Pattern sequencer's from C0 to C7.
MiniHost names notes with middle C (MIDI 60) as C3.

The **Notes** box chooses **Chromatic** (all 12 notes), **C major / A minor**, which share
the seven white keys, or **C minor** (C D E♭ F G A♭ B♭). It applies to both sequencers.
In a scale:

- turning a note control or typing a note only lands on notes in the scale;
- a step you set to a note outside the scale keeps it, but plays the nearest note below in
  the scale. It shows the note it plays in amber: on the knob in the Simple sequencer, on
  the grid and in the Note box in the Pattern sequencer. Its tooltip names the note you
  set, and a line next to the Notes box lists the steps that play another note;
- switching back to Chromatic plays your notes as entered again.

## How MiniHost protects itself from broken plugins

Some plugins crash, hang or produce invalid audio. On the test machine about 30 of 680
installed plugins did. MiniHost keeps them from taking it down:

- **Scanning.** Each VST3 file is opened by a separate helper process. If the helper
  crashes or doesn't answer within 30 seconds, only the helper is lost and the file is
  blacklisted. LV2 plugins are read from their metadata without loading their code.
- **Test run.** Every new plugin is then run in a helper process before MiniHost offers
  it, with one helper per CPU core working side by side. Each plugin gets about a second
  of notes or a tone, twice, at different settings, with its saved state written and read
  back. A plugin that crashes, hangs or outputs NaN is **rejected**, along with the other
  plugins in the same file. **Plugin list** shows what was rejected and why, and can have
  them tested again on the next scan.
- **While playing.** Each slot is followed by a guard that replaces NaN or infinite
  samples with silence, so one bad sample can't silence a delay or reverb further down
  the chain. If a plugin produces any, its row turns amber and the status bar names it.

A plugin can still crash during normal use in a way no test run caught. If that happens,
the log shows which one.

## When something goes wrong

Everything is logged to `~/.config/MiniHost/minihost.log`. When reporting a problem, send
the end of that file. It records:

- the audio devices found, and when the device starts, stops or reports an error;
- every button you press and value you change. Edits on the pattern screen are logged as
  before and after values once they settle, for example
  `A01 step 13: note C3 -> G3, velocity 100 -> 55`, so a slider drag is one line;
- each time the playing pattern changes, and any notes dropped because too many fell in
  one audio block;
- every plugin scanned and test-run, including the helper processes' own output;
- how long each plugin took to load, with a warning when it's over a second (the window
  can't respond while a VST3 plugin loads), its channels, and how the chain is connected;
- a heartbeat every 2 seconds while playing:
  - audio callbacks, output level, dropouts (xruns) and invalid samples;
  - the current step, notes sent, tempo and scale;
  - which sequencer and pattern is playing;
- `UI stall` when the window stops responding for 1.5 seconds, with what MiniHost was
  doing at the time;
- `FATAL` with a stack trace if MiniHost crashes.

## Tests

```bash
cd build
ctest --output-on-failure --stop-on-failure
```

The four suites take about four minutes together. The GUI test opens a
MiniHost window for about a minute. That window ignores your mouse and keyboard, so you
can keep working.

Most of that time goes on scanning every installed plugin. Once a full run has saved its
plugin lists (`last-full-scan.xml` in each suite's folder under `build/test-output`), a
quick run reuses them and skips the scanner's own tests, which brings the four suites
down to about a minute and a half:

```bash
MINIHOST_QUICK_TESTS=1 ctest --output-on-failure --stop-on-failure
```

A quick run scans anyway if no list is saved yet, or if anything in a plugin folder (the
usual ones, and those in `VST3_PATH` and `LV2_PATH`) changed after the list was saved. A
suite saves its list only when its own scan checks passed. Because a quick run leaves
checks out, ctest shows `integration` and `gui_e2e` as "Skipped" when they pass, never as
"Passed". Run the full suites before a release, and after changing the scanner or plugin
loading.

| Suite | What it covers |
|---|---|
| `unit` | Both sequencers, the transport, sessions and the lock-free hand-overs, with no audio device |
| `integration` | Real plugins: scanning, loading, playing, sessions |
| `gui_e2e` | A real window, audio device and plugins, driven as a user would |
| `app_smoke` | The `MiniHost` program itself, started and stopped from a script |

**unit**
- Timing: both sequencers' notes and MIDI clock are identical at every buffer size, and a
  tempo change, a new step length or a switch of sequencer keeps the steps, the clock and
  the play head on one beat.
- Simple sequencer: each direction's order over several passes, with odd lengths and
  skipped steps; rests, gate lengths to the exact sample, slides, and slides onto the same note; quarter, eighth
  and sixteenth steps; jumps, and Play from a chosen step; velocities, gate lengths and
  tempo kept in range; no stuck notes through random edits, jumps, scale changes and Stop;
  the starter sequence; sessions that read back as saved and repair values out of range.
- Pattern sequencer: nudge, swing, speed, lengths, retrigs, chance, every trig condition,
  Fill, queued patterns, change length, chains (including one built while playing) and
  pattern tempo; notes that don't fit in a block are counted.
- Live playing: live notes pass through, and survive Stop; recording places notes on their
  steps with nudge, velocity and held length, with and without Rec on grid, overdubs on
  later passes and never writes the Simple sequencer; the count-in delays the first
  recorded note by exactly one bar; the click, quantize, tap tempo and the computer
  keyboard work.
- Editing: copy, paste and clear on steps, pages and patterns, undo by repeating, and temp
  save and reload; program change selects patterns exactly at the change point.
- Tempo: decimal tempos are shown, typed, stepped, saved and timed exactly; the MIDI
  clock, both sequencers' steps and the play head plugins read keep their beat count
  through tempo changes, including one during the count-in; the beat grid converts
  beats and samples exactly and clamps a tempo that isn't a number.
- Stop: the sequencer's note-offs, All Notes Off and MIDI Stop go out in that order at the
  first sample, before any live note.
- Threads and sessions: the lock-free hand-overs keep their data whole and in order with
  two threads hammering them; sessions save and load, damaged values are repaired, and a
  session saved by MiniHost 1.0.0 opens and plays, then saves in the v2 format.
- This README lists every source file, command-line option and note range.

**integration**
- The scanner survives plugins built to crash and to hang (`Tests/fixtures`), and the test
  run rejects LV2 plugins built to crash, hang and output NaN.
- Every installed plugin that passes loads and plays without invalid output; a NaN plugin is
  contained in its slot; a synth with five effects plays.
- Both sequencers play a real synth: a 16-step Simple sequence with slides and ping-pong, a
  chain of patterns, and steps copied into another pattern and chosen by program change.
- Sessions restore, including one saved by MiniHost 1.0.0 with its plugins and settings.
- Scan results are saved the moment a scan finishes, and parallel test runs give the same
  verdicts as one at a time.

**gui_e2e**
- Scanning doesn't block the window, and the UI never stalls.
- Play moves the playhead through every step, checked on screen, and makes sound.
- The Simple sequencer's knob and button selectors, gate per step, slides, skips, length,
  direction, step length, a jump while playing and Reset; the three scales and their amber
  markers.
- The Pattern sequencer's screen: trigs from the grid, step editing, a pattern queued while
  playing, and a chain that then plays.
- A phrase on the computer keyboard is recorded with count-in and click, then quantized;
  tap tempo sets the BPM; copy, paste, undo, clear, temp save and reload work through the
  edit row and the shortcuts; a program change switches the pattern; a typed decimal tempo
  is used. Each is checked in the log too.

**app_smoke**
- The program starts, logs the version it was built as, quits cleanly and restores its
  session.
- It plays a session with real plugins, a 16-step Simple sequence, and a session saved by
  MiniHost 1.0.0, which it then saves in the v2 format and opens again.

The MiniHost 1.0.0 session in the integration and smoke tests uses Nekobi, from
`dpf-plugins`, and ZamDelay and ZamComp, from `zam-plugins`. Without them the integration
test fails. The smoke test loads them from the paths saved in the session, under
`/usr/lib/vst3`. If they aren't there, or the GUI test hasn't left its session, it skips
those runs and ctest reports the smoke test as skipped, not passed.

To run one suite and see every check:

```bash
./build/MiniHostTests_artefacts/Release/MiniHostTests --category unit
```

Logs from test runs are in `build/test-output/<suite>/tests.log`. The GUI test also saves
screenshots of the window with the Simple sequencer, the Pattern sequencer, live recording
and pattern editing, to
`build/test-output/gui/`. A test section that runs past 240 seconds, or a UI frozen for 30
seconds in the GUI test, stops the run with a `FATAL` line naming where it got stuck,
instead of waiting for ctest's timeout.

### Checks

CMake presets build MiniHost in its own folder for each kind of check, and run the
tests that apply:

```bash
cmake --workflow --preset clang      # Clang, clang-tidy, cppcheck and codespell
cmake --workflow --preset asan       # AddressSanitizer and UndefinedBehaviorSanitizer
cmake --workflow --preset tsan       # ThreadSanitizer
cmake --workflow --preset rtsan      # RealtimeSanitizer: no allocation or lock on the audio thread
cmake --workflow --preset coverage   # line coverage, written to build-cov/coverage/index.html
```

They need `clang`, `clang-tidy`, `cppcheck`, `codespell` and `gcovr`, and for
RealtimeSanitizer `libclang-rt-21-dev`. [docs/coding-standards.md](docs/coding-standards.md)
says what each one checks.

The `asan` and `coverage` presets set `MINIHOST_KNOWN_GOOD_PLUGINS_ONLY`, so the integration
tests that would try every installed plugin try only the few they prefer. Those checks are
about MiniHost's code, and a third-party plugin's own crash or leak would fail them.
Under `asan`, only the unit suite checks for leaks: it loads no plugins, so any leak it finds
is MiniHost's, while plugins leak at exit in ways LeakSanitizer can't attribute.

## Code

| Path | What it does |
|---|---|
| `Source/StepSequencer.*` | The sequencer node: MIDI clock, Play and Stop; hands notes over to the active player |
| `Source/SimpleSequence.*` | The Simple sequencer's data: steps, length, direction, step length, the step order, save and load |
| `Source/SimplePlayer.*` | Plays the Simple sequencer on the audio thread: rests, skips, gate lengths, slides and jumps |
| `Source/SimpleView.*` | The Simple sequencer's screen |
| `Source/Pattern.*` | The Pattern sequencer's data: trigs, patterns, chains, conditions, save and load |
| `Source/PatternPlayer.*` | Plays patterns on the audio thread, timed to the sample |
| `Source/PatternView.*` | The Pattern sequencer's screen |
| `Source/PatternEditor.*` | Copy, paste, clear, temp save and reload for patterns, with undo by repeating |
| `Source/Tempo.h` | The tempo range, 20 to 300 BPM, used everywhere |
| `Source/BeatGrid.h` | Counts beats since Play, so the clock and the steps share one grid through tempo changes |
| `Source/SessionValues.h` | Reads numbers from a saved session safely: out of range is clamped, not a number gives the default |
| `Source/TempoSlider.h` | The tempo control: decimals typed in, whole BPM steps, "Same" for a pattern |
| `Source/NotePlayer.h` | The interface both sequencers implement |
| `Source/SnapshotSlot.h` | Hands edits over to the audio thread without locks |
| `Source/Transport.h` | The play head plugins read: tempo, time signature, beat position, play state; owns the count-in |
| `Source/TransportControls.h` | The settings the transport reads: Play, the tempo and Rec |
| `Source/Timeline.h` | What the sequencer asks the transport: Play and the tempo for this block, and how long until playback starts |
| `Source/Metronome.h` | The click, a graph node mixed into the output |
| `Source/LiveRecorder.h` | Places notes played while recording, and hands them to the message thread without locks |
| `Source/ComputerKeyboard.*` | Plays notes from the computer keyboard |
| `Source/KeyboardQueue.h` | Hands the computer keyboard's notes to the audio thread without locks |
| `Source/LivePanel.*` | The live controls: Record, Count-in, Keys, Quantize, Click, Tap tempo |
| `Source/TapTempo.h` | Tap tempo |
| `Source/Notes.h` | Note names, the two note ranges (C0 to C5 and C0 to C7) and the scales |
| `Source/NoteKnob.h` | The note control both sequencers use, which skips notes outside the scale |
| `Source/Palette.h` | The colours the screens share |
| `Source/HostEngine.*` | Audio device, plugin chain, plugin loading, scanning, session, heartbeat log |
| `Source/SampleGuard.h` | Replaces NaN and infinite samples after each plugin |
| `Source/Realtime.h` | `MINIHOST_NONBLOCKING`, which marks the audio thread's functions for RealtimeSanitizer |
| `Source/PluginScanner.*` | Helper-process VST3 scanning, LV2 metadata, the background scan |
| `Source/PluginValidator.*` | The test run in helper processes, and the rejected list |
| `Source/MainComponent.*` | The main window |
| `Source/PluginListView.*` | The plugin list window |
| `Source/ToolWindow.h` | Window used for plugin editors, the plugin list and audio setup |
| `Source/Log.*` | Logging, the crash handler and the UI stall watchdog |
| `Source/Main.cpp` | Program entry, command-line options |
| `Tests/` | Test suites, deliberately broken plugins, a session saved by MiniHost 1.0.0, and the smoke test script |
| `docs/coding-standards.md` | The rules the code, tests and documents follow, and the checks that enforce them |
| `docs/v2-sequencer-plan.md` | The plan the Pattern sequencer was built to, in three phases |

Command-line options, mainly for testing: `--data-dir <dir>` keeps settings, session and log
in another folder, `--autoplay` presses Play after 1.5 seconds, and `--quit-after <seconds>`
quits by itself.

## Plugins to try

- Synths: Nekobi and Kars, from `sudo apt install dpf-plugins`. Vital and Surge XT later.
- Effects: the ZAM plugins (`zam-plugins`): ZamDelay, ZamVerb, ZamCompX2 and ZaMaximX2,
  a limiter. ZamEQ2 outputs NaN on this machine, so MiniHost rejects it.

## License

MiniHost is licensed under the GNU Affero General Public License v3 (see `LICENSE`),
because it's built on the free (AGPLv3) edition of JUCE.
