#pragma once

#include <JuceHeader.h>

#include "PluginProcessor.h"

class AdditivePianoAudioProcessorEditor final : public juce::AudioProcessorEditor
{
public:
    explicit AdditivePianoAudioProcessorEditor (AdditivePianoAudioProcessor&);
    ~AdditivePianoAudioProcessorEditor() override = default;

    void paint (juce::Graphics&) override;
    void resized() override;

private:
    class PianoPage;
    class ControlsPage;

    AdditivePianoAudioProcessor& ownerProcessor;
    juce::TabbedComponent tabs { juce::TabbedButtonBar::TabsAtTop };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (AdditivePianoAudioProcessorEditor)
};
