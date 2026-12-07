import pathlib, struct

d = pathlib.Path('emulator/test-assets/storage/disk.img')
if d.exists():
    data = d.read_bytes()
    print(f"disk.img: {len(data)} bytes")
    print(f"First 16: {data[:16].hex(' ').upper()}")
    sig = (data[510], data[511])
    print(f"MBR signature at 0x1FE: 0x{sig[0]:02X} 0x{sig[1]:02X}")
    is_mbr = sig[0] == 0x55 and sig[1] == 0xAA
    print(f"Valid MBR: {is_mbr}")
    
    for i in range(4):
        off = 446 + i * 16
        part_type = data[off + 4]
        if part_type != 0:
            lba_start = struct.unpack_from("<I", data, off + 8)[0]
            sectors = struct.unpack_from("<I", data, off + 12)[0]
            print(f"  Partition {i}: type=0x{part_type:02X} LBA={lba_start} sectors={sectors} size_mb={sectors*512//1024//1024}")
else:
    print("disk.img NOT FOUND")
