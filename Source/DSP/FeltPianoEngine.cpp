#include "FeltPianoEngine.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

namespace fakepiano
{
namespace
{
// Voicing measured against two reference pianos (FakePiano#10, Tools/refcompare.py).
// Natural partial T60 curve (seconds): floor + span / (1 + (f / knee)^2).
constexpr float naturalT60Floor = 0.3f;
constexpr float naturalT60Span = 6.5f;
constexpr float naturalT60KneeHz = 2500.0f;
// Inharmonicity B: flat through the wound bass, then rising per semitone above C3.
constexpr float bassInharmonicity = 1.4e-4f;
constexpr float inharmonicityRisePerSemitone = 0.075f;
// Lowest upper frequency at which the one-pole string loss is fitted.
constexpr float lossFitUpperHz = 3500.0f;
// Hammer excitation cutoff, relative to f0: base, and octaves gained per unit of velocity texture above pp.
constexpr float hammerBrightnessOctaves = 5.0f;
constexpr float hammerCutoffBase = 0.3f;
// Double decay: the aftersound string rings this much longer (bass to top), the others slightly shorter.
constexpr float aftersoundT60ScaleBass = 5.5f;
constexpr float aftersoundT60ScaleTop = 2.5f;
constexpr float promptT60Scale = 0.8f;
// Soundboard radiation high-pass (the bass fundamental radiates weakly).
constexpr float radiationHighPassHz = 140.0f;
constexpr float radiationHighPassQ = 0.65f;
// Key-bed knock grows steeply with velocity.
constexpr float keyBedVelocityExponent = 2.5f;
// Level trims (dB): per unit of texture above pp, and the lift at MIDI 36 fading out by MIDI 52.
constexpr float brightnessTrimDb = 12.0f;
constexpr float bassLiftDb = 8.0f;
// Radiation low-pass cutoff relative to f0 (below MIDI 72).
constexpr float radiationCutoffRatio = 3.5f;
constexpr float pi = 3.14159265358979323846f;
constexpr float twoPi = 2.0f * pi;

float coefficientForTime (float seconds, double sampleRate) noexcept
{
    return std::exp (-1.0f / std::max (1.0f, seconds * static_cast<float> (sampleRate)));
}

float radiusForT60 (float seconds, double sampleRate) noexcept
{
    return std::pow (0.001f, 1.0f / std::max (1.0f, seconds * static_cast<float> (sampleRate)));
}

float organicAmount (float imperfection) noexcept
{
    const auto value = std::clamp (imperfection, 0.0f, 1.0f);
    return value * (0.45f + 0.55f * value);
}

float plateModeShape (int xOrder, int yOrder, float x, float y) noexcept
{
    return std::sin (pi * static_cast<float> (xOrder) * x)
           * std::sin (pi * static_cast<float> (yOrder) * y);
}

std::array<float, 4> bridgeRegionWeights (float position) noexcept
{
    std::array<float, 4> weights {};
    const auto scaled = 3.0f * std::clamp (position, 0.0f, 1.0f);
    const auto lower = std::clamp (static_cast<int> (scaled), 0, 3);
    const auto upper = std::min (3, lower + 1);
    const auto fraction = scaled - static_cast<float> (lower);
    weights[static_cast<std::size_t> (lower)] = 1.0f - fraction;
    weights[static_cast<std::size_t> (upper)] += fraction;
    return weights;
}

float safetyLimit (float sample) noexcept
{
    constexpr float knee = 0.90f;
    const auto magnitude = std::abs (sample);
    if (magnitude <= knee)
        return sample;

    const auto limited = knee + (1.0f - knee)
                                    * std::tanh ((magnitude - knee) / (1.0f - knee));
    return std::copysign (limited, sample);
}

float allpassPhase (float coefficient, float omega) noexcept
{
    const auto cosine = std::cos (omega);
    const auto sine = std::sin (omega);
    const auto numeratorPhase = std::atan2 (-sine, coefficient + cosine);
    const auto denominatorPhase = std::atan2 (-coefficient * sine,
                                               1.0f + coefficient * cosine);
    auto phase = numeratorPhase - denominatorPhase;
    if (phase > 0.0f)
        phase -= twoPi;
    return phase;
}

// Phase of the second-order allpass (a2 + a1 z^-1 + z^-2) / (1 + a1 z^-1 + a2 z^-2)
// with poles r e^{+-j theta}, unwrapped: 0 at DC, falling to -4 pi at Nyquist.
double biquadAllpassPhase (double theta, double radius, double omega) noexcept
{
    const auto below = std::atan2 (-radius * std::sin (theta - omega),
                                   1.0 - radius * std::cos (theta - omega));
    const auto above = std::atan2 (radius * std::sin (theta + omega),
                                   1.0 - radius * std::cos (theta + omega));
    return -2.0 * omega - 2.0 * (below + above);
}

// Low-bass dispersion: four second-order allpass sections whose poles sit
// among the partials they stretch (after Abel, Valimaki & Smith, "Robust,
// efficient design of allpass filters for dispersive string sound
// synthesis", 2010). A cascade of identical first-order sections has at most
// pi of phase per section and spends most of it far above the partials that
// matter, so it cannot follow B k^2 out to the 20th-35th partial of a
// 65-160 Hz string; these sections place 2 pi each inside that band.
//
// The poles are fitted by a few Levenberg-Marquardt steps to the loop phase
// of partials 1..bassDispersionFitPartials of a stiff string with the key's
// inharmonicity, with the fundamental anchored (the integer delay and tuning
// allpass close the loop at f0 exactly afterwards). The start point is the
// fit for B = 1.4e-4 at 65 Hz / 48 kHz, written per section as the pole
// frequency and the pole bandwidth in units of f0; the fit then converges in a
// handful of steps for any bass B, f0 and sample rate.
constexpr int bassDispersionSections = 4;
constexpr int bassDispersionFitPartials = 34;
constexpr float bassDispersionMaximumHz = 160.0f;
constexpr std::array<double, bassDispersionSections> bassDispersionStartFrequency {
    2.2881, 7.3737, 13.3411, 20.8977
};
constexpr std::array<double, bassDispersionSections> bassDispersionStartBandwidth {
    4.6288, 4.3583, 4.3859, 5.0428
};

struct BassDispersionDesign
{
    std::array<float, bassDispersionSections> a1 {};
    std::array<float, bassDispersionSections> a2 {};
    std::array<double, bassDispersionSections> theta {};
    std::array<double, bassDispersionSections> radius {};
    bool valid = false;
};

BassDispersionDesign designBassDispersion (double fundamental, double inharmonicity,
                                           double sampleRate) noexcept
{
    constexpr int parameterCount = 2 * bassDispersionSections;
    constexpr int residualCount = bassDispersionFitPartials - 1;
    constexpr double twoPiDouble = 6.283185307179586476925;
    BassDispersionDesign design;

    const auto omega0 = twoPiDouble * fundamental / sampleRate;
    // Each partial's frequency and its e^{-j omega}, e^{-2j omega}, so a
    // section's phase there costs one atan2.
    std::array<double, bassDispersionFitPartials> omegas {};
    std::array<std::array<double, 4>, bassDispersionFitPartials> phasors {};
    for (int partial = 1; partial <= bassDispersionFitPartials; ++partial)
    {
        const auto k = static_cast<double> (partial);
        const auto index = static_cast<std::size_t> (partial - 1);
        omegas[index] = k * omega0 * std::sqrt (1.0 + inharmonicity * k * k);
        phasors[index] = { std::cos (omegas[index]), std::sin (omegas[index]),
                           std::cos (2.0 * omegas[index]), std::sin (2.0 * omegas[index]) };
    }
    // The fitted band has to sit well below Nyquist.
    if (! (omegas.back() < 0.80 * 3.141592653589793) || omega0 <= 0.0)
        return design;

    // Parameters: pole angle, log (1 - pole radius) per section.
    std::array<double, parameterCount> parameters {};
    for (int section = 0; section < bassDispersionSections; ++section)
    {
        const auto index = static_cast<std::size_t> (section);
        parameters[2 * index] = bassDispersionStartFrequency[index] * omega0;
        parameters[2 * index + 1] = std::log (
            1.0 - std::exp (-bassDispersionStartBandwidth[index] * omega0));
    }

    const auto residuals = [&omegas, &phasors] (const std::array<double, parameterCount>& p,
                                                std::array<double, residualCount>& out) noexcept
    {
        std::array<double, bassDispersionSections> a1 {};
        std::array<double, bassDispersionSections> a2 {};
        for (int section = 0; section < bassDispersionSections; ++section)
        {
            const auto index = static_cast<std::size_t> (section);
            const auto radius = 1.0 - std::exp (p[2 * index + 1]);
            a1[index] = -2.0 * radius * std::cos (p[2 * index]);
            a2[index] = radius * radius;
        }
        // Phase lag of the cascade at a partial: each section's denominator
        // 1 + a1 e^{-j w} + a2 e^{-2j w} stays in the right half plane's
        // argument range (-pi, pi), so its phase needs no unwrapping.
        const auto lag = [&] (int partialIndex) noexcept
        {
            const auto& phasor = phasors[static_cast<std::size_t> (partialIndex)];
            auto value = 0.0;
            for (int section = 0; section < bassDispersionSections; ++section)
            {
                const auto index = static_cast<std::size_t> (section);
                const auto real = 1.0 + a1[index] * phasor[0] + a2[index] * phasor[2];
                const auto imaginary = -(a1[index] * phasor[1] + a2[index] * phasor[3]);
                value += 2.0 * omegas[static_cast<std::size_t> (partialIndex)]
                         + 2.0 * std::atan2 (imaginary, real);
            }
            return value;
        };
        // A pure delay closes the loop at the fundamental; what remains is
        // the stretch error of every other partial, in periods of that partial.
        const auto delay = (twoPiDouble - lag (0)) / omegas[0];
        auto cost = 0.0;
        for (int partial = 2; partial <= bassDispersionFitPartials; ++partial)
        {
            const auto omega = omegas[static_cast<std::size_t> (partial - 1)];
            const auto target = twoPiDouble * static_cast<double> (partial);
            const auto error = (delay * omega + lag (partial - 1) - target) / target;
            out[static_cast<std::size_t> (partial - 2)] = error;
            cost += error * error;
        }
        return cost;
    };

    std::array<double, residualCount> residual {};
    std::array<double, residualCount> trialResidual {};
    std::array<std::array<double, residualCount>, parameterCount> jacobian {};
    auto cost = residuals (parameters, residual);
    auto damping = 1.0e-2;
    for (int iteration = 0; iteration < 8; ++iteration)
    {
        constexpr double step = 1.0e-4;
        for (int column = 0; column < parameterCount; ++column)
        {
            auto shifted = parameters;
            shifted[static_cast<std::size_t> (column)] += step;
            residuals (shifted, trialResidual);
            for (int row = 0; row < residualCount; ++row)
                jacobian[static_cast<std::size_t> (column)][static_cast<std::size_t> (row)]
                    = (trialResidual[static_cast<std::size_t> (row)]
                       - residual[static_cast<std::size_t> (row)])
                      / step;
        }

        std::array<std::array<double, parameterCount>, parameterCount> normal {};
        std::array<double, parameterCount> gradient {};
        for (int a = 0; a < parameterCount; ++a)
        {
            const auto& columnA = jacobian[static_cast<std::size_t> (a)];
            for (int b = 0; b < parameterCount; ++b)
            {
                const auto& columnB = jacobian[static_cast<std::size_t> (b)];
                auto sum = 0.0;
                for (int row = 0; row < residualCount; ++row)
                    sum += columnA[static_cast<std::size_t> (row)]
                           * columnB[static_cast<std::size_t> (row)];
                normal[static_cast<std::size_t> (a)][static_cast<std::size_t> (b)] = sum;
            }
            auto sum = 0.0;
            for (int row = 0; row < residualCount; ++row)
                sum += columnA[static_cast<std::size_t> (row)]
                       * residual[static_cast<std::size_t> (row)];
            gradient[static_cast<std::size_t> (a)] = -sum;
        }

        auto improved = false;
        for (int attempt = 0; attempt < 6 && ! improved; ++attempt)
        {
            // Solve (N + damping diag N) x = g by Gaussian elimination.
            auto system = normal;
            auto solution = gradient;
            for (int a = 0; a < parameterCount; ++a)
                system[static_cast<std::size_t> (a)][static_cast<std::size_t> (a)]
                    *= 1.0 + damping;
            auto singular = false;
            for (int pivot = 0; pivot < parameterCount && ! singular; ++pivot)
            {
                auto best = pivot;
                for (int row = pivot + 1; row < parameterCount; ++row)
                    if (std::abs (system[static_cast<std::size_t> (row)][static_cast<std::size_t> (pivot)])
                        > std::abs (system[static_cast<std::size_t> (best)][static_cast<std::size_t> (pivot)]))
                        best = row;
                std::swap (system[static_cast<std::size_t> (pivot)],
                           system[static_cast<std::size_t> (best)]);
                std::swap (solution[static_cast<std::size_t> (pivot)],
                           solution[static_cast<std::size_t> (best)]);
                const auto diagonal = system[static_cast<std::size_t> (pivot)][static_cast<std::size_t> (pivot)];
                if (std::abs (diagonal) < 1.0e-300)
                {
                    singular = true;
                    break;
                }
                for (int row = pivot + 1; row < parameterCount; ++row)
                {
                    const auto factor = system[static_cast<std::size_t> (row)][static_cast<std::size_t> (pivot)]
                                        / diagonal;
                    for (int column = pivot; column < parameterCount; ++column)
                        system[static_cast<std::size_t> (row)][static_cast<std::size_t> (column)]
                            -= factor * system[static_cast<std::size_t> (pivot)][static_cast<std::size_t> (column)];
                    solution[static_cast<std::size_t> (row)]
                        -= factor * solution[static_cast<std::size_t> (pivot)];
                }
            }
            if (singular)
            {
                damping *= 10.0;
                continue;
            }
            for (int row = parameterCount - 1; row >= 0; --row)
            {
                auto sum = solution[static_cast<std::size_t> (row)];
                for (int column = row + 1; column < parameterCount; ++column)
                    sum -= system[static_cast<std::size_t> (row)][static_cast<std::size_t> (column)]
                           * solution[static_cast<std::size_t> (column)];
                solution[static_cast<std::size_t> (row)]
                    = sum / system[static_cast<std::size_t> (row)][static_cast<std::size_t> (row)];
            }

            auto trial = parameters;
            for (int a = 0; a < parameterCount; ++a)
                trial[static_cast<std::size_t> (a)] += solution[static_cast<std::size_t> (a)];
            auto usable = true;
            for (int section = 0; section < bassDispersionSections; ++section)
            {
                const auto index = static_cast<std::size_t> (2 * section);
                usable = usable && std::isfinite (trial[index]) && std::isfinite (trial[index + 1])
                         && trial[index] > 0.0 && trial[index] < 3.0
                         && trial[index + 1] < std::log (0.5) && trial[index + 1] > std::log (1.0e-4);
            }
            const auto trialCost = usable ? residuals (trial, trialResidual)
                                          : std::numeric_limits<double>::max();
            if (trialCost < cost)
            {
                const auto gain = (cost - trialCost) / std::max (cost, 1.0e-30);
                parameters = trial;
                residual = trialResidual;
                cost = trialCost;
                damping = std::max (1.0e-6, damping * 0.3);
                improved = true;
                if (gain < 1.0e-4)
                    iteration = 8;
            }
            else
            {
                damping *= 10.0;
            }
        }
        if (! improved)
            break;
    }

    for (int section = 0; section < bassDispersionSections; ++section)
    {
        const auto index = static_cast<std::size_t> (section);
        const auto theta = parameters[2 * index];
        const auto radius = 1.0 - std::exp (parameters[2 * index + 1]);
        if (! std::isfinite (theta) || ! std::isfinite (radius))
            return design;
        design.theta[index] = theta;
        design.radius[index] = radius;
        design.a1[index] = static_cast<float> (-2.0 * radius * std::cos (theta));
        design.a2[index] = static_cast<float> (radius * radius);
    }
    design.valid = true;
    return design;
}

float onePoleMagnitude (float pole, float omega) noexcept
{
    const auto denominator = std::sqrt (1.0f + pole * pole
                                        - 2.0f * pole * std::cos (omega));
    return (1.0f - pole) / std::max (denominator, 1.0e-8f);
}

float onePolePhase (float pole, float omega) noexcept
{
    return -std::atan2 (pole * std::sin (omega),
                        1.0f - pole * std::cos (omega));
}
// Natural (undamped) T60 of a string partial at frequency f, before the
// per-key and per-string scales. Measured against the Iowa Steinway B and a
// Steinhoff upright (FakePiano#10): partials below ~1 kHz lose 6-12 dB/s and
// the loss only rises steeply above ~2.5 kHz.
float naturalT60ForFrequency (float frequency) noexcept
{
    return naturalT60Floor + naturalT60Span / (1.0f + std::pow (frequency / naturalT60KneeHz, 2.0f));
}
} // namespace

void FeltPianoEngine::Mode::clear() noexcept
{
    state1 = 0.0f;
    state2 = 0.0f;
    pendingExcitation = 0.0f;
    dampingDelaySamples = 0;
}

float FeltPianoEngine::Mode::process (float coefficientSmoothing,
                                      float pitchSmoothing) noexcept
{
    targetCosine += pitchSmoothing * pitchRelaxScale
                    * (settledCosine - targetCosine);
    cosine += coefficientSmoothing * (targetCosine - cosine);
    currentRadius += coefficientSmoothing * (targetRadius - currentRadius);
    const auto coefficient1 = 2.0f * currentRadius * cosine;
    const auto coefficient2 = -(currentRadius * currentRadius);
    const auto output = coefficient1 * state1 + coefficient2 * state2 + pendingExcitation;
    pendingExcitation = 0.0f;
    state2 = state1;
    state1 = std::abs (output) < 1.0e-20f ? 0.0f : output;
    return output;
}

float FeltPianoEngine::FirstOrderAllpass::process (float input) noexcept
{
    const auto output = coefficient * input + inputState
                        - coefficient * outputState;
    inputState = input;
    outputState = std::abs (output) < 1.0e-20f ? 0.0f : output;
    return outputState;
}

void FeltPianoEngine::FirstOrderAllpass::clear() noexcept
{
    inputState = 0.0f;
    outputState = 0.0f;
}

float FeltPianoEngine::SecondOrderAllpass::process (float input) noexcept
{
    auto output = a2 * (input - output2) + a1 * (input1 - output1) + input2;
    output = std::abs (output) < 1.0e-20f ? 0.0f : output;
    input2 = input1;
    input1 = input;
    output2 = output1;
    output1 = output;
    return output;
}

void FeltPianoEngine::SecondOrderAllpass::clear() noexcept
{
    input1 = 0.0f;
    input2 = 0.0f;
    output1 = 0.0f;
    output2 = 0.0f;
}

float FeltPianoEngine::WaveguideString::readIncoming() noexcept
{
    auto value = primingSamples > 0
                     ? 0.0f
                     : delayLine[static_cast<std::size_t> (writeIndex)];
    value = tuning.process (value);
    for (int section = 0; section < dispersionSectionCount; ++section)
        value = dispersion[static_cast<std::size_t> (section)].process (value);
    for (int section = 0; section < bassDispersionCount; ++section)
        value = bassDispersion[static_cast<std::size_t> (section)].process (value);
    incoming = -value; // The folded nut reflection supplies the second sign.
    return incoming;
}

void FeltPianoEngine::WaveguideString::writeReflected (float value) noexcept
{
    reflected = std::abs (value) < 1.0e-20f ? 0.0f : value;
    delayLine[static_cast<std::size_t> (writeIndex)] = reflected;
    if (++writeIndex >= delaySamples)
        writeIndex = 0;
    if (primingSamples > 0)
        --primingSamples;
}

float FeltPianoEngine::WaveguideString::prepare (float value) noexcept
{
    constexpr int mask = preparationHistorySize - 1;
    static_assert ((preparationHistorySize & mask) == 0, "the history is a power of two");
    auto result = value;
    switch (preparationType)
    {
        case PreparationType::rubber:
        {
            // a point damper: modes with a node at the object pass, the others
            // lose up to the damper's share each trip (a passive comb)
            const auto delayed = preparationHistory[static_cast<std::size_t> ((preparationIndex - preparationDelay) & mask)];
            preparationHistory[static_cast<std::size_t> (preparationIndex)] = value;
            result = value - 0.5f * preparationDamper * (value - delayed);
            break;
        }
        case PreparationType::bolt:
        {
            // a point mass: an allpass comb bends each partial by its own
            // amount (gong-like), and the bolt takes a little energy away
            const auto delayed = preparationHistory[static_cast<std::size_t> ((preparationIndex - preparationDelay) & mask)];
            const auto v = value - preparationAllpass * delayed;
            preparationHistory[static_cast<std::size_t> (preparationIndex)] = v;
            result = preparationKeep * (preparationAllpass * v + delayed);
            break;
        }
        case PreparationType::paper:
        {
            // a rattle: past the gap the paper slaps the string; the part of
            // the wave beyond it comes back only partly, and unevenly (a buzz)
            const auto held = std::clamp (value, -preparationGap, preparationGap);
            const auto excess = value - held;
            if (excess != 0.0f)
            {
                rattleNoise = rattleNoise * 1664525u + 1013904223u;
                const auto r = static_cast<float> (rattleNoise >> 8) * (1.0f / 16777216.0f);
                result = held + excess * (1.0f - preparationRattle) * r;
            }
            break;
        }
        case PreparationType::none:
            break;
    }
    preparationIndex = (preparationIndex + 1) & mask;
    return result;
}

void FeltPianoEngine::WaveguideString::clearPreparation() noexcept
{
    preparationHistory.fill (0.0f);
    preparationIndex = 0;
}

void FeltPianoEngine::WaveguideString::clear() noexcept
{
    writeIndex = 0;
    primingSamples = delaySamples;
    tuning.clear();
    for (auto& section : dispersion)
        section.clear();
    for (auto& section : bassDispersion)
        section.clear();
    lossState = 0.0f;
    incoming = 0.0f;
    previousIncoming = 0.0f;
    reflected = 0.0f;
    dampingDelaySamples = 0;
    currentLoopGain = naturalLoopGain;
    targetLoopGain = naturalLoopGain;
    currentLossPole = naturalLossPole;
    targetLossPole = naturalLossPole;
}

void FeltPianoEngine::MechanicalTransient::start (TransientType type,
                                                   double newSampleRate,
                                                   std::uint64_t seed,
                                                   float velocityTexture,
                                                   float variation,
                                                   float registerPosition,
                                                   int delay) noexcept
{
    random.reseed (seed);
    active = true;
    delaySamples = std::max (0, delay);
    attackState = 1.0f;
    decayState = 1.0f;

    float attackMs = 0.05f;
    float baseGain = 0.08f;
    std::array<float, mechanicalModeCount> frequencies {};
    std::array<float, mechanicalModeCount> decayTimes {};
    std::array<float, mechanicalModeCount> weights {};

    switch (type)
    {
        case TransientType::keyBed:
            attackMs = 0.025f;
            // The key meets the key bed about as hard as it was played.
            baseGain = 0.72f * 0.79f * std::pow (velocityTexture, keyBedVelocityExponent);
            frequencies = { 650.0f, 820.0f, 1080.0f, 1430.0f };
            decayTimes = { 0.0080f, 0.0062f, 0.0045f, 0.0032f };
            weights = { 0.43f, -0.29f, 0.18f, -0.10f };
            break;
        case TransientType::keyRelease:
            attackMs = 0.050f;
            baseGain = 0.0085f;
            frequencies = { 185.0f, 315.0f, 545.0f, 875.0f };
            decayTimes = { 0.022f, 0.017f, 0.012f, 0.0085f };
            weights = { 0.46f, -0.27f, 0.17f, -0.10f };
            break;
        case TransientType::damper:
            attackMs = 0.18f;
            baseGain = 0.0105f;
            frequencies = { 76.0f, 138.0f, 238.0f, 405.0f };
            decayTimes = { 0.055f, 0.044f, 0.032f, 0.021f };
            weights = { 0.50f, -0.26f, 0.15f, -0.09f };
            break;
    }

    if (type == TransientType::keyBed)
    {
        const auto upper = std::clamp (registerPosition, 0.0f, 1.0f);
        const auto registerScale = 1.0f
                                   + 2.6f
                                         * std::pow (upper, 1.4f);
        for (auto& frequency : frequencies)
            frequency *= registerScale;
        weights[0] *= 1.0f - 0.45f * upper;
        weights[1] *= 1.0f - 0.20f * upper;
        weights[2] *= 1.0f + 0.80f * upper;
        weights[3] *= 1.0f + 1.80f * upper;
    }

    const auto variationGain = std::pow (10.0f, variation * 2.0f / 20.0f);
    gain = baseGain * variationGain;
    attackCoefficient = coefficientForTime (attackMs * 0.001f, newSampleRate);
    decayCoefficient = radiusForT60 (
        *std::max_element (decayTimes.begin(), decayTimes.end()), newSampleRate);

    float weightNormalisation = 0.0f;
    for (int index = 0; index < mechanicalModeCount; ++index)
    {
        const auto frequencyVariation = 1.0f + 0.035f * variation
                                        + 0.025f * random.nextSignedFloat();
        const auto decayVariation = std::exp (0.12f * random.nextSignedFloat());
        const auto gainVariation = 1.0f + 0.12f * random.nextSignedFloat();
        const auto frequency = std::min (
            0.42f * static_cast<float> (newSampleRate),
            frequencies[static_cast<std::size_t> (index)] * frequencyVariation);
        const auto rotation = twoPi * frequency / static_cast<float> (newSampleRate);
        oscillatorSin[static_cast<std::size_t> (index)] = 0.0f;
        oscillatorCos[static_cast<std::size_t> (index)] = 1.0f;
        rotationSin[static_cast<std::size_t> (index)] = std::sin (rotation);
        rotationCos[static_cast<std::size_t> (index)] = std::cos (rotation);
        modalDecay[static_cast<std::size_t> (index)] = radiusForT60 (
            decayTimes[static_cast<std::size_t> (index)] * decayVariation,
            newSampleRate);
        modalGain[static_cast<std::size_t> (index)]
            = weights[static_cast<std::size_t> (index)] * gainVariation;
        weightNormalisation += std::abs (modalGain[static_cast<std::size_t> (index)]);
    }

    const auto modalScale = 0.58f / std::max (0.1f, weightNormalisation);
    for (auto& modeGain : modalGain)
        modeGain *= modalScale;
}

float FeltPianoEngine::MechanicalTransient::process() noexcept
{
    if (! active)
        return 0.0f;

    if (delaySamples > 0)
    {
        --delaySamples;
        return 0.0f;
    }

    attackState *= attackCoefficient;
    decayState *= decayCoefficient;
    const auto envelope = 1.0f - attackState;
    float modalOutput = 0.0f;
    for (int index = 0; index < mechanicalModeCount; ++index)
    {
        const auto arrayIndex = static_cast<std::size_t> (index);
        const auto decay = modalDecay[arrayIndex];
        const auto nextSin = (oscillatorSin[arrayIndex] * rotationCos[arrayIndex]
                              + oscillatorCos[arrayIndex] * rotationSin[arrayIndex])
                             * decay;
        const auto nextCos = (oscillatorCos[arrayIndex] * rotationCos[arrayIndex]
                              - oscillatorSin[arrayIndex] * rotationSin[arrayIndex])
                             * decay;
        oscillatorSin[arrayIndex] = nextSin;
        oscillatorCos[arrayIndex] = nextCos;
        modalOutput += modalGain[arrayIndex] * nextSin;
    }

    if (decayState < 1.0e-5f)
    {
        clear();
        return 0.0f;
    }

    return modalOutput * envelope * gain;
}

void FeltPianoEngine::MechanicalTransient::clear() noexcept
{
    active = false;
    delaySamples = 0;
    attackState = 0.0f;
    decayState = 0.0f;
    oscillatorSin.fill (0.0f);
    oscillatorCos.fill (1.0f);
    rotationSin.fill (0.0f);
    rotationCos.fill (1.0f);
    modalDecay.fill (0.0f);
    modalGain.fill (0.0f);
}

float FeltPianoEngine::MechanicalTransient::approximateLevel() const noexcept
{
    return active ? std::abs (gain * decayState) : 0.0f;
}

float FeltPianoEngine::HammerContact::processForce (float stringPosition) noexcept
{
    if (! active)
        return 0.0f;

    float force = 0.0f;
    if (! contactFinished)
    {
        const auto scaledStringPosition = std::clamp (
            stringPosition * stringMotionScale, -0.45f, 0.45f);
        const auto stringVelocity = scaledStringPosition - previousStringPosition;
        previousStringPosition = scaledStringPosition;

        // A dimensionless hammer mass advances into the previous-sample string
        // displacement. The modal resonators contain a leading sample of delay,
        // so this one-sided nonlinear contact has no algebraic feedback loop.
        hammerPosition += hammerVelocity;
        const auto compression = hammerPosition - scaledStringPosition;
        const auto compressionRate = hammerVelocity - stringVelocity;
        if (compression > 0.0f)
        {
            compressionStarted = true;
            const auto loadingScale = compressionRate >= 0.0f
                                          ? 1.0f + feltHysteresis
                                          : 1.0f - feltHysteresis;
            const auto boundedCompression = std::min (compression, 2.0f);
            const auto physicalForce = std::min (
                0.25f,
                hammerStiffness * std::pow (boundedCompression, hammerExponent)
                    * loadingScale);
            hammerVelocity -= physicalForce;
            force = physicalForce * forceNormalisation;
        }
        else if (compressionStarted && compressionRate <= 0.0f && sampleIndex > 2)
        {
            contactFinished = true;
            releaseSamplesRemaining = maximumDelaySamples + 1;
        }

        if (sampleIndex >= maximumContactSamples)
        {
            contactFinished = true;
            releaseSamplesRemaining = maximumDelaySamples + 1;
        }
    }

    for (std::size_t index = forceHistory.size() - 1; index > 0; --index)
        forceHistory[index] = forceHistory[index - 1];
    forceHistory.front() = force;

    ++sampleIndex;
    if (contactFinished && --releaseSamplesRemaining <= 0)
        active = false;
    return force;
}

float FeltPianoEngine::HammerContact::processStringExcitation (int stringIndex,
                                                                float force) noexcept
{
    const auto index = static_cast<std::size_t> (
        std::clamp (stringIndex, 0, maximumPrimaryStrings - 1));
    auto& state = excitationStates[index];
    auto& state2 = excitationStates2[index];
    const auto coefficient = excitationCoefficients[index];
    state += coefficient * (force - state);
    state2 += coefficient * (state - state2);

    auto& history = hammerCombHistory[index];
    auto& writeIndex = hammerCombWriteIndices[index];
    history[static_cast<std::size_t> (writeIndex)] = state2;
    const auto delay = std::clamp (hammerCombDelaySamples[index], 0.0f,
                                   static_cast<float> (maximumHammerCombDelaySamples - 2));
    const auto integerDelay = static_cast<int> (delay);
    const auto fraction = delay - static_cast<float> (integerDelay);
    auto firstIndex = writeIndex - integerDelay;
    if (firstIndex < 0)
        firstIndex += maximumHammerCombDelaySamples;
    auto secondIndex = firstIndex - 1;
    if (secondIndex < 0)
        secondIndex += maximumHammerCombDelaySamples;
    const auto delayed = history[static_cast<std::size_t> (firstIndex)]
                         + fraction
                               * (history[static_cast<std::size_t> (secondIndex)]
                                  - history[static_cast<std::size_t> (firstIndex)]);
    if (++writeIndex >= maximumHammerCombDelaySamples)
        writeIndex = 0;

    // A force and its delayed opposite form the reciprocal hammer-position
    // comb without placing a time-varying filter in the feedback loop.
    return stringGains[index] * (state2 - delayed);
}

float FeltPianoEngine::HammerContact::forceForDelay (int delaySamples) const noexcept
{
    const auto index = std::clamp (delaySamples, 0,
                                   static_cast<int> (forceHistory.size()) - 1);
    return forceHistory[static_cast<std::size_t> (index)];
}

void FeltPianoEngine::HammerContact::clear() noexcept
{
    active = false;
    compressionStarted = false;
    contactFinished = false;
    sampleIndex = 0;
    contactSamples = 1;
    maximumContactSamples = 1;
    maximumDelaySamples = 0;
    releaseSamplesRemaining = 0;
    bodyGain = 0.0f;
    hammerPosition = 0.0f;
    hammerVelocity = 0.0f;
    hammerStiffness = 0.0f;
    hammerExponent = 2.5f;
    forceNormalisation = 1.0f;
    stringMotionScale = 1.0f;
    previousStringPosition = 0.0f;
    feltHysteresis = 0.0f;
    modeGains.fill (0.0f);
    observationGains.fill (0.0f);
    stringGains.fill (0.0f);
    stringObservationGains.fill (0.0f);
    excitationStates.fill (0.0f);
    excitationStates2.fill (0.0f);
    excitationCoefficients.fill (0.0f);
    hammerCombDelaySamples.fill (0.0f);
    hammerCombWriteIndices.fill (0);
    for (auto& history : hammerCombHistory)
        history.fill (0.0f);
    forceHistory.fill (0.0f);
}

float FeltPianoEngine::HammerContact::approximateLevel() const noexcept
{
    return active ? bodyGain / static_cast<float> (std::max (1, contactSamples)) : 0.0f;
}

float FeltPianoEngine::LongitudinalMode::process (float input) noexcept
{
    const auto output = coefficient1 * state1 + coefficient2 * state2
                        + inputGain * input;
    state2 = state1;
    state1 = std::abs (output) < 1.0e-20f ? 0.0f : output;
    return output * outputGain;
}

void FeltPianoEngine::LongitudinalMode::clear() noexcept
{
    state1 = 0.0f;
    state2 = 0.0f;
}

float FeltPianoEngine::Biquad::process (float input) noexcept
{
    const auto output = b0 * input + state1;
    state1 = b1 * input - a1 * output + state2;
    state2 = b2 * input - a2 * output;
    if (std::abs (state1) < 1.0e-20f)
        state1 = 0.0f;
    if (std::abs (state2) < 1.0e-20f)
        state2 = 0.0f;
    return output;
}

void FeltPianoEngine::Biquad::clear() noexcept
{
    state1 = 0.0f;
    state2 = 0.0f;
}

float FeltPianoEngine::SyntheticVoice::process() noexcept
{
    envelope += attackCoefficient * (1.0f - envelope);
    float output = 0.0f;
    for (int index = 0; index < partialCount; ++index)
    {
        const auto i = static_cast<std::size_t> (index);
        output += gain[i] * sine[i];
        const auto nextSine = sine[i] * rotationCosine[i] + cosine[i] * rotationSine[i];
        cosine[i] = cosine[i] * rotationCosine[i] - sine[i] * rotationSine[i];
        sine[i] = nextSine;
        gain[i] *= released ? decay[i] * releaseDecay : decay[i];
    }
    if (level() < 1.0e-6f)
        clear();
    return envelope * output;
}

float FeltPianoEngine::SyntheticVoice::level() const noexcept
{
    float sum = 0.0f;
    for (const auto value : gain)
        sum += std::abs (value);
    return sum;
}

void FeltPianoEngine::SyntheticVoice::clear() noexcept
{
    sine.fill (0.0f);
    cosine.fill (1.0f);
    gain.fill (0.0f);
    envelope = 0.0f;
    active = false;
    released = false;
}

void SmallRoom::prepare (double sampleRate)
{
    // Mutually prime line lengths for a small wooden room, about 9 to 19 ms.
    constexpr std::array<float, lineCount> lengthsMs {
        9.1f, 10.7f, 11.9f, 13.3f, 14.9f, 16.1f, 17.3f, 19.1f
    };
    constexpr float decaySeconds = 0.85f;
    const auto rate = static_cast<float> (sampleRate);
    for (int index = 0; index < lineCount; ++index)
    {
        const auto i = static_cast<std::size_t> (index);
        const auto length = std::max (8, static_cast<int> (lengthsMs[i] * 0.001f * rate));
        lines[i].assign (static_cast<std::size_t> (length), 0.0f);
        feedback[i] = std::pow (0.001f, static_cast<float> (length) / (decaySeconds * rate));
    }
    predelay.assign (static_cast<std::size_t> (std::max (1.0f, 0.007f * rate)), 0.0f);
    damping = 1.0f - std::exp (-twoPi * 4200.0f / rate);
    inputCoefficient = 1.0f - std::exp (-twoPi * 6000.0f / rate);
    clear();
}

void SmallRoom::clear() noexcept
{
    for (auto& line : lines)
        std::fill (line.begin(), line.end(), 0.0f);
    std::fill (predelay.begin(), predelay.end(), 0.0f);
    positions.fill (0);
    lowpass.fill (0.0f);
    predelayPosition = 0;
    inputLowpass = 0.0f;
}

StereoSample SmallRoom::process (float input) noexcept
{
    if (predelay.empty())
        return {};

    inputLowpass += inputCoefficient * (input - inputLowpass);
    auto& delayed = predelay[static_cast<std::size_t> (predelayPosition)];
    const auto roomInput = delayed;
    delayed = inputLowpass;
    predelayPosition = (predelayPosition + 1) % static_cast<int> (predelay.size());

    std::array<float, lineCount> outputs {};
    for (int index = 0; index < lineCount; ++index)
    {
        const auto i = static_cast<std::size_t> (index);
        outputs[i] = lines[i][static_cast<std::size_t> (positions[i])];
    }

    // Normalised Hadamard mix: lossless, so the decay comes only from the
    // per-line feedback gain and the wall damping below.
    auto mixed = outputs;
    for (int width = 1; width < lineCount; width *= 2)
        for (int start = 0; start < lineCount; start += 2 * width)
            for (int index = start; index < start + width; ++index)
            {
                const auto a = mixed[static_cast<std::size_t> (index)];
                const auto b = mixed[static_cast<std::size_t> (index + width)];
                mixed[static_cast<std::size_t> (index)] = a + b;
                mixed[static_cast<std::size_t> (index + width)] = a - b;
            }
    constexpr float hadamardScale = 0.35355339f; // 1 / sqrt (8)

    for (int index = 0; index < lineCount; ++index)
    {
        const auto i = static_cast<std::size_t> (index);
        lowpass[i] += damping * (mixed[i] * hadamardScale - lowpass[i]);
        const auto sign = (index & 1) == 0 ? 1.0f : -1.0f;
        lines[i][static_cast<std::size_t> (positions[i])]
            = feedback[i] * lowpass[i] + sign * roomInput;
        positions[i] = (positions[i] + 1) % static_cast<int> (lines[i].size());
    }

    const auto left = outputs[0] - outputs[2] + outputs[4] - outputs[6];
    const auto right = outputs[1] - outputs[3] + outputs[5] - outputs[7];
    return { 0.5f * left, 0.5f * right };
}

void FeltPianoEngine::PianoKey::clearAudioState() noexcept
{
    for (auto& mode : modes)
        mode.clear();
    for (auto& string : strings)
        string.clear();
    for (auto& contact : hammerContacts)
        contact.clear();
    for (auto& transient : transients)
        transient.clear();
    for (auto& mode : longitudinalModes)
        mode.clear();
    synthetic.clear();

    active = false;
    heldCount = 0;
    keyDown = false;
    heldBySustain = false;
    smoothedEnergy = 0.0f;
    previousTension = 0.0f;
    tensionHighPass = 0.0f;
    directRadiationState1 = 0.0f;
    directRadiationState2 = 0.0f;
    bodyRadiationState1 = 0.0f;
    bodyRadiationState2 = 0.0f;
    directH2Dip.clear();
    bodyH2Dip.clear();
    waveguideHammerPosition = 0.0f;
    quietSamples = 0;
}

float FeltPianoEngine::SoundboardMode::process (float input) noexcept
{
    const auto output = coefficient1 * state1 + coefficient2 * state2 + inputGain * input;
    state2 = state1;
    state1 = std::abs (output) < 1.0e-20f ? 0.0f : output;
    return output;
}

float FeltPianoEngine::SoundboardMode::processFeedback (float input) noexcept
{
    const auto output = coefficient1 * feedbackState1 + coefficient2 * feedbackState2
                        + inputGain * input;
    feedbackState2 = feedbackState1;
    feedbackState1 = std::abs (output) < 1.0e-20f ? 0.0f : output;
    return output;
}

void FeltPianoEngine::SoundboardMode::clear() noexcept
{
    state1 = 0.0f;
    state2 = 0.0f;
    feedbackState1 = 0.0f;
    feedbackState2 = 0.0f;
}

float FeltPianoEngine::SympatheticMode::process (float input,
                                                 bool damperOpen,
                                                 float coefficientSmoothing) noexcept
{
    const auto targetRadius = damperOpen ? naturalRadius : dampedRadius;
    currentRadius += coefficientSmoothing * (targetRadius - currentRadius);
    const auto coefficient1 = 2.0f * currentRadius * cosine;
    const auto coefficient2 = -(currentRadius * currentRadius);
    const auto excitation = damperOpen ? inputCoefficient * input : 0.0f;
    const auto output = coefficient1 * state1 + coefficient2 * state2 + excitation;
    state2 = state1;
    state1 = std::abs (output) < 1.0e-20f ? 0.0f : output;
    return output * outputWeight;
}

void FeltPianoEngine::SympatheticMode::clear() noexcept
{
    state1 = 0.0f;
    state2 = 0.0f;
    currentRadius = dampedRadius;
}

void FeltPianoEngine::prepare (double newSampleRate, std::uint64_t newPatchSeed) noexcept
{
    sampleRate = std::max (8000.0, newSampleRate);
    patchSeed = newPatchSeed == 0 ? defaultPatchSeed : newPatchSeed;
    radiusSmoothing = 1.0f - coefficientForTime (0.010f, sampleRate);
    energySmoothing = 1.0f - coefficientForTime (0.020f, sampleRate);
    panSmoothing = 1.0f - coefficientForTime (0.020f, sampleRate);
    outputSmoothing = 1.0f - coefficientForTime (0.020f, sampleRate);
    dcCoefficient = std::exp (-twoPi * 10.0f / static_cast<float> (sampleRate));
    tensionDcCoefficient = std::exp (-twoPi * 32.0f
                                     / static_cast<float> (sampleRate));
    {
        // Second-order high-pass (RBJ) for soundboard radiation efficiency.
        const auto omega = twoPi * radiationHighPassHz / static_cast<float> (sampleRate);
        const auto alpha = std::sin (omega) / (2.0f * radiationHighPassQ);
        const auto cosine = std::cos (omega);
        const auto a0 = 1.0f + alpha;
        Biquad highPass;
        highPass.b0 = 0.5f * (1.0f + cosine) / a0;
        highPass.b1 = -(1.0f + cosine) / a0;
        highPass.b2 = highPass.b0;
        highPass.a1 = -2.0f * cosine / a0;
        highPass.a2 = (1.0f - alpha) / a0;
        radiationHighPassLeft = highPass;
        radiationHighPassRight = highPass;
    }

    for (int index = 0; index < numberOfKeys; ++index)
    {
        auto& key = keys[static_cast<std::size_t> (index)];
        initialiseKeyPersonality (key, minimumMidiNote + index);
        configureKeyModes (key);
        configureKeyWaveguides (key);
        configureLongitudinalModes (key);
        key.organicStale = false;
    }

    configureSoundboard();
    configureSympatheticStrings();
    room.prepare (sampleRate);
    updateStereoPans();
    updateMechanicalGains();
    for (auto& key : keys)
    {
        key.panLeft = key.targetPanLeft;
        key.panRight = key.targetPanRight;
    }
    prepared = true;
    reset();
}

void FeltPianoEngine::reset() noexcept
{
    sustainPedalDown = false;
    ageCounter = 0;
    dcInputLeft = 0.0f;
    dcInputRight = 0.0f;
    dcOutputLeft = 0.0f;
    dcOutputRight = 0.0f;
    radiationHighPassLeft.clear();
    radiationHighPassRight.clear();
    outputGain = decibelsToGain (parameters.outputDb);
    targetOutputGain = outputGain;
    currentStereoWidth = parameters.stereoWidth;
    realismDown = targetRealismDown;
    realismUp = targetRealismUp;
    room.clear();
    roomActive = false;
    soundboardReturnRegions.fill (0.0f);
    soundboardReturnBass = 0.0f;
    soundboardReturnTreble = 0.0f;

    for (auto& key : keys)
    {
        key.clearAudioState();
        key.strikeCounter = 0;
        key.age = 0;
        key.panLeft = key.targetPanLeft;
        key.panRight = key.targetPanRight;
        for (int index = 0; index < key.modeCount; ++index)
        {
            auto& mode = key.modes[static_cast<std::size_t> (index)];
            mode.targetCosine = mode.settledCosine;
            mode.cosine = mode.settledCosine;
            mode.currentRadius = mode.naturalRadius;
            mode.targetRadius = mode.naturalRadius;
            mode.dampingDelaySamples = 0;
        }
        for (int index = 0; index < key.stringCount; ++index)
            key.strings[static_cast<std::size_t> (index)].clear();
    }

    for (auto& mode : soundboard)
        mode.clear();
    for (auto& sympatheticKey : sympatheticStrings)
        for (auto& mode : sympatheticKey.modes)
            mode.clear();
}

void FeltPianoEngine::setParameters (const FeltPianoParameters& newParameters) noexcept
{
    const auto previousWidth = parameters.stereoWidth;
    const auto previousImperfection = parameters.imperfection;
    const auto previousMechanics = parameters.mechanics;
    const auto previousRealismDown = targetRealismDown;
    parameters.felt = clamp01 (newParameters.felt);
    parameters.dynamics = clamp01 (newParameters.dynamics);
    parameters.mechanics = clamp01 (newParameters.mechanics);
    parameters.imperfection = clamp01 (newParameters.imperfection);
    parameters.stereoWidth = clamp01 (newParameters.stereoWidth);
    parameters.outputDb = std::clamp (newParameters.outputDb, -24.0f, 6.0f);
    parameters.realism = clamp01 (newParameters.realism);
    targetOutputGain = decibelsToGain (parameters.outputDb);
    updateRealismTargets();
    // Below the midpoint Realism also lowers the effective imperfection, so it
    // rebuilds the same per-key state an Imperfection change does.
    const auto organicChanged
        = std::abs (parameters.imperfection - previousImperfection) > 1.0e-5f
          || std::abs (targetRealismDown - previousRealismDown) > 1.0e-5f;

    if (std::abs (parameters.stereoWidth - previousWidth) > 1.0e-5f || organicChanged)
        updateStereoPans();

    // Rebuilding a key's string loops is expensive, and a moving knob sends a
    // new value every block. Ringing keys only retune their modes (cheap);
    // every key rebuilds its loops lazily, just before its next fresh strike.
    if (organicChanged)
        for (auto& key : keys)
        {
            if (key.active)
                applyImperfectionToKeyModes (key, false);
            key.organicStale = true;
        }

    if (std::abs (parameters.mechanics - previousMechanics) > 1.0e-5f || organicChanged)
        updateMechanicalGains();
}

void FeltPianoEngine::updateRealismTargets() noexcept
{
    targetRealismDown = std::clamp ((0.5f - parameters.realism) * 2.0f, 0.0f, 1.0f);
    targetRealismUp = std::clamp ((parameters.realism - 0.5f) * 2.0f, 0.0f, 1.0f);
}

float FeltPianoEngine::organicLevel() const noexcept
{
    return organicAmount (parameters.imperfection * (1.0f - targetRealismDown));
}

const FeltPianoParameters& FeltPianoEngine::getParameters() const noexcept
{
    return parameters;
}

void FeltPianoEngine::noteOn (int midiNote, float velocity, float frequency) noexcept
{
    if (! prepared || midiNote < minimumMidiNote || midiNote > maximumMidiNote)
        return;

    if (velocity > 0.0f)
        retuneKey (keys[static_cast<std::size_t> (midiNote - minimumMidiNote)],
                   frequency > 0.0f ? frequency : midiNoteToFrequency (midiNote));

    velocity = clamp01 (velocity);
    if (velocity <= 0.0f)
    {
        noteOff (midiNote);
        return;
    }

    auto& key = keys[static_cast<std::size_t> (midiNote - minimumMidiNote)];
    const auto keyWasRinging = key.active;
    if (! key.active && getActiveKeyCount() >= maximumActiveKeys)
        if (auto* victim = chooseKeyToSteal(); victim != nullptr)
            victim->clearAudioState();

    if (! key.active)
    {
        if (key.organicStale)
        {
            applyImperfectionToKeyModes (key, true);
            applyImperfectionToWaveguides (key, true);
            key.organicStale = false;
        }
        key.clearAudioState();
        // A silent key starts where its pan should be, not where it was.
        key.panLeft = key.targetPanLeft;
        key.panRight = key.targetPanRight;
        for (int index = 0; index < key.modeCount; ++index)
        {
            auto& mode = key.modes[static_cast<std::size_t> (index)];
            mode.currentRadius = mode.naturalRadius;
            mode.targetRadius = mode.naturalRadius;
            mode.cosine = mode.settledCosine;
            mode.targetCosine = mode.settledCosine;
            mode.pitchRelaxScale = 1.0f;
            mode.dampingDelaySamples = 0;
        }
        key.active = true;
    }

    ++key.heldCount;
    key.keyDown = true;
    key.heldBySustain = false;
    key.lastVelocity = velocity;
    key.age = ++ageCounter;
    setNaturalDecay (key);
    if (! keyWasRinging) // a ringing key keeps its object until it falls silent
        applyPreparation (key);
    injectStrike (key, velocity);
    if (targetRealismDown > 0.0f || realismDown > 0.0f)
        startSyntheticVoice (key, velocity);

    const auto texture = std::pow (velocity, 0.55f);
    const auto imperfection = organicLevel();
    const auto variation = hashToSignedFloat (key.keySeed,
                                               static_cast<std::uint64_t> (key.strikeCounter) * 17ULL);
    const auto delayMs = 7.5f - 4.0f * texture + variation * (0.15f + 1.2f * imperfection);
    const auto delay = static_cast<int> (std::max (0.0f, delayMs) * 0.001f
                                         * static_cast<float> (sampleRate));
    launchTransient (key, TransientType::keyBed, texture, variation, delay);
}

bool FeltPianoEngine::tuneIdleKey (int midiNote, float frequency) noexcept
{
    if (! prepared || midiNote < minimumMidiNote || midiNote > maximumMidiNote)
        return false;
    auto& key = keys[static_cast<std::size_t> (midiNote - minimumMidiNote)];
    if (key.active)
        return false;
    return retuneKey (key, frequency > 0.0f ? frequency : midiNoteToFrequency (midiNote));
}

bool FeltPianoEngine::retuneKey (PianoKey& key, float frequency) noexcept
{
    frequency = std::clamp (frequency, 8.0f, 0.45f * static_cast<float> (sampleRate));
    // Below a hundredth of a cent the key keeps its strings.
    if (std::abs (frequency / key.tunedFrequency - 1.0f) < 6.0e-6f)
        return false;

    // A ringing loop can't be re-strung without a splice; the new strike
    // starts from silence, like a stolen key.
    if (key.active)
        key.clearAudioState();
    key.tunedFrequency = frequency;
    configureKeyModes (key);
    applyImperfectionToKeyModes (key, true);
    applyImperfectionToWaveguides (key, true);
    key.organicStale = false;
    configureSympatheticString (key.midiNote - minimumMidiNote, frequency);
    return true;
}

void FeltPianoEngine::noteOff (int midiNote) noexcept
{
    if (! prepared || midiNote < minimumMidiNote || midiNote > maximumMidiNote)
        return;

    auto& key = keys[static_cast<std::size_t> (midiNote - minimumMidiNote)];
    if (! key.active || key.heldCount <= 0)
        return;

    --key.heldCount;
    if (key.heldCount > 0)
        return;

    key.keyDown = false;
    const auto variation = hashToSignedFloat (key.keySeed,
                                               static_cast<std::uint64_t> (key.strikeCounter) * 29ULL);
    launchTransient (key, TransientType::keyRelease,
                     std::pow (key.lastVelocity, 0.55f), variation, 0);

    if (sustainPedalDown)
        key.heldBySustain = true;
    else
        beginDamping (key, true);
}

void FeltPianoEngine::setSustainPedal (bool isDown) noexcept
{
    if (sustainPedalDown == isDown)
        return;

    sustainPedalDown = isDown;
    if (! sustainPedalDown)
    {
        for (auto& key : keys)
            if (key.active && ! key.keyDown && key.heldBySustain)
                beginDamping (key, true);
    }
}

void FeltPianoEngine::allNotesOff (bool immediate) noexcept
{
    for (auto& key : keys)
    {
        key.keyDown = false;
        key.heldCount = 0;
        key.heldBySustain = false;
        if (immediate)
            key.clearAudioState();
        else if (key.active)
            beginDamping (key, false);
    }

    sustainPedalDown = false;
    if (immediate)
    {
        for (auto& mode : soundboard)
            mode.clear();
        for (auto& sympatheticKey : sympatheticStrings)
            for (auto& mode : sympatheticKey.modes)
                mode.clear();
        dcInputLeft = 0.0f;
        dcInputRight = 0.0f;
        dcOutputLeft = 0.0f;
        dcOutputRight = 0.0f;
        radiationHighPassLeft.clear();
        radiationHighPassRight.clear();
        soundboardReturnRegions.fill (0.0f);
        soundboardReturnBass = 0.0f;
        soundboardReturnTreble = 0.0f;
    }
}

StereoSample FeltPianoEngine::processSample() noexcept
{
    if (! prepared)
        return {};

    float directLeft = 0.0f;
    float directRight = 0.0f;
    std::array<float, bridgeRegionCount> bridgeInputs {};
    std::array<float, bridgeRegionCount> feedbackInputs {};
    float legacyBridgeBass = 0.0f;
    float feedbackBridgeBass = 0.0f;
    float feedbackBridgeTreble = 0.0f;
    float legacyBridgeTreble = 0.0f;
    float syntheticLeft = 0.0f;
    float syntheticRight = 0.0f;

    // Realism moves smoothly; at the midpoint both halves are exactly zero
    // and every scale below is exactly 1, so the model is untouched.
    realismDown += panSmoothing * (targetRealismDown - realismDown);
    realismUp += panSmoothing * (targetRealismUp - realismUp);
    // Snap once close: a float one-pole stalls a few 1e-5 short of a
    // non-zero target, and a 1e-4 step in Realism is inaudible.
    if (std::abs (targetRealismDown - realismDown) < 1.0e-4f)
        realismDown = targetRealismDown;
    if (std::abs (targetRealismUp - realismUp) < 1.0e-4f)
        realismUp = targetRealismUp;
    const auto down = realismDown;
    const auto up = realismUp;
    const auto detailScale = (1.0f - down) * (1.0f + 1.5f * up);
    const auto contactScale = (1.0f - down) * (1.0f + 0.8f * up);
    const auto unisonLock = 5.0e-5f * down;
    const auto quietThresholdSamples = static_cast<int> (0.08 * sampleRate);
    for (auto& key : keys)
    {
        if (! key.active)
            continue;

        float contactBody = 0.0f;
        float contactLevel = 0.0f;
        const auto returnWeights = bridgeRegionWeights (key.bridgePosition);
        auto returnedBoardVelocity
            = (1.0f - key.bridgePosition) * soundboardReturnBass
              + key.bridgePosition * soundboardReturnTreble;
        for (int region = 0; region < bridgeRegionCount; ++region)
            returnedBoardVelocity
                += returnWeights[static_cast<std::size_t> (region)]
                   * soundboardReturnRegions[static_cast<std::size_t> (region)];
        // The board's velocity goes back to the strings unfiltered. The
        // radiation low-pass and H2 dip are voicing for what the listener
        // hears; on the return they added a second lag of up to ~110 degrees
        // at the fundamental, so the "bridge" fed energy into some strings
        // instead of absorbing it (held G#2/B2 grew without bound, FakePiano#10).
        std::array<float, maximumPrimaryStrings> stringExcitations {};
        for (auto& contact : key.hammerContacts)
        {
            if (! contact.active)
                continue;

            contactLevel += contact.approximateLevel();
            const auto force = contact.processForce (key.waveguideHammerPosition);
            contactBody += force * contact.bodyGain;
            for (int stringIndex = 0; stringIndex < key.stringCount; ++stringIndex)
                stringExcitations[static_cast<std::size_t> (stringIndex)]
                    += contact.processStringExcitation (stringIndex, force);
        }

        float tonal = 0.0f;
        float bridgeTonal = 0.0f;
        float rawBridgeTonal = 0.0f;
        float transverseTension = 0.0f;
        float incomingMean = 0.0f;
        float incomingWeight = 0.0f;
        for (int stringIndex = 0; stringIndex < key.stringCount; ++stringIndex)
        {
            auto& string = key.strings[static_cast<std::size_t> (stringIndex)];
            const auto incoming = string.readIncoming();
            const auto weight = std::max (0.05f, std::abs (string.stringWeight));
            incomingMean += weight * incoming;
            incomingWeight += weight;
        }
        incomingMean /= std::max (incomingWeight, 1.0e-6f);

        // The bridge mixing matrix preserves the common mode and contracts only
        // the differential modes. Together with unit-magnitude delay/allpass
        // propagation and a sub-unity loss filter, the unison loop is passive.
        // This mixer runs every sample, so even apparently tiny coefficients
        // can erase the differential unison modes within a second.  Preserve
        // those slowly beating modes and let the reciprocal bridge exchange
        // most of the audible energy between strings.
        const auto coupling = 2.0e-6f
                              + 6.0e-6f * organicLevel()
                              + unisonLock;
        float hammerObservation = 0.0f;
        float hammerObservationWeight = 0.0f;
        for (int stringIndex = 0; stringIndex < key.stringCount; ++stringIndex)
        {
            auto& string = key.strings[static_cast<std::size_t> (stringIndex)];
            if (string.dampingDelaySamples > 0
                && --string.dampingDelaySamples == 0)
            {
                string.targetLoopGain = string.dampedLoopGain;
                string.targetLossPole = string.dampedLossPole;
            }
            string.currentLoopGain += radiusSmoothing
                                      * (string.targetLoopGain
                                         - string.currentLoopGain);
            string.currentLossPole += radiusSmoothing
                                      * (string.targetLossPole
                                         - string.currentLossPole);
            auto coupled = string.incoming
                           + coupling * (incomingMean - string.incoming);
            if (string.preparationType != PreparationType::none)
                coupled = string.prepare (coupled);
            string.lossState = (1.0f - string.currentLossPole) * coupled
                               + string.currentLossPole * string.lossState;
            constexpr float bridgeMobility = 0.0005f;
            const auto returnedWave = bridgeMobility * string.bridgeWeight
                                      * returnedBoardVelocity;
            const auto reflected = std::clamp (
                -string.currentLoopGain * string.lossState
                    + stringExcitations[static_cast<std::size_t> (stringIndex)]
                    + returnedWave,
                -2.0f, 2.0f);
            string.writeReflected (reflected);

            const auto bridgeForce = string.incoming - reflected;
            constexpr float waveguideRadiationScale = 300.0f;
            tonal += waveguideRadiationScale * bridgeForce * string.stringWeight;
            bridgeTonal += waveguideRadiationScale * bridgeForce * string.bridgeWeight;
            rawBridgeTonal += waveguideRadiationScale * bridgeForce * string.bridgeWeight;
            const auto observationWeight = std::max (0.05f,
                                                      std::abs (string.stringWeight));
            hammerObservation += observationWeight
                                 * (0.65f * string.incoming - 0.35f * reflected);
            hammerObservationWeight += observationWeight;
            const auto transverseVelocity = string.incoming
                                            - string.previousIncoming;
            transverseTension += 25.0f * transverseVelocity * transverseVelocity;
            string.previousIncoming = string.incoming;
        }
        key.waveguideHammerPosition = std::clamp (
            hammerObservation / std::max (hammerObservationWeight, 1.0e-6f),
            -0.50f, 0.50f);

        // A bridge radiates through a broad, lossy impedance rather than as a
        // spectrally flat pickup.  Blending one- and two-pole paths preserves
        // acoustic upper partials while avoiding the hollow H2 emphasis of a
        // bare delay loop.  Normalisation holds the fundamental level steady.
        key.directRadiationState1 += key.radiationCoefficient
                                     * (tonal - key.directRadiationState1);
        key.directRadiationState2 += key.radiationCoefficient
                                     * (key.directRadiationState1
                                        - key.directRadiationState2);
        tonal = key.radiationNormalisation
                * (0.60f * key.directRadiationState1
                   + 0.40f * key.directRadiationState2);
        key.bodyRadiationState1 += key.radiationCoefficient
                                   * (bridgeTonal - key.bodyRadiationState1);
        key.bodyRadiationState2 += key.radiationCoefficient
                                   * (key.bodyRadiationState1
                                      - key.bodyRadiationState2);
        bridgeTonal = key.radiationNormalisation
                      * (0.60f * key.bodyRadiationState1
                         + 0.40f * key.bodyRadiationState2);
        tonal = key.directH2Dip.process (tonal);
        bridgeTonal = key.bodyH2Dip.process (bridgeTonal);

        const auto tensionHighPass = transverseTension - key.previousTension
                                     + tensionDcCoefficient * key.tensionHighPass;
        key.previousTension = transverseTension;
        key.tensionHighPass = tensionHighPass;
        const auto boundedTension = std::clamp (tensionHighPass, -0.20f, 0.20f);
        float longitudinal = 0.25f * key.longitudinalAmount * boundedTension;
        for (auto& mode : key.longitudinalModes)
            longitudinal += mode.process (boundedTension);
        // Wound-string growl grows in the low register as Realism rises.
        const auto bassWeight = std::clamp (
            static_cast<float> (60 - key.midiNote) / 24.0f, 0.0f, 1.0f);
        longitudinal *= (1.0f - down) * (1.0f + 2.5f * up * bassWeight);

        float mechanical = 0.0f;
        float transientLevel = 0.0f;
        const auto mechanicalGain = key.mechanicalOutputGain * detailScale;
        for (auto& transient : key.transients)
        {
            const auto transientSample = transient.process();
            mechanical += transientSample * mechanicalGain;
            transientLevel += transient.approximateLevel();
        }

        const auto upperStrike = std::clamp (
            static_cast<float> (key.midiNote - 72) / 24.0f, 0.0f, 1.0f);
        const auto mechanicalRegisterGain = 1.0f
                                            + 5.0f * upperStrike * upperStrike;
        const auto keyOutput = key.bridgeForceScale
                               * (tonal
                                  + 8.0f * mechanicalRegisterGain * mechanical);
        key.panLeft += panSmoothing * (key.targetPanLeft - key.panLeft);
        key.panRight += panSmoothing * (key.targetPanRight - key.panRight);
        directLeft += keyOutput * key.panLeft;
        directRight += keyOutput * key.panRight;
        const auto keyScale = key.bridgeForceScale * 0.5f * (key.panLeft + key.panRight);
        const auto otherDrive = 2.50f * mechanicalRegisterGain * mechanical
                                + (0.10f + 0.25f * upperStrike * upperStrike)
                                      * contactScale * contactBody
                                + longitudinal;
        const auto bridgeSignal = keyScale * (0.88f * bridgeTonal + otherDrive);
        // The board's feedback copy takes the unfiltered bridge force: the
        // radiation voicing lags up to ~55 degrees at the fundamental, and in
        // the string/board loop that lag turns the bridge into a source.
        const auto feedbackSignal = keyScale * (0.88f * rawBridgeTonal + otherDrive);
        const auto regionalWeights = bridgeRegionWeights (key.bridgePosition);
        for (int region = 0; region < bridgeRegionCount; ++region)
        {
            const auto weight = regionalWeights[static_cast<std::size_t> (region)];
            bridgeInputs[static_cast<std::size_t> (region)] += bridgeSignal * weight;
            feedbackInputs[static_cast<std::size_t> (region)] += feedbackSignal * weight;
        }
        legacyBridgeBass += bridgeSignal * (1.0f - key.bridgePosition);
        legacyBridgeTreble += bridgeSignal * key.bridgePosition;
        feedbackBridgeBass += feedbackSignal * (1.0f - key.bridgePosition);
        feedbackBridgeTreble += feedbackSignal * key.bridgePosition;

        const auto instantaneousEnergy = tonal * tonal + mechanical * mechanical
                                         + longitudinal * longitudinal
                                         + contactBody * contactBody;
        key.smoothedEnergy += energySmoothing * (instantaneousEnergy - key.smoothedEnergy);

        float syntheticLevel = 0.0f;
        if (key.synthetic.active)
        {
            const auto voice = key.synthetic.process();
            syntheticLeft += voice * key.panLeft;
            syntheticRight += voice * key.panRight;
            syntheticLevel = key.synthetic.level();
        }

        if (! key.keyDown && ! key.heldBySustain
            && key.smoothedEnergy < 1.0e-10f
            && transientLevel + contactLevel + syntheticLevel < 1.0e-5f)
        {
            if (++key.quietSamples >= quietThresholdSamples)
                key.clearAudioState();
        }
        else
        {
            key.quietSamples = 0;
        }
    }

    // Secondary string banks receive the main-string bridge force but never
    // feed their own output back into their input. This one-way coupling is
    // structurally stable while still allowing held keys and a raised damper
    // pedal to build harmonically selective sympathetic energy over time.
    std::array<float, bridgeRegionCount> sympatheticInputs {};
    float sympatheticLegacyBass = 0.0f;
    float sympatheticLegacyTreble = 0.0f;
    for (int keyIndex = 0; keyIndex < numberOfKeys; ++keyIndex)
    {
        auto& sympatheticKey = sympatheticStrings[static_cast<std::size_t> (keyIndex)];
        const auto position = sympatheticKey.bridgePosition;
        const auto damperOpen = sustainPedalDown
                                || keys[static_cast<std::size_t> (keyIndex)].keyDown
                                || minimumMidiNote + keyIndex >= 89;
        const auto regionalWeights = bridgeRegionWeights (position);
        float regionalInput = 0.0f;
        for (int region = 0; region < bridgeRegionCount; ++region)
            regionalInput += bridgeInputs[static_cast<std::size_t> (region)]
                             * regionalWeights[static_cast<std::size_t> (region)];
        float sympatheticOutput = 0.0f;
        for (auto& mode : sympatheticKey.modes)
            sympatheticOutput += mode.process (regionalInput, damperOpen, radiusSmoothing);

        for (int region = 0; region < bridgeRegionCount; ++region)
            sympatheticInputs[static_cast<std::size_t> (region)]
                += sympatheticOutput
                   * regionalWeights[static_cast<std::size_t> (region)];
        sympatheticLegacyBass += sympatheticOutput * (1.0f - position);
        sympatheticLegacyTreble += sympatheticOutput * position;
    }

    const auto sympatheticRadiationGain = 1.15f * (1.0f - down) * (1.0f + 0.8f * up);
    for (int region = 0; region < bridgeRegionCount; ++region)
    {
        const auto sympathetic = sympatheticRadiationGain
                                 * sympatheticInputs[static_cast<std::size_t> (region)];
        bridgeInputs[static_cast<std::size_t> (region)] += sympathetic;
        feedbackInputs[static_cast<std::size_t> (region)] += sympathetic;
    }
    legacyBridgeBass += sympatheticRadiationGain * sympatheticLegacyBass;
    legacyBridgeTreble += sympatheticRadiationGain * sympatheticLegacyTreble;
    feedbackBridgeBass += sympatheticRadiationGain * sympatheticLegacyBass;
    feedbackBridgeTreble += sympatheticRadiationGain * sympatheticLegacyTreble;

    float bodyLeft = 0.0f;
    float bodyRight = 0.0f;
    std::array<float, bridgeRegionCount> nextSoundboardReturnRegions {};
    float nextSoundboardReturnBass = 0.0f;
    float nextSoundboardReturnTreble = 0.0f;
    for (auto& mode : soundboard)
    {
        float regionalModeInput = 0.0f;
        for (int region = 0; region < bridgeRegionCount; ++region)
            regionalModeInput
                += mode.regionCoupling[static_cast<std::size_t> (region)]
                   * bridgeInputs[static_cast<std::size_t> (region)];
        const auto legacyModeInput = mode.legacyBassCoupling * legacyBridgeBass
                                     + mode.legacyTrebleCoupling
                                           * legacyBridgeTreble;
        const auto modeInput = 0.88f * legacyModeInput + 0.12f * regionalModeInput;
        const auto previousDisplacement = mode.state1;
        const auto displacement = mode.process (modeInput);
        const auto modalVelocity = (displacement - previousDisplacement)
                                   * mode.velocityNormalisation;
        bodyLeft += modalVelocity * mode.leftGain;
        bodyRight += modalVelocity * mode.rightGain;

        // What the strings feel is a second copy of the same mode driven by
        // the unfiltered bridge force and returned unfiltered: the drive and
        // return then share one coupling and no extra phase, so the bridge
        // can only take energy from the strings (FakePiano#10).
        if (mode.feedbackParticipation <= 0.0f)
            continue;
        float regionalFeedbackInput = 0.0f;
        for (int region = 0; region < bridgeRegionCount; ++region)
            regionalFeedbackInput
                += mode.regionCoupling[static_cast<std::size_t> (region)]
                   * feedbackInputs[static_cast<std::size_t> (region)];
        const auto feedbackInput
            = 0.88f * (mode.legacyBassCoupling * feedbackBridgeBass
                       + mode.legacyTrebleCoupling * feedbackBridgeTreble)
              + 0.12f * regionalFeedbackInput;
        const auto previousFeedbackDisplacement = mode.feedbackState1;
        const auto feedbackDisplacement = mode.processFeedback (feedbackInput);
        const auto feedbackVelocity = (feedbackDisplacement - previousFeedbackDisplacement)
                                      * mode.velocityNormalisation
                                      * mode.feedbackParticipation;
        nextSoundboardReturnBass
            += 0.88f * mode.legacyBassCoupling * feedbackVelocity;
        nextSoundboardReturnTreble
            += 0.88f * mode.legacyTrebleCoupling * feedbackVelocity;
        for (int region = 0; region < bridgeRegionCount; ++region)
            nextSoundboardReturnRegions[static_cast<std::size_t> (region)]
                += 0.12f
                   * mode.regionCoupling[static_cast<std::size_t> (region)]
                   * feedbackVelocity;
    }
    soundboardReturnRegions = nextSoundboardReturnRegions;
    soundboardReturnBass = nextSoundboardReturnBass;
    soundboardReturnTreble = nextSoundboardReturnTreble;

    currentStereoWidth += panSmoothing * (parameters.stereoWidth - currentStereoWidth);
    const auto bodyMid = 0.5f * (bodyLeft + bodyRight);
    const auto bodySide = 0.5f * (bodyLeft - bodyRight)
                          * (0.23f * currentStereoWidth);
    bodyLeft = bodyMid + bodySide;
    bodyRight = bodyMid - bodySide;

    constexpr float instrumentRadiationGain = 38.0f;
    const auto directMid = 0.5f * (directLeft + directRight);
    const auto directSide = 0.5f * (directLeft - directRight);
    // A fuller body above the midpoint: more soundboard against the direct
    // string sound, slightly trimmed so the level stays close.
    const auto bodyGain = 2.50f * (1.0f + 0.55f * up);
    const auto directGain = 1.0f - 0.15f * up;
    const auto radiatedMid = 0.060f * directGain * directMid + bodyGain * bodyMid;
    const auto radiatedSide = 0.10f * directGain * directSide + bodyGain * bodySide;
    auto left = radiationHighPassLeft.process (
        (radiatedMid + radiatedSide) * instrumentRadiationGain);
    auto right = radiationHighPassRight.process (
        (radiatedMid - radiatedSide) * instrumentRadiationGain);

    auto filteredLeft = left - dcInputLeft + dcCoefficient * dcOutputLeft;
    auto filteredRight = right - dcInputRight + dcCoefficient * dcOutputRight;
    dcInputLeft = left;
    dcInputRight = right;
    dcOutputLeft = filteredLeft;
    dcOutputRight = filteredRight;

    // Below the midpoint the modelled piano hands over to the synthetic voice.
    // At the midpoint this is a multiply by exactly 1 and nothing is added.
    const auto synthetic = down * down;
    if (synthetic > 0.0f)
    {
        // The synthetic voice starts in phase with the modelled string's
        // fundamental (hence the negative gain), so a plain linear blend
        // holds the level steady through the handover.
        constexpr float syntheticOutputGain = -0.28f;
        const auto modelled = 1.0f - synthetic;
        const auto ideal = synthetic * syntheticOutputGain;
        filteredLeft = filteredLeft * modelled + ideal * syntheticLeft;
        filteredRight = filteredRight * modelled + ideal * syntheticRight;
    }

    // Above the midpoint a small synthesized room fades in.
    if (up > 0.0f)
    {
        roomActive = true;
        constexpr float roomSend = 0.5f;
        const auto wet = room.process (roomSend * (filteredLeft + filteredRight));
        const auto roomLevel = 0.45f * up;
        const auto dry = 1.0f - 0.45f * up;
        filteredLeft = dry * filteredLeft + roomLevel * wet.left;
        filteredRight = dry * filteredRight + roomLevel * wet.right;
    }
    else if (roomActive)
    {
        room.clear();
        roomActive = false;
    }

    outputGain += outputSmoothing * (targetOutputGain - outputGain);
    left = safetyLimit (filteredLeft * outputGain);
    right = safetyLimit (filteredRight * outputGain);

    if (! std::isfinite (left) || ! std::isfinite (right))
    {
        reset();
        return {};
    }

    return { left, right };
}

int FeltPianoEngine::getActiveKeyCount() const noexcept
{
    return static_cast<int> (std::count_if (keys.begin(), keys.end(), [] (const auto& key)
    {
        return key.active;
    }));
}

bool FeltPianoEngine::isPrepared() const noexcept
{
    return prepared;
}

void FeltPianoEngine::initialiseKeyPersonality (PianoKey& key, int midiNote) noexcept
{
    key.midiNote = midiNote;
    key.tunedFrequency = midiNoteToFrequency (midiNote);
    key.keySeed = hashValues (patchSeed, static_cast<std::uint64_t> (midiNote));
    key.pitchPersonality = hashToSignedFloat (key.keySeed, 1);
    key.decayPersonality = hashToSignedFloat (key.keySeed, 2);
    key.inharmonicityPersonality = hashToSignedFloat (key.keySeed, 3);
    key.hammerPersonality = hashToSignedFloat (key.keySeed, 4);
    key.panPersonality = hashToSignedFloat (key.keySeed, 5);
    key.mechanicsPersonality = hashToSignedFloat (key.keySeed, 6) * 2.7f;
    key.bridgePosition = static_cast<float> (midiNote - minimumMidiNote)
                         / static_cast<float> (maximumMidiNote - minimumMidiNote);
    key.bridgeForceScale = std::pow (
        midiNoteToFrequency (midiNote) / midiNoteToFrequency (minimumMidiNote),
        -0.70f);

    for (std::size_t index = 0; index < key.spectralAnchors.size(); ++index)
        key.spectralAnchors[index] = hashToSignedFloat (key.keySeed, 20 + index);
}

void FeltPianoEngine::configureKeyModes (PianoKey& key) noexcept
{
    const auto rangePosition = static_cast<float> (key.midiNote - minimumMidiNote)
                               / static_cast<float> (maximumMidiNote - minimumMidiNote);
    const auto pitchRelaxSeconds = 0.09f
                                   + 0.22f * std::pow (1.0f - rangePosition, 1.4f);
    key.pitchRelaxSmoothing = 1.0f
                              - coefficientForTime (pitchRelaxSeconds, sampleRate);
    // Stiff-string inharmonicity B measured on a Steinhoff upright and the
    // Iowa Steinway B (FakePiano#10): about 1.4e-4 through the wound bass, then
    // rising ~7.5 % per semitone from C3 (5e-4 near F4, 1.3e-3 near F5).
    const auto baseInharmonicity = bassInharmonicity
                                   * std::exp (inharmonicityRisePerSemitone
                                               * std::max (0.0f, static_cast<float> (key.midiNote - 48)));
    const auto nominalFundamental = key.tunedFrequency;
    const auto subtleFundamental = nominalFundamental
                                   * std::pow (2.0f,
                                               key.pitchPersonality * 0.15f / 1200.0f);
    const auto extremeFundamental = nominalFundamental
                                    * std::pow (2.0f,
                                                key.pitchPersonality * 7.15f / 1200.0f);
    const auto subtleInharmonicity = baseInharmonicity;
    const auto extremeInharmonicity = baseInharmonicity
                                      * std::exp (key.inharmonicityPersonality * 0.35f);
    const auto subtleDecayScale = 1.0f;
    const auto extremeDecayScale = std::exp (key.decayPersonality * 0.35f);
    const auto maximumFrequency = 0.45f * static_cast<float> (sampleRate);
    int modeIndex = 0;

    for (int partial = 1; partial <= maximumPrimaryModes && modeIndex < maximumModes; ++partial)
    {
        const auto partialFloat = static_cast<float> (partial);
        const auto subtleNominalFrequency = subtleFundamental * partialFloat
                                            * std::sqrt (1.0f + subtleInharmonicity
                                                                 * partialFloat * partialFloat);
        const auto extremeNominalFrequency = extremeFundamental * partialFloat
                                             * std::sqrt (1.0f + extremeInharmonicity
                                                                  * partialFloat * partialFloat);
        if (std::max (subtleNominalFrequency, extremeNominalFrequency) >= maximumFrequency)
            break;

        const auto stringCount = partial <= 10 ? (key.midiNote < 43 ? 2 : 3) : 1;
        // Real unisons retain slightly different speaking lengths, so their
        // partial families separate together instead of receiving unrelated
        // fixed-Hz offsets.  The beat rate grows gently up the scale while
        // remaining slow enough in the bichord bass to read as one pitch.
        const auto registerSplitScale = std::clamp (
            std::pow (nominalFundamental / 261.6256f, 0.35f), 0.45f, 2.30f);
        const auto splitBase = 0.65f * registerSplitScale * partialFloat;
        const auto subtleSplit = std::min (8.0f, splitBase * 0.72f);
        const auto extremeSplit = std::min (18.0f, splitBase * 2.8f);

        for (int stringIndex = 0;
             stringIndex < stringCount && modeIndex < maximumModes;
             ++stringIndex)
        {
            float offsetScale = 0.0f;
            float stringWeight = 1.0f;
            float subtleStringDecayScale = 1.0f;
            float extremeStringDecayScale = 1.0f;
            float dampedStringScale = 1.0f;
            float bridgeProjection = 1.0f;
            if (stringCount == 2)
            {
                // The two resonators are the diagonalised prompt and aftersound
                // modes of the coupled string pair, rather than two identical
                // oscillators with a fixed detune.
                offsetScale = stringIndex == 0 ? 0.0f : 1.0f;
                stringWeight = stringIndex == 0 ? 1.0f : 0.36f;
                subtleStringDecayScale = stringIndex == 0 ? 0.98f : 1.03f;
                extremeStringDecayScale = stringIndex == 0 ? 0.96f : 1.06f;
                dampedStringScale = stringIndex == 0 ? 0.84f : 1.22f;
                bridgeProjection = stringIndex == 0 ? 1.0f : 0.62f;
            }
            else if (stringCount == 3)
            {
                constexpr std::array<float, 3> offsets { -1.0f, 0.0f, 0.82f };
                constexpr std::array<float, 3> weights { 0.30f, 1.0f, 0.18f };
                constexpr std::array<float, 3> subtleDecayScales { 1.03f, 0.98f, 1.0f };
                constexpr std::array<float, 3> extremeDecayScales { 1.06f, 0.96f, 1.02f };
                constexpr std::array<float, 3> dampedScales { 0.78f, 1.0f, 1.28f };
                constexpr std::array<float, 3> bridgeProjections { 0.65f, 1.0f, -0.38f };
                offsetScale = offsets[static_cast<std::size_t> (stringIndex)];
                stringWeight = weights[static_cast<std::size_t> (stringIndex)];
                subtleStringDecayScale
                    = subtleDecayScales[static_cast<std::size_t> (stringIndex)];
                extremeStringDecayScale
                    = extremeDecayScales[static_cast<std::size_t> (stringIndex)];
                dampedStringScale = dampedScales[static_cast<std::size_t> (stringIndex)];
                bridgeProjection
                    = bridgeProjections[static_cast<std::size_t> (stringIndex)];
            }

            // One weak member of each unison barely moves the bridge and rings
            // on: the slow second stage of the piano's double decay.
            const auto aftersoundString = key.midiNote < 43 ? 1 : 0;
            const auto aftersoundScale = stringCount > 1 && stringIndex == aftersoundString
                                             ? aftersoundT60ScaleBass + (aftersoundT60ScaleTop - aftersoundT60ScaleBass) * rangePosition
                                             : promptT60Scale;
            const auto isWoodAftersound = stringCount == 3 && stringIndex == 0
                                          && (partial == 2 || partial == 3);
            if (isWoodAftersound)
            {
                // A nearly coincident weak companion supplies double decay without
                // the deep periodic notches of another exposed detuned sine.
                offsetScale = partial == 2 ? -0.12f : 0.0f;
                stringWeight = partial == 2 ? 0.045f : 0.16f;
            }

            auto& mode = key.modes[static_cast<std::size_t> (modeIndex++)];
            mode.subtleFrequency = subtleNominalFrequency + offsetScale * subtleSplit;
            mode.extremeFrequency = extremeNominalFrequency + offsetScale * extremeSplit;
            const auto subtleOmega = twoPi * mode.subtleFrequency
                                     / static_cast<float> (sampleRate);
            const auto extremeOmega = twoPi * mode.extremeFrequency
                                      / static_cast<float> (sampleRate);
            mode.subtleCosine = std::cos (subtleOmega);
            mode.extremeCosine = std::cos (extremeOmega);
            mode.subtleSine = std::sin (subtleOmega);
            mode.extremeSine = std::sin (extremeOmega);

            const auto decayIrregularity = hashToSignedFloat (
                key.keySeed,
                500ULL + static_cast<std::uint64_t> (partial * 5 + stringIndex));
            const auto subtleModalDecay = std::exp (0.055f * decayIrregularity);
            const auto extremeModalDecay = std::exp (0.18f * decayIrregularity);
            auto subtleNaturalT60 = naturalT60ForFrequency (mode.subtleFrequency)
                                     * subtleDecayScale * subtleStringDecayScale
                                     * subtleModalDecay
                                     * aftersoundScale;
            auto extremeNaturalT60 = naturalT60ForFrequency (mode.extremeFrequency)
                                      * extremeDecayScale * extremeStringDecayScale
                                      * extremeModalDecay
                                      * aftersoundScale;
            if (isWoodAftersound)
            {
                const auto registerTail = std::clamp (
                    4.6f * std::pow (261.6256f / nominalFundamental, 0.28f),
                    2.6f, 6.2f);
                const auto tailFloor = partial == 2
                                           ? std::min (6.5f, 1.12f * registerTail)
                                           : 0.95f * registerTail;
                subtleNaturalT60 = std::max (subtleNaturalT60, tailFloor);
                extremeNaturalT60 = std::max (extremeNaturalT60, tailFloor);
            }
            const auto damperIrregularity = hashToSignedFloat (
                key.keySeed,
                650ULL + static_cast<std::uint64_t> (partial * 5 + stringIndex));
            const auto subtleDampedT60 = std::clamp (
                (0.045f + 0.22f
                              / (1.0f + std::pow (mode.subtleFrequency / 240.0f,
                                                  0.9f)))
                    * dampedStringScale * std::exp (0.04f * damperIrregularity),
                0.035f, 0.36f);
            const auto extremeDampedT60 = std::clamp (
                (0.045f + 0.22f
                              / (1.0f + std::pow (mode.extremeFrequency / 240.0f,
                                                  0.9f)))
                    * dampedStringScale * std::exp (0.12f * damperIrregularity),
                0.035f, 0.36f);
            mode.subtleNaturalRadius = radiusForT60 (subtleNaturalT60, sampleRate);
            mode.extremeNaturalRadius = radiusForT60 (extremeNaturalT60, sampleRate);
            mode.subtleDampedRadius = radiusForT60 (subtleDampedT60, sampleRate);
            mode.extremeDampedRadius = radiusForT60 (extremeDampedT60, sampleRate);
            mode.stringWeight = stringWeight;
            auto bridgePolarity = partial % 2 == 0 ? -1.0f : 1.0f;
            const auto bridgeImpedance = 1.0f
                                         / std::sqrt (
                                               1.0f
                                               + std::pow (mode.subtleFrequency / 6500.0f,
                                                           2.0f));
            mode.bridgeWeight = bridgePolarity * std::pow (partialFloat, 0.68f)
                                * bridgeImpedance * bridgeProjection;
            const auto couplingVariation = hashToSignedFloat (
                key.keySeed,
                780ULL + static_cast<std::uint64_t> (partial * 5 + stringIndex));
            mode.unisonCouplingRate = stringCount > 1
                                          ? 2.5e-5f
                                                * std::exp (0.30f * couplingVariation)
                                          : 0.0f;
            mode.partial = partial;
            mode.stringIndex = stringIndex;
            mode.stringCount = stringCount;
            mode.contactDelaySamples = static_cast<int> (std::lround (
                0.000025 * static_cast<double> (stringIndex) * sampleRate));
            mode.damperOrder = stringCount > 1
                                   ? (stringIndex + static_cast<int> (key.keySeed
                                                                      % static_cast<std::uint64_t> (
                                                                          stringCount)))
                                         % stringCount
                                   : 0;
            mode.clear();
        }
    }

    key.modeCount = modeIndex;
    for (int index = modeIndex; index < maximumModes; ++index)
        key.modes[static_cast<std::size_t> (index)].clear();

    applyImperfectionToKeyModes (key, true);
}

void FeltPianoEngine::configureKeyWaveguides (PianoKey& key) noexcept
{
    if (key.modeCount <= 0)
    {
        key.stringCount = 0;
        return;
    }

    key.stringCount = std::clamp (key.modes.front().stringCount,
                                  1, maximumPrimaryStrings);
    const auto sampleRateFloat = static_cast<float> (sampleRate);
    const auto findMode = [&key] (int partial, int stringIndex) noexcept -> const Mode*
    {
        for (int index = 0; index < key.modeCount; ++index)
        {
            const auto& mode = key.modes[static_cast<std::size_t> (index)];
            if (mode.partial == partial && mode.stringIndex == stringIndex)
                return &mode;
        }
        return nullptr;
    };

    BassDispersionDesign keyBassDesign;
    const BassDispersionDesign noBassDesign;
    auto keyBassDesignDone = false;
    for (int stringIndex = 0; stringIndex < key.stringCount; ++stringIndex)
    {
        const auto* fundamental = findMode (1, stringIndex);
        if (fundamental == nullptr)
            continue;

        auto& string = key.strings[static_cast<std::size_t> (stringIndex)];
        string.subtleFrequency = fundamental->subtleFrequency;
        string.extremeFrequency = fundamental->extremeFrequency;
        string.frequency = fundamental->frequency;
        string.stringWeight = fundamental->stringWeight;
        string.bridgeWeight = fundamental->bridgeWeight;
        string.damperOrder = fundamental->damperOrder;

        std::array<const Mode*, 16> targetModes {};
        int targetModeCount = 0;
        for (int partial = 1; partial <= static_cast<int> (targetModes.size()); ++partial)
        {
            if (const auto* mode = findMode (partial, stringIndex); mode != nullptr)
                targetModes[static_cast<std::size_t> (targetModeCount++)] = mode;
        }

        const auto* upperMode = targetModes[static_cast<std::size_t> (
            std::max (0, targetModeCount - 1))];
        const auto deriveLoss = [&] (bool damped) noexcept
        {
            const auto radius1 = damped ? fundamental->dampedRadius
                                        : fundamental->naturalRadius;
            const auto radiusUpper = damped ? upperMode->dampedRadius
                                            : upperMode->naturalRadius;
            const auto roundTripSamples = sampleRateFloat
                                          / std::max (20.0f, string.frequency);
            const auto target1 = std::clamp (
                std::pow (radius1, roundTripSamples), 1.0e-5f, 0.99998f);
            // The natural loss is fitted at the fundamental and near 3.5 kHz
            // (the measured T60 curve, scaled like the fundamental), so the
            // one-pole filter follows partial decay across the whole audible
            // spectrum rather than only up to the eighth partial.
            const auto upperFrequency = damped
                                            ? upperMode->frequency
                                            : std::clamp (6.0f * string.frequency,
                                                          lossFitUpperHz,
                                                          0.40f * sampleRateFloat);
            const auto fundamentalT60 = naturalT60ForFrequency (fundamental->frequency);
            const auto upperT60 = std::max (
                0.02f,
                naturalT60ForFrequency (upperFrequency)
                    * (std::log (std::max (radius1, 1.0e-6f)) < 0.0f
                           ? std::log (radiusForT60 (fundamentalT60, sampleRate))
                                 / std::log (std::max (radius1, 1.0e-6f))
                           : 1.0f));
            const auto upperRadius = damped ? radiusUpper
                                            : radiusForT60 (upperT60, sampleRate);
            const auto targetUpper = std::clamp (
                std::pow (upperRadius, roundTripSamples), 1.0e-5f, 0.99998f);
            const auto omega1 = twoPi * string.frequency / sampleRateFloat;
            const auto omegaUpper = twoPi * upperFrequency / sampleRateFloat;
            auto bestGain = target1;
            auto bestPole = 0.0f;
            auto bestError = std::numeric_limits<float>::max();
            for (int step = 0; step <= 98; ++step)
            {
                const auto pole = 0.01f * static_cast<float> (step);
                const auto magnitude1 = onePoleMagnitude (pole, omega1);
                const auto gain = std::clamp (target1 / std::max (magnitude1, 1.0e-6f),
                                              1.0e-5f, 0.99998f);
                const auto fitted1 = gain * magnitude1;
                const auto fittedUpper = gain * onePoleMagnitude (pole, omegaUpper);
                const auto error1 = std::log (std::max (fitted1, 1.0e-8f) / target1);
                const auto errorUpper = std::log (
                    std::max (fittedUpper, 1.0e-8f) / targetUpper);
                const auto error = 4.0f * error1 * error1
                                   + errorUpper * errorUpper;
                if (error < bestError)
                {
                    bestError = error;
                    bestGain = gain;
                    bestPole = pole;
                }
            }
            return std::array<float, 2> { bestGain, bestPole };
        };

        const auto naturalLoss = deriveLoss (false);
        const auto dampedLoss = deriveLoss (true);
        string.naturalLoopGain = naturalLoss[0];
        string.naturalLossPole = naturalLoss[1];
        string.dampedLoopGain = dampedLoss[0];
        string.dampedLossPole = dampedLoss[1];

        const auto period = sampleRateFloat / std::max (20.0f, string.frequency);
        const auto maximumIntegerDelay = std::clamp (
            static_cast<int> (std::floor (period)),
            2, maximumWaveguideDelaySamples - 1);
        // Below bassDispersionMaximumHz the loop gets fitted second-order
        // dispersion sections (see designBassDispersion), aimed at the B its
        // own modes carry, so the 20th-35th partials keep their stretch.
        static_assert (bassDispersionBiquadCount == bassDispersionSections);
        // One design serves all strings of the key: their unison detuning is
        // a few cents, and each string's own delay and tuning close its f0.
        if (! keyBassDesignDone && targetModeCount >= 3
            && string.frequency < bassDispersionMaximumHz)
        {
            keyBassDesignDone = true;
            // B from the highest partial that shares the fundamental's
            // unison split: partials played by fewer strings sit at the
            // un-split frequency and would bias it.
            const auto* splitMode = targetModes[1];
            for (int targetIndex = 1; targetIndex < targetModeCount; ++targetIndex)
            {
                const auto* mode = targetModes[static_cast<std::size_t> (targetIndex)];
                if (mode->stringCount == fundamental->stringCount)
                    splitMode = mode;
            }
            const auto upperPartial = static_cast<double> (splitMode->partial);
            const auto ratio = static_cast<double> (splitMode->frequency)
                               / (upperPartial * static_cast<double> (fundamental->frequency));
            const auto ratioSquared = ratio * ratio;
            const auto inharmonicity = std::clamp (
                (ratioSquared - 1.0) / std::max (1.0, upperPartial * upperPartial - ratioSquared),
                2.0e-5, 1.0e-3);
            keyBassDesign = designBassDispersion (static_cast<double> (fundamental->frequency),
                                                  inharmonicity, sampleRate);
        }
        const auto& bassDesign = string.frequency < bassDispersionMaximumHz
                                     ? keyBassDesign
                                     : noBassDesign;
        const auto bassDispersionPhase = [&bassDesign] (float omega) noexcept
        {
            if (! bassDesign.valid)
                return 0.0f;
            auto phase = 0.0;
            for (int section = 0; section < bassDispersionSections; ++section)
                phase += biquadAllpassPhase (bassDesign.theta[static_cast<std::size_t> (section)],
                                             bassDesign.radius[static_cast<std::size_t> (section)],
                                             static_cast<double> (omega));
            return static_cast<float> (phase);
        };
        std::array<float, 16> bassTargetPhase {};
        for (int targetIndex = 0; targetIndex < targetModeCount; ++targetIndex)
            bassTargetPhase[static_cast<std::size_t> (targetIndex)] = bassDispersionPhase (
                twoPi * targetModes[static_cast<std::size_t> (targetIndex)]->frequency
                / sampleRateFloat);
        const auto bassFundamentalPhase = bassDispersionPhase (
            twoPi * fundamental->frequency / sampleRateFloat);

        // Tenor and mid loops need several first-order allpass sections to
        // reach the measured stretch of their partials. Where the bass design
        // does not apply (very low sample rates) a low loop keeps two.
        const auto sectionCount = targetModeCount < 3 || bassDesign.valid ? 0
                                  : period >= 300.0f  ? 2
                                  : period >= 40.0f   ? waveguideDispersionSectionCount
                                  : period >= 20.0f   ? 4
                                  : period >= 10.0f   ? 2
                                  : period >= 6.0f    ? 1
                                                      : 0;
        auto bestDelay = maximumIntegerDelay;
        auto bestTuning = 0.0f;
        auto bestDispersion = 0.0f;
        auto bestScore = std::numeric_limits<float>::max();
        // The bass sections delay the fundamental by a sizeable share of the
        // period, which the integer delay gives back.
        const auto bassFundamentalDelay = static_cast<int> (std::ceil (
            -bassFundamentalPhase * sampleRateFloat
            / (twoPi * std::max (20.0f, fundamental->frequency))));
        const auto minimumIntegerDelay = std::max (2, maximumIntegerDelay - 48 - bassFundamentalDelay);
        // A coarse pass over the dispersion coefficient, then a fine pass
        // around the best one: many identical sections magnify small steps.
        const auto coarseSteps = sectionCount == 0 ? 1 : 19;
        const auto fineSteps = sectionCount == 0 ? 0 : 11;
        auto coarseBest = 0.0f;
        for (int dispersionStep = 0; dispersionStep < coarseSteps + fineSteps; ++dispersionStep)
        {
            if (dispersionStep == coarseSteps)
                coarseBest = bestDispersion;
            const auto dispersionCoefficient
                = sectionCount == 0 ? 0.0f
                  : dispersionStep < coarseSteps
                      ? -0.90f + 0.05f * static_cast<float> (dispersionStep)
                      : std::clamp (coarseBest - 0.05f
                                        + 0.01f * static_cast<float> (dispersionStep - coarseSteps),
                                    -0.95f, 0.95f);
            // Only the few integer delays that leave the tuning allpass a
            // fractional share near its useful range can close the loop at
            // f0, so the search starts from the phase budget instead of
            // scanning every candidate (this runs on note-on after the
            // Imperfection knob moves).
            const auto budgetOmega = twoPi * fundamental->frequency / sampleRateFloat;
            const auto budget = (twoPi
                                 + static_cast<float> (sectionCount)
                                       * allpassPhase (dispersionCoefficient, budgetOmega)
                                 + bassFundamentalPhase
                                 + onePolePhase (string.naturalLossPole, budgetOmega))
                                / budgetOmega;
            const auto firstDelay = std::clamp (static_cast<int> (std::floor (budget)) - 4,
                                                minimumIntegerDelay, maximumIntegerDelay);
            const auto lastDelay = std::clamp (static_cast<int> (std::floor (budget)),
                                               minimumIntegerDelay, maximumIntegerDelay);
            for (int delay = firstDelay; delay <= lastDelay; ++delay)
            {
                const auto fundamentalOmega = twoPi * fundamental->frequency
                                              / sampleRateFloat;
                auto tuningLower = -0.95f;
                auto tuningUpper = 0.95f;
                for (int iteration = 0; iteration < 18; ++iteration)
                {
                    const auto tuningMiddle = 0.5f * (tuningLower + tuningUpper);
                    const auto fundamentalPhase
                        = -static_cast<float> (delay) * fundamentalOmega
                          + allpassPhase (tuningMiddle, fundamentalOmega)
                          + static_cast<float> (sectionCount)
                                * allpassPhase (dispersionCoefficient,
                                                fundamentalOmega)
                          + bassFundamentalPhase
                          + onePolePhase (string.naturalLossPole,
                                          fundamentalOmega);
                    if (fundamentalPhase + twoPi < 0.0f)
                        tuningLower = tuningMiddle;
                    else
                        tuningUpper = tuningMiddle;
                }
                const auto tuningCoefficient = 0.5f * (tuningLower + tuningUpper);
                auto score = 0.0f;
                for (int targetIndex = 0; targetIndex < targetModeCount; ++targetIndex)
                {
                    const auto& mode = *targetModes[static_cast<std::size_t> (
                        targetIndex)];
                    const auto omega = twoPi * mode.frequency / sampleRateFloat;
                    const auto phase = -static_cast<float> (delay) * omega
                                       + allpassPhase (tuningCoefficient, omega)
                                       + static_cast<float> (sectionCount)
                                             * allpassPhase (dispersionCoefficient, omega)
                                       + bassTargetPhase[static_cast<std::size_t> (targetIndex)]
                                       + onePolePhase (string.naturalLossPole, omega);
                    const auto phaseError = phase
                                            + twoPi
                                                  * static_cast<float> (mode.partial);
                    const auto normalised = phaseError
                                            / (twoPi
                                               * static_cast<float> (mode.partial));
                    const auto weight = mode.partial == 1 ? 40.0f : 1.0f;
                    score += weight * normalised * normalised;
                }
                if (score < bestScore)
                {
                    bestScore = score;
                    bestDelay = delay;
                    bestTuning = tuningCoefficient;
                    bestDispersion = dispersionCoefficient;
                }
            }
        }

        string.delaySamples = bestDelay;
        string.tuning.coefficient = std::clamp (bestTuning, -0.95f, 0.95f);
        string.dispersionSectionCount = sectionCount;
        for (int section = 0; section < waveguideDispersionSectionCount; ++section)
            string.dispersion[static_cast<std::size_t> (section)].coefficient
                = section < sectionCount
                      ? std::clamp (bestDispersion, -0.90f, 0.90f)
                      : 0.0f;
        string.bassDispersionCount = bassDesign.valid ? bassDispersionSections : 0;
        for (int section = 0; section < bassDispersionSections; ++section)
        {
            auto& biquad = string.bassDispersion[static_cast<std::size_t> (section)];
            biquad.a1 = bassDesign.valid ? bassDesign.a1[static_cast<std::size_t> (section)] : 0.0f;
            biquad.a2 = bassDesign.valid ? bassDesign.a2[static_cast<std::size_t> (section)] : 0.0f;
        }
        string.clear();
    }

    for (int stringIndex = key.stringCount;
         stringIndex < maximumPrimaryStrings; ++stringIndex)
        key.strings[static_cast<std::size_t> (stringIndex)].clear();

    const auto upperRegister = std::clamp (
        static_cast<float> (key.midiNote - 72) / 24.0f, 0.0f, 1.0f);
    const auto cutoffRatio = radiationCutoffRatio + 0.90f * upperRegister * upperRegister;
    const auto radiationCutoff = std::min (
        0.40f * sampleRateFloat,
        key.strings.front().frequency * cutoffRatio);
    const auto radiationPole = std::exp (
        -twoPi * radiationCutoff / sampleRateFloat);
    key.radiationCoefficient = std::clamp (1.0f - radiationPole,
                                           0.0005f, 1.0f);
    const auto fundamentalOmega = twoPi * key.strings.front().frequency
                                  / sampleRateFloat;
    const auto fundamentalMagnitude = onePoleMagnitude (radiationPole,
                                                         fundamentalOmega);
    key.radiationNormalisation = std::clamp (
        1.0f / std::max (0.05f,
                         0.60f * fundamentalMagnitude
                             + 0.40f * fundamentalMagnitude
                                   * fundamentalMagnitude),
        1.0f, 8.0f);

    const auto dipFadePosition = std::clamp (
        static_cast<float> (key.midiNote - 72) / 18.0f, 0.0f, 1.0f);
    const auto dipFade = dipFadePosition * dipFadePosition
                         * (3.0f - 2.0f * dipFadePosition);
    const auto dipDb = -4.0f * (1.0f - dipFade);
    const auto dipA = std::pow (10.0f, dipDb / 40.0f);
    const auto dipOmega = twoPi
                          * std::min (0.40f * sampleRateFloat,
                                      2.05f * key.strings.front().frequency)
                          / sampleRateFloat;
    const auto dipAlpha = std::sin (dipOmega) / (2.0f * 1.8f);
    const auto dipA0 = 1.0f + dipAlpha / dipA;
    Biquad dip;
    dip.b0 = (1.0f + dipAlpha * dipA) / dipA0;
    dip.b1 = (-2.0f * std::cos (dipOmega)) / dipA0;
    dip.b2 = (1.0f - dipAlpha * dipA) / dipA0;
    dip.a1 = dip.b1;
    dip.a2 = (1.0f - dipAlpha / dipA) / dipA0;
    key.directH2Dip = dip;
    key.bodyH2Dip = dip;
    key.directRadiationState1 = 0.0f;
    key.directRadiationState2 = 0.0f;
    key.bodyRadiationState1 = 0.0f;
    key.bodyRadiationState2 = 0.0f;
    key.waveguideHammerPosition = 0.0f;
}

void FeltPianoEngine::configureLongitudinalModes (PianoKey& key) noexcept
{
    // Longitudinal motion is most audible in wound bass and tenor strings. A
    // squared transverse-tension proxy drives two short resonances whose modal
    // frequencies rise with the scale length; the contribution fades out
    // before the upper register, where it would read as metallic coloration.
    key.longitudinalAmount = std::clamp (
        static_cast<float> (68 - key.midiNote) / 14.0f, 0.0f, 1.0f);
    const auto baseFrequency = 900.0f
                               * std::pow (2.0f,
                                           static_cast<float> (key.midiNote
                                                               - minimumMidiNote)
                                               / 24.0f);
    constexpr std::array<float, longitudinalModeCount> frequencyRatios {
        1.0f, 1.61f
    };
    constexpr std::array<float, longitudinalModeCount> decayTimes {
        0.17f, 0.105f
    };
    constexpr std::array<float, longitudinalModeCount> outputWeights {
        2.10f, -1.30f
    };
    const auto frequencyLimit = 0.42f * static_cast<float> (sampleRate);
    for (int index = 0; index < longitudinalModeCount; ++index)
    {
        auto& mode = key.longitudinalModes[static_cast<std::size_t> (index)];
        const auto variation = hashToSignedFloat (
            key.keySeed, 3600ULL + static_cast<std::uint64_t> (index));
        const auto frequency = baseFrequency
                               * frequencyRatios[static_cast<std::size_t> (index)]
                               * std::exp (0.018f * variation);
        if (key.longitudinalAmount <= 0.0f || frequency >= frequencyLimit)
        {
            mode.coefficient1 = 0.0f;
            mode.coefficient2 = 0.0f;
            mode.inputGain = 0.0f;
            mode.outputGain = 0.0f;
            mode.clear();
            continue;
        }

        const auto decayTime = decayTimes[static_cast<std::size_t> (index)]
                               * std::exp (0.10f * variation);
        const auto radius = radiusForT60 (decayTime, sampleRate);
        const auto omega = twoPi * frequency / static_cast<float> (sampleRate);
        mode.coefficient1 = 2.0f * radius * std::cos (omega);
        mode.coefficient2 = -(radius * radius);
        mode.inputGain = (1.0f - radius * radius)
                         * std::max (0.02f, std::abs (std::sin (omega)));
        mode.outputGain = key.longitudinalAmount
                          * outputWeights[static_cast<std::size_t> (index)];
        mode.clear();
    }
}

void FeltPianoEngine::applyImperfectionToKeyModes (PianoKey& key,
                                                    bool resetSmoothing) noexcept
{
    const auto amount = organicLevel();
    for (int index = 0; index < key.modeCount; ++index)
    {
        auto& mode = key.modes[static_cast<std::size_t> (index)];
        mode.frequency = mode.subtleFrequency
                         + amount * (mode.extremeFrequency - mode.subtleFrequency);
        mode.settledCosine = mode.subtleCosine
                             + amount * (mode.extremeCosine - mode.subtleCosine);
        mode.targetCosine = mode.settledCosine;
        mode.sine = mode.subtleSine + amount * (mode.extremeSine - mode.subtleSine);
        const auto omega = twoPi * mode.frequency / static_cast<float> (sampleRate);
        mode.pitchDerivativePerCent = -mode.sine * omega * std::log (2.0f) / 1200.0f;
        mode.naturalRadius = mode.subtleNaturalRadius
                             + amount * (mode.extremeNaturalRadius
                                         - mode.subtleNaturalRadius);
        mode.dampedRadius = mode.subtleDampedRadius
                            + amount * (mode.extremeDampedRadius
                                        - mode.subtleDampedRadius);

        if (resetSmoothing)
        {
            mode.cosine = mode.settledCosine;
            mode.currentRadius = mode.naturalRadius;
        }

        mode.targetRadius = key.keyDown || key.heldBySustain
                                ? mode.naturalRadius
                                : mode.dampedRadius;
    }
}

void FeltPianoEngine::applyImperfectionToWaveguides (PianoKey& key,
                                                      bool resetState) noexcept
{
    // Integer delay and dispersion topology are deliberately latched while a
    // key rings. Rebuilding an active loop would splice unrelated phases and
    // can inject energy; the next fresh strike receives the new personality.
    if (resetState && key.modeCount > 0)
        configureKeyWaveguides (key);
}

void FeltPianoEngine::configureSoundboard() noexcept
{
    float lowFrequency = 54.0f;
    for (std::size_t index = 0; index < soundboard.size(); ++index)
    {
        auto& mode = soundboard[index];
        float frequency = 0.0f;
        float decayTime = 0.05f;
        float inputScale = 0.22f;
        float radiationScale = 0.50f;
        int xOrder = 1;
        int yOrder = 1;

        if (index < static_cast<std::size_t> (lowSoundboardModeCount))
        {
            const auto spacingVariation = hashToSignedFloat (
                patchSeed, 900ULL + static_cast<std::uint64_t> (index));
            const auto spacing = (14.0f + 2.45f * static_cast<float> (index))
                                 * (1.0f + 0.18f * spacingVariation);
            const auto remainingModes = static_cast<float> (
                lowSoundboardModeCount - static_cast<int> (index) - 1);
            const auto frequencyCeiling = 0.43f * static_cast<float> (sampleRate)
                                          - 2.0f * remainingModes;
            lowFrequency = std::min (lowFrequency + spacing, frequencyCeiling);
            frequency = lowFrequency;

            const auto lossVariation = hashToSignedFloat (
                patchSeed, 1000ULL + static_cast<std::uint64_t> (index));
            const auto lossFactor = 0.022f + 0.004f * lossVariation;
            decayTime = std::clamp (6.9078f / (pi * lossFactor * frequency),
                                    0.032f, 0.90f);
            xOrder = 1 + static_cast<int> (index % 8);
            yOrder = 1 + static_cast<int> ((index * 5 + index / 8) % 7);
        }
        else
        {
            const auto highIndex = static_cast<int> (index)
                                   - lowSoundboardModeCount;
            const auto position = (static_cast<float> (highIndex) + 0.5f)
                                  / static_cast<float> (highSoundboardModeCount);
            const auto frequencyCeiling = std::min (
                9000.0f, 0.42f * static_cast<float> (sampleRate));
            const auto frequencyFloor = std::min (2200.0f,
                                                  0.65f * frequencyCeiling);
            frequency = frequencyFloor
                        * std::pow (frequencyCeiling / frequencyFloor, position);
            const auto lossVariation = hashToSignedFloat (
                patchSeed, 2000ULL + static_cast<std::uint64_t> (highIndex));
            decayTime = std::clamp (
                0.068f * std::pow (0.012f / 0.068f, position)
                    * std::exp (0.14f * lossVariation),
                0.010f, 0.075f);
            inputScale = 0.13f;
            radiationScale = 0.30f;
            xOrder = 5 + highIndex % 9;
            yOrder = 4 + (highIndex * 5) % 10;
        }

        const auto radius = radiusForT60 (decayTime, sampleRate);
        const auto omega = twoPi * frequency / static_cast<float> (sampleRate);
        mode.coefficient1 = 2.0f * radius * std::cos (omega);
        mode.coefficient2 = -(radius * radius);
        mode.inputGain = (1.0f - radius * radius) * std::abs (std::sin (omega))
                         * inputScale;
        mode.velocityNormalisation = 1.0f
                                     / std::max (2.0f * std::sin (0.5f * omega),
                                                 1.0e-5f);
        const auto feedbackFade = std::clamp ((frequency - 1400.0f) / 1800.0f,
                                              0.0f, 1.0f);
        mode.feedbackParticipation
            = 1.0f - feedbackFade * feedbackFade
                         * (3.0f - 2.0f * feedbackFade);

        constexpr std::array<float, bridgeRegionCount> bridgeX {
            0.16f, 0.36f, 0.59f, 0.82f
        };
        constexpr std::array<float, bridgeRegionCount> bridgeY {
            0.36f, 0.45f, 0.54f, 0.62f
        };
        const auto legacyBassShape = plateModeShape (xOrder, yOrder, 0.20f, 0.42f);
        const auto legacyTrebleShape = plateModeShape (xOrder, yOrder, 0.73f, 0.56f);
        const auto legacyNormalisation = std::max (
            0.22f,
            std::sqrt (0.5f * (legacyBassShape * legacyBassShape
                               + legacyTrebleShape * legacyTrebleShape)));
        mode.legacyBassCoupling = std::clamp (legacyBassShape / legacyNormalisation,
                                              -1.6f, 1.6f);
        mode.legacyTrebleCoupling = std::clamp (
            legacyTrebleShape / legacyNormalisation, -1.6f, 1.6f);
        std::array<float, bridgeRegionCount> inputShapes {};
        float inputShapeEnergy = 0.0f;
        for (int region = 0; region < bridgeRegionCount; ++region)
        {
            const auto arrayIndex = static_cast<std::size_t> (region);
            inputShapes[arrayIndex] = plateModeShape (xOrder, yOrder,
                                                      bridgeX[arrayIndex],
                                                      bridgeY[arrayIndex]);
            inputShapeEnergy += inputShapes[arrayIndex] * inputShapes[arrayIndex];
        }
        const auto inputNormalisation = std::max (
            0.22f,
            std::sqrt (inputShapeEnergy / static_cast<float> (bridgeRegionCount)));
        for (int region = 0; region < bridgeRegionCount; ++region)
        {
            const auto arrayIndex = static_cast<std::size_t> (region);
            mode.regionCoupling[arrayIndex] = std::clamp (
                inputShapes[arrayIndex] / inputNormalisation, -1.6f, 1.6f);
        }

        const auto leftDiffuse = hashToSignedFloat (
            patchSeed, 2100ULL + static_cast<std::uint64_t> (index));
        const auto rightDiffuse = hashToSignedFloat (
            patchSeed, 2200ULL + static_cast<std::uint64_t> (index));
        const auto leftShape = 0.82f * plateModeShape (xOrder, yOrder, 0.28f, 0.30f)
                               + 0.18f * leftDiffuse;
        const auto rightShape = 0.82f * plateModeShape (xOrder, yOrder, 0.69f, 0.68f)
                                + 0.18f * rightDiffuse;
        const auto outputNormalisation = std::max (
            0.22f, std::sqrt (0.5f * (leftShape * leftShape
                                     + rightShape * rightShape)));
        const auto radiationVariation = hashToSignedFloat (
            patchSeed, 1200ULL + static_cast<std::uint64_t> (index));
        const auto radiation = radiationScale * (1.0f + 0.12f * radiationVariation);
        mode.leftGain = radiation
                        * std::clamp (leftShape / outputNormalisation, -1.6f, 1.6f);
        mode.rightGain = radiation
                         * std::clamp (rightShape / outputNormalisation, -1.6f, 1.6f);
        mode.clear();
    }
}

void FeltPianoEngine::configureSympatheticStrings() noexcept
{
    for (int keyIndex = 0; keyIndex < numberOfKeys; ++keyIndex)
        configureSympatheticString (keyIndex,
                                    keys[static_cast<std::size_t> (keyIndex)].tunedFrequency);
}

void FeltPianoEngine::configureSympatheticString (int keyIndex, float fundamental) noexcept
{
    const auto frequencyLimit = 0.42f * static_cast<float> (sampleRate);
    {
        auto& sympatheticKey = sympatheticStrings[static_cast<std::size_t> (keyIndex)];
        const auto midiNote = minimumMidiNote + keyIndex;
        const auto distance = static_cast<float> (midiNote - 60);
        const auto inharmonicity = 0.000060f + 0.00000013f * distance * distance;
        const auto upperRegister = std::clamp (
            static_cast<float> (midiNote - 72) / 24.0f, 0.0f, 1.0f);
        sympatheticKey.bridgePosition = static_cast<float> (keyIndex)
                                          / static_cast<float> (numberOfKeys - 1);

        for (int partialIndex = 0; partialIndex < sympatheticPartialCount; ++partialIndex)
        {
            auto& mode = sympatheticKey.modes[static_cast<std::size_t> (partialIndex)];
            const auto partial = static_cast<float> (partialIndex + 1);
            const auto detuneCents = (0.24f + 1.20f * upperRegister * upperRegister)
                                     * hashToSignedFloat (
                patchSeed,
                3100ULL + static_cast<std::uint64_t> (keyIndex * 11 + partialIndex));
            const auto frequency = fundamental * partial
                                   * std::sqrt (1.0f + inharmonicity * partial * partial)
                                   * std::pow (2.0f, detuneCents / 1200.0f);
            if (frequency >= frequencyLimit)
            {
                mode.cosine = 1.0f;
                mode.naturalRadius = 0.0f;
                mode.dampedRadius = 0.0f;
                mode.inputCoefficient = 0.0f;
                mode.outputWeight = 0.0f;
                mode.clear();
                continue;
            }

            const auto decayVariation = hashToSignedFloat (
                patchSeed,
                3300ULL + static_cast<std::uint64_t> (keyIndex * 13 + partialIndex));
            const auto naturalT60 = std::clamp (
                (0.72f + 4.4f
                              / (1.0f + std::pow (frequency / 520.0f, 1.35f)))
                    * std::pow (partial, -0.13f)
                    * std::exp (0.08f * decayVariation),
                0.45f, 5.2f);
            const auto dampedT60 = std::clamp (
                0.040f + 0.15f
                             / (1.0f + std::pow (frequency / 360.0f, 0.75f)),
                0.035f, 0.18f);
            const auto omega = twoPi * frequency / static_cast<float> (sampleRate);
            mode.cosine = std::cos (omega);
            mode.naturalRadius = radiusForT60 (naturalT60, sampleRate);
            mode.dampedRadius = radiusForT60 (dampedT60, sampleRate);
            const auto coupling = 0.045f * std::pow (partial, -0.48f);
            mode.inputCoefficient = coupling * 2.0f
                                    * (1.0f - mode.naturalRadius)
                                    * std::max (0.02f, std::abs (std::sin (omega)));
            mode.outputWeight = std::pow (partial, -0.42f);
            mode.clear();
        }
    }
}

void FeltPianoEngine::updateStereoPans() noexcept
{
    const auto imperfection = organicLevel();
    for (auto& key : keys)
    {
        const auto position = 2.0f * static_cast<float> (key.midiNote - minimumMidiNote)
                              / static_cast<float> (maximumMidiNote - minimumMidiNote) - 1.0f;
        const auto pan = std::clamp ((0.45f * position
                                     + 0.02f * imperfection * key.panPersonality)
                                        * parameters.stereoWidth,
                                    -0.95f, 0.95f);
        key.targetPanLeft = std::sqrt (0.5f * (1.0f - pan));
        key.targetPanRight = std::sqrt (0.5f * (1.0f + pan));
    }
}

void FeltPianoEngine::updateMechanicalGains() noexcept
{
    const auto baseMechanicsGain = std::pow (parameters.mechanics, 1.5f);
    const auto imperfection = organicLevel();
    for (auto& key : keys)
        key.mechanicalOutputGain = baseMechanicsGain
                                   * decibelsToGain (key.mechanicsPersonality * imperfection);
}

void FeltPianoEngine::injectStrike (PianoKey& key, float velocity) noexcept
{
    ++key.strikeCounter;
    const auto imperfection = organicLevel();
    const auto texture = std::pow (velocity, 0.55f);
    const auto touch = std::pow (velocity, 0.85f);
    const auto eventSeed = static_cast<std::uint64_t> (key.strikeCounter) * 0x9e37ULL;
    const auto forceVariation = hashToSignedFloat (key.keySeed, eventSeed + 11ULL);
    const auto hardnessVariation = hashToSignedFloat (key.keySeed, eventSeed + 23ULL);
    const auto lateralVariation = hashToSignedFloat (key.keySeed, eventSeed + 37ULL);
    const auto asymmetryVariation = hashToSignedFloat (key.keySeed, eventSeed + 53ULL);
    const auto rangeDb = 18.0f + 24.0f * parameters.dynamics;
    // Level trims for the measured voicing: a harder strike's extra upper
    // partials already make it louder, and the bass's weak radiated
    // fundamental (see radiationHighPass) is made up in its partials.
    const auto brightnessTrim = -brightnessTrimDb * std::max (0.0f, texture - 0.516f);
    const auto bassLift = bassLiftDb
                          * std::clamp (static_cast<float> (52 - key.midiNote) / 16.0f, 0.0f, 1.0f);
    const auto levelDb = -3.0f - rangeDb * (1.0f - touch)
                         + brightnessTrim + bassLift
                         + forceVariation * (0.25f + 0.75f * imperfection);
    // The felt rail: the hammer hits through an extra layer of felt, so the
    // contact is longer, softer and more hysteretic, the strike quieter and
    // darker. All in the contact; nothing filters the output. Above the
    // midpoint the felt gets a little thicker ("fuzzier").
    const auto mute = feltMute ? 1.0f + 0.5f * targetRealismUp : 0.0f;
    const auto unmutedLevel = decibelsToGain (levelDb);
    const auto level = decibelsToGain (levelDb - 11.0f * mute);
    const auto cutoffBase = 1400.0f * std::pow (2.0f, 1.55f * texture - 1.3f * mute);
    const auto cutoff = cutoffBase
                        * std::pow (2.0f, 0.55f - 1.1f * parameters.felt)
                        * std::pow (2.0f,
                                    hardnessVariation
                                        * (0.025f + 0.10f * imperfection));
    const auto hammerPosition = 0.118f
                                + key.hammerPersonality * (0.002f + 0.014f * imperfection)
                                + lateralVariation * (0.0006f + 0.0030f * imperfection);

    std::array<float, 4> strikeAnchors {};
    for (std::size_t index = 0; index < strikeAnchors.size(); ++index)
        strikeAnchors[index] = hashToSignedFloat (
            key.keySeed,
            static_cast<std::uint64_t> (key.strikeCounter) * 101ULL + 40ULL + index);

    std::array<float, maximumModes> rawWeights {};
    std::array<float, maximumPrimaryStrings> stringWeightSquares {};
    float sumSquares = 0.0f;
    for (int index = 0; index < key.modeCount; ++index)
    {
        const auto& mode = key.modes[static_cast<std::size_t> (index)];
        const auto partial = static_cast<float> (mode.partial);
        const auto comb = std::sin (pi * partial * hammerPosition);
        const auto rolloff = 0.95f
                                 * std::exp (-std::pow (mode.frequency
                                                            / std::max (180.0f, cutoff),
                                                        1.15f))
                             + 0.05f * std::exp (-mode.frequency / 6500.0f);
        const auto slope = std::pow (partial, 0.34f + 0.22f * parameters.felt);
        const auto keyDb = interpolateAnchors (key.spectralAnchors, mode.partial)
                           * (0.4f + 2.5f * imperfection);
        const auto strikeDb = interpolateAnchors (strikeAnchors, mode.partial)
                              * (0.15f + 0.55f * imperfection);
        const auto personalityGain = decibelsToGain (keyDb + strikeDb);
        const auto lateralAmount = (0.06f + 0.12f * imperfection) * lateralVariation;
        const auto asymmetryAmount = (0.025f + 0.06f * imperfection)
                                     * asymmetryVariation;
        float unisonStrikeScale = 1.0f;
        if (mode.stringCount == 2)
            unisonStrikeScale = mode.stringIndex == 0
                                    ? 1.0f + lateralAmount
                                    : 1.0f - lateralAmount;
        else if (mode.stringCount == 3)
        {
            constexpr std::array<float, 3> lateralSigns { 1.0f, 0.0f, -1.0f };
            constexpr std::array<float, 3> asymmetrySigns { 1.0f, -2.0f, 1.0f };
            unisonStrikeScale
                += lateralAmount
                       * lateralSigns[static_cast<std::size_t> (mode.stringIndex)]
                   + asymmetryAmount
                         * asymmetrySigns[static_cast<std::size_t> (mode.stringIndex)];
        }
        const auto weight = comb * rolloff * personalityGain * mode.stringWeight
                            * unisonStrikeScale / slope;
        rawWeights[static_cast<std::size_t> (index)] = weight;
        sumSquares += weight * weight;
        if (mode.stringIndex >= 0 && mode.stringIndex < key.stringCount)
            stringWeightSquares[static_cast<std::size_t> (mode.stringIndex)]
                += weight * weight;
    }

    auto* contact = &key.hammerContacts.front();
    for (auto& candidate : key.hammerContacts)
    {
        if (! candidate.active)
        {
            contact = &candidate;
            break;
        }
        if (candidate.approximateLevel() < contact->approximateLevel())
            contact = &candidate;
    }

    contact->clear();
    const auto rangePosition = static_cast<float> (key.midiNote - minimumMidiNote)
                               / static_cast<float> (maximumMidiNote - minimumMidiNote);
    const auto contactMs = std::clamp (
        (0.75f + 1.15f * parameters.felt)
            * (1.05f - 0.22f * texture)
            * (1.03f - 0.62f * rangePosition * rangePosition)
            * std::exp (hardnessVariation * (0.055f + 0.22f * imperfection))
            * (1.0f - 0.25f * targetRealismUp), // a harder, quicker strike above the midpoint
        0.42f, 2.40f)
        * (1.0f + 2.0f * mute); // through the rail: 3x as long (3.75x above the midpoint)
    contact->contactSamples = std::clamp (
        static_cast<int> (contactMs * 0.001f * static_cast<float> (sampleRate)),
        8, static_cast<int> ((mute > 0.0f ? 0.016f : 0.006f) * sampleRate));
    contact->sampleIndex = 0;
    // muted, the hammer's own thud stays nearer its open level: you hear the action
    contact->bodyGain = (mute > 0.0f ? 0.55f * unmutedLevel : level) * 0.30f;
    const auto contactHardness = std::clamp (
        0.55f * (1.0f - parameters.felt) + 0.45f * texture
            + 0.04f * imperfection * hardnessVariation,
        0.0f, 1.0f) * (1.0f - 0.6f * std::min (1.0f, mute));
    const auto hammerPhaseStep = pi / static_cast<float> (contact->contactSamples);
    contact->hammerVelocity = hammerPhaseStep;
    contact->hammerStiffness = hammerPhaseStep * hammerPhaseStep;
    contact->hammerExponent = 2.20f + 0.80f * contactHardness;
    contact->forceNormalisation = 1.0f / std::max (1.0e-6f,
                                                   2.0f * hammerPhaseStep);
    contact->stringMotionScale = 4.5f + 2.0f * texture + 0.9f * imperfection;
    contact->feltHysteresis = 0.10f + 0.06f * parameters.felt
                              + 0.025f * imperfection * std::abs (hardnessVariation)
                              + 0.14f * mute;
    contact->maximumDelaySamples = 0;

    const auto reciprocalNormalisation = 1.0f
                                         / std::sqrt (std::max (sumSquares, 1.0e-12f));
    const auto normalisation = level * 0.30f * reciprocalNormalisation;
    const auto pitchGlideCents = std::clamp (
        (0.04f + 2.2f * std::pow (velocity, 2.4f))
            * (1.0f - 0.35f * rangePosition)
            * (0.70f + 0.80f * imperfection)
            * (1.0f + forceVariation * (0.05f + 0.15f * imperfection)),
        0.0f, 3.8f);
    for (int index = 0; index < key.modeCount; ++index)
    {
        auto& mode = key.modes[static_cast<std::size_t> (index)];
        const auto stateMagnitude = std::sqrt (mode.state1 * mode.state1
                                               + mode.state2 * mode.state2);
        const auto accumulationReduction = 1.0f
                                           / (1.0f + 2.0f * std::max (0.0f,
                                                                      stateMagnitude - 0.30f));
        contact->modeGains[static_cast<std::size_t> (index)]
            = rawWeights[static_cast<std::size_t> (index)]
              * normalisation * mode.sine * accumulationReduction;
        contact->observationGains[static_cast<std::size_t> (index)]
            = rawWeights[static_cast<std::size_t> (index)]
              * reciprocalNormalisation;
        contact->maximumDelaySamples = std::max (
            contact->maximumDelaySamples,
            std::min (mode.contactDelaySamples,
                      static_cast<int> (contact->forceHistory.size()) - 1));

        const auto hasPitchGlide = mode.partial <= 8 && mode.frequency < 3000.0f;
        float unisonPosition = 0.0f;
        if (mode.stringCount == 2)
            unisonPosition = mode.stringIndex == 0 ? -0.5f : 0.5f;
        else if (mode.stringCount == 3)
            unisonPosition = static_cast<float> (mode.stringIndex - 1);
        const auto stringGlideScale = 1.0f
                                      + 0.28f * imperfection * lateralVariation
                                            * unisonPosition;
        mode.pitchRelaxScale = std::clamp (
            1.0f + (0.03f + 0.24f * imperfection) * hardnessVariation
                + 0.22f * imperfection * lateralVariation * unisonPosition,
            0.65f, 1.45f);
        const auto freshState = stateMagnitude < 1.0e-8f;
        auto existingGlideCents = 0.0f;
        if (! freshState && hasPitchGlide
            && std::abs (mode.pitchDerivativePerCent) > 1.0e-12f)
            existingGlideCents = std::clamp (
                (mode.cosine - mode.settledCosine) / mode.pitchDerivativePerCent,
                0.0f, 3.8f);
        const auto accumulatedGlide = hasPitchGlide
                                          ? std::min (
                                                3.8f,
                                                existingGlideCents
                                                    + pitchGlideCents
                                                          * (1.0f
                                                             - existingGlideCents / 3.8f))
                                          : 0.0f;
        mode.targetCosine = std::clamp (
            mode.settledCosine
                + mode.pitchDerivativePerCent * accumulatedGlide * stringGlideScale,
            -0.9999f, 0.9999f);
        if (freshState)
            mode.cosine = mode.targetCosine;
    }
    for (int stringIndex = 0; stringIndex < key.stringCount; ++stringIndex)
    {
        const auto arrayIndex = static_cast<std::size_t> (stringIndex);
        const auto modalShare = std::sqrt (stringWeightSquares[arrayIndex]);
        const auto upperRegister = std::clamp (
            static_cast<float> (key.midiNote - 72) / 24.0f, 0.0f, 1.0f);
        const auto relativeCutoff = (hammerCutoffBase + 0.40f * texture
                                     + 0.12f * (1.0f - parameters.felt))
                                    * std::pow (2.0f,
                                                0.25f * (0.50f - parameters.felt))
                                    * std::pow (2.0f, hammerBrightnessOctaves * std::max (0.0f, texture - 0.516f))
                                    * std::pow (2.0f, -1.0f * mute)
                                    + 1.80f * upperRegister * upperRegister * (1.0f - 0.5f * std::min (1.0f, mute));
        const auto stringCutoff = std::min (
            cutoff * (1.0f + 1.80f * upperRegister * upperRegister),
            key.strings[arrayIndex].frequency * relativeCutoff);
        const auto excitationPole = std::exp (
            -twoPi * stringCutoff / static_cast<float> (sampleRate));
        const auto fundamentalOmega = twoPi * key.strings[arrayIndex].frequency
                                      / static_cast<float> (sampleRate);
        const auto fundamentalMagnitude = onePoleMagnitude (
            excitationPole, fundamentalOmega);
        const auto feltNormalisation = std::clamp (
            1.0f / std::max (0.05f,
                             fundamentalMagnitude * fundamentalMagnitude),
            1.0f, 16.0f);
        contact->stringGains[arrayIndex] = normalisation * modalShare
                                           * feltNormalisation;
        contact->stringObservationGains[arrayIndex]
            = modalShare * reciprocalNormalisation;
        contact->excitationCoefficients[arrayIndex] = std::clamp (
            1.0f - excitationPole,
            0.001f, 1.0f);
        contact->hammerCombDelaySamples[arrayIndex] = std::clamp (
            hammerPosition * static_cast<float> (sampleRate)
                / std::max (20.0f, key.strings[arrayIndex].frequency),
            0.0f, static_cast<float> (maximumHammerCombDelaySamples - 2));
        contact->maximumDelaySamples = std::max (
            contact->maximumDelaySamples,
            static_cast<int> (std::ceil (contact->hammerCombDelaySamples[arrayIndex])));
    }
    contact->previousStringPosition = std::clamp (
        key.waveguideHammerPosition * contact->stringMotionScale, -0.45f, 0.45f);
    contact->hammerPosition = contact->previousStringPosition;
    contact->maximumContactSamples = 3 * contact->contactSamples
                                     + contact->maximumDelaySamples + 4;
    contact->active = true;
}

void FeltPianoEngine::setPreparations (const Preparations& newPreparations) noexcept
{
    preparations = newPreparations;
}

void FeltPianoEngine::applyPreparation (PianoKey& key) noexcept
{
    // the first preparation whose range holds this key, scaled by Prepare
    const Preparation* found = nullptr;
    if (prepareAmount > 0.0f)
        for (const auto& preparation : preparations)
            if (preparation.type != PreparationType::none && preparation.amount > 0.0f
                && key.midiNote >= std::min (preparation.lowNote, preparation.highNote)
                && key.midiNote <= std::max (preparation.lowNote, preparation.highNote))
            {
                found = &preparation;
                break;
            }
    const auto amount = found != nullptr ? clamp01 (found->amount) * prepareAmount : 0.0f;
    for (int stringIndex = 0; stringIndex < key.stringCount; ++stringIndex)
    {
        auto& string = key.strings[static_cast<std::size_t> (stringIndex)];
        const auto type = found != nullptr ? found->type : PreparationType::none;
        if (type != PreparationType::none || string.preparationType != PreparationType::none)
            string.clearPreparation();
        string.preparationType = type;
        if (type == PreparationType::none)
            continue;
        const auto period = static_cast<float> (sampleRate) / std::max (20.0f, string.frequency);
        const auto position = std::clamp (found->position, 0.02f, 0.5f);
        // a hair apart on each string of a unison, as a wedge or a bolt sits
        const auto spread = 1.0f + 0.03f * static_cast<float> (stringIndex - 1);
        string.preparationDelay = std::clamp (static_cast<int> (std::lround (position * spread * period)),
                                              1, WaveguideString::preparationHistorySize - 1);
        string.preparationDamper = 0.04f + 0.14f * amount;
        string.preparationAllpass = 0.75f * amount;
        // the bolt shortens the ring to about 2.5 s at full amount
        const auto boltSeconds = 2.5f + 20.0f * (1.0f - amount);
        string.preparationKeep = std::pow (10.0f, -3.0f / (boltSeconds * std::max (20.0f, string.frequency)));
        string.preparationRattle = 0.9f * amount;
        // the wave reaches about 0.0003 soft, 0.0007 mid and 0.003 hard
        string.preparationGap = 0.0011f * (1.4f - 0.6f * amount);
    }
}

void FeltPianoEngine::beginDamping (PianoKey& key, bool addDamperNoise) noexcept
{
    key.heldBySustain = false;
    key.synthetic.released = true;
    const auto organic = organicLevel();
    const auto eventDelayVariation = hashToSignedFloat (
        key.keySeed,
        1700ULL + static_cast<std::uint64_t> (key.strikeCounter) * 13ULL);
    for (int index = 0; index < key.stringCount; ++index)
    {
        auto& string = key.strings[static_cast<std::size_t> (index)];
        const auto fixedDelayVariation = hashToSignedFloat (
            key.keySeed,
            700ULL + static_cast<std::uint64_t> (index));
        const auto delayMs = std::clamp (
            static_cast<float> (string.damperOrder) * (0.50f + 1.40f * organic)
                + 0.20f * fixedDelayVariation
                + (0.15f + 0.35f * organic) * eventDelayVariation,
            0.0f, 4.5f);
        string.dampingDelaySamples = static_cast<int> (
            delayMs * 0.001f * static_cast<float> (sampleRate));
        string.targetLoopGain = string.dampingDelaySamples > 0
                                    ? string.naturalLoopGain
                                    : string.dampedLoopGain;
        string.targetLossPole = string.dampingDelaySamples > 0
                                    ? string.naturalLossPole
                                    : string.dampedLossPole;
    }

    if (addDamperNoise)
    {
        const auto variation = hashToSignedFloat (
            key.keySeed, static_cast<std::uint64_t> (key.strikeCounter) * 43ULL);
        launchTransient (key, TransientType::damper,
                         std::pow (key.lastVelocity, 0.55f), variation, 0);
    }
}

void FeltPianoEngine::setNaturalDecay (PianoKey& key) noexcept
{
    for (int index = 0; index < key.stringCount; ++index)
    {
        auto& string = key.strings[static_cast<std::size_t> (index)];
        string.dampingDelaySamples = 0;
        string.targetLoopGain = string.naturalLoopGain;
        string.targetLossPole = string.naturalLossPole;
    }

    // Above the midpoint the low strings ring longer: part of each loop's
    // loss is taken away (the gain stays below 1, so the loop stays passive).
    if (targetRealismUp > 0.0f)
    {
        const auto bassWeight = std::clamp (
            static_cast<float> (64 - key.midiNote) / 28.0f, 0.0f, 1.0f);
        const auto lossCut = 0.45f * targetRealismUp * bassWeight;
        for (int index = 0; index < key.stringCount; ++index)
        {
            auto& string = key.strings[static_cast<std::size_t> (index)];
            string.targetLoopGain += lossCut * (1.0f - string.targetLoopGain);
        }
    }
}

void FeltPianoEngine::startSyntheticVoice (PianoKey& key, float velocity) noexcept
{
    auto& voice = key.synthetic;
    voice.clear();
    const auto rate = static_cast<float> (sampleRate);
    const auto fundamental = key.tunedFrequency;
    const auto brightness = 0.3f + 0.7f * velocity;
    const auto loudness = std::pow (velocity, 1.2f);
    // Harmonic partials plus one short inharmonic "tine" partial.
    constexpr std::array<float, SyntheticVoice::partialCount> ratios {
        1.0f, 2.0f, 3.0f, 4.0f, 6.0f, 7.11f
    };
    const std::array<float, SyntheticVoice::partialCount> levels {
        1.0f, 0.45f * brightness, 0.20f * brightness * brightness,
        0.10f * brightness * brightness, 0.05f * brightness * brightness * brightness,
        0.30f * brightness
    };
    const auto registerPosition = static_cast<float> (key.midiNote - minimumMidiNote)
                                  / static_cast<float> (maximumMidiNote - minimumMidiNote);
    const auto fundamentalDecay = 7.0f * std::pow (2.0f / 7.0f, registerPosition);
    for (int index = 0; index < SyntheticVoice::partialCount; ++index)
    {
        const auto i = static_cast<std::size_t> (index);
        const auto frequency = fundamental * ratios[i];
        if (frequency >= 0.45f * rate)
            continue;
        const auto omega = twoPi * frequency / rate;
        voice.rotationSine[i] = std::sin (omega);
        voice.rotationCosine[i] = std::cos (omega);
        voice.gain[i] = loudness * levels[i];
        const auto seconds = index == SyntheticVoice::partialCount - 1
                                 ? 0.35f
                                 : fundamentalDecay / std::pow (ratios[i], 0.6f);
        voice.decay[i] = radiusForT60 (seconds, sampleRate);
    }
    voice.releaseDecay = radiusForT60 (0.18f, sampleRate);
    voice.attackCoefficient = 1.0f - coefficientForTime (0.002f, sampleRate);
    voice.active = true;
}

void FeltPianoEngine::launchTransient (PianoKey& key,
                                       TransientType type,
                                       float velocityTexture,
                                       float variation,
                                       int delaySamples) noexcept
{
    auto* slot = &key.transients.front();
    for (auto& candidate : key.transients)
    {
        if (! candidate.active)
        {
            slot = &candidate;
            break;
        }
        if (candidate.approximateLevel() < slot->approximateLevel())
            slot = &candidate;
    }

    const auto typeValue = static_cast<std::uint64_t> (type);
    const auto seed = hashValues (
        key.keySeed,
        static_cast<std::uint64_t> (key.strikeCounter) * 257ULL + typeValue * 17ULL);
    slot->start (type, sampleRate, seed, velocityTexture, variation,
                 key.bridgePosition, delaySamples);
    // with the strings muffled by the felt rail the action is closer
    if (feltMute && type == TransientType::keyBed)
        slot->gain *= 1.5f;
}

FeltPianoEngine::PianoKey* FeltPianoEngine::chooseKeyToSteal() noexcept
{
    PianoKey* best = nullptr;
    auto bestScore = std::numeric_limits<float>::max();
    for (auto& key : keys)
    {
        if (! key.active)
            continue;

        const auto heldPenalty = key.keyDown ? 1000.0f : (key.heldBySustain ? 10.0f : 0.0f);
        const auto agePenalty = static_cast<float> (key.age) * 1.0e-9f;
        const auto score = heldPenalty + key.smoothedEnergy + agePenalty;
        if (score < bestScore)
        {
            bestScore = score;
            best = &key;
        }
    }
    return best;
}

float FeltPianoEngine::midiNoteToFrequency (int midiNote) noexcept
{
    return 440.0f * std::pow (2.0f, static_cast<float> (midiNote - 69) / 12.0f);
}

float FeltPianoEngine::decibelsToGain (float decibels) noexcept
{
    return std::pow (10.0f, decibels / 20.0f);
}

float FeltPianoEngine::clamp01 (float value) noexcept
{
    return std::clamp (value, 0.0f, 1.0f);
}

float FeltPianoEngine::interpolateAnchors (const std::array<float, 4>& anchors,
                                           int partial) noexcept
{
    const auto position = std::clamp (std::log2 (static_cast<float> (std::max (1, partial)))
                                      / 6.0f * 3.0f,
                                      0.0f, 3.0f);
    const auto lower = std::min (2, static_cast<int> (position));
    const auto fraction = position - static_cast<float> (lower);
    return anchors[static_cast<std::size_t> (lower)]
           + fraction * (anchors[static_cast<std::size_t> (lower + 1)]
                         - anchors[static_cast<std::size_t> (lower)]);
}
} // namespace fakepiano
