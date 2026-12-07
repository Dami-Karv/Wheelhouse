#!/usr/bin/env python3
"""Create a minimal blank MBR disk image for iPod 5G ATA testing.

Produces a 1 GB raw image with:
  - MBR: single FAT32 LBA partition (type 0x0C) covering the whole disk
  - FAT32 BPB in the first sector of the partition (minimal valid structure)
  - Zero-filled remainder

This will NOT satisfy the Apple menu (no iTunesDB), but allows ATA
IDENTIFY / READ SECTORS to return valid data so the firmware can
progress past disk-detection into "no valid database" territory.
"""

import pathlib, struct, argparse

SECTOR = 512
DISK_MB = 1024
DISK_SECTORS = DISK_MB * 2048  # 1 GB = 1024 * 2048 sectors

def build_mbr(part_start_lba: int, part_sectors: int) -> bytes:
    mbr = bytearray(SECTOR)
    mbr[510] = 0x55
    mbr[511] = 0xAA
    
    # Partition entry at offset 446
    off = 446
    mbr[off + 0] = 0x00          # not bootable
    # CHS start (unused, set to typical values)
    mbr[off + 1] = 0x01          # head
    mbr[off + 2] = 0x01          # sector (bits 0-5)
    mbr[off + 3] = 0x00          # cylinder low
    mbr[off + 4] = 0x0C          # FAT32 LBA
    # CHS end
    mbr[off + 5] = 0xFE          # head
    mbr[off + 6] = 0xFF          # sector + cylinder high bits
    mbr[off + 7] = 0xFF          # cylinder low
    
    struct.pack_into("<I", mbr, off + 8, part_start_lba)
    struct.pack_into("<I", mbr, off + 12, part_sectors)
    
    return bytes(mbr)

def build_fat32_bpb(total_sectors: int) -> bytes:
    """Build a minimal FAT32 BIOS Parameter Block."""
    bpb = bytearray(SECTOR)
    
    # Jump instruction + OEM name
    bpb[0:3] = b'\xEB\x58\x90'
    bpb[3:11] = b'MSDOS5.0'
    
    # BPB
    struct.pack_into("<H", bpb, 11, SECTOR)   # bytes per sector
    bpb[13] = 8                                # sectors per cluster (4KB)
    struct.pack_into("<H", bpb, 14, 32)        # reserved sectors
    bpb[16] = 2                                # number of FATs
    struct.pack_into("<H", bpb, 17, 0)         # root entries (0 for FAT32)
    struct.pack_into("<H", bpb, 19, 0)         # small sectors (0 for FAT32)
    bpb[21] = 0xF8                             # media descriptor
    struct.pack_into("<H", bpb, 22, 0)         # sectors per FAT (0 for FAT32)
    struct.pack_into("<H", bpb, 24, 63)        # sectors per track
    struct.pack_into("<H", bpb, 26, 16)        # number of heads
    struct.pack_into("<I", bpb, 28, 0)         # hidden sectors
    struct.pack_into("<I", bpb, 32, total_sectors)
    
    # FAT32 extended BPB
    sectors_per_fat = (total_sectors - 32) // (2 + 8 * 256)  # rough estimate
    struct.pack_into("<I", bpb, 36, max(1, sectors_per_fat))
    struct.pack_into("<H", bpb, 40, 0)        # flags
    struct.pack_into("<H", bpb, 42, 0)        # version
    struct.pack_into("<I", bpb, 44, 2)        # root cluster
    struct.pack_into("<H", bpb, 48, 1)        # FS info sector
    struct.pack_into("<H", bpb, 50, 6)        # backup boot sector
    bpb[52:64] = b'\x00' * 12                  # reserved
    
    bpb[64] = 0x80                            # physical drive
    bpb[65] = 0x00                            # reserved
    bpb[66] = 0x29                            # extended boot sig
    struct.pack_into("<I", bpb, 67, 0xDEADBEEF) # volume serial
    bpb[71:82] = b'IPODEMU  '                 # volume label
    bpb[82:90] = b'FAT32   '                  # filesystem type
    
    bpb[510] = 0x55
    bpb[511] = 0xAA
    
    return bytes(bpb)

def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("-o", "--output", default="test-assets/disk.img")
    args = parser.parse_args()
    
    out = pathlib.Path(args.output)
    out.parent.mkdir(parents=True, exist_ok=True)
    
    part_start = 63  # traditional LBA start
    part_sectors = DISK_SECTORS - part_start
    
    mbr = build_mbr(part_start, part_sectors)
    fat32_bpb = build_fat32_bpb(part_sectors)
    
    with out.open("wb") as f:
        # LBA 0: MBR
        f.write(mbr)
        # LBA 1-62: zero fill
        f.write(b'\x00' * SECTOR * (part_start - 1))
        # LBA 63: FAT32 boot sector
        f.write(fat32_bpb)
        # Remaining: zero fill up to 1 GB
        remaining = (DISK_SECTORS - part_start - 1) * SECTOR
        # Write in chunks to avoid huge memory allocation
        chunk = 1024 * 1024
        written = 0
        while written < remaining:
            size = min(chunk, remaining - written)
            f.write(b'\x00' * size)
            written += size
    
    print(f"Created: {out} ({out.stat().st_size} bytes, {out.stat().st_size // 1024 // 1024} MB)")
    print(f"  Partition: type=0x0C (FAT32 LBA), LBA={part_start}, {part_sectors} sectors")
    print("  Note: blank FAT32 - no iPod_Control database. Menu will show 'no music'.")

if __name__ == "__main__":
    main()
