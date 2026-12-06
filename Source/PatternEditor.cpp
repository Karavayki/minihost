#include "PatternEditor.h"

#include <algorithm>
#include <numeric>

using namespace juce;

namespace pattern
{
    namespace
    {
        String pageName (int pattern, int page) { return patternName (pattern) + " page " + String (page + 1); }

        std::vector<int> pageSteps (int page)
        {
            std::vector<int> steps ((size_t) stepsPerPage);
            std::iota (steps.begin(), steps.end(), page * stepsPerPage);
            return steps;
        }

        std::vector<int> selectedOrTarget (const Selection& s)
        {
            std::vector<int> steps;
            for (const int step : s.steps)
                if (isPositiveAndBelow (step, maxSteps))
                    steps.push_back (step);
            if (steps.empty())
                steps.push_back (jlimit (0, maxSteps - 1, s.target));
            std::ranges::sort (steps);
            const auto [duplicates, end] = std::ranges::unique (steps);
            steps.erase (duplicates, end);
            return steps;
        }

        int validPattern (int index) { return jlimit (0, numPatterns - 1, index); }
        int validPage (int page)     { return jlimit (0, maxSteps / stepsPerPage - 1, page); }
    }

    String describeSteps (const std::vector<int>& steps)
    {
        if (steps.empty())
            return "no steps";

        // Runs of consecutive steps are written as ranges: 1-4, 9
        StringArray parts;
        for (size_t i = 0; i < steps.size();)
        {
            size_t end = i;
            while (end + 1 < steps.size() && steps[end + 1] == steps[end] + 1)
                ++end;
            parts.add (end > i ? String (steps[i] + 1) + "-" + String (steps[end] + 1) : String (steps[i] + 1));
            i = end + 1;
        }
        return (steps.size() == 1 ? "step " : "steps ") + parts.joinIntoString (", ");
    }

    //==============================================================================
    Editor::Editor() : saved ((size_t) numPatterns), tempSaves ((size_t) numPatterns) {}

    void Editor::setSavedState (const Project& project)
    {
        saved.assign (project.patterns.begin(), project.patterns.end());
        tempSaves.assign ((size_t) numPatterns, std::nullopt);
        last.reset();
    }

    bool Editor::hasTempSave (int pattern) const
    {
        return tempSaves[(size_t) validPattern (pattern)].has_value();
    }

    //==============================================================================
    String Editor::copy (const Project& project, const Selection& s)
    {
        last.reset(); // a paste after this pastes the new copy; it doesn't undo an earlier paste
        const int index = validPattern (s.pattern);
        const auto& p = project.patterns[(size_t) index];
        Clip c;
        c.scope = s.scope;

        switch (s.scope)
        {
            case Scope::pattern:
                c.pattern = p;
                c.source = patternName (index);
                break;

            case Scope::page:
            {
                const int page = validPage (s.page);
                for (const int step : pageSteps (page))
                    c.steps.emplace_back (step - page * stepsPerPage, p.trigs[(size_t) step]);
                c.source = pageName (index, page);
                break;
            }

            case Scope::steps:
            {
                const auto steps = selectedOrTarget (s);
                for (const int step : steps)
                    c.steps.emplace_back (step - steps.front(), p.trigs[(size_t) step]);
                c.source = patternName (index) + " " + describeSteps (steps);
                break;
            }
        }

        clip = std::move (c);
        return "copy " + clip->source;
    }

    std::vector<int> Editor::pasteSteps (const Project& project, const Selection& s) const
    {
        if (! clip || clip->scope == Scope::pattern)
            return {};

        if (clip->scope == Scope::page)
            return pageSteps (validPage (s.page));

        // Steps keep their spacing, starting at the selected step; any past the pattern's end are left out
        const int length = project.patterns[(size_t) validPattern (s.pattern)].length;
        std::vector<int> steps;
        for (const auto& [offset, trig] : clip->steps)
            if (const int step = s.target + offset; step < length)
                steps.push_back (step);
        return steps;
    }

    String Editor::paste (Project& project, const Selection& s)
    {
        if (! clip)
            return "nothing to paste: copy a pattern, a page or steps first";

        const int index = validPattern (s.pattern);
        const auto steps = pasteSteps (project, s);
        if (repeats (Command::paste, index, steps, project))
            return undo (project);

        auto& p = project.patterns[(size_t) index];
        const auto before = p;
        String where;

        switch (clip->scope)
        {
            case Scope::pattern:
                p = clip->pattern;
                where = "into " + patternName (index);
                break;

            case Scope::page:
                for (size_t i = 0; i < steps.size(); ++i)
                    p.trigs[(size_t) steps[i]] = clip->steps[i].second;
                where = "into " + pageName (index, validPage (s.page));
                break;

            case Scope::steps:
                if (steps.empty())
                    return "nothing pasted: the copied steps would start past the end of " + patternName (index);
                for (const auto& [offset, trig] : clip->steps)
                    if (const int step = s.target + offset; step < p.length)
                        p.trigs[(size_t) step] = trig;
                where = "at " + patternName (index) + " " + describeSteps (steps);
                if (steps.size() < clip->steps.size())
                    where << " (" << String ((int) (clip->steps.size() - steps.size())) << " past the pattern's end left out)";
                break;
        }

        return remember (Command::paste, index, steps, before, p, "paste " + clip->source + " " + where);
    }

    std::vector<int> Editor::clearSteps (const Selection& s)
    {
        switch (s.scope)
        {
            case Scope::pattern: return {};
            case Scope::page:    return pageSteps (validPage (s.page));
            case Scope::steps:   return selectedOrTarget (s);
        }
        return {};
    }

    String Editor::clear (Project& project, const Selection& s)
    {
        const int index = validPattern (s.pattern);
        const auto steps = clearSteps (s);
        if (repeats (Command::clear, index, steps, project))
            return undo (project);

        auto& p = project.patterns[(size_t) index];
        const auto before = p;

        if (steps.empty())
            p.trigs.fill (Trig()); // the pattern's settings stay
        else
            for (const int step : steps)
                p.trigs[(size_t) step] = Trig();

        auto what = patternName (index);
        if (s.scope == Scope::page)
            what = pageName (index, validPage (s.page));
        else if (s.scope == Scope::steps)
            what << " " << describeSteps (steps);

        return remember (Command::clear, index, steps, before, p, "clear " + what);
    }

    //==============================================================================
    String Editor::save (const Project& project, int pattern)
    {
        last.reset();
        const int index = validPattern (pattern);
        tempSaves[(size_t) index] = project.patterns[(size_t) index];
        return "temp save " + patternName (index);
    }

    String Editor::reload (Project& project, int pattern)
    {
        const int index = validPattern (pattern);
        if (repeats (Command::reload, index, {}, project))
            return undo (project);

        const auto& tempSave = tempSaves[(size_t) index];
        const bool fromTempSave = tempSave.has_value();
        const auto& source = tempSave ? *tempSave : saved[(size_t) index];
        auto& p = project.patterns[(size_t) index];

        if (p == source)
            return "reload " + patternName (index) + ": no changes since " + (fromTempSave ? "its temp save" : "it was loaded");

        const auto before = p;
        p = source;
        return remember (Command::reload, index, {}, before, p,
                         "reload " + patternName (index) + (fromTempSave ? " from its temp save" : " as it was loaded"));
    }

    //==============================================================================
    bool Editor::wouldUndo (Command command, const Project& project, const Selection& s) const
    {
        const int index = validPattern (s.pattern);
        switch (command)
        {
            case Command::paste:  return clip.has_value() && repeats (command, index, pasteSteps (project, s), project);
            case Command::clear:  return repeats (command, index, clearSteps (s), project);
            case Command::reload: return repeats (command, index, {}, project);
        }
        return false;
    }

    bool Editor::repeats (Command command, int pattern, const std::vector<int>& steps, const Project& project) const
    {
        return last && last->command == command && last->pattern == pattern && last->steps == steps
            && project.patterns[(size_t) pattern] == last->after;
    }

    String Editor::undo (Project& project)
    {
        if (! last)
        {
            jassertfalse; // only what repeats() found is undone
            return {};
        }

        project.patterns[(size_t) last->pattern] = last->before;
        const auto what = "undo " + last->description;
        last.reset();
        return what;
    }

    String Editor::remember (Command command, int pattern, std::vector<int> steps, const Pattern& before, const Pattern& after,
                             const String& description)
    {
        last = Change { .command = command, .pattern = pattern, .steps = std::move (steps), .before = before, .after = after, .description = description };
        return description;
    }
}
