# Coding standards

These are the rules MiniHost's code, tests and documents follow, and the yardstick for
reviewing them. They start from the conventions the code already uses, which are close
to [JUCE's coding standards](https://juce.com/discover/stories/coding-standards), and add
what a real-time audio program needs. Where they don't cover something, the
[C++ Core Guidelines](https://isocpp.github.io/CppCoreGuidelines/CppCoreGuidelines)
decide.

The compilers and analyzers enforce what they can (see [Checks](#checks)). Reviewers
check the rest and don't repeat what a tool already reports.

## Language and libraries

- C++20, built with GCC and Clang on Linux. Use a newer language feature where it makes
  the code shorter or safer, not for its own sake.
- JUCE 8 is the only dependency. Use JUCE types where JUCE's own interfaces take or
  return them (`String`, `File`, `MidiBuffer`, `OwnedArray` of child components), and the
  standard library elsewhere (`std::array`, `std::vector`, `std::optional`,
  `std::unique_ptr`, `std::atomic`, `<algorithm>`).
- No exceptions. Neither JUCE nor this code throws; expected failures are return values
  (see [Errors and logging](#errors-and-logging)).

## Layout

- Four spaces, no tabs. Braces on their own lines. A one-statement body has no braces;
  if one branch of an `if`/`else` chain needs braces, every branch gets them.
- A space before an argument list, none before an empty one: `play (step)`, `stop()`.
  A space after `!`: `if (! playing)`. `*` and `&` belong to the type: `const Trig& t`.
- Keep lines within about 120 columns. Tables and aligned rows of similar statements
  may run longer when wrapping them would hide the pattern.
- A line of `//=====` ending at column 80 separates the major parts of a long file or
  class.
- A `.cpp` file includes its own header first. Then JUCE module headers, then project
  headers, then standard headers.
- `using namespace juce;` is fine at the top of a `.cpp` file, after the includes, and so
  is the namespace of the sequencer the file implements. Never in a header.
- Headers use `#pragma once`. Small classes and templates live in their header; a class
  with substantial code gets a `.cpp` file.

## Naming

- Types, including `enum class` types: `PascalCase`. Namespaces: one lowercase word
  (`notes`, `pattern`, `mlog`).
- Functions, variables, data members, constants and enumerators: `camelCase`. No member
  prefixes or suffixes, no Hungarian notation, no single-letter names outside short loops
  and lambdas.
- Macros, where nothing else works: `MINIHOST_` followed by upper case.
- A count starts with `num` (`numSlots`). An index into a table ends in `Index` when the
  bare noun would read as the value itself (`speedIndex`, not `speed`).
- A function that answers a question is `getX()`, `isX()` or `hasX()`, as in JUCE. An
  accessor that hands out a part the object owns is named after the part
  (`engine.sequencer()`).
- Booleans read as statements: `playing`, `wasPlaying`, `isRunning()`.
- Put the unit in the name when the type doesn't say it: `timeoutMs`, `samplesPerStep`,
  `stepsIntoPattern`.
- Name things by what they are in the program: steps, trigs, patterns, slots, the play
  head. Features are described in their own terms, never by the product that inspired
  them.

## Values, types and ownership

- What the sequencers play is plain data: structs of values, every field with a default
  member initializer, compared with a defaulted `operator==`. The audio thread gets a
  copy (see [Threads and real time](#threads-and-real-time)).
- Choices are `enum class`. Where one is saved as a number, a conversion function maps
  unknown numbers to a safe value (`notes::scaleFromInt`).
- Constants are `constexpr`, named, and defined once.
- Owned objects are members, or `std::unique_ptr` when they come and go. `new` appears
  only as the argument of a JUCE call that takes ownership (`OwnedArray::add`,
  `setContentOwned`). `delete` appears only in `SnapshotSlot`, whose pointers change
  hands through atomics.
- References and raw pointers never own. A pointer that may be null is compared with
  `nullptr` explicitly. A component that an asynchronous callback refers to is held by
  a `Component::SafePointer`.
- C-style casts only between arithmetic types, as in JUCE: `(int) value`. Otherwise
  `static_cast` or `dynamic_cast`. No `const_cast`, and `reinterpret_cast` only at C
  interfaces.
- JUCE containers and counts use `int`, standard containers `size_t`; convert with a cast
  where they meet (`trigs[(size_t) step]`).
- Floating-point values that must match exactly are compared with `juce::exactlyEqual`,
  so the intent is visible; others with a tolerance.

## Classes and functions

- A class that isn't designed as a base class is `final`. Overrides say `override`, not
  `virtual`. Constructors with one argument are `explicit`.
- No destructor, copy or move operations unless the class manages a resource itself.
  Classes that must not be copied say so: `JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR`
  for JUCE-derived classes, `= delete` otherwise.
- An interface is an abstract class with a virtual destructor and nothing else
  (`NotePlayer`, `Timeline`). A part that needs only a slice of another object depends on
  an interface for that slice: the sequencer sees the transport only as a `Timeline`.
- Listener and timer base classes that are an implementation detail are inherited
  privately.
- Public data members are for structs of values, and for the `std::atomic` settings the
  GUI writes and the audio thread reads, each with a comment saying what it holds.
- Public first, private last. Inside a class: types, constructors and destructor,
  functions, then data.
- A function does one thing. When part of a function needs a comment to say what it
  does, it usually wants to be a function with that name.
- Pass small values by value and objects by `const&`. Return results rather than filling
  out-parameters; `std::optional` when there may be none.
- `const` on locals that don't change. `auto` when the type is obvious from the right-hand
  side or too long to help; spelled-out types for counters and flags.
- Limit scope with `if (auto* x = find())` and `if (init; condition)`. No `else` after
  `return`.
- Prefer a standard algorithm or a range `for` to an index loop when it reads more simply.
- Don't repeat logic: when two places compute the same thing, one function does it. Don't
  generalise before there is a second use.
- Production code has no test-only branches. The GUI tests drive the real controls, which
  a component may expose through accessors for that purpose.

## Threads and real time

MiniHost has two threads that matter, and a few helpers:

- the **message thread** runs the GUI, the engine, plugin loading, sessions and logging;
- the **audio thread** runs the device callback and everything it calls: the plugin
  chain, the sequencer node, the click, the sample guards;
- helper threads and processes scan and test plugins, watch for UI stalls, and time out
  stuck tests.

Rules:

- Code used by more than one thread says which thread uses what, with a comment above
  the group: `// Audio thread`, `// Message thread`.
- The audio thread never allocates or frees memory, takes a lock, waits, does I/O, logs,
  or calls anything that might. Buffers are sized in `prepareToPlay`. Functions marked
  `MINIHOST_NONBLOCKING` are checked for this at run time (see [Checks](#checks)).
- One known exception: the graph reserves about 776 bytes of MIDI for each node, so a
  block with more than about 85 events (for example a 16384-sample block at 300 BPM with
  1/80 retriggers on every step) makes `StepSequencer::renderPlayer` grow the node's
  buffer. Block sizes of 2048 or less can't reach it. Notes are never dropped to avoid it.
  The `rtsan` preset doesn't cover such a block.
- The audio thread counts what it can't report (dropped notes, invalid samples) in
  atomics. The message thread logs them.
- Hand-overs between the message thread and the audio thread:
  - a single setting: a `std::atomic`;
  - a structured value, such as a pattern: `SnapshotSlot<T>`, where the message thread
    publishes a new copy, the audio thread picks it up at the start of a block, and the
    message thread frees the old one;
  - a stream of events: a `juce::AbstractFifo` over a fixed array, with one producer and
    one consumer, counting what didn't fit.
- Atomics use the default memory order, except counters, which may be relaxed. Any other
  order needs a comment explaining why it's enough.
- The audio thread never waits for the message thread. The message thread may read the
  audio thread's counters at any time.
- The message thread doesn't block for long. VST3 plugins must be created on it, so
  plugin loading is the exception, and its duration is logged.

## Errors and logging

- Expected failures, such as a missing file, a rejected plugin or a damaged session, are
  return values: a `bool`, a `std::optional`, or an error the caller can read. They are
  logged once, where they are handled, and shown to the user when the user caused them.
- `jassert` is for programming errors only, never for input from files, plugins or
  people.
- Log lines (`mlog`) are one event each, in plain words, as `area: what happened`, with
  units on values. `warn` is for something the user may notice, `error` for a failure.
- Every user action and every change to a sequencer is logged, so a log is enough to
  replay what happened. The audio thread never logs.

## Tests

- Every behaviour has a test at the lowest level that can check it:
  - `unit`: logic, timing and audio rendered offline, sample by sample;
  - `integration`: real plugins and helper processes;
  - `gui`: a real window, driven the way a person would drive it;
  - `app_smoke`: the real program, started from the command line.
- A bug fix comes with a test that fails without it.
- Tests are deterministic: fixed seeds, offline rendering, and no sleeping to wait for
  something. Pump the message loop until a condition holds, with a deadline
  (`testutil::pumpUntil`).
- Tests fail fast. Each section has a time budget, and the GUI test stops on a 30-second
  UI stall.
- A `beginTest` name says what behaviour is checked. An `expect` message says what was
  expected, so a failure reads as a sentence.
- Tests that need real plugins use the preferred ones when they're installed and log
  which ones they used.

## Comments and documents

- Comments say what the code can't: why, which thread, which unit, what must stay true.
  They don't narrate the code.
- Full sentences in the present tense. No history ("now", "new", "used to"), no
  commented-out code, no TODOs.
- A header starts with a comment saying what it's for, unless the class name says all of
  it.
- The README is the user's guide and matches the code. A unit test checks what a program
  can: every source file and document is listed, every command-line option is
  documented, and the note ranges are right.
- Plain words, short sentences, no marketing, no filler. Say what something does and
  stop.

## Commits

- One theme per commit, and the build and tests pass at every commit.
- The subject says what the commit does, in the imperative, in under 72 characters. The
  body says why, wrapped at 72 columns.

## Checks

Each check is a CMake preset, so one command builds and runs it:

```bash
cmake --workflow --preset clang
```

| Preset | What it checks |
| --- | --- |
| `release` | GCC with JUCE's recommended warnings, as errors in MiniHost's own code; every test suite |
| `clang` | The same with Clang's warnings, the unit tests, and the static checks: clang-tidy, cppcheck and codespell |
| `asan` | The unit and integration tests under AddressSanitizer and UndefinedBehaviorSanitizer |
| `tsan` | The unit tests under ThreadSanitizer, including the tests that hand data between two threads |
| `rtsan` | The unit tests under RealtimeSanitizer, which fails a test when a function marked `MINIHOST_NONBLOCKING` allocates, locks or waits |
| `coverage` | The unit and integration tests in a GCC debug build, then a line coverage report in `build-cov/coverage/index.html` |

- `.clang-tidy` lists the checks clang-tidy runs, and says why each one turned off is
  off. `Tests/.clang-tidy` adds what differs for tests. The cppcheck checks turned off
  are listed, with reasons, where CMakeLists.txt adds the test.
- A finding that is wrong in one place is silenced on that line, with the reason:
  `// NOLINT(check-name): reason`, or `// cppcheck-suppress id ; reason`.
- The sanitizers run on everything built, JUCE included. The one check left out,
  UndefinedBehaviorSanitizer's function check, is explained in CMakeLists.txt.

## Reviews

Findings are ranked by what they cost:

- **Blocker**: behaviour a user can hit is wrong (wrong notes or timing, stuck notes, a
  crash, a hang, lost work), undefined behaviour, a data race, or a real-time rule broken
  on the audio thread.
- **Major**: a bug in an edge case; specified behaviour without a test; a name, comment
  or document that misleads; logic duplicated in a way that has diverged or will; a
  design that makes the next change harder than it needs to be.
- **Minor**: local readability, a clearer name, a simpler construct.
- **Nit**: taste. Not reported.

Each finding gives the file and line, the rule it breaks, what it costs, and the fix. A
finding that claims a bug comes with a test that fails.

### Decisions

Findings that were considered and rejected, so reviews don't raise them again:

- **C-style casts between numbers stay.** JUCE writes them this way, and `static_cast`
  adds length without adding safety for arithmetic conversions.
