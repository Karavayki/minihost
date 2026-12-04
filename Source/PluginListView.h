#pragma once

#include "HostEngine.h"

// Contents of the "Plugin list" window: the plugins MiniHost offers, and the
// ones it rejected after a test run, with the reason.
class PluginListView final : public juce::Component,
                             private juce::ChangeListener
{
public:
    explicit PluginListView (HostEngine&);
    ~PluginListView() override;

    void resized() override;

private:
    void changeListenerCallback (juce::ChangeBroadcaster*) override { refresh(); }
    void refresh();

    HostEngine& engine;
    juce::TextEditor text;
    juce::TextButton retestButton { "Test rejected plugins again on the next scan" };
};
