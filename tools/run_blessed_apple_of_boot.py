#!/usr/bin/env python3
"""Run the canonical Apple-OF boot harness from a pinned config JSON."""

from __future__ import annotations

import argparse
import json
import pathlib
import re
import subprocess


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


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--config",
        type=pathlib.Path,
        default=pathlib.Path("tools/blessed_apple_of_boot.json"),
        help="harness config JSON",
    )
    args = parser.parse_args()

    repo_root = pathlib.Path(".").resolve()
    config_path = (repo_root / args.config).resolve()
    if not config_path.exists():
        raise SystemExit(f"missing config: {config_path}")

    cfg = json.loads(config_path.read_text(encoding="utf-8"))

    exe = (repo_root / cfg["exe"]).resolve()
    firmware = (repo_root / cfg["firmware"]).resolve()
    rom = (repo_root / cfg["rom"]).resolve()
    disk_rel = str(cfg.get("disk", "")).strip()
    disk = (repo_root / disk_rel).resolve() if disk_rel else None
    mmio_trace = (repo_root / cfg["mmio_trace"]).resolve() if cfg.get("mmio_trace") else None
    report = (repo_root / cfg["report"]).resolve()
    report.parent.mkdir(parents=True, exist_ok=True)

    for label, path in (
        ("exe", exe),
        ("firmware", firmware),
        ("rom", rom),
    ):
        if not path.exists():
            raise SystemExit(f"missing {label}: {path}")
    if disk is not None and not disk.exists():
        raise SystemExit(f"missing disk: {disk}")

    cmd = [
        str(exe),
        "--firmware",
        str(firmware),
        "--rom",
        str(rom),
        "--frontend",
        "cli",
        "--auto-trace",
        "--trace-max-steps",
        str(cfg["trace_max_steps"]),
        "--trace-stall-threshold",
        str(cfg["trace_stall_threshold"]),
    ]
    if cfg.get("mmio_trace"):
        cmd.extend(["--mmio-trace", str(repo_root / cfg["mmio_trace"]), "--mmio-trace-limit", str(cfg["mmio_trace_limit"])])
    if disk is not None:
        cmd.extend(["--disk", str(disk)])
    if bool(cfg.get("ui_fastlane", False)):
        cmd.append("--ui-fastlane")
    if bool(cfg.get("assert_first_bcm_access", False)):
        cmd.append("--assert-first-bcm-access")
    if bool(cfg.get("assert_first_lcd_frame", False)):
        cmd.append("--assert-first-lcd-frame")
    if cfg.get("load_state_at_start"):
        cmd.extend(["--load-state-at-start", str((repo_root / cfg["load_state_at_start"]).resolve())])
    if cfg.get("save_state_on_ui_progress"):
        cmd.extend(
            [
                "--save-state-on-ui-progress",
                str((repo_root / cfg["save_state_on_ui_progress"]).resolve()),
            ]
        )

    proc = subprocess.run(cmd, cwd=str(exe.parent), capture_output=True, text=True)
    merged = (proc.stdout or "") + "\n" + (proc.stderr or "")
    first_fault, first_fault_addr, stalled_pc, final_pc, final_insn = parse_trace_output(
        merged
    )
    bcm_access_count, lcd_frames, lcd_content = parse_ui_progress(merged)

    status = "no-fault"
    if stalled_pc:
        status = f"stall@{stalled_pc}"
    elif first_fault_addr:
        status = f"abort@{first_fault_addr}"
    elif first_fault:
        status = f"trap:{first_fault.lower()}"
    elif proc.returncode != 0:
        status = f"exit:{proc.returncode}"

    out = {
        "asset_set_id": cfg["asset_set_id"],
        "returncode": proc.returncode,
        "status": status,
        "first_fault": first_fault,
        "first_fault_address": first_fault_addr,
        "stalled_pc": stalled_pc,
        "final_pc": final_pc,
        "final_instructions": final_insn,
        "bcm_access_count": bcm_access_count,
        "lcd_frames": lcd_frames,
        "lcd_content": lcd_content,
        "mmio_trace": str(mmio_trace),
        "disk": str(disk) if disk is not None else None,
        "stdout_tail": merged[-8000:],
    }
    report.write_text(json.dumps(out, indent=2), encoding="utf-8")
    print(f"asset-set: {cfg['asset_set_id']}")
    print(f"status: {status}")
    print(f"report: {report}")
    return 0 if proc.returncode == 0 else proc.returncode


if __name__ == "__main__":
    raise SystemExit(main())
