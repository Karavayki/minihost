#pragma once

#include "Pattern.h"
#include <optional>

namespace pattern
{
    // What Copy and Clear act on
    enum class Scope { steps, page, pattern };

    // Where the edit commands apply: the pattern being edited, the page shown, the
    // selected steps, and the step that pasted steps start from (the selected one)
    struct Selection
    {
        Scope scope = Scope::pattern;
        int pattern = 0;
        int page = 0;
        std::vector<int> steps; // ascending
        int target = 0;
    };

    // Copy, paste and clear for patterns, pages and steps, and temporary save and reload:
    // - the clipboard holds one thing at a time, and Paste puts it back where that kind
    //   of thing goes: a pattern into the edited pattern, a page into the page shown,
    //   steps starting at the selected step;
    // - Clear removes trigs and keeps the pattern's settings;
    // - Temp save keeps a pattern as it is; Reload brings it back, or brings back the
    //   pattern as loaded if it has no temporary save;
    // - pressing Paste, Clear or Reload again straight away undoes it, as long as the
    //   pattern hasn't changed since.
    //
    // Message thread only. Each command changes the project in place and returns what it
    // did, in words, for the log.
    class Editor
    {
    public:
        Editor();

        enum class Command { paste, clear, reload };

        juce::String copy (const Project&, const Selection&);
        juce::String paste (Project&, const Selection&);
        juce::String clear (Project&, const Selection&);
        juce::String save (const Project&, int pattern);
        juce::String reload (Project&, int pattern);

        // The patterns as loaded, for Reload. Drops the temporary saves, which belonged
        // to the patterns that were there before.
        void setSavedState (const Project&);

        // True if running that command now would undo the one just made, so the GUI can say so
        bool wouldUndo (Command, const Project&, const Selection&) const;

        bool hasClip() const                   { return clip.has_value(); }
        std::optional<Scope> clipScope() const { return clip ? std::optional<Scope> (clip->scope) : std::nullopt; }
        juce::String describeClip() const      { return clip ? clip->source : juce::String(); } // "A01 page 2"
        bool hasTempSave (int pattern) const;

    private:
        struct Clip
        {
            Scope scope = Scope::pattern;
            Pattern pattern;                          // Scope::pattern
            std::vector<std::pair<int, Trig>> steps;  // page and steps: offset from the first step, and its trig
            juce::String source;
        };

        // The last paste, clear or reload, so repeating it can undo it
        struct Change
        {
            Command command;
            int pattern;
            std::vector<int> steps; // the steps it wrote; empty for the whole pattern
            Pattern before, after;
            juce::String description;
        };

        // Where a paste or clear would write now: the steps, or empty for the whole pattern
        std::vector<int> pasteSteps (const Project&, const Selection&) const;
        static std::vector<int> clearSteps (const Selection&);

        bool repeats (Command, int pattern, const std::vector<int>& steps, const Project&) const;
        juce::String undo (Project&);
        juce::String remember (Command, int pattern, std::vector<int> steps, const Pattern& before, const Pattern& after,
                               const juce::String& description);

        std::optional<Clip> clip;
        std::optional<Change> last;
        std::vector<Pattern> saved;                    // as loaded
        std::vector<std::optional<Pattern>> tempSaves;
    };

    // "step 5", "steps 1-4, 9" (numbered from 1)
    juce::String describeSteps (const std::vector<int>& steps);
}
