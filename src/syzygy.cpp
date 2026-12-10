// NARC Genesys - Syzygy tablebases through Fathom.
#include "syzygy.h"

#include <mutex>

#include "fathom/tbprobe.h"
#include "movegen.h"

namespace narc::tb {

namespace {

int largest_ = 0;

struct Boards {
    u64 white, black, kings, queens, rooks, bishops, knights, pawns;
    unsigned ep;
    bool white_to_move;
};

Boards boards_of(const Position& pos) {
    Boards b;
    b.white = pos.pieces(WHITE);
    b.black = pos.pieces(BLACK);
    b.kings = pos.pieces(KING);
    b.queens = pos.pieces(QUEEN);
    b.rooks = pos.pieces(ROOK);
    b.bishops = pos.pieces(BISHOP);
    b.knights = pos.pieces(KNIGHT);
    b.pawns = pos.pieces(PAWN);
    b.ep = pos.state().ep_square == NO_SQUARE ? 0u : unsigned(pos.state().ep_square);
    b.white_to_move = pos.side_to_move() == WHITE;
    return b;
}

bool in_range(const Position& pos) {
    return largest_ > 0 && pos.state().castling == 0 && popcount(pos.pieces()) <= largest_;
}

}  // namespace

int init(const std::string& path) {
    static std::mutex m;
    std::lock_guard<std::mutex> lock(m);
    if (path.empty() || path == "<empty>") {
        tb_free();
        largest_ = 0;
        return 0;
    }
    largest_ = tb_init(path.c_str()) ? int(TB_LARGEST) : 0;
    return largest_;
}

int largest() { return largest_; }

int probe_wdl(const Position& pos) {
    if (!in_range(pos) || pos.state().halfmove != 0) return PROBE_FAILED;
    const Boards b = boards_of(pos);
    const unsigned r = tb_probe_wdl(b.white, b.black, b.kings, b.queens, b.rooks, b.bishops, b.knights, b.pawns, 0, 0,
                                    b.ep, b.white_to_move);
    return r == TB_RESULT_FAILED ? PROBE_FAILED : int(r);
}

bool probe_root(const Position& pos, Move& move, int& score) {
    if (!in_range(pos)) return false;
    const Boards b = boards_of(pos);
    const unsigned r = tb_probe_root(b.white, b.black, b.kings, b.queens, b.rooks, b.bishops, b.knights, b.pawns,
                                     unsigned(pos.state().halfmove), 0, b.ep, b.white_to_move, nullptr);
    if (r == TB_RESULT_FAILED || r == TB_RESULT_CHECKMATE || r == TB_RESULT_STALEMATE) return false;
    const int from = int(TB_GET_FROM(r)), to = int(TB_GET_TO(r));
    static constexpr PieceType PROMO[5] = {NO_TYPE, QUEEN, ROOK, BISHOP, KNIGHT};
    const PieceType promo = PROMO[TB_GET_PROMOTES(r)];
    MoveList list;
    generate_legal(pos, list);
    move = NO_MOVE;
    for (Move m : list)
        if (move_from(m) == from && move_to(m) == to && (is_promotion(m) ? promo_type(m) == promo : promo == NO_TYPE)) {
            move = m;
            break;
        }
    if (move == NO_MOVE) return false;
    // a win is scored by its distance to a zeroing move, so a shorter path to conversion scores higher
    const int dtz = std::min(int(TB_GET_DTZ(r)), MAX_PLY - 1);
    switch (TB_GET_WDL(r)) {
        case TB_WIN: score = VALUE_TB_WIN - dtz; break;
        case TB_LOSS: score = -VALUE_TB_WIN + dtz; break;
        default: score = 0; break;   // draws, cursed wins and blessed losses
    }
    return true;
}

}  // namespace narc::tb
