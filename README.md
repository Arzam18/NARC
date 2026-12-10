<div align="center">

<img src="assets/logo.png" alt="NARC Engine logo" width="1613" height="978">

# NARC Chess Engine 





### ♞ *Not All Real Computations* ♞

**An original chess engine, written from scratch, with a neural network trained starting from random initialisation using a carefully curated, 
small, high-quality dataset**

![Version: 6.1](https://img.shields.io/badge/version-6.1-blue.svg)
![approx strength: 3600+](https://img.shields.io/badge/CCRL%20approx%20rating(blitz)-3640-gold.svg)
![Protocol: UCI](https://img.shields.io/badge/protocol-UCI-success.svg)
![Platform: Windows](https://img.shields.io/badge/platform-Windows%20x64-0078D6.svg)





</div>

---

## About

NARC is an original UCI chess engine built entirely from scratch. Aim of this project is to use AI powered 
R & D process to find the limits of chess engine development. AI was a helpful tool that helped the engine to
cross  3300,  but since then, the strength came as a result of my own experimentations. 
No borrowed code, and no borrowed network. The trainer and the Neural network architecture 
also my own. NARC engine also prioratize the data efficiency, and the lastest version managed to 
score positively against engines that contains NNUEs trained on ten time more data. 


## Versions

The version 4.1 (NARC NEXT version) has a rating of 3323 according to the  CCRL 40/15 list. 
The version 5.1 (NARC Genesys version ) has a provisional rating of 3402 and it is stil being tested by CCRL
The version 5.5 (NARC Genesys without bugs) is the bug fixed version of 5.1, it has the same strength as 5.1 in STC but 
about 100 points stronger in very long time controls (Specially in slow blitz and Rapid). This is due to the fact that earlier 5.1 
version judges the completely drawn endgames incorrectly and blunders the game away.  The version 6.1 (NARC Singularity 6.1)
is the current strongest version, Not yet tested. 


| Engine | Rating (CCRL Blitz) | Official CCRL (40/15) rating |
|---|---|---| 
| `NARC Engine` | 2950 (approx)  | Not published for Testing |
| `NARC NEXT 4.1 ` | 3400 (approx) | 3320 (rank #168 )| 
| `NARC Atlas 4.5` | 3500 (approx) | Private | 
| `NARC Genesys 5.1 ` | 3608 (approx)| 3430 (provisional) | 
| `NARC Singularity 6.1 ` | 3643 (approx) | Pending | 



## Engine originality and dataset (Version 6.1) 

- **Code** :- Original engine created from sratch with the help of AI assistance. 
- **NNUE** :- Trained from sratch starting from random weights , using my own trainer and a NNUE architecture that I came up with. 
- **Dataset(Latest 6.1 version)** :- Custom 1.2B dataset. 
   It contains 
    1. Engines own Selfplay games ( HCE version upto NARC Genesys)  
    2. Positions from Engine games, which were relabelled by previous versions of NARC engine
    3. Positions labelled by CeylonDemon engine and its development versions.
    4. LIchess game positions (Human games), they were relabelled by NARC Engine.
    5. Lichess game positions (Human games) which were annotated by stockfish. 
    (This portion of the dataset was only rescaled by NARC engine, leaving stockfish annotations as it is  ) 


## What's new in 6.1

- **The network trained again with a simpler recipe**: the same Sentinel architecture (DRNNUE08) and the same
  dataset as 6.0 , with the plain squared-error loss, no game-result or draw targets and no weight averaging.
  - Experiments EXP-08 and EXP-09 showed that 6.0's recipe, not the architecture, held the network back.
  - Validation loss 0.014212 (6.0's network: 0.014728).
  - The draw head is still stored but untrained; it does not affect play.
- **Against NARC Singularity 6.0: +24.6 +- 12.6 Elo** (SPRT, 764 games at 8+0.08; same search, only the network
  differs).
- **About 3643 +- 12 CCRL Blitz** in the gauntlet (6.0: 3628 +- 13).
- 6.0's network is kept as `networks/narc-sentinel-6.0.nnue` (loads with `EvalFile`).
- Default `Hash` is now 256 MB (was 16 MB), better for long time controls when the GUI does not set it; `bench`
  always uses 16 MB, so its signature stays comparable.
- Bench signature: 1,048,492 nodes at depth 12.


## What's new in 6.0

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

### Other
- **Default `Hash` is 256 MB** (5.1: 16 MB), better for long time controls when the GUI does not set it.

### Strength (8+0.08, one thread)
| Test | Result |
|---|---|
| Against NARC Genesys 5.1 (SPRT, 1,396 games) | **+11.5 ± 10.0 Elo** |
| Gauntlet against nine CCRL-rated engines (CCRL Blitz scale) | **3601 ± 10** (5.1: 3608 ± 9) |

At short time controls 5.5 is about as strong as 5.1. The search fixes target long games, where 5.1 could
misjudge drawn endgames; the gain at long time controls has not been measured yet.



## Download & use

1. Download **`NARC-Engine.exe`** from this repository (or the Releases page).
2. In your UCI chess GUI (Arena, Cute Chess, BanksiaGUI, ChessBase, …):
   **Install New Engine → select `NARC-Engine.exe` → protocol UCI.**
3. For full strength, set the **`Threads`** option to your CPU core count.

### UCI options

| Option        | Default   | Meaning                                   |
|---------------|-----------|-------------------------------------------|
| Threads       | 1         | Search threads — set to your core count   |
| Hash          | 256       | Transposition table size (MB)             |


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



## Android ARM64 builds (community port)

The Android port provides two separate Bionic executables:

- **ARM64 NEON:** baseline ARMv8-A Advanced SIMD, suitable for broad 64-bit Android compatibility.
- **ARM64 DotProd:** ARMv8.2-A with `UDOT`; install only on devices that support the DotProd CPU feature.

Both variants use Android NDK r27c, API 24, 16 KB ELF load-segment alignment, and a statically linked C++ runtime. The engine's embedded network must be the NARC 6.1 DRNNUE08 Sentinel network. Place it at `networks/narc-sentinel.nnue`, or provide its direct download URL and SHA-256 when manually dispatching `.github/workflows/android.yml`. The workflow validates the network header, layout, exact serialized size, and output-weight ranges before compiling.

On Android, each persistent search worker is created with a 4 MiB pthread stack. Desktop thread creation is unchanged. The baseline NEON and DotProd executables are separate because the latter contains `UDOT` instructions and requires CPU support.

Build locally with an installed Android NDK:

```bash
ANDROID_NDK_HOME=/path/to/android-ndk-r27c \
NET=networks/narc-sentinel.nnue \
bash scripts/build-android.sh all
```

## License

NARC Series of Engines are free software under the GNU General Public License v3 or later. See See [LICENSE](LICENSE).

## Credits

- Stockfish ([official-stockfish/Stockfish](https://github.com/official-stockfish/Stockfish), GPL-3.0): the
  transposition-table replacement scheme (three 10-byte entries per 32-byte bucket, generation ageing) and the
  static exchange evaluation (`see_ge`) follow Stockfish's design; they are re-implemented in my own code.

- Piece-square table values: the public **PeSTO** tables by **Ronald Friederich**
  (RofChade).
  
- Data credit: the Lichess fishnet-evals licence (CC0) 


