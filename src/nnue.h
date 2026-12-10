// NARC Genesys - NNUE evaluation.
//
// Network format (little-endian): "DRNNUE03"(Which I created for a private engine), u32 inputs, hidden, output buckets, king buckets, QA, QB, scale;
// then i16 feature weights [inputs][hidden], i16 feature bias [hidden], i16 output weights [buckets][2][hidden]
// (perspective 0 = side to move), i32 output bias [buckets]. Architecture: (768 x king buckets) -> hidden, both
// perspectives -> 8 output buckets by piece count, SCReLU. Supports 4 and 16 king buckets (files e-h mirrored) and 64,
// and hidden widths 256, 512, 768 and 1024 (the kernels are compiled once per width).
//
// Twin-Lane format "DRNNUE04": the same header plus u32 shared width S (a multiple of 256, 0 < S < hidden),
// then i16 shared table [768][S], i16 king table [inputs][hidden - S], and the rest as in DRNNUE03. Hidden units
// 0..S-1 (the shared lane) read the shared table, indexed by the feature without its king bucket; units
// S..hidden-1 (the king lane) read the king-bucketed table. The output layer is unchanged.
//
// Twin-Lane + Hidden format "DRNNUE05" (NARC TLH): the DRNNUE04 header plus u32 L1, L2 (S may be 0 here), the
// DRNNUE04 tables, then per output bucket a small integer MLP added to the linear output:
//   i8 w1 [buckets][L1][hidden], i32 b1 [buckets][L1], i16 w2 [buckets][L2][L1], i32 b2 [buckets][L2],
//   i16 w3 [buckets][L2], i32 b3 [buckets]   (every weight within +-127)
// Evaluation, all integer (c = clamp(acc, 0, QA); per perspective, side to move first, pairs i and i + hidden/2):
//   x  = (c[i] * c[i + hidden/2]) >> 9                    hidden values in 0..127 (pairwise, as in Stockfish)
//   h1 = clamp((w1 . x + b1) >> 6, 0, 255)                L1 values (sparse kernel: zero groups of x skipped)
//   h2 = clamp((w2 . h1 + b2) >> 6, 0, 255)               L2 values
//   output = sum(c * c * out_w) / QA + out_b + w3 . h2 + b3,  then * SCALE / (QA * QB) as before.
// The MLP's last layer starts at zero in training, so the network begins as a Twin-Lane net and the MLP adds the
// nonlinear part (for example how much an extra pawn is worth with this much material left).
//
// Pawn-Lane format "DRNNUE07" (dev/pawnlane/pawnlane_nnue.py): Twin-Lane first layer, a pawn-structure lane cached
// by pawn key and 32 output buckets (8 piece counts x 4 pawn formations); no hidden layers.
// Sentinel format "DRNNUE08" (dev/sentinel/sentinel_nnue.py): DRNNUE07 plus a king-pawn lane (704 features: shelter,
// storm and king file of each king, passed-pawn race and escort; cached by pawn key ^ king squares) feeding the same
// output, and a draw head (P(draw) logit from the pawn and king-pawn lanes, for optional loss aversion).
//
// Accumulators are updated lazily: each search ply only records what changed (StateInfo::dirty); an accumulator
// is brought up to date when an evaluation needs it, from the nearest computed ancestor, or rebuilt from a
// per-king-bucket cache when that perspective's king changed bucket.
#pragma once

#include <string>

#include "position.h"

namespace narc::nnue {

constexpr int MAX_HIDDEN = 1024;
constexpr int OUTPUT_BUCKETS = 8;
constexpr int QA = 255, QB = 64, SCALE = 400;
constexpr int MAX_L1 = 32, MAX_L2 = 64;   // DRNNUE05 hidden layers
constexpr int MAX_THREATS = 32;            // DRNNUE06 threat inputs
constexpr int PAWN_FEATURES = 792;         // DRNNUE07 pawn-structure features per perspective (dev/pawnlane/pawns.py)
constexpr int PAWN_CLASSES = 4;            // DRNNUE07 pawn-formation classes
constexpr int PL_BUCKETS = OUTPUT_BUCKETS * PAWN_CLASSES;   // DRNNUE07 output buckets (piece count x formation)
constexpr int MAX_PAWN_UNITS = 128;
constexpr int KP_BLOCK = 352;              // DRNNUE08 king-pawn features per colour (dev/sentinel/kingpawn.py)
constexpr int KP_FEATURES = 2 * KP_BLOCK;  // per perspective: own colour's block, then the opponent's
constexpr int MAX_KP_UNITS = 128;

struct Network {
    int king_buckets = 0;
    int inputs = 0;
    int hidden = 0;
    int shared = 0;             // Twin-Lane: width of the shared lane (0 for DRNNUE03 networks)
    i16* ft = nullptr;          // [inputs][hidden - shared], 64-byte aligned: the king-bucketed table
    i16* ft_shared = nullptr;   // [768][shared], 64-byte aligned: the shared lane's table (null when shared = 0)
    alignas(64) i16 ft_bias[MAX_HIDDEN];
    alignas(64) i16 out_w[OUTPUT_BUCKETS][2][MAX_HIDDEN];   // the first `hidden` entries of each row are used
    i32 out_b[OUTPUT_BUCKETS];
    // DRNNUE05 hidden layers (l1 = 0: none)
    int l1 = 0, l2 = 0;
    int threats = 0;            // DRNNUE06: threat inputs after the pairwise products (0 for DRNNUE05)
    i8* w1 = nullptr;           // [OUTPUT_BUCKETS][(hidden + threats) / 4][l1][4] (groups of 4 inputs), 64-byte aligned
    i32 b1[OUTPUT_BUCKETS][MAX_L1];
    i16 w2[OUTPUT_BUCKETS][MAX_L2][MAX_L1];
    i32 b2[OUTPUT_BUCKETS][MAX_L2];
    i16 w3[OUTPUT_BUCKETS][MAX_L2];
    i32 b3[OUTPUT_BUCKETS];
    // DRNNUE07 Pawn-Lane (pawn_units = 0: none): pawn-structure lane and 32 output buckets of its own
    int pawn_units = 0;
    i16* pawn_w = nullptr;      // [PAWN_FEATURES][pawn_units], 64-byte aligned
    alignas(64) i16 pawn_b[MAX_PAWN_UNITS];
    i16* pl_out_w = nullptr;    // [PL_BUCKETS][2][hidden], 64-byte aligned
    i16* pl_pawn_out = nullptr; // [PL_BUCKETS][2][pawn_units], 64-byte aligned
    i32 pl_out_b[PL_BUCKETS];
    // DRNNUE08 Sentinel (kp_units = 0: none): king-pawn lane and the draw head
    int kp_units = 0;
    i16* kp_w = nullptr;        // [KP_FEATURES][kp_units], 64-byte aligned
    alignas(64) i16 kp_b[MAX_KP_UNITS];
    i16* pl_kp_out = nullptr;   // [PL_BUCKETS][2][kp_units]
    i16* draw_pawn = nullptr;   // [PL_BUCKETS][2][pawn_units]
    i16* draw_kp = nullptr;     // [PL_BUCKETS][2][kp_units]
    i32 draw_b[PL_BUCKETS];
    // the same w2 / w3 rearranged at load for the AVX2 16 x 32 kernel: w2 in input pairs, w3 widened to i32
    alignas(64) i16 w2p[OUTPUT_BUCKETS][MAX_L1 / 2][MAX_L2][2];
    alignas(64) i32 w3i[OUTPUT_BUCKETS][MAX_L2];
};

extern Network* network;   // the active network (never null after init)

void init();                                  // loads the embedded network
bool load_file(const std::string& path, std::string& error);
void use_embedded();
void threat_bytes(const Position& pos, u8* out);   // the MAX_THREATS DRNNUE06 threat inputs of a position
std::string network_name();

// Per thread: the accumulator stack for one search and the king-bucket refresh cache. Their storage is sized for
// the active network's width when reset() sees a new network.
class Evaluator {
public:
    Evaluator() = default;
    ~Evaluator();
    Evaluator(const Evaluator&) = delete;
    Evaluator& operator=(const Evaluator&) = delete;

    void reset(const Position& pos);          // at the search root (computes both perspectives)
    void push() { top_++; computed_[top_][WHITE] = computed_[top_][BLACK] = false; }
    void pop() { top_--; }
    int units(const Position& pos);           // network output, side-to-move view
    int evaluate(const Position& pos);        // centipawns, side-to-move view

    static int units_full(const Position& pos);   // from scratch, no incremental state (for testing)
    static int draw_units_full(const Position& pos);   // DRNNUE08 draw head (logit, network units); 0 otherwise

private:
    struct CacheBoards {
        Bitboard by_color[2];
        Bitboard by_type[6];
    };
    static constexpr int STACK = MAX_PLY + 16;
    static constexpr int CACHE_KEYS = 128;

    template <int H> void ensure(const Position& pos, Color persp);
    template <int H> void refresh(const Position& pos, Color persp, int ply);
    template <int H> int units_t(const Position& pos);
    void allocate(int hidden);

    i16* acc(int ply, Color persp) { return acc_ + (size_t(ply) * 2 + persp) * hidden_; }
    i16* cache_v(Color persp, int key) { return cache_ + (size_t(persp) * CACHE_KEYS + key) * hidden_; }
    // DRNNUE07: the pawn lane of both perspectives (by colour) and the formation class, cached by pawn key
    struct PawnEntry {
        u64 key;
        int cls;
        bool valid;
        alignas(64) i16 acc[2][MAX_PAWN_UNITS];
    };
    static constexpr int PAWN_CACHE = 4096;
    PawnEntry* pawn_cache_ = nullptr;
    const PawnEntry& pawn_entry(const Position& pos);
    // DRNNUE08: the king-pawn lane of both perspectives, cached by pawn key ^ the two king squares' keys
    struct KPEntry {
        u64 key;
        bool valid;
        alignas(64) i16 acc[2][MAX_KP_UNITS];
    };
    static constexpr int KP_CACHE = 4096;
    KPEntry* kp_cache_ = nullptr;
    const KPEntry& kp_entry(const Position& pos);

    i16* acc_ = nullptr;     // [STACK][2][hidden_]
    i16* cache_ = nullptr;   // [2][CACHE_KEYS][hidden_]: per perspective and bucket key
    int hidden_ = 0;
    bool computed_[STACK][2] = {};
    CacheBoards cache_boards_[2][CACHE_KEYS] = {};
    int top_ = 0;
    int root_ply_ = 0;
    const Network* cache_net_ = nullptr;
};

}  // namespace narc::nnue
