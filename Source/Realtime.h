#pragma once

// Marks a function that runs on the audio thread and must never block: no allocation,
// no locks, no system call that can wait. In a RealtimeSanitizer build (Clang with
// -fsanitize=realtime, where CMake defines MINIHOST_REALTIME_CHECKS), anything that
// blocks while such a function runs, in it or in what it calls, stops the program
// with a report. In other builds the macro is empty.
//
// It goes where the standard puts attributes on a function type: after the
// parameters, const and noexcept, and before override.
#ifdef MINIHOST_REALTIME_CHECKS
 #define MINIHOST_NONBLOCKING [[clang::nonblocking]]
#else
 #define MINIHOST_NONBLOCKING
#endif
