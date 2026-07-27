#!/usr/bin/env python3
"""Extract raw boot stages and entrypoint guesses from DFU/UBI-like payloads."""

from __future__ import annotations

import argparse
import json
import pathlib
import struct
from dataclasses import asdict, dataclass


def decode_arm_branch_target(word: int, pc: int) -> int | None:
    # ARM B / BL encoding: cond | 101 | imm24
    if ((word >> 25) & 0x7) != 0x5:
        return None
    imm24 = word & 0x00FFFFFF
    if imm24 & 0x00800000:
        imm24 -= 0x01000000
    return (pc + 8 + (imm24 << 2)) & 0xFFFFFFFF


def guess_entry_offset(data: bytes, load_address: int | None) -> tuple[int, str, int | None]:
    if len(data) < 4:
        return 0, "empty-or-short payload", None

    word0 = struct.unpack_from("<I", data, 0)[0]
    branch_target = decode_arm_branch_target(word0, 0)
    if branch_target is not None:
        if load_address is not None:
            off = branch_target - load_address
            if 0 <= off < len(data):
                return off, "reset vector branch via load-address normalization", branch_target
        if 0 <= branch_target < len(data):
            return branch_target, "reset vector branch target interpreted as offset", branch_target

    return 0, "fallback to offset 0", branch_target


@dataclass
class StageRecord:
    source_file: str
    source_type: str
    parser: str
    stage_index: int
    stage_path: str
    payload_size: int
    load_address: int | None
    entry_offset_guess: int
    entry_absolute_guess: int
    entry_guess_reason: str
    reset_vector_target: int | None


def extract_dfuse_stages(blob: bytes) -> list[tuple[int | None, bytes, str]]:
    stages: list[tuple[int | None, bytes, str]] = []
    if len(blob) < 11 or blob[:5] != b"DfuSe":
        return stages

    try:
        _sig, _ver, _total_size, targets = struct.unpack_from("<5sBIB", blob, 0)
    except struct.error:
        return stages
    cursor = 11

    for _ in range(targets):
        if cursor + 274 > len(blob):
            break
        target_sig = blob[cursor : cursor + 6]
        if target_sig != b"Target":
            break
        alt = blob[cursor + 6]
        _named = struct.unpack_from("<I", blob, cursor + 7)[0]
        name = blob[cursor + 11 : cursor + 266].rstrip(b"\x00").decode(
            "ascii", errors="ignore"
        )
        target_size = struct.unpack_from("<I", blob, cursor + 266)[0]
        element_count = struct.unpack_from("<I", blob, cursor + 270)[0]
        cursor += 274

        target_end = min(len(blob), cursor + target_size)
        for element_idx in range(element_count):
            if cursor + 8 > target_end:
                break
            addr = struct.unpack_from("<I", blob, cursor)[0]
            size = struct.unpack_from("<I", blob, cursor + 4)[0]
            cursor += 8
            if cursor + size > target_end:
                break
            payload = blob[cursor : cursor + size]
            cursor += size
            label = f"dfuse target={name or alt} element={element_idx}"
            stages.append((addr, payload, label))
        cursor = target_end
    return stages


def extract_apple_8702_container(blob: bytes) -> list[tuple[int | None, bytes, str]]:
    if len(blob) < 0x40 or blob[:7] != b"87021.0":
        return []
    content_start = 0x40
    payload_end = struct.unpack_from("<I", blob, 0x14)[0]
    if payload_end <= content_start or payload_end > len(blob):
        payload_end = len(blob)
    payload = blob[content_start:payload_end]
    return [(None, payload, "apple-8702-container content")]


def extract_generic_dfu(blob: bytes) -> list[tuple[int | None, bytes, str]]:
    if len(blob) < 16:
        return [(None, blob, "raw-dfu-no-suffix")]
    # Standard DFU suffix signature "UFD" at bytes [-8:-5]
    if blob[-8:-5] == b"UFD":
        suffix_len = blob[-5]
        if 16 <= suffix_len <= len(blob):
            return [(None, blob[:-suffix_len], "dfu-payload-with-suffix")]
    return [(None, blob, "raw-dfu")]


def extract_stages_for_file(path: pathlib.Path) -> list[tuple[int | None, bytes, str, str]]:
    blob = path.read_bytes()
    suffix = path.suffix.lower()
    if suffix == ".ubi":
        return [(None, blob, "raw-ubi", "ubi")]
    if suffix != ".dfu":
        return []

    stages = extract_dfuse_stages(blob)
    if stages:
        return [(addr, payload, label, "dfuse") for addr, payload, label in stages]

    stages = extract_apple_8702_container(blob)
    if stages:
        return [(addr, payload, label, "apple-8702-container") for addr, payload, label in stages]

    stages = extract_generic_dfu(blob)
    return [(addr, payload, label, "generic-dfu") for addr, payload, label in stages]


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--input-dir",
        type=pathlib.Path,
        default=pathlib.Path("downloads/firmware"),
        help="Directory containing .dfu/.ubi files",
    )
    parser.add_argument(
        "--output-dir",
        type=pathlib.Path,
        default=pathlib.Path("downloads/firmware/extracted_stages"),
        help="Directory to write extracted stage binaries",
    )
    parser.add_argument(
        "--manifest",
        type=pathlib.Path,
        default=pathlib.Path("downloads/firmware/extracted_stages/manifest.json"),
        help="Manifest JSON path",
    )
    args = parser.parse_args()

    in_dir = args.input_dir.resolve()
    out_dir = args.output_dir.resolve()
    out_dir.mkdir(parents=True, exist_ok=True)

    files = sorted(
        p
        for p in in_dir.iterdir()
        if p.is_file() and p.suffix.lower() in {".dfu", ".ubi"}
    )
    if not files:
        raise SystemExit(f"no .dfu/.ubi files under {in_dir}")

    records: list[StageRecord] = []
    for src in files:
        stages = extract_stages_for_file(src)
        if not stages:
            continue
        for idx, (load_addr, payload, label, parser_name) in enumerate(stages):
            stage_name = f"{src.stem}_stage{idx:02d}.bin"
            stage_path = out_dir / stage_name
            stage_path.write_bytes(payload)
            entry_offset, reason, reset_target = guess_entry_offset(payload, load_addr)
            entry_abs = 0x10000000 + entry_offset
            record = StageRecord(
                source_file=str(src),
                source_type=src.suffix.lower().lstrip("."),
                parser=f"{parser_name}:{label}",
                stage_index=idx,
                stage_path=str(stage_path),
                payload_size=len(payload),
                load_address=load_addr,
                entry_offset_guess=entry_offset,
                entry_absolute_guess=entry_abs,
                entry_guess_reason=reason,
                reset_vector_target=reset_target,
            )
            records.append(record)
            print(
                f"{src.name:30} stage={idx} size={len(payload):6d} "
                f"entry_off=0x{entry_offset:08x} parser={parser_name}"
            )

    manifest_path = args.manifest.resolve()
    manifest_path.parent.mkdir(parents=True, exist_ok=True)
    manifest_path.write_text(json.dumps([asdict(r) for r in records], indent=2), encoding="utf-8")
    print(f"wrote {manifest_path}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

