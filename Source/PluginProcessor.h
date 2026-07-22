#pragma once

#include <JuceHeader.h>

#include "DSP/FeltPianoEngine.h"

class AdditivePianoAudioProcessor final : public juce::AudioProcessor
{
public:
    AdditivePianoAudioProcessor();
    ~AdditivePianoAudioProcessor() override = default;

    void prepareToPlay (double sampleRate, int maximumExpectedSamplesPerBlock) override;
    void releaseResources() override;
    bool isBusesLayoutSupported (const BusesLayout& layouts) const override;
    void processBlock (juce::AudioBuffer<float>&, juce::MidiBuffer&) override;

    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override;

    const juce::String getName() const override;
    bool acceptsMidi() const override;
    bool producesMidi() const override;
    bool isMidiEffect() const override;
    double getTailLengthSeconds() const override;

    int getNumPrograms() override;
    int getCurrentProgram() override;
    void setCurrentProgram (int index) override;
    const juce::String getProgramName (int index) override;
    void changeProgramName (int index, const juce::String& newName) override;

    void getStateInformation (juce::MemoryBlock& destinationData) override;
    void setStateInformation (const void* data, int sizeInBytes) override;

    juce::AudioProcessorValueTreeState& getParameterState() noexcept;
    [[nodiscard]] const juce::AudioProcessorValueTreeState& getParameterState() const noexcept;

    static juce::AudioProcessorValueTreeState::ParameterLayout createParameterLayout();

private:
    void updateEngineParameters() noexcept;
    void handleMidiMessage (const juce::MidiMessage& message) noexcept;

    additivepiano::FeltPianoEngine engine;
    juce::AudioProcessorValueTreeState parameterState;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (AdditivePianoAudioProcessor)
};
