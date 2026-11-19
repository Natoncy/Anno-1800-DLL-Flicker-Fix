"""Find 'mov dword ptr [reg+disp32], imm32' (C7 8x disp32 imm32, optional REX) and plain stores to a given displacement."""
import pe, sys, re
import numpy as np

disps = [int(x, 16) for x in sys.argv[1:]]
d = pe.data()
name, va, vsize, raw, rsize = [s for s in pe.sections() if s[0] == ".text"][0]
buf = bytes(d[raw:raw + min(vsize, rsize)])
for disp in disps:
    pat = disp.to_bytes(4, "little")
    i = buf.find(pat)
    hits = []
    while i >= 0:
        # modrm byte precedes disp32: mod=10
        if i >= 2:
            modrm = buf[i - 1]
            if (modrm & 0xC0) == 0x80 and (modrm & 7) != 4:
                op = buf[i - 2]
                if op == 0xC7 and (modrm & 0x38) == 0:
                    imm = int.from_bytes(buf[i + 4:i + 8], "little")
                    hits.append((va + i - 2, "mov dword [r%d+%xh], %d (0x%x)" % (modrm & 7, disp, imm, imm)))
                elif op == 0x89:
                    hits.append((va + i - 2, "mov [r%d+%xh], r32" % (modrm & 7, disp)))
                elif op == 0x11 and buf[i - 3] == 0x0F:
                    hits.append((va + i - 3, "movss/movups [r%d+%xh], xmm" % (modrm & 7, disp)))
        i = buf.find(pat, i + 1)
    print("disp %xh: %d store candidates" % (disp, len(hits)))
    for rva, s in hits:
        f = pe.func_of(rva)
        print("  %08x %s  func %s" % (rva, s, ("%08x" % f[0]) if f else "?"))
