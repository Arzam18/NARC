# NARC Singularity 6.1 Android ARM64 verification

## Source and implementation

- The target source is the new NARC Singularity 6.1 tree, not the older Genesys
  5.1 tree.
- Existing x86 AVX2 and scalar paths remain present.
- AArch64 NEON row updates use vector int16 additions/subtractions and retain
  wrapping int16 semantics.
- The baseline NEON SCReLU kernel uses int32 intermediate products and widens
  to int64 before accumulation; it does not narrow the signed int16 model weights.
- The DotProd SCReLU path uses an exact UDOT decomposition. It splits the
  unsigned activation-square bytes and the signed int16 output weights into
  unsigned-byte components with a signed-high-byte bias correction.
- DRNNUE08 output heads are serialized as signed int16. The initial workflow
  incorrectly assumed they were restricted to [-127,127]; the supplied 6.1
  network disproved that assumption. The parser now accepts the complete signed
  int16 range. Main SCReLU uses exact widened arithmetic on AVX2 and NEON, and
  an exact four-UDOT decomposition on ARMv8.2. Auxiliary pawn, king-pawn and
  draw heads accumulate in int64. The validator reports the observed ranges
  instead of rejecting valid full-range weights.
- Pawn and king-pawn output heads remain on the portable source implementation.

## Network requirement

The uploaded new-source archive did not contain `networks/narc-sentinel.nnue`.
The validation script expects the DRNNUE08 Sentinel layout:

- Inputs: 12,288
- Hidden units: 1,024
- Output buckets: 32
- King buckets: 16
- QA/QB/scale: 255/64/400
- Shared/king/pawn/king-pawn units: 768/256/64/32
- Pawn features/classes: 792/4
- King-pawn features: 704
- Serialized size: 7,775,740 bytes

The workflow requires the exact 6.1 network, supplied in the repository at
`networks/narc-sentinel.nnue` or through `workflow_dispatch` input `network_url`.
An optional SHA-256 input is enforced when supplied. The 5.1/6.0 network must
not be substituted for the 6.1 model. No network file is included in these
source packages.

## Stack audit

- Android search workers are created with `pthread_attr_setstacksize` at 4 MiB.
- Desktop keeps its original `std::thread` path.
- Searcher state, histories and PV arrays are members of heap-allocated
  Searcher objects rather than automatic recursive locals.
- `MAX_PLY` is 128 and the compiler-generated stack audit checks both recursive
  `search` and `qsearch` frames.
- Clang 17 `-fstack-usage` output was parsed successfully, including Clang's
  mangled Itanium ABI names. Measured host-Clang frames:
  - `Searcher::search`: 3,352 bytes
  - `Searcher::qsearch`: 2,360 bytes
  - Conservative bound: 132 x 3,352 = 442,464 bytes, below 4 MiB.

This is a compiler-generated frame budget, not an Android device stack
watermark. A deep-search stress test in DroidFish remains necessary.

## Local checks completed

- Host C++20 build with a structurally valid temporary DRNNUE08 test fixture.
- Host UCI handshake: `uciok`, `readyok`.
- Perft suite: all seven positions passed; 609,464,426 total nodes.
- Host bench smoke test: 11,060 nodes.
- Android pthread branch selected with `__ANDROID__` compiled and completed UCI
  and bench smoke tests on the host pthread implementation.
- Stack source audit passed.
- Clang 17 `-fstack-usage` audit passed: 442,464-byte conservative recursive
  frame budget under the 4 MiB configured stack.
- UDOT arithmetic decomposition passed edge cases, 100,000 deterministic
  randomized full-int16 comparisons, and 2,000 full-width vector-sum checks.
- The exact AVX2 full-int16 SCReLU implementation passed edge cases and 1,000
  randomized 1024-wide differential tests against the scalar expression.
- The network validator accepted a synthetic, size/shape-correct DRNNUE08 file
  with main and auxiliary output values 300, -512, 1024, -2048 and 4096. The
  fixture verified that full-int16 weights are no longer rejected; it is not
  the trained Sentinel network and is not included in the deliverables.
- All engine C++ translation units passed x86 AVX2 syntax checks after the
  full-int16 parser and arithmetic changes; the modified `src/nnue.cpp` also
  compiled to an optimized AVX2 object.
- Isolated AArch64 Clang code-generation checks confirmed NEON instructions in
  the baseline kernel and UDOT instructions in the DotProd kernel; baseline
  code had no UDOT.
- Workflow YAML parsed; all inline workflow shell blocks and build shell scripts
  passed `bash -n`; Python validators passed bytecode compilation. The workflow
  now runs the AVX2 differential test as part of host validation.
- Modified-only and complete-source archives were checked for integrity.

## Not yet verified

- Full Android NDK r27c link on GitHub Actions.
- Final Android ELF interpreter, dependency, 16 KiB PT_LOAD and disassembly
  checks on the actual linked Android binaries.
- Loading the real 6.1 network in the Android executable.
- DroidFish UCI startup, NNUE evaluation, multi-thread behavior, and deep-search
  stack stress on a physical Android device.

The temporary zero-parameter and signed-int16 test fixtures used only for local
validator/build investigation were removed before packaging and are not included
in either archive. The actual trained 6.1 network is still required in CI.
