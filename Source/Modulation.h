#pragma once
#include <cstdint>
#include <cmath>
#include <array>
#include <algorithm>

class ValueNoise
{
public:
    ValueNoise() = default;
    explicit ValueNoise (uint32_t s) : seed (s) {}

    // Pitch-ratio bounds. 1.0 is no shift. The same ratio on every harmonic is
    // the same shift in cents, so the series moves by an equal musical amount.
    static constexpr float maxRatio = 1.03f;
    static constexpr float minRatio = 1.0f / maxRatio;

    // Maps a nominally [-1, 1] value onto [minRatio, maxRatio], with 0 -> 1.0
    // exactly. Clamps first: Catmull-Rom can overshoot past +/-1.
    static float toRatio (float n)
    {
        n = std::clamp (n, -1.0f, 1.0f);

        return n >= 0.0f ? 1.0f + n * (maxRatio - 1.0f)
                         : 1.0f + n * (1.0f - minRatio);
    }

    // Pitch ratio at x, guaranteed inside [minRatio, maxRatio].
    float ratioAt (double x) const { return toRatio (at (x)); }

    float at (double x) const
    {
        const auto i = (int64_t) std::floor (x);
        const auto t = (float) (x - (double) i);

        return catmullRom (valueAt (i - 1), valueAt (i),
                           valueAt (i + 1), valueAt (i + 2), t);
    }

private:
    float valueAt (int64_t i) const
    {
        auto h = (uint32_t) ((uint64_t) i * 0x9E3779B9u) ^ seed;
        h ^= h >> 16; h *= 0x7feb352du;      // lowbias32
        h ^= h >> 15; h *= 0x846ca68bu;
        h ^= h >> 16;
        return (float) (int32_t) h * (1.0f / 2147483648.0f);   // [-1, 1)
    }

    static float catmullRom (float a, float b, float c, float d, float t)
    {
        const auto t2 = t * t;
        return b + 0.5f * t * (c - a)
                 + t2 * (a - 2.5f * b + 2.0f * c - 0.5f * d)
                 + t2 * t * (-0.5f * a + 1.5f * b - 1.5f * c + 0.5f * d);
    }

    uint32_t seed = 0x1234567u;
};

class DriftGenerator
{
public:
    void prepare (double sampleRate)   { fs = sampleRate; }
    void setRate (double hz)           { rate = hz; }
    void advance (int numSamples)      { pos += rate * numSamples / fs; }   // per block
    void reset()                       { pos = 0.0; }

    // Pitch ratio for harmonic k (1-based): multiply the harmonic's frequency
    // by this. Every harmonic gets the same ratio, hence the same cents.
    float ratioFor (int k) const
    {
        const auto n = collective * shared.at (pos)
                     + individual * perBand[k % maxBands].at (pos);

        return ValueNoise::toRatio (n);
    }

    // Weights in 0..1. Keep the sum <= 1 or the drift flat-tops at the limits.
    float collective = 0.6f;    // whole note wobbles together
    float individual = 0.25f;   // partials disagree

private:
    static constexpr int maxBands = 32;
    ValueNoise shared { 0xBEEF0001u };
    std::array<ValueNoise, maxBands> perBand = makeSeeded();

    static std::array<ValueNoise, maxBands> makeSeeded()
    {
        std::array<ValueNoise, maxBands> a {};
        for (int i = 0; i < maxBands; ++i)
            a[i] = ValueNoise (0xA5000000u + (uint32_t) i * 0x9E3779B9u);
        return a;
    }

    double fs = 44100.0, rate = 0.3, pos = 0.0;
};
