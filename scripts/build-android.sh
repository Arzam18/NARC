#!/usr/bin/env bash
# Build NARC Singularity 6.1 for Android Bionic ARM64: baseline NEON and optional DotProd.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
cd "$ROOT"

: "${ANDROID_NDK_HOME:=${ANDROID_NDK_ROOT:-}}"
: "${ANDROID_API:=24}"
: "${NET:=$ROOT/networks/narc-sentinel.nnue}"
: "${OUT_ROOT:=$ROOT/build/android-arm64}"
MODE="${1:-all}"

if [[ -z "$ANDROID_NDK_HOME" || ! -d "$ANDROID_NDK_HOME/toolchains/llvm/prebuilt/linux-x86_64" ]]; then
  echo "ERROR: ANDROID_NDK_HOME must point to an installed Linux-host Android NDK." >&2
  exit 1
fi
TOOLCHAIN="$ANDROID_NDK_HOME/toolchains/llvm/prebuilt/linux-x86_64/bin"
CXX="$TOOLCHAIN/aarch64-linux-android${ANDROID_API}-clang++"
CC="$TOOLCHAIN/aarch64-linux-android${ANDROID_API}-clang"
STRIP="$TOOLCHAIN/llvm-strip"
READELF="$TOOLCHAIN/llvm-readelf"
OBJDUMP="$TOOLCHAIN/llvm-objdump"
for tool in "$CXX" "$CC" "$STRIP" "$READELF" "$OBJDUMP"; do
  [[ -x "$tool" ]] || { echo "ERROR: required NDK tool missing: $tool" >&2; exit 1; }
done
[[ -s "$NET" ]] || {
  echo "ERROR: NARC Singularity 6.1 DRNNUE08 network not found: $NET" >&2
  echo "Provide NET=/path/to/the-6.1-Sentinel-network.nnue or add networks/narc-sentinel.nnue." >&2
  exit 1
}
if [[ -n "${NETWORK_SHA256:-}" ]]; then
  python3 scripts/validate-sentinel-network.py "$NET" --sha256 "$NETWORK_SHA256"
else
  python3 scripts/validate-sentinel-network.py "$NET"
fi
python3 scripts/check-android-stack.py

build_one() {
  # With `set -u`, do not reference $variant in the same `local` statement
  # that assigns it: Bash expands all right-hand sides before assignments.
  local variant="$1" arch="$2"
  local out_dir="$OUT_ROOT/$variant"
  local out="$out_dir/narc-singularity-6.1-android-arm64-$variant"
  local tbobj="$out_dir/tbprobe.o"
  mkdir -p "$out_dir"
  echo "=== NARC Singularity 6.1 Android ARM64 $variant ==="
  echo "Target: aarch64-linux-android${ANDROID_API} (Bionic)"
  echo "Architecture: $arch"
  echo "Network: $NET"

  "$CC" -std=gnu11 -O3 -DNDEBUG -w -pthread \
    -march="$arch" -Isrc/fathom -c src/fathom/tbprobe.c -o "$tbobj"

  "$CXX" -std=c++20 -O3 -DNDEBUG -pthread \
    -march="$arch" -mtune=cortex-a76 \
    -fstack-protector-strong -ffunction-sections -fdata-sections \
    -D_FORTIFY_SOURCE=2 -Isrc/fathom \
    "-DNARC_NET=\"$NET\"" "-DNARC_TAG=\"Android ARM64 $variant\"" \
    src/*.cpp "$tbobj" -o "$out" \
    -static-libstdc++ -Wl,--gc-sections \
    -Wl,-z,relro,-z,now,-z,noexecstack,-z,max-page-size=16384,-z,common-page-size=16384

  [[ -s "$out" ]]
  "$READELF" -h "$out" > "$out_dir/elf-header.txt"
  grep -q 'AArch64' "$out_dir/elf-header.txt"
  grep -q 'DYN' "$out_dir/elf-header.txt"
  "$READELF" -lW "$out" > "$out_dir/program-headers.txt"
  grep -Fq '/system/bin/linker64' "$out_dir/program-headers.txt"
  "$READELF" -dW "$out" > "$out_dir/dynamic-dependencies.txt"
  if grep -Fq 'libc++_shared.so' "$out_dir/dynamic-dependencies.txt"; then
    echo 'ERROR: Android binary still depends on libc++_shared.so' >&2
    exit 1
  fi
  python3 - "$out_dir/program-headers.txt" <<'PY'
import sys
alignments = []
for line in open(sys.argv[1], encoding="utf-8"):
    fields = line.split()
    if fields and fields[0] == "LOAD":
        alignments.append(int(fields[-1], 16))
if not alignments or any(a < 0x4000 for a in alignments):
    raise SystemExit("ERROR: no PT_LOAD segments or a segment is aligned below 16 KiB")
print("PT_LOAD alignment:", ", ".join(hex(x) for x in alignments))
PY
  "$OBJDUMP" -d "$out" > "$out_dir/disassembly.txt"
  if [[ "$variant" == dotprod ]]; then
    grep -Eiq '\budot\b' "$out_dir/disassembly.txt" || {
      echo 'ERROR: DotProd executable contains no UDOT instruction' >&2; exit 1;
    }
  else
    grep -Eiq '\b(add|sub|saddl|ssubl|smlal|mul)[[:space:]]+v[0-9]+' "$out_dir/disassembly.txt" || {
      echo 'ERROR: baseline executable contains no expected NEON vector instruction' >&2; exit 1;
    }
    if grep -Eiq '\b(udot|sdot)\b' "$out_dir/disassembly.txt"; then
      echo 'ERROR: baseline NEON executable unexpectedly contains DotProd instructions' >&2; exit 1
    fi
  fi

  "$STRIP" --strip-debug "$out"
  file "$out" | tee "$out_dir/file.txt"
  sha256sum "$out" | tee "$out_dir/SHA256SUMS"
  cat > "$out_dir/BUILD-INFO.txt" <<INFO
Engine: NARC Singularity 6.1
Platform: Android ARM64 (arm64-v8a), API ${ANDROID_API}+
Compiler: Android NDK Clang
NDK: ${ANDROID_NDK_HOME##*/}
Optimization: -O3 -DNDEBUG
Target architecture: ${arch}
CPU tuning: Cortex-A76
NNUE: NARC DRNNUE08 Sentinel 6.1 network, embedded at compile time
NNUE layout: hidden=1024, shared=768, king-lane=256, pawn-lane=64, king-pawn-lane=32
NEON: AArch64 NEON accumulator row updates and exact SCReLU output kernel.
Dotprod: ${variant}; UDOT exact signed-i16-weight decomposition is enabled only in the DotProd build.
C++ runtime: statically linked libc++; Android Bionic remains dynamic.
Search worker stack: 4 MiB on Android; desktop std::thread behavior unchanged.
INFO
}

case "$MODE" in
  all) build_one neon armv8-a+simd; build_one dotprod armv8.2-a+dotprod ;;
  neon) build_one neon armv8-a+simd ;;
  dotprod) build_one dotprod armv8.2-a+dotprod ;;
  *) echo "Usage: $0 [all|neon|dotprod]" >&2; exit 2 ;;
esac
