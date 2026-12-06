#include "PluginListView.h"
#include "Log.h"

using namespace juce;

PluginListView::PluginListView (HostEngine& e) : engine (e)
{
    text.setMultiLine (true);
    text.setReadOnly (true);
    text.setFont (FontOptions (Font::getDefaultMonospacedFontName(), 13.0f, Font::plain));
    addAndMakeVisible (text);

    retestButton.onClick = [this]
    {
        mlog::info ("ui: test rejected plugins again");
        engine.clearRejected();
    };
    addAndMakeVisible (retestButton);

    engine.addChangeListener (this);
    refresh();
    setSize (720, 520);
}

PluginListView::~PluginListView()
{
    engine.removeChangeListener (this);
}

void PluginListView::refresh()
{
    const auto types = engine.knownPlugins.getTypes();
    const auto rejected = engine.getRejected().getAll();

    String s;
    for (const bool instruments : { true, false })
    {
        StringArray lines;
        for (const auto& d : types)
            if (d.isInstrument == instruments)
                lines.add ("  " + d.name + "  (" + d.manufacturerName + ", " + d.pluginFormatName + ")");

        s << (instruments ? "Synths" : "Effects") << ": " << lines.size() << "\n" << lines.joinIntoString ("\n") << "\n\n";
    }

    s << "Rejected: " << (int) rejected.size() << "\n";
    if (! rejected.empty())
        s << "  These crashed, hung or produced invalid audio when MiniHost test-ran them, so they're not offered.\n";
    for (const auto& r : rejected)
        s << "  " << r.name << "  (" << r.format << "): " << r.reason << "\n";

    text.setText (s, false);
    retestButton.setEnabled (! rejected.empty());
}

void PluginListView::resized()
{
    auto area = getLocalBounds().reduced (8);
    retestButton.setBounds (area.removeFromBottom (28).removeFromRight (330));
    area.removeFromBottom (6);
    text.setBounds (area);
}
