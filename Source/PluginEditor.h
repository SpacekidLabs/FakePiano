#pragma once

#include <JuceHeader.h>

#include "PluginProcessor.h"

#include <array>
#include <bitset>

// The editor is drawn at a design size of 780 x 440 points and scaled as a whole
// when the window is resized. The piano is a Blender render (Resources/ui,
// made by Tools/gui-render/upright_player.py); controls are drawn on top.
class UprightAudioProcessorEditor final : public juce::AudioProcessorEditor,
                                          private juce::Timer
{
public:
    explicit UprightAudioProcessorEditor (UprightAudioProcessor&);
    ~UprightAudioProcessorEditor() override;

    void paint (juce::Graphics&) override;
    void resized() override;

    static constexpr int designWidth = 780;
    static constexpr int designHeight = 440;

private:
    class Style;
    class Knob;
    class PresetBox;
    class Meter;
    class Keys;
    class Content;

    void timerCallback() override;
    void showSaveDialog();
    void showHelp();

    UprightAudioProcessor& ownerProcessor;
    std::unique_ptr<Style> style;
    std::unique_ptr<Content> content;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (UprightAudioProcessorEditor)
};
