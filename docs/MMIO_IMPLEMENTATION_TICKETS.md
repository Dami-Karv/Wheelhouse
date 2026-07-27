# MMIO Implementation Tickets (First-Fault Ordered)

Last updated: 2026-04-11

Source datasets:
- `downloads/firmware/candidate_trace_runs.json`
- `downloads/firmware/BOOT_PROBE_REPORT_2026-04-11.md`
- `downloads/firmware/blessed_apple_of_5g/mmio_trace.log`

## Ticket MMIO-001: CF Bridge Region Decode

Priority: P0  
Region: `0xCF000000..0xCFFFFFFF` (first fault at `0xCF004024`)

Evidence:
- `candidate_trace_runs.json` shows `data abort accessing 0xCF004024` in first-fault order.
- This fault appears early (`outer step 3/4`) on legacy Apple firmware candidates.

Scope:
- Replace pure RAZ/WI behavior in the CF bridge band with decoded registers for the subset firmware touches first.
- Add trace-driven register table for `0xCF004000` page, starting with `0x24` offset and adjacent offsets observed in follow-up traces.

Acceptance:
- No immediate `0xCF004024` abort on candidate boot runs.

## Ticket MMIO-002: PP502x Vector-Remap Control Path

Priority: P0  
Region: `0x6000E000..0x60010000` (INT-vector/boot-control neighborhood)

Evidence:
- First-fault order includes repeated `prefetch abort at 0x00001000`.
- This usually indicates vector base/remap path mismatch, not a normal code fetch target.

Scope:
- Implement the vector-base control registers in the PP502x gap2 band that govern exception vector dispatch/remap.
- Wire those registers into `ArmCpu::current_vector_base()` logic so vector fetches follow programmed base.

Acceptance:
- Candidate boots no longer fault at `0x00001000` when remap control is exercised.

## Ticket MMIO-003: SoC High Control Registers (`0xF000F000` page)

Priority: P1  
Region: `0xF000F000..0xF000F01F`

Evidence:
- Blessed trace (`blessed_apple_of_5g/mmio_trace.log`) is dominated by this page:
  - `0xF000F000`, `0xF000F004`, `0xF000F008`, `0xF000F00C`, `0xF000F010`, `0xF000F014`
- Current run loops on these writes without progressing to filesystem/LCD milestones.

Scope:
- Implement decoded semantics for the six hot registers above instead of silent RAZ/WI.
- Add register-level comments for each decoded bitfield, tied to observed boot behavior.

Acceptance:
- Boot advances beyond the current hot-loop pattern and reaches additional checkpoints (IDE filesystem mount/LCD activity).
