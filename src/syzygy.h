// NARC Genesys - Syzygy tablebases (5.2), through Fathom (src/fathom, MIT).
//
// In search: a WDL probe right after a capture or pawn move (Fathom's WDL probe needs a zero fifty-move counter),
// for positions with at most min(largest table, SyzygyProbeLimit) pieces and no castling rights.
// At the root: a DTZ probe picks the move that keeps the result and makes progress; it accounts for the fifty-move
// counter. Cursed wins and blessed losses (won or lost only without the fifty-move rule) count as draws.
#pragma once

#include <string>

#include "position.h"

namespace narc::tb {

constexpr int PROBE_FAILED = -1;
enum Wdl : int { LOSS = 0, BLESSED_LOSS = 1, DRAW = 2, CURSED_WIN = 3, WIN = 4 };

// Loads the tables in `path` (";"-separated on Windows, ":" elsewhere; empty or "<empty>" unloads them).
// Returns the largest piece count found (0 = none).
int init(const std::string& path);
int largest();

// WDL of the side to move, or PROBE_FAILED. Only for halfmove == 0 and no castling rights.
int probe_wdl(const Position& pos);

// Root probe. On success sets `move` (legal in pos) and `score` (search units, side to move) and returns true.
bool probe_root(const Position& pos, Move& move, int& score);

}  // namespace narc::tb
