# Start Here

Target: iPod Video 5G/5.5G, firmware boot + menu navigation first.
Policy: Apple retail OF is the primary firmware target for clickwheel-game execution.
See `docs/TARGET_FIRMWARE_POLICY.md`.

## Current Status (April 10, 2026)

- Milestone 0: completed
- Milestone 1: completed. The core now includes a real ARM backend, MMIO device mapping, deterministic instruction scheduling, refined exception-mode/vector behavior, and IRQ delivery/ack flow for the current device model.
- Milestone 2: completed. The emulator now has a desktop frontend (`--frontend win32`) with wheel/button input, native-source LCD rendering, deterministic replay record/load (`F2/F3/F4`), and full machine save/load state support (`F5/F9` and CLI `savestate/loadstate`).
- Milestone 3: advanced/partial. Firmware+disk mounting is stable, `.ipg` ingestion into an emulator FS root is implemented (`--ingest-ipg`, `--fs-root`), and per-title compatibility smoke tests are implemented (`--run-compat-tests`). Direct in-firmware title launch orchestration and DRM-complete runtime behavior remain pending.
- Runtime/device progress update:
  - IDE now supports PIO write flow and baseline LBA48 (`READ/WRITE SECTORS EXT`) handling.
  - HW700 register handling is table-driven with explicit masks/rules.
  - Timer model exposes a usec-style counter register path and persists it in state.
  - Additional regression coverage exists for IRQ/timer, BCM LCD update, clickwheel packet sequencing, and IDE write/LBA48 behavior (`phase_regression_tests`).

## Milestone 0: Infrastructure

1. Keep legal boundaries: only user-owned firmware/game files.
2. Lock scope: menu boot before game loading.
3. Define file interfaces:
   - `rom.bin` (if required by your boot path)
   - `firmware.bin`
   - `disk.img`

## Milestone 1: Core Emulator

1. Replace `cpu_stub` with real ARM core integration.
2. Expand MMIO map for:
   - interrupt controller
   - timers
   - GPIO/buttons/click wheel
   - LCD interface
   - ATA/IDE storage path
3. Implement cycle scheduler + deterministic timing.
4. Add boot/reset vectors and exception handling.

## Milestone 2: Usability

1. Replace console input with desktop window + wheel gestures.
2. Render LCD framebuffer at native iPod resolution.
3. Add save-state and deterministic input replay.

## Milestone 3: Game Runtime

1. Mount firmware + disk image consistently.
2. Implement game package ingestion pipeline (`.ipg`) into emulated FS.
3. Add compatibility tests per title.

## First source files to read

- `references/rockbox/firmware/target/arm/ipod/button-clickwheel.c`
- `references/rockbox/firmware/target/arm/pp/system-pp502x.c`
- `references/rockbox/firmware/target/arm/pp/system-target.h`
- `references/ipodloader2/interrupts.c`
- `references/ipodloader2/interrupt-entry.s`
- `references/ipodloader2/ipodhw.c`

## Execution roadmap

- See `docs/CLICKWHEEL_GAME_ROADMAP.md` for the prioritized path from current emulator state to real clickwheel game runtime.
