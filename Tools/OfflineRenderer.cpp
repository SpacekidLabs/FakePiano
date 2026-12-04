#include "DSP/FeltPianoEngine.h"

#include <juce_audio_formats/juce_audio_formats.h>

#include <algorithm>
#include <cmath>
#include <fstream>
#include <iostream>
#include <string>
#include <memory>
#include <vector>

namespace
{
constexpr double sampleRate = 48000.0;

enum class EventType
{
    noteOn,
    noteOff,
    sustain
};

struct Event
{
    int sample = 0;
    EventType type = EventType::noteOn;
    int note = 0;
    float value = 0.0f;
};

int atSeconds (double seconds)
{
    return static_cast<int> (std::llround (seconds * sampleRate));
}

std::vector<Event> makeReferenceEvents()
{
    return {
        { atSeconds (0.50), EventType::noteOn, 60, 0.24f },
        { atSeconds (1.45), EventType::noteOff, 60, 0.0f },
        { atSeconds (2.20), EventType::noteOn, 60, 0.56f },
        { atSeconds (3.15), EventType::noteOff, 60, 0.0f },
        { atSeconds (3.80), EventType::noteOn, 60, 0.90f },
        { atSeconds (4.22), EventType::noteOff, 60, 0.0f },
        { atSeconds (4.24), EventType::noteOn, 60, 0.76f },
        { atSeconds (5.20), EventType::noteOff, 60, 0.0f },
        { atSeconds (6.00), EventType::sustain, 0, 1.0f },
        { atSeconds (6.05), EventType::noteOn, 48, 0.48f },
        { atSeconds (6.08), EventType::noteOn, 55, 0.52f },
        { atSeconds (6.11), EventType::noteOn, 60, 0.58f },
        { atSeconds (6.14), EventType::noteOn, 64, 0.54f },
        { atSeconds (7.05), EventType::noteOff, 48, 0.0f },
        { atSeconds (7.05), EventType::noteOff, 55, 0.0f },
        { atSeconds (7.05), EventType::noteOff, 60, 0.0f },
        { atSeconds (7.05), EventType::noteOff, 64, 0.0f },
        { atSeconds (7.48), EventType::noteOn, 60, 0.64f },
        { atSeconds (7.82), EventType::noteOff, 60, 0.0f },
        { atSeconds (9.00), EventType::sustain, 0, 0.0f }
    };
}

std::vector<Event> makeOrganicProbeEvents()
{
    constexpr float strikeVelocity = 0.62f;

    return {
        // Eight equal C4 strikes: short gates and generous gaps make strike-to-strike
        // differences easy to compare without overlapping note-on events.
        { atSeconds (0.50), EventType::noteOn, 60, strikeVelocity },
        { atSeconds (0.78), EventType::noteOff, 60, 0.0f },
        { atSeconds (1.55), EventType::noteOn, 60, strikeVelocity },
        { atSeconds (1.83), EventType::noteOff, 60, 0.0f },
        { atSeconds (2.60), EventType::noteOn, 60, strikeVelocity },
        { atSeconds (2.88), EventType::noteOff, 60, 0.0f },
        { atSeconds (3.65), EventType::noteOn, 60, strikeVelocity },
        { atSeconds (3.93), EventType::noteOff, 60, 0.0f },
        { atSeconds (4.70), EventType::noteOn, 60, strikeVelocity },
        { atSeconds (4.98), EventType::noteOff, 60, 0.0f },
        { atSeconds (5.75), EventType::noteOn, 60, strikeVelocity },
        { atSeconds (6.03), EventType::noteOff, 60, 0.0f },
        { atSeconds (6.80), EventType::noteOn, 60, strikeVelocity },
        { atSeconds (7.08), EventType::noteOff, 60, 0.0f },
        { atSeconds (7.85), EventType::noteOn, 60, strikeVelocity },
        { atSeconds (8.13), EventType::noteOff, 60, 0.0f },

        // Long tone for pitch settling, beating, and harmonic-tail movement.
        { atSeconds (9.50), EventType::noteOn, 60, 0.82f },
        { atSeconds (15.50), EventType::noteOff, 60, 0.0f },

        // Simultaneous chord release exposes unequal damper timing without pedal.
        { atSeconds (17.25), EventType::noteOn, 48, 0.64f },
        { atSeconds (17.25), EventType::noteOn, 55, 0.64f },
        { atSeconds (17.25), EventType::noteOn, 60, 0.64f },
        { atSeconds (17.25), EventType::noteOn, 64, 0.64f },
        { atSeconds (19.25), EventType::noteOff, 48, 0.0f },
        { atSeconds (19.25), EventType::noteOff, 55, 0.0f },
        { atSeconds (19.25), EventType::noteOff, 60, 0.0f },
        { atSeconds (19.25), EventType::noteOff, 64, 0.0f }
    };
}

std::vector<Event> makeRangeProbeEvents()
{
    constexpr float strikeVelocity = 0.64f;

    return {
        // Equal-velocity notes spanning the supported five-octave range. Each note
        // has an 800 ms gate followed by 850 ms with no held key.
        { atSeconds (0.50), EventType::noteOn, 36, strikeVelocity },
        { atSeconds (1.30), EventType::noteOff, 36, 0.0f },
        { atSeconds (2.15), EventType::noteOn, 48, strikeVelocity },
        { atSeconds (2.95), EventType::noteOff, 48, 0.0f },
        { atSeconds (3.80), EventType::noteOn, 60, strikeVelocity },
        { atSeconds (4.60), EventType::noteOff, 60, 0.0f },
        { atSeconds (5.45), EventType::noteOn, 72, strikeVelocity },
        { atSeconds (6.25), EventType::noteOff, 72, 0.0f },
        { atSeconds (7.10), EventType::noteOn, 84, strikeVelocity },
        { atSeconds (7.90), EventType::noteOff, 84, 0.0f },
        { atSeconds (8.75), EventType::noteOn, 96, strikeVelocity },
        { atSeconds (9.55), EventType::noteOff, 96, 0.0f }
    };
}

std::vector<Event> makeSympatheticProbeEvents (bool pedalUpReference)
{
    constexpr float donorVelocity = 0.68f;
    const auto pedalValue = pedalUpReference ? 0.0f : 1.0f;

    return {
        // The pedal state is established well before each donor strike. The note
        // stays physically held throughout the analyzer's 0-1000 ms comparison,
        // so ordinary post-note sustain cannot masquerade as sympathetic response.
        { atSeconds (0.20), EventType::sustain, 0, pedalValue },
        { atSeconds (0.50), EventType::noteOn, 48, donorVelocity }, // C3
        { atSeconds (1.75), EventType::noteOff, 48, 0.0f },
        { atSeconds (2.05), EventType::sustain, 0, 0.0f },

        { atSeconds (3.70), EventType::sustain, 0, pedalValue },
        { atSeconds (4.00), EventType::noteOn, 55, donorVelocity }, // G3
        { atSeconds (5.25), EventType::noteOff, 55, 0.0f },
        { atSeconds (5.55), EventType::sustain, 0, 0.0f }
    };
}

void applyEvent (fakepiano::FeltPianoEngine& engine, const Event& event)
{
    switch (event.type)
    {
        case EventType::noteOn: engine.noteOn (event.note, event.value); break;
        case EventType::noteOff: engine.noteOff (event.note); break;
        case EventType::sustain: engine.setSustainPedal (event.value >= 0.5f); break;
    }
}

bool writeMidiFile (const juce::File& file, const std::vector<Event>& events,
                    double durationSeconds)
{
    constexpr int ticksPerQuarterNote = 960;
    constexpr double ticksPerSecond = ticksPerQuarterNote * 2.0; // 120 BPM
    juce::MidiMessageSequence sequence;
    auto tempo = juce::MidiMessage::tempoMetaEvent (500000);
    tempo.setTimeStamp (0.0);
    sequence.addEvent (tempo);

    for (const auto& event : events)
    {
        juce::MidiMessage message;
        switch (event.type)
        {
            case EventType::noteOn:
                message = juce::MidiMessage::noteOn (1, event.note, event.value);
                break;
            case EventType::noteOff:
                message = juce::MidiMessage::noteOff (1, event.note);
                break;
            case EventType::sustain:
                message = juce::MidiMessage::controllerEvent (1, 64,
                                                               event.value >= 0.5f ? 127 : 0);
                break;
        }
        message.setTimeStamp (static_cast<double> (event.sample) / sampleRate * ticksPerSecond);
        sequence.addEvent (message);
    }

    auto end = juce::MidiMessage::endOfTrack();
    end.setTimeStamp (durationSeconds * ticksPerSecond);
    sequence.addEvent (end);
    const auto eventCountBeforeMatching = sequence.getNumEvents();
    sequence.updateMatchedPairs();
    if (sequence.getNumEvents() != eventCountBeforeMatching)
        return false;

    juce::MidiFile midi;
    midi.setTicksPerQuarterNote (ticksPerQuarterNote);
    midi.addTrack (sequence);
    file.deleteFile();
    auto stream = file.createOutputStream();
    return stream != nullptr && midi.writeTo (*stream, 0);
}
bool writeWav24 (const juce::File& file, const juce::AudioBuffer<float>& audio)
{
    file.deleteFile();
    std::unique_ptr<juce::OutputStream> stream = file.createOutputStream();
    if (stream == nullptr)
        return false;
    juce::WavAudioFormat format;
    const auto options = juce::AudioFormatWriterOptions {}
                             .withSampleRate (sampleRate)
                             .withChannelLayout (juce::AudioChannelSet::stereo())
                             .withBitsPerSample (24);
    auto writer = format.createWriterFor (stream, options);
    return writer != nullptr && writer->writeFromAudioSampleBuffer (audio, 0, audio.getNumSamples());
}

// Batch mode for Tools/refcompare.py: one held note per line of the list, each
// on a fresh engine so notes never ring into each other. 48 kHz 24-bit WAV.
//   line: name midi velocity seconds
int renderList (const juce::String& listPath, const juce::String& outDirPath, float realism)
{
    const auto cwd = juce::File::getCurrentWorkingDirectory();
    const auto outDir = cwd.getChildFile (outDirPath);
    if (! outDir.createDirectory().wasOk())
    {
        std::cerr << "Could not create output directory: " << outDir.getFullPathName() << '\n';
        return 1;
    }
    std::ifstream list (cwd.getChildFile (listPath).getFullPathName().toStdString());
    std::string name;
    int midi = 0;
    float velocity = 0.0f, seconds = 0.0f;
    int count = 0;
    while (list >> name >> midi >> velocity >> seconds)
    {
        auto engine = std::make_unique<fakepiano::FeltPianoEngine>();
        auto parameters = engine->getParameters();
        parameters.realism = realism;
        engine->setParameters (parameters);
        engine->prepare (sampleRate);

        const auto lead = atSeconds (0.05);
        const auto total = atSeconds (seconds);
        juce::AudioBuffer<float> audio (2, total);
        for (int i = 0; i < total; ++i)
        {
            if (i == lead)
                engine->noteOn (midi, velocity);
            const auto sample = engine->processSample();
            if (! std::isfinite (sample.left) || ! std::isfinite (sample.right))
            {
                std::cerr << "non-finite output in " << name << " at sample " << i << '\n';
                return 2;
            }
            audio.setSample (0, i, sample.left);
            audio.setSample (1, i, sample.right);
        }
        if (! writeWav24 (outDir.getChildFile (juce::String (name) + ".wav"), audio))
        {
            std::cerr << "Could not write " << name << ".wav\n";
            return 1;
        }
        ++count;
    }
    std::cout << "rendered " << count << " notes into " << outDir.getFullPathName() << '\n';
    return count > 0 ? 0 : 1;
}
} // namespace

int main (int argc, char** argv)
{
    bool renderOrganicProbe = false;
    bool renderRangeProbe = false;
    bool renderSympatheticProbe = false;
    bool pedalUpReference = false;
    bool disableMechanics = false;
    float realism = 0.5f;
    juce::String outputPath;

    if (argc >= 4 && juce::String (argv[1]) == "--notes")
        return renderList (juce::String::fromUTF8 (argv[2]), juce::String::fromUTF8 (argv[3]),
                           argc > 4 ? juce::String (argv[4]).getFloatValue() : 0.5f);

    for (int argument = 1; argument < argc; ++argument)
    {
        const auto value = juce::String::fromUTF8 (argv[argument]);
        if (value == "--organic-probe")
        {
            renderOrganicProbe = true;
        }
        else if (value == "--range-probe")
        {
            renderRangeProbe = true;
        }
        else if (value == "--sympathetic-probe")
        {
            renderSympatheticProbe = true;
        }
        else if (value == "--pedal-up-reference")
        {
            pedalUpReference = true;
        }
        else if (value == "--mechanics-off")
        {
            disableMechanics = true;
        }
        else if (value == "--realism" && argument + 1 < argc)
        {
            realism = juce::String::fromUTF8 (argv[++argument]).getFloatValue();
        }
        else if (outputPath.isEmpty())
        {
            outputPath = value;
        }
        else
        {
            std::cerr << "Usage: FakePianoRender [output.wav]"
                         " [--organic-probe|--range-probe|--sympathetic-probe]"
                         " [--pedal-up-reference] [--mechanics-off] [--realism 0..1]\n"
                         "       FakePianoRender --notes list.txt outdir [realism]"
                         "   (list lines: name midi velocity seconds)\n";
            return 2;
        }
    }

    const auto probeCount = static_cast<int> (renderOrganicProbe)
                            + static_cast<int> (renderRangeProbe)
                            + static_cast<int> (renderSympatheticProbe);
    if (probeCount > 1 || (pedalUpReference && ! renderSympatheticProbe))
    {
        std::cerr << "Usage: FakePianoRender [output.wav]"
                     " [--organic-probe|--range-probe|--sympathetic-probe]"
                     " [--pedal-up-reference] [--mechanics-off] [--realism 0..1]\n";
        return 2;
    }

    // Sympathetic analysis subtracts the aligned pedal-up render. Keeping both
    // paths Mechanics-off prevents key and damper detail from obscuring a weak
    // passive-string response.
    if (renderSympatheticProbe)
        disableMechanics = true;

    if (outputPath.isEmpty())
        outputPath = renderOrganicProbe ? "fakepiano_organic_probe.wav"
                     : renderRangeProbe ? "fakepiano_range_probe.wav"
                     : renderSympatheticProbe
                         ? (pedalUpReference
                                ? "fakepiano_sympathetic_pedal_up.wav"
                                : "fakepiano_sympathetic_pedal_down.wav")
                                        : "fakepiano_reference.wav";

    const auto outputFile = juce::File::getCurrentWorkingDirectory().getChildFile (outputPath);
    if (! outputFile.getParentDirectory().createDirectory().wasOk())
    {
        std::cerr << "Could not create output directory: "
                  << outputFile.getParentDirectory().getFullPathName() << '\n';
        return 1;
    }

    const auto durationSeconds = renderOrganicProbe ? 21.75
                               : renderRangeProbe   ? 11.25
                               : renderSympatheticProbe ? 6.50
                                                    : 11.0;
    const auto sampleCount = atSeconds (durationSeconds);
    juce::AudioBuffer<float> audio (2, sampleCount);
    audio.clear();

    auto engine = std::make_unique<fakepiano::FeltPianoEngine>();
    {
        auto parameters = engine->getParameters();
        if (disableMechanics)
            parameters.mechanics = 0.0f;
        parameters.realism = realism;
        engine->setParameters (parameters);
    }
    engine->prepare (sampleRate);
    const auto events = renderOrganicProbe ? makeOrganicProbeEvents()
                      : renderRangeProbe   ? makeRangeProbeEvents()
                      : renderSympatheticProbe
                          ? makeSympatheticProbeEvents (pedalUpReference)
                                           : makeReferenceEvents();
    std::size_t nextEvent = 0;
    float peak = 0.0f;
    double sumSquares = 0.0;

    for (int sample = 0; sample < sampleCount; ++sample)
    {
        while (nextEvent < events.size() && events[nextEvent].sample == sample)
            applyEvent (*engine, events[nextEvent++]);

        const auto rendered = engine->processSample();
        audio.setSample (0, sample, rendered.left);
        audio.setSample (1, sample, rendered.right);
        peak = std::max ({ peak, std::abs (rendered.left), std::abs (rendered.right) });
        sumSquares += static_cast<double> (rendered.left) * rendered.left
                      + static_cast<double> (rendered.right) * rendered.right;
    }

    outputFile.deleteFile();
    std::unique_ptr<juce::OutputStream> stream = outputFile.createOutputStream();
    if (stream == nullptr)
    {
        std::cerr << "Could not open output file: " << outputFile.getFullPathName() << '\n';
        return 1;
    }

    juce::WavAudioFormat format;
    const auto options = juce::AudioFormatWriterOptions {}
                             .withSampleRate (sampleRate)
                             .withChannelLayout (juce::AudioChannelSet::stereo())
                             .withBitsPerSample (32)
                             .withSampleFormat (
                                 juce::AudioFormatWriterOptions::SampleFormat::floatingPoint);
    auto writer = format.createWriterFor (stream, options);
    if (writer == nullptr || ! writer->writeFromAudioSampleBuffer (audio, 0, sampleCount))
    {
        std::cerr << "Could not write WAV file: " << outputFile.getFullPathName() << '\n';
        return 1;
    }

    writer.reset();
    const auto midiFile = outputFile.withFileExtension ("mid");
    if (! writeMidiFile (midiFile, events, durationSeconds))
    {
        std::cerr << "Could not write MIDI file: " << midiFile.getFullPathName() << '\n';
        return 1;
    }

    const auto rms = std::sqrt (sumSquares / static_cast<double> (sampleCount * 2));
    std::cout << "Rendered " << outputFile.getFullPathName() << '\n'
              << "Wrote MIDI " << midiFile.getFullPathName() << '\n'
              << "sampleRate=" << sampleRate << " samples=" << sampleCount
              << " peak=" << peak << " rms=" << rms;
    if (renderSympatheticProbe)
        std::cout << " sympatheticPedal="
                  << (pedalUpReference ? "up-reference" : "down")
                  << " mechanics=off";
    std::cout << '\n';
    return 0;
}
