#include "PluginProcessor.h"
#include "PluginEditor.h"

namespace
{
constexpr auto feltParameter = "felt";
constexpr auto dynamicsParameter = "dynamics";
constexpr auto mechanicsParameter = "mechanics";
constexpr auto imperfectionParameter = "imperfection";
constexpr auto stereoParameter = "stereo";
constexpr auto outputParameter = "output";
} // namespace

UprightAudioProcessor::UprightAudioProcessor()
    : AudioProcessor (BusesProperties().withOutput ("Output", juce::AudioChannelSet::stereo(), true)),
      parameterState (*this, nullptr, "PARAMETERS", createParameterLayout())
{
}

void UprightAudioProcessor::prepareToPlay (double newSampleRate, int)
{
    updateEngineParameters();
    engine.prepare (newSampleRate);
    updateEngineParameters();
}

void UprightAudioProcessor::releaseResources()
{
    engine.allNotesOff (true);
}

bool UprightAudioProcessor::isBusesLayoutSupported (const BusesLayout& layouts) const
{
    return layouts.getMainInputChannelSet().isDisabled()
           && layouts.getMainOutputChannelSet() == juce::AudioChannelSet::stereo();
}

void UprightAudioProcessor::processBlock (juce::AudioBuffer<float>& buffer,
                                                juce::MidiBuffer& midiMessages)
{
    juce::ScopedNoDenormals noDenormals;
    buffer.clear();
    updateEngineParameters();
    keyboardState.processNextMidiBuffer (midiMessages, 0, buffer.getNumSamples(), true);

    auto event = midiMessages.cbegin();
    const auto eventEnd = midiMessages.cend();
    auto* left = buffer.getWritePointer (0);
    auto* right = buffer.getNumChannels() > 1 ? buffer.getWritePointer (1) : nullptr;

    for (int sampleIndex = 0; sampleIndex < buffer.getNumSamples(); ++sampleIndex)
    {
        while (event != eventEnd && (*event).samplePosition <= sampleIndex)
        {
            handleMidiMessage ((*event).getMessage());
            ++event;
        }

        const auto sample = engine.processSample();
        left[sampleIndex] = sample.left;
        if (right != nullptr)
            right[sampleIndex] = sample.right;
    }

    for (int channel = 0; channel < juce::jmin (2, buffer.getNumChannels()); ++channel)
    {
        auto& peak = peaks[static_cast<std::size_t> (channel)];
        const auto level = buffer.getMagnitude (channel, 0, buffer.getNumSamples());
        if (level > peak.load())
            peak.store (level);
    }
}

juce::AudioProcessorEditor* UprightAudioProcessor::createEditor()
{
    return new UprightAudioProcessorEditor (*this);
}

bool UprightAudioProcessor::hasEditor() const
{
    return true;
}

const juce::String UprightAudioProcessor::getName() const
{
    return JucePlugin_Name;
}

bool UprightAudioProcessor::acceptsMidi() const
{
    return true;
}

bool UprightAudioProcessor::producesMidi() const
{
    return false;
}

bool UprightAudioProcessor::isMidiEffect() const
{
    return false;
}

double UprightAudioProcessor::getTailLengthSeconds() const
{
    return 9.0;
}

int UprightAudioProcessor::getNumPrograms()
{
    return 1;
}

int UprightAudioProcessor::getCurrentProgram()
{
    return 0;
}

void UprightAudioProcessor::setCurrentProgram (int)
{
}

const juce::String UprightAudioProcessor::getProgramName (int)
{
    return "Felt Upright";
}

void UprightAudioProcessor::changeProgramName (int, const juce::String&)
{
}

void UprightAudioProcessor::getStateInformation (juce::MemoryBlock& destinationData)
{
    if (auto xml = parameterState.copyState().createXml())
        copyXmlToBinary (*xml, destinationData);
}

void UprightAudioProcessor::setStateInformation (const void* data, int sizeInBytes)
{
    if (auto xml = getXmlFromBinary (data, sizeInBytes))
        if (xml->hasTagName (parameterState.state.getType()))
            parameterState.replaceState (juce::ValueTree::fromXml (*xml));

}

juce::AudioProcessorValueTreeState& UprightAudioProcessor::getParameterState() noexcept
{
    return parameterState;
}

const juce::AudioProcessorValueTreeState&
UprightAudioProcessor::getParameterState() const noexcept
{
    return parameterState;
}

juce::AudioProcessorValueTreeState::ParameterLayout
UprightAudioProcessor::createParameterLayout()
{
    juce::AudioProcessorValueTreeState::ParameterLayout layout;
    const juce::NormalisableRange<float> unitRange { 0.0f, 1.0f, 0.001f };

    layout.add (std::make_unique<juce::AudioParameterFloat> (
        juce::ParameterID { feltParameter, 1 }, "Felt", unitRange, 0.65f));
    layout.add (std::make_unique<juce::AudioParameterFloat> (
        juce::ParameterID { dynamicsParameter, 1 }, "Dynamics", unitRange, 0.65f));
    layout.add (std::make_unique<juce::AudioParameterFloat> (
        juce::ParameterID { mechanicsParameter, 1 }, "Mechanics", unitRange, 0.70f));
    layout.add (std::make_unique<juce::AudioParameterFloat> (
        juce::ParameterID { imperfectionParameter, 1 }, "Imperfection", unitRange, 0.55f));
    layout.add (std::make_unique<juce::AudioParameterFloat> (
        juce::ParameterID { stereoParameter, 1 }, "Stereo", unitRange, 0.75f));
    layout.add (std::make_unique<juce::AudioParameterFloat> (
        juce::ParameterID { outputParameter, 1 }, "Output",
        juce::NormalisableRange<float> { -24.0f, 6.0f, 0.1f }, -6.0f,
        juce::AudioParameterFloatAttributes().withLabel ("dB")));
    return layout;
}

void UprightAudioProcessor::updateEngineParameters() noexcept
{
    upright::FeltPianoParameters values;
    values.felt = parameterState.getRawParameterValue (feltParameter)->load();
    values.dynamics = parameterState.getRawParameterValue (dynamicsParameter)->load();
    values.mechanics = parameterState.getRawParameterValue (mechanicsParameter)->load();
    values.imperfection = parameterState.getRawParameterValue (imperfectionParameter)->load();
    values.stereoWidth = parameterState.getRawParameterValue (stereoParameter)->load();
    values.outputDb = parameterState.getRawParameterValue (outputParameter)->load();
    engine.setParameters (values);
}

void UprightAudioProcessor::handleMidiMessage (const juce::MidiMessage& message) noexcept
{
    if (message.isNoteOn())
        engine.noteOn (message.getNoteNumber(), message.getFloatVelocity());
    else if (message.isNoteOff())
        engine.noteOff (message.getNoteNumber());
    else if (message.isController() && message.getControllerNumber() == 64)
        engine.setSustainPedal (message.getControllerValue() >= 64);
    else if (message.isAllNotesOff())
        engine.allNotesOff (false);
    else if (message.isAllSoundOff())
        engine.allNotesOff (true);
}

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return new UprightAudioProcessor();
}
