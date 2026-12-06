// Plays the real FakePiano processor under an MTS-ESP master (31 notes per octave,
// A4 = 440 Hz) and checks the pitch it comes out at, then again with the
// master gone. Needs the MTS-ESP runtime (libMTS) installed.
//   FakePianoMtsCheck
#include <JuceHeader.h>

#include "PluginProcessor.h"

#include <dlfcn.h>

namespace
{
constexpr double rate = 48000.0;
constexpr int block = 128;

double render (int note, double expected)
{
    // the processor holds megabytes of string buffers: never on the stack
    auto processorOwner = std::make_unique<FakePianoAudioProcessor>();
    auto& processor = *processorOwner;
    // Imperfection detunes each key/string on purpose; take it out to measure
    // the tuning alone.
    processor.getParameterState().getParameter ("imperfection")->setValueNotifyingHost (0.0f);
    processor.setPlayConfigDetails (0, 2, rate, block);
    processor.prepareToPlay (rate, block);
    juce::AudioBuffer<float> buffer (2, block);
    std::vector<float> out;
    for (int b = 0; b < static_cast<int> (1.0 * rate) / block; ++b)
    {
        juce::MidiBuffer midi;
        if (b == 20) // after the idle keys have had time to follow the tuning
            midi.addEvent (juce::MidiMessage::noteOn (1, note, 0.75f), 0);
        processor.processBlock (buffer, midi);
        if (b > 20)
            for (int i = 0; i < block; ++i)
                out.push_back (buffer.getSample (0, i) + buffer.getSample (1, i));
    }
    // autocorrelation over 0.15 .. 0.55 s, lag search within +-25 %
    const std::vector<float> x (out.begin() + 7200, out.begin() + 26400);
    const auto minLag = static_cast<int> (rate / (expected * 1.25)), maxLag = static_cast<int> (rate / (expected * 0.8));
    std::vector<double> score (static_cast<std::size_t> (maxLag + 2));
    int best = minLag;
    for (int lag = minLag - 1; lag <= maxLag + 1; ++lag)
    {
        double sum = 0.0;
        for (std::size_t i = 0; i + static_cast<std::size_t> (lag) < x.size(); ++i)
            sum += static_cast<double> (x[i]) * x[i + static_cast<std::size_t> (lag)];
        score[static_cast<std::size_t> (lag)] = sum;
        if (lag >= minLag && lag <= maxLag && sum > score[static_cast<std::size_t> (best)])
            best = lag;
    }
    const auto a = score[static_cast<std::size_t> (best - 1)], b = score[static_cast<std::size_t> (best)],
               c = score[static_cast<std::size_t> (best + 1)];
    return rate / (best + 0.5 * (a - c) / (a - 2.0 * b + c));
}
} // namespace

int main()
{
    auto* lib = dlopen ("/Library/Application Support/MTS-ESP/libMTS.dylib", RTLD_NOW);
    if (lib == nullptr)
    {
        std::cerr << "MTS-ESP runtime not installed\n";
        return 2;
    }
    auto registerMaster = reinterpret_cast<void (*) (void*)> (dlsym (lib, "MTS_RegisterMaster"));
    auto deregisterMaster = reinterpret_cast<void (*)()> (dlsym (lib, "MTS_DeregisterMaster"));
    auto setTunings = reinterpret_cast<void (*) (const double*)> (dlsym (lib, "MTS_SetNoteTunings"));

    const juce::ScopedJuceInitialiser_GUI gui;
    int failures = 0;
    auto check = [&failures] (int note, double expected, const char* what)
    {
        const auto measured = render (note, expected);
        const auto cents = 1200.0 * std::log2 (measured / expected);
        // Stiff strings put the upper partials sharp, which pulls this estimate
        // up by a few cents in equal temperament too; a key keeps its own
        // stiffness when retuned, so a high key played low reads sharpest.
        const auto ok = std::abs (cents) < 8.0;
        std::printf ("%s  note %d %s: %.2f Hz, expected %.2f (%+.2f cents)\n",
                     ok ? "ok  " : "FAIL", note, what, measured, expected, cents);
        failures += ok ? 0 : 1;
    };

    registerMaster (nullptr);
    double table[128];
    for (int n = 0; n < 128; ++n)
        table[n] = 440.0 * std::pow (2.0, (n - 69) / 31.0);
    setTunings (table);
    for (const auto note : { 57, 64, 72, 79 })
        check (note, table[note], "in 31-EDO");
    deregisterMaster();
    for (const auto note : { 64, 72 })
        check (note, 440.0 * std::pow (2.0, (note - 69) / 12.0), "master gone, 12-EDO");

    std::printf (failures == 0 ? "all passed\n" : "%d failed\n", failures);
    return failures == 0 ? 0 : 1;
}
