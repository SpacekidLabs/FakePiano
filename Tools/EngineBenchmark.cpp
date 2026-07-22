#include "DSP/FeltPianoEngine.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <iomanip>
#include <iostream>
#include <memory>
#include <numeric>
#include <vector>

int main()
{
    constexpr double sampleRate = 48000.0;
    constexpr int blockSize = 128;
    constexpr int warmupBlocks = 375;
    constexpr int measuredBlocks = 1875;

    auto engine = std::make_unique<additivepiano::FeltPianoEngine>();
    engine->prepare (sampleRate);
    for (int note = additivepiano::FeltPianoEngine::minimumMidiNote;
         note < additivepiano::FeltPianoEngine::minimumMidiNote
                    + additivepiano::FeltPianoEngine::maximumActiveKeys;
         ++note)
        engine->noteOn (note, 0.72f);

    volatile float checksum = 0.0f;
    float peak = 0.0f;
    for (int block = 0; block < warmupBlocks; ++block)
        for (int sample = 0; sample < blockSize; ++sample)
        {
            const auto output = engine->processSample();
            checksum = checksum + output.left + output.right;
            peak = std::max ({ peak, std::abs (output.left), std::abs (output.right) });
        }

    std::vector<double> blockTimes;
    blockTimes.reserve (measuredBlocks);
    for (int block = 0; block < measuredBlocks; ++block)
    {
        const auto start = std::chrono::steady_clock::now();
        for (int sample = 0; sample < blockSize; ++sample)
        {
            const auto output = engine->processSample();
            checksum = checksum + output.left + output.right;
            peak = std::max ({ peak, std::abs (output.left), std::abs (output.right) });
        }
        const auto end = std::chrono::steady_clock::now();
        blockTimes.push_back (
            std::chrono::duration<double, std::milli> (end - start).count());
    }

    std::sort (blockTimes.begin(), blockTimes.end());
    const auto percentile = [&blockTimes] (double amount)
    {
        const auto index = static_cast<std::size_t> (
            amount * static_cast<double> (blockTimes.size() - 1));
        return blockTimes[index];
    };
    const auto average = std::accumulate (blockTimes.begin(), blockTimes.end(), 0.0)
                         / static_cast<double> (blockTimes.size());
    const auto callbackDeadlineMs = 1000.0 * blockSize / sampleRate;
    const auto renderedSeconds = measuredBlocks * blockSize / sampleRate;
    const auto processingSeconds = std::accumulate (blockTimes.begin(), blockTimes.end(), 0.0)
                                   / 1000.0;

    auto onsetEngine = std::make_unique<additivepiano::FeltPianoEngine>();
    onsetEngine->prepare (sampleRate);
    const auto onsetStart = std::chrono::steady_clock::now();
    for (int note = additivepiano::FeltPianoEngine::minimumMidiNote;
         note < additivepiano::FeltPianoEngine::minimumMidiNote
                    + additivepiano::FeltPianoEngine::maximumActiveKeys;
         ++note)
        onsetEngine->noteOn (note, 0.72f);
    for (int sample = 0; sample < blockSize; ++sample)
    {
        const auto output = onsetEngine->processSample();
        checksum = checksum + output.left + output.right;
    }
    const auto onsetEnd = std::chrono::steady_clock::now();
    const auto onsetBlockMs = std::chrono::duration<double, std::milli> (onsetEnd - onsetStart)
                                  .count();

    std::cout << std::fixed << std::setprecision (4)
              << "voices=" << engine->getActiveKeyCount()
              << " sampleRate=" << sampleRate << " blockSize=" << blockSize << '\n'
              << "mean=" << average << "ms p50=" << percentile (0.50)
              << "ms p95=" << percentile (0.95) << "ms p99=" << percentile (0.99)
              << "ms max=" << blockTimes.back() << "ms\n"
              << "deadline=" << callbackDeadlineMs << "ms realtimeFactor="
              << renderedSeconds / processingSeconds << "x checksum=" << checksum << '\n'
              << "densePeak=" << peak << " 32-noteOnBlock=" << onsetBlockMs << "ms\n";

    return engine->getActiveKeyCount() == additivepiano::FeltPianoEngine::maximumActiveKeys
                   && std::isfinite (checksum)
               ? EXIT_SUCCESS
               : EXIT_FAILURE;
}
