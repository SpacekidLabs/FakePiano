#pragma once

#include <JuceHeader.h>

// "Update available" banner (SpaceKidLabs website#110), the JUCE twin of update_check.rs in BIRD, GENDY and PV Synth.
//
// When the editor opens, a background thread asks https://spacekidlabs.com/api/update/<slug> for the latest release,
// at most once a day (the answer is kept in updates.json in the plugin's settings folder). If it is newer than this
// build, the banner shows and links to the GitHub release page (on Windows, to the Windows zip). Nothing runs on the
// audio thread, and when the site can't be reached nothing is shown.
//
// SPACEKIDLABS_UPDATE_TEST=1 counts the installed version as 0.0.0 and ignores the once-a-day limit and "Not now";
// SPACEKIDLABS_UPDATE_OFF=1 turns the check off (the tests and the showcase recorder set it).
//
// Drawn in the lab paper look: a card with an ink outline, and "Get the update" filled with the plug-in's accent.
// The editor's LookAndFeel draws the buttons (a toggled-on button is the filled one).
class UpdateBanner : public juce::Component
{
public:
    UpdateBanner (juce::String slug, juce::String name, juce::String currentVersion, juce::Colour accent);

    void paint (juce::Graphics&) override;
    void resized() override;

    // The size the editor gives it, in design points
    static constexpr int width = 564, height = 46;

    // Called on the message thread when the banner appears, so the editor can place it
    std::function<void()> onShow;

    static bool isNewer (const juce::String& latest, const juce::String& current);
    static juce::File settingsFile (const juce::String& name);

private:
    void found (const juce::String& version, const juce::String& link);
    void save (std::function<void (juce::DynamicObject&)> change);

    juce::String slug, name, current, latest, url;
    juce::Colour accent;
    static constexpr int textWidth = 200;
    juce::TextButton getButton { "Get the update" }, notNowButton { "Not now" }, stopButton { "Stop checking" };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (UpdateBanner)
};
