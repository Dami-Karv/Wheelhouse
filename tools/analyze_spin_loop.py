#!/usr/bin/env python3
"""Detect repetitive MMIO spin patterns in a trace and emit candidate poll registers."""

from __future__ import annotations

import argparse
import collections
import pathlib
import re


LINE_RE = re.compile(
    r"^\s*([0-9]+)\s+([RW])\s+addr=0x([0-9a-fA-F]+)\s+size=([0-9]+)\s+value=0x([0-9a-fA-F]+)"
)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("trace", type=pathlib.Path, help="MMIO trace file")
    parser.add_argument("--top", type=int, default=20, help="top repeated addresses")
    parser.add_argument("--window", type=int, default=64, help="cycle detection window")
    args = parser.parse_args()

    if not args.trace.exists():
        raise SystemExit(f"missing trace file: {args.trace}")

    ops: list[tuple[str, int, int]] = []
    with args.trace.open("r", encoding="utf-8", errors="replace") as f:
        for line in f:
            m = LINE_RE.match(line.strip())
            if not m:
                continue
            op = m.group(2)
            addr = int(m.group(3), 16)
            value = int(m.group(5), 16)
            ops.append((op, addr, value))

    if not ops:
        print("no parsed MMIO operations")
        return 0

    counts = collections.Counter((op, addr) for op, addr, _ in ops)
    print(f"parsed_ops: {len(ops)}")
    print("top-addresses:")
    for (op, addr), cnt in counts.most_common(args.top):
        print(f"  {cnt:8d} {op} 0x{addr:08x}")

    # Heuristic cycle detection: compare last window to previous window.
    if len(ops) >= args.window * 2:
        tail_a = ops[-args.window :]
        tail_b = ops[-(args.window * 2) : -args.window]
        if tail_a == tail_b:
            print(f"cycle-detected: exact repeated window of {args.window} operations")
            poll_addrs = collections.Counter(addr for op, addr, _ in tail_a if op == "R")
            if poll_addrs:
                print("candidate-poll-registers:")
                for addr, cnt in poll_addrs.most_common(8):
                    print(f"  R 0x{addr:08x} ({cnt} hits in cycle)")
        else:
            print("cycle-detected: none (exact window match)")
    else:
        print("cycle-detected: skipped (trace shorter than 2*window)")

    return 0


if __name__ == "__main__":
    raise SystemExit(main())

