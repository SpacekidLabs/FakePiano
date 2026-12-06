#include "PluginProcessor.h"
#include "PreparationState.h"
#include "PluginEditor.h"

#include "libMTSClient.h"

namespace
{
constexpr auto feltParameter = "felt";
constexpr auto dynamicsParameter = "dynamics";
constexpr auto mechanicsParameter = "mechanics";
constexpr auto imperfectionParameter = "imperfection";
constexpr auto stereoParameter = "stereo";
constexpr auto outputParameter = "output";
constexpr auto realismParameter = "realism";
constexpr auto feltMuteParameter = "feltmute";
constexpr auto prepareParameter = "prepare";
} // namespace

FakePianoAudioProcessor::FakePianoAudioProcessor()
    : AudioProcessor (BusesProperties().withOutput ("Output", juce::AudioChannelSet::stereo(), true)),
      parameterState (*this, nullptr, "PARAMETERS", createParameterLayout())
{
    mtsClient = MTS_RegisterClient();
    parameterState.state.addListener (this);
    publishPreparations();
}

void FakePianoAudioProcessor::publishPreparations()
{
    const auto list = fakepiano::preparation::read (parameterState.state);
    const juce::SpinLock::ScopedLockType lock (preparationLock);
    pendingPreparations = list;
    preparationsChanged.store (true);
}

FakePianoAudioProcessor::~FakePianoAudioProcessor()
{
    parameterState.state.removeListener (this);
    if (mtsClient != nullptr)
        MTS_DeregisterClient (mtsClient);
}

void FakePianoAudioProcessor::prepareToPlay (double newSampleRate, int)
{
    updateEngineParameters();
    engine.prepare (newSampleRate);
    updateEngineParameters();
}

void FakePianoAudioProcessor::releaseResources()
{
    engine.allNotesOff (true);
}

bool FakePianoAudioProcessor::isBusesLayoutSupported (const BusesLayout& layouts) const
{
    return layouts.getMainInputChannelSet().isDisabled()
           && layouts.getMainOutputChannelSet() == juce::AudioChannelSet::stereo();
}

void FakePianoAudioProcessor::processBlock (juce::AudioBuffer<float>& buffer,
                                                juce::MidiBuffer& midiMessages)
{
    juce::ScopedNoDenormals noDenormals;
    buffer.clear();
    updateEngineParameters();
    if (preparationsChanged.load())
    {
        const juce::SpinLock::ScopedTryLockType lock (preparationLock);
        if (lock.isLocked())
        {
            engine.setPreparations (pendingPreparations);
            preparationsChanged.store (false);
        }
    }
    keyboardState.processNextMidiBuffer (midiMessages, 0, buffer.getNumSamples(), true);
    tuneIdleKeys();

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

juce::AudioProcessorEditor* FakePianoAudioProcessor::createEditor()
{
    return new FakePianoAudioProcessorEditor (*this);
}

bool FakePianoAudioProcessor::hasEditor() const
{
    return true;
}

const juce::String FakePianoAudioProcessor::getName() const
{
    return JucePlugin_Name;
}

bool FakePianoAudioProcessor::acceptsMidi() const
{
    return true;
}

bool FakePianoAudioProcessor::producesMidi() const
{
    return false;
}

bool FakePianoAudioProcessor::isMidiEffect() const
{
    return false;
}

double FakePianoAudioProcessor::getTailLengthSeconds() const
{
    return 9.0;
}

int FakePianoAudioProcessor::getNumPrograms()
{
    return 1;
}

int FakePianoAudioProcessor::getCurrentProgram()
{
    return 0;
}

void FakePianoAudioProcessor::setCurrentProgram (int)
{
}

const juce::String FakePianoAudioProcessor::getProgramName (int)
{
    return "Felt Upright";
}

void FakePianoAudioProcessor::changeProgramName (int, const juce::String&)
{
}

void FakePianoAudioProcessor::getStateInformation (juce::MemoryBlock& destinationData)
{
    if (auto xml = parameterState.copyState().createXml())
        copyXmlToBinary (*xml, destinationData);
}

void FakePianoAudioProcessor::setStateInformation (const void* data, int sizeInBytes)
{
    if (auto xml = getXmlFromBinary (data, sizeInBytes))
        if (xml->hasTagName (parameterState.state.getType()))
            parameterState.replaceState (juce::ValueTree::fromXml (*xml));

}

juce::AudioProcessorValueTreeState& FakePianoAudioProcessor::getParameterState() noexcept
{
    return parameterState;
}

const juce::AudioProcessorValueTreeState&
FakePianoAudioProcessor::getParameterState() const noexcept
{
    return parameterState;
}

juce::AudioProcessorValueTreeState::ParameterLayout
FakePianoAudioProcessor::createParameterLayout()
{
    juce::AudioProcessorValueTreeState::ParameterLayout layout;
    const juce::NormalisableRange<float> unitRange { 0.0f, 1.0f, 0.001f };

    layout.add (std::make_unique<juce::AudioParameterFloat> (
        juce::ParameterID { realismParameter, 1 }, "Realism", unitRange, 0.5f));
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
    layout.add (std::make_unique<juce::AudioParameterBool> (
        juce::ParameterID { feltMuteParameter, 1 }, "Felt Mute", false));
    layout.add (std::make_unique<juce::AudioParameterFloat> (
        juce::ParameterID { prepareParameter, 1 }, "Prepare", unitRange, 0.0f));
    return layout;
}

void FakePianoAudioProcessor::updateEngineParameters() noexcept
{
    fakepiano::FeltPianoParameters values;
    values.felt = parameterState.getRawParameterValue (feltParameter)->load();
    values.dynamics = parameterState.getRawParameterValue (dynamicsParameter)->load();
    values.mechanics = parameterState.getRawParameterValue (mechanicsParameter)->load();
    values.imperfection = parameterState.getRawParameterValue (imperfectionParameter)->load();
    values.stereoWidth = parameterState.getRawParameterValue (stereoParameter)->load();
    values.outputDb = parameterState.getRawParameterValue (outputParameter)->load();
    values.realism = parameterState.getRawParameterValue (realismParameter)->load();
    engine.setParameters (values);
    // the felt rail: the editor's lever (saved with the sound) or the middle pedal
    engine.setFeltMute (parameterState.getRawParameterValue (feltMuteParameter)->load() > 0.5f
                        || middlePedalDown);
    engine.setPrepareAmount (parameterState.getRawParameterValue (prepareParameter)->load());
}

void FakePianoAudioProcessor::tuneIdleKeys() noexcept
{
    // Re-stringing a key takes a fraction of a millisecond, so after a tuning
    // change the silent keys follow two per block (all 61 within ~0.1 s at
    // 128 samples); a key struck before its turn is re-strung at the strike.
    if (mtsClient == nullptr || ! MTS_HasMaster (mtsClient))
        return;
    constexpr int firstKey = fakepiano::FeltPianoEngine::minimumMidiNote;
    constexpr int keyCount = fakepiano::FeltPianoEngine::numberOfKeys;
    auto retuned = 0;
    for (int checked = 0; checked < keyCount && retuned < 2; ++checked)
    {
        const auto note = firstKey + tuningCursor;
        tuningCursor = (tuningCursor + 1) % keyCount;
        if (MTS_ShouldFilterNote (mtsClient, static_cast<char> (note), -1))
            continue;
        const auto frequency = MTS_NoteToFrequency (mtsClient, static_cast<char> (note), -1);
        if (engine.tuneIdleKey (note, static_cast<float> (frequency)))
            ++retuned;
    }
}

void FakePianoAudioProcessor::handleMidiMessage (const juce::MidiMessage& message) noexcept
{
    if (message.isNoteOn())
    {
        // With an MTS-ESP master each key takes the master's pitch for this
        // note and channel; notes the master leaves out of its scale are skipped.
        const auto note = static_cast<char> (message.getNoteNumber());
        const auto channel = static_cast<signed char> (message.getChannel() - 1);
        auto frequency = 0.0f;
        if (mtsClient != nullptr && MTS_HasMaster (mtsClient))
        {
            if (MTS_ShouldFilterNote (mtsClient, note, channel))
                return;
            frequency = static_cast<float> (MTS_NoteToFrequency (mtsClient, note, channel));
        }
        engine.noteOn (message.getNoteNumber(), message.getFloatVelocity(), frequency);
    }
    else if (message.isNoteOff())
        engine.noteOff (message.getNoteNumber());
    else if (message.isController() && message.getControllerNumber() == 64)
        engine.setSustainPedal (message.getControllerValue() >= 64);
    else if (message.isController() && message.getControllerNumber() == feltMuteController)
    {
        middlePedalDown = message.getControllerValue() >= 64;
        updateEngineParameters();
    }
    else if (message.isAllNotesOff())
        engine.allNotesOff (false);
    else if (message.isAllSoundOff())
        engine.allNotesOff (true);
}

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return new FakePianoAudioProcessor();
}
