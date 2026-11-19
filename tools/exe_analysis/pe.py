"""Read-only helpers for looking at Anno1800.exe: sections, strings, RIP-relative xrefs, dumpbin disassembly."""
import struct, sys, os, subprocess, re, pickle
import numpy as np

EXE = r"F:\SteamLibrary\steamapps\common\Anno 1800\Bin\Win64\Anno1800.exe"
BASE = 0x140000000
HERE = os.path.dirname(os.path.abspath(__file__))
DUMPBIN = r"C:\Program Files\Microsoft Visual Studio\18\Community\VC\Tools\MSVC\14.52.37025\bin\Hostx64\x64\dumpbin.exe"

_data = None
_secs = None


def data():
    global _data
    if _data is None:
        _data = np.memmap(EXE, dtype=np.uint8, mode="r")
    return _data


def sections():
    global _secs
    if _secs is None:
        d = data()
        e = int.from_bytes(bytes(d[0x3C:0x40]), "little")
        nsec = int.from_bytes(bytes(d[e + 6:e + 8]), "little")
        optsz = int.from_bytes(bytes(d[e + 20:e + 22]), "little")
        o = e + 24 + optsz
        _secs = []
        for i in range(nsec):
            h = bytes(d[o + i * 40:o + i * 40 + 40])
            name = h[:8].rstrip(b"\0").decode("latin1")
            vsize, va, rsize, raw = struct.unpack_from("<IIII", h, 8)
            _secs.append((name, va, vsize, raw, rsize))
    return _secs


def off2rva(off):
    for name, va, vsize, raw, rsize in sections():
        if raw <= off < raw + rsize:
            return off - raw + va
    return None


def rva2off(rva):
    for name, va, vsize, raw, rsize in sections():
        if va <= rva < va + min(vsize, rsize):
            return rva - va + raw
    return None


def read(rva, n):
    o = rva2off(rva)
    return bytes(data()[o:o + n])


def find_bytes(pat, secname=None):
    """All file offsets of a byte pattern (optionally only inside one section)."""
    d = data()
    out = []
    for name, va, vsize, raw, rsize in sections():
        if secname and name != secname:
            continue
        if name == ".text1":
            continue
        buf = bytes(d[raw:raw + rsize])
        i = buf.find(pat)
        while i >= 0:
            out.append(raw + i)
            i = buf.find(pat, i + 1)
    return out


def xrefs(target_rvas):
    """RIP-relative (disp32) references from .text to any of the target RVAs. Returns {target: [rva of disp]}."""
    d = data()
    name, va, vsize, raw, rsize = [s for s in sections() if s[0] == ".text"][0]
    n = min(vsize, rsize)
    res = {t: [] for t in target_rvas}
    CH = 16 * 1024 * 1024
    for start in range(0, n - 4, CH):
        end = min(n - 4, start + CH)
        b = np.asarray(d[raw + start:raw + end + 4]).astype(np.int64)
        disp = b[:-4] | (b[1:-3] << 8) | (b[2:-2] << 16) | (b[3:-1] << 24)
        disp = np.where(disp >= 2 ** 31, disp - 2 ** 32, disp)
        pos = np.arange(start, end, dtype=np.int64) + va
        tgt = pos + 4 + disp
        for t in target_rvas:
            hits = np.nonzero(tgt == t)[0]
            res[t].extend(int(pos[h]) for h in hits)
    return res


def dis(start_rva, end_rva, nobytes=True):
    args = [DUMPBIN, "-NOLOGO", "-DISASM" + (":NOBYTES" if nobytes else ""),
            "-RANGE:0x%x,0x%x" % (BASE + start_rva, BASE + end_rva), EXE]
    out = subprocess.run(args, capture_output=True, text=True).stdout
    lines = [l for l in out.splitlines() if re.match(r"\s+[0-9A-F]{16}:", l) or re.match(r"\s{10,}", l)]
    return "\n".join(l.replace("  0000000140", "  140") for l in lines)


_pdata = None


def pdata():
    """Sorted array of (begin, end) function RVAs from .pdata."""
    global _pdata
    if _pdata is None:
        cache = os.path.join(HERE, "pdata.npy")
        if os.path.exists(cache):
            _pdata = np.load(cache)
        else:
            d = data()
            e = int.from_bytes(bytes(d[0x3C:0x40]), "little")
            # PE32+ optional header: data directories start at +112; entry 3 = exception directory
            dd = e + 24 + 112 + 3 * 8
            prva, psize = struct.unpack("<II", bytes(d[dd:dd + 8]))
            raw = rva2off(prva)
            a = np.frombuffer(bytes(d[raw:raw + (psize // 12) * 12]), dtype=np.uint32).reshape(-1, 3)
            a = a[a[:, 0] != 0][:, :2]
            a = a[np.argsort(a[:, 0])]
            np.save(cache, a)
            _pdata = a
    return _pdata


def func_of(rva):
    a = pdata()
    i = int(np.searchsorted(a[:, 0], rva, side="right")) - 1
    if i >= 0 and a[i, 0] <= rva < a[i, 1]:
        return int(a[i, 0]), int(a[i, 1])
    return None


def cstr(rva, maxlen=300):
    b = read(rva, maxlen)
    return b.split(b"\0")[0].decode("latin1")


if __name__ == "__main__":
    cmd = sys.argv[1]
    if cmd == "secs":
        for s in sections():
            print("%-8s rva %08x vsize %08x raw %08x rsize %08x" % s)
    elif cmd == "str":  # find string(s), print rva + xrefs
        targets = {}
        for pat in sys.argv[2:]:
            for off in find_bytes(pat.encode("latin1")):
                d = data()
                s = off
                while s > 0 and 32 <= d[s - 1] < 127:
                    s -= 1
                rva = off2rva(s)
                targets[rva] = cstr(rva)
        xr = xrefs(list(targets))
        for rva, s in sorted(targets.items()):
            print("%08x %r" % (rva, s[:160]))
            for x in xr[rva]:
                f = func_of(x)
                print("    ref at %08x  func %s" % (x, ("%08x-%08x" % f) if f else "?"))
    elif cmd == "dis":
        a = int(sys.argv[2], 16)
        b = int(sys.argv[3], 16)
        print(dis(a, b, nobytes=("-b" not in sys.argv)))
    elif cmd == "fn":
        a = int(sys.argv[2], 16)
        f = func_of(a)
        print("function %08x-%08x" % f)
        print(dis(f[0], f[1], nobytes=("-b" not in sys.argv)))
    elif cmd == "xref":
        ts = [int(x, 16) for x in sys.argv[2:]]
        xr = xrefs(ts)
        for t in ts:
            for x in xr[t]:
                f = func_of(x)
                print("%08x <- %08x  func %s" % (t, x, ("%08x-%08x" % f) if f else "?"))
    elif cmd == "callers":  # direct call/jmp rel32 to a function start
        ts = [int(x, 16) for x in sys.argv[2:]]
        xr = xrefs(ts)
        for t in ts:
            for x in xr[t]:
                op = read(x - 1, 1)[0]
                if op in (0xE8, 0xE9):
                    f = func_of(x)
                    print("%08x <- %s at %08x  func %s" % (t, "call" if op == 0xE8 else "jmp", x - 1, ("%08x-%08x" % f) if f else "?"))
