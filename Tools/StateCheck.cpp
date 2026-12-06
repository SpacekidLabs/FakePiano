// Checks that a session keeps the felt mute, Prepare and the preparation list
// (FakePiano#14, #15): load a prepared factory sound, save the state, restore
// it into a fresh processor, compare; then play it and check the sound matches.
//   FakePianoStateCheck
#include <JuceHeader.h>

#include "PluginProcessor.h"
#include "PreparationState.h"

#include <cmath>

namespace
{
std::vector<float> play (FakePianoAudioProcessor& processor)
{
    processor.setPlayConfigDetails (0, 2, 48000.0, 256);
    processor.prepareToPlay (48000.0, 256);
    std::vector<float> out;
    juce::AudioBuffer<float> buffer (2, 256);
    for (int block = 0; block < 200; ++block)
    {
        juce::MidiBuffer midi;
        if (block == 1)
            for (const auto note : { 40, 52, 64 })
                midi.addEvent (juce::MidiMessage::noteOn (1, note, 0.9f), 0);
        processor.processBlock (buffer, midi);
        for (int i = 0; i < 256; ++i)
            out.push_back (buffer.getSample (0, i));
    }
    processor.releaseResources();
    return out;
}
} // namespace

int main()
{
    const juce::ScopedJuceInitialiser_GUI gui;
    auto failures = 0;
    auto check = [&failures] (bool ok, const char* what) {
        std::printf ("%s  %s\n", ok ? "ok  " : "FAIL", what);
        failures += ok ? 0 : 1;
    };

    // the processor holds megabytes of string buffers: never on the stack
    auto firstOwner = std::make_unique<FakePianoAudioProcessor>();
    auto& first = *firstOwner;
    const auto names = first.getPresets().getFactoryNames();
    first.getPresets().loadFactory (names.indexOf ("Half Prepared"));
    juce::MemoryBlock saved;
    first.getStateInformation (saved);

    auto secondOwner = std::make_unique<FakePianoAudioProcessor>();
    auto& second = *secondOwner;
    second.setStateInformation (saved.getData(), static_cast<int> (saved.getSize()));
    const auto a = fakepiano::preparation::read (first.getParameterState().state);
    const auto b = fakepiano::preparation::read (second.getParameterState().state);
    auto same = true;
    for (std::size_t i = 0; i < a.size(); ++i)
        same = same && a[i].type == b[i].type && a[i].lowNote == b[i].lowNote && a[i].highNote == b[i].highNote
               && std::abs (a[i].position - b[i].position) < 1.0e-5f && std::abs (a[i].amount - b[i].amount) < 1.0e-5f;
    check (same && a[0].type == fakepiano::PreparationType::bolt, "the preparation list survives a saved session");
    check (second.getParameterState().getParameter ("prepare")->getValue() > 0.99f, "Prepare survives a saved session");

    const auto x = play (first);
    const auto y = play (second);
    auto identical = x.size() == y.size();
    for (std::size_t i = 0; identical && i < x.size(); ++i)
        identical = x[i] == y[i];
    check (identical, "a restored prepared session sounds the same");

    // back to an unprepared sound: the list empties, and it sounds like the piano
    second.getPresets().loadFactory (names.indexOf ("Felt Upright"));
    auto plainOwner = std::make_unique<FakePianoAudioProcessor>();
    auto& plain = *plainOwner;
    const auto p = play (plain);
    const auto q = play (second);
    auto plainSame = p.size() == q.size();
    for (std::size_t i = 0; plainSame && i < p.size(); ++i)
        plainSame = p[i] == q[i];
    check (plainSame, "Felt Upright after a prepared sound is the plain piano again");

    std::printf (failures == 0 ? "state check passed\n" : "state check FAILED\n");
    return failures == 0 ? 0 : 1;
}
