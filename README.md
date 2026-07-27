# iPod Emulator Starter Kit

This repository is a from-scratch emulator project focused on:
- Target hardware: iPod Video 5G/5.5G
- Target firmware policy: Apple retail OF on PP5022
- End goal: boot to menu, then launch and run real clickwheel games

Policy source: `docs/TARGET_FIRMWARE_POLICY.md`  
Execution plan: `docs/CLICKWHEEL_GAME_ROADMAP.md`

## Current State (Short)

Working today:
- Emulator core, MMIO registry, IRQ/timer scheduler, LCD path, input path, and save/load state.
- Exception and MMIO correctness fixes for major early blockers.
- Trace tooling for first-fault analysis and MMIO logging.
- Compatibility runner with truthful behavior (trap => fail) and checkpoint output.
- Blessed Apple-OF asset set and reproducible boot harness config.

Not solved yet:
- Deterministic menu-reached assertion.
- Full PP5022-only runtime alignment and remaining MMIO/LCD coverage.
- End-to-end real title launch path.

## Build and Run

Build:

```powershell
cd .\starter-kit
powershell -ExecutionPolicy Bypass -File .\tools\build.ps1
```

Run with your own assets:

```powershell
.\emulator\build\ipodemu.exe --rom .\assets\rom\rom.bin --firmware .\assets\firmware\firmware.bin --disk .\assets\storage\disk.img
```

Import an Apple updater you downloaded from Apple (the extracted binaries stay
local and must not be committed):

```powershell
python .\tools\import_apple_updater.py --apple-updater C:\path\to\iPodUpdater.exe
.\emulator\build\ipodemu.exe --assets-root .\user-assets\apple_of_5g
```

Run Win32 frontend:

```powershell
.\emulator\build\ipodemu.exe --frontend win32 --rom .\assets\rom\rom.bin --firmware .\assets\firmware\firmware.bin --disk .\assets\storage\disk.img
```

Trace mode example:

```powershell
.\emulator\build\ipodemu.exe --firmware .\assets\firmware\firmware.bin --trace-until-event --trace-max-steps 200000 --mmio-trace .\mmio_trace.log
```

## Blessed Apple-OF Harness

Canonical config:
- `tools/blessed_apple_of_boot.json`

Create/update pinned asset hashes:

```powershell
python .\tools\create_blessed_apple_of_set.py
```

Run the blessed boot harness:

```powershell
python .\tools\run_blessed_apple_of_boot.py
```

Outputs:
- `downloads/firmware/blessed_apple_of_5g/asset_set.json`
- `downloads/firmware/blessed_apple_of_5g/boot_report.json`
- `downloads/firmware/blessed_apple_of_5g/mmio_trace.log`

## Compat and Ingest

Ingest `.ipg` into emulated FS:

```powershell
.\emulator\build\ipodemu.exe --fs-root .\assets\emulated_fs --ingest-ipg .\games\Example.ipg --ingest-only
```

Run compatibility checks:

```powershell
.\emulator\build\ipodemu.exe --rom .\assets\rom\rom.bin --firmware .\assets\firmware\firmware.bin --fs-root .\assets\emulated_fs --run-compat-tests --compat-steps 10000
```

## External Sources (What To Use Each For)

1. iPod Clickwheel Games Preservation Project  
Link: https://github.com/Olsro/ipodclickwheelgamespreservationproject  
Use for:
- Real-world game authorization workflow (`IC-Info.sidb` expectations)
- Practical launch preconditions for preserved clickwheel titles
- VM/iTunes spoof context for preservation workflows

2. Rockpod (nuxcodes fork)  
Link: https://github.com/nuxcodes/rockpod  
Use for:
- Modern PP5022-era reverse-engineering insights (USB/audio/auth/power behavior)
- Recent low-level implementation clues not present in older docs

3. Rockbox iPod target tree (de facto PP5022 hardware manual)  
Links:
- https://git.rockbox.org/cgit/rockbox.git/tree/firmware/target/arm/ipod
- Mirror: https://github.com/Rockbox/rockbox/tree/master/firmware/target/arm/ipod  
Use for:
- Register map and MMIO semantics (`system-pp.c`, `power-ipod.c`, `usb-pp.c`, etc.)
- IRQ/GPIO/I2C/ATA behavior references for emulator modeling

4. HDD Guru forums  
Link: https://forum.hddguru.com/  
Use for:
- Toshiba 1.8" ZIF/CE-ATA drive behavior and identify-profile details
- ATA identify data needed for realistic disk-device emulation

## Existing Local References

- `references/rockbox`
- `references/ipodloader2`
- `references/ipodclickwheelgamespreservationproject`

Windows note for preservation repo:
- Some paths include `:` and cannot be checked out normally on Windows.
- Use `git show` / `git ls-tree` against object data if needed.

## Input / Frontend Controls

- Arrow keys + `Enter`/`Space`: wheel buttons
- Mouse wheel or `Q`/`E`: wheel rotation
- `F2`: toggle input recording
- `F3`: save replay
- `F4`: load replay
- `F5`: save state
- `F9`: load state

CLI state commands:
- `savestate [path]`
- `loadstate [path]`

## Where To Continue

- Start at `docs/START_HERE.md`.
- Execute in order from `docs/CLICKWHEEL_GAME_ROADMAP.md`.
- Keep legal and asset handling aligned with `docs/TARGET_FIRMWARE_POLICY.md`.
