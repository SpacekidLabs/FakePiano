#pragma once

#include <JuceHeader.h>

#include <array>

namespace fakepiano
{
// Factory sounds live in code; your own are XML files in the user folder.
// The current name is kept in the parameter state, so it reloads with a session.
class PresetManager final
{
public:
    explicit PresetManager (juce::AudioProcessorValueTreeState& state);

    [[nodiscard]] int getNumFactory() const noexcept;
    [[nodiscard]] juce::StringArray getFactoryNames() const;
    [[nodiscard]] juce::StringArray getUserNames();
    [[nodiscard]] juce::String getCurrentName() const;

    void loadFactory (int index);
    void loadUser (int index);
    void step (int delta);   // through factory then user sounds, wrapping
    void randomise();
    bool saveUser (const juce::String& name);

    static juce::File getUserFolder();

private:
    void setValues (const std::array<float, 8>& values);
    void setCurrentName (const juce::String& name);
    void refreshUserFiles();

    juce::AudioProcessorValueTreeState& state;
    juce::Array<juce::File> userFiles;
    juce::Random random;
};
} // namespace fakepiano
