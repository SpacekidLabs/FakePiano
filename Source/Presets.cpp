#include "Presets.h"

namespace fakepiano
{
namespace
{
// Output trims of the felt-mute presets, levelled against Felt Upright
// (Tests: "felt mute presets sit level").
constexpr float feltRailDb = 6.0f;
constexpr float mutedRoomDb = 4.5f;
constexpr std::array<const char*, 8> parameterIds {
    "felt", "dynamics", "mechanics", "imperfection", "stereo", "output", "realism", "feltmute"
};

struct FactoryPreset
{
    const char* name;
    // felt, dynamics, mechanics, imperfection, stereo, output dB, realism,
    // felt mute (0 or 1)
    std::array<float, 8> values;
};

// Ordered from the most synthetic to the most real. Felt Upright (50 %
// Realism) is the canonical sound.
constexpr std::array<FactoryPreset, 10> factory { {
    { "Felt Upright",     { 0.65f, 0.65f, 0.70f, 0.55f, 0.75f, -6.0f, 0.50f, 0.0f } },
    { "Glass Felt",       { 0.60f, 0.70f, 0.40f, 0.30f, 0.85f, -6.0f, 0.03f, 0.0f } },
    { "Clean and Wide",   { 0.50f, 0.70f, 0.30f, 0.20f, 1.00f, -6.0f, 0.22f, 0.0f } },
    { "Close and Quiet",  { 0.75f, 0.35f, 0.90f, 0.40f, 0.40f, -4.0f, 0.40f, 0.0f } },
    { "Felt Rail",        { 0.70f, 0.55f, 0.80f, 0.50f, 0.55f, feltRailDb, 0.45f, 1.0f } },
    { "Night Felt",       { 0.85f, 0.45f, 0.55f, 0.45f, 0.60f, -5.0f, 0.62f, 0.0f } },
    { "Muted Room",       { 0.60f, 0.65f, 0.85f, 0.60f, 0.80f, mutedRoomDb, 0.80f, 1.0f } },
    { "Bright Felt",      { 0.30f, 0.75f, 0.60f, 0.45f, 0.80f, -7.0f, 0.72f, 0.0f } },
    { "Old Room Upright", { 0.55f, 0.65f, 0.75f, 0.85f, 0.80f, -6.0f, 0.88f, 0.0f } },
    { "Full Room",        { 0.45f, 0.75f, 0.80f, 0.60f, 0.90f, -7.0f, 1.00f, 0.0f } },
} };

const juce::Identifier presetProperty { "preset" };
constexpr auto fileExtension = ".fakepianopreset";
} // namespace

PresetManager::PresetManager (juce::AudioProcessorValueTreeState& parameterState)
    : state (parameterState)
{
    if (! state.state.hasProperty (presetProperty))
        state.state.setProperty (presetProperty, factory[0].name, nullptr);
}

int PresetManager::getNumFactory() const noexcept
{
    return static_cast<int> (factory.size());
}

juce::StringArray PresetManager::getFactoryNames() const
{
    juce::StringArray names;
    for (const auto& preset : factory)
        names.add (preset.name);
    return names;
}

juce::StringArray PresetManager::getUserNames()
{
    refreshUserFiles();
    juce::StringArray names;
    for (const auto& file : userFiles)
        names.add (file.getFileNameWithoutExtension());
    return names;
}

juce::String PresetManager::getCurrentName() const
{
    return state.state.getProperty (presetProperty, factory[0].name).toString();
}

void PresetManager::loadFactory (int index)
{
    if (! juce::isPositiveAndBelow (index, getNumFactory()))
        return;
    const auto& preset = factory[static_cast<std::size_t> (index)];
    setValues (preset.values);
    setCurrentName (preset.name);
}

void PresetManager::loadUser (int index)
{
    refreshUserFiles();
    if (! juce::isPositiveAndBelow (index, userFiles.size()))
        return;

    const auto xml = juce::parseXML (userFiles[index]);
    if (xml == nullptr || ! xml->hasTagName ("FakePianoPreset"))
        return;

    std::array<float, 8> values {};
    for (std::size_t i = 0; i < parameterIds.size(); ++i)
    {
        const auto* parameter = state.getParameter (parameterIds[i]);
        // A sound saved before Realism existed was made at the midpoint,
        // and one saved before the felt mute had it off.
        const auto id = juce::String (parameterIds[i]);
        const auto fallback = id == "realism"    ? 0.5f
                              : id == "feltmute" ? 0.0f
                                                 : parameter->convertFrom0to1 (parameter->getValue());
        values[i] = static_cast<float> (xml->getDoubleAttribute (parameterIds[i], fallback));
    }
    setValues (values);
    setCurrentName (userFiles[index].getFileNameWithoutExtension());
}

void PresetManager::step (int delta)
{
    const auto factoryNames = getFactoryNames();
    const auto userNames = getUserNames();
    const auto total = factoryNames.size() + userNames.size();
    const auto current = getCurrentName();

    auto index = factoryNames.indexOf (current);
    if (index < 0 && userNames.contains (current))
        index = factoryNames.size() + userNames.indexOf (current);
    if (index < 0)
        index = delta > 0 ? -1 : 0;

    const auto next = ((index + delta) % total + total) % total;
    if (next < factoryNames.size())
        loadFactory (next);
    else
        loadUser (next - factoryNames.size());
}

void PresetManager::randomise()
{
    std::array<float, 8> values {};
    for (std::size_t i = 0; i < 5; ++i)
        values[i] = 0.1f + 0.85f * random.nextFloat();
    const auto* output = state.getParameter ("output");
    values[5] = output->convertFrom0to1 (output->getValue()); // keep the level
    values[6] = random.nextFloat();
    const auto* mute = state.getParameter ("feltmute");
    values[7] = mute->getValue() > 0.5f ? 1.0f : 0.0f; // keep the felt rail as it is
    setValues (values);
    setCurrentName ("Random");
}

bool PresetManager::saveUser (const juce::String& rawName)
{
    const auto name = juce::File::createLegalFileName (rawName.trim());
    if (name.isEmpty())
        return false;

    auto folder = getUserFolder();
    if (! folder.createDirectory())
        return false;

    juce::XmlElement xml ("FakePianoPreset");
    for (const auto* id : parameterIds)
    {
        const auto* parameter = state.getParameter (id);
        xml.setAttribute (id, parameter->convertFrom0to1 (parameter->getValue()));
    }

    if (! xml.writeTo (folder.getChildFile (name + fileExtension)))
        return false;
    setCurrentName (name);
    return true;
}

juce::File PresetManager::getUserFolder()
{
    return juce::File::getSpecialLocation (juce::File::userApplicationDataDirectory)
        .getChildFile ("Audio/Presets/SpaceKidLabs/FakePiano");
}

void PresetManager::setValues (const std::array<float, 8>& values)
{
    for (std::size_t i = 0; i < parameterIds.size(); ++i)
    {
        auto* parameter = state.getParameter (parameterIds[i]);
        parameter->beginChangeGesture();
        parameter->setValueNotifyingHost (parameter->convertTo0to1 (values[i]));
        parameter->endChangeGesture();
    }
}

void PresetManager::setCurrentName (const juce::String& name)
{
    state.state.setProperty (presetProperty, name, nullptr);
}

void PresetManager::refreshUserFiles()
{
    userFiles = getUserFolder().findChildFiles (juce::File::findFiles, false,
                                                juce::String ("*") + fileExtension);
    userFiles.sort();
}
} // namespace fakepiano
