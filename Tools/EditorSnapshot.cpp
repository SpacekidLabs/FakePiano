// Saves a PNG of the FakePiano editor, for checking the look without a DAW.
//   FakePianoEditorSnapshot out.png [scale] [midi notes to hold...]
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
    for (int i = 3; i < argc; ++i)
        processor.getKeyboardState().noteOn (1, juce::String (argv[i]).getIntValue(), 1.0f);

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
