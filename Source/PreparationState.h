#pragma once

#include <JuceHeader.h>

#include "DSP/FeltPianoEngine.h"

// The prepared-piano list (FakePiano#14) lives in the plug-in state as a
// PREPARATIONS child with four PREP children, so it is saved with the session
// and the presets. Only the message thread touches the tree.
namespace fakepiano::preparation
{
inline const juce::Identifier listType { "PREPARATIONS" };
inline const juce::Identifier itemType { "PREP" };
inline const juce::Identifier typeId { "type" };
inline const juce::Identifier lowId { "low" };
inline const juce::Identifier highId { "high" };
inline const juce::Identifier positionId { "position" };
inline const juce::Identifier amountId { "amount" };

inline const juce::StringArray& typeNames()
{
    static const juce::StringArray names { "None", "Bolt", "Rubber", "Paper" };
    return names;
}

// Reads the list; a missing or short list reads as "nothing on the strings".
inline FeltPianoEngine::Preparations read (const juce::ValueTree& state)
{
    FeltPianoEngine::Preparations list {};
    const auto tree = state.getChildWithName (listType);
    for (int i = 0; i < FeltPianoEngine::maximumPreparations && i < tree.getNumChildren(); ++i)
    {
        const auto item = tree.getChild (i);
        auto& p = list[static_cast<std::size_t> (i)];
        p.type = static_cast<PreparationType> (juce::jlimit (0, 3, static_cast<int> (item.getProperty (typeId, 0))));
        p.lowNote = juce::jlimit (FeltPianoEngine::minimumMidiNote, FeltPianoEngine::maximumMidiNote,
                                  static_cast<int> (item.getProperty (lowId, 48)));
        p.highNote = juce::jlimit (FeltPianoEngine::minimumMidiNote, FeltPianoEngine::maximumMidiNote,
                                   static_cast<int> (item.getProperty (highId, 55)));
        p.position = juce::jlimit (0.02f, 0.5f, static_cast<float> (item.getProperty (positionId, 0.12)));
        p.amount = juce::jlimit (0.0f, 1.0f, static_cast<float> (item.getProperty (amountId, 1.0)));
    }
    return list;
}

// The list's tree, made with four empty rows if it isn't there yet.
inline juce::ValueTree getOrCreate (juce::ValueTree state)
{
    auto tree = state.getChildWithName (listType);
    if (! tree.isValid())
    {
        tree = juce::ValueTree (listType);
        state.appendChild (tree, nullptr);
    }
    while (tree.getNumChildren() < FeltPianoEngine::maximumPreparations)
    {
        juce::ValueTree item (itemType);
        item.setProperty (typeId, 0, nullptr);
        item.setProperty (lowId, 48, nullptr);
        item.setProperty (highId, 55, nullptr);
        item.setProperty (positionId, 0.12, nullptr);
        item.setProperty (amountId, 1.0, nullptr);
        tree.appendChild (item, nullptr);
    }
    return tree;
}

inline void write (juce::ValueTree state, const FeltPianoEngine::Preparations& list)
{
    auto tree = getOrCreate (state);
    for (int i = 0; i < FeltPianoEngine::maximumPreparations; ++i)
    {
        auto item = tree.getChild (i);
        const auto& p = list[static_cast<std::size_t> (i)];
        item.setProperty (typeId, static_cast<int> (p.type), nullptr);
        item.setProperty (lowId, p.lowNote, nullptr);
        item.setProperty (highId, p.highNote, nullptr);
        item.setProperty (positionId, p.position, nullptr);
        item.setProperty (amountId, p.amount, nullptr);
    }
}
} // namespace fakepiano::preparation
