#pragma once

#include <JuceHeader.h>

#include "PluginProcessor.h"

#include <array>
#include <bitset>

// The editor is drawn at a design size of 780 x 440 points and scaled as a whole
// when the window is resized. The piano is a Blender render (Resources/ui,
// made by Tools/gui-render/fakepiano_player.py); controls are drawn on top.
class FakePianoAudioProcessorEditor final : public juce::AudioProcessorEditor,
                                          private juce::Timer
{
public:
    explicit FakePianoAudioProcessorEditor (FakePianoAudioProcessor&);
    ~FakePianoAudioProcessorEditor() override;

    void paint (juce::Graphics&) override;
    void resized() override;

    // The preparation list on its own, for FakePianoEditorSnapshot.
    static std::unique_ptr<juce::Component> createPreparationPanel (FakePianoAudioProcessor&);

    static constexpr int designWidth = 780;
    static constexpr int designHeight = 440;

private:
    class Style;
    class Knob;
    class PresetBox;
    class Meter;
    class FeltLever;
    class PreparationPanel;
    class PrepareControl;
    class Keys;
    class Content;

    void timerCallback() override;
    void showSaveDialog();

    FakePianoAudioProcessor& ownerProcessor;
    std::unique_ptr<Style> style;
    std::unique_ptr<Content> content;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (FakePianoAudioProcessorEditor)
};
