#!/usr/bin/env python3
"""
Probe extracted Apple updater firmware blobs against ipodemu.

Workflow:
1. Read FIRM_IDR_FIRMWARE-*_lang9.bin from downloads/firmware/updater_resources/
2. Use downloads/tools/ipod_fw.exe to extract image #0 (osos)
3. Strip the 512-byte image wrapper and write candidate firmware.bin
4. Write a synthetic ROM stub (reset trampoline + MOV PC,LR table)
5. Run ipodemu auto-trace for each candidate and record the outcome
"""

from __future__ import annotations

import json
import pathlib
import re
import subprocess
import sys
from dataclasses import asdict, dataclass


@dataclass
class ProbeResult:
    version: str
    firm_blob: str
    extract_ok: bool
    extract_rc: int
    img0_size: int
    firmware_size: int
    trace_rc: int | None
    fault: str | None
    stall_pc: str | None
    final_pc: str | None
    final_instructions: int | None
    trace_tail: str


def build_rom_stub(size: int = 0x200000) -> bytes:
    # Default body: MOV PC, LR (E1A0F00E)
    body = bytearray(size)
    mov_pc_lr = (0xE1A0F00E).to_bytes(4, "little")
    for i in range(0, size, 4):
        body[i : i + 4] = mov_pc_lr

    # Reset trampoline:
    # 0x00000000: LDR PC, [PC, #-4]   (E51FF004)
    # 0x00000004: literal 0x10000000  (firmware base)
    body[0:4] = (0xE51FF004).to_bytes(4, "little")
    body[4:8] = (0x10000000).to_bytes(4, "little")
    return bytes(body)


def main() -> int:
    repo_root = pathlib.Path(__file__).resolve().parents[1]

    firm_root = repo_root / "downloads" / "firmware" / "updater_resources"
    tool = repo_root / "downloads" / "tools" / "ipod_fw.exe"
    exe = repo_root / "emulator" / "build" / "ipodemu.exe"
    build_dir = exe.parent
    out_root = repo_root / "downloads" / "firmware" / "candidate_assets"
    out_root.mkdir(parents=True, exist_ok=True)

    if not tool.exists():
        print(f"missing tool: {tool}", file=sys.stderr)
        return 1
    if not exe.exists():
        print(f"missing emulator exe: {exe}", file=sys.stderr)
        return 1

    rom_stub = build_rom_stub()
    results: list[ProbeResult] = []

    for fw in sorted(firm_root.glob("FIRM_IDR_FIRMWARE-*_lang9.bin")):
        version = fw.name.replace("FIRM_IDR_FIRMWARE-", "").replace("_lang9.bin", "")
        cand = out_root / version
        cand.mkdir(parents=True, exist_ok=True)

        img0 = cand / "img0.bin"
        firmware = cand / "firmware.bin"
        rom = cand / "rom.bin"

        extract_cmd = [str(tool), "-o", str(img0), "-e", "0", str(fw)]
        extract = subprocess.run(extract_cmd, capture_output=True, text=True)

        extract_ok = extract.returncode == 0 and img0.exists() and img0.stat().st_size > 512
        if extract_ok:
            payload = img0.read_bytes()[512:]
            firmware.write_bytes(payload)
            rom.write_bytes(rom_stub)

        trace_rc: int | None = None
        fault: str | None = None
        stall_pc: str | None = None
        final_pc: str | None = None
        final_instructions: int | None = None
        trace_tail = ""

        if extract_ok:
            trace_cmd = [
                str(exe),
                "--assets-root",
                str(cand.resolve()),
                "--frontend",
                "cli",
                "--auto-trace",
                "--trace-max-steps",
                "500000",
                "--trace-stall-threshold",
                "16384",
            ]
            traced = subprocess.run(trace_cmd, cwd=str(build_dir), capture_output=True, text=True)
            trace_rc = traced.returncode
            out = (traced.stdout or "") + "\n" + (traced.stderr or "")
            trace_tail = out[-5000:]

            m_fault = re.search(r"trace: first fault[^\n]*: (.+)", out)
            m_stall = re.search(r"trace: stuck loop at pc=0x([0-9a-fA-F]+)", out)
            m_final = re.search(r"trace: final pc=0x([0-9a-fA-F]+) instructions=([0-9]+)", out)
            fault = m_fault.group(1).strip() if m_fault else None
            stall_pc = m_stall.group(1) if m_stall else None
            if m_final:
                final_pc = m_final.group(1)
                final_instructions = int(m_final.group(2))

        result = ProbeResult(
            version=version,
            firm_blob=str(fw),
            extract_ok=extract_ok,
            extract_rc=extract.returncode,
            img0_size=img0.stat().st_size if img0.exists() else 0,
            firmware_size=firmware.stat().st_size if firmware.exists() else 0,
            trace_rc=trace_rc,
            fault=fault,
            stall_pc=stall_pc,
            final_pc=final_pc,
            final_instructions=final_instructions,
            trace_tail=trace_tail,
        )
        results.append(result)
        print(
            f"{version:>10} | extract={'ok' if extract_ok else 'fail'} "
            f"| fault={fault!r} | stall={stall_pc} | final={final_pc}"
        )

    out_json = repo_root / "downloads" / "firmware" / "candidate_trace_with_stubrom.json"
    out_json.write_text(
        json.dumps([asdict(r) for r in results], indent=2), encoding="utf-8"
    )
    print(f"wrote {out_json}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

