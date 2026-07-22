#include "PluginEditor.h"

#include <array>

namespace
{
const auto background = juce::Colour::fromRGB (25, 23, 21);
const auto panel = juce::Colour::fromRGB (39, 36, 32);
const auto warmWhite = juce::Colour::fromRGB (231, 221, 202);
const auto feltRed = juce::Colour::fromRGB (125, 55, 47);
const auto brass = juce::Colour::fromRGB (177, 139, 79);
} // namespace

class AdditivePianoAudioProcessorEditor::PianoPage final : public juce::Component
{
public:
    void paint (juce::Graphics& graphics) override
    {
        graphics.fillAll (background);
        const auto area = getLocalBounds().toFloat();

        graphics.setColour (warmWhite);
        graphics.setFont (juce::FontOptions (34.0f, juce::Font::bold));
        graphics.drawFittedText ("ADDITIVE PIANO", getLocalBounds().removeFromTop (75),
                                 juce::Justification::centredBottom, 1);

        graphics.setColour (warmWhite.withAlpha (0.62f));
        graphics.setFont (juce::FontOptions (14.0f));
        graphics.drawFittedText ("sample-free  /  procedural felt upright",
                                 getLocalBounds().withTrimmedTop (78).removeFromTop (28),
                                 juce::Justification::centred, 1);

        auto keyboard = area.reduced (46.0f, 28.0f);
        keyboard = keyboard.withTop (152.0f).withHeight (142.0f);
        graphics.setColour (juce::Colours::black.withAlpha (0.42f));
        graphics.fillRoundedRectangle (keyboard.translated (0.0f, 5.0f), 5.0f);

        constexpr int whiteKeyCount = 36;
        const auto whiteWidth = keyboard.getWidth() / static_cast<float> (whiteKeyCount);
        for (int key = 0; key < whiteKeyCount; ++key)
        {
            auto keyArea = juce::Rectangle<float> (keyboard.getX() + key * whiteWidth,
                                                   keyboard.getY(), whiteWidth + 0.5f,
                                                   keyboard.getHeight());
            graphics.setColour (key % 7 == 2 ? warmWhite.darker (0.04f) : warmWhite);
            graphics.fillRect (keyArea.reduced (0.7f, 0.0f));
        }

        constexpr std::array<int, 5> blackPattern { 0, 1, 3, 4, 5 };
        for (int octave = 0; octave < 5; ++octave)
        {
            for (const auto position : blackPattern)
            {
                const auto whiteIndex = octave * 7 + position + 1;
                if (whiteIndex >= whiteKeyCount)
                    continue;
                const auto blackArea = juce::Rectangle<float> (
                    keyboard.getX() + whiteIndex * whiteWidth - whiteWidth * 0.31f,
                    keyboard.getY(), whiteWidth * 0.62f, keyboard.getHeight() * 0.62f);
                graphics.setColour (juce::Colour::fromRGB (20, 19, 18));
                graphics.fillRoundedRectangle (blackArea, 2.0f);
            }
        }

        graphics.setColour (feltRed);
        graphics.fillRect (keyboard.getX(), keyboard.getY() - 5.0f,
                           keyboard.getWidth(), 5.0f);
        graphics.setColour (brass.withAlpha (0.75f));
        graphics.setFont (juce::FontOptions (12.0f));
        graphics.drawFittedText ("MIDI 36-96  |  C1-C6 IN ABLETON LIVE",
                                 getLocalBounds().removeFromBottom (34),
                                 juce::Justification::centred, 1);
    }
};

class AdditivePianoAudioProcessorEditor::ControlsPage final : public juce::Component
{
public:
    class ParameterKnob final : public juce::Component
    {
    public:
        ParameterKnob (juce::AudioProcessorValueTreeState& state,
                       const juce::String& parameterId,
                       const juce::String& title,
                       const juce::String& suffix = {})
        {
            label.setText (title, juce::dontSendNotification);
            label.setJustificationType (juce::Justification::centred);
            label.setColour (juce::Label::textColourId, warmWhite);
            label.setFont (juce::FontOptions (13.0f, juce::Font::bold));
            addAndMakeVisible (label);

            slider.setSliderStyle (juce::Slider::RotaryHorizontalVerticalDrag);
            slider.setTextBoxStyle (juce::Slider::TextBoxBelow, false, 66, 20);
            slider.setColour (juce::Slider::rotarySliderFillColourId, brass);
            slider.setColour (juce::Slider::rotarySliderOutlineColourId,
                              warmWhite.withAlpha (0.16f));
            slider.setColour (juce::Slider::thumbColourId, warmWhite);
            slider.setColour (juce::Slider::textBoxTextColourId, warmWhite);
            slider.setColour (juce::Slider::textBoxBackgroundColourId,
                              juce::Colours::transparentBlack);
            slider.setColour (juce::Slider::textBoxOutlineColourId,
                              juce::Colours::transparentBlack);
            slider.setTextValueSuffix (suffix);
            addAndMakeVisible (slider);

            attachment = std::make_unique<juce::AudioProcessorValueTreeState::SliderAttachment> (
                state, parameterId, slider);
        }

        void resized() override
        {
            auto bounds = getLocalBounds();
            label.setBounds (bounds.removeFromTop (24));
            slider.setBounds (bounds.reduced (5));
        }

    private:
        juce::Label label;
        juce::Slider slider;
        std::unique_ptr<juce::AudioProcessorValueTreeState::SliderAttachment> attachment;
    };

    explicit ControlsPage (juce::AudioProcessorValueTreeState& state)
    {
        constexpr std::array<const char*, 6> ids {
            "felt", "dynamics", "mechanics", "imperfection", "stereo", "output"
        };
        constexpr std::array<const char*, 6> titles {
            "FELT", "DYNAMICS", "MECHANICS", "IMPERFECTION", "STEREO", "OUTPUT"
        };

        for (std::size_t index = 0; index < knobs.size(); ++index)
        {
            knobs[index] = std::make_unique<ParameterKnob> (
                state, ids[index], titles[index], index == 5 ? " dB" : juce::String {});
            addAndMakeVisible (*knobs[index]);
        }
    }

    void paint (juce::Graphics& graphics) override
    {
        graphics.fillAll (background);
        graphics.setColour (panel);
        graphics.fillRoundedRectangle (getLocalBounds().reduced (28).toFloat(), 10.0f);
        graphics.setColour (warmWhite.withAlpha (0.55f));
        graphics.setFont (juce::FontOptions (13.0f));
        graphics.drawFittedText ("ONE INSTRUMENT, SIX WAYS TO SHAPE ITS TOUCH",
                                 getLocalBounds().removeFromTop (62),
                                 juce::Justification::centredBottom, 1);
    }

    void resized() override
    {
        auto area = getLocalBounds().reduced (42, 76);
        const auto width = area.getWidth() / 3;
        const auto height = area.getHeight() / 2;
        for (int row = 0; row < 2; ++row)
            for (int column = 0; column < 3; ++column)
                knobs[static_cast<std::size_t> (row * 3 + column)]->setBounds (
                    area.getX() + column * width, area.getY() + row * height, width, height);
    }

private:
    std::array<std::unique_ptr<ParameterKnob>, 6> knobs;
};

AdditivePianoAudioProcessorEditor::AdditivePianoAudioProcessorEditor (
    AdditivePianoAudioProcessor& owner)
    : AudioProcessorEditor (&owner), ownerProcessor (owner)
{
    tabs.setColour (juce::TabbedComponent::backgroundColourId, background);
    tabs.setColour (juce::TabbedComponent::outlineColourId, juce::Colours::transparentBlack);
    tabs.setTabBarDepth (36);
    tabs.addTab ("PIANO", background, new PianoPage(), true);
    tabs.addTab ("CONTROLS", background,
                 new ControlsPage (ownerProcessor.getParameterState()), true);
    addAndMakeVisible (tabs);
    setResizable (true, true);
    setResizeLimits (620, 360, 1000, 700);
    setSize (780, 440);
}

void AdditivePianoAudioProcessorEditor::paint (juce::Graphics& graphics)
{
    graphics.fillAll (background);
}

void AdditivePianoAudioProcessorEditor::resized()
{
    tabs.setBounds (getLocalBounds());
}
