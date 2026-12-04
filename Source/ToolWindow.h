#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include "Log.h"

// Window for a plugin editor, the plugin list or the audio settings. Its close
// button only hides it; the owner decides when to delete it.
class ToolWindow final : public juce::DocumentWindow
{
public:
    ToolWindow (const juce::String& title, juce::Component* content, bool canResize)
        : DocumentWindow (title,
                          juce::LookAndFeel::getDefaultLookAndFeel().findColour (juce::ResizableWindow::backgroundColourId),
                          DocumentWindow::closeButton)
    {
        setUsingNativeTitleBar (true);
        setContentOwned (content, true);
        setResizable (canResize, false);
        centreWithSize (getWidth(), getHeight());
        setVisible (true);
    }

    void show()
    {
        setVisible (true);
        toFront (true);
    }

    void closeButtonPressed() override
    {
        mlog::info ("ui: closed window '" + getName() + "'");
        setVisible (false);
    }
};
