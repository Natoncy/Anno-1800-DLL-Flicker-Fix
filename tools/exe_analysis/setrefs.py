import pe, re, sys
g = int(sys.argv[1], 16)
pat = re.compile(sys.argv[2])
xr = pe.xrefs([g])[g]
print(len(xr), 'refs')
seen = set()
for x in xr:
    txt = pe.dis(x - 3, x + 60)
    lines = txt.splitlines()
    for i, l in enumerate(lines):
        if pat.search(l):
            f = pe.func_of(x)
            key = (f, l.strip())
            if key in seen: continue
            seen.add(key)
            print('func %s  %s' % (('%08x-%08x' % f) if f else '?', l.strip()))
