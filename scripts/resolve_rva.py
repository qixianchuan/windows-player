import re, sys
path = sys.argv[1] if len(sys.argv) > 1 else 'build/Release/player-app.map'
lines = open(path, 'r', encoding='utf-8', errors='replace').read().splitlines()

syms = []
for l in lines:
    m = re.match(r'\s*0001:([0-9a-f]+)\s+(\S+)\s+(00000001[0-9a-f]+)\s+', l)
    if m:
        off = int(m.group(1), 16)
        name = m.group(2)
        va = int(m.group(3), 16)
        obj = l.strip().rsplit(' ', 1)[-1]
        syms.append((off, va, name, obj))
syms.sort()
print("section-0001 symbols:", len(syms))

# rva = text_rva + off ; VA 列是链接地址(基 0x140000000)，off 是节内偏移
LINK_BASE = 0x140000000
text_rva = (syms[0][1] - LINK_BASE) - syms[0][0]
print("text rva = 0x%x" % text_rva)

def resolve(rva):
    off_target = rva - text_rva
    prev = None; nxt = None
    for off, va, n, o in syms:
        if off <= off_target:
            prev = (off, va, n, o)
        else:
            nxt = (off, va, n, o); break
    if not prev:
        return None
    off, va, n, o = prev
    span = (nxt[0] - off) if nxt else -1
    return (n, o, off_target - off, span)

for rva, label in [(0x3624, 'CRASH #07'), (0x4A2E, '#00'), (0x11ADC, '#10'),
                   (0xF3FC, '#11'), (0x5A30, '#12')]:
    r = resolve(rva)
    if r:
        n, o, d, span = r
        print("%s rva=0x%x -> %s\n     [%s] +0x%x (span 0x%x)" % (label, rva, n, o, d, span))
    else:
        print("%s rva=0x%x -> NOT FOUND" % (label, rva))
