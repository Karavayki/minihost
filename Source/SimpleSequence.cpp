#include "SimpleSequence.h"
#include "SessionValues.h"
#include <algorithm>
#include <span>

using namespace juce;

namespace simple
{
    namespace
    {
        // Session names for the directions and resolutions, in enum order
        constexpr const char* directionIds[] = { "forward", "reverse", "pingPong", "alternate", "random" };
        constexpr const char* resolutionIds[] = { "1/4", "1/8", "1/16" };
        static_assert (std::size (directionIds) == numDirections && std::size (resolutionIds) == numResolutions);

        template <typename Enum, size_t Size>
        Enum fromId (const String& id, const char* const (&ids)[Size], Enum fallback)
        {
            const auto* found = std::find_if (std::begin (ids), std::end (ids), [&id] (const char* each) { return id == each; });
            return found == std::end (ids) ? fallback : static_cast<Enum> (found - std::begin (ids));
        }

        Step readStep (const XmlElement& e, double defaultGateLength)
        {
            return { .note       = notes::snap (e.getIntAttribute ("note", 60), notes::Scale::chromatic), // into C0..C5, sharps kept
                     .velocity   = jlimit (1, 127, e.getIntAttribute ("velocity", 100)),
                     .gateLength = saved::readNumber (e, "gateLength", defaultGateLength, shortestGate, longestGate),
                     .on         = e.getBoolAttribute ("on", true),
                     .active     = e.getBoolAttribute ("active", true),
                     .slide      = e.getBoolAttribute ("slide", false) };
        }

        // Steps in the order Forward, Reverse and Alternate play them
        std::array<int, maxSteps> stepOrder (int length, Direction direction)
        {
            std::array<int, maxSteps> order {};
            const int half = (length + 1) / 2; // the first half gets the middle step of an odd length
            for (int i = 0; i < length; ++i)
            {
                if (direction == Direction::reverse)
                    order[(size_t) i] = length - 1 - i;
                else if (direction == Direction::alternate)
                    order[(size_t) i] = i % 2 == 0 ? i / 2 : half + i / 2;
                else
                    order[(size_t) i] = i;
            }
            return order;
        }

        // The nearest active step after `from` (step > 0) or before it (step < 0), or -1
        int nearestActive (const Sequence& s, int length, int from, int step)
        {
            for (int i = from + step; i >= 0 && i < length; i += step)
                if (s.steps[(size_t) i].active)
                    return i;
            return -1;
        }

        Playhead bounce (const Sequence& s, int length, Playhead from)
        {
            if (! isPositiveAndBelow (from.step, length))
                return { .step = nearestActive (s, length, -1, 1), .backwards = false };

            const int ahead = nearestActive (s, length, from.step, from.backwards ? -1 : 1);
            if (ahead >= 0)
                return { .step = ahead, .backwards = from.backwards };

            // At an end: turn around. With a single active step, it plays again.
            const int turned = nearestActive (s, length, from.step, from.backwards ? 1 : -1);
            if (turned >= 0)
                return { .step = turned, .backwards = ! from.backwards };
            return { .step = s.steps[(size_t) from.step].active ? from.step : -1, .backwards = false };
        }
    }

    String directionName (Direction d)
    {
        switch (d)
        {
            case Direction::reverse:   return "Reverse";
            case Direction::pingPong:  return "Ping-pong";
            case Direction::alternate: return "Alternate";
            case Direction::random:    return "Random";
            case Direction::forward:   break;
        }
        return "Forward";
    }

    int stepsPerBeat (Resolution r)
    {
        switch (r)
        {
            case Resolution::quarter:   return 1;
            case Resolution::eighth:    return 2;
            case Resolution::sixteenth: break;
        }
        return 4;
    }

    String resolutionName (Resolution r)
    {
        return resolutionIds[(size_t) r];
    }

    //==============================================================================
    Sequence Sequence::starter()
    {
        constexpr int starterNotes[] = { 48, 55, 60, 55, 51, 55, 58, 55 };
        Sequence s;
        s.length = (int) std::size (starterNotes);
        for (size_t i = 0; i < std::size (starterNotes); ++i)
        {
            s.steps[i].note = starterNotes[i];
            s.steps[i].on = i % 2 == 0 || i == 7;
        }
        return s;
    }

    int Sequence::playedNote (int step, notes::Scale scale) const
    {
        return notes::snap (steps[(size_t) step].note, scale);
    }

    void Sequence::reset()
    {
        for (auto& step : steps)
        {
            step.on = true;
            step.active = true;
            step.slide = false;
        }
    }

    std::unique_ptr<XmlElement> Sequence::toXml() const
    {
        auto xml = std::make_unique<XmlElement> ("SimpleSequence");
        xml->setAttribute ("length", length);
        xml->setAttribute ("direction", directionIds[(size_t) direction]);
        xml->setAttribute ("resolution", resolutionIds[(size_t) resolution]);

        for (const auto& step : steps)
        {
            auto* e = xml->createNewChildElement ("Step");
            e->setAttribute ("note", step.note);
            e->setAttribute ("velocity", step.velocity);
            e->setAttribute ("gateLength", step.gateLength);
            e->setAttribute ("on", (int) step.on);
            e->setAttribute ("active", (int) step.active);
            e->setAttribute ("slide", (int) step.slide);
        }
        return xml;
    }

    std::optional<Sequence> readSession (const XmlElement& session)
    {
        Sequence s;

        if (const auto* xml = session.getChildByName ("SimpleSequence"))
        {
            s.length = jlimit (1, maxSteps, xml->getIntAttribute ("length", maxSteps));
            s.direction = fromId (xml->getStringAttribute ("direction"), directionIds, Direction::forward);
            s.resolution = fromId (xml->getStringAttribute ("resolution"), resolutionIds, Resolution::sixteenth);

            size_t read = 0;
            for (const auto* e : xml->getChildWithTagNameIterator ("Step"))
                if (read < s.steps.size())
                    s.steps[read++] = readStep (*e, Step {}.gateLength);
            return s;
        }

        // An older session: eight steps, each on (playing) or off (a rest), and one gate
        // length for all of them. It becomes every step's gate length.
        if (const auto* xml = session.getChildByName ("Steps"))
        {
            const double gateLength = saved::readNumber (session, "gate", Step {}.gateLength, shortestGate, longestGate);
            for (auto& step : s.steps)
                step.gateLength = gateLength;

            s.length = stepsPerRow;
            size_t read = 0;
            for (const auto* e : xml->getChildWithTagNameIterator ("Step"))
            {
                if (read == (size_t) stepsPerRow)
                    break;
                auto& step = s.steps[read++];
                step = readStep (*e, gateLength);
                step.on = e->getBoolAttribute ("on");
            }
            return s;
        }

        return std::nullopt;
    }

    //==============================================================================
    Playhead next (const Sequence& s, Playhead from, float random)
    {
        const int length = jlimit (1, maxSteps, s.length);
        const auto active = [&s] (int step) { return s.steps[(size_t) step].active; };
        const auto played = std::span (s.steps).first ((size_t) length);
        const int numActive = (int) std::ranges::count_if (played, [] (const Step& step) { return step.active; });
        if (numActive == 0)
            return {};

        if (s.direction == Direction::pingPong)
            return bounce (s, length, from);

        if (s.direction == Direction::random)
        {
            int pick = jlimit (0, numActive - 1, (int) (random * (float) numActive));
            for (int step = 0; step < length; ++step)
                if (active (step) && pick-- == 0)
                    return { .step = step, .backwards = false };
        }

        const auto order = stepOrder (length, s.direction);
        const auto inOrder = std::span (order).first ((size_t) length);
        const auto at = std::ranges::find (inOrder, from.step); // not found when starting, or past the length
        const int position = at == inOrder.end() ? -1 : (int) (at - inOrder.begin());

        for (int i = 1; i <= length; ++i)
            if (const int step = inOrder[(size_t) ((position + i) % length)]; active (step))
                return { .step = step, .backwards = false };

        return {}; // unreachable: numActive > 0
    }
}
