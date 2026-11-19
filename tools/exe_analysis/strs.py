import re, sys, pe
d = pe.data()
out = []
for name, va, vsize, raw, rsize in pe.sections():
    if name not in ('.xtext', '.rdata', '.data', '.sdata'):
        continue
    buf = bytes(d[raw:raw + rsize])
    for m in re.finditer(rb'[\x20-\x7e\n\t]{6,}', buf):
        out.append((va + m.start(), m.group().decode('latin1')))
import pickle
pickle.dump(out, open('strings.pkl', 'wb'))
print(len(out))
