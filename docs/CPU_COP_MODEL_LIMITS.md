# CPU and COP Model Limits (Current)

Date: 2026-04-11

This document describes known modeling limits in the current emulator so results are interpreted correctly.

## 1) CPU Core Model

Current implementation:
- Unicorn ARM backend initialized with `UC_MODE_ARM | UC_MODE_THUMB | UC_MODE_ARM946` (fallback without ARM946 if unavailable).

Why this matters:
- PP5022 hardware is ARM926-family based in real devices.
- ARM946-oriented execution is good enough for many straight-line bring-up paths, but it is not a full hardware-equivalent model.

Practical impact:
- Firmware may execute for long spans but diverge when relying on exact CP15/MMU/cache behavior.
- "No immediate trap" is not equivalent to "architecturally correct boot."

## 2) MMU / CP15 Semantics

Current implementation:
- No full system-level MMU/TLB/domain model equivalent to real PP5022 behavior.
- Cache-control side effects are represented primarily through SoC-visible stubs and selected behaviors.

Practical impact:
- Any firmware path that depends on exact CP15 state transitions can misbehave silently.
- Some trap-free runs may still be semantically wrong.

## 3) COP (Second Core) Behavior

Current implementation:
- Single active execution context in emulator loop.
- COP control register area exists in MMIO model, but there is no second concurrently executing CPU model.

Practical impact:
- Firmware paths that wait for COP-side progress can stall or take incorrect branches.
- Audio/auxiliary workload split behavior is not representative yet.

## 4) How We Compensate Right Now

- Compatibility runner treats runtime traps as failures.
- Checkpoints focus on concrete boot signals (IDE activity, LCD activity, runtime PC movement).
- Blessed harness and repeated-run reports are used for regression tracking instead of "single run looked fine."

## 5) Near-Term Plan

1. Keep PP5022 target policy strict and avoid mixed-SoC assumptions by default.
2. Document and gate mixed alias behavior behind explicit runtime flags.
3. Add explicit COP strategy (minimal model or bypass policy) with tests.
4. Continue MMIO closure from first-fault order on blessed assets.

