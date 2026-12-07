#include "Pattern.h"
#include "Notes.h"
#include "SessionValues.h"
#include "Tempo.h"
#include <algorithm>

using namespace juce;

namespace pattern
{
    bool evaluate (const TrigCondition& c, const ConditionContext& context)
    {
        using enum Condition;
        switch (c.type)
        {
            case none:     return true;
            case fill:     return context.fill;
            case notFill:  return ! context.fill;
            case pre:      return context.previousResult;
            case notPre:   return ! context.previousResult;
            case first:    return context.pass == 1;
            case notFirst: return context.pass != 1;
            case percent:  return context.random * 100.0f < (float) c.percent;
            case ratio:
            {
                const int b = jlimit (1, 8, c.b);
                const int a = jlimit (1, b, c.a);
                return (context.pass - 1) % b == a - 1;
            }
        }
        return true;
    }

    bool updatesPrevious (Condition c)
    {
        return c != Condition::none && c != Condition::pre && c != Condition::notPre;
    }

    String describe (const TrigCondition& c)
    {
        using enum Condition;
        switch (c.type)
        {
            case none:     return "None";
            case fill:     return "Fill";
            case notFill:  return "Not fill";
            case pre:      return "Previous";
            case notPre:   return "Not previous";
            case first:    return "First";
            case notFirst: return "Not first";
            case percent:  return String (c.percent) + "%";
            case ratio:    return String (c.a) + ":" + String (c.b);
        }
        return {};
    }

    float retrigVelocity (int velocity, int fade, double position)
    {
        const auto amount = (double) jlimit (-128, 127, fade) / 128.0;
        const auto t = jlimit (0.0, 1.0, position);
        const auto scale = amount < 0.0 ? 1.0 + amount * t           // fade out towards 1 + amount
                                        : (1.0 - amount) + amount * t; // fade in from 1 - amount
        return (float) jlimit (1.0, 127.0, std::round (velocity * scale));
    }

    String speedName (int speedIndex)
    {
        static const char* const names[] = { "1/8x", "1/4x", "1/2x", "3/4x", "1x", "3/2x", "2x" };
        return names[jlimit (0, numSpeeds - 1, speedIndex)];
    }

    String tempoName (double bpm)
    {
        if (bpm <= 0.0)
            return "Same";
        const int tenths = roundToInt (bpm * 10.0);
        return tenths % 10 == 0 ? String (tenths / 10) : String (tenths / 10) + "." + String (tenths % 10);
    }

    const std::vector<double>& lengthChoices()
    {
        const static std::vector<double> choices { 0.125, 0.25, 0.5, 0.75, 1, 1.5, 2, 3, 4, 6, 8, 12, 16, 24, 32, 48, 64, 96, 128, infinite };
        return choices;
    }

    String lengthName (double steps)
    {
        if (steps <= 0.0)
            return "Infinite";
        if (exactlyEqual (steps, std::floor (steps)))
            return String ((int) steps) + (exactlyEqual (steps, 1.0) ? " step" : " steps");
        return String (steps, 3).trimCharactersAtEnd ("0") + " steps";
    }

    //==============================================================================
    bool Pattern::isEmpty() const
    {
        return std::ranges::none_of (trigs, &Trig::on);
    }

    void Pattern::setLength (int newLength)
    {
        newLength = jlimit (1, maxSteps, newLength);
        const int oldPages = (length + stepsPerPage - 1) / stepsPerPage;
        const int newPages = (newLength + stepsPerPage - 1) / stepsPerPage;

        // Growing to new pages copies the existing pages into them, repeating
        for (int page = oldPages; page < newPages; ++page)
            for (int i = 0; i < stepsPerPage; ++i)
                trigs[(size_t) (page * stepsPerPage + i)] = trigs[(size_t) ((page % oldPages) * stepsPerPage + i)];

        length = newLength;
    }

    //==============================================================================
    namespace
    {
        void writeTrig (XmlElement& e, const Trig& t)
        {
            e.setAttribute ("note", t.note);
            e.setAttribute ("vel", t.velocity);
            e.setAttribute ("len", t.length);
            if (t.nudge != 0)                          e.setAttribute ("nudge", t.nudge);
            if (t.condition.type != Condition::none)
            {
                e.setAttribute ("cond", (int) t.condition.type);
                e.setAttribute ("pct", t.condition.percent);
                e.setAttribute ("a", t.condition.a);
                e.setAttribute ("b", t.condition.b);
            }
            if (! (t.retrig == Retrig()))
            {
                e.setAttribute ("rtOn", (int) t.retrig.on);
                e.setAttribute ("rtRate", t.retrig.rateIndex);
                e.setAttribute ("rtLen", t.retrig.length);
                e.setAttribute ("rtFade", t.retrig.fade);
            }
        }

        // A note or retrig length: any negative number is infinite, the rest within the GUI's choices
        double readLength (const XmlElement& e, StringRef name)
        {
            if (const double value = e.getDoubleAttribute (name, 1.0); std::isfinite (value) && value < 0.0)
                return infinite;
            return saved::readNumber (e, name, 1.0, shortestLength, longestLength);
        }

        Trig readTrig (const XmlElement& e)
        {
            Trig t;
            t.on = true;
            t.note = jlimit (0, 127, e.getIntAttribute ("note", 60));
            t.velocity = jlimit (1, 127, e.getIntAttribute ("vel", 100));
            t.length = readLength (e, "len");
            t.nudge = jlimit (-maxNudge, maxNudge, e.getIntAttribute ("nudge"));
            t.condition.type = (Condition) jlimit (0, (int) Condition::ratio, e.getIntAttribute ("cond"));
            t.condition.percent = jlimit (1, 99, e.getIntAttribute ("pct", 50));
            t.condition.b = jlimit (1, 8, e.getIntAttribute ("b", 2));
            t.condition.a = jlimit (1, t.condition.b, e.getIntAttribute ("a", 1));
            t.retrig.on = e.getBoolAttribute ("rtOn");
            t.retrig.rateIndex = jlimit (0, numRetrigRates - 1, e.getIntAttribute ("rtRate", 9));
            t.retrig.length = readLength (e, "rtLen");
            t.retrig.fade = jlimit (-128, 127, e.getIntAttribute ("rtFade"));
            return t;
        }
    }

    std::unique_ptr<XmlElement> Project::toXml() const
    {
        auto xml = std::make_unique<XmlElement> ("Patterns");
        const Pattern defaults;

        for (int i = 0; i < numPatterns; ++i)
        {
            const auto& p = patterns[(size_t) i];
            if (p == defaults)
                continue; // only patterns that were changed are written

            auto* patternXml = xml->createNewChildElement ("Pattern");
            patternXml->setAttribute ("index", i);
            patternXml->setAttribute ("length", p.length);
            patternXml->setAttribute ("speed", p.speedIndex);
            patternXml->setAttribute ("change", p.changeLength);
            patternXml->setAttribute ("bpm", p.bpm);
            patternXml->setAttribute ("swing", p.swing);
            patternXml->setAttribute ("chance", p.chance);

            for (int s = 0; s < maxSteps; ++s)
            {
                if (p.trigs[(size_t) s].on)
                {
                    auto* trigXml = patternXml->createNewChildElement ("Trig");
                    trigXml->setAttribute ("step", s);
                    writeTrig (*trigXml, p.trigs[(size_t) s]);
                }
            }
        }

        if (! chain.empty())
        {
            StringArray indices;
            for (const int i : chain)
                indices.add (String (i));
            xml->setAttribute ("chain", indices.joinIntoString (" "));
        }

        return xml;
    }

    void Project::fromXml (const XmlElement& xml)
    {
        *this = Project();

        for (auto* patternXml : xml.getChildWithTagNameIterator ("Pattern"))
        {
            const int index = patternXml->getIntAttribute ("index", -1);
            if (! isPositiveAndBelow (index, numPatterns))
                continue;

            auto& p = patterns[(size_t) index];
            p.length = jlimit (1, maxSteps, patternXml->getIntAttribute ("length", 16));
            p.speedIndex = jlimit (0, numSpeeds - 1, patternXml->getIntAttribute ("speed", normalSpeed));
            p.changeLength = jlimit (0, 1024, patternXml->getIntAttribute ("change"));
            p.bpm = saved::readNumber (*patternXml, "bpm", 0.0, 0.0, tempo::fastest);
            p.swing = jlimit (50, 80, patternXml->getIntAttribute ("swing", 50));
            p.chance = jlimit (0, 100, patternXml->getIntAttribute ("chance", 100));

            for (auto* trigXml : patternXml->getChildWithTagNameIterator ("Trig"))
                if (const int step = trigXml->getIntAttribute ("step", -1); isPositiveAndBelow (step, maxSteps))
                    p.trigs[(size_t) step] = readTrig (*trigXml);
        }

        for (auto& token : StringArray::fromTokens (xml.getStringAttribute ("chain"), " ", ""))
            if (const int index = token.getIntValue(); isPositiveAndBelow (index, numPatterns) && (int) chain.size() < maxChainLength)
                chain.push_back (index);
    }

    StringArray describeChanges (const Pattern& before, const Pattern& after)
    {
        StringArray changes;
        auto compare = [] (StringArray& into, const String& what, const String& a, const String& b)
        {
            if (a != b)
                into.add (what + " " + a + " -> " + b);
        };
        auto change = [] (int steps)     { return steps > 0 ? String (steps) : String ("Off"); };
        auto rateName = [] (int index)   { return "1/" + String (retrigRates[jlimit (0, numRetrigRates - 1, index)]); };

        compare (changes, "steps", String (before.length), String (after.length));
        compare (changes, "speed", speedName (before.speedIndex), speedName (after.speedIndex));
        compare (changes, "change", change (before.changeLength), change (after.changeLength));
        compare (changes, "tempo", tempoName (before.bpm), tempoName (after.bpm));
        compare (changes, "swing", String (before.swing) + "%", String (after.swing) + "%");
        compare (changes, "chance", String (before.chance) + "%", String (after.chance) + "%");

        StringArray stepChanges;
        for (int step = 0; step < maxSteps; ++step)
        {
            const auto& a = before.trigs[(size_t) step];
            const auto& b = after.trigs[(size_t) step];
            const auto label = "step " + String (step + 1);

            if (a.on != b.on)
            {
                stepChanges.add (b.on ? label + " added: " + notes::toName (b.note) + ", velocity " + String (b.velocity)
                                      : label + " removed");
                continue;
            }

            if (! b.on)
                continue;

            StringArray fields;
            compare (fields, "note", notes::toName (a.note), notes::toName (b.note));
            compare (fields, "velocity", String (a.velocity), String (b.velocity));
            compare (fields, "length", lengthName (a.length), lengthName (b.length));
            compare (fields, "nudge", String (a.nudge), String (b.nudge));
            compare (fields, "condition", describe (a.condition), describe (b.condition));
            compare (fields, "retrig", a.retrig.on ? "on" : "off", b.retrig.on ? "on" : "off");
            compare (fields, "retrig rate", rateName (a.retrig.rateIndex), rateName (b.retrig.rateIndex));
            compare (fields, "retrig length", lengthName (a.retrig.length), lengthName (b.retrig.length));
            compare (fields, "retrig fade", String (a.retrig.fade), String (b.retrig.fade));

            if (! fields.isEmpty())
                stepChanges.add (label + ": " + fields.joinIntoString (", "));
        }

        // Lengthening a pattern copies whole pages; list a few changes and count the rest
        constexpr int listed = 8;
        for (int i = 0; i < jmin (listed, stepChanges.size()); ++i)
            changes.add (stepChanges[i]);
        if (stepChanges.size() > listed)
            changes.add ("and " + String (stepChanges.size() - listed) + " more steps changed");

        return changes;
    }

    String describeChain (const std::vector<int>& chain)
    {
        StringArray names;
        for (const int index : chain)
            names.add (patternName (index));
        return names.isEmpty() ? String ("empty") : names.joinIntoString (" ");
    }

    Placement placeNote (double stepsIntoPattern, int patternLength, bool quantizeNote)
    {
        patternLength = jlimit (1, maxSteps, patternLength);
        const double local = std::fmod (jmax (0.0, stepsIntoPattern), (double) patternLength);
        const double nearest = std::floor (local + 0.5);
        const int nudge = quantizeNote ? 0 : jlimit (-maxNudge, maxNudge, (int) std::round ((local - nearest) * 24.0));
        return { .step = (int) nearest % patternLength, .nudge = nudge };
    }

    double nearestLength (double steps)
    {
        double best = 1.0;
        for (const double choice : lengthChoices())
            if (choice > 0.0 && std::abs (choice - steps) < std::abs (best - steps))
                best = choice;
        return best;
    }

    void quantize (Pattern& p, int strengthPercent)
    {
        const double keep = 1.0 - jlimit (0, 100, strengthPercent) / 100.0;
        for (auto& t : p.trigs)
            t.nudge = (int) std::round (t.nudge * keep);
    }

    String patternName (int index)
    {
        index = jlimit (0, numPatterns - 1, index);
        return String::charToString ((juce_wchar) ('A' + index / patternsPerBank))
             + String (index % patternsPerBank + 1).paddedLeft ('0', 2);
    }
}
