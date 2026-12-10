# NARC Genesys

<p align="center"><img src="assets/NARC_Singularity.jpeg" alt="NARC Singularity" width="640"></p>

<p align="center">
  <img src="https://img.shields.io/badge/Strength-3600%2B-brightgreen" alt="Strength: 3600+ blitz">
  <img src="https://img.shields.io/badge/Homemade-orange" alt="Homemade">
  <a href="https://github.com/Madushan996/NARC/releases/tag/v6.1"><img src="https://img.shields.io/github/v/release/Madushan996/NARC" alt="Release"></a>
 <a href="https://github.com/Madushan996/NARC/releases"><img src="https://img.shields.io/github/downloads/Madushan996/NARC/total" alt="Downloads"></a>
  <a href="LICENSE"><img src="https://img.shields.io/badge/License-GPLv3-blue.svg" alt="License: GPL v3"></a>
</p>


## What's new in 6.1

- **The network trained again with a simpler recipe**: the same Sentinel architecture (DRNNUE08) and the same
  dataset as 6.0 , with the plain squared-error loss, no game-result or draw targets and no weight averaging.
  - Experiments EXP-08 and EXP-09 showed that 6.0's recipe, not the architecture, held the network back.
  - Validation loss 0.014212 (6.0's network: 0.014728).
  - The draw head is still stored but untrained; it does not affect play.
- **Against NARC Singularity 6.0: +24.6 +- 12.6 Elo** (SPRT, 764 games at 8+0.08; same search, only the network
  differs).


## What's new in 6.0 (unreleased)

- **The Sentinel network (format DRNNUE08)**, designed to avoid losses and to play concrete chess, with no hidden
  layers:
  - a Twin-Lane first layer (768 shared + 256 king-bucketed units per side);
  - a pawn-structure lane (64 units, cached by pawn key);
  - a king-pawn lane (32 units: pawn shelter, pawn storms and king files; passed-pawn races against the enemy
    king and escorts by the own king), cached by pawn key and king squares;
  - 32 output buckets by piece count and pawn formation;
  - a draw head stored for future loss-aversion work (not used in play).



## What's new in 5.5 (compared with 5.1)

### Search (long-time-control fixes)

- **Correction history fixed:** in long games 5.1 could lock its evaluation at 0.00 in endgames it was losing.
  5.5 no longer learns corrections from draw scores, caps each correction at 1.28 pawns (5.1: about 4 pawns),
  and lets old corrections fade after every move.
- **Threefold repetition** is counted with the real game history, not only the current search line.
- **Null-move verification:** deep null-move cutoffs are verified, which guards against zugzwang mistakes.
- **Syzygy endgame tablebases** (UCI option `SyzygyPath`; probing code: Fathom, MIT licence).

### Network: Pawn-Lane (format DRNNUE07)
- **Twin-Lane first layer:** 768 neurons shared by every king position + 256 neurons for 16 king buckets, per side
  (3.7M weights; 5.1's network had 12.6M).
- **Pawn lane (64 neurons):** passed, isolated, doubled, backward and connected pawns, and open files. It depends only
  on the pawns, so it is computed once per pawn structure and cached: almost free during search.
- **32 output buckets** by piece count and pawn formation (closed, semi-closed, open, very open), so piece values
  depend on the pawn structure (5.1: 8 buckets by piece count).
- **No hidden layers**, so it is about as fast as 5.1's network.
- **Training data:** 270M positions, every label from my own engines (5.1: 249M).
- **Training:** until the validation loss stopped improving (16 epochs).


## What's new in 5.1

NARC Genesys 5.1 is a small update, released two days after 5.0. During long time control testing after the 5.0
release, I found that the engine misjudged some positions and lost games because of it, mostly in longer games.
5.1 aims to fix this with a more accurate evaluation and better move ordering. The Elo figures below were
measured at a short time control (8+0.08); results at longer time controls are still being collected.

- **A wider network:** 1024 neurons per perspective instead of 256, trained from scratch on the same 249M positions
  as 5.0, with the same labels from my own engines. It evaluates positions more accurately (validation loss
  0.014254 against 5.0's 0.014808) but runs 25-40% slower; CPUs with a large cache lose the least speed.
- **ThreatHist:** the history that orders quiet moves is kept separately depending on whether the moving piece's
  square and its destination square are attacked, so better moves are tried first (+13.2 +- 12.7 Elo on its own,
  892 games). `setoption name ThreatHist value false` gives the 5.0 search back.

## Build

```bash
./build.sh native build/narc-genesys.exe   # targets: native, avx512, bmi2 (PEXT), avx2, sse42, generic, debug
./release.sh                               # every target into release/NARC-Genesys-5.1/, checked and zipped
```

Requires g++ 12 or newer (MSYS2 UCRT64 on Windows). The network `networks/narc-genesys.nnue` (DRNNUE03,
768 x 16 king buckets -> 1024 x 2 -> 8 output buckets, trained on 249M positions) is embedded in the executable;
`NET=<file>` picks another. Networks of any hidden width of 256, 512, 768 or 1024 load with `EvalFile`, so 5.0's
network still works.


## Versions


The version 4.1 (NARC NEXT version) has a rating of 3321 according to the  CCRL 40/15 list. 
The version 5.1 (NARC Genesys version ) has a provisional rating of 3419 and it is stil being tested by CCRL
The version 5.5 (NARC Genesys without bugs) is the bug fixed version of 5.1, it has the same strength as 5.1 in STC but 
about 100 points stronger in very long time controls (Specially in slow blitz and Rapid). This is due to the fact that earlier 5.1 
version judges the completely drawn endgames incorrectly and blunders the game away. 
The version 6.1 (NARC Singularity 6.1) is the current strongest version, Not yet tested. 


| Engine | Rating (CCRL Blitz) | Official CCRL (40/15) rating |
|---|---|---| 
| `NARC Engine` | 2950 (approx)  | Not published for Testing |
| `NARC NEXT 4.1 ` | 3400 (approx) | 3320 (rank #168 )| 
| `NARC Atlas 4.5` | 3500 (approx) | Private | 
| `NARC Genesys 5.1 ` | 3608 (approx)| 3419 (provisional) | 
| `NARC Singularity 6.1 ` | 3643 (approx) | ______| 



## Originality (Version 6.1)

- **Code** :- Original engine created from sratch with the help of AI assistance. In 2026 this would be the new normal for chess engine development and I found that most of the top engines, now use AI assistance for the development(Also found that authors of those engines don't disclose AI usage in their readMes, and some actively trying to hide the AI usage)
- **Contribution** :-  All the decisions that led to the strength gain since version 4.1 are all mine and a result of my own experimental work. 
- **NNUE** :- Trained from sratch starting from random weights , using my own trainer and a NNUE architecture that I came up with. 
- **Dataset(Latest 6.1 version)** :- Custom 1.2B dataset. 
   It contains 
    1. Engines own Selfplay games ( HCE version upto NARC Genesys)  
    2. Positions from Engine games, which were relabelled by previous versions of NARC engine
    3. Positions labelled by CeylonDemon engine and its development versions.
    4. LIchess game positions (Human games), they were relabelled by NARC Engine.
    5. Lichess game positions (Human games) which were annotated by stockfish. 
    (This portion of the dataset was only rescaled by NARC engine, leaving stockfish annotations as it is  ) 



## NNUE Architecture

I tested over 20 different NNUE architectures since the start of this project.
I came up with the following architecture incrementally as a result of patching 
the weaknesses of each version of the engine.

One of the main objectives of this project is to find the most efficient 
NNUE architecture for a limited dataset and the following is the best one so
far (which works with dataset composition created for this project). 

The effectiveness of the architecture directly linked to the dataset composition
so, it is unsure about the effectiveness of this architecture on other dataset 
compositions. 

|
<img src="assets/Sentinel_arch.png" alt="NARC Engine logo" width="854" height="775">



### UCI options

| Option        | Default   | Meaning                                   |
|---------------|-----------|-------------------------------------------|
| Threads       | 1         | Search threads — set to your core count   |
| Hash          | 256       | Transposition table size (MB)             |


## Credits

- Stockfish ([official-stockfish/Stockfish](https://github.com/official-stockfish/Stockfish), GPL-3.0): the
  transposition-table replacement scheme (three 10-byte entries per 32-byte bucket, generation ageing) and the
  static exchange evaluation (`see_ge`) follow Stockfish's design; they are re-implemented in my own code.

- Piece-square table values: the public **PeSTO** tables by **Ronald Friederich**
  (RofChade).
  
- Data credit: the Lichess fishnet-evals licence (CC0) 

- [Chess Programming Wiki](https://www.chessprogramming.org/Perft_Results).

## License

NARC Series of Engines are free software under the GNU General Public License v3 or later. See See [LICENSE](LICENSE).
