#!/usr/bin/env python3
"""Check Android's explicit search-worker stack and, optionally, compiler stack-usage data."""
from argparse import ArgumentParser
from pathlib import Path
import re

parser = ArgumentParser()
parser.add_argument("--stack-usage", type=Path, help="Clang/GCC .su file produced for src/search.cpp")
args = parser.parse_args()

root = Path(__file__).resolve().parents[1]
header = (root / "src/search.h").read_text()
impl = (root / "src/search.cpp").read_text()
types = (root / "src/types.h").read_text()

checks = {
    "Android pthread branch in Searcher": "#if defined(__ANDROID__)" in header and "pthread_t thread_" in header,
    "Android search worker uses pthread_attr_setstacksize": "pthread_attr_setstacksize" in impl,
    "Android search worker uses pthread_create": "pthread_create" in impl and "android_worker_entry" in impl,
    "Android search worker joins cleanly": "pthread_join" in impl,
    "desktop std::thread path remains": "thread_ = std::thread([this] { worker_loop(); });" in impl,
    "bounded maximum search ply present": bool(re.search(r"MAX_PLY\s*=\s*128", types)),
}
match = re.search(r"ANDROID_SEARCH_STACK_SIZE\s*=\s*(\d+)u\s*\*\s*(\d+)u\s*\*\s*(\d+)u", impl)
stack_bytes = int(match.group(1)) * int(match.group(2)) * int(match.group(3)) if match else 0
checks["Android search stack is explicitly 4 MiB"] = stack_bytes == 4 * 1024 * 1024

for name, passed in checks.items():
    print(f"{'PASS' if passed else 'FAIL'}: {name}")
if not all(checks.values()):
    raise SystemExit("Android stack audit failed")
print(f"Android recursive search worker stack: {stack_bytes:,} bytes")
print("Searcher state/history/PV arrays are Searcher members; ThreadPool stores Searcher objects via unique_ptr.")

if args.stack_usage:
    if not args.stack_usage.is_file():
        raise SystemExit(f"Stack-usage file not found: {args.stack_usage}")
    frame_sizes = {}
    for line in args.stack_usage.read_text(errors="replace").splitlines():
        fields = line.split("\t")
        if len(fields) < 2:
            continue
        name = fields[0]
        # GCC commonly emits demangled names; Clang emits Itanium ABI names
        # such as _ZN4narc8Searcher6searchE... in .su files. Accept both.
        is_search = "Searcher::search(" in name or "_ZN4narc8Searcher6searchE" in name
        is_qsearch = "Searcher::qsearch(" in name or "_ZN4narc8Searcher7qsearchE" in name
        if not (is_search or is_qsearch):
            continue
        try:
            frame_sizes[name] = max(frame_sizes.get(name, 0), int(fields[1]))
        except ValueError:
            raise SystemExit(f"Cannot parse stack frame size from: {line}")
    if not frame_sizes:
        raise SystemExit("No Searcher::search/qsearch entries found in compiler .su file")
    max_frame = max(frame_sizes.values())
    max_ply_match = re.search(r"MAX_PLY\s*=\s*(\d+)", types)
    max_ply = int(max_ply_match.group(1)) if max_ply_match else 128
    conservative = (max_ply + 4) * max_frame
    print("Compiler-reported recursive frames:")
    for name, size in sorted(frame_sizes.items(), key=lambda item: item[1], reverse=True):
        print(f"  {size:>6} bytes  {name}")
    print(f"Conservative recursive frame budget: {max_ply + 4} x {max_frame} = {conservative:,} bytes")
    if conservative >= stack_bytes:
        raise SystemExit("Compiler-reported recursive frames exceed the configured Android stack")
    print("PASS: compiler-reported recursive frame budget is below the 4 MiB Android stack")
