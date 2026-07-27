# Wheelhouse

> A private, in-progress emulator for the iPod Video 5G/5.5G Click Wheel.

Wheelhouse emulates the PortalPlayer PP5022 platform with the eventual goal of
booting Apple's original iPod menu and supporting preserved Click Wheel games.
It is intentionally a low-level emulator rather than a recreated iPod UI.

## Project status

This repository is private for now and is not ready for public distribution.
The real Apple OSOS payload executes through early initialization, but the
authentic menu does **not** yet boot. Current work is focused on the boot-ROM
handoff contract, scheduler bootstrap, memory remapping, storage, interrupts,
and LCD command behavior.

## Assets and legal boundary

Apple firmware, ROM dumps, updater packages, disks, and preserved game files
are not included and must remain local. They are ignored by Git. Use only
assets you are authorized to possess; this project does not provide a way to
obtain them.

Policy source: `docs/TARGET_FIRMWARE_POLICY.md`  
Execution plan: `docs/CLICKWHEEL_GAME_ROADMAP.md`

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
