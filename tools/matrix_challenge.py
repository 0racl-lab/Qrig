# SPDX-License-Identifier: MIT OR Apache-2.0
# Copyright (c) 2026 0racl-lab
"""
matrix_challenge.py - reference implementation of QRig's proof-of-service challenge.

  python3 tools/matrix_challenge.py demo            # honest machine passes, cheaters fail
  python3 tools/matrix_challenge.py demo --n 1024   # bigger matrix

Machine side:
  1. build A and B (n x n, int8) deterministically from the challenge seed
  2. compute C = A x B (on a GPU in production; numpy here)
  3. commit the Merkle root of C's entries

Checker side, after the contract has picked k entries from the committed root:
  4. the machine sends C[i][j] for each picked entry plus its Merkle proof
  5. the checker verifies each proof against the root and recomputes C[i][j] as one
     dot product of length n: cheap on any CPU, no GPU needed

Production differences: the contract derives the seed and picks entries with K12 and tick
entropy; this tool uses SHA-256 for both so it runs anywhere. The matrix-building rule and
the Merkle layout are what nodes and checkers must agree on byte for byte.
"""

import argparse
import hashlib
import time

import numpy as np

K_ENTRIES = 8


# ------------------------------------------------------------------ matrices from a seed

def matrix_from_seed(seed: bytes, label: bytes, n: int) -> np.ndarray:
    """n x n int8 matrix from a SHA-256 counter stream. Same seed, same matrix, everywhere."""
    need = n * n
    blocks = (need + 31) // 32
    stream = b"".join(hashlib.sha256(seed + label + i.to_bytes(8, "little")).digest() for i in range(blocks))
    return np.frombuffer(stream[:need], dtype=np.int8).reshape(n, n)


def compute_c(a: np.ndarray, b: np.ndarray) -> np.ndarray:
    """The GPU's job. Exact int64 result (entries fit easily: n * 127 * 128)."""
    return a.astype(np.int64) @ b.astype(np.int64)


# ------------------------------------------------------------------ Merkle tree over C

def leaf(i: int, j: int, value: int) -> bytes:
    return hashlib.sha256(b"QRIG-LEAF" + i.to_bytes(4, "little") + j.to_bytes(4, "little")
                          + int(value).to_bytes(8, "little", signed=True)).digest()


def node(left: bytes, right: bytes) -> bytes:
    return hashlib.sha256(b"QRIG-NODE" + left + right).digest()


def build_tree(c: np.ndarray):
    """Returns all levels, leaves first. Odd levels duplicate their last node."""
    n = c.shape[0]
    level = [leaf(i, j, c[i, j]) for i in range(n) for j in range(n)]
    levels = [level]
    while len(level) > 1:
        if len(level) % 2:
            level = level + [level[-1]]
        level = [node(level[k], level[k + 1]) for k in range(0, len(level), 2)]
        levels.append(level)
    return levels


def proof_for(levels, index: int):
    path = []
    for level in levels[:-1]:
        lvl = level + [level[-1]] if len(level) % 2 else level
        sibling = index ^ 1
        path.append(lvl[sibling])
        index //= 2
    return path


def verify_proof(root: bytes, i: int, j: int, n: int, value: int, path) -> bool:
    h = leaf(i, j, value)
    index = i * n + j
    for sib in path:
        h = node(h, sib) if index % 2 == 0 else node(sib, h)
        index //= 2
    return h == root


# ------------------------------------------------------------------ the challenge round

def pick_entries(root: bytes, n: int, k: int = K_ENTRIES):
    """Entries chosen AFTER the root is committed, so the machine can't prepare only those."""
    picks = []
    for t in range(k):
        d = hashlib.sha256(b"QRIG-PICK" + root + t.to_bytes(4, "little")).digest()
        picks.append((int.from_bytes(d[:8], "little") % n, int.from_bytes(d[8:16], "little") % n))
    return picks


def machine_respond(seed: bytes, n: int, cheat_fraction: float = 0.0, rng=None):
    """Honest machine computes C. A cheater fills a fraction of C with junk to save work."""
    a = matrix_from_seed(seed, b"A", n)
    b = matrix_from_seed(seed, b"B", n)
    t0 = time.perf_counter()
    c = compute_c(a, b)
    compute_s = time.perf_counter() - t0
    if cheat_fraction > 0:
        mask = rng.random(c.shape) < cheat_fraction
        c = np.where(mask, rng.integers(-1000, 1000, c.shape), c)
    levels = build_tree(c)
    return c, levels, levels[-1][0], compute_s


def checker_verify(seed: bytes, n: int, root: bytes, reveals) -> bool:
    """reveals: list of (i, j, value, proof). Recompute each entry from the seed."""
    a = matrix_from_seed(seed, b"A", n)
    b = matrix_from_seed(seed, b"B", n)
    for i, j, value, path in reveals:
        if not verify_proof(root, i, j, n, value, path):
            return False
        if int(a[i, :].astype(np.int64) @ b[:, j].astype(np.int64)) != value:
            return False
    return True


def round_trip(seed: bytes, n: int, cheat_fraction: float, rng):
    c, levels, root, compute_s = machine_respond(seed, n, cheat_fraction, rng)
    picks = pick_entries(root, n)
    reveals = [(i, j, int(c[i, j]), proof_for(levels, i * n + j)) for i, j in picks]
    t0 = time.perf_counter()
    ok = checker_verify(seed, n, root, reveals)
    check_s = time.perf_counter() - t0
    return ok, compute_s, check_s, len(reveals[0][3])


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    d = sub.add_parser("demo")
    d.add_argument("--n", type=int, default=512)
    d.add_argument("--trials", type=int, default=20)
    args = ap.parse_args()

    rng = np.random.default_rng(7)
    seed = hashlib.sha256(b"example challenge seed").digest()
    ok, compute_s, check_s, depth = round_trip(seed, args.n, 0.0, rng)
    print(f"n = {args.n}: honest machine {'PASSES' if ok else 'FAILS'}")
    print(f"  compute C on this CPU: {compute_s*1000:.0f} ms   checker verification: {check_s*1000:.0f} ms   proof depth: {depth}")
    for frac in (0.5, 0.1, 0.01):
        caught = 0
        for t in range(args.trials):
            s = hashlib.sha256(b"trial" + t.to_bytes(4, "little") + str(frac).encode()).digest()
            ok, _, _, _ = round_trip(s, args.n, frac, rng)
            caught += not ok
        expected = 1 - (1 - frac) ** K_ENTRIES
        print(f"cheater faking {frac:.0%} of C: caught {caught}/{args.trials} (expected about {expected:.0%})")


if __name__ == "__main__":
    main()
