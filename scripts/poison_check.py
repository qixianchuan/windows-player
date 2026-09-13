import struct, sys
exes = sys.argv[1:]
for ex in exes:
    try:
        data = open(ex, 'rb').read()
    except Exception as e:
        print(ex, "read error", e); continue
    pat_le = struct.pack('<I', 0xADABAC08)
    pat_be = struct.pack('>I', 0xADABAC08)
    i = data.find(pat_le)
    j = data.find(pat_be)
    print(f"{ex}: size={len(data)} LE@{hex(i) if i>=0 else 'none'} BE@{hex(j) if j>=0 else 'none'}")
