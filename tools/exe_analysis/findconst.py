"""Find a 32-bit constant in .text (as an immediate) and in data sections; print function + a short disassembly."""
import pe, sys

val = int(sys.argv[1], 16)
ctx = int(sys.argv[2]) if len(sys.argv) > 2 else 0
pat = val.to_bytes(4, "little")
d = pe.data()
for name, va, vsize, raw, rsize in pe.sections():
    if name in (".text1", ".link", ".rsrc", ".reloc"):
        continue
    buf = bytes(d[raw:raw + min(vsize, rsize) if vsize else rsize])
    i = buf.find(pat)
    while i >= 0:
        rva = va + i
        if name == ".text":
            f = pe.func_of(rva)
            print("%s %08x func %s" % (name, rva, ("%08x-%08x" % f) if f else "?"))
            if ctx:
                print(pe.dis(rva - ctx, rva + 12))
        else:
            print("%s %08x  around: %s" % (name, rva, buf[max(0, i - 16):i + 20].hex(" ", 4)))
        i = buf.find(pat, i + 1)
