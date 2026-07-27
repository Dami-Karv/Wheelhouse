#!/usr/bin/env python3
"""Run the deterministic iPodLoader2 / Rockbox acceptance gate."""

from __future__ import annotations

import argparse
import pathlib
import re
import subprocess
import sys


def run(command: list[str]) -> str:
    completed = subprocess.run(command, text=True, stdout=subprocess.PIPE,
                               stderr=subprocess.STDOUT, check=False)
    if completed.returncode:
        raise RuntimeError(completed.stdout)
    return completed.stdout


def require_loader_menu(output: str) -> None:
    if "lcd_content=1" not in output or "bcm-mmio" not in output:
        raise RuntimeError("Loader2 did not reach a visible BCM menu frame.\n" + output)


def require_rockbox_handoff(output: str) -> None:
    pc = re.search(r"final pc=0x([0-9a-fA-F]+)", output)
    reads = re.search(r"ide_read=(\d+)", output)
    if pc is None or reads is None:
        raise RuntimeError("Rockbox handoff output was incomplete.\n" + output)
    if int(pc.group(1), 16) >= 0x40000000 or int(reads.group(1)) < 1500:
        raise RuntimeError("Loader2 did not hand off a complete Rockbox image.\n" + output)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--boots", type=int, default=100)
    # Loader2 starts sending LCD frames at roughly 720k guest instructions;
    # the first non-empty menu frame is observed at about 1.8M. Use that
    # deterministic minimum instead of the old, needlessly long 2M budget.
    parser.add_argument("--menu-steps", type=int, default=1_800_000)
    parser.add_argument("--handoff-steps", type=int, default=20_000_000)
    args = parser.parse_args()

    root = pathlib.Path(__file__).resolve().parents[1]
    exe = root / "emulator" / "build" / "ipodemu.exe"
    firmware = root / "emulator" / "build" / "assets" / "firmware" / "ipodloader2-v2.8.1.bin"
    disk = root / "emulator" / "build" / "assets" / "storage" / "disk_loader2_rockbox.img"
    if not exe.is_file() or not firmware.is_file() or not disk.is_file():
        raise SystemExit("Build the emulator and run create_loader2_rockbox_disk.py first.")

    common = [str(exe), "--machine-profile", "loader2-video", "--firmware",
              str(firmware), "--disk", str(disk), "--trace-until-event",
              "--boot-checkpoints", "--assert-first-bcm-access",
              "--assert-first-lcd-frame"]
    for index in range(1, args.boots + 1):
        out = run(common + ["--trace-max-steps", str(args.menu_steps),
                            "--trace-batch-insn", "2048",
                            "--trace-stall-threshold", "500000"])
        require_loader_menu(out)
        print(f"menu boot {index}/{args.boots}: PASS")

    out = run(common + ["--trace-max-steps", str(args.handoff_steps),
                        "--trace-batch-insn", "4096",
                        "--trace-stall-threshold", "2000000"])
    require_rockbox_handoff(out)
    print("Rockbox handoff: PASS")
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except RuntimeError as error:
        print(error, file=sys.stderr)
        raise SystemExit(1)
