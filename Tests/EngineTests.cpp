#include "DSP/FeltPianoEngine.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

namespace
{
constexpr double sampleRate = 48000.0;

struct TestContext
{
    int failures = 0;

    void expect (bool condition, const std::string& description)
    {
        if (! condition)
        {
            ++failures;
            std::cerr << "FAIL: " << description << '\n';
        }
    }
};

std::vector<fakepiano::StereoSample> renderSingleNote (float velocity,
                                                           bool sustain,
                                                           int samples = 96000)
{
    auto engine = std::make_unique<fakepiano::FeltPianoEngine>();
    engine->prepare (sampleRate);
    std::vector<fakepiano::StereoSample> result;
    result.reserve (static_cast<std::size_t> (samples));

    for (int sample = 0; sample < samples; ++sample)
    {
        if (sample == 128)
            engine->noteOn (60, velocity);
        if (sample == 24000)
        {
            if (sustain)
                engine->setSustainPedal (true);
            engine->noteOff (60);
        }
        result.push_back (engine->processSample());
    }
    return result;
}

double rmsBetween (const std::vector<fakepiano::StereoSample>& samples,
                   int start, int end)
{
    start = std::clamp (start, 0, static_cast<int> (samples.size()));
    end = std::clamp (end, start, static_cast<int> (samples.size()));
    double sum = 0.0;
    for (int index = start; index < end; ++index)
    {
        const auto sample = samples[static_cast<std::size_t> (index)];
        sum += static_cast<double> (sample.left) * sample.left
               + static_cast<double> (sample.right) * sample.right;
    }
    return std::sqrt (sum / std::max (1, 2 * (end - start)));
}

double estimateFundamentalByCorrelation (
    const std::vector<fakepiano::StereoSample>& samples,
    double rate,
    double expectedFrequency,
    int start,
    int end)
{
    start = std::clamp (start, 0, static_cast<int> (samples.size()));
    end = std::clamp (end, start, static_cast<int> (samples.size()));
    const auto minimumLag = std::max (
        2, static_cast<int> (std::floor (rate / (expectedFrequency * 1.06))));
    const auto maximumLag = std::max (
        minimumLag + 2,
        static_cast<int> (std::ceil (rate / (expectedFrequency * 0.94))));
    std::vector<double> correlations (
        static_cast<std::size_t> (maximumLag - minimumLag + 1));
    for (int lag = minimumLag; lag <= maximumLag; ++lag)
    {
        double dot = 0.0;
        double firstEnergy = 0.0;
        double secondEnergy = 0.0;
        for (int sample = start + lag; sample < end; ++sample)
        {
            const auto firstFrame = samples[static_cast<std::size_t> (sample)];
            const auto secondFrame = samples[static_cast<std::size_t> (sample - lag)];
            const auto first = 0.5 * static_cast<double> (firstFrame.left
                                                          + firstFrame.right);
            const auto second = 0.5 * static_cast<double> (secondFrame.left
                                                           + secondFrame.right);
            dot += first * second;
            firstEnergy += first * first;
            secondEnergy += second * second;
        }
        correlations[static_cast<std::size_t> (lag - minimumLag)]
            = dot / std::sqrt (std::max (firstEnergy * secondEnergy, 1.0e-30));
    }

    const auto maximum = std::max_element (correlations.begin(), correlations.end());
    const auto bestIndex = static_cast<int> (std::distance (correlations.begin(), maximum));
    auto refinedIndex = static_cast<double> (bestIndex);
    if (bestIndex > 0 && bestIndex + 1 < static_cast<int> (correlations.size()))
    {
        const auto left = correlations[static_cast<std::size_t> (bestIndex - 1)];
        const auto centre = correlations[static_cast<std::size_t> (bestIndex)];
        const auto right = correlations[static_cast<std::size_t> (bestIndex + 1)];
        const auto curvature = left - 2.0 * centre + right;
        if (std::abs (curvature) > 1.0e-12)
            refinedIndex += 0.5 * (left - right) / curvature;
    }
    return rate / (static_cast<double> (minimumLag) + refinedIndex);
}

using StrikeRender = std::vector<fakepiano::StereoSample>;

std::vector<StrikeRender> renderIsolatedStrikes (float imperfection,
                                                  int strikeCount = 6)
{
    fakepiano::FeltPianoParameters parameters;
    parameters.mechanics = 0.0f;
    parameters.imperfection = imperfection;

    auto engine = std::make_unique<fakepiano::FeltPianoEngine>();
    engine->setParameters (parameters);
    engine->prepare (sampleRate);

    constexpr int samplesPerStrike = 5760; // 120 ms: contact plus early string response.
    std::vector<StrikeRender> strikes;
    strikes.reserve (static_cast<std::size_t> (strikeCount));

    for (int strike = 0; strike < strikeCount; ++strike)
    {
        engine->noteOn (60, 0.66f);
        auto& rendered = strikes.emplace_back();
        rendered.reserve (samplesPerStrike);
        for (int sample = 0; sample < samplesPerStrike; ++sample)
            rendered.push_back (engine->processSample());

        // Clear string, soundboard, and DC state while deliberately retaining the
        // per-key strike counter. The next capture is a fresh, differently indexed
        // hammer gesture rather than a comparison against a ringing tail.
        engine->allNotesOff (true);
    }

    return strikes;
}

bool strikeSequencesMatchExactly (const std::vector<StrikeRender>& first,
                                  const std::vector<StrikeRender>& second)
{
    if (first.size() != second.size())
        return false;

    for (std::size_t strike = 0; strike < first.size(); ++strike)
    {
        if (first[strike].size() != second[strike].size())
            return false;

        for (std::size_t sample = 0; sample < first[strike].size(); ++sample)
        {
            const auto a = first[strike][sample];
            const auto b = second[strike][sample];
            if (a.left != b.left || a.right != b.right)
                return false;
        }
    }
    return true;
}

double normalisedWaveformDifference (const StrikeRender& first,
                                     const StrikeRender& second)
{
    const auto sampleCount = std::min (first.size(), second.size());
    double firstEnergy = 0.0;
    double secondEnergy = 0.0;
    double dotProduct = 0.0;

    for (std::size_t sample = 0; sample < sampleCount; ++sample)
    {
        const auto a = first[sample];
        const auto b = second[sample];
        firstEnergy += static_cast<double> (a.left) * a.left
                       + static_cast<double> (a.right) * a.right;
        secondEnergy += static_cast<double> (b.left) * b.left
                        + static_cast<double> (b.right) * b.right;
        dotProduct += static_cast<double> (a.left) * b.left
                      + static_cast<double> (a.right) * b.right;
    }

    const auto denominator = std::sqrt (firstEnergy * secondEnergy);
    if (denominator <= 1.0e-20)
        return 0.0;

    const auto correlation = std::clamp (dotProduct / denominator, -1.0, 1.0);
    return std::sqrt (std::max (0.0, 2.0 - 2.0 * correlation));
}

double meanSuccessiveStrikeDifference (const std::vector<StrikeRender>& strikes)
{
    if (strikes.size() < 2)
        return 0.0;

    double difference = 0.0;
    for (std::size_t strike = 1; strike < strikes.size(); ++strike)
        difference += normalisedWaveformDifference (strikes[strike - 1], strikes[strike]);
    return difference / static_cast<double> (strikes.size() - 1);
}

void testSilenceAndFiniteOutput (TestContext& context)
{
    auto engine = std::make_unique<fakepiano::FeltPianoEngine>();
    engine->prepare (sampleRate);
    for (int sample = 0; sample < 4096; ++sample)
    {
        const auto output = engine->processSample();
        context.expect (output.left == 0.0f && output.right == 0.0f,
                        "prepared engine is exactly silent before MIDI");
        context.expect (std::isfinite (output.left) && std::isfinite (output.right),
                        "silence is finite");
    }
}

void testDeterminismAndReset (TestContext& context)
{
    auto first = std::make_unique<fakepiano::FeltPianoEngine>();
    auto second = std::make_unique<fakepiano::FeltPianoEngine>();
    first->prepare (sampleRate);
    second->prepare (sampleRate);

    std::vector<fakepiano::StereoSample> initialPass;
    initialPass.reserve (36000);
    for (int sample = 0; sample < 36000; ++sample)
    {
        if (sample == 31)
        {
            first->noteOn (60, 0.71f);
            second->noteOn (60, 0.71f);
        }
        if (sample == 17617)
        {
            first->noteOn (60, 0.53f);
            second->noteOn (60, 0.53f);
        }
        if (sample == 25003)
        {
            first->noteOff (60);
            second->noteOff (60);
        }
        const auto a = first->processSample();
        const auto b = second->processSample();
        context.expect (a.left == b.left && a.right == b.right,
                        "equal seeds and events render bit-identically");
        initialPass.push_back (a);
    }

    first->reset();
    for (int sample = 0; sample < 36000; ++sample)
    {
        if (sample == 31)
            first->noteOn (60, 0.71f);
        if (sample == 17617)
            first->noteOn (60, 0.53f);
        if (sample == 25003)
            first->noteOff (60);
        const auto rerendered = first->processSample();
        const auto expected = initialPass[static_cast<std::size_t> (sample)];
        context.expect (rerendered.left == expected.left && rerendered.right == expected.right,
                        "reset restores a deterministic render");
    }
}

void testVelocityResponse (TestContext& context)
{
    const auto quiet = renderSingleNote (0.20f, false, 40000);
    const auto medium = renderSingleNote (0.52f, false, 40000);
    const auto strong = renderSingleNote (0.88f, false, 40000);
    const auto quietRms = rmsBetween (quiet, 512, 22000);
    const auto mediumRms = rmsBetween (medium, 512, 22000);
    const auto strongRms = rmsBetween (strong, 512, 22000);
    context.expect (quietRms > 0.0, "quiet note is audible");
    context.expect (mediumRms > quietRms * 1.4, "medium velocity is louder than quiet");
    context.expect (strongRms > mediumRms * 1.25, "strong velocity is louder than medium");
}

void testSustainAndDamping (TestContext& context)
{
    const auto damped = renderSingleNote (0.65f, false);
    const auto sustained = renderSingleNote (0.65f, true);
    const auto dampedTail = rmsBetween (damped, 48000, 90000);
    const auto sustainedTail = rmsBetween (sustained, 48000, 90000);
    context.expect (sustainedTail > dampedTail * 2.0,
                    "sustain keeps substantially more post-release energy");
}

void testPersistentRestrike (TestContext& context)
{
    auto ringing = std::make_unique<fakepiano::FeltPianoEngine>();
    auto fresh = std::make_unique<fakepiano::FeltPianoEngine>();
    ringing->prepare (sampleRate);
    fresh->prepare (sampleRate);
    double difference = 0.0;
    double freshEnergy = 0.0;

    for (int sample = 0; sample < 50000; ++sample)
    {
        if (sample == 128)
            ringing->noteOn (60, 0.63f);
        if (sample == 24000)
        {
            ringing->noteOn (60, 0.63f);
            fresh->noteOn (60, 0.63f);
        }
        const auto withTail = ringing->processSample();
        const auto withoutTail = fresh->processSample();
        if (sample >= 24000 && sample < 36000)
        {
            difference += std::abs (withTail.left - withoutTail.left)
                          + std::abs (withTail.right - withoutTail.right);
            freshEnergy += std::abs (withoutTail.left) + std::abs (withoutTail.right);
        }
    }
    context.expect (difference > freshEnergy * 0.08,
                    "a repeated strike retains and interacts with the existing tail");
}

void testFreshStrikeVariation (TestContext& context)
{
    const auto canonicalFirstPass = renderIsolatedStrikes (0.55f);
    const auto canonicalSecondPass = renderIsolatedStrikes (0.55f);
    context.expect (strikeSequencesMatchExactly (canonicalFirstPass, canonicalSecondPass),
                    "fresh-strike variation remains deterministic for equal seeds and events");

    const auto canonicalDifference = meanSuccessiveStrikeDifference (canonicalFirstPass);
    context.expect (canonicalDifference > 0.003,
                    "successive isolated canonical strikes have measurable non-noise variation ("
                        + std::to_string (canonicalDifference) + ")");

    const auto subtle = renderIsolatedStrikes (0.0f);
    const auto extreme = renderIsolatedStrikes (1.0f);
    const auto subtleDifference = meanSuccessiveStrikeDifference (subtle);
    const auto extremeDifference = meanSuccessiveStrikeDifference (extreme);
    context.expect (extremeDifference > subtleDifference * 1.15,
                    "extreme Imperfection increases fresh-strike variation (subtle="
                        + std::to_string (subtleDifference) + ", extreme="
                        + std::to_string (extremeDifference) + ")");
    context.expect (extremeDifference < 0.75,
                    "extreme Imperfection remains bounded rather than randomising the instrument ("
                        + std::to_string (extremeDifference) + ")");
}

void testOverlappingNoteOwnership (TestContext& context)
{
    auto held = std::make_unique<fakepiano::FeltPianoEngine>();
    auto released = std::make_unique<fakepiano::FeltPianoEngine>();
    held->prepare (sampleRate);
    released->prepare (sampleRate);
    double heldEnergy = 0.0;
    double releasedEnergy = 0.0;

    for (int sample = 0; sample < 18000; ++sample)
    {
        if (sample == 64 || sample == 512)
        {
            held->noteOn (60, 0.62f);
            released->noteOn (60, 0.62f);
        }
        if (sample == 2048)
        {
            held->noteOff (60);
            released->noteOff (60);
            released->noteOff (60);
        }

        const auto heldSample = held->processSample();
        const auto releasedSample = released->processSample();
        if (sample > 8000)
        {
            heldEnergy += std::abs (heldSample.left) + std::abs (heldSample.right);
            releasedEnergy += std::abs (releasedSample.left) + std::abs (releasedSample.right);
        }
    }

    context.expect (heldEnergy > releasedEnergy * 1.5,
                    "one note-off does not damp an overlapping held note");
}

void testImmediateSilenceAndMonoWidth (TestContext& context)
{
    auto engine = std::make_unique<fakepiano::FeltPianoEngine>();
    fakepiano::FeltPianoParameters parameters;
    parameters.stereoWidth = 0.0f;
    engine->setParameters (parameters);
    engine->prepare (sampleRate);
    engine->noteOn (42, 0.8f);

    float maximumDifference = 0.0f;
    for (int sample = 0; sample < 12000; ++sample)
    {
        const auto output = engine->processSample();
        maximumDifference = std::max (maximumDifference,
                                      std::abs (output.left - output.right));
    }
    context.expect (maximumDifference < 1.0e-7f,
                    "stereo width zero collapses direct and soundboard output to mono");

    engine->allNotesOff (true);
    for (int sample = 0; sample < 512; ++sample)
    {
        const auto output = engine->processSample();
        context.expect (output.left == 0.0f && output.right == 0.0f,
                        "all-sound-off clears keys, body, and DC-filter memory");
    }
}

void testSupportedSampleRates (TestContext& context)
{
    constexpr std::array<double, 7> rates {
        8000.0, 11025.0, 22050.0, 44100.0, 48000.0, 96000.0, 192000.0
    };
    for (const auto rate : rates)
    {
        auto engine = std::make_unique<fakepiano::FeltPianoEngine>();
        engine->prepare (rate);
        engine->noteOn (36, 0.7f);
        float peak = 0.0f;
        const auto sampleCount = static_cast<int> (rate * 0.25);
        for (int sample = 0; sample < sampleCount; ++sample)
        {
            const auto output = engine->processSample();
            context.expect (std::isfinite (output.left) && std::isfinite (output.right),
                            "supported sample rates remain finite");
            peak = std::max ({ peak, std::abs (output.left), std::abs (output.right) });
        }
        context.expect (peak > 1.0e-4f, "low register remains audible at every supported rate");
    }
}

void testWaveguideFundamentalAcrossRates (TestContext& context)
{
    constexpr std::array<double, 3> rates { 8000.0, 48000.0, 192000.0 };
    constexpr std::array<int, 3> notes { 48, 60, 84 };
    for (const auto rate : rates)
    {
        for (const auto note : notes)
        {
            fakepiano::FeltPianoParameters parameters;
            parameters.imperfection = 0.0f;
            parameters.mechanics = 0.0f;
            auto engine = std::make_unique<fakepiano::FeltPianoEngine>();
            engine->setParameters (parameters);
            engine->prepare (rate);
            engine->noteOn (note, 0.72f);

            const auto renderSamples = static_cast<int> (0.42 * rate);
            std::vector<fakepiano::StereoSample> rendered;
            rendered.reserve (static_cast<std::size_t> (renderSamples));
            bool finite = true;
            for (int sample = 0; sample < renderSamples; ++sample)
            {
                const auto output = engine->processSample();
                finite = finite
                         && std::isfinite (output.left) && std::isfinite (output.right);
                rendered.push_back (output);
            }

            const auto expected = 440.0 * std::pow (2.0, (note - 69) / 12.0);
            const auto measured = estimateFundamentalByCorrelation (
                rendered, rate, expected,
                static_cast<int> (0.16 * rate),
                static_cast<int> (0.40 * rate));
            const auto cents = 1200.0 * std::log2 (measured / expected);
            context.expect (finite,
                            "waveguide pitch fixture stays finite at every supported extreme");
            context.expect (std::abs (cents) < 45.0,
                            "waveguide loop has no tuning/octave error (rate="
                                + std::to_string (rate) + ", note="
                                + std::to_string (note) + ", cents="
                                + std::to_string (cents) + ")");
        }
    }
}

void testImperfectionRestoreAfterPrepare (TestContext& context)
{
    fakepiano::FeltPianoParameters parameters;
    parameters.imperfection = 1.0f;

    auto setBeforePrepare = std::make_unique<fakepiano::FeltPianoEngine>();
    setBeforePrepare->setParameters (parameters);
    setBeforePrepare->prepare (sampleRate);

    auto setAfterPrepare = std::make_unique<fakepiano::FeltPianoEngine>();
    setAfterPrepare->prepare (sampleRate);
    setAfterPrepare->setParameters (parameters);
    setAfterPrepare->reset();

    setBeforePrepare->noteOn (60, 0.67f);
    setAfterPrepare->noteOn (60, 0.67f);
    bool rendersMatch = true;
    for (int sample = 0; sample < 24000; ++sample)
    {
        const auto before = setBeforePrepare->processSample();
        const auto after = setAfterPrepare->processSample();
        rendersMatch = rendersMatch
                       && before.left == after.left && before.right == after.right;
    }
    context.expect (rendersMatch,
                    "restored Imperfection fully updates precomputed modal endpoints");
}

void testAttackIsStringDriven (TestContext& context)
{
    fakepiano::FeltPianoParameters quietMechanics;
    quietMechanics.mechanics = 0.0f;
    fakepiano::FeltPianoParameters loudMechanics = quietMechanics;
    loudMechanics.mechanics = 1.0f;

    auto withoutMechanics = std::make_unique<fakepiano::FeltPianoEngine>();
    auto withMechanics = std::make_unique<fakepiano::FeltPianoEngine>();
    withoutMechanics->setParameters (quietMechanics);
    withMechanics->setParameters (loudMechanics);
    withoutMechanics->prepare (sampleRate);
    withMechanics->prepare (sampleRate);
    withoutMechanics->noteOn (60, 0.65f);
    withMechanics->noteOn (60, 0.65f);

    bool initialContactMatches = true;
    float peak = 0.0f;
    for (int sample = 0; sample < 128; ++sample)
    {
        const auto dry = withoutMechanics->processSample();
        const auto detailed = withMechanics->processSample();
        initialContactMatches = initialContactMatches
                                && dry.left == detailed.left && dry.right == detailed.right;
        peak = std::max ({ peak, std::abs (dry.left), std::abs (dry.right) });
    }

    context.expect (initialContactMatches,
                    "initial hammer/string contact is independent of the noise mechanics layer");
    context.expect (peak > 1.0e-5f, "finite hammer contact produces an audible pitched onset");
}

void testCausalSympatheticPedalCoupling (TestContext& context)
{
    fakepiano::FeltPianoParameters parameters;
    parameters.mechanics = 0.0f;

    auto pedalDown = std::make_unique<fakepiano::FeltPianoEngine>();
    auto pedalUp = std::make_unique<fakepiano::FeltPianoEngine>();
    pedalDown->setParameters (parameters);
    pedalUp->setParameters (parameters);
    pedalDown->prepare (sampleRate);
    pedalUp->prepare (sampleRate);
    pedalDown->setSustainPedal (true);

    bool silentBeforeDonor = true;
    for (int sample = 0; sample < 128; ++sample)
    {
        const auto down = pedalDown->processSample();
        const auto up = pedalUp->processSample();
        silentBeforeDonor = silentBeforeDonor
                            && down.left == 0.0f && down.right == 0.0f
                            && up.left == 0.0f && up.right == 0.0f;
    }

    // The donor remains physically held in both renders. Their subtraction
    // therefore isolates the extra open strings, rather than pedal sustain of
    // the donor itself.
    pedalDown->noteOn (48, 0.68f);
    pedalUp->noteOn (48, 0.68f);

    double earlyReferenceEnergy = 0.0;
    double earlyResidualEnergy = 0.0;
    double lateReferenceEnergy = 0.0;
    double lateResidualEnergy = 0.0;
    bool outputIsFinite = true;
    constexpr int earlyEnd = 1440; // First 30 ms: primarily the donor strike.
    constexpr int lateStart = 14400; // 300 ms allows passive strings to accumulate.
    constexpr int renderSamples = 48000;
    for (int sample = 0; sample < renderSamples; ++sample)
    {
        const auto down = pedalDown->processSample();
        const auto up = pedalUp->processSample();
        outputIsFinite = outputIsFinite
                         && std::isfinite (down.left) && std::isfinite (down.right)
                         && std::isfinite (up.left) && std::isfinite (up.right);

        const auto reference = static_cast<double> (up.left) * up.left
                               + static_cast<double> (up.right) * up.right;
        const auto residualLeft = static_cast<double> (down.left) - up.left;
        const auto residualRight = static_cast<double> (down.right) - up.right;
        const auto residual = residualLeft * residualLeft + residualRight * residualRight;
        if (sample < earlyEnd)
        {
            earlyReferenceEnergy += reference;
            earlyResidualEnergy += residual;
        }
        else if (sample >= lateStart)
        {
            lateReferenceEnergy += reference;
            lateResidualEnergy += residual;
        }
    }

    const auto earlyRatio = std::sqrt (earlyResidualEnergy
                                       / std::max (earlyReferenceEnergy, 1.0e-30));
    const auto lateRatio = std::sqrt (lateResidualEnergy
                                      / std::max (lateReferenceEnergy, 1.0e-30));
    context.expect (silentBeforeDonor,
                    "opening dampers cannot generate sound before a donor excites the bridge");
    context.expect (outputIsFinite, "pedal-down and pedal-up donor renders remain finite");
    context.expect (earlyRatio < 0.02,
                    "sympathetic bank does not duplicate the donor attack (early ratio="
                        + std::to_string (earlyRatio) + ")");
    context.expect (lateRatio > 0.002 && lateRatio > earlyRatio * 2.0,
                    "held-donor pedal difference builds causally into a measurable late tail "
                    "(early=" + std::to_string (earlyRatio)
                        + ", late=" + std::to_string (lateRatio) + ")");
    context.expect (lateRatio < 0.20,
                    "sympathetic residual stays subordinate to its held donor (late ratio="
                        + std::to_string (lateRatio) + ")");
    context.expect (pedalDown->getActiveKeyCount() == 1
                        && pedalUp->getActiveKeyCount() == 1,
                    "sympathetic response does not consume active-key voices");
}

void testImmediateClearResetsExtendedResonators (TestContext& context)
{
    fakepiano::FeltPianoParameters parameters;
    parameters.imperfection = 1.0f;
    parameters.mechanics = 1.0f;

    auto engine = std::make_unique<fakepiano::FeltPianoEngine>();
    engine->setParameters (parameters);
    engine->prepare (sampleRate);
    engine->setSustainPedal (true);

    constexpr std::array<int, 8> notes { 36, 43, 48, 55, 60, 67, 72, 79 };
    for (const auto note : notes)
        engine->noteOn (note, 0.82f);

    float preClearPeak = 0.0f;
    for (int sample = 0; sample < 36000; ++sample)
    {
        if (sample == 12000)
            for (const auto note : notes)
                engine->noteOn (note, 0.61f);
        const auto output = engine->processSample();
        preClearPeak = std::max ({ preClearPeak,
                                   std::abs (output.left), std::abs (output.right) });
    }
    context.expect (preClearPeak > 1.0e-4f,
                    "clear-state fixture excites strings, longitudinal modes, and body");

    engine->allNotesOff (true);
    bool exactlySilent = engine->getActiveKeyCount() == 0;
    for (int sample = 0; sample < 4096; ++sample)
    {
        const auto output = engine->processSample();
        exactlySilent = exactlySilent
                        && output.left == 0.0f && output.right == 0.0f;
    }
    context.expect (exactlySilent,
                    "immediate all-notes-off exactly clears primary, sympathetic, "
                    "longitudinal, body, and DC state");
}

void testExtendedFullPedalDenseStress (TestContext& context)
{
    fakepiano::FeltPianoParameters parameters;
    parameters.imperfection = 1.0f;
    parameters.mechanics = 1.0f;
    parameters.stereoWidth = 1.0f;
    parameters.outputDb = 6.0f;

    auto engine = std::make_unique<fakepiano::FeltPianoEngine>();
    engine->setParameters (parameters);
    engine->prepare (sampleRate);
    engine->setSustainPedal (true);

    std::array<int, fakepiano::FeltPianoEngine::maximumActiveKeys> batchNotes {};
    bool outputIsFinite = true;
    bool activeCapRespected = true;
    int maximumActive = 0;
    float peak = 0.0f;
    constexpr int batchPeriod = 24000;
    constexpr int renderSamples = 192000;
    for (int sample = 0; sample < renderSamples; ++sample)
    {
        const auto phase = sample % batchPeriod;
        if (phase == 0)
        {
            const auto pass = sample / batchPeriod;
            for (int key = 0; key < fakepiano::FeltPianoEngine::maximumActiveKeys; ++key)
            {
                const auto note = fakepiano::FeltPianoEngine::minimumMidiNote
                                  + (key * 7 + pass * 11)
                                        % fakepiano::FeltPianoEngine::numberOfKeys;
                batchNotes[static_cast<std::size_t> (key)] = note;
                const auto velocity = 0.30f + 0.69f
                                                   * static_cast<float> ((key + pass * 3) % 11)
                                                   / 10.0f;
                engine->noteOn (note, velocity);
            }
        }
        else if (phase == batchPeriod / 2)
        {
            for (const auto note : batchNotes)
                engine->noteOff (note);
        }

        const auto output = engine->processSample();
        outputIsFinite = outputIsFinite
                         && std::isfinite (output.left) && std::isfinite (output.right);
        peak = std::max ({ peak, std::abs (output.left), std::abs (output.right) });
        const auto active = engine->getActiveKeyCount();
        maximumActive = std::max (maximumActive, active);
        activeCapRespected = activeCapRespected
                             && active <= fakepiano::FeltPianoEngine::maximumActiveKeys;
    }

    context.expect (outputIsFinite, "extended dense full-pedal render remains finite");
    context.expect (peak > 1.0e-4f, "extended dense full-pedal render remains audible");
    context.expect (peak <= 1.0001f, "extended dense full-pedal render remains safety-bounded");
    context.expect (activeCapRespected
                        && maximumActive == fakepiano::FeltPianoEngine::maximumActiveKeys,
                    "extended full-pedal load reaches but never changes the 32-key cap");
}

void testActiveKeyLimitAndBounds (TestContext& context)
{
    auto engine = std::make_unique<fakepiano::FeltPianoEngine>();
    engine->prepare (sampleRate);
    for (int note = fakepiano::FeltPianoEngine::minimumMidiNote;
         note < fakepiano::FeltPianoEngine::minimumMidiNote + 40;
         ++note)
        engine->noteOn (note, 0.7f);

    context.expect (engine->getActiveKeyCount() == fakepiano::FeltPianoEngine::maximumActiveKeys,
                    "active set is capped at 32 keys");

    float peak = 0.0f;
    for (int sample = 0; sample < 12000; ++sample)
    {
        const auto output = engine->processSample();
        context.expect (std::isfinite (output.left) && std::isfinite (output.right),
                        "dense output remains finite");
        peak = std::max ({ peak, std::abs (output.left), std::abs (output.right) });
    }
    context.expect (peak <= 1.0001f, "safety knee bounds pathological dense peaks");
}

void testMaximumImperfectionStress (TestContext& context)
{
    fakepiano::FeltPianoParameters parameters;
    parameters.imperfection = 1.0f;
    parameters.mechanics = 1.0f;
    parameters.stereoWidth = 1.0f;
    parameters.outputDb = 6.0f;

    auto engine = std::make_unique<fakepiano::FeltPianoEngine>();
    engine->setParameters (parameters);
    engine->prepare (sampleRate);
    engine->setSustainPedal (true);

    bool outputIsFinite = true;
    float peak = 0.0f;
    constexpr int renderSamples = 72000;
    for (int sample = 0; sample < renderSamples; ++sample)
    {
        if (sample == 0 || sample == 12000 || sample == 24000)
        {
            const auto pass = sample / 12000;
            for (int key = 0; key < fakepiano::FeltPianoEngine::maximumActiveKeys; ++key)
            {
                const auto note = fakepiano::FeltPianoEngine::minimumMidiNote
                                  + (key * 7 + pass * 5)
                                        % fakepiano::FeltPianoEngine::numberOfKeys;
                const auto velocity = 0.35f + 0.64f
                                                   * static_cast<float> ((key + pass) % 9) / 8.0f;
                engine->noteOn (note, velocity);
            }
        }
        if (sample == 36000)
            engine->allNotesOff (false);
        if (sample == 48000)
            engine->setSustainPedal (false);

        const auto output = engine->processSample();
        outputIsFinite = outputIsFinite
                         && std::isfinite (output.left) && std::isfinite (output.right);
        peak = std::max ({ peak, std::abs (output.left), std::abs (output.right) });
    }

    context.expect (outputIsFinite,
                    "maximum-Imperfection +6 dB dense 48 kHz render remains finite");
    context.expect (peak > 1.0e-4f, "maximum-Imperfection stress render remains audible");
    context.expect (peak <= 1.0001f, "maximum-Imperfection stress render remains safety-bounded");
    context.expect (engine->getActiveKeyCount() <= fakepiano::FeltPianoEngine::maximumActiveKeys,
                    "maximum-Imperfection stress render respects the active-key cap");
}
std::vector<fakepiano::StereoSample> renderRealismPhrase (const fakepiano::FeltPianoParameters& parameters,
                                                          float realismBeforePrepare)
{
    auto engine = std::make_unique<fakepiano::FeltPianoEngine>();
    auto moved = parameters;
    moved.realism = realismBeforePrepare;
    engine->setParameters (moved);
    engine->setParameters (parameters);
    engine->prepare (sampleRate);

    std::vector<fakepiano::StereoSample> output;
    output.reserve (96000);
    for (int sample = 0; sample < 96000; ++sample)
    {
        if (sample == 0)
            for (const auto note : { 36, 48, 60, 64, 67 })
                engine->noteOn (note, 0.6f);
        if (sample == 48000)
            for (const auto note : { 36, 48, 60, 64, 67 })
                engine->noteOff (note);
        output.push_back (engine->processSample());
    }
    return output;
}

void testRealismMidpointIsUnchanged (TestContext& context)
{
    // 50 % Realism is the piano as it was before the control existed: moving
    // the control away and back must leave the output bit-identical.
    const fakepiano::FeltPianoParameters defaults;
    const auto reference = renderRealismPhrase (defaults, 0.5f);
    bool identical = true;
    for (const auto excursion : { 0.0f, 0.2f, 0.8f, 1.0f })
    {
        const auto rendered = renderRealismPhrase (defaults, excursion);
        for (std::size_t sample = 0; sample < reference.size(); ++sample)
            identical = identical && rendered[sample].left == reference[sample].left
                        && rendered[sample].right == reference[sample].right;
    }
    context.expect (identical, "Realism back at 50 % renders bit-identically to the default");
}

void testRealismSweepIsSmooth (TestContext& context)
{
    // A held, pedalled chord while Realism sweeps 0 -> 1 -> 0 in host-sized
    // blocks: the output stays finite, bounded and free of large steps.
    auto engine = std::make_unique<fakepiano::FeltPianoEngine>();
    fakepiano::FeltPianoParameters parameters;
    engine->setParameters (parameters);
    engine->prepare (sampleRate);
    engine->setSustainPedal (true);
    for (const auto note : { 36, 43, 48, 55, 60, 64, 67, 72 })
        engine->noteOn (note, 0.7f);

    constexpr int blockSize = 128;
    constexpr int sweepSamples = 192000;
    bool finite = true;
    float peak = 0.0f;
    float largestStep = 0.0f;
    float staticLargestStep = 0.0f;
    fakepiano::StereoSample previous {};
    for (int sample = 0; sample < sweepSamples; ++sample)
    {
        if (sample % blockSize == 0)
        {
            const auto phase = static_cast<float> (sample) / static_cast<float> (sweepSamples);
            parameters.realism = phase < 0.5f ? phase * 2.0f : 2.0f - phase * 2.0f;
            engine->setParameters (parameters);
        }
        const auto output = engine->processSample();
        finite = finite && std::isfinite (output.left) && std::isfinite (output.right);
        peak = std::max ({ peak, std::abs (output.left), std::abs (output.right) });
        if (sample > 4800)
            largestStep = std::max ({ largestStep, std::abs (output.left - previous.left),
                                      std::abs (output.right - previous.right) });
        previous = output;
    }

    // Same chord with Realism held still, for the step size of the music itself.
    auto still = std::make_unique<fakepiano::FeltPianoEngine>();
    still->setParameters (fakepiano::FeltPianoParameters {});
    still->prepare (sampleRate);
    still->setSustainPedal (true);
    for (const auto note : { 36, 43, 48, 55, 60, 64, 67, 72 })
        still->noteOn (note, 0.7f);
    previous = {};
    for (int sample = 0; sample < sweepSamples; ++sample)
    {
        const auto output = still->processSample();
        if (sample > 4800)
            staticLargestStep = std::max ({ staticLargestStep,
                                            std::abs (output.left - previous.left),
                                            std::abs (output.right - previous.right) });
        previous = output;
    }

    context.expect (finite, "Realism sweep stays finite");
    context.expect (peak <= 1.0001f, "Realism sweep stays safety-bounded");
    context.expect (largestStep <= 2.0f * staticLargestStep + 1.0e-3f,
                    "Realism sweep adds no clicks (largest sample step "
                        + std::to_string (largestStep) + " vs "
                        + std::to_string (staticLargestStep) + " held still)");
}

void testRealismExtremesStress (TestContext& context)
{
    for (const auto realism : { 0.0f, 1.0f })
    {
        fakepiano::FeltPianoParameters parameters;
        parameters.realism = realism;
        parameters.mechanics = 1.0f;
        parameters.imperfection = 1.0f;
        parameters.outputDb = 6.0f;
        auto engine = std::make_unique<fakepiano::FeltPianoEngine>();
        engine->setParameters (parameters);
        engine->prepare (sampleRate);
        engine->setSustainPedal (true);

        bool finite = true;
        float peak = 0.0f;
        for (int sample = 0; sample < 96000; ++sample)
        {
            if (sample == 0)
                for (int key = 0; key < fakepiano::FeltPianoEngine::maximumActiveKeys; ++key)
                    engine->noteOn (fakepiano::FeltPianoEngine::minimumMidiNote + key * 2, 0.95f);
            if (sample == 48000)
            {
                engine->allNotesOff (false);
                engine->setSustainPedal (false);
            }
            const auto output = engine->processSample();
            finite = finite && std::isfinite (output.left) && std::isfinite (output.right);
            peak = std::max ({ peak, std::abs (output.left), std::abs (output.right) });
        }
        const auto label = std::string ("Realism ") + (realism > 0.5f ? "100 %" : "0 %");
        context.expect (finite, label + " dense render stays finite");
        context.expect (peak > 1.0e-4f, label + " dense render is audible");
        context.expect (peak <= 1.0001f, label + " dense render stays safety-bounded");
    }
}
void testRealismChangeAppliesOnNextStrike (TestContext& context)
{
    // Moving Realism only marks the string loops stale; a key rebuilds them
    // on its next fresh strike. That strike must match an engine that was
    // prepared at the new value from the start.
    fakepiano::FeltPianoParameters target;
    target.realism = 0.2f;

    auto prepared = std::make_unique<fakepiano::FeltPianoEngine>();
    prepared->setParameters (target);
    prepared->prepare (sampleRate);

    auto moved = std::make_unique<fakepiano::FeltPianoEngine>();
    moved->setParameters (fakepiano::FeltPianoParameters {});
    moved->prepare (sampleRate);
    for (int step = 1; step <= 30; ++step)
    {
        auto parameters = target;
        parameters.realism = 0.5f - 0.01f * static_cast<float> (step);
        moved->setParameters (parameters);
    }
    moved->setParameters (target);
    for (int sample = 0; sample < 48000; ++sample) // let the Realism smoothing settle
        (void) moved->processSample();
    moved->allNotesOff (true);
    prepared->allNotesOff (true);

    bool identical = true;
    prepared->noteOn (57, 0.7f);
    moved->noteOn (57, 0.7f);
    for (int sample = 0; sample < 24000; ++sample)
    {
        const auto a = prepared->processSample();
        const auto b = moved->processSample();
        identical = identical && a.left == b.left && a.right == b.right;
    }
    context.expect (identical, "a strike after moving Realism matches an engine prepared at that value");
}
std::vector<fakepiano::StereoSample> renderMutePhrase (const fakepiano::FeltPianoParameters& parameters,
                                                       bool mute, float velocity = 0.6f,
                                                       bool toggledFirst = false)
{
    auto engine = std::make_unique<fakepiano::FeltPianoEngine>();
    engine->setParameters (parameters);
    engine->prepare (sampleRate);
    if (toggledFirst)
    {
        engine->setFeltMute (! mute);
        engine->setFeltMute (mute);
    }
    else
        engine->setFeltMute (mute);
    std::vector<fakepiano::StereoSample> output;
    output.reserve (72000);
    for (int sample = 0; sample < 72000; ++sample)
    {
        if (sample == 0)
            for (const auto note : { 48, 60, 64, 67 })
                engine->noteOn (note, velocity);
        if (sample == 24000)
            engine->noteOn (72, velocity);
        if (sample == 48000)
            for (const auto note : { 48, 60, 64, 67, 72 })
                engine->noteOff (note);
        output.push_back (engine->processSample());
    }
    return output;
}

// Brightness: the RMS of the sample-to-sample difference over the RMS (rises
// with the high partials).
double brightness (const std::vector<fakepiano::StereoSample>& samples, int start, int end)
{
    double level = 0.0, edge = 0.0;
    for (int index = std::max (1, start); index < end; ++index)
    {
        const auto x = static_cast<double> (samples[static_cast<std::size_t> (index)].left);
        const auto d = x - samples[static_cast<std::size_t> (index - 1)].left;
        level += x * x;
        edge += d * d;
    }
    return std::sqrt (edge / std::max (1.0e-20, level));
}

void testFeltMute (TestContext& context)
{
    const fakepiano::FeltPianoParameters defaults;
    // off is exactly today, even after it was on
    const auto open = renderMutePhrase (defaults, false);
    const auto toggled = renderMutePhrase (defaults, false, 0.6f, true);
    bool identical = true;
    for (std::size_t sample = 0; sample < open.size(); ++sample)
        identical = identical && open[sample].left == toggled[sample].left
                    && open[sample].right == toggled[sample].right;
    context.expect (identical, "felt mute off renders bit-identically to before it existed");

    // on: much softer and darker, and still dynamic
    const auto muted = renderMutePhrase (defaults, true);
    const auto openDb = 20.0 * std::log10 (rmsBetween (open, 0, 24000));
    const auto mutedDb = 20.0 * std::log10 (rmsBetween (muted, 0, 24000));
    // the strings' tone, after the hammer and key noise (which the mute
    // brings closer, so they are left out here)
    const auto openBright = brightness (open, 2400, 24000);
    const auto mutedBright = brightness (muted, 2400, 24000);
    std::cout << "felt mute: " << mutedDb - openDb << " dB, brightness "
              << openBright << " -> " << mutedBright << '\n';
    context.expect (mutedDb < openDb - 8.0, "felt mute is at least 8 dB softer");
    context.expect (mutedBright < 0.8 * openBright, "felt mute is darker");
    const auto soft = renderMutePhrase (defaults, true, 0.25f);
    const auto hard = renderMutePhrase (defaults, true, 0.95f);
    context.expect (20.0 * std::log10 (rmsBetween (hard, 0, 24000) / rmsBetween (soft, 0, 24000)) > 10.0,
                    "felt mute still plays dynamically");
    bool finite = true;
    for (const auto& sample : hard)
        finite = finite && std::isfinite (sample.left) && std::abs (sample.left) < 1.0f;
    context.expect (finite, "felt mute stays finite and under 0 dBFS");

    // flipping it changes the next strikes only: ringing notes carry on
    auto a = std::make_unique<fakepiano::FeltPianoEngine>();
    auto b = std::make_unique<fakepiano::FeltPianoEngine>();
    a->prepare (sampleRate);
    b->prepare (sampleRate);
    a->setSustainPedal (true);
    b->setSustainPedal (true);
    a->noteOn (60, 0.7f);
    b->noteOn (60, 0.7f);
    bool ringingUnchanged = true, nextDiffers = false;
    for (int sample = 0; sample < 48000; ++sample)
    {
        if (sample == 9600)
            b->setFeltMute (true);
        if (sample == 24000)
        {
            a->noteOn (67, 0.7f);
            b->noteOn (67, 0.7f);
        }
        const auto x = a->processSample();
        const auto y = b->processSample();
        if (sample < 24000)
            ringingUnchanged = ringingUnchanged && x.left == y.left && x.right == y.right;
        else
            nextDiffers = nextDiffers || x.left != y.left;
    }
    context.expect (ringingUnchanged && nextDiffers, "felt mute changes the next strike, not ringing notes");
}

void testFeltMutePresetsSitLevel (TestContext& context)
{
    // Felt Rail and Muted Room (Presets.cpp) against Felt Upright, the same
    // phrase at a medium touch: within 2.5 dB.
    auto make = [] (float felt, float dynamics, float mechanics, float imperfection,
                    float stereo, float output, float realism) {
        fakepiano::FeltPianoParameters p;
        p.felt = felt;
        p.dynamics = dynamics;
        p.mechanics = mechanics;
        p.imperfection = imperfection;
        p.stereoWidth = stereo;
        p.outputDb = output;
        p.realism = realism;
        return p;
    };
    const auto upright = renderMutePhrase (make (0.65f, 0.65f, 0.70f, 0.55f, 0.75f, -6.0f, 0.50f), false);
    const auto rail = renderMutePhrase (make (0.70f, 0.55f, 0.80f, 0.50f, 0.55f, 6.0f, 0.45f), true);
    const auto room = renderMutePhrase (make (0.60f, 0.65f, 0.85f, 0.60f, 0.80f, 4.5f, 0.80f), true);
    const auto reference = 20.0 * std::log10 (rmsBetween (upright, 0, 48000));
    const auto railDb = 20.0 * std::log10 (rmsBetween (rail, 0, 48000)) - reference;
    const auto roomDb = 20.0 * std::log10 (rmsBetween (room, 0, 48000)) - reference;
    std::cout << "felt mute presets vs Felt Upright: Felt Rail " << railDb << " dB, Muted Room "
              << roomDb << " dB\n";
    context.expect (std::abs (railDb) < 2.5 && std::abs (roomDb) < 2.5, "felt mute presets sit level");
}

std::vector<fakepiano::StereoSample> renderPrepared (fakepiano::PreparationType type, int low, int high,
                                                     float amount, int note, float velocity,
                                                     double seconds = 3.0, bool hold = true)
{
    auto engine = std::make_unique<fakepiano::FeltPianoEngine>();
    engine->prepare (sampleRate);
    fakepiano::FeltPianoEngine::Preparations list {};
    list[0] = { type, low, high, 0.12f, 1.0f };
    engine->setPreparations (list);
    engine->setPrepareAmount (amount);
    engine->setSustainPedal (hold);
    std::vector<fakepiano::StereoSample> output;
    const auto total = static_cast<int> (seconds * sampleRate);
    output.reserve (static_cast<std::size_t> (total));
    for (int sample = 0; sample < total; ++sample)
    {
        if (sample == 0)
            engine->noteOn (note, velocity);
        output.push_back (engine->processSample());
    }
    return output;
}

bool sameOutput (const std::vector<fakepiano::StereoSample>& a, const std::vector<fakepiano::StereoSample>& b)
{
    if (a.size() != b.size())
        return false;
    for (std::size_t i = 0; i < a.size(); ++i)
        if (a[i].left != b[i].left || a[i].right != b[i].right)
            return false;
    return true;
}

void testPreparedPiano (TestContext& context)
{
    using fakepiano::PreparationType;
    const auto plain = renderPrepared (PreparationType::none, 48, 55, 0.0f, 50, 0.7f);

    // Prepare at 0, whatever the list holds, is the piano as it was
    context.expect (sameOutput (plain, renderPrepared (PreparationType::bolt, 48, 55, 0.0f, 50, 0.7f)),
                    "Prepare at 0 renders bit-identically to an unprepared piano");
    // keys outside every range stay a normal piano
    context.expect (sameOutput (plain, renderPrepared (PreparationType::bolt, 60, 67, 1.0f, 50, 0.7f)),
                    "keys outside the prepared range are untouched");

    auto db = [] (const std::vector<fakepiano::StereoSample>& x, double from, double to) {
        return 20.0 * std::log10 (std::max (1.0e-12, rmsBetween (x, static_cast<int> (from * sampleRate),
                                                                   static_cast<int> (to * sampleRate))));
    };

    // bolts: a different, shorter ring that still dies away (no runaway)
    const auto bolt = renderPrepared (PreparationType::bolt, 48, 55, 1.0f, 50, 0.7f);
    const auto boltFall = db (bolt, 0.4, 0.8) - db (bolt, 2.5, 3.0);
    const auto plainFall = db (plain, 0.4, 0.8) - db (plain, 2.5, 3.0);
    std::cout << "prepared: bolt falls " << boltFall << " dB (plain " << plainFall << ")\n";
    context.expect (! sameOutput (plain, bolt) && boltFall > plainFall + 3.0 && boltFall > 6.0,
                    "a bolt rings shorter than the open string and dies away");

    // rubber: a short thud
    const auto rubber = renderPrepared (PreparationType::rubber, 48, 55, 1.0f, 50, 0.7f);
    const auto thud = db (plain, 0.5, 1.0) - db (rubber, 0.5, 1.0);
    std::cout << "prepared: rubber " << thud << " dB under the open string at 0.5-1 s\n";
    context.expect (thud > 15.0, "rubber damps the note to a short thud");

    // paper: nothing when soft, a buzz when hard
    const auto softPlain = renderPrepared (PreparationType::none, 60, 72, 0.0f, 64, 0.3f, 1.0);
    const auto softPaper = renderPrepared (PreparationType::paper, 60, 72, 1.0f, 64, 0.3f, 1.0);
    const auto hardPlain = renderPrepared (PreparationType::none, 60, 72, 0.0f, 64, 1.0f, 1.0);
    const auto hardPaper = renderPrepared (PreparationType::paper, 60, 72, 1.0f, 64, 1.0f, 1.0);
    context.expect (sameOutput (softPlain, softPaper), "paper stays silent on a soft note");
    context.expect (! sameOutput (hardPlain, hardPaper), "paper buzzes on a hard note");

    // stress: every object over the whole keyboard, dense chords, pedal down
    auto engine = std::make_unique<fakepiano::FeltPianoEngine>();
    engine->prepare (sampleRate);
    fakepiano::FeltPianoEngine::Preparations list {};
    list[0] = { PreparationType::bolt, 36, 52, 0.08f, 1.0f };
    list[1] = { PreparationType::rubber, 53, 64, 0.30f, 1.0f };
    list[2] = { PreparationType::paper, 65, 96, 0.50f, 1.0f };
    engine->setPreparations (list);
    engine->setPrepareAmount (1.0f);
    engine->setSustainPedal (true);
    auto finite = true;
    float peak = 0.0f, early = 0.0f, late = 0.0f;
    for (int sample = 0; sample < static_cast<int> (6.0 * sampleRate); ++sample)
    {
        if (sample % 9600 == 0 && sample < static_cast<int> (2.0 * sampleRate))
            for (const auto note : { 36, 43, 48, 55, 60, 64, 67, 72, 79, 84, 91, 96 })
                engine->noteOn (note + (sample / 9600) % 3, 1.0f);
        const auto x = engine->processSample();
        finite = finite && std::isfinite (x.left) && std::isfinite (x.right);
        peak = std::max (peak, std::abs (x.left));
        if (sample > static_cast<int> (2.5 * sampleRate) && sample < static_cast<int> (3.0 * sampleRate))
            early = std::max (early, std::abs (x.left));
        if (sample > static_cast<int> (5.5 * sampleRate))
            late = std::max (late, std::abs (x.left));
    }
    std::cout << "prepared stress: peak " << peak << ", 2.5-3 s " << early << ", 5.5-6 s " << late << '\n';
    context.expect (finite && peak < 1.0f && late < early, "prepared keys stay finite and never grow");
}

void testEveryHeldNoteDecays (TestContext& context)
{
    // The string/soundboard loop must stay passive on every key: a held note
    // falls at least 6 dB between 0.4-0.8 s and 2.5-3.0 s. Held G#2 and B2
    // once grew without bound here (FakePiano#10).
    for (const auto realism : { 0.5f, 1.0f })
    {
        for (int note = fakepiano::FeltPianoEngine::minimumMidiNote;
             note <= fakepiano::FeltPianoEngine::maximumMidiNote; ++note)
        {
            auto engine = std::make_unique<fakepiano::FeltPianoEngine>();
            fakepiano::FeltPianoParameters parameters;
            parameters.realism = realism;
            engine->setParameters (parameters);
            engine->prepare (sampleRate);
            engine->noteOn (note, 0.8f);
            std::vector<fakepiano::StereoSample> rendered (144000);
            for (auto& sample : rendered)
                sample = engine->processSample();
            const auto early = rmsBetween (rendered, 19200, 38400);
            const auto late = rmsBetween (rendered, 120000, 144000);
            context.expect (late < early * 0.5,
                            "held MIDI note " + std::to_string (note) + " decays at Realism "
                                + std::to_string (realism));
        }
    }
}
} // namespace

// MTS-ESP: a key given a frequency on note-on sounds at that frequency, and
// goes back to equal temperament when the next strike brings none.
void testRetunedKeys (TestContext& context)
{
    constexpr double rate = 48000.0;
    struct Case { int note; double frequency; bool restrikeWhileRinging; };
    constexpr std::array<Case, 5> cases { {
        { 60, 261.6256 * 1.0285, false },  // a quarter tone up
        { 60, 220.0, false },              // three semitones down
        { 40, 72.0, false },               // wound bass, dispersion path
        { 84, 1180.0, false },
        { 60, 300.0, true },               // retuned while the old pitch rings
    } };
    for (const auto& test : cases)
    {
        fakepiano::FeltPianoParameters parameters;
        parameters.imperfection = 0.0f;
        parameters.mechanics = 0.0f;
        auto engine = std::make_unique<fakepiano::FeltPianoEngine>();
        engine->setParameters (parameters);
        engine->prepare (rate);
        if (test.restrikeWhileRinging)
        {
            engine->noteOn (test.note, 0.72f);
            for (int sample = 0; sample < 4800; ++sample)
                (void) engine->processSample();
        }
        engine->noteOn (test.note, 0.72f, static_cast<float> (test.frequency));

        std::vector<fakepiano::StereoSample> rendered;
        bool finite = true;
        for (int sample = 0; sample < static_cast<int> (0.42 * rate); ++sample)
        {
            const auto output = engine->processSample();
            finite = finite && std::isfinite (output.left) && std::isfinite (output.right);
            rendered.push_back (output);
        }
        const auto measured = estimateFundamentalByCorrelation (
            rendered, rate, test.frequency,
            static_cast<int> (0.16 * rate), static_cast<int> (0.40 * rate));
        const auto cents = 1200.0 * std::log2 (measured / test.frequency);
        context.expect (finite, "retuned key stays finite");
        context.expect (std::abs (cents) < 20.0,
                        "retuned key sounds at the given pitch (note="
                            + std::to_string (test.note) + ", hz="
                            + std::to_string (test.frequency) + ", cents="
                            + std::to_string (cents) + ")");
    }

    // Back to equal temperament: the same render as a key never retuned.
    auto render = [] (bool retuneFirst)
    {
        auto engine = std::make_unique<fakepiano::FeltPianoEngine>();
        engine->prepare (rate);
        if (retuneFirst)
        {
            engine->noteOn (60, 0.7f, 300.0f);
            engine->allNotesOff (true);
        }
        engine->reset();
        engine->noteOn (60, 0.7f);
        std::vector<float> out;
        for (int sample = 0; sample < 9600; ++sample)
            out.push_back (engine->processSample().left);
        return out;
    };
    const auto plain = render (false);
    const auto restored = render (true);
    double difference = 0.0;
    for (std::size_t index = 0; index < plain.size(); ++index)
        difference = std::max (difference, static_cast<double> (std::abs (plain[index] - restored[index])));
    context.expect (difference < 1.0e-4,
                    "a key retuned and then played without a frequency is back in equal temperament (diff="
                        + std::to_string (difference) + ")");
}

int main()
{
    TestContext context;
    testSilenceAndFiniteOutput (context);
    testDeterminismAndReset (context);
    testVelocityResponse (context);
    testSustainAndDamping (context);
    testPersistentRestrike (context);
    testFreshStrikeVariation (context);
    testOverlappingNoteOwnership (context);
    testImmediateSilenceAndMonoWidth (context);
    testSupportedSampleRates (context);
    testWaveguideFundamentalAcrossRates (context);
    testImperfectionRestoreAfterPrepare (context);
    testAttackIsStringDriven (context);
    testCausalSympatheticPedalCoupling (context);
    testImmediateClearResetsExtendedResonators (context);
    testExtendedFullPedalDenseStress (context);
    testActiveKeyLimitAndBounds (context);
    testMaximumImperfectionStress (context);
    testRealismMidpointIsUnchanged (context);
    testRealismSweepIsSmooth (context);
    testRealismExtremesStress (context);
    testRealismChangeAppliesOnNextStrike (context);
    testEveryHeldNoteDecays (context);
    testRetunedKeys (context);
    testFeltMute (context);
    testFeltMutePresetsSitLevel (context);
    testPreparedPiano (context);

    if (context.failures != 0)
    {
        std::cerr << context.failures << " assertion(s) failed\n";
        return EXIT_FAILURE;
    }

    std::cout << "All FakePiano engine tests passed\n";
    return EXIT_SUCCESS;
}
