// Saves a PNG of the FakePiano editor, for checking the look without a DAW.
//   FakePianoEditorSnapshot out.png [scale] [midi notes to hold...] [mute]
#include <JuceHeader.h>

#include "PluginProcessor.h"

int main (int argc, char* argv[])
{
    if (argc < 2)
    {
        std::cerr << "usage: FakePianoEditorSnapshot out.png [scale] [notes...]\n";
        return 1;
    }

    const juce::ScopedJuceInitialiser_GUI gui;
    FakePianoAudioProcessor processor;
    const auto scale = argc > 2 ? juce::String (argv[2]).getFloatValue() : 2.0f;
    auto mute = false;
    for (int i = 3; i < argc; ++i)
    {
        if (juce::String (argv[i]) == "mute")
            mute = true;
        else
            processor.getKeyboardState().noteOn (1, juce::String (argv[i]).getIntValue(), 1.0f);
    }
    if (mute)
    {
        // the felt rail on, as a block of audio would set it
        if (auto* parameter = processor.getParameterState().getParameter ("feltmute"))
            parameter->setValueNotifyingHost (1.0f);
        processor.setPlayConfigDetails (0, 2, 48000.0, 512);
        processor.prepareToPlay (48000.0, 512);
        juce::AudioBuffer<float> buffer (2, 512);
        juce::MidiBuffer midi;
        processor.processBlock (buffer, midi);
    }

    std::unique_ptr<juce::AudioProcessorEditor> editor (processor.createEditorAndMakeActive());
    const auto image = editor->createComponentSnapshot (editor->getLocalBounds(), true, scale);

    juce::File file (juce::File::getCurrentWorkingDirectory().getChildFile (argv[1]));
    file.deleteFile();
    juce::FileOutputStream stream (file);
    juce::PNGImageFormat png;
    if (! stream.openedOk() || ! png.writeImageToStream (image, stream))
        return 1;
    std::cout << "wrote " << file.getFullPathName() << "\n";
    editor.reset();
    return 0;
}
