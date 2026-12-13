#!/usr/bin/env python3
"""Generate gzip corpora with independently controlled compression ratio and marker density.

The corpus is used by the chunk-spacing sweep. Every file is a single gzip member made of
dynamic-Huffman deflate blocks of a fixed decoded size. Each block is either a *marker block*
or a *real block*:

* marker block: starts with a match whose distance reaches into the previous deflate window
  (32768 bytes back), followed by distance-1 matches. When the block starts a speculative chunk
  (unknown previous window), the seed match copies marker symbols and the distance-1 matches
  propagate them through the whole block. The block is therefore fully marker data.
* real block: starts with a literal followed by distance-1 matches. This flushes the marker
  frontier and never produces markers.

Both block types use distance-1 matches of the same length, so the compression ratio is controlled
by the match length and the marker density is controlled by the marker-block probability. The
Huffman code lengths are fixed to values very close to the fixed Huffman code, which keeps the
ratio predictable and still emits dynamic blocks so that the decoder's preemptive chunk stop and
the Huffman-tree ratio estimator are exercised.

The generator streams its output and only keeps a 32 KiB history window, so multi-GiB files can be
generated with little memory.

Examples
--------
    # One small file
    python3 results/benchmarks/chunk-spacing/generate_synthetic_corpus.py \
        --output-dir test-files/chunk-spacing/synth --decoded-mib 128 \
        --match-lengths 6 --marker-probs 0.5

    # A large file for an overnight run
    python3 results/benchmarks/chunk-spacing/generate_synthetic_corpus.py \
        --output-dir test-files/chunk-spacing/synth --preset nightly --jobs 2
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import random
import struct
import sys
import time
import zlib
from concurrent.futures import ProcessPoolExecutor, as_completed
from pathlib import Path

LENGTH_BASE = [
    3,
    4,
    5,
    6,
    7,
    8,
    9,
    10,
    11,
    13,
    15,
    17,
    19,
    23,
    27,
    31,
    35,
    43,
    51,
    59,
    67,
    83,
    99,
    115,
    131,
    163,
    195,
    227,
    258,
]
LENGTH_EXTRA = [0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0]
DIST_BASE = [
    1,
    2,
    3,
    4,
    5,
    7,
    9,
    13,
    17,
    25,
    33,
    49,
    65,
    97,
    129,
    193,
    257,
    385,
    513,
    769,
    1025,
    1537,
    2049,
    3073,
    4097,
    6145,
    8193,
    12289,
    16385,
    24577,
]
DIST_EXTRA = [0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13]
CL_ORDER = [16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15]

# Complete code lengths close to the fixed Huffman code. See the module docstring.
LIT_LENGTHS = [8] * 144 + [9] * 112 + [7] * 24 + [8] * 6  # symbols 0..285
LIT_LENGTHS[0] = 7
LIT_LENGTHS[1] = 7
DIST_LENGTHS = [5] * 30
DIST_LENGTHS[0] = 4
DIST_LENGTHS[1] = 4
assert sum(1 << (15 - l) for l in LIT_LENGTHS) == (1 << 15)
assert sum(1 << (15 - l) for l in DIST_LENGTHS) == (1 << 15)

# Nightly preset: coarse outer ratios, fine steps through the observed breakeven band, and a
# marker-density sweep from none to fully marker-propagating data.
# Fine steps through the breakeven band out to ratio ~60.
NIGHTLY_FOCUS_MATCH_LENGTHS = [
    3,
    4,
    5,
    6,
    7,
    8,
    9,
    10,
    11,
    12,
    14,
    16,
    18,
    20,
    22,
    24,
    28,
    32,
    40,
    48,
    56,
    64,
    72,
    80,
    88,
    96,
    112,
]
# Coarse tail out to CTU-like and beyond (up to ~170x).
NIGHTLY_TAIL_MATCH_LENGTHS = [128, 160, 192, 258]
NIGHTLY_MATCH_LENGTHS = NIGHTLY_FOCUS_MATCH_LENGTHS + NIGHTLY_TAIL_MATCH_LENGTHS
NIGHTLY_MARKER_PROBS = [0.0, 0.01, 0.03, 0.1, 0.3, 1.0]


def bit_reverse(x: int, n: int) -> int:
    r = 0
    for _ in range(n):
        r = (r << 1) | (x & 1)
        x >>= 1
    return r


def canonical_codes(lengths: list[int]) -> list[int]:
    maxlen = max(lengths) if lengths else 0
    bl_count = [0] * (maxlen + 1)
    for l in lengths:
        if l:
            bl_count[l] += 1
    code = 0
    next_code = [0] * (maxlen + 1)
    for bits in range(1, maxlen + 1):
        code = (code + bl_count[bits - 1]) << 1
        next_code[bits] = code
    codes = [0] * len(lengths)
    for sym, l in enumerate(lengths):
        if l:
            codes[sym] = next_code[l]
            next_code[l] += 1
    return codes


def huffman_lengths(freqs: list[int]) -> list[int]:
    import heapq
    import itertools

    n = len(freqs)
    items = [(f, i) for i, f in enumerate(freqs) if f > 0]
    if not items:
        return [0] * n
    if len(items) == 1:
        used = {i for _, i in items}
        dummy = next(i for i in range(n) if i not in used)
        items.append((0, dummy))
    counter = itertools.count()
    heap = [(f, next(counter), i) for f, i in items]
    heapq.heapify(heap)
    while len(heap) > 1:
        f1, _, a = heapq.heappop(heap)
        f2, _, b = heapq.heappop(heap)
        heapq.heappush(heap, (f1 + f2, next(counter), (a, b)))
    root = heap[0][2]
    lengths = [0] * n

    def walk(node, depth):
        if isinstance(node, int):
            lengths[node] = max(1, depth)
        else:
            walk(node[0], depth + 1)
            walk(node[1], depth + 1)

    walk(root, 0)
    return lengths


def length_code(length: int) -> tuple[int, int, int]:
    for i in range(len(LENGTH_BASE) - 1, -1, -1):
        if length >= LENGTH_BASE[i]:
            return 257 + i, LENGTH_EXTRA[i], LENGTH_BASE[i]
    raise ValueError(length)


def distance_code(distance: int) -> tuple[int, int, int]:
    for i in range(len(DIST_BASE) - 1, -1, -1):
        if distance >= DIST_BASE[i]:
            return i, DIST_EXTRA[i], DIST_BASE[i]
    raise ValueError(distance)


class BitWriter:
    def __init__(self) -> None:
        self.acc = 0
        self.nbits = 0
        self.buf = bytearray()

    def _flush(self) -> None:
        nbytes = self.nbits >> 3
        if nbytes:
            self.buf += (self.acc & ((1 << (nbytes << 3)) - 1)).to_bytes(nbytes, "little")
            self.acc >>= nbytes << 3
            self.nbits -= nbytes << 3

    def write(self, value: int, n: int) -> None:
        if n == 0:
            return
        self.acc |= (value & ((1 << n) - 1)) << self.nbits
        self.nbits += n
        self._flush()

    def write_repeated(self, pattern: int, plen: int, count: int) -> None:
        if count <= 0:
            return
        if count == 1:
            self.write(pattern, plen)
            return
        block = (pattern * ((1 << (plen * count)) - 1)) // ((1 << plen) - 1)
        self.acc |= block << self.nbits
        self.nbits += plen * count
        self._flush()

    def take_buf(self) -> bytes:
        out = bytes(self.buf)
        self.buf.clear()
        return out

    def byte_align(self) -> None:
        if self.nbits:
            self.write(0, 8 - self.nbits)


LIT_CODES = canonical_codes(LIT_LENGTHS)
DIST_CODES = canonical_codes(DIST_LENGTHS)


def _lit_pattern(sym: int) -> tuple[int, int]:
    l = LIT_LENGTHS[sym]
    return bit_reverse(LIT_CODES[sym], l), l


LIT_PATTERN = [_lit_pattern(s) for s in range(286)]
EOB_PATTERN = LIT_PATTERN[256]


def match_pattern(length: int, distance: int) -> tuple[int, int]:
    lc, lex, lbase = length_code(length)
    dc, dex, dbase = distance_code(distance)
    pattern = LIT_PATTERN[lc][0]
    plen = LIT_PATTERN[lc][1]
    if lex:
        pattern |= (length - lbase) << plen
        plen += lex
    pattern |= bit_reverse(DIST_CODES[dc], DIST_LENGTHS[dc]) << plen
    plen += DIST_LENGTHS[dc]
    if dex:
        pattern |= (distance - dbase) << plen
        plen += dex
    return pattern, plen


def _build_header_pattern() -> tuple[int, int]:
    combined = LIT_LENGTHS + DIST_LENGTHS
    cl_freq = [0] * 19
    for l in combined:
        cl_freq[l] += 1
    cl_lengths = huffman_lengths(cl_freq)
    cl_codes = canonical_codes(cl_lengths)
    last = 18
    while last > 3 and cl_lengths[CL_ORDER[last]] == 0:
        last -= 1
    hclen = last - 3
    acc = 0
    nbits = 0

    def put(value: int, n: int) -> None:
        nonlocal acc, nbits
        acc |= (value & ((1 << n) - 1)) << nbits
        nbits += n

    put(len(LIT_LENGTHS) - 257, 5)
    put(len(DIST_LENGTHS) - 1, 5)
    put(hclen, 4)
    for i in range(hclen + 4):
        put(cl_lengths[CL_ORDER[i]], 3)
    for l in combined:
        put(bit_reverse(cl_codes[l], cl_lengths[l]), cl_lengths[l])
    return acc, nbits


HEADER_PATTERN, HEADER_BITS = _build_header_pattern()


def _write_run(w: BitWriter, length: int, distance: int, lm: int) -> int:
    """Write ``length`` bytes as matches of length ``lm``; return the covered byte count."""
    covered = 0
    if length >= lm:
        pat, plen = match_pattern(lm, distance)
        count = length // lm
        w.write_repeated(pat, plen, count)
        covered = count * lm
    remaining = length - covered
    if remaining >= 3:
        pat, plen = match_pattern(remaining, distance)
        w.write(pat, plen)
        covered += remaining
    return covered


def ratio_for_match_len(match_len: int) -> float:
    """Analytic ratio for a distance-1 run with the fixed-like code lengths (header excluded)."""
    lc, lex, _ = length_code(match_len)
    bits = LIT_LENGTHS[lc] + lex + DIST_LENGTHS[0]
    return match_len / (bits / 8.0)


def generate_one(
    out_path: str | Path,
    decoded_mib: int,
    block_kib: int,
    match_len: int,
    marker_prob: float,
    seed: int = 1,
    verify_path: str | Path | None = None,
) -> dict:
    """Generate one deterministic file and return its manifest entry."""
    out_path = Path(out_path)
    block_size = block_kib * 1024
    n_blocks = (decoded_mib * 1024 * 1024) // block_size
    total = n_blocks * block_size
    if n_blocks < 1:
        raise ValueError("decoded size is smaller than one block")
    if not 3 <= match_len <= 258:
        raise ValueError("match_len must be in 3..258")
    if not 0.0 <= marker_prob <= 1.0:
        raise ValueError("marker_prob must be in 0..1")

    rng = random.Random(seed)
    w = BitWriter()
    hasher = hashlib.sha256()
    verify = open(verify_path, "wb") if verify_path else None
    crc = 0
    hist = bytearray()  # last 32768 decoded bytes, in order
    marker_blocks = 0
    marker_bytes = 0

    out_path.parent.mkdir(parents=True, exist_ok=True)
    with open(out_path, "wb") as f:
        header = struct.pack("<BBBBIBB", 0x1F, 0x8B, 8, 0, 0, 0, 255)
        f.write(header)
        hasher.update(header)

        for b in range(n_blocks):
            is_marker = (b > 0) and (rng.random() < marker_prob)
            if is_marker:
                marker_blocks += 1
            w.write(0 | (2 << 1), 3)  # BFINAL=0, BTYPE=10 (dynamic Huffman)
            w.write(HEADER_PATTERN, HEADER_BITS)

            if is_marker:
                seed_len = min(match_len, 258)
                seed_bytes = bytes(hist[:seed_len])
                if len(seed_bytes) != seed_len:
                    raise RuntimeError("marker seed history is too short")
                sp, sl = match_pattern(seed_len, 32768)
                w.write(sp, sl)
                last = seed_bytes[-1]
                covered = seed_len + _write_run(w, block_size - seed_len, 1, match_len)
                # The 0..2 byte tail is encoded as literals of the same run byte.
                for _ in range(block_size - covered):
                    w.write(*LIT_PATTERN[last])
                block = seed_bytes + bytes([last]) * (block_size - seed_len)
                marker_bytes += block_size
            else:
                x = rng.getrandbits(8)
                w.write(*LIT_PATTERN[x])
                covered = 1 + _write_run(w, block_size - 1, 1, match_len)
                for _ in range(block_size - covered):
                    w.write(*LIT_PATTERN[x])
                block = bytes([x]) * block_size

            w.write(*EOB_PATTERN)
            crc = zlib.crc32(block, crc)
            hasher.update(block)
            if verify is not None:
                verify.write(block)

            # Keep only the last 32 KiB of decoded history for the next marker seed.
            hist += block
            if len(hist) > 32768:
                del hist[:-32768]

            data = w.take_buf()
            if data:
                f.write(data)

        # Final empty dynamic block.
        w.write(1 | (2 << 1), 3)
        w.write(HEADER_PATTERN, HEADER_BITS)
        w.write(*EOB_PATTERN)
        w.byte_align()
        data = w.take_buf()
        if data:
            f.write(data)
        footer = struct.pack("<II", crc & 0xFFFFFFFF, total & 0xFFFFFFFF)
        f.write(footer)

    if verify is not None:
        verify.close()

    compressed = out_path.stat().st_size
    return {
        "file": out_path.name,
        "path": str(out_path),
        "decoded_bytes": total,
        "compressed_bytes": compressed,
        "ratio": total / compressed,
        "block_bytes": block_size,
        "match_len": match_len,
        "marker_prob": marker_prob,
        "seed": seed,
        "marker_blocks": marker_blocks,
        "n_blocks": n_blocks,
        "marker_bytes_estimate": marker_bytes,
        "sha256": hasher.hexdigest(),
        "created": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime()),
    }


def _job(args_tuple):
    return generate_one(*args_tuple)


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--output-dir", type=Path, default=Path("test-files/chunk-spacing/synth"))
    ap.add_argument("--decoded-mib", type=int, default=128)
    ap.add_argument("--block-kib", type=int, default=256)
    ap.add_argument(
        "--match-lengths", type=str, default=None, help="comma-separated distance-1 match lengths, e.g. 3,4,6,8,12"
    )
    ap.add_argument(
        "--marker-probs", type=str, default=None, help="comma-separated marker-block probabilities, e.g. 0,0.25,0.5,1"
    )
    ap.add_argument(
        "--preset",
        choices=["nightly"],
        default=None,
        help="nightly = coarse ratios plus fine steps through the breakeven band",
    )
    ap.add_argument("--seed", type=int, default=1)
    ap.add_argument("--jobs", type=int, default=1)
    ap.add_argument("--overwrite", action="store_true")
    ap.add_argument("--verify", action="store_true", help="also write <file>.ref with the decoded bytes (debug only)")
    ap.add_argument("--manifest", type=Path, default=None, help="default: <output-dir>/manifest.json")
    args = ap.parse_args()

    if args.preset == "nightly":
        match_lengths = NIGHTLY_MATCH_LENGTHS
        marker_probs = NIGHTLY_MARKER_PROBS
    else:
        match_lengths = [int(x) for x in (args.match_lengths or "6").split(",") if x.strip()]
        marker_probs = [float(x) for x in (args.marker_probs or "0.5").split(",") if x.strip()]

    out_dir = args.output_dir
    out_dir.mkdir(parents=True, exist_ok=True)
    manifest_path = args.manifest or (out_dir / "manifest.json")
    entries: dict[str, dict] = {}
    if manifest_path.exists() and not args.overwrite:
        try:
            entries = {e["file"]: e for e in json.loads(manifest_path.read_text())}
        except Exception:
            entries = {}

    jobs = []
    for lm in match_lengths:
        for mp in marker_probs:
            name = f"m{lm:02d}p{int(round(mp * 100)):03d}.gz"
            out = out_dir / name
            if out.exists() and not args.overwrite:
                # Keep existing manifest entries. A missing entry is created below.
                if name in entries and entries[name].get("match_len") == lm:
                    continue
            verify_path = (out_dir / (name + ".ref")) if args.verify else None
            jobs.append((out, args.decoded_mib, args.block_kib, lm, mp, args.seed, verify_path))

    print(
        f"generating {len(jobs)} files in {out_dir} "
        f"({args.decoded_mib} MiB decoded, {args.block_kib} KiB blocks, jobs={args.jobs})",
        flush=True,
    )

    def record(entry: dict) -> None:
        entries[entry["file"]] = entry
        manifest_path.write_text(json.dumps(sorted(entries.values(), key=lambda e: e["file"]), indent=2) + "\n")

    if args.jobs <= 1:
        for i, job in enumerate(jobs, 1):
            entry = generate_one(*job)
            record(entry)
            print(
                f"[{i}/{len(jobs)}] {entry['file']}: {entry['decoded_bytes']/2**20:.0f} MiB -> "
                f"{entry['compressed_bytes']/2**20:.2f} MiB, ratio {entry['ratio']:.2f}",
                flush=True,
            )
    else:
        with ProcessPoolExecutor(max_workers=args.jobs) as pool:
            futures = {pool.submit(_job, job): job for job in jobs}
            for i, future in enumerate(as_completed(futures), 1):
                entry = future.result()
                record(entry)
                print(
                    f"[{i}/{len(jobs)}] {entry['file']}: {entry['decoded_bytes']/2**20:.0f} MiB -> "
                    f"{entry['compressed_bytes']/2**20:.2f} MiB, ratio {entry['ratio']:.2f}",
                    flush=True,
                )

    print(f"manifest: {manifest_path}", flush=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
