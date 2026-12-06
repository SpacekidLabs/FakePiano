#pragma once

#include <JuceHeader.h>

#include "DSP/FeltPianoEngine.h"
#include "Presets.h"

#include <array>
#include <atomic>

struct MTSClient; // MTS-ESP, ThirdParty/mts-esp/libMTSClient.h

class FakePianoAudioProcessor final : public juce::AudioProcessor,
                                       private juce::ValueTree::Listener
{
public:
    FakePianoAudioProcessor();
    ~FakePianoAudioProcessor() override;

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

    // For the editor: notes played on the on-screen keys (and the host's notes,
    // so the keys move), the output peak since the last call, and the presets.
    juce::MidiKeyboardState& getKeyboardState() noexcept { return keyboardState; }
    // the felt rail as the engine has it: the lever or the middle pedal
    bool isFeltMuteOn() const noexcept { return engine.isFeltMuteOn(); }
    float takePeak (int channel) noexcept { return peaks[static_cast<std::size_t> (channel)].exchange (0.0f); }
    fakepiano::PresetManager& getPresets() noexcept { return presets; }

    // The felt mute also follows the middle pedal (CC 66), where an upright
    // keeps its felt rail (FakePiano#15).
    static constexpr int feltMuteController = 66;

private:
    void updateEngineParameters() noexcept;
    // the preparation list, from the state tree to the audio thread
    void publishPreparations();
    void valueTreePropertyChanged (juce::ValueTree&, const juce::Identifier&) override { publishPreparations(); }
    void valueTreeChildAdded (juce::ValueTree&, juce::ValueTree&) override { publishPreparations(); }
    void valueTreeChildRemoved (juce::ValueTree&, juce::ValueTree&, int) override { publishPreparations(); }
    void valueTreeRedirected (juce::ValueTree&) override { publishPreparations(); }
    juce::SpinLock preparationLock;
    fakepiano::FeltPianoEngine::Preparations pendingPreparations {};
    std::atomic<bool> preparationsChanged { false };
    void handleMidiMessage (const juce::MidiMessage& message) noexcept;
    void tuneIdleKeys() noexcept;

    MTSClient* mtsClient = nullptr;
    int tuningCursor = 0;
    bool middlePedalDown = false;
    fakepiano::FeltPianoEngine engine;
    juce::AudioProcessorValueTreeState parameterState;
    fakepiano::PresetManager presets { parameterState };
    juce::MidiKeyboardState keyboardState;
    std::array<std::atomic<float>, 2> peaks {};

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (FakePianoAudioProcessor)
};
