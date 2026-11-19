import pe, re, sys
g = int(sys.argv[1], 16)
pat = re.compile(sys.argv[2])
xr = pe.xrefs([g])[g]
funcs = sorted({pe.func_of(x) for x in xr if pe.func_of(x)})
print(len(xr), 'refs in', len(funcs), 'functions')
for f in funcs:
    if f[1] - f[0] > 0x6000:
        print('skip big %08x-%08x' % f); continue
    txt = pe.dis(f[0], f[1])
    for l in txt.splitlines():
        if pat.search(l):
            print('func %08x-%08x  %s' % (f[0], f[1], l.strip()))
