#pragma once

#include <cstdint>

namespace additivepiano
{
inline std::uint64_t mixBits (std::uint64_t value) noexcept
{
    value += 0x9e3779b97f4a7c15ULL;
    value = (value ^ (value >> 30U)) * 0xbf58476d1ce4e5b9ULL;
    value = (value ^ (value >> 27U)) * 0x94d049bb133111ebULL;
    return value ^ (value >> 31U);
}

inline std::uint64_t hashValues (std::uint64_t seed, std::uint64_t value) noexcept
{
    return mixBits (seed ^ mixBits (value + 0x517cc1b727220a95ULL));
}

inline float hashToSignedFloat (std::uint64_t seed, std::uint64_t value) noexcept
{
    const auto bits = hashValues (seed, value) >> 40U;
    return static_cast<float> (bits) * (2.0f / 16777215.0f) - 1.0f;
}

class DeterministicRng
{
public:
    explicit DeterministicRng (std::uint64_t seed = 1) noexcept
        : state (seed == 0 ? 1 : seed)
    {
    }

    void reseed (std::uint64_t seed) noexcept
    {
        state = seed == 0 ? 1 : seed;
    }

    std::uint64_t nextUInt64() noexcept
    {
        state = mixBits (state);
        return state;
    }

    float nextFloat() noexcept
    {
        return static_cast<float> (nextUInt64() >> 40U) * (1.0f / 16777215.0f);
    }

    float nextSignedFloat() noexcept
    {
        return nextFloat() * 2.0f - 1.0f;
    }

private:
    std::uint64_t state;
};
} // namespace additivepiano
