# Milestone Status (2026-04-09)

## Scope Requested

1. Legal boundaries: user-owned firmware/game files only.
2. Lock scope: menu boot before game loading.
3. Define file interfaces for `rom.bin`, `firmware.bin`, `disk.img`.
4. Milestone 1 core emulator implementation.

## Implementation Status

### 1) Legal boundaries

Status: done

- No Apple firmware or game binaries are bundled.
- Runtime requires user-provided `firmware.bin` and accepts user-provided `rom.bin` and `disk.img`.
- Missing file paths fail with explicit errors.

### 2) Scope lock (menu boot before games)

Status: done

- Runtime is focused on firmware boot path and platform core.
- Game package ingestion/staging pipeline exists, but direct game-launch runtime integration remains incomplete.

### 3) File interfaces

Status: done

- `rom.bin`: optional (`--rom`), mapped at ROM/vector base.
- `firmware.bin`: required (`--firmware`), mapped as executable firmware region.
- `disk.img`: supported (`--disk`) and attached to IDE controller model.

### 4) Milestone 1 core emulator

Status: done (core/foundation)

- CPU core: `cpu_stub` replaced with Unicorn ARM backend (`ArmCpu`).
- MMIO map implemented for:
  - interrupt controller
  - timer block
  - GPIO/buttons/click wheel
  - LCD registers
  - ATA/IDE register model with sector read command path
- Deterministic scheduler:
  - fixed instruction quantum loop
  - deterministic per-instruction CPU stepping inside each quantum
  - deterministic timer tick and IRQ handoff into CPU exception path
- Boot/reset vectors and exception handling:
  - reset vector boot setup
  - exception vector dispatch (`undefined`, `prefetch abort`, `data abort`, `irq`, etc.)
  - invalid memory/instruction traps routed to vectors
  - CPSR/SPSR and mode transitions for exception entry (including IRQ mode)

### 5) Milestone 2 start (usability)

Status: done

- Added desktop frontend mode (`--frontend win32`) with real-time event loop.
- Added keyboard + mouse-wheel input mapping to click-wheel/button MMIO state.
- Added LCD framebuffer model and live rendering path (native 320x240 source).
- Added initial deterministic input replay hooks:
  - `F2` toggle record
  - `F3` save replay file
  - `F4` load + play replay file
- Added full machine save/load state support:
  - `F5` save state file
  - `F9` load state file
  - CLI commands: `savestate [path]`, `loadstate [path]`
  - State serialization covers CPU registers/memory and MMIO device state

### 6) Milestone 3 progress (game runtime pipeline)

Status: advanced/partial

- Firmware + disk mount behavior is now stable and configurable.
- Added `.ipg` ingestion pipeline into emulator FS root:
  - `--fs-root <path>`
  - `--ingest-ipg <file.ipg>`
  - `--ingest-ipg-dir <directory>`
  - `--ingest-only`
- Ingestion modes:
  - zip-like `.ipg` packages are expanded into `iPod_Control/Games_RO/<title_id>/`
  - non-zip packages are staged as `package.ipg` in the same target
  - package copies are tracked in `iPod_Control/iTunes/IPG_Library/`
  - manifest is maintained at `compat/titles.tsv`
- Added per-title compatibility smoke tests:
  - `--run-compat-tests`
  - `--compat-manifest <path>`
  - `--compat-steps <n>`
  - each title is validated for staged file presence + boot-smoke execution

## Validated

- Build succeeds with local toolchain and local `unicorn.dll`.
- Smoke test runs with user-provided dummy `rom.bin`, `firmware.bin`, `disk.img`.
- Undefined instruction trap moves PC to vector address (`0x4`) as expected.

## Current Limits

- IDE emulation is minimal and currently focuses on basic read-sector command behavior.
- Desktop frontend currently uses Win32 APIs (SDL integration is still pending).
- IRQ/exception semantics are practical and deterministic, not cycle-perfect hardware fidelity.
- `.ipg` ingestion is host-side staging into emulator FS root and manifest tracking; direct in-firmware title launch and DRM-equivalent behavior are not yet complete.
