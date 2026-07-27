#!/usr/bin/env python3
"""Extract a user-supplied Apple iPod updater into local emulator assets.

The importer never downloads firmware and the output directory is intentionally
user-selected.  Do not commit the resulting Apple binaries to this repository.

It accepts an original Windows updater executable, a directory produced by an
updater/resource extractor, or a FIRM_IDR_FIRMWARE resource file.  The
open-source ``ipod_fw`` utility is used only to unpack the updater's OS image.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import pathlib
import shutil
import struct
import subprocess
import sys
from dataclasses import dataclass


RESOURCE_TYPE_RCDATA = 10
IPOD_BOOT_TABLE_OFFSET = 0x4200
IPOD_IMAGE_ENTRY_SIZE = 40
IPOD_IMAGE_TYPE = b"!ATA"
IPOD_OSOS_ID = b"soso"
IPOD_OSOS_SECURITY_SECTOR_BYTES = 512


@dataclass(frozen=True)
class PeSection:
    virtual_address: int
    virtual_size: int
    raw_offset: int
    raw_size: int


def sha256(path: pathlib.Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as source:
        for chunk in iter(lambda: source.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def build_rom_stub(size: int = 0x200000) -> bytes:
    """Return a minimal reset trampoline suitable for the current emulator."""
    result = bytearray(size)
    mov_pc_lr = (0xE1A0F00E).to_bytes(4, "little")
    for offset in range(0, size, 4):
        result[offset : offset + 4] = mov_pc_lr
    result[0:4] = (0xE51FF004).to_bytes(4, "little")  # LDR PC, [PC, #-4]
    result[4:8] = (0x10000000).to_bytes(4, "little")
    return bytes(result)


def rva_to_offset(rva: int, sections: list[PeSection]) -> int:
    for section in sections:
        span = max(section.virtual_size, section.raw_size)
        if section.virtual_address <= rva < section.virtual_address + span:
            return section.raw_offset + rva - section.virtual_address
    raise ValueError(f"RVA 0x{rva:x} is not in a PE section")


def resource_name(data: bytes, resource_base: int, value: int) -> str:
    if value & 0x80000000 == 0:
        return str(value)
    offset = resource_base + (value & 0x7FFFFFFF)
    if offset + 2 > len(data):
        raise ValueError("truncated PE resource name")
    length = struct.unpack_from("<H", data, offset)[0]
    end = offset + 2 + length * 2
    if end > len(data):
        raise ValueError("truncated PE resource name text")
    return data[offset + 2 : end].decode("utf-16le", errors="replace")


def extract_rcdata_from_pe(path: pathlib.Path) -> list[tuple[str, bytes]]:
    """Extract RT_RCDATA leaves from a PE file using only Python's stdlib."""
    data = path.read_bytes()
    if data[:2] != b"MZ" or len(data) < 0x40:
        raise ValueError("not a Windows PE executable")
    pe_offset = struct.unpack_from("<I", data, 0x3C)[0]
    if data[pe_offset : pe_offset + 4] != b"PE\0\0":
        raise ValueError("missing PE signature")
    section_count = struct.unpack_from("<H", data, pe_offset + 6)[0]
    optional_size = struct.unpack_from("<H", data, pe_offset + 20)[0]
    optional = pe_offset + 24
    magic = struct.unpack_from("<H", data, optional)[0]
    if magic == 0x10B:
        directories = optional + 96
    elif magic == 0x20B:
        directories = optional + 112
    else:
        raise ValueError("unsupported PE optional-header format")
    resource_rva, resource_size = struct.unpack_from("<II", data, directories + 8 * 2)
    if resource_rva == 0 or resource_size == 0:
        raise ValueError("updater has no PE resource directory")

    section_start = optional + optional_size
    sections: list[PeSection] = []
    for index in range(section_count):
        offset = section_start + index * 40
        if offset + 40 > len(data):
            raise ValueError("truncated PE section table")
        virtual_size, virtual_address, raw_size, raw_offset = struct.unpack_from(
            "<IIII", data, offset + 8
        )
        sections.append(PeSection(virtual_address, virtual_size, raw_offset, raw_size))

    resource_base = rva_to_offset(resource_rva, sections)

    def walk(relative: int, names: list[str]) -> list[tuple[list[str], int, int]]:
        offset = resource_base + relative
        if offset + 16 > len(data):
            raise ValueError("truncated PE resource directory")
        named_count, id_count = struct.unpack_from("<HH", data, offset + 12)
        entries = offset + 16
        leaves: list[tuple[list[str], int, int]] = []
        for index in range(named_count + id_count):
            entry = entries + index * 8
            if entry + 8 > len(data):
                raise ValueError("truncated PE resource entry")
            name_value, child_value = struct.unpack_from("<II", data, entry)
            child_name = resource_name(data, resource_base, name_value)
            if child_value & 0x80000000:
                leaves.extend(walk(child_value & 0x7FFFFFFF, names + [child_name]))
            else:
                leaves.append((names + [child_name], child_value, 0))
        return leaves

    result: list[tuple[str, bytes]] = []
    for names, data_entry_relative, _ in walk(0, []):
        if not names or names[0] != str(RESOURCE_TYPE_RCDATA):
            continue
        entry = resource_base + data_entry_relative
        if entry + 16 > len(data):
            raise ValueError("truncated PE resource data entry")
        payload_rva, payload_size = struct.unpack_from("<II", data, entry)
        payload_offset = rva_to_offset(payload_rva, sections)
        payload_end = payload_offset + payload_size
        if payload_end > len(data):
            raise ValueError("truncated PE resource payload")
        result.append(("_".join(names[1:]), data[payload_offset:payload_end]))
    return result


def find_resource_candidates(updater: pathlib.Path, scratch: pathlib.Path) -> list[pathlib.Path]:
    if updater.is_dir():
        return sorted(path for path in updater.rglob("*")
                      if path.is_file() and "FIRM_IDR_FIRMWARE" in path.name.upper())
    if "FIRM_IDR_FIRMWARE" in updater.name.upper():
        return [updater]

    scratch.mkdir(parents=True, exist_ok=True)
    candidates: list[pathlib.Path] = []
    for index, (name, payload) in enumerate(extract_rcdata_from_pe(updater)):
        # Keep resource names for diagnosis, but test all RCDATA leaves: updater
        # versions do not consistently preserve the human-readable resource name.
        safe_name = "".join(c if c.isalnum() or c in "._-" else "_" for c in name)
        destination = scratch / f"resource-{index:04d}-{safe_name or 'unnamed'}.bin"
        destination.write_bytes(payload)
        candidates.append(destination)
    return candidates


def extract_os_image(ipod_fw: pathlib.Path, candidate: pathlib.Path, destination: pathlib.Path) -> bool:
    wrapped = destination.with_suffix(".wrapped.bin")
    completed = subprocess.run(
        [str(ipod_fw), "-o", str(wrapped), "-e", "0", str(candidate)],
        stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, check=False,
    )
    if completed.returncode != 0 or not wrapped.is_file() or wrapped.stat().st_size <= 512:
        wrapped.unlink(missing_ok=True)
        return False
    destination.write_bytes(wrapped.read_bytes()[512:])
    wrapped.unlink(missing_ok=True)
    return destination.stat().st_size > 0


def extract_osos_from_apple_firmware(source: bytes) -> tuple[bytes, dict[str, int]] | None:
    """Extract the OSOS image directly from an Apple firmware container.

    Mac updater packages store the same ATA firmware container as the Windows
    updater, but not as a PE resource.  The table has 40-byte little-endian
    entries at 0x4200; the OSOS entry is the Apple operating system payload.
    """
    if len(source) < IPOD_BOOT_TABLE_OFFSET + IPOD_IMAGE_ENTRY_SIZE:
        return None

    for index in range(20):
        offset = IPOD_BOOT_TABLE_OFFSET + index * IPOD_IMAGE_ENTRY_SIZE
        if offset + IPOD_IMAGE_ENTRY_SIZE > len(source):
            break
        image_type, image_id, _pad, dev_offset, length, load_address, entry_offset, \
            checksum, version, load_address_2 = struct.unpack_from("<4sI4s7I", source, offset)
        if image_id == 0:
            break
        if image_type != IPOD_IMAGE_TYPE or image_id.to_bytes(4, "little") != IPOD_OSOS_ID:
            continue
        end = dev_offset + length
        if length == 0 or dev_offset < IPOD_BOOT_TABLE_OFFSET or end > len(source):
            raise ValueError("OSOS boot-table entry has an invalid payload range")
        # The ROM reads one security sector before the executable OSOS body.
        # ipod_fw's extraction format reserves this sector for a synthetic
        # image-table entry and copies the executable bytes at 0x200; the old
        # importer then strips those 512 bytes.  Preserve that established
        # contract for direct Mac-package extraction too.
        if length <= IPOD_OSOS_SECURITY_SECTOR_BYTES:
            raise ValueError("OSOS boot-table entry has no executable body")
        payload = source[dev_offset + IPOD_OSOS_SECURITY_SECTOR_BYTES:end]
        metadata = {
            "image_index": index,
            "payload_offset": dev_offset,
            "container_bytes": length,
            "security_sector_bytes": IPOD_OSOS_SECURITY_SECTOR_BYTES,
            "payload_bytes": len(payload),
            "load_address": load_address,
            "entry_offset": entry_offset,
            "entry_address": (load_address + entry_offset) & 0xFFFFFFFF,
            "checksum": checksum,
            "version": version,
            "secondary_load_address": load_address_2,
        }
        return payload, metadata
    return None


def extract_osos_from_pax(updater: pathlib.Path, destination: pathlib.Path,
                          firmware_member: str | None) -> tuple[pathlib.Path, dict[str, int]] | None:
    """Extract an OSOS payload from a Mac updater Archive.pax file."""
    archive = updater
    if updater.is_dir():
        archive = updater / "Archive.pax"
    if archive.name.lower() != "archive.pax" or not archive.is_file():
        return None

    # Apple's old PAX archives use extended records that Python's tarfile
    # reader rejects.  bsdtar (bundled with modern Windows) reads them and
    # gives us the member bytes without extracting arbitrary archive paths.
    listed = subprocess.run(["tar", "-tf", str(archive)], capture_output=True,
                            text=True, check=False)
    if listed.returncode != 0:
        raise ValueError(f"could not list Mac updater archive: {listed.stderr.strip()}")
    members = [line.strip() for line in listed.stdout.splitlines()
               if "/Updates/Firmware-" in line.strip()]
    if firmware_member:
        members = [member for member in members
                   if pathlib.PurePosixPath(member).name == firmware_member]
    if not members:
        requested = f" named {firmware_member}" if firmware_member else ""
        raise ValueError(f"no firmware member{requested} found in {archive}")

    matches: list[tuple[str, bytes, dict[str, int]]] = []
    for member in members:
        extracted = subprocess.run(["tar", "-xOf", str(archive), member],
                                   capture_output=True, check=False)
        if extracted.returncode != 0:
            continue
        parsed = extract_osos_from_apple_firmware(extracted.stdout)
        if parsed is not None:
            payload, metadata = parsed
            matches.append((member, payload, metadata))

    if not matches:
        raise ValueError("no valid OSOS boot-table entry found in Mac updater firmware files")
    if len(matches) > 1:
        choices = ", ".join(pathlib.PurePosixPath(member).name for member, _, _ in matches)
        raise ValueError("multiple OSOS images found; pass --firmware-member one of: " + choices)

    member, payload, metadata = matches[0]
    destination.write_bytes(payload)
    metadata["member"] = pathlib.PurePosixPath(member).name
    return destination, metadata


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--apple-updater", type=pathlib.Path, required=True,
                        help="official updater .exe, extracted updater directory, or FIRM resource")
    parser.add_argument("--output", type=pathlib.Path,
                        default=pathlib.Path("user-assets/apple_of_5g"),
                        help="local output directory (never commit this)")
    parser.add_argument("--ipod-fw", type=pathlib.Path,
                        default=pathlib.Path("downloads/tools/ipod_fw.exe"),
                        help="path to the local open-source ipod_fw extractor")
    parser.add_argument("--firmware-member",
                        help="Firmware-<id> member to extract from a Mac Archive.pax updater")
    args = parser.parse_args()

    updater = args.apple_updater.resolve()
    output = args.output.resolve()
    ipod_fw = args.ipod_fw.resolve()
    if not updater.exists():
        raise SystemExit(f"Apple updater input does not exist: {updater}")
    if not ipod_fw.is_file():
        raise SystemExit(f"missing ipod_fw extractor: {ipod_fw}")
    if output.exists() and any(output.iterdir()):
        raise SystemExit(f"refusing to overwrite non-empty output directory: {output}")

    output.mkdir(parents=True, exist_ok=True)
    scratch = output / ".updater-resources"
    try:
        firmware = output / "firmware.bin"
        mac_result = extract_osos_from_pax(updater, firmware, args.firmware_member)
        if mac_result is not None:
            selected, osos_metadata = mac_result
            candidates: list[pathlib.Path] = []
        else:
            candidates = find_resource_candidates(updater, scratch)
            selected = None
            osos_metadata = None
    except ValueError as error:
        shutil.rmtree(scratch, ignore_errors=True)
        raise SystemExit(f"could not read Apple updater: {error}") from error
    if mac_result is None and not candidates:
        shutil.rmtree(scratch, ignore_errors=True)
        raise SystemExit("no updater firmware resources found; pass the original updater or extracted resource folder")

    if mac_result is None:
        for candidate in candidates:
            if extract_os_image(ipod_fw, candidate, firmware):
                selected = candidate
                break
        if selected is None:
            firmware.unlink(missing_ok=True)
            shutil.rmtree(scratch, ignore_errors=True)
            raise SystemExit("no compatible iPod firmware image found in supplied updater")

    rom = output / "rom.bin"
    rom.write_bytes(build_rom_stub())
    manifest = {
        "source": "user-supplied Apple updater; do not redistribute extracted assets",
        "updater": str(updater),
        "selected_resource": str(selected),
        "firmware": {"path": "firmware.bin", "bytes": firmware.stat().st_size, "sha256": sha256(firmware)},
        "rom": {"path": "rom.bin", "bytes": rom.stat().st_size, "sha256": sha256(rom)},
    }
    if osos_metadata is not None:
        manifest["osos"] = osos_metadata
    (output / "asset_manifest.json").write_text(json.dumps(manifest, indent=2), encoding="utf-8")
    shutil.rmtree(scratch, ignore_errors=True)
    print(f"Imported local Apple OF assets to {output}")
    print("Run with: emulator/build/ipodemu.exe --assets-root " + str(output))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
