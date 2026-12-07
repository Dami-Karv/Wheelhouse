import struct, pathlib, zipfile

probe_dir = pathlib.Path('test-assets/_firmware_probe')

for ipsw_path in sorted(probe_dir.glob('iPod_*.ipsw')):
    print(f'=== {ipsw_path.name} ===')
    
    with zipfile.ZipFile(ipsw_path, 'r') as zf:
        firmware_member = None
        for name in zf.namelist():
            if 'Firmware-' in name or 'firmware' in name.lower():
                firmware_member = name
                break
        if not firmware_member:
            continue
        raw = zf.read(firmware_member)
    
    for index in range(20):
        offset = 0x4200 + index * 40
        if offset + 40 > len(raw):
            break
        image_type, image_id, _pad, dev_offset, length, load_address, entry_offset, checksum, version, load_address_2 = struct.unpack_from('<4sI4s7I', raw, offset)
        if image_id == 0:
            break
        type_str = image_type.decode('ascii', errors='replace')
        id_str = image_id.to_bytes(4, 'little').decode('ascii', errors='replace')
        
        if type_str == '!ATA' and id_str == 'soso':
            end = dev_offset + length
            payload = raw[dev_offset + 512:end]
            
            # Search for ALL PP50xx strings in the binary
            found_strings = []
            search_patterns = [
                b'PP5020AF', b'PP5020', b'PP5021', b'PP5022A', b'PP5022',
                b'PP07', b'PP06', b'PP05', b'PortalPlayer',
                b'PP5002', b'PP502x'
            ]
            
            for pattern in search_patterns:
                idx = 0
                while True:
                    idx = payload.find(pattern, idx)
                    if idx < 0:
                        break
                    ctx_start = max(0, idx - 16)
                    ctx_end = min(len(payload), idx + 64)
                    ctx = payload[ctx_start:ctx_end]
                    for scan_start in range(idx - ctx_start, 0, -1):
                        if ctx[scan_start - 1] == 0:
                            break
                    null_pos = ctx.find(b'\x00', idx - ctx_start)
                    if null_pos > 0:
                        ident = ctx[scan_start:null_pos].decode('ascii', errors='replace')
                    else:
                        ident = ctx[scan_start:].decode('ascii', errors='replace')
                    found_strings.append((pattern.decode(), idx, ident))
                    idx += len(pattern)
            
            print(f'  OSOS: {len(payload)} bytes, load=0x{load_address:08X}')
            if found_strings:
                for pattern, offset, ident in found_strings:
                    tab = '\t' if len(pattern) < 8 else ''
                    print(f'    {pattern}{tab} @ 0x{offset:06X}: "{ident}"')
            else:
                print(f'  No PP50xx strings found')
            break
    else:
        print(f'  No OSOS entry found!')
    print()
