#!/usr/bin/env python3
"""Create a canonical Apple-OF asset-set manifest with pinned hashes."""

from __future__ import annotations

import argparse
import hashlib
import json
import pathlib


def sha256_file(path: pathlib.Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        while True:
            chunk = f.read(1024 * 1024)
            if not chunk:
                break
            h.update(chunk)
    return h.hexdigest()


def make_entry(repo_root: pathlib.Path, rel_path: pathlib.Path) -> dict:
    path = (repo_root / rel_path).resolve()
    if not path.exists():
        raise SystemExit(f"missing asset: {rel_path}")
    return {
        "path": str(rel_path).replace("\\", "/"),
        "bytes": path.stat().st_size,
        "sha256": sha256_file(path),
    }


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--repo-root",
        type=pathlib.Path,
        default=pathlib.Path("."),
        help="starter-kit repo root",
    )
    parser.add_argument(
        "--output",
        type=pathlib.Path,
        default=pathlib.Path("downloads/firmware/blessed_apple_of_5g/asset_set.json"),
        help="output blessed asset-set manifest",
    )
    parser.add_argument(
        "--disk",
        type=pathlib.Path,
        default=None,
        help="optional disk image path relative to repo root",
    )
    args = parser.parse_args()

    repo_root = args.repo_root.resolve()
    out_path = (repo_root / args.output).resolve()
    out_path.parent.mkdir(parents=True, exist_ok=True)

    firmware_rel = pathlib.Path("downloads/firmware/candidate_assets/13.6.1.2/firmware.bin")
    rom_rel = pathlib.Path("downloads/firmware/candidate_assets/13.6.1.2/rom.bin")
    exe_rel = pathlib.Path("emulator/build/ipodemu.exe")

    assets = {
        "firmware": make_entry(repo_root, firmware_rel),
        "rom": make_entry(repo_root, rom_rel),
        "emulator_exe": make_entry(repo_root, exe_rel),
    }
    if args.disk is not None:
        assets["disk"] = make_entry(repo_root, args.disk)

    manifest = {
        "asset_set_id": "apple-of-5g-v1",
        "policy": "Apple retail OF on PP5022",
        "created_utc": "2026-04-11T00:00:00Z",
        "assets": assets,
    }
    out_path.write_text(json.dumps(manifest, indent=2), encoding="utf-8")
    print(f"wrote {out_path}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
