#!/usr/bin/env python3
"""Create a non-destructive iPodLoader2 + Rockbox disk image.

The existing Rockbox image keeps its FAT filesystem in the second MBR entry.
Loader2 indexes filesystems by their MBR slot, so that entry is ``(hd0,1)``.
"""

from __future__ import annotations

import pathlib
import shutil

from pyfatfs.PyFatFS import PyFatFS


SECTOR_SIZE = 512
P2_START_LBA = 49215

LOADER_CFG = """# Generated for ipodemu's iPod Video Loader2 profile
timeout=1
default=1
disable_boot_tune=1

Rockbox @ (hd0,1)/.rockbox/rockbox.ipod
Disk Mode @ diskmode
Sleep @ standby
"""


def main() -> int:
    root = pathlib.Path(__file__).resolve().parents[1]
    assets = root / "emulator" / "build" / "assets"
    source_disk = assets / "storage" / "disk_rockbox.img"
    source_fat = assets / "rockbox" / "fat_p2.img"
    output_disk = assets / "storage" / "disk_loader2_rockbox.img"
    work_fat = assets / "rockbox" / "fat_loader2.img"

    if not source_disk.is_file() or not source_fat.is_file():
        raise SystemExit("Rockbox source disk assets are missing; build them first.")

    shutil.copyfile(source_disk, output_disk)
    shutil.copyfile(source_fat, work_fat)
    fs = PyFatFS(str(work_fat))
    with fs.openbin("/loader.cfg", "w") as out:
        out.write(LOADER_CFG.encode("ascii"))
    fs.close()

    with output_disk.open("r+b") as disk, work_fat.open("rb") as fat:
        disk.seek(P2_START_LBA * SECTOR_SIZE)
        shutil.copyfileobj(fat, disk, length=1024 * 1024)

    print(output_disk)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
