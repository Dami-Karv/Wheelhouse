# Reference Index

## Rockbox (downloaded)

- Click wheel logic:
  - `references/rockbox/firmware/target/arm/ipod/button-clickwheel.c`
- PP502x system init:
  - `references/rockbox/firmware/target/arm/pp/system-pp502x.c`
- Target/system definitions:
  - `references/rockbox/firmware/target/arm/pp/system-target.h`

## ipodloader2 (downloaded)

- IRQ controller behavior and registers:
  - `references/ipodloader2/interrupts.c`
- IRQ dispatch/entry assembly:
  - `references/ipodloader2/interrupt-entry.s`
- Hardware helper routines:
  - `references/ipodloader2/ipodhw.c`
- Keypad/storage clues:
  - `references/ipodloader2/keypad.c`
  - `references/ipodloader2/ata2.c`

## Preservation Project (downloaded as git objects)

This repo has Windows-invalid filenames. Use git object commands:

```powershell
git -C .\references\ipodclickwheelgamespreservationproject ls-tree -r --name-only HEAD
git -C .\references\ipodclickwheelgamespreservationproject show HEAD:README.md
```

## External URLs

- Rockbox repo: https://github.com/rockbox/rockbox
- iPodloader2 repo: https://github.com/crozone/ipodloader2
- Games preservation repo: https://github.com/Olsro/ipodclickwheelgamespreservationproject
