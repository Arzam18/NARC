// Differential test for the AVX2 full-signed-int16 SCReLU output kernel.
#include <immintrin.h>

#include <array>
#include <cstdint>
#include <iostream>
#include <random>

using i16 = std::int16_t;
using i32 = std::int32_t;
using i64 = std::int64_t;

constexpr int QA = 255;
constexpr int H = 1024;

static i64 scalar_dot(const i16* us, const i16* them, const i16* w_us, const i16* w_them) {
    i64 total = 0;
    for (int side = 0; side < 2; ++side) {
        const i16* a = side ? them : us;
        const i16* w = side ? w_them : w_us;
        for (int i = 0; i < H; ++i) {
            const i32 x = a[i] < 0 ? 0 : (a[i] > QA ? QA : a[i]);
            total += i64(x * w[i]) * x;
        }
    }
    return total;
}

static i64 avx2_dot(const i16* us, const i16* them, const i16* w_us, const i16* w_them) {
    i64 total = 0;
    const __m128i zero = _mm_setzero_si128(), qa = _mm_set1_epi16(QA);
    for (int side = 0; side < 2; ++side) {
        const i16* a = side ? them : us;
        const i16* w = side ? w_them : w_us;
        __m256i sum_lo = _mm256_setzero_si256(), sum_hi = _mm256_setzero_si256();
        for (int i = 0; i < H; i += 8) {
            __m128i x16 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(a + i));
            const __m128i w16 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(w + i));
            x16 = _mm_min_epi16(_mm_max_epi16(x16, zero), qa);
            const __m256i x32 = _mm256_cvtepi16_epi32(x16);
            const __m256i w32 = _mm256_cvtepi16_epi32(w16);
            const __m256i product = _mm256_mullo_epi32(_mm256_mullo_epi32(x32, w32), x32);
            sum_lo = _mm256_add_epi64(sum_lo, _mm256_cvtepi32_epi64(_mm256_castsi256_si128(product)));
            sum_hi = _mm256_add_epi64(sum_hi, _mm256_cvtepi32_epi64(_mm256_extracti128_si256(product, 1)));
        }
        alignas(32) i64 low[4], high[4];
        _mm256_store_si256(reinterpret_cast<__m256i*>(low), sum_lo);
        _mm256_store_si256(reinterpret_cast<__m256i*>(high), sum_hi);
        for (i64 value : low) total += value;
        for (i64 value : high) total += value;
    }
    return total;
}

int main() {
    alignas(64) std::array<i16, H> us{}, them{}, w_us{}, w_them{};
    std::mt19937 rng(0x6A09E667u);
    std::uniform_int_distribution<int> values(-32768, 32767);

    constexpr std::array<i16, 12> edges = {
        -32768, -32767, -1024, -256, -128, -1, 0, 1, 127, 255, 256, 32767
    };
    for (std::size_t e = 0; e < edges.size(); ++e) {
        for (int i = 0; i < H; ++i) {
            us[i] = i16((i + int(e)) % 6 == 0 ? -1 : ((i + int(e)) % 6 == 1 ? 255 : values(rng)));
            them[i] = i16((i + int(e)) % 5 == 0 ? 0 : ((i + int(e)) % 5 == 1 ? 32767 : values(rng)));
            w_us[i] = edges[(std::size_t(i) + e) % edges.size()];
            w_them[i] = edges[(std::size_t(i) * 7 + e) % edges.size()];
        }
        const i64 expected = scalar_dot(us.data(), them.data(), w_us.data(), w_them.data());
        const i64 actual = avx2_dot(us.data(), them.data(), w_us.data(), w_them.data());
        if (expected != actual) {
            std::cerr << "AVX2 SCReLU edge case mismatch: " << expected << " != " << actual << '\n';
            return 1;
        }
    }

    for (int test = 0; test < 1000; ++test) {
        for (int i = 0; i < H; ++i) {
            us[i] = i16(values(rng));
            them[i] = i16(values(rng));
            w_us[i] = i16(values(rng));
            w_them[i] = i16(values(rng));
        }
        const i64 expected = scalar_dot(us.data(), them.data(), w_us.data(), w_them.data());
        const i64 actual = avx2_dot(us.data(), them.data(), w_us.data(), w_them.data());
        if (expected != actual) {
            std::cerr << "AVX2 SCReLU randomized mismatch at test " << test << ": "
                      << expected << " != " << actual << '\n';
            return 1;
        }
    }

    std::cout << "AVX2 full-int16 SCReLU: all edge cases and 1,000 randomized 1024-wide tests matched scalar exactly\n";
    return 0;
}
