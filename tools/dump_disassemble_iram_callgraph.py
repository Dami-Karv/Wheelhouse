#!/usr/bin/env python3
"""Run traced boot, dump IRAM, and emit an executed IRAM call graph + MMIO requirements."""

from __future__ import annotations

import argparse
import bisect
import collections
import json
import pathlib
import re
import subprocess
from dataclasses import asdict, dataclass

IRAM_BASE = 0x40000000
IRAM_SIZE = 0x00040000
IRAM_END = IRAM_BASE + IRAM_SIZE


@dataclass
class RunSummary:
    returncode: int
    first_fault: str | None
    first_fault_address: str | None
    stalled_pc: str | None
    final_pc: str | None
    final_instructions: int | None
    bcm_access_count: int | None
    lcd_frames: int | None


def parse_trace_summary(text: str, returncode: int) -> RunSummary:
    m_fault = re.search(r"trace: first fault[^\n]*: (.+)", text)
    m_fault_addr = re.search(r"0x([0-9a-fA-F]{8})", m_fault.group(1)) if m_fault else None
    m_stall = re.search(r"trace: stuck loop at pc=0x([0-9a-fA-F]+)", text)
    m_final = re.search(r"trace: final pc=0x([0-9a-fA-F]+) instructions=([0-9]+)", text)
    m_ui = re.search(
        r"trace: ui-progress bcm_access_count=([0-9]+) lcd_frames=([0-9]+) lcd_content=([01])",
        text,
    )
    return RunSummary(
        returncode=returncode,
        first_fault=m_fault.group(1).strip() if m_fault else None,
        first_fault_address=m_fault_addr.group(1).lower() if m_fault_addr else None,
        stalled_pc=m_stall.group(1).lower() if m_stall else None,
        final_pc=m_final.group(1).lower() if m_final else None,
        final_instructions=int(m_final.group(2)) if m_final else None,
        bcm_access_count=int(m_ui.group(1)) if m_ui else None,
        lcd_frames=int(m_ui.group(2)) if m_ui else None,
    )


def sign_extend(value: int, bits: int) -> int:
    sign = 1 << (bits - 1)
    return (value & (sign - 1)) - (value & sign)


def in_iram(addr: int) -> bool:
    return IRAM_BASE <= addr < IRAM_END


def in_firmware(addr: int, size: int) -> bool:
    return 0x10000000 <= addr < (0x10000000 + size)


def in_low_window(addr: int, size: int) -> bool:
    return 0x00000000 <= addr < size


def load_word_from_sources(
    addr: int,
    iram_blob: bytes,
    firmware_blob: bytes,
    rom_blob: bytes | None,
) -> int | None:
    if in_iram(addr):
        off = addr - IRAM_BASE
        if off < 0 or off + 4 > len(iram_blob):
            return None
        return int.from_bytes(iram_blob[off : off + 4], "little")
    if in_firmware(addr, len(firmware_blob)):
        off = addr - 0x10000000
        if off < 0 or off + 4 > len(firmware_blob):
            return None
        return int.from_bytes(firmware_blob[off : off + 4], "little")
    if rom_blob is not None and in_low_window(addr, len(rom_blob)):
        off = addr
        if off < 0 or off + 4 > len(rom_blob):
            return None
        return int.from_bytes(rom_blob[off : off + 4], "little")
    return None


def decode_branch_target(pc: int, insn: int) -> tuple[str, int] | None:
    cond = (insn >> 28) & 0xF
    if ((insn >> 25) & 0x7) == 0b101:
        imm24 = insn & 0x00FFFFFF
        signed = sign_extend(imm24 << 2, 26)
        target = (pc + 8 + signed) & 0xFFFFFFFF
        link = (insn >> 24) & 1
        if cond == 0xF:
            return ("blx-imm", target)
        return ("bl" if link else "b", target)

    # LDR pc, [pc, +/-imm12] (veneer style)
    if (insn & 0x0F7F0000) == 0x051F0000:
        imm12 = insn & 0xFFF
        up = ((insn >> 23) & 1) == 1
        literal_addr = (pc + 8 + imm12) if up else (pc + 8 - imm12)
        return ("ldr-pc-literal", literal_addr & 0xFFFFFFFF)

    # BX/BLX register
    if (insn & 0x0FFFFFF0) == 0x012FFF10:
        reg = insn & 0xF
        return (f"bx-r{reg}", -1)
    if (insn & 0x0FFFFFF0) == 0x012FFF30:
        reg = insn & 0xF
        return (f"blx-r{reg}", -1)

    return None


def decode_line(pc: int, insn: int, load_word_fn) -> str:
    info = decode_branch_target(pc, insn)
    if info is None:
        return f"0x{pc:08x}: .word 0x{insn:08x}"
    kind, value = info
    if kind == "ldr-pc-literal":
        literal_word = load_word_fn(value)
        if literal_word is None:
            return f"0x{pc:08x}: ldr pc, [pc, ...] ; literal @0x{value:08x} (out-of-range)"
        return f"0x{pc:08x}: ldr pc, [pc, ...] ; literal @0x{value:08x} => 0x{literal_word:08x}"
    if value >= 0:
        return f"0x{pc:08x}: {kind} 0x{value:08x}"
    return f"0x{pc:08x}: {kind}"


def parse_pc_trace(path: pathlib.Path) -> list[int]:
    pcs: list[int] = []
    rx = re.compile(r"^\d+\s+step=\d+\s+pc=0x([0-9a-fA-F]+)\s*$")
    with path.open("r", encoding="utf-8", errors="replace") as f:
        for line in f:
            m = rx.match(line.strip())
            if m:
                pcs.append(int(m.group(1), 16))
    return pcs


@dataclass
class MmioEvent:
    op: str
    addr: int
    size: int
    value: int
    pc: int | None
    region: str


def parse_mmio_trace(path: pathlib.Path) -> list[MmioEvent]:
    events: list[MmioEvent] = []
    rx = re.compile(
        r"^\d+\s+([RW])\s+addr=0x([0-9a-fA-F]+)\s+size=(\d+)\s+value=0x([0-9a-fA-F]+)"
        r"(?:\s+pc=0x([0-9a-fA-F]+))?\s+region=(.+)\s*$"
    )
    with path.open("r", encoding="utf-8", errors="replace") as f:
        for line in f:
            m = rx.match(line.strip())
            if not m:
                continue
            events.append(
                MmioEvent(
                    op=m.group(1),
                    addr=int(m.group(2), 16),
                    size=int(m.group(3), 10),
                    value=int(m.group(4), 16),
                    pc=int(m.group(5), 16) if m.group(5) else None,
                    region=m.group(6),
                )
            )
    return events


def classify_requirement(event: MmioEvent) -> str:
    addr = event.addr
    if event.region == "unmapped":
        return "UNMAPPED_REGION_ACCESS"
    if 0xF000F000 <= addr <= 0xF000FFFF:
        return "MMAP_REMAP_SEQUENCE"
    if 0x60008000 <= addr < 0x6000C000:
        return "PP502X_GAP_CLOCK_DMA_SEMANTICS"
    if 0x6000E000 <= addr < 0x61000000:
        return "VECTOR_REMAP_CONTROL_PATH"
    if 0xCF000000 <= addr < 0xD0000000:
        return "CF_BRIDGE_FSM"
    if 0xC3000400 <= addr < 0xC3000500:
        return "IDE_SECONDARY_TIMING_WINDOW"
    if 0x70000000 <= addr < 0x70100000:
        return "HW700_BOOT_STATUS_BITS"
    if 0x30000000 <= addr < 0x30100000:
        return "BCM_LCD_PATH_REACHED"
    return "OTHER_MMIO"


def nearest_function(starts: list[int], pc: int) -> int | None:
    if not starts:
        return None
    i = bisect.bisect_right(starts, pc) - 1
    if i < 0:
        return None
    return starts[i]


def resolve_path(repo_root: pathlib.Path, value: str | None) -> pathlib.Path | None:
    if value is None or value == "":
        return None
    p = pathlib.Path(value)
    if p.is_absolute():
        return p
    return (repo_root / p).resolve()


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--config",
        type=pathlib.Path,
        default=pathlib.Path("tools/blessed_apple_of_boot.json"),
        help="Boot harness JSON with firmware/rom/disk paths",
    )
    parser.add_argument(
        "--output-dir",
        type=pathlib.Path,
        default=pathlib.Path("downloads/firmware/iram_callgraph"),
        help="Directory for traces, IRAM dump, and reports",
    )
    parser.add_argument(
        "--exe",
        type=pathlib.Path,
        default=None,
        help="Override ipodemu executable path",
    )
    parser.add_argument("--trace-max-steps", type=int, default=None)
    parser.add_argument("--trace-stall-threshold", type=int, default=None)
    parser.add_argument("--trace-batch-insn", type=int, default=1)
    parser.add_argument("--mmio-trace-limit", type=int, default=None)
    parser.add_argument("--pc-trace-limit", type=int, default=0)
    parser.add_argument(
        "--ui-fastlane",
        action="store_true",
        help="Enable non-accurate fastlane poll behavior for exploration runs",
    )
    parser.add_argument(
        "--trace-ignore-swi",
        action="store_true",
        help="Continue tracing after software interrupt traps",
    )
    parser.add_argument(
        "--skip-run",
        action="store_true",
        help="Skip emulator execution and only analyze existing output files",
    )
    args = parser.parse_args()

    repo_root = pathlib.Path(__file__).resolve().parents[1]
    cfg_path = args.config if args.config.is_absolute() else (repo_root / args.config)
    cfg_path = cfg_path.resolve()
    if not cfg_path.exists():
        raise SystemExit(f"missing config: {cfg_path}")

    cfg = json.loads(cfg_path.read_text(encoding="utf-8"))
    exe = resolve_path(repo_root, str(args.exe) if args.exe else cfg.get("exe", "emulator/build/ipodemu.exe"))
    firmware = resolve_path(repo_root, cfg.get("firmware"))
    rom = resolve_path(repo_root, cfg.get("rom"))
    disk = resolve_path(repo_root, cfg.get("disk"))
    if exe is None or not exe.exists():
        raise SystemExit(f"missing emulator exe: {exe}")
    if firmware is None or not firmware.exists():
        raise SystemExit(f"missing firmware file: {firmware}")
    if rom is not None and not rom.exists():
        raise SystemExit(f"missing rom file: {rom}")
    if disk is not None and not disk.exists():
        disk = None

    trace_max_steps = int(args.trace_max_steps or int(cfg.get("trace_max_steps", 300000)))
    trace_stall_threshold = int(
        args.trace_stall_threshold or int(cfg.get("trace_stall_threshold", 16384))
    )
    mmio_trace_limit = int(args.mmio_trace_limit or int(cfg.get("mmio_trace_limit", 200000)))

    out_dir = args.output_dir if args.output_dir.is_absolute() else (repo_root / args.output_dir)
    out_dir = out_dir.resolve()
    out_dir.mkdir(parents=True, exist_ok=True)
    mmio_trace_path = out_dir / "mmio_trace.log"
    pc_trace_path = out_dir / "pc_trace.log"
    iram_dump_path = out_dir / "iram_dump.bin"
    stdout_path = out_dir / "ipodemu_stdout.log"
    stderr_path = out_dir / "ipodemu_stderr.log"
    report_path = out_dir / "iram_callgraph_report.json"
    dot_path = out_dir / "iram_callgraph.dot"
    text_path = out_dir / "iram_callgraph_summary.txt"

    run_summary: RunSummary | None = None
    cmd: list[str] = []
    if not args.skip_run:
        cmd = [
            str(exe),
            "--firmware",
            str(firmware),
            "--frontend",
            "cli",
            "--trace-until-event",
            "--trace-max-steps",
            str(trace_max_steps),
            "--trace-batch-insn",
            str(max(1, args.trace_batch_insn)),
            "--trace-stall-threshold",
            str(trace_stall_threshold),
            "--trace-ignore-swi",
            "--mmio-trace",
            str(mmio_trace_path),
            "--mmio-trace-limit",
            str(mmio_trace_limit),
            "--pc-trace",
            str(pc_trace_path),
            "--pc-trace-limit",
            str(max(0, args.pc_trace_limit)),
            "--dump-iram",
            str(iram_dump_path),
        ]
        if rom is not None:
            cmd += ["--rom", str(rom)]
        if disk is not None:
            cmd += ["--disk", str(disk)]
        if args.ui_fastlane:
            cmd.append("--ui-fastlane")

        proc = subprocess.run(cmd, cwd=str(exe.parent), capture_output=True, text=True)
        stdout_path.write_text(proc.stdout or "", encoding="utf-8")
        stderr_path.write_text(proc.stderr or "", encoding="utf-8")
        merged = (proc.stdout or "") + "\n" + (proc.stderr or "")
        run_summary = parse_trace_summary(merged, proc.returncode)
    else:
        if stdout_path.exists() or stderr_path.exists():
            merged = ""
            if stdout_path.exists():
                merged += stdout_path.read_text(encoding="utf-8", errors="replace")
            if stderr_path.exists():
                merged += "\n" + stderr_path.read_text(encoding="utf-8", errors="replace")
            run_summary = parse_trace_summary(merged, 0)

    if not pc_trace_path.exists():
        raise SystemExit(f"missing pc trace file: {pc_trace_path}")
    if not mmio_trace_path.exists():
        raise SystemExit(f"missing mmio trace file: {mmio_trace_path}")
    if not iram_dump_path.exists():
        raise SystemExit(f"missing iram dump file: {iram_dump_path}")

    pc_samples = parse_pc_trace(pc_trace_path)
    iram_samples = [pc for pc in pc_samples if in_iram(pc)]

    iram_blob = iram_dump_path.read_bytes()
    firmware_blob = firmware.read_bytes()
    rom_blob = rom.read_bytes() if rom is not None else None

    def load_word(addr: int) -> int | None:
        return load_word_from_sources(addr, iram_blob, firmware_blob, rom_blob)

    unique_iram_pcs_order: list[int] = []
    seen = set()
    for pc in pc_samples:
        if pc not in seen:
            seen.add(pc)
            unique_iram_pcs_order.append(pc)

    analysis_samples = iram_samples
    analysis_range = "iram"
    if not analysis_samples:
        firmware_samples = [pc for pc in pc_samples if in_firmware(pc, len(firmware_blob))]
        low_samples = [pc for pc in pc_samples if in_low_window(pc, len(rom_blob or b""))]
        if len(firmware_samples) >= len(low_samples):
            analysis_samples = firmware_samples
            analysis_range = "firmware"
        else:
            analysis_samples = low_samples
            analysis_range = "low-window"
        if not analysis_samples:
            raise SystemExit("no analyzable PCs captured in IRAM/firmware/low windows")

    pc_counts = collections.Counter(analysis_samples)
    transition_counts: collections.Counter[tuple[int, int, str]] = collections.Counter()
    call_targets: set[int] = set()

    for i in range(len(analysis_samples) - 1):
        src = analysis_samples[i]
        dst = analysis_samples[i + 1]
        kind = "flow"
        insn = load_word(src)
        if insn is not None:
            decoded = decode_branch_target(src, insn)
            if decoded is not None:
                dkind, dtarget = decoded
                kind = dkind
                if dkind == "ldr-pc-literal":
                    literal = load_word(dtarget)
                    if literal is not None and literal == dst:
                        kind = "ldr-pc-jump"
                elif dtarget == dst and dkind in {"bl", "blx-imm"}:
                    call_targets.add(dst)
        transition_counts[(src, dst, kind)] += 1

    function_starts = set(call_targets)
    function_starts.add(analysis_samples[0])
    sorted_function_starts = sorted(function_starts)
    function_counts: collections.Counter[int] = collections.Counter()
    for pc, c in pc_counts.items():
        f = nearest_function(sorted_function_starts, pc)
        if f is not None:
            function_counts[f] += c

    function_call_edges: collections.Counter[tuple[int, int, str]] = collections.Counter()
    for (src, dst, kind), c in transition_counts.items():
        if kind not in {"bl", "blx-imm", "blx-r14", "blx-r12", "blx-r3", "ldr-pc-jump"}:
            continue
        src_f = nearest_function(sorted_function_starts, src)
        dst_f = nearest_function(sorted_function_starts, dst)
        if src_f is None or dst_f is None:
            continue
        function_call_edges[(src_f, dst_f, kind)] += c

    mmio_events = parse_mmio_trace(mmio_trace_path)
    mmio_by_addr = collections.Counter(ev.addr for ev in mmio_events)
    mmio_by_requirement = collections.Counter(classify_requirement(ev) for ev in mmio_events)
    requirement_examples: dict[str, list[str]] = {}
    for ev in mmio_events:
        key = classify_requirement(ev)
        requirement_examples.setdefault(key, [])
        if len(requirement_examples[key]) < 6:
            requirement_examples[key].append(f"0x{ev.addr:08x}")

    mmio_by_function: dict[str, dict[str, int]] = {}
    for ev in mmio_events:
        if ev.pc is None:
            continue
        if analysis_range == "iram" and not in_iram(ev.pc):
            continue
        if analysis_range == "firmware" and not in_firmware(ev.pc, len(firmware_blob)):
            continue
        if analysis_range == "low-window" and not in_low_window(ev.pc, len(rom_blob or b"")):
            continue
        f = nearest_function(sorted_function_starts, ev.pc)
        if f is None:
            continue
        fk = f"0x{f:08x}"
        mmio_by_function.setdefault(fk, {})
        ak = f"0x{ev.addr:08x}"
        mmio_by_function[fk][ak] = mmio_by_function[fk].get(ak, 0) + 1

    top_functions = [f for f, _ in function_counts.most_common(24)]
    function_disasm: dict[str, list[str]] = {}
    for f in top_functions:
        lines: list[str] = []
        for off in range(0, 32, 4):
            pc = f + off
            insn = load_word(pc)
            if insn is None:
                break
            lines.append(decode_line(pc, insn, load_word))
        function_disasm[f"0x{f:08x}"] = lines

    transition_rows = [
        {
            "src": f"0x{src:08x}",
            "dst": f"0x{dst:08x}",
            "kind": kind,
            "count": count,
        }
        for (src, dst, kind), count in transition_counts.most_common(200)
    ]
    function_edge_rows = [
        {
            "src_function": f"0x{src:08x}",
            "dst_function": f"0x{dst:08x}",
            "kind": kind,
            "count": count,
        }
        for (src, dst, kind), count in function_call_edges.most_common(200)
    ]
    top_mmio = [
        {"addr": f"0x{addr:08x}", "count": count}
        for addr, count in mmio_by_addr.most_common(80)
    ]
    requirement_rows = [
        {
            "requirement": key,
            "count": count,
            "example_addrs": requirement_examples.get(key, []),
        }
        for key, count in mmio_by_requirement.most_common()
    ]

    report = {
        "run": asdict(run_summary) if run_summary else None,
        "inputs": {
            "config": str(cfg_path),
            "command": cmd,
            "firmware": str(firmware),
            "rom": str(rom) if rom else "",
            "disk": str(disk) if disk else "",
        },
        "files": {
            "pc_trace": str(pc_trace_path),
            "mmio_trace": str(mmio_trace_path),
            "iram_dump": str(iram_dump_path),
            "stdout": str(stdout_path),
            "stderr": str(stderr_path),
            "dot": str(dot_path),
            "summary_txt": str(text_path),
        },
        "stats": {
            "pc_samples_total": len(pc_samples),
            "pc_samples_iram": len(iram_samples),
            "unique_pc_samples": len(unique_iram_pcs_order),
            "analysis_range": analysis_range,
            "analysis_samples": len(analysis_samples),
            "mmio_events": len(mmio_events),
            "functions_detected": len(sorted_function_starts),
        },
        "top_function_execution_counts": [
            {"function": f"0x{f:08x}", "count": c}
            for f, c in function_counts.most_common(40)
        ],
        "function_disassembly": function_disasm,
        "transition_edges": transition_rows,
        "function_call_edges": function_edge_rows,
        "top_mmio_addrs": top_mmio,
        "mmio_requirement_candidates": requirement_rows,
        "mmio_by_function": mmio_by_function,
    }
    report_path.write_text(json.dumps(report, indent=2), encoding="utf-8")

    with dot_path.open("w", encoding="utf-8") as dot:
        dot.write("digraph iram_callgraph {\n")
        dot.write('  rankdir="LR";\n')
        for f, cnt in function_counts.most_common(80):
            dot.write(f'  "0x{f:08x}" [label="0x{f:08x}\\nexec={cnt}"];\n')
        for (src, dst, kind), c in function_call_edges.most_common(200):
            dot.write(
                f'  "0x{src:08x}" -> "0x{dst:08x}" [label="{kind} x{c}"];\n'
            )
        dot.write("}\n")

    lines = []
    lines.append("IRAM Call Graph Summary")
    lines.append("")
    if run_summary is not None:
        lines.append(f"run.returncode={run_summary.returncode}")
        lines.append(f"run.first_fault={run_summary.first_fault}")
        lines.append(f"run.stalled_pc={run_summary.stalled_pc}")
        lines.append(f"run.final_pc={run_summary.final_pc}")
        lines.append(
            f"run.ui bcm_access_count={run_summary.bcm_access_count} lcd_frames={run_summary.lcd_frames}"
        )
        lines.append("")
    lines.append(f"pc_samples_total={len(pc_samples)}")
    lines.append(f"pc_samples_iram={len(iram_samples)}")
    lines.append(f"unique_pc_samples={len(unique_iram_pcs_order)}")
    lines.append(f"analysis_range={analysis_range}")
    lines.append(f"analysis_samples={len(analysis_samples)}")
    lines.append(f"functions_detected={len(sorted_function_starts)}")
    lines.append(f"mmio_events={len(mmio_events)}")
    lines.append("")
    lines.append("Top MMIO Requirement Candidates")
    for row in requirement_rows[:12]:
        lines.append(
            f"- {row['requirement']}: {row['count']} hits examples={','.join(row['example_addrs'])}"
        )
    lines.append("")
    lines.append("Top Function Call Edges")
    for row in function_edge_rows[:20]:
        lines.append(
            f"- {row['src_function']} -> {row['dst_function']} ({row['kind']}) x{row['count']}"
        )
    lines.append("")
    lines.append(f"JSON report: {report_path}")
    lines.append(f"DOT graph: {dot_path}")
    text_path.write_text("\n".join(lines) + "\n", encoding="utf-8")

    print(f"wrote {report_path}")
    print(f"wrote {dot_path}")
    print(f"wrote {text_path}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
