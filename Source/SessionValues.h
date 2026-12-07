#pragma once

#include <juce_core/juce_core.h>
#include <cmath>

// Reading numbers from a saved session, which may be damaged or edited by hand
namespace saved
{
    // The attribute within [lowest, highest], or `fallback` if it's missing or isn't a finite
    // number. JUCE reads "nan" and "inf" as numbers, and jlimit passes NaN through unchanged.
    inline double readNumber (const juce::XmlElement& e, juce::StringRef name, double fallback, double lowest, double highest)
    {
        const double value = e.getDoubleAttribute (name, fallback);
        return std::isfinite (value) ? juce::jlimit (lowest, highest, value) : fallback;
    }
}
