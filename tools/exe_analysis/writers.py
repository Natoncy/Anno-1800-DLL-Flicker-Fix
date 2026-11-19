import pe, sys
g = int(sys.argv[1], 16)
for x in pe.xrefs([g])[g]:
    b = pe.read(x - 3, 3)
    # mov [rip+disp], r64 : 48/4C 89 /r (modrm & 0xC7 == 0x05)
    if b[1] == 0x89 and (b[2] & 0xC7) == 0x05:
        f = pe.func_of(x)
        print('write at %08x func %s' % (x - 3, ('%08x-%08x' % f) if f else '?'))
