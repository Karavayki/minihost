# MiniHost

A small Linux plugin host. It plays one synth through up to five effects, driven by a
simple 8-step sequencer or a more complex pattern sequencer, both inspired by popular
hardware sequencers. It hosts VST3 and LV2 plugins and is built with JUCE 8.

```
step sequencer --MIDI--> synth -> FX 1 -> FX 2 -> FX 3 -> FX 4 -> FX 5 -> audio out
MIDI keyboard  --MIDI--^
```

## Build

Install the build tools and libraries once (Ubuntu or Debian):

```bash
sudo apt install cmake ninja-build libasound2-dev libjack-jackd2-dev libfreetype-dev libfontconfig1-dev libx11-dev libxrandr-dev libxinerama-dev libxcursor-dev libxext-dev libgtk-3-dev
```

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

## Use

1. Click **Scan plugins**. The window stays usable while it runs, and the status bar shows
   progress. The first scan takes under a minute; later scans only test new plugins.
2. Click the **Synth** row and choose a synth. Click an **FX** row to add an effect.
3. Press **Play** or Space. Click a step number to turn the step on or off. Drag a knob
   to change a step's note or velocity, or double-click its value and type, for example
   `C3` or `60`.
4. **Edit** opens a plugin's own window, or a panel of sliders if it has none.
5. **Audio setup** picks the output device. On a typical desktop PipeWire provides both
   ALSA and JACK. You can enable a MIDI keyboard there too.

MiniHost saves the pattern, the plugins and their settings when you quit, and restores
them when you start it again.

### Pattern sequencer

The button left of **Notes** switches between the **Simple sequencer** (the 8 knobs) and
the **Pattern sequencer**. Both keep their notes when you switch. The Pattern sequencer
plays one track on the synth and sends it notes, velocities, note lengths and clock,
nothing else.

- **Patterns:** 96 of them, in banks **A** to **F** with **1** to **16** in each. Choosing a
  pattern while playing queues it: it starts when the current pattern ends, or after
  **Change** steps if set. **Add** builds a chain of up to 64 patterns that plays in turn
  and loops; choosing a pattern by hand ends the chain.
- **Pattern settings:** up to 64 **Steps** in pages of 16 (making a pattern longer copies
  its pages), **Speed** from 1/8x to 2x, **Tempo** (a pattern can set its own),
  **Swing** and **Chance**.
- **Steps:** click an empty step to add a trig, click a trig to select it, and click the
  selected trig again to remove it. The selected step's settings sit below the grid:
  - **Note** (C0 to C7), **Vel** and **Length**: 1/8 step to 128 steps, or infinite, which holds until the next note;
  - **Nudge**, for micro-timing in 1/24ths of a step;
  - **Condition**: Fill, Not fill, Previous, Not previous, First, Not first, a percentage
    chance, or A:B, which plays on pass A of every B;
  - **Retrig**, with rate, length and velocity fade.
- **Fill** turns Fill mode on while held; **Latch** keeps it on.

The Chromatic / C major-A minor switch applies to both sequencers. Steps whose sharp is
replaced show their note in amber.

### Tempo sync

Plugins get the tempo, 4/4 time, the position in beats and bars, and whether MiniHost is
playing, so tempo-synced delays, LFOs and arpeggiators follow the BPM control. Beat 1 is
where step 1 starts. The synth also receives MIDI Start, Stop and Clock (24 ticks per
beat), timed to the sample like the notes.

### Notes and scales

Notes go from C0 to C5. MiniHost names notes with middle C (MIDI 60) as C3.

The **Notes** button switches between **Chromatic** (all 12 notes) and
**C major / A minor**, which share the seven white keys. In C major / A minor:

- turning a note knob or typing a note only lands on white keys;
- a step you set to a sharp keeps it, but plays the white key below. Its knob turns
  amber and shows the note it plays, its tooltip names the note you set, and a line
  next to the Notes button lists every step that plays a different note;
- switching back to Chromatic plays your sharps again.

## How MiniHost protects itself from broken plugins

Some plugins crash, hang or produce invalid audio. On the test machine about 30 of 680
installed plugins did. MiniHost keeps them from taking it down:

- **Scanning.** Each VST3 file is opened by a separate helper process. If the helper
  crashes or doesn't answer within 30 seconds, only the helper is lost and the file is
  blacklisted. LV2 plugins are read from their metadata without loading their code.
- **Test run.** Every new plugin is then run in a helper process before MiniHost offers
  it, with one helper per CPU core working side by side: about a second of notes or a tone, twice, at different settings, with its saved
  state written and read back. A plugin that crashes, hangs or outputs NaN is
  **rejected**, along with the other plugins in the same file. **Plugin list** shows
  what was rejected and why, and can have them tested again on the next scan.
- **While playing.** Each slot is followed by a guard that replaces NaN or infinite
  samples with silence, so one bad sample can't silence a delay or reverb further down
  the chain. If a plugin produces any, its row turns amber and the status bar names it.

A plugin can still crash during normal use in a way no test run caught. If that happens,
the log shows which one.

## When something goes wrong

Everything is logged to `~/.config/MiniHost/minihost.log`. When reporting a problem, send
the end of that file. It records:

- the audio devices found, and when the device starts, stops or reports an error;
- every button you press and value you change;
- every plugin scanned and test-run, including the helper processes' own output;
- how long each plugin took to load, its channels, and how the chain is connected;
- a heartbeat every 2 seconds while playing: audio callbacks, output level, dropouts
  (xruns), invalid samples, the current step and notes sent;
- `UI stall` when the window stops responding for 1.5 seconds, with what MiniHost was
  doing at the time;
- `FATAL` with a stack trace if MiniHost crashes.

## Tests

```bash
cd build
ctest --output-on-failure --stop-on-failure
```

The four suites take about seven minutes together. The GUI test opens a MiniHost window
for two or three minutes. That window ignores your mouse and keyboard, so you can keep
working.

| Suite | Checks |
|---|---|
| `unit` | Both sequencers' timing and MIDI clock are identical at every buffer size; the Pattern sequencer's nudge, swing, speed, lengths, retrigs, chance, every trig condition, Fill, queued patterns, chains and pattern tempo play as specified; plugins in the engine see the tempo and beat position, gate and tempo are exact, notes never stick, notes stay within C0 to C5 and in the scale, note names parse, the sample guard works, and sessions save and load |
| `integration` | The scanner survives plugins built to crash and to hang (`Tests/fixtures`), the test run rejects LV2 plugins built to crash, hang and output NaN, every installed plugin that passes loads and plays without invalid output, a NaN plugin is contained in its slot, a synth with five effects plays, sessions restore, scan results are saved the moment a scan finishes, and parallel test runs give the same verdicts as one at a time |
| `gui_e2e` | With a real window, audio device and plugins: scanning doesn't block the window, Play moves the playhead through all eight steps (checked on screen) and makes sound, steps, knobs, tempo, the scale switch and its amber markers, Bypass, Space, and plugin editors all work, and the UI never stalls |
| `app_smoke` | The `MiniHost` program itself starts, quits cleanly, restores its session, and plays a session with real plugins |

To run one suite and see every check:

```bash
./build/MiniHostTests_artefacts/Release/MiniHostTests --category unit
```

Logs from test runs are in `build/test-output/<suite>/tests.log`. A test section that runs
past 240 seconds, or a UI frozen for 30 seconds in the GUI test, stops the run with a
`FATAL` line naming where it got stuck, instead of waiting for ctest's timeout.

## Code

| Path | What it does |
|---|---|
| `Source/StepSequencer.h` | The sequencer node: MIDI clock, Play and Stop, and the Simple sequencer; hands notes over to the active player |
| `Source/Pattern.*` | The Pattern sequencer's data: trigs, patterns, chains, conditions, save and load |
| `Source/PatternPlayer.*` | Plays patterns on the audio thread, timed to the sample |
| `Source/PatternView.*` | The Pattern sequencer's screen |
| `Source/NotePlayer.h`, `Source/SnapshotSlot.h` | The player interface, and the lock-free hand-over of edits to the audio thread |
| `Source/Transport.h` | The play head plugins read: tempo, time signature, beat position, play state |
| `Source/Notes.h` | Note names, the C0 to C5 range and the two scales |
| `Source/HostEngine.*` | Audio device, plugin chain, plugin loading, scanning, session, heartbeat log |
| `Source/SampleGuard.h` | Replaces NaN and infinite samples after each plugin |
| `Source/PluginScanner.*` | Helper-process VST3 scanning, LV2 metadata, the background scan |
| `Source/PluginValidator.*` | The test run in helper processes, and the rejected list |
| `Source/MainComponent.*` | The main window |
| `Source/PluginListView.*` | The plugin list window |
| `Source/ToolWindow.h` | Window used for plugin editors, the plugin list and audio setup |
| `Source/Log.*` | Logging, the crash handler and the UI stall watchdog |
| `Source/Main.cpp` | Program entry, command-line options |
| `Tests/` | Test suites, deliberately broken plugins, and the smoke test script |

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
