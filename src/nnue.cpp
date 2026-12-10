// NARC Genesys - NNUE evaluation.
#include "nnue.h"

#include <cstring>
#include <fstream>
#include <new>
#include <type_traits>
#include <vector>

#if defined(__AVX2__)
#include <immintrin.h>
#elif defined(__aarch64__)
#include <arm_neon.h>
#endif

// The default network is embedded in the executable (NARC_NET is set by build.sh).
#ifndef NARC_NET
#define NARC_NET "networks/default.nnue"
#endif
#if defined(_WIN32)
#define NARC_RODATA ".section .rdata,\"dr\"\n"
#else
#define NARC_RODATA ".section .rodata\n"
#endif
asm(NARC_RODATA ".balign 64\n.global narc_net_data\nnarc_net_data:\n.incbin \"" NARC_NET
    "\"\n.global narc_net_end\nnarc_net_end:\n.byte 0\n.text\n");
extern "C" const unsigned char narc_net_data[];
extern "C" const unsigned char narc_net_end[];

namespace narc::nnue {

Network* network = nullptr;

namespace {

Network embedded_net, file_net;
std::string active_name = "<embedded>";

// Four king buckets over the perspective king square after mirroring files e-h onto a-d:
// rank 1 a/b and g/h corners, rank 1 centre, rank 2, ranks 3-8.
constexpr int KB4[64] = {0, 0, 1, 1, 1, 1, 0, 0, 2, 2, 2, 2, 2, 2, 2, 2,
                         3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3,
                         3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3,
                         3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3};

// Sixteen king buckets over the mirrored king square: every square of ranks 1 and 2, then file pairs (a-b, c-d)
// on rank 3, rank 4, ranks 5-6 and ranks 7-8.
constexpr int KB16[64] = { 0,  1,  2,  3,  3,  2,  1,  0,   4,  5,  6,  7,  7,  6,  5,  4,
                           8,  8,  9,  9,  9,  9,  8,  8,  10, 10, 11, 11, 11, 11, 10, 10,
                          12, 12, 13, 13, 13, 13, 12, 12,  12, 12, 13, 13, 13, 13, 12, 12,
                          14, 14, 15, 15, 15, 15, 14, 14,  14, 14, 15, 15, 15, 15, 14, 14};

constexpr bool supported_width(u32 h) { return h == 256 || h == 512 || h == 768 || h == 1024; }

// Calls f with the network width as a compile-time constant (std::integral_constant).
template <class F>
decltype(auto) by_width(int hidden, F&& f) {
    switch (hidden) {
    case 512: return f(std::integral_constant<int, 512>{});
    case 768: return f(std::integral_constant<int, 768>{});
    case 1024: return f(std::integral_constant<int, 1024>{});
    default: return f(std::integral_constant<int, 256>{});
    }
}

void free_pawn_lane(Network& net) {
    for (i16** p : {&net.pawn_w, &net.pl_out_w, &net.pl_pawn_out, &net.kp_w, &net.pl_kp_out, &net.draw_pawn,
                     &net.draw_kp})
        if (*p) ::operator delete[](*p, std::align_val_t(64)), *p = nullptr;
    net.pawn_units = 0;
    net.kp_units = 0;
}

i16* alloc16(size_t count) { return static_cast<i16*>(::operator new[](sizeof(i16) * count, std::align_val_t(64))); }

// DRNNUE07 Pawn-Lane (dev/pawnlane/pawnlane_nnue.py): Twin-Lane first layer, a pawn-structure lane and 32 output
// buckets (piece count x pawn formation); no hidden layers. DRNNUE08 Sentinel (dev/sentinel/sentinel_nnue.py, v8):
// the same plus a king-pawn lane and a draw head.
bool parse07(const unsigned char* data, size_t size, Network& net, std::string& error, bool v8) {
    auto u32_at = [&](size_t off) { u32 v; std::memcpy(&v, data + off, 4); return v; };
    const u32 inputs = u32_at(8), hidden = u32_at(12), buckets = u32_at(16), kb = u32_at(20);
    const u32 qa = u32_at(24), qb = u32_at(28), scale = u32_at(32), shared = u32_at(36);
    const u32 pu = u32_at(40), pf = u32_at(44), pc = u32_at(48);
    const u32 ku = v8 ? u32_at(52) : 0, kf = v8 ? u32_at(56) : 0;
    if (kb != 16 || inputs != 768 * kb || hidden != 1024 || shared % 256 != 0 || shared == 0 || shared >= hidden ||
        buckets != PL_BUCKETS || qa != QA || qb != QB || scale != SCALE || pf != PAWN_FEATURES || pc != PAWN_CLASSES ||
        pu == 0 || pu > MAX_PAWN_UNITS || pu % 16 != 0 ||
        (v8 && (kf != KP_FEATURES || ku == 0 || ku > MAX_KP_UNITS || ku % 16 != 0))) {
        error = v8 ? "unsupported DRNNUE08 network shape" : "unsupported DRNNUE07 network shape";
        return false;
    }
    const size_t h = hidden, sw = shared, kw = h - sw, header = v8 ? 60 : 52;
    const size_t pb = size_t(PL_BUCKETS) * 2;
    const size_t expect = header + 2 * 768 * sw + 2 * size_t(inputs) * kw + 2 * h + 2 * size_t(pf) * pu + 2 * pu +
                          2 * pb * h + 2 * pb * pu + 4 * PL_BUCKETS +
                          (v8 ? 2 * size_t(kf) * ku + 2 * ku + 2 * pb * ku + 2 * pb * pu + 2 * pb * ku + 4 * PL_BUCKETS : 0);
    if (size < expect) {
        error = "network file is truncated";
        return false;
    }
    for (i16** p : {&net.ft, &net.ft_shared})
        if (*p) ::operator delete[](*p, std::align_val_t(64)), *p = nullptr;
    if (net.w1) ::operator delete[](net.w1, std::align_val_t(64)), net.w1 = nullptr;
    free_pawn_lane(net);
    net.king_buckets = int(kb);
    net.inputs = int(inputs);
    net.hidden = int(hidden);
    net.shared = int(shared);
    net.l1 = net.l2 = net.threats = 0;
    size_t off = header;
    auto take = [&](i16* dst, size_t count) { std::memcpy(dst, data + off, 2 * count); off += 2 * count; };
    net.ft_shared = alloc16(768 * sw);
    take(net.ft_shared, 768 * sw);
    net.ft = alloc16(size_t(inputs) * kw);
    take(net.ft, size_t(inputs) * kw);
    std::memset(net.ft_bias, 0, sizeof(net.ft_bias));
    take(net.ft_bias, h);
    net.pawn_units = int(pu);
    net.pawn_w = alloc16(size_t(pf) * pu);
    take(net.pawn_w, size_t(pf) * pu);
    std::memset(net.pawn_b, 0, sizeof(net.pawn_b));
    take(net.pawn_b, pu);
    if (v8) {
        net.kp_units = int(ku);
        net.kp_w = alloc16(size_t(kf) * ku);
        take(net.kp_w, size_t(kf) * ku);
        std::memset(net.kp_b, 0, sizeof(net.kp_b));
        take(net.kp_b, ku);
    }
    net.pl_out_w = alloc16(pb * h);
    take(net.pl_out_w, pb * h);
    net.pl_pawn_out = alloc16(pb * pu);
    take(net.pl_pawn_out, pb * pu);
    if (v8) {
        net.pl_kp_out = alloc16(pb * ku);
        take(net.pl_kp_out, pb * ku);
    }
    std::memcpy(net.pl_out_b, data + off, 4 * PL_BUCKETS);
    off += 4 * PL_BUCKETS;
    if (v8) {
        net.draw_pawn = alloc16(pb * pu);
        take(net.draw_pawn, pb * pu);
        net.draw_kp = alloc16(pb * ku);
        take(net.draw_kp, pb * ku);
        std::memcpy(net.draw_b, data + off, 4 * PL_BUCKETS);
        for (const i16* t : {net.pl_kp_out, net.draw_pawn, net.draw_kp})
            for (size_t i = 0; i < pb * (t == net.draw_pawn ? pu : ku); i++)
                if (t[i] < -127 || t[i] > 127) {
                    error = "output weights out of range";
                    return false;
                }
    }
    for (size_t i = 0; i < size_t(PL_BUCKETS) * 2 * h; i++)   // the SCReLU kernel needs |w| <= 127
        if (net.pl_out_w[i] < -127 || net.pl_out_w[i] > 127) {
            error = "output weights out of range";
            return false;
        }
    for (size_t i = 0; i < size_t(PL_BUCKETS) * 2 * pu; i++)
        if (net.pl_pawn_out[i] < -127 || net.pl_pawn_out[i] > 127) {
            error = "output weights out of range";
            return false;
        }
    std::memset(net.out_w, 0, sizeof(net.out_w));   // the 8-bucket tables are not used by DRNNUE07
    std::memset(net.out_b, 0, sizeof(net.out_b));
    return true;
}

bool parse(const unsigned char* data, size_t size, Network& net, std::string& error) {
    if (size >= 52 && std::memcmp(data, "DRNNUE07", 8) == 0) return parse07(data, size, net, error, false);
    if (size >= 60 && std::memcmp(data, "DRNNUE08", 8) == 0) return parse07(data, size, net, error, true);
    free_pawn_lane(net);
    auto u32_at = [&](size_t off) { u32 v; std::memcpy(&v, data + off, 4); return v; };
    const bool threat = size >= 52 && std::memcmp(data, "DRNNUE06", 8) == 0;   // DRNNUE05 + threat inputs
    const bool tlh = threat || (size >= 48 && std::memcmp(data, "DRNNUE05", 8) == 0);
    const bool twin = tlh || (size >= 40 && std::memcmp(data, "DRNNUE04", 8) == 0);
    if (!twin && (size < 36 || std::memcmp(data, "DRNNUE03", 8) != 0)) {
        error = "not a DRNNUE03, DRNNUE04, DRNNUE05, DRNNUE06, DRNNUE07 or DRNNUE08 network";
        return false;
    }
    u32 inputs = u32_at(8), hidden = u32_at(12), buckets = u32_at(16), kb = u32_at(20);
    u32 qa = u32_at(24), qb = u32_at(28), scale = u32_at(32);
    const u32 shared = twin ? u32_at(36) : 0;   // Twin-Lane: width of the shared lane
    if (twin && ((shared == 0 && !tlh) || shared % 256 != 0 || shared >= hidden)) {
        error = "unsupported shared-lane width";
        return false;
    }
    const u32 l1 = tlh ? u32_at(40) : 0, l2 = tlh ? u32_at(44) : 0;   // DRNNUE05 hidden layers
    if (tlh && (l1 == 0 || l1 > MAX_L1 || l1 % 8 != 0 || l2 == 0 || l2 > MAX_L2)) {
        error = "unsupported hidden-layer sizes";
        return false;
    }
    const u32 nt = threat ? u32_at(48) : 0;   // DRNNUE06: threat inputs
    if (threat && (nt == 0 || nt > MAX_THREATS || nt % 4 != 0)) {
        error = "unsupported number of threat inputs";
        return false;
    }
    if ((kb != 4 && kb != 16 && kb != 64) || inputs != 768 * kb || !supported_width(hidden) ||
        buckets != OUTPUT_BUCKETS || qa != QA || qb != QB || scale != SCALE) {
        error = "unsupported network shape";
        return false;
    }
    const size_t h = hidden, sw = shared, kw = h - sw;   // total, shared-lane and king-lane widths
    const size_t hw = h + nt;                            // inputs of the first hidden layer
    const size_t header = threat ? 52 : tlh ? 48 : twin ? 40 : 36;
    const size_t mlp_bytes = tlh ? OUTPUT_BUCKETS * (size_t(l1) * hw + 4 * l1 + 2 * size_t(l2) * l1 + 4 * l2 +
                                                     2 * l2 + 4)
                                 : 0;
    size_t expect = header + 2 * 768 * sw + 2 * size_t(inputs) * kw + 2 * h + 2 * OUTPUT_BUCKETS * 2 * h +
                    4 * OUTPUT_BUCKETS + mlp_bytes;
    if (size < expect) {
        error = "network file is truncated";
        return false;
    }
    if (net.ft) ::operator delete[](net.ft, std::align_val_t(64));
    if (net.ft_shared) ::operator delete[](net.ft_shared, std::align_val_t(64));
    if (net.w1) ::operator delete[](net.w1, std::align_val_t(64));
    net.ft_shared = nullptr;
    net.w1 = nullptr;
    net.king_buckets = int(kb);
    net.inputs = int(inputs);
    net.hidden = int(hidden);
    net.shared = int(shared);
    net.l1 = int(l1);
    net.l2 = int(l2);
    net.threats = int(nt);
    size_t off = header;
    if (sw) {
        net.ft_shared = static_cast<i16*>(::operator new[](sizeof(i16) * 768 * sw, std::align_val_t(64)));
        std::memcpy(net.ft_shared, data + off, 2 * 768 * sw);
        off += 2 * 768 * sw;
    }
    net.ft = static_cast<i16*>(::operator new[](sizeof(i16) * size_t(inputs) * kw, std::align_val_t(64)));
    std::memcpy(net.ft, data + off, 2 * size_t(inputs) * kw);
    off += 2 * size_t(inputs) * kw;
    std::memset(net.ft_bias, 0, sizeof(net.ft_bias));
    std::memcpy(net.ft_bias, data + off, 2 * h);
    off += 2 * h;
    std::memset(net.out_w, 0, sizeof(net.out_w));
    for (int b = 0; b < OUTPUT_BUCKETS; b++)
        for (int side = 0; side < 2; side++, off += 2 * h) std::memcpy(net.out_w[b][side], data + off, 2 * h);
    std::memcpy(net.out_b, data + off, 4 * OUTPUT_BUCKETS);
    off += 4 * OUTPUT_BUCKETS;
    if (!tlh) return true;
    // DRNNUE05 MLP: every weight within +-127. w1 is stored i8 [bucket][L1][hidden] and kept transposed in groups of
    // four inputs, [bucket][hidden / 4][L1][4], for the sparse kernel (one group = 4 bytes per neuron).
    auto in_range = [](const unsigned char* p, size_t count) {
        for (size_t i = 0; i < count; i++) {
            i16 v;
            std::memcpy(&v, p + 2 * i, 2);
            if (v < -127 || v > 127) return false;
        }
        return true;
    };
    const size_t w1_count = size_t(OUTPUT_BUCKETS) * l1 * hw;
    net.w1 = static_cast<i8*>(::operator new[](w1_count, std::align_val_t(64)));
    for (size_t i = 0; i < w1_count; i++)
        if (i8(data[off + i]) == -128) {
            error = "hidden-layer weights out of range";
            return false;
        }
    for (int b = 0; b < OUTPUT_BUCKETS; b++)
        for (u32 j = 0; j < l1; j++)
            for (size_t i = 0; i < hw; i++)
                net.w1[((size_t(b) * (hw / 4) + i / 4) * l1 + j) * 4 + i % 4] =
                    i8(data[off + (size_t(b) * l1 + j) * hw + i]);
    off += w1_count;
    std::memset(net.b1, 0, sizeof(net.b1));
    std::memset(net.w2, 0, sizeof(net.w2));
    std::memset(net.b2, 0, sizeof(net.b2));
    std::memset(net.w3, 0, sizeof(net.w3));
    for (int b = 0; b < OUTPUT_BUCKETS; b++, off += 4 * l1) std::memcpy(net.b1[b], data + off, 4 * l1);
    if (!in_range(data + off, size_t(OUTPUT_BUCKETS) * l2 * l1) ||
        !in_range(data + off + 2 * OUTPUT_BUCKETS * l2 * l1 + 4 * OUTPUT_BUCKETS * l2, size_t(OUTPUT_BUCKETS) * l2)) {
        error = "hidden-layer weights out of range";
        return false;
    }
    for (int b = 0; b < OUTPUT_BUCKETS; b++)
        for (u32 j = 0; j < l2; j++, off += 2 * l1) std::memcpy(net.w2[b][j], data + off, 2 * l1);
    for (int b = 0; b < OUTPUT_BUCKETS; b++, off += 4 * l2) std::memcpy(net.b2[b], data + off, 4 * l2);
    for (int b = 0; b < OUTPUT_BUCKETS; b++, off += 2 * l2) std::memcpy(net.w3[b], data + off, 2 * l2);
    std::memcpy(net.b3, data + off, 4 * OUTPUT_BUCKETS);
    for (int b = 0; b < OUTPUT_BUCKETS; b++) {
        for (u32 j = 0; j < l1; j++)
            for (u32 m = 0; m < l2; m++) net.w2p[b][j / 2][m][j % 2] = net.w2[b][m][j];
        for (u32 m = 0; m < l2; m++) net.w3i[b][m] = net.w3[b][m];
    }
    return true;
}

// Bucket key of a perspective: which feature block and whether files are mirrored.
struct View {
    int key;     // cache slot
    int base;    // first feature of the block
    int flip;    // square transform: xor 56 for Black, xor 7 when mirrored
};

inline View view_of(const Network& net, Color persp, int king_sq) {
    const int flip = 56 * persp;
    const int rel = king_sq ^ flip;
    if (net.king_buckets == 64) return {rel, rel * 768, flip};
    const int mirror = (rel & 7) >= 4 ? 7 : 0;
    const int bucket = (net.king_buckets == 4 ? KB4 : KB16)[rel ^ mirror];
    return {bucket * 2 + (mirror ? 1 : 0), bucket * 768, flip ^ mirror};
}

// One feature's first-layer weights: the shared-lane part (hidden units 0..S-1; unused when S = 0) and the
// king-lane part (units S..H-1).
struct Row {
    const i16* s;
    const i16* k;
};

inline Row row_of(const Network& net, const View& v, Color persp, Piece p, int sq) {
    const int local = (color_of(p) != persp ? 384 : 0) + type_of(p) * 64 + (sq ^ v.flip);
    return {net.ft_shared ? net.ft_shared + size_t(local) * net.shared : nullptr,
            net.ft + size_t(v.base + local) * (net.hidden - net.shared)};
}

template <int H>
inline void add_row(i16* acc, const Row& row, int S) {
#if defined(__aarch64__)
    // The shared and king lanes are 256-unit aligned; process both as wrapping int16 vectors.
    for (int i = 0; i < S; i += 8)
        vst1q_s16(acc + i, vaddq_s16(vld1q_s16(acc + i), vld1q_s16(row.s + i)));
    for (int i = S; i < H; i += 8)
        vst1q_s16(acc + i, vaddq_s16(vld1q_s16(acc + i), vld1q_s16(row.k + i - S)));
#else
    for (int i = 0; i < S; i++) acc[i] += row.s[i];
    for (int i = S; i < H; i++) acc[i] += row.k[i - S];
#endif
}

// dst = src + sum(adds) - sum(subs) in one pass (and the same into dst2 when given). With AVX2 the vector is
// processed in tiles of 256 values held in the 16 ymm registers, so src is read and dst written once whatever the
// number of rows. i16 arithmetic wraps the same way in both paths, so the results are identical.
// S is the shared-lane width (a multiple of the tile, 0 without a shared lane): tiles below S read the rows'
// shared part, the others their king part.
template <int H>
inline void update(i16* dst, i16* dst2, const i16* src, const Row* adds, int na, const Row* subs, int ns, int S) {
#if defined(__AVX2__)
    constexpr int REGS = 16, TILE = REGS * 16;
    static_assert(H % TILE == 0, "the width must be a multiple of the register tile");
    for (int t = 0; t < H; t += TILE) {
        __m256i r[REGS];
        for (int k = 0; k < REGS; k++) r[k] = _mm256_load_si256(reinterpret_cast<const __m256i*>(src + t) + k);
        for (int a = 0; a < na; a++) {
            const __m256i* row = reinterpret_cast<const __m256i*>(t < S ? adds[a].s + t : adds[a].k + (t - S));
            for (int k = 0; k < REGS; k++) r[k] = _mm256_add_epi16(r[k], _mm256_load_si256(row + k));
        }
        for (int s = 0; s < ns; s++) {
            const __m256i* row = reinterpret_cast<const __m256i*>(t < S ? subs[s].s + t : subs[s].k + (t - S));
            for (int k = 0; k < REGS; k++) r[k] = _mm256_sub_epi16(r[k], _mm256_load_si256(row + k));
        }
        for (int k = 0; k < REGS; k++) _mm256_store_si256(reinterpret_cast<__m256i*>(dst + t) + k, r[k]);
        if (dst2)
            for (int k = 0; k < REGS; k++) _mm256_store_si256(reinterpret_cast<__m256i*>(dst2 + t) + k, r[k]);
    }
#elif defined(__aarch64__)
    // Exact wrapping int16 arithmetic; shared-lane boundary S is a multiple of 256.
    for (int i = 0; i < H; i += 8) {
        int16x8_t value = vld1q_s16(src + i);
        for (int a = 0; a < na; a++) {
            const i16* row = i < S ? adds[a].s + i : adds[a].k + (i - S);
            value = vaddq_s16(value, vld1q_s16(row));
        }
        for (int sub = 0; sub < ns; sub++) {
            const i16* row = i < S ? subs[sub].s + i : subs[sub].k + (i - S);
            value = vsubq_s16(value, vld1q_s16(row));
        }
        vst1q_s16(dst + i, value);
        if (dst2) vst1q_s16(dst2 + i, value);
    }
#else
    if (dst != src) std::memcpy(dst, src, sizeof(i16) * H);
    for (int a = 0; a < na; a++) {
        for (int i = 0; i < S; i++) dst[i] += adds[a].s[i];
        for (int i = S; i < H; i++) dst[i] += adds[a].k[i - S];
    }
    for (int s = 0; s < ns; s++) {
        for (int i = 0; i < S; i++) dst[i] -= subs[s].s[i];
        for (int i = S; i < H; i++) dst[i] -= subs[s].k[i - S];
    }
    if (dst2) std::memcpy(dst2, dst, sizeof(i16) * H);
#endif
}

// Sum over both perspectives of clamp(acc, 0, QA)^2 * w, exactly. Per-lane i32 sums are bounded: within one
// perspective each lane adds H / 8 products of at most 255 * 255 * 127 (128 products, 1.06e9, at H = 1024), below
// 2^31; each perspective's lanes are folded into the i64 total separately.
template <int H>
inline i64 screlu_dot(const i16* us, const i16* them, const i16* w_us, const i16* w_them) {
    static_assert(H % 16 == 0 && H <= 1024, "the i32 lane sums are proven only up to 1024");
    i64 total = 0;
#if defined(__AVX2__)
    const __m256i zero = _mm256_setzero_si256(), qa = _mm256_set1_epi16(QA);
    for (int side = 0; side < 2; side++) {
        const i16* a = side ? them : us;
        const i16* w = side ? w_them : w_us;
        __m256i sum = _mm256_setzero_si256(), sum2 = _mm256_setzero_si256();   // two chains, 32 values a step
        for (int i = 0; i < H; i += 32) {
            __m256i x = _mm256_load_si256(reinterpret_cast<const __m256i*>(a + i));
            __m256i y = _mm256_load_si256(reinterpret_cast<const __m256i*>(a + i + 16));
            x = _mm256_min_epi16(_mm256_max_epi16(x, zero), qa);
            y = _mm256_min_epi16(_mm256_max_epi16(y, zero), qa);
            __m256i wx = _mm256_mullo_epi16(x, _mm256_load_si256(reinterpret_cast<const __m256i*>(w + i)));
            __m256i wy = _mm256_mullo_epi16(y, _mm256_load_si256(reinterpret_cast<const __m256i*>(w + i + 16)));
            sum = _mm256_add_epi32(sum, _mm256_madd_epi16(wx, x));
            sum2 = _mm256_add_epi32(sum2, _mm256_madd_epi16(wy, y));
        }
        sum = _mm256_add_epi32(sum, sum2);
        alignas(32) i32 lanes[8];
        _mm256_store_si256(reinterpret_cast<__m256i*>(lanes), sum);
        for (i32 l : lanes) total += l;
    }
#elif defined(__aarch64__) && defined(__ARM_FEATURE_DOTPROD)
    // Exact UDOT decomposition for clamp(acc, 0, 255)^2 * signed_i16_weight.
    // Split x^2 into two unsigned bytes and each i16 weight into an unsigned low byte
    // plus a signed high byte. Bias the signed high byte by 128 for UDOT, then subtract
    // the exact 128*sum(activation-byte) correction. No model weight is quantized.
    const int16x8_t zero = vdupq_n_s16(0), qa = vdupq_n_s16(QA);
    for (int side = 0; side < 2; side++) {
        const i16* a = side ? them : us;
        const i16* w = side ? w_them : w_us;
        uint32x4_t dot00 = vdupq_n_u32(0), dot10 = vdupq_n_u32(0);
        uint32x4_t dot01 = vdupq_n_u32(0), dot11 = vdupq_n_u32(0);
        uint16x8_t sum_a_lo = vdupq_n_u16(0), sum_a_hi = vdupq_n_u16(0);
        for (int i = 0; i < H; i += 16) {
            const int16x8_t x0 = vminq_s16(vmaxq_s16(vld1q_s16(a + i), zero), qa);
            const int16x8_t x1 = vminq_s16(vmaxq_s16(vld1q_s16(a + i + 8), zero), qa);
            const uint16x8_t sq0 = vmulq_u16(vreinterpretq_u16_s16(x0), vreinterpretq_u16_s16(x0));
            const uint16x8_t sq1 = vmulq_u16(vreinterpretq_u16_s16(x1), vreinterpretq_u16_s16(x1));
            const uint8x16_t a_lo = vcombine_u8(vmovn_u16(sq0), vmovn_u16(sq1));
            const uint8x16_t a_hi = vcombine_u8(vshrn_n_u16(sq0, 8), vshrn_n_u16(sq1, 8));

            const int16x8_t w0 = vld1q_s16(w + i), w1 = vld1q_s16(w + i + 8);
            const uint8x16_t w_lo = vcombine_u8(vmovn_u16(vreinterpretq_u16_s16(w0)),
                                                vmovn_u16(vreinterpretq_u16_s16(w1)));
            const int8x8_t whi0 = vmovn_s16(vshrq_n_s16(w0, 8));
            const int8x8_t whi1 = vmovn_s16(vshrq_n_s16(w1, 8));
            const uint8x16_t w_hi_bias = vcombine_u8(
                vadd_u8(vreinterpret_u8_s8(whi0), vdup_n_u8(128)),
                vadd_u8(vreinterpret_u8_s8(whi1), vdup_n_u8(128)));

            dot00 = vdotq_u32(dot00, a_lo, w_lo);
            dot10 = vdotq_u32(dot10, a_hi, w_lo);
            dot01 = vdotq_u32(dot01, a_lo, w_hi_bias);
            dot11 = vdotq_u32(dot11, a_hi, w_hi_bias);
            sum_a_lo = vpadalq_u8(sum_a_lo, a_lo);
            sum_a_hi = vpadalq_u8(sum_a_hi, a_hi);
        }
        const i64 s00 = vaddvq_u32(dot00), s10 = vaddvq_u32(dot10);
        const i64 s01 = vaddvq_u32(dot01), s11 = vaddvq_u32(dot11);
        const i64 a_lo_sum = vaddlvq_u16(sum_a_lo), a_hi_sum = vaddlvq_u16(sum_a_hi);
        total += s00 + 256 * s10 + 256 * (s01 - 128 * a_lo_sum) +
                 65536 * (s11 - 128 * a_hi_sum);
    }
#elif defined(__aarch64__)
    // Exact 16-bit-weight SCReLU dot product for the baseline NEON build. Keep x*w in
    // signed i32, widen each product to i64 before accumulation, and never narrow weights.
    const int16x8_t zero = vdupq_n_s16(0);
    const int16x8_t qa = vdupq_n_s16(QA);
    int64x2_t sum0 = vdupq_n_s64(0), sum1 = vdupq_n_s64(0);
    int64x2_t sum2 = vdupq_n_s64(0), sum3 = vdupq_n_s64(0);
    for (int side = 0; side < 2; side++) {
        const i16* a = side ? them : us;
        const i16* w = side ? w_them : w_us;
        for (int i = 0; i < H; i += 8) {
            const int16x8_t x = vminq_s16(vmaxq_s16(vld1q_s16(a + i), zero), qa);
            const int16x8_t weight = vld1q_s16(w + i);
            int32x4_t lo = vmull_s16(vget_low_s16(x), vget_low_s16(weight));
            int32x4_t hi = vmull_s16(vget_high_s16(x), vget_high_s16(weight));
            lo = vmulq_s32(lo, vmovl_s16(vget_low_s16(x)));
            hi = vmulq_s32(hi, vmovl_s16(vget_high_s16(x)));
            sum0 = vaddq_s64(sum0, vmovl_s32(vget_low_s32(lo)));
            sum1 = vaddq_s64(sum1, vmovl_s32(vget_high_s32(lo)));
            sum2 = vaddq_s64(sum2, vmovl_s32(vget_low_s32(hi)));
            sum3 = vaddq_s64(sum3, vmovl_s32(vget_high_s32(hi)));
        }
    }
    const int64x2_t sums = vaddq_s64(vaddq_s64(sum0, sum1), vaddq_s64(sum2, sum3));
    total = vgetq_lane_s64(sums, 0) + vgetq_lane_s64(sums, 1);
#else
    for (int side = 0; side < 2; side++) {
        const i16* a = side ? them : us;
        const i16* w = side ? w_them : w_us;
        for (int i = 0; i < H; i++) {
            i32 x = a[i] < 0 ? 0 : a[i] > QA ? QA : a[i];
            total += i64(x * w[i]) * x;
        }
    }
#endif
    return total;
}

// DRNNUE06 threat inputs (dev/tlh/threats.py, which the trainer uses): for the side to move, then the other side,
// own pieces P-Q attacked by the opponent; the same not defended; own N-Q attacked by a lower-valued opponent piece
// (N, B: pawn; R: P, N, B; Q: P, N, B, R); squares next to the own king attacked by the opponent, and attacked twice.
// Pseudo-attacks (sliders stop at the first occupied square, included). Bytes: min(n, 3) * 42, king ring min(n, 7) * 18.
inline void threat_inputs(const Position& pos, u8* t) {
    const Bitboard occ = pos.pieces();
    Bitboard by[2][6] = {}, all[2], two[2];
    for (Color c : {WHITE, BLACK}) {
        const Bitboard pawns = pos.pieces(c, PAWN);
        const Bitboard a = c == WHITE ? shift<7>(pawns) : shift<-7>(pawns);
        const Bitboard b = c == WHITE ? shift<9>(pawns) : shift<-9>(pawns);
        by[c][PAWN] = a | b;
        all[c] = a | b;
        two[c] = a & b;
        for (PieceType pt : {KNIGHT, BISHOP, ROOK, QUEEN, KING})
            for (Bitboard bb = pos.pieces(c, pt); bb;) {
                const Bitboard att = attacks_of(pt, pop_lsb(bb), occ);
                two[c] |= all[c] & att;
                all[c] |= att;
                by[c][pt] |= att;
            }
    }
    const Color stm = pos.side_to_move();
    for (int rel = 0; rel < 2; rel++) {
        const Color side = rel ? ~stm : stm, opp = ~side;
        u8* f = t + 16 * rel;
        auto clip3 = [](int n) { return u8(std::min(n, 3) * 42); };
        const PieceType types[5] = {PAWN, KNIGHT, BISHOP, ROOK, QUEEN};
        for (int k = 0; k < 5; k++) {
            const Bitboard own = pos.pieces(side, types[k]);
            f[k] = clip3(popcount(own & all[opp]));
            f[5 + k] = clip3(popcount(own & all[opp] & ~all[side]));
        }
        const Bitboard minor = by[opp][PAWN], rook = minor | by[opp][KNIGHT] | by[opp][BISHOP];
        f[10] = clip3(popcount(pos.pieces(side, KNIGHT) & minor));
        f[11] = clip3(popcount(pos.pieces(side, BISHOP) & minor));
        f[12] = clip3(popcount(pos.pieces(side, ROOK) & rook));
        f[13] = clip3(popcount(pos.pieces(side, QUEEN) & (rook | by[opp][ROOK])));
        const Bitboard ring = KING_ATTACKS[pos.king_square(side)];
        f[14] = u8(std::min(popcount(ring & all[opp]), 7) * 18);
        f[15] = u8(std::min(popcount(ring & two[opp]), 7) * 18);
    }
}

// DRNNUE05: the hidden layers' contribution to the output (units of QA * QB, like out_b). Integer-exact: x <= 127
// and |w1| <= 127, so a u8 x i8 pair sum is at most 2 * 127 * 127 = 32258 (no i16 saturation in maddubs) and a
// neuron's i32 sum at most 1024 * 127 * 127; summation order cannot change the result.
template <int H>
inline i64 mlp(const Network& net, int bucket, const i16* us, const i16* them, const u8* threats) {
    constexpr int HALF = H / 2, GROUPS = H / 4;
    const int L1 = net.l1, L2 = net.l2, T = net.threats, ALL = GROUPS + T / 4;   // DRNNUE06: threat bytes follow
    alignas(64) u8 x[H + MAX_THREATS];
    i32 h1[MAX_L1], h2[MAX_L2];
    const i8* w1 = net.w1 + size_t(bucket) * ALL * L1 * 4;   // [group][L1][4]
    for (int i = 0; i < T; i++) x[H + i] = threats[i];
#if defined(__AVX2__)
    const __m256i zero = _mm256_setzero_si256(), qa = _mm256_set1_epi16(QA);
    for (int side = 0; side < 2; side++) {   // x = (c[i] * c[i + HALF]) >> 9: the product < 65536 fits u16
        const i16* a = side ? them : us;
        for (int i = 0; i < HALF; i += 32) {
            __m256i p[2];
            for (int k = 0; k < 2; k++) {
                __m256i lo = _mm256_load_si256(reinterpret_cast<const __m256i*>(a + i + 16 * k));
                __m256i hi = _mm256_load_si256(reinterpret_cast<const __m256i*>(a + HALF + i + 16 * k));
                lo = _mm256_min_epi16(_mm256_max_epi16(lo, zero), qa);
                hi = _mm256_min_epi16(_mm256_max_epi16(hi, zero), qa);
                p[k] = _mm256_srli_epi16(_mm256_mullo_epi16(lo, hi), 9);
            }
            // pack to bytes (values <= 127, so the signed-saturating pack is exact); undo the lane interleave
            const __m256i packed = _mm256_permute4x64_epi64(_mm256_packs_epi16(p[0], p[1]), 0b11011000);
            _mm256_store_si256(reinterpret_cast<__m256i*>(x + side * HALF + i), packed);
        }
    }
    // sparse layer 1: only groups of four inputs with a nonzero byte contribute
    u16 nnz[GROUPS + MAX_THREATS / 4];
    int count = 0;
    for (int g = 0; g < GROUPS; g += 8) {
        const __m256i v = _mm256_load_si256(reinterpret_cast<const __m256i*>(x + 4 * g));
        unsigned mask = unsigned(_mm256_movemask_ps(_mm256_castsi256_ps(_mm256_cmpgt_epi32(v, zero))));
        mask |= unsigned(_mm256_movemask_ps(_mm256_castsi256_ps(_mm256_cmpgt_epi32(zero, v))));   // any nonzero
        while (mask) {
            nnz[count++] = u16(g + __builtin_ctz(mask));
            mask &= mask - 1;
        }
    }
    for (int g = GROUPS; g < ALL; g++) {
        u32 group;
        std::memcpy(&group, x + 4 * g, 4);
        if (group) nnz[count++] = u16(g);
    }
    const __m256i ones = _mm256_set1_epi16(1);
    __m256i acc[MAX_L1 / 8];
    for (int k = 0; k < L1 / 8; k++) acc[k] = _mm256_setzero_si256();
    i32 group;
    for (int n = 0; n < count; n++) {
        std::memcpy(&group, x + 4 * nnz[n], 4);
        const __m256i v = _mm256_set1_epi32(group);
        const i8* w = w1 + size_t(nnz[n]) * L1 * 4;
        for (int k = 0; k < L1 / 8; k++) {   // lane l of accumulator k is neuron 8k + l
            const __m256i wk = _mm256_load_si256(reinterpret_cast<const __m256i*>(w + 32 * k));
            acc[k] = _mm256_add_epi32(acc[k], _mm256_madd_epi16(_mm256_maddubs_epi16(v, wk), ones));
        }
    }
    for (int k = 0; k < L1 / 8; k++) _mm256_storeu_si256(reinterpret_cast<__m256i*>(h1 + 8 * k), acc[k]);
#else
    for (int side = 0; side < 2; side++) {
        const i16* a = side ? them : us;
        for (int i = 0; i < HALF; i++) {
            const i32 lo = a[i] < 0 ? 0 : a[i] > QA ? QA : a[i];
            const i32 hi = a[HALF + i] < 0 ? 0 : a[HALF + i] > QA ? QA : a[HALF + i];
            x[side * HALF + i] = u8((lo * hi) >> 9);
        }
    }
    for (int j = 0; j < L1; j++) h1[j] = 0;
    for (int g = 0; g < ALL; g++)
        for (int j = 0; j < L1; j++)
            for (int t = 0; t < 4; t++) h1[j] += i32(x[4 * g + t]) * w1[(size_t(g) * L1 + j) * 4 + t];
#endif
    auto crelu = [](i32 v) { v >>= 6; return v < 0 ? 0 : v > 255 ? 255 : v; };   // arithmetic shift: floor
    for (int j = 0; j < L1; j++) h1[j] = crelu(h1[j] + net.b1[bucket][j]);
    for (int m = 0; m < L2; m++) {
        i32 sum = net.b2[bucket][m];
        for (int j = 0; j < L1; j++) sum += h1[j] * net.w2[bucket][m][j];
        h2[m] = crelu(sum);
    }
    i64 out = net.b3[bucket];
    for (int m = 0; m < L2; m++) out += i64(h2[m]) * net.w3[bucket][m];
    return out;
}

#if defined(__AVX2__)
// For each 8-bit mask, the positions of its set bits (padded with zeros): branchless nonzero-index extraction.
struct NnzTable {
    alignas(16) u16 idx[256][8];
    NnzTable() {
        for (int m = 0; m < 256; m++) {
            int k = 0;
            for (int b = 0; b < 8; b++)
                if (m >> b & 1) idx[m][k++] = u16(b);
            while (k < 8) idx[m][k++] = 0;
        }
    }
};
const NnzTable NNZ_TABLE;

// The DRNNUE05 kernel for the trained shape (L1 = 16, L2 = 32), every layer in AVX2. Same integer results as mlp().
// It also computes the linear SCReLU output (screlu_dot) in the same pass over the accumulators, so each value is
// loaded and clamped once; `linear` receives that sum. Exact: per side, each of the four i32 chains adds H / 32
// products c * c * w <= 255 * 255 * 127 per lane (<= 2.7e8 for H = 1024), so their sum stays below 2^31.
template <int H>
inline i64 mlp16x32(const Network& net, int bucket, const i16* us, const i16* them, const u8* threats,
                    i64& linear) {
    static_assert(H % 64 == 0 && H <= 1024, "the i32 chain sums are proven only up to 1024");
    constexpr int HALF = H / 2, GROUPS = H / 4, L1 = 16;   // L2 = 32: the four registers t[0..3]
    const int T = net.threats, ALL = GROUPS + T / 4;       // DRNNUE06: threat bytes follow the products
    alignas(64) u8 x[H + MAX_THREATS];
    alignas(16) u16 nnz[GROUPS + 8 + MAX_THREATS / 4];   // + 8: each step stores 8 indices, of which popcount(mask) are kept
    int count = 0;
    const __m256i zero = _mm256_setzero_si256(), qa = _mm256_set1_epi16(QA);
    linear = 0;
    for (int side = 0; side < 2; side++) {   // pairwise products, and the nonzero groups of four found in the same pass
        const i16* a = side ? them : us;
        const i16* w = net.out_w[bucket][side];     // linear output weights of this perspective
        __m256i lin[4] = {zero, zero, zero, zero};  // SCReLU dot product, four chains
        for (int i = 0; i < HALF; i += 32) {
            __m256i p[2];
            for (int k = 0; k < 2; k++) {
                __m256i lo = _mm256_load_si256(reinterpret_cast<const __m256i*>(a + i + 16 * k));
                __m256i hi = _mm256_load_si256(reinterpret_cast<const __m256i*>(a + HALF + i + 16 * k));
                lo = _mm256_min_epi16(_mm256_max_epi16(lo, zero), qa);
                hi = _mm256_min_epi16(_mm256_max_epi16(hi, zero), qa);
                p[k] = _mm256_srli_epi16(_mm256_mullo_epi16(lo, hi), 9);
                const __m256i wl = _mm256_load_si256(reinterpret_cast<const __m256i*>(w + i + 16 * k));
                const __m256i wh = _mm256_load_si256(reinterpret_cast<const __m256i*>(w + HALF + i + 16 * k));
                lin[k] = _mm256_add_epi32(lin[k], _mm256_madd_epi16(_mm256_mullo_epi16(lo, wl), lo));
                lin[2 + k] = _mm256_add_epi32(lin[2 + k], _mm256_madd_epi16(_mm256_mullo_epi16(hi, wh), hi));
            }
            const __m256i packed = _mm256_permute4x64_epi64(_mm256_packs_epi16(p[0], p[1]), 0b11011000);
            _mm256_store_si256(reinterpret_cast<__m256i*>(x + side * HALF + i), packed);
            // branchless: the 8-bit mask of nonzero groups selects their indices from a table (as in Stockfish)
            const unsigned mask = unsigned(_mm256_movemask_ps(_mm256_castsi256_ps(_mm256_cmpgt_epi32(packed, zero))));
            const __m128i base = _mm_set1_epi16(i16((side * HALF + i) / 4));
            _mm_storeu_si128(reinterpret_cast<__m128i*>(nnz + count),
                             _mm_add_epi16(base, _mm_load_si128(reinterpret_cast<const __m128i*>(NNZ_TABLE.idx[mask]))));
            count += __builtin_popcount(mask);
        }
        const __m256i s = _mm256_add_epi32(_mm256_add_epi32(lin[0], lin[1]), _mm256_add_epi32(lin[2], lin[3]));
        alignas(32) i32 lanes[8];
        _mm256_store_si256(reinterpret_cast<__m256i*>(lanes), s);
        for (i32 l : lanes) linear += l;
    }
    for (int g = GROUPS; g < ALL; g++) {
        u32 group;
        std::memcpy(&group, threats + 4 * (g - GROUPS), 4);
        std::memcpy(x + 4 * g, &group, 4);
        if (group) nnz[count++] = u16(g);
    }
    const i8* w1 = net.w1 + size_t(bucket) * ALL * L1 * 4;
    const __m256i ones = _mm256_set1_epi16(1);
    __m256i s0 = _mm256_setzero_si256(), s1 = _mm256_setzero_si256();   // neurons 0-7, 8-15
    __m256i s2 = _mm256_setzero_si256(), s3 = _mm256_setzero_si256();   // the same for odd entries (two chains)
    int n = 0;
    for (; n + 1 < count; n += 2) {
        i32 ga, gb;
        std::memcpy(&ga, x + 4 * nnz[n], 4);
        std::memcpy(&gb, x + 4 * nnz[n + 1], 4);
        const __m256i va = _mm256_set1_epi32(ga), vb = _mm256_set1_epi32(gb);
        const __m256i* wa = reinterpret_cast<const __m256i*>(w1 + size_t(nnz[n]) * L1 * 4);
        const __m256i* wb = reinterpret_cast<const __m256i*>(w1 + size_t(nnz[n + 1]) * L1 * 4);
        s0 = _mm256_add_epi32(s0, _mm256_madd_epi16(_mm256_maddubs_epi16(va, _mm256_load_si256(wa)), ones));
        s1 = _mm256_add_epi32(s1, _mm256_madd_epi16(_mm256_maddubs_epi16(va, _mm256_load_si256(wa + 1)), ones));
        s2 = _mm256_add_epi32(s2, _mm256_madd_epi16(_mm256_maddubs_epi16(vb, _mm256_load_si256(wb)), ones));
        s3 = _mm256_add_epi32(s3, _mm256_madd_epi16(_mm256_maddubs_epi16(vb, _mm256_load_si256(wb + 1)), ones));
    }
    if (n < count) {
        i32 g;
        std::memcpy(&g, x + 4 * nnz[n], 4);
        const __m256i v = _mm256_set1_epi32(g);
        const __m256i* w = reinterpret_cast<const __m256i*>(w1 + size_t(nnz[n]) * L1 * 4);
        s0 = _mm256_add_epi32(s0, _mm256_madd_epi16(_mm256_maddubs_epi16(v, _mm256_load_si256(w)), ones));
        s1 = _mm256_add_epi32(s1, _mm256_madd_epi16(_mm256_maddubs_epi16(v, _mm256_load_si256(w + 1)), ones));
    }
    s0 = _mm256_add_epi32(s0, s2);
    s1 = _mm256_add_epi32(s1, s3);
    const __m256i c255 = _mm256_set1_epi32(255);
    auto crelu = [&](__m256i v) { return _mm256_min_epi32(_mm256_max_epi32(_mm256_srai_epi32(v, 6), zero), c255); };
    s0 = crelu(_mm256_add_epi32(s0, _mm256_loadu_si256(reinterpret_cast<const __m256i*>(net.b1[bucket]))));
    s1 = crelu(_mm256_add_epi32(s1, _mm256_loadu_si256(reinterpret_cast<const __m256i*>(net.b1[bucket] + 8))));
    // h1 as 16 i16 in neuron order, read back as 8 pairs
    alignas(32) i32 pairs[8];
    _mm256_store_si256(reinterpret_cast<__m256i*>(pairs), _mm256_permute4x64_epi64(_mm256_packs_epi32(s0, s1), 0b11011000));
    __m256i t[4] = {_mm256_loadu_si256(reinterpret_cast<const __m256i*>(net.b2[bucket])),
                    _mm256_loadu_si256(reinterpret_cast<const __m256i*>(net.b2[bucket] + 8)),
                    _mm256_loadu_si256(reinterpret_cast<const __m256i*>(net.b2[bucket] + 16)),
                    _mm256_loadu_si256(reinterpret_cast<const __m256i*>(net.b2[bucket] + 24))};
    for (int pr = 0; pr < L1 / 2; pr++) {   // h1[2pr] * w2[m][2pr] + h1[2pr+1] * w2[m][2pr+1] for 8 outputs per register
        const __m256i v = _mm256_set1_epi32(pairs[pr]);
        const __m256i* w = reinterpret_cast<const __m256i*>(net.w2p[bucket][pr]);
        for (int k = 0; k < 4; k++) t[k] = _mm256_add_epi32(t[k], _mm256_madd_epi16(v, _mm256_load_si256(w + k)));
    }
    __m256i sum = _mm256_setzero_si256();
    for (int k = 0; k < 4; k++)
        sum = _mm256_add_epi32(sum, _mm256_mullo_epi32(crelu(t[k]), _mm256_load_si256(reinterpret_cast<const __m256i*>(
                                                                              net.w3i[bucket] + 8 * k))));
    alignas(32) i32 lanes[8];
    _mm256_store_si256(reinterpret_cast<__m256i*>(lanes), sum);
    i64 out = net.b3[bucket];
    for (i32 l : lanes) out += l;
    return out;
}
#endif

// DRNNUE07 pawn-structure features (dev/pawnlane/pawns.py), for pawns seen from one side: `own` moves up (towards
// rank 8), `opp` down. Index 128 * kind + 64 * owner + square; kinds pawn, passed, isolated, doubled, backward,
// connected; then 768 + file open, 776 + file half-open for own, 784 + file half-open for opp.
int pawn_features(Bitboard own, Bitboard opp, u16* out) {
    int n = 0;
    auto above = [](int r) { return r >= 7 ? Bitboard(0) : ~Bitboard(0) << (8 * (r + 1)); };   // ranks > r
    auto below = [](int r) { return r <= 0 ? Bitboard(0) : ~Bitboard(0) >> (8 * (8 - r)); };   // ranks < r
    auto rank = [](int r) { return RANK_1 << (8 * r); };
    auto adj = [](int f) { return (f > 0 ? FILE_A << (f - 1) : 0) | (f < 7 ? FILE_A << (f + 1) : 0); };
    auto emit = [&](int o, int s, bool passed, bool isolated, bool doubled, bool backward, bool connected) {
        out[n++] = u16(64 * o + s);
        if (passed) out[n++] = u16(128 + 64 * o + s);
        if (isolated) out[n++] = u16(256 + 64 * o + s);
        if (doubled) out[n++] = u16(384 + 64 * o + s);
        if (backward) out[n++] = u16(512 + 64 * o + s);
        if (connected) out[n++] = u16(640 + 64 * o + s);
    };
    for (Bitboard b = own; b;) {   // own pawns move up
        const int s = pop_lsb(b), f = s & 7, r = s >> 3;
        const Bitboard fm = FILE_A << f, am = adj(f);
        const bool support = own & am & ~above(r);
        const bool stop_attacked = r + 2 <= 7 && (opp & am & rank(r + 2));
        emit(0, s, !(opp & (fm | am) & above(r)), !(own & am), own & fm & above(r), !support && stop_attacked,
             (own & am & rank(r)) || (r >= 1 && (own & am & rank(r - 1))));
    }
    for (Bitboard b = opp; b;) {   // opposing pawns move down
        const int s = pop_lsb(b), f = s & 7, r = s >> 3;
        const Bitboard fm = FILE_A << f, am = adj(f);
        const bool support = opp & am & ~below(r);
        const bool stop_attacked = r - 2 >= 0 && (own & am & rank(r - 2));
        emit(1, s, !(own & (fm | am) & below(r)), !(opp & am), opp & fm & below(r), !support && stop_attacked,
             (opp & am & rank(r)) || (r <= 6 && (opp & am & rank(r + 1))));
    }
    for (int f = 0; f < 8; f++) {
        const bool o = own & (FILE_A << f), e = opp & (FILE_A << f);
        if (!o && !e) out[n++] = u16(768 + f);
        if (!o && e) out[n++] = u16(776 + f);
        if (o && !e) out[n++] = u16(784 + f);
    }
    return n;
}

// The pawn lane of both perspectives (acc[WHITE], acc[BLACK]) and the formation class of a position.
void pawn_lane(const Network& net, const Position& pos, i16 (*acc)[MAX_PAWN_UNITS], int& cls) {
    const int P = net.pawn_units;
    const Bitboard white = pos.pieces(WHITE, PAWN), black = pos.pieces(BLACK, PAWN);
    u16 feats[PAWN_FEATURES];
    for (Color persp : {WHITE, BLACK}) {
        const Bitboard own = persp == WHITE ? white : __builtin_bswap64(black);   // Black sees the board flipped
        const Bitboard opp = persp == WHITE ? black : __builtin_bswap64(white);
        const int n = pawn_features(own, opp, feats);
        i16* a = acc[persp];
        std::memcpy(a, net.pawn_b, sizeof(i16) * P);
        for (int k = 0; k < n; k++) {
            const i16* row = net.pawn_w + size_t(feats[k]) * P;
            for (int i = 0; i < P; i++) a[i] = i16(a[i] + row[i]);
        }
    }
    const int locked = popcount(white & (black >> 8));   // a white pawn blocked head-on by a black pawn
    int open = 0;
    for (int f = 0; f < 8; f++) open += !((white | black) & (FILE_A << f));
    cls = locked >= 2 ? 0 : open <= 1 ? 1 : open <= 3 ? 2 : 3;
}

// DRNNUE08 king-pawn features of one colour (dev/sentinel/kingpawn.py), on the board as that colour sees it: `own`
// pawns move up, `ksq` its king, `esq` the enemy king. Block-relative indices 0..351, repeated when a count is 2+.
int kp_features(Bitboard own, Bitboard opp, int ksq, int esq, u16* out) {
    int n = 0;
    const int kr = ksq >> 3, kf = ksq & 7, er = esq >> 3, ef = esq & 7;
    const int centre = std::min(std::max(kf, 1), 6);
    const Bitboard at_or_above = ~Bitboard(0) << (8 * kr);
    for (int f = centre - 1; f <= centre + 1; f++) {
        const Bitboard fm = FILE_A << f;
        const Bitboard o = own & fm & at_or_above, e = opp & fm & at_or_above;
        const int v_own = o ? (lsb(o) >> 3) : 0, v_opp = e ? (lsb(e) >> 3) : 0;
        const bool blocked = v_opp > 0 && (own & (Bitboard(1) << (8 * (v_opp - 1) + f)));
        out[n++] = u16(8 * f + v_own);
        out[n++] = u16(64 + 2 * (8 * f + v_opp) + blocked);
    }
    const Bitboard kfm = FILE_A << kf;
    out[n++] = u16(192 + 4 * kf + ((own & kfm) ? 1 : 0) + ((opp & kfm) ? 2 : 0));
    auto above = [](int r) { return r >= 7 ? Bitboard(0) : ~Bitboard(0) << (8 * (r + 1)); };   // ranks > r
    for (Bitboard b = own; b;) {
        const int s = pop_lsb(b), f = s & 7, r = s >> 3;
        const Bitboard span = (FILE_A << f) | (f > 0 ? FILE_A << (f - 1) : 0) | (f < 7 ? FILE_A << (f + 1) : 0);
        if (opp & span & above(r)) continue;                       // not passed
        const int d_pawn = r == 1 ? 5 : 7 - r;
        const int d_def = std::max(7 - er, std::abs(ef - f));
        out[n++] = u16(224 + 8 * r + std::min(std::max(d_def - d_pawn, -2), 5) + 2);
        out[n++] = u16(288 + 8 * r + std::min(7, std::max(std::abs(kr - r), std::abs(kf - f))));
    }
    return n;
}

// The king-pawn lane of both perspectives (acc[WHITE], acc[BLACK]): own colour's block, then the opponent's.
void kp_lane(const Network& net, const Position& pos, i16 (*acc)[MAX_KP_UNITS]) {
    const int K = net.kp_units;
    const Bitboard white = pos.pieces(WHITE, PAWN), black = pos.pieces(BLACK, PAWN);
    const int wk = pos.king_square(WHITE), bk = pos.king_square(BLACK);
    u16 feats[2][96];
    int count[2];
    count[WHITE] = kp_features(white, black, wk, bk, feats[WHITE]);
    count[BLACK] = kp_features(__builtin_bswap64(black), __builtin_bswap64(white), bk ^ 56, wk ^ 56, feats[BLACK]);
    for (Color persp : {WHITE, BLACK}) {
        i16* a = acc[persp];
        std::memcpy(a, net.kp_b, sizeof(i16) * K);
        for (int side = 0; side < 2; side++) {
            const Color c = side == 0 ? persp : ~persp;
            for (int k = 0; k < count[c]; k++) {
                const i16* row = net.kp_w + size_t(feats[c][k] + side * KP_BLOCK) * K;
                for (int i = 0; i < K; i++) a[i] = i16(a[i] + row[i]);
            }
        }
    }
}

inline i32 screlu_small(const i16* us, const i16* them, const i16* w, int n) {   // |sum| < 2^31 for n <= 128
    i32 total = 0;
    for (int side = 0; side < 2; side++) {
        const i16* a = side ? them : us;
        for (int i = 0; i < n; i++) {
            const i32 x = a[i] < 0 ? 0 : a[i] > QA ? QA : a[i];
            total += x * w[side * n + i] * x;
        }
    }
    return total;
}

inline int pl_bucket(const Position& pos, int cls) {
    const int pieces = popcount(pos.pieces());
    return std::min(std::max(pieces - 2, 0) / 4, OUTPUT_BUCKETS - 1) * PAWN_CLASSES + cls;
}

// DRNNUE07 / 08 output: the SCReLU sums of the main, pawn (and king-pawn) lanes with the weights of bucket
// 4 * piece bucket + class.
template <int H>
inline int output_pawnlane(const Network& net, const Position& pos, const i16* us, const i16* them,
                           const i16* pawn_us, const i16* pawn_them, int cls,
                           const i16* kp_us = nullptr, const i16* kp_them = nullptr) {
    const int b = pl_bucket(pos, cls);
    const i16* w = net.pl_out_w + size_t(b) * 2 * H;
    i64 total = screlu_dot<H>(us, them, w, w + H);
    const int P = net.pawn_units;
    total += screlu_small(pawn_us, pawn_them, net.pl_pawn_out + size_t(b) * 2 * P, P);
    if (net.kp_units) {
        const int K = net.kp_units;
        total += screlu_small(kp_us, kp_them, net.pl_kp_out + size_t(b) * 2 * K, K);
    }
    return int((total / QA + net.pl_out_b[b]) * SCALE / (QA * QB));
}

// DRNNUE08 draw head: P(draw) as a logit in network units, from the pawn and king-pawn lanes.
inline int output_draw(const Network& net, const Position& pos, const i16* pawn_us, const i16* pawn_them, int cls,
                       const i16* kp_us, const i16* kp_them) {
    const int b = pl_bucket(pos, cls);
    const int P = net.pawn_units, K = net.kp_units;
    i64 total = screlu_small(pawn_us, pawn_them, net.draw_pawn + size_t(b) * 2 * P, P);
    total += screlu_small(kp_us, kp_them, net.draw_kp + size_t(b) * 2 * K, K);
    return int((total / QA + net.draw_b[b]) * SCALE / (QA * QB));
}

template <int H>
inline int output(const Network& net, const Position& pos, const i16* us, const i16* them) {
    const int pieces = popcount(pos.pieces());
    const int bucket = std::min(std::max(pieces - 2, 0) / 4, OUTPUT_BUCKETS - 1);
    alignas(4) u8 threats[MAX_THREATS];
    if (net.threats) threat_inputs(pos, threats);
#if defined(__AVX2__)
    if (net.l1 == 16 && net.l2 == 32) {   // fused: linear output and hidden layers from one pass
        i64 total;
        const i64 mlp_out = mlp16x32<H>(net, bucket, us, them, threats, total);
        return int((total / QA + net.out_b[bucket] + mlp_out) * SCALE / (QA * QB));
    }
#endif
    i64 total = screlu_dot<H>(us, them, net.out_w[bucket][0], net.out_w[bucket][1]);
    i64 hidden = total / QA + net.out_b[bucket];     // C++ division truncates toward zero, as the format expects
    if (net.l1) hidden += mlp<H>(net, bucket, us, them, threats);
    return int(hidden * SCALE / (QA * QB));
}

inline int to_centipawns(int units) { return int(i64(units) * 1000 / 2303); }   // units are ln(10) ~ 2.303 x cp

}  // namespace

void threat_bytes(const Position& pos, u8* out) { threat_inputs(pos, out); }

void init() { use_embedded(); }

void use_embedded() {
    std::string error;
    if (!embedded_net.ft) parse(narc_net_data, size_t(narc_net_end - narc_net_data), embedded_net, error);
    network = &embedded_net;
    active_name = "<embedded>";
}

bool load_file(const std::string& path, std::string& error) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        error = "cannot open " + path;
        return false;
    }
    std::vector<unsigned char> data((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (!parse(data.data(), data.size(), file_net, error)) return false;
    network = &file_net;
    active_name = path;
    return true;
}

std::string network_name() {
    return active_name + " (" + std::to_string(network->king_buckets) + " king buckets, " +
           std::to_string(network->hidden) + " hidden" +
           (network->shared ? ", shared lane " + std::to_string(network->shared) : std::string()) +
           (network->l1 ? ", hidden layers " + std::to_string(network->l1) + " x " + std::to_string(network->l2) : std::string()) +
           (network->pawn_units ? ", pawn lane " + std::to_string(network->pawn_units) + ", 32 output buckets" : std::string()) +
           (network->kp_units ? ", king-pawn lane " + std::to_string(network->kp_units) + ", draw head" : std::string()) + ")";
}

int Evaluator::units_full(const Position& pos) {
    const Network& net = *network;
    return by_width(net.hidden, [&](auto width) {
        constexpr int H = decltype(width)::value;
        alignas(64) i16 acc[2][H];
        for (Color persp : {WHITE, BLACK}) {
            View v = view_of(net, persp, pos.king_square(persp));
            std::memcpy(acc[persp], net.ft_bias, sizeof(acc[persp]));
            Bitboard occ = pos.pieces();
            while (occ) {
                int sq = pop_lsb(occ);
                add_row<H>(acc[persp], row_of(net, v, persp, pos.piece_on(sq), sq), net.shared);
            }
        }
        Color us = pos.side_to_move();
        if (net.pawn_units) {
            alignas(64) i16 pawn[2][MAX_PAWN_UNITS];
            alignas(64) i16 kp[2][MAX_KP_UNITS];
            int cls;
            pawn_lane(net, pos, pawn, cls);
            if (net.kp_units) kp_lane(net, pos, kp);
            return output_pawnlane<H>(net, pos, acc[us], acc[~us], pawn[us], pawn[~us], cls, kp[us], kp[~us]);
        }
        return output<H>(net, pos, acc[us], acc[~us]);
    });
}

int Evaluator::draw_units_full(const Position& pos) {
    const Network& net = *network;
    if (!net.kp_units) return 0;
    alignas(64) i16 pawn[2][MAX_PAWN_UNITS];
    alignas(64) i16 kp[2][MAX_KP_UNITS];
    int cls;
    pawn_lane(net, pos, pawn, cls);
    kp_lane(net, pos, kp);
    const Color us = pos.side_to_move();
    return output_draw(net, pos, pawn[us], pawn[~us], cls, kp[us], kp[~us]);
}

Evaluator::~Evaluator() {
    if (acc_) ::operator delete[](acc_, std::align_val_t(64));
    if (cache_) ::operator delete[](cache_, std::align_val_t(64));
    if (pawn_cache_) ::operator delete[](pawn_cache_, std::align_val_t(64));
    if (kp_cache_) ::operator delete[](kp_cache_, std::align_val_t(64));
}

const Evaluator::KPEntry& Evaluator::kp_entry(const Position& pos) {
    const u64 key = pos.state().pawn_key ^ zobrist::PIECE_SQUARE[make_piece(WHITE, KING)][pos.king_square(WHITE)] ^
                    zobrist::PIECE_SQUARE[make_piece(BLACK, KING)][pos.king_square(BLACK)];
    KPEntry& e = kp_cache_[key & (KP_CACHE - 1)];
    if (!e.valid || e.key != key) {
        kp_lane(*network, pos, e.acc);
        e.key = key;
        e.valid = true;
    }
    return e;
}

const Evaluator::PawnEntry& Evaluator::pawn_entry(const Position& pos) {
    const u64 key = pos.state().pawn_key;
    PawnEntry& e = pawn_cache_[key & (PAWN_CACHE - 1)];
    if (!e.valid || e.key != key) {
        pawn_lane(*network, pos, e.acc, e.cls);
        e.key = key;
        e.valid = true;
    }
    return e;
}

void Evaluator::allocate(int hidden) {
    if (hidden == hidden_) return;
    if (acc_) ::operator delete[](acc_, std::align_val_t(64));
    if (cache_) ::operator delete[](cache_, std::align_val_t(64));
    hidden_ = hidden;
    acc_ = static_cast<i16*>(::operator new[](sizeof(i16) * STACK * 2 * hidden, std::align_val_t(64)));
    cache_ = static_cast<i16*>(::operator new[](sizeof(i16) * 2 * CACHE_KEYS * hidden, std::align_val_t(64)));
}

template <int H>
void Evaluator::refresh(const Position& pos, Color persp, int ply) {
    const Network& net = *network;
    View v = view_of(net, persp, pos.king_square(persp));
    i16* e = cache_v(persp, v.key);
    CacheBoards& boards = cache_boards_[persp][v.key];
    Row adds[64];
    Row subs[64];
    int na = 0, ns = 0;
    for (Color c : {WHITE, BLACK})
        for (int t = PAWN; t <= KING; t++) {
            Bitboard now = pos.pieces(c, PieceType(t));
            Bitboard was = boards.by_color[c] & boards.by_type[t];
            Piece p = make_piece(c, PieceType(t));
            for (Bitboard add = now & ~was; add;) adds[na++] = row_of(net, v, persp, p, pop_lsb(add));
            for (Bitboard sub = was & ~now; sub;) subs[ns++] = row_of(net, v, persp, p, pop_lsb(sub));
        }
    for (Color c : {WHITE, BLACK}) boards.by_color[c] = pos.pieces(c);
    for (int t = PAWN; t <= KING; t++) boards.by_type[t] = pos.pieces(PieceType(t));
    update<H>(e, acc(ply, persp), e, adds, na, subs, ns, net.shared);   // the cache entry and the accumulator in one pass
    computed_[ply][persp] = true;
}

void Evaluator::reset(const Position& pos) {
    if (cache_net_ != network) {   // new network: storage for its width, caches holding only the bias
        allocate(network->hidden);
        for (Color persp : {WHITE, BLACK})
            for (int key = 0; key < CACHE_KEYS; key++) {
                std::memcpy(cache_v(persp, key), network->ft_bias, sizeof(i16) * hidden_);
                cache_boards_[persp][key] = {};
            }
        if (network->pawn_units) {   // DRNNUE07: a pawn-lane cache, emptied for every new network
            if (!pawn_cache_)
                pawn_cache_ = static_cast<PawnEntry*>(::operator new[](sizeof(PawnEntry) * PAWN_CACHE, std::align_val_t(64)));
            for (int i = 0; i < PAWN_CACHE; i++) pawn_cache_[i].valid = false;
        }
        if (network->kp_units) {     // DRNNUE08: a king-pawn-lane cache, likewise
            if (!kp_cache_)
                kp_cache_ = static_cast<KPEntry*>(::operator new[](sizeof(KPEntry) * KP_CACHE, std::align_val_t(64)));
            for (int i = 0; i < KP_CACHE; i++) kp_cache_[i].valid = false;
        }
        cache_net_ = network;
    }
    top_ = 0;
    root_ply_ = pos.game_ply();
    by_width(hidden_, [&](auto width) {
        constexpr int H = decltype(width)::value;
        refresh<H>(pos, WHITE, 0);
        refresh<H>(pos, BLACK, 0);
    });
}

template <int H>
void Evaluator::ensure(const Position& pos, Color persp) {
    if (computed_[top_][persp]) return;
    const Network& net = *network;
    const Piece king = make_piece(persp, KING);
    // Walk back to the nearest computed accumulator; if this perspective's king changed bucket key on the way,
    // rebuild from the cache instead.
    int j = top_;
    int king_sq = pos.king_square(persp);
    const int key_now = view_of(net, persp, king_sq).key;
    while (!computed_[j][persp]) {
        const DirtyPieces& d = pos.state_at(root_ply_ + j).dirty;
        // every king move on the path must stay inside the current bucket key, or intermediate accumulators
        // would be built with the wrong feature block
        if (d.count && d.piece[0] == king &&
            (view_of(net, persp, d.from[0]).key != key_now || view_of(net, persp, d.to[0]).key != key_now)) {
            refresh<H>(pos, persp, top_);
            return;
        }
        j--;
    }
    const View v = view_of(net, persp, king_sq);
    for (int i = j + 1; i <= top_; i++) {
        const DirtyPieces& d = pos.state_at(root_ply_ + i).dirty;
        Row adds[3];
        Row subs[3];
        int na = 0, ns = 0;
        for (int k = 0; k < d.count; k++) {
            if (d.from[k] != NO_SQUARE) subs[ns++] = row_of(net, v, persp, d.piece[k], d.from[k]);
            if (d.to[k] != NO_SQUARE) adds[na++] = row_of(net, v, persp, d.piece[k], d.to[k]);
        }
        update<H>(acc(i, persp), nullptr, acc(i - 1, persp), adds, na, subs, ns, net.shared);
        computed_[i][persp] = true;
    }
}

template <int H>
int Evaluator::units_t(const Position& pos) {
    ensure<H>(pos, WHITE);
    ensure<H>(pos, BLACK);
    Color us = pos.side_to_move();
    if (network->pawn_units) {
        const PawnEntry& e = pawn_entry(pos);
        if (network->kp_units) {
            const KPEntry& k = kp_entry(pos);
            return output_pawnlane<H>(*network, pos, acc(top_, us), acc(top_, ~us), e.acc[us], e.acc[~us], e.cls,
                                      k.acc[us], k.acc[~us]);
        }
        return output_pawnlane<H>(*network, pos, acc(top_, us), acc(top_, ~us), e.acc[us], e.acc[~us], e.cls);
    }
    return output<H>(*network, pos, acc(top_, us), acc(top_, ~us));
}

int Evaluator::units(const Position& pos) {
    return by_width(hidden_, [&](auto width) { return units_t<decltype(width)::value>(pos); });
}

int Evaluator::evaluate(const Position& pos) { return to_centipawns(units(pos)); }

}  // namespace narc::nnue
