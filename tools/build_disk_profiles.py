#!/usr/bin/env python3
"""
Build synthetic disk images from 512-byte MBR snapshots.

Each profile directory contains:
  - disk.img           : bootable synthetic disk (MBR at LBA0, zero-filled body)
  - mbr_original.bin   : original snapshot
  - mbr_patched.bin    : MBR used in disk.img (partition sizes clipped to image size)
  - profile.json       : metadata + parsed partition table
"""

from __future__ import annotations

import argparse
import json
import pathlib
import struct
from dataclasses import asdict, dataclass

SECTOR_SIZE = 512
PARTITION_TABLE_OFFSET = 446
PARTITION_ENTRY_SIZE = 16
PARTITION_COUNT = 4
BOOT_SIG = b"\x55\xAA"


@dataclass
class PartitionEntry:
    index: int
    status: int
    part_type: int
    lba_start: int
    sectors: int

    @property
    def lba_end(self) -> int:
        if self.sectors == 0:
            return self.lba_start
        return self.lba_start + self.sectors


def parse_mbr_partitions(mbr: bytes) -> list[PartitionEntry]:
    if len(mbr) < SECTOR_SIZE:
        raise ValueError(f"MBR too small ({len(mbr)} bytes)")
    out: list[PartitionEntry] = []
    for i in range(PARTITION_COUNT):
        off = PARTITION_TABLE_OFFSET + i * PARTITION_ENTRY_SIZE
        entry = mbr[off : off + PARTITION_ENTRY_SIZE]
        status = entry[0]
        part_type = entry[4]
        lba_start = struct.unpack_from("<I", entry, 8)[0]
        sectors = struct.unpack_from("<I", entry, 12)[0]
        out.append(
            PartitionEntry(
                index=i,
                status=status,
                part_type=part_type,
                lba_start=lba_start,
                sectors=sectors,
            )
        )
    return out


def patch_mbr_for_size(mbr: bytes, target_sectors: int) -> tuple[bytes, list[PartitionEntry]]:
    patched = bytearray(mbr[:SECTOR_SIZE])
    patched[510:512] = BOOT_SIG
    entries = parse_mbr_partitions(mbr)
    patched_entries: list[PartitionEntry] = []

    for e in entries:
        new_sectors = e.sectors
        if e.sectors != 0:
            if e.lba_start >= target_sectors:
                new_sectors = 0
            else:
                max_sectors = target_sectors - e.lba_start
                if new_sectors > max_sectors:
                    new_sectors = max_sectors

        off = PARTITION_TABLE_OFFSET + e.index * PARTITION_ENTRY_SIZE
        struct.pack_into("<I", patched, off + 12, new_sectors)
        patched_entries.append(
            PartitionEntry(
                index=e.index,
                status=e.status,
                part_type=e.part_type,
                lba_start=e.lba_start,
                sectors=new_sectors,
            )
        )

    return bytes(patched), patched_entries


def compute_target_sectors(
    entries: list[PartitionEntry], min_sectors: int, max_sectors: int
) -> int:
    max_end = 0
    for e in entries:
        if e.sectors != 0 and e.lba_end > max_end:
            max_end = e.lba_end
    desired = max(max_end + 2048, min_sectors)
    return min(desired, max_sectors)


def build_profile(
    mbr_path: pathlib.Path, out_dir: pathlib.Path, min_sectors: int, max_sectors: int
) -> dict:
    original = mbr_path.read_bytes()
    entries = parse_mbr_partitions(original)
    target_sectors = compute_target_sectors(entries, min_sectors, max_sectors)
    patched_mbr, patched_entries = patch_mbr_for_size(original, target_sectors)

    out_dir.mkdir(parents=True, exist_ok=True)
    mbr_original_path = out_dir / "mbr_original.bin"
    mbr_patched_path = out_dir / "mbr_patched.bin"
    disk_path = out_dir / "disk.img"

    mbr_original_path.write_bytes(original[:SECTOR_SIZE])
    mbr_patched_path.write_bytes(patched_mbr[:SECTOR_SIZE])

    with disk_path.open("wb") as f:
        f.truncate(target_sectors * SECTOR_SIZE)
        f.seek(0)
        f.write(patched_mbr[:SECTOR_SIZE])

    clipped = any(
        e0.sectors != e1.sectors for e0, e1 in zip(entries, patched_entries)
    )
    metadata = {
        "snapshot": str(mbr_path),
        "target_disk_sectors": target_sectors,
        "target_disk_bytes": target_sectors * SECTOR_SIZE,
        "partition_count": PARTITION_COUNT,
        "partitions_original": [asdict(e) for e in entries],
        "partitions_patched": [asdict(e) for e in patched_entries],
        "partition_sizes_clipped": clipped,
    }
    (out_dir / "profile.json").write_text(json.dumps(metadata, indent=2), encoding="utf-8")
    return metadata


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--mbr-dir",
        type=pathlib.Path,
        default=pathlib.Path("downloads/firmware/ipod6g-MBR"),
        help="Directory containing 512-byte MBR snapshots",
    )
    parser.add_argument(
        "--out-dir",
        type=pathlib.Path,
        default=pathlib.Path("downloads/firmware/mbr_profiles"),
        help="Output directory for generated disk profiles",
    )
    parser.add_argument(
        "--min-sectors",
        type=int,
        default=262144,
        help="Minimum generated disk size in sectors (default: 128 MiB)",
    )
    parser.add_argument(
        "--max-sectors",
        type=int,
        default=2097152,
        help="Maximum generated disk size in sectors (default: 1 GiB)",
    )
    args = parser.parse_args()

    mbr_dir = args.mbr_dir.resolve()
    out_root = args.out_dir.resolve()
    if not mbr_dir.exists():
        raise SystemExit(f"MBR directory not found: {mbr_dir}")

    snapshots = sorted(p for p in mbr_dir.glob("*.bin") if p.is_file())
    if not snapshots:
        raise SystemExit(f"No .bin snapshots found under {mbr_dir}")

    manifest: list[dict] = []
    for snap in snapshots:
        profile_name = snap.stem
        profile_dir = out_root / profile_name
        meta = build_profile(snap, profile_dir, args.min_sectors, args.max_sectors)
        manifest.append(meta)
        print(
            f"{profile_name}: disk={meta['target_disk_bytes']} bytes "
            f"clipped={meta['partition_sizes_clipped']}"
        )

    manifest_path = out_root / "profiles_manifest.json"
    manifest_path.write_text(json.dumps(manifest, indent=2), encoding="utf-8")
    print(f"wrote {manifest_path}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
