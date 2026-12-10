#!/usr/bin/env python3
"""Check the exact byte decomposition used by the ARM UDOT SCReLU kernel."""
import random


def clamp(value: int) -> int:
    return min(255, max(0, value))


def scalar(acc: int, weight: int) -> int:
    x = clamp(acc)
    return x * x * weight


def udot_decomposition(acc: int, weight: int) -> int:
    x = clamp(acc)
    square = x * x
    a_lo, a_hi = square & 0xFF, (square >> 8) & 0xFF
    w_lo = weight & 0xFF
    w_hi_signed = (weight >> 8)  # signed arithmetic high byte: -128..127
    w_hi_bias = w_hi_signed + 128
    # This is the scalar equivalent of the four UDOT accumulators and bias correction.
    s00 = a_lo * w_lo
    s10 = a_hi * w_lo
    s01 = a_lo * w_hi_bias
    s11 = a_hi * w_hi_bias
    return s00 + 256 * s10 + 256 * (s01 - 128 * a_lo) + 65536 * (s11 - 128 * a_hi)


rng = random.Random(0x6A09E667)
for acc in (-32768, -1, 0, 1, 254, 255, 256, 32767):
    for weight in (-32768, -32767, -257, -256, -255, -128, -127, -1, 0, 1, 127, 255, 256, 32767):
        assert scalar(acc, weight) == udot_decomposition(acc, weight), (acc, weight)
for _ in range(100_000):
    acc = rng.randint(-32768, 32767)
    # DRNNUE08 output weights are signed int16; exercise the entire serialized range.
    weight = rng.randint(-32768, 32767)
    assert scalar(acc, weight) == udot_decomposition(acc, weight), (acc, weight)

# Check full-vector accumulation at the network's maximum hidden width.
for _ in range(2_000):
    activations = [rng.randint(-32768, 32767) for _ in range(1024)]
    weights = [rng.randint(-32768, 32767) for _ in range(1024)]
    expected = sum(scalar(a, w) for a, w in zip(activations, weights))
    actual = sum(udot_decomposition(a, w) for a, w in zip(activations, weights))
    assert expected == actual
    assert -(1 << 63) < actual < (1 << 63)

print("UDOT SCReLU decomposition: edge cases, 100,000 randomized full-int16 weights, and 2,000 full-width vector sums matched exactly")
