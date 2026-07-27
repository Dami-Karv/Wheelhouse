#!/usr/bin/env python3
"""Run the blessed Apple-OF harness multiple times and emit aggregate stats."""

from __future__ import annotations

import argparse
import json
import pathlib
import re
import statistics
import subprocess
from dataclasses import asdict, dataclass


def parse_trace_output(text: str) -> tuple[str | None, str | None, str | None, str | None, int | None]:
    m_fault = re.search(r"trace: first fault[^\n]*: (.+)", text)
    m_fault_addr = re.search(r"0x([0-9a-fA-F]{8})", m_fault.group(1)) if m_fault else None
    m_stall = re.search(r"trace: stuck loop at pc=0x([0-9a-fA-F]+)", text)
    m_final = re.search(r"trace: final pc=0x([0-9a-fA-F]+) instructions=([0-9]+)", text)
    return (
        m_fault.group(1).strip() if m_fault else None,
        m_fault_addr.group(1).lower() if m_fault_addr else None,
        m_stall.group(1).lower() if m_stall else None,
        m_final.group(1).lower() if m_final else None,
        int(m_final.group(2)) if m_final else None,
    )


def parse_ui_progress(text: str) -> tuple[int | None, int | None, int | None]:
    m = re.search(
        r"trace: ui-progress bcm_access_count=([0-9]+) lcd_frames=([0-9]+) lcd_content=([01])",
        text,
    )
    if not m:
        return None, None, None
    return int(m.group(1)), int(m.group(2)), int(m.group(3))


def normalize_fault_text(fault: str) -> str:
    text = fault.strip().lower()
    if "::" in text:
        text = text.split("::", 1)[0].strip()
    text = re.sub(r"0x[0-9a-f]+", "0x*", text)
    text = re.sub(r"\s+", " ", text)
    if text.startswith("data abort"):
        return "data-abort"
    if text.startswith("prefetch abort"):
        return "prefetch-abort"
    if text.startswith("undefined instruction"):
        return "undefined-instruction"
    return text


@dataclass
class RunRecord:
    run_index: int
    returncode: int
    status: str
    first_fault: str | None
    first_fault_address: str | None
    stalled_pc: str | None
    final_pc: str | None
    final_instructions: int | None
    bcm_access_count: int | None
    lcd_frames: int | None
    lcd_content: int | None
    mmio_trace: str
    stdout_tail: str


def make_status(returncode: int, first_fault: str | None, first_fault_addr: str | None, stalled_pc: str | None, final_pc: str | None) -> str:
    if stalled_pc:
        return f"stall@{stalled_pc}"
    if first_fault_addr:
        return f"abort@{first_fault_addr}"
    if first_fault:
        return f"trap:{normalize_fault_text(first_fault)}"
    if returncode != 0:
        return f"exit:{returncode}"
    if final_pc:
        return "no-fault"
    return "unknown"


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--config",
        type=pathlib.Path,
        default=pathlib.Path("tools/blessed_apple_of_boot.json"),
        help="harness config JSON",
    )
    parser.add_argument("--runs", type=int, default=10, help="number of runs (default: 10)")
    parser.add_argument("--trace-max-steps", type=int, default=None, help="override config step budget")
    parser.add_argument(
        "--output",
        type=pathlib.Path,
        default=pathlib.Path("downloads/firmware/blessed_apple_of_5g/boot_report_aggregate.json"),
        help="aggregate report output path",
    )
    args = parser.parse_args()

    repo_root = pathlib.Path(".").resolve()
    cfg_path = (repo_root / args.config).resolve()
    if not cfg_path.exists():
        raise SystemExit(f"missing config: {cfg_path}")
    cfg = json.loads(cfg_path.read_text(encoding="utf-8"))

    exe = (repo_root / cfg["exe"]).resolve()
    firmware = (repo_root / cfg["firmware"]).resolve()
    rom = (repo_root / cfg["rom"]).resolve()
    disk_rel = str(cfg.get("disk", "")).strip()
    disk = (repo_root / disk_rel).resolve() if disk_rel else None
    output_path = (repo_root / args.output).resolve()
    out_dir = output_path.parent
    out_dir.mkdir(parents=True, exist_ok=True)

    for label, path in (("exe", exe), ("firmware", firmware), ("rom", rom)):
        if not path.exists():
            raise SystemExit(f"missing {label}: {path}")
    if disk is not None and not disk.exists():
        raise SystemExit(f"missing disk: {disk}")

    trace_max_steps = args.trace_max_steps if args.trace_max_steps is not None else int(cfg["trace_max_steps"])
    records: list[RunRecord] = []
    for i in range(args.runs):
        mmio_trace = out_dir / f"mmio_trace_run{i:02d}.log"
        cmd = [
            str(exe),
            "--firmware",
            str(firmware),
            "--rom",
            str(rom),
            "--frontend",
            "cli",
            "--trace-until-event",
            "--trace-max-steps",
            str(trace_max_steps),
            "--trace-stall-threshold",
            str(cfg["trace_stall_threshold"]),
            "--mmio-trace",
            str(mmio_trace),
            "--mmio-trace-limit",
            str(cfg["mmio_trace_limit"]),
        ]
        if disk is not None:
            cmd.extend(["--disk", str(disk)])
        if bool(cfg.get("ui_fastlane", False)):
            cmd.append("--ui-fastlane")
        if bool(cfg.get("assert_first_bcm_access", False)):
            cmd.append("--assert-first-bcm-access")
        if bool(cfg.get("assert_first_lcd_frame", False)):
            cmd.append("--assert-first-lcd-frame")
        if cfg.get("load_state_at_start"):
            cmd.extend(
                ["--load-state-at-start", str((repo_root / cfg["load_state_at_start"]).resolve())]
            )
        if cfg.get("save_state_on_ui_progress"):
            cmd.extend(
                [
                    "--save-state-on-ui-progress",
                    str((repo_root / cfg["save_state_on_ui_progress"]).resolve()),
                ]
            )
        proc = subprocess.run(cmd, cwd=str(exe.parent), capture_output=True, text=True)
        merged = (proc.stdout or "") + "\n" + (proc.stderr or "")
        first_fault, first_fault_addr, stalled_pc, final_pc, final_insn = parse_trace_output(merged)
        bcm_access_count, lcd_frames, lcd_content = parse_ui_progress(merged)
        status = make_status(proc.returncode, first_fault, first_fault_addr, stalled_pc, final_pc)
        record = RunRecord(
            run_index=i,
            returncode=proc.returncode,
            status=status,
            first_fault=first_fault,
            first_fault_address=first_fault_addr,
            stalled_pc=stalled_pc,
            final_pc=final_pc,
            final_instructions=final_insn,
            bcm_access_count=bcm_access_count,
            lcd_frames=lcd_frames,
            lcd_content=lcd_content,
            mmio_trace=str(mmio_trace),
            stdout_tail=merged[-8000:],
        )
        records.append(record)
        print(f"run {i+1}/{args.runs}: {status} rc={proc.returncode}")

    signature_counts: dict[str, int] = {}
    for r in records:
        signature_counts[r.status] = signature_counts.get(r.status, 0) + 1
    instruction_values = [r.final_instructions for r in records if r.final_instructions is not None]
    median_instructions = int(statistics.median(instruction_values)) if instruction_values else None
    pass_count = sum(1 for r in records if r.status == "no-fault")

    aggregate = {
        "asset_set_id": cfg["asset_set_id"],
        "runs": args.runs,
        "trace_max_steps": trace_max_steps,
        "pass_count": pass_count,
        "fail_count": args.runs - pass_count,
        "pass_rate": (pass_count / args.runs) if args.runs > 0 else 0.0,
        "median_final_instructions": median_instructions,
        "status_counts": signature_counts,
        "records": [asdict(r) for r in records],
    }
    output_path.write_text(json.dumps(aggregate, indent=2), encoding="utf-8")
    print(f"wrote {output_path}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
