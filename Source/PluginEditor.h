#pragma once

#include <JuceHeader.h>

#include "PluginProcessor.h"

class UprightAudioProcessorEditor final : public juce::AudioProcessorEditor
{
public:
    explicit UprightAudioProcessorEditor (UprightAudioProcessor&);
    ~UprightAudioProcessorEditor() override = default;

    void paint (juce::Graphics&) override;
    void resized() override;

private:
    class PianoPage;
    class ControlsPage;

    UprightAudioProcessor& ownerProcessor;
    juce::TabbedComponent tabs { juce::TabbedButtonBar::TabsAtTop };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (UprightAudioProcessorEditor)
};
