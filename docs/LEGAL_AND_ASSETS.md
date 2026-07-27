# Legal and Asset Requirements

Not included in this starter folder:

- Apple firmware images
- iPod game binaries / DRM artifacts
- Any copyrighted assets from commercial games

You should only use assets that you legally own and are allowed to use.

## Suggested user-provided folder layout

```text
assets/
  firmware/
    firmware.bin
  rom/
    rom.bin
  storage/
    disk.img
  games/
    *.ipg
```

Current core behavior:

- `firmware.bin` is required to boot the emulator core.
- `rom.bin` is optional.
- `disk.img` is optional but supported by the IDE model.
- Proprietary game container/runtime (`.ipg`) loading is not yet implemented.
