#pragma once

#include "CoreMinimal.h"

// Cross-platform deterministic PRNG (SplitMix64 seeding + xoshiro256**).
// Bit-identical across Windows / Linux / macOS; replaces std::rand / uniform_int_distribution.
class FDeterministicRng
{
public:
    explicit FDeterministicRng(uint64 Seed = 0x554E49434F524E31ull)
    {
        Reseed(Seed);
    }

    void Reseed(uint64 Seed)
    {
        uint64 Z = Seed;
        for (int i = 0; i < 4; ++i)
        {
            Z += 0x9E3779B97F4A7C15ull;
            uint64 T = Z;
            T = (T ^ (T >> 30)) * 0xBF58476D1CE4E5B9ull;
            T = (T ^ (T >> 27)) * 0x94D049BB133111EBull;
            State[i] = T ^ (T >> 31);
        }
    }

    uint64 NextU64()
    {
        const uint64 Result = RotL(State[1] * 5ull, 7) * 9ull;
        const uint64 T = State[1] << 17;
        State[2] ^= State[0];
        State[3] ^= State[1];
        State[1] ^= State[2];
        State[0] ^= State[3];
        State[2] ^= T;
        State[3] = RotL(State[3], 45);
        return Result;
    }

    uint32 NextRange(uint32 MaxExclusive)
    {
        if (MaxExclusive <= 1u) return 0u;
        // Lemire fast unbiased range reduction using 64-bit math
        const uint64 Threshold = (static_cast<uint64>(-static_cast<int64>(MaxExclusive))) % MaxExclusive;
        while (true)
        {
            const uint64 R = NextU64();
            if (R >= Threshold)
            {
                return static_cast<uint32>(R % MaxExclusive);
            }
        }
    }

    int32 NextInt(int32 MinInclusive, int32 MaxInclusive)
    {
        if (MaxInclusive <= MinInclusive) return MinInclusive;
        return MinInclusive + static_cast<int32>(NextRange(static_cast<uint32>(MaxInclusive - MinInclusive + 1)));
    }

    uint64 GetStateHash() const
    {
        uint64 H = 14695981039346656037ull;
        for (uint64 W : State)
        {
            H ^= W;
            H *= 1099511628211ull;
        }
        return H;
    }

private:
    static uint64 RotL(uint64 X, int K)
    {
        return (X << K) | (X >> (64 - K));
    }

    uint64 State[4]{};
};
