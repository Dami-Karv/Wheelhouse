# Clickwheel Game Roadmap (Apple OF / PP5022)

Last updated: 2026-04-11

Goal: boot Apple retail iPod Video 5G/5.5G firmware (PP5022), reach a stable menu loop, then launch and run at least one real clickwheel game.

Policy source of truth: `docs/TARGET_FIRMWARE_POLICY.md`.

## Current Snapshot

What now works:
- Emulator core runs with real scheduling, MMIO registry, LCD output path, input path, and save/load state.
- Exception/MMIO correctness regressions are fixed (exception banking/T-bit, sub-word MMIO side effects).
- Compatibility runner is now truthful (trap = fail).
- Apple-OF-style checkpoints are exposed in compat output (IDE identify/read/status/partition probe and LCD activity).
- Probe tools now aggregate non-address failures (trap/stall/exit signatures).
- Canonical "blessed" asset set and boot harness config exist under `downloads/firmware/blessed_apple_of_5g`.

What is still missing:
- A verified boot-to-menu assertion for Apple OF (today we mainly prove "no immediate fault").
- PP5022-focused address/model cleanup (remove mixed SoC assumptions).
- COP behavior strategy and documented CPU/MMU model limits.
- Enough MMIO/LCD coverage to reach menu reliably and then game-launch path.

## Completed This Cycle

- [x] Apple-OF target policy lock.
- [x] Compat truthfulness fix (trap no longer counts as pass).
- [x] Apple-OF checkpoint labels in compat output.
- [x] Probe signature aggregation for non-address failures.
- [x] Blessed Apple-OF asset set + harness config + reproducible boot report path.
- [x] Explicit `menu-reached` compat assertion.
- [x] Filesystem/launcher checkpoints in compat output.
- [x] 10-run blessed harness aggregate script.
- [x] Mixed-SoC alias gating behind runtime config flag (default off).
- [x] `docs/CPU_COP_MODEL_LIMITS.md`.
- [x] Filesystem-mount and launcher-attempt signals now use explicit IDE LBA markers.
- [x] First-fault MMIO tickets documented in `docs/MMIO_IMPLEMENTATION_TICKETS.md`.
- [x] IDE IDENTIFY payload tuned to iPod Video-era profile with regression coverage.
- [x] BCM command-coverage checklist documented from blessed trace evidence.
- [x] `game-launch-attempted` checkpoint scaffold added to compat output.
- [x] `--ui-fastlane` mode added for non-accurate boot-unblock experimentation.
- [x] Trace KPI assertions added: `--assert-first-bcm-access` / `--assert-first-lcd-frame`.
- [x] Dev loop helpers added: `--load-state-at-start` / `--save-state-on-ui-progress`.
- [x] Spin-loop analyzer added (`tools/analyze_spin_loop.py`).
- [x] MMIO blocker device scaffolds wired for MMIO-001/002/003 (CF bridge, vector band, high-reg band).
- [x] PP502x dev-controller semantics expanded (`DEV_EN/RS`, `CLOCK_SOURCE`, `PLL_CONTROL/PLL_STATUS`, `COP_CTL`).
- [x] PP502x gap A (`0x60008000..0x6000BFFF`) promoted from RAZ/WI to trace-driven clock/DMA channel model.
- [x] `0xF000F000` high-reg block aligned to MMAP register layout (8 logical/physical windows + diagnostics).
- [x] MMAP writes now drive CPU-visible remap shadows (low window + logical alias windows), eliminating early unmapped faults on blessed Apple-OF boot.
- [x] ARM core mode preference moved to ARM926 when available in Unicorn build (fallback preserved).
- [x] BCM LCD command-family coverage expanded (full-frame, rect, clear families) with regression tests.

## Priority Order (From Here)

1. Make boot success measurable.
2. Remove architecture ambiguity (PP5022-only runtime plan).
3. Close first-fault MMIO/LCD gaps for menu path.
4. Add concrete game-launch checkpoints for one target title.
5. Harden reliability/perf/regressions.

## Phase 1: Measurable Boot-to-Menu

Tasks:
1. Add explicit "menu reached" assertion in compat/tests (PC range and/or observed OF UI behavior).
2. Expand compat checkpoints with at least one filesystem-mount or launcher-path signal.
3. Add 10-run harness report (`pass_count`, `fail_signatures`, `median steps`).

Exit criteria:
- "Menu reached" is machine-checked, not inferred.
- 10-run harness report is reproducible on the blessed asset set.

## Phase 2: PP5022 Runtime Alignment

Tasks:
1. Audit `address_map.h` and gate/remove non-PP5022 aliases by default runtime profile.
2. Write a short technical note: current CPU model assumptions, MMU/CP15 limitations, and expected impact.
3. Define and implement COP handling policy (minimal emulation vs bypass behavior), with tests.

Exit criteria:
- Runtime map is coherent for the chosen hardware target.
- CPU/COP limitations are explicit and test-backed.

## Phase 3: Menu Reliability Engineering

Tasks:
1. Use first-fault traces from blessed runs to implement next three dependency MMIO regions.
2. Improve IDE identify profile to match realistic iPod Video expectations used by OF code paths.
3. Expand BCM2722 LCD command coverage required by the real menu render path.

Exit criteria:
- Menu loop reached repeatedly with no trap/stall in the configured boot budget.
- Boot reliability target: 10/10 runs on blessed set.

## Phase 4: First Real Game Launch

Tasks:
1. Select one concrete clickwheel title as target.
2. Add "game launch attempted" and "game loop entered" checkpoints.
3. Connect ingest-to-guest runtime path for that title and close missing runtime callbacks/devices.

Exit criteria:
- One real title launches from menu and is interactable.
- No fatal trap/soft-lock during a sustained play window.

## Phase 5: Stability and Scale

Tasks:
1. Save/load soak automation for menu and in-game loops.
2. Performance guardrails (responsiveness + deterministic behavior).
3. Regression expansion for new MMIO blocks and launch checkpoints.

Exit criteria:
- Repeated save/load cycles remain stable.
- Regressions are caught in CI-style local test runs.

## Immediate Next 10 Tasks

1. Add `game-loop-entered` checkpoint scaffold in compat/tests.
2. Add 10-run harness trend report (pass/fail deltas vs previous baseline).
3. Wire checkpoint/signature summaries into roadmap status reports.
4. Add PP5022-only default map profile test (ensure mixed aliases stay off by default).
5. Add COP policy prototype test (documented stub/bypass behavior).
6. Deepen MMIO-001 (`0xCF004024`) transitions with per-firmware state variants (beyond current generic ready/ack FSM).
7. Deepen MMIO-002 semantics in `0x6000E000..0x60010000` with real vector/remap side-effects from trace.
8. Expand PP502x `0x60009000..0x6000BFFF` decode with richer trace-backed non-zero status/data fields.
9. Re-capture blessed trace and require first BCM access via `--assert-first-bcm-access` in harness.
10. Add CP15/MMU behavior shim plan (TTBR/domain/enable gates) and implement first minimal path needed by blessed Apple-OF.
