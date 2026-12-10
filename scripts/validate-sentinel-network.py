#!/usr/bin/env python3
"""Validate the NARC Singularity DRNNUE08 Sentinel network before embedding it."""
from __future__ import annotations

import argparse
import hashlib
import struct
import sys
from pathlib import Path


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("network", type=Path)
    parser.add_argument("--sha256", default="", help="Optional expected SHA-256 hex digest")
    args = parser.parse_args()

    path = args.network
    if not path.is_file() or path.stat().st_size < 60:
        raise SystemExit(f"ERROR: network is missing or shorter than its DRNNUE08 header: {path}")
    data = path.read_bytes()
    if data[:8] != b"DRNNUE08":
        raise SystemExit(f"ERROR: expected DRNNUE08 Sentinel network, got {data[:8]!r}")

    (inputs, hidden, buckets, king_buckets, qa, qb, scale, shared,
     pawn_units, pawn_features, pawn_classes, kp_units, kp_features) = struct.unpack_from("<13I", data, 8)
    expected_header = (12288, 1024, 32, 16, 255, 64, 400, 768, 64, 792, 4, 32, 704)
    actual_header = (inputs, hidden, buckets, king_buckets, qa, qb, scale, shared,
                     pawn_units, pawn_features, pawn_classes, kp_units, kp_features)
    if actual_header != expected_header:
        raise SystemExit(
            "ERROR: network shape is not the NARC 6.x Sentinel layout.\n"
            f"Expected: {expected_header}\nActual:   {actual_header}"
        )

    # This mirrors the byte-count expression in src/nnue.cpp::parse07(v8=true).
    pb = buckets * 2
    expected_size = (
        60
        + 2 * 768 * shared
        + 2 * inputs * (hidden - shared)
        + 2 * hidden
        + 2 * pawn_features * pawn_units
        + 2 * pawn_units
        + 2 * pb * hidden
        + 2 * pb * pawn_units
        + 4 * buckets
        + 2 * kp_features * kp_units
        + 2 * kp_units
        + 2 * pb * kp_units
        + 2 * pb * pawn_units
        + 2 * pb * kp_units
        + 4 * buckets
    )
    if len(data) != expected_size:
        raise SystemExit(
            f"ERROR: DRNNUE08 size mismatch: expected {expected_size:,} bytes, got {len(data):,}"
        )

    digest = hashlib.sha256(data).hexdigest()
    if args.sha256:
        wanted = args.sha256.strip().lower()
        if len(wanted) != 64 or any(c not in "0123456789abcdef" for c in wanted):
            raise SystemExit("ERROR: --sha256 must be a 64-character hexadecimal digest")
        if digest != wanted:
            raise SystemExit(f"ERROR: network SHA-256 mismatch: expected {wanted}, got {digest}")

    # Report the output-head ranges for diagnostics. DRNNUE08 stores them as
    # signed int16; values outside [-127,127] are valid and are handled exactly
    # by the widened NEON / UDOT decomposition kernels.
    off = 60 + 2 * 768 * shared + 2 * inputs * (hidden - shared) + 2 * hidden
    off += 2 * pawn_features * pawn_units + 2 * pawn_units
    output_main_count = pb * hidden
    output_main = memoryview(data)[off:off + 2 * output_main_count]
    off += 2 * output_main_count
    output_pawn_count = pb * pawn_units
    output_pawn = memoryview(data)[off:off + 2 * output_pawn_count]
    off += 2 * output_pawn_count + 4 * buckets
    off += 2 * kp_features * kp_units + 2 * kp_units
    output_kp_count = pb * kp_units
    output_kp = memoryview(data)[off:off + 2 * output_kp_count]
    off += 2 * output_kp_count
    draw_pawn = memoryview(data)[off:off + 2 * output_pawn_count]
    off += 2 * output_pawn_count
    draw_kp = memoryview(data)[off:off + 2 * output_kp_count]

    def weight_range(block: memoryview) -> tuple[int, int]:
        values = struct.unpack("<" + "h" * (len(block) // 2), block)
        return min(values), max(values)

    for label, block in (("main output", output_main), ("pawn output", output_pawn),
                         ("king-pawn output", output_kp), ("draw pawn", draw_pawn),
                         ("draw king-pawn", draw_kp)):
        low, high = weight_range(block)
        print(f"{label} signed-int16 range: [{low}, {high}]")

    print(f"Validated NARC DRNNUE08 Sentinel network: {path}")
    print(f"Size: {len(data):,} bytes")
    print(f"Shape: hidden={hidden}, shared={shared}, king-lane={hidden-shared}, pawn={pawn_units}, king-pawn={kp_units}")
    print(f"SHA-256: {digest}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
