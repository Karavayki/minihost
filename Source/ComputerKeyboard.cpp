#include "ComputerKeyboard.h"
#include "Log.h"

using namespace juce;

namespace
{
    constexpr const char* lowerRow = "zsxdcvgbhnjm,";  // semitones 0..12
    constexpr const char* upperRow = "q2w3er5t6y7ui";  // semitones 12..24

    MidiMessage stamped (MidiMessage m)
    {
        m.setTimeStamp (Time::getMillisecondCounterHiRes() * 0.001); // the time base MidiMessageCollector expects
        return m;
    }
}

int ComputerKeyboard::semitoneOf (juce_wchar key)
{
    key = CharacterFunctions::toLowerCase (key);
    for (int i = 0; lowerRow[i] != 0; ++i)
        if (key == (juce_wchar) lowerRow[i])
            return i;
    for (int i = 0; upperRow[i] != 0; ++i)
        if (key == (juce_wchar) upperRow[i])
            return 12 + i;
    return -1;
}

bool ComputerKeyboard::update()
{
    // With Ctrl or Alt held, keys are shortcuts (Ctrl+C copies), so they start no notes
    const auto mods = ModifierKeys::getCurrentModifiersRealtime();
    const bool shortcut = mods.isCtrlDown() || mods.isAltDown() || mods.isCommandDown();

    bool changed = false;
    for (const char* row : { lowerRow, upperRow })
    {
        for (int i = 0; row[i] != 0; ++i)
        {
            const auto key = (juce_wchar) row[i];
            const bool down = KeyPress::isKeyCurrentlyDown ((int) key);
            const bool sounds = sounding.count (key) > 0;
            if (down && ! sounds && ! shortcut)
                changed |= press (key);
            else if (! down && sounds)
                changed |= release (key);
        }
    }
    return changed;
}

bool ComputerKeyboard::press (juce_wchar key)
{
    key = CharacterFunctions::toLowerCase (key);
    const int semitone = semitoneOf (key);
    if (semitone < 0 || ! seq.keysEnabled.load())
        return false;
    if (sounding.count (key) > 0)
        return true; // already held

    const int note = jlimit (0, 127, 60 + semitone + seq.keysTranspose.load());
    seq.addKeyboardNote (stamped (MidiMessage::noteOn (jlimit (1, 16, seq.midiChannel.load()), note, (uint8) velocity)));
    sounding[key] = note;
    mlog::info ("ui: key " + String::charToString (key).toUpperCase() + " plays " + notes::toName (note));
    return true;
}

bool ComputerKeyboard::release (juce_wchar key)
{
    key = CharacterFunctions::toLowerCase (key);
    const auto it = sounding.find (key);
    if (it == sounding.end())
        return false;

    seq.addKeyboardNote (stamped (MidiMessage::noteOff (jlimit (1, 16, seq.midiChannel.load()), it->second)));
    sounding.erase (it);
    return true;
}

void ComputerKeyboard::releaseAll()
{
    while (! sounding.empty())
        release (sounding.begin()->first);
}
