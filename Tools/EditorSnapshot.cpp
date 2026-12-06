// Saves a PNG of the FakePiano editor, for checking the look without a DAW.
//   FakePianoEditorSnapshot out.png [scale] [midi notes to hold...] [mute] [preset=N] [panel]
// preset=N loads factory sound N; panel saves the preparation list instead.
#include <JuceHeader.h>

#include "PluginEditor.h"
#include "PluginProcessor.h"

int main (int argc, char* argv[])
{
    if (argc < 2)
    {
        std::cerr << "usage: FakePianoEditorSnapshot out.png [scale] [notes...]\n";
        return 1;
    }

    const juce::ScopedJuceInitialiser_GUI gui;
    // the processor holds megabytes of string buffers: never on the stack
    auto processorOwner = std::make_unique<FakePianoAudioProcessor>();
    auto& processor = *processorOwner;
    const auto scale = argc > 2 ? juce::String (argv[2]).getFloatValue() : 2.0f;
    auto mute = false, panel = false;
    for (int i = 3; i < argc; ++i)
    {
        const juce::String arg (argv[i]);
        if (arg == "mute")
            mute = true;
        else if (arg == "panel")
            panel = true;
        else if (arg.startsWith ("preset="))
            processor.getPresets().loadFactory (arg.fromFirstOccurrenceOf ("=", false, false).getIntValue());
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
    std::unique_ptr<juce::Component> list;
    if (panel)
    {
        list = FakePianoAudioProcessorEditor::createPreparationPanel (processor);
        list->setLookAndFeel (&editor->getLookAndFeel());
    }
    auto& shown = panel ? *list : static_cast<juce::Component&> (*editor);
    juce::Image image (juce::Image::ARGB, juce::roundToInt (static_cast<float> (shown.getWidth()) * scale),
                       juce::roundToInt (static_cast<float> (shown.getHeight()) * scale), true);
    {
        juce::Graphics g (image);
        if (panel)
            g.fillAll (juce::Colour (0xffe4ddcc));
        g.addTransform (juce::AffineTransform::scale (scale));
        shown.paintEntireComponent (g, true);
    }
    if (list != nullptr)
        list->setLookAndFeel (nullptr);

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
