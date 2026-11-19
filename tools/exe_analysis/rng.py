import pickle, re, sys
out = pickle.load(open('strings.pkl', 'rb'))
lo, hi = int(sys.argv[1], 16), int(sys.argv[2], 16)
pat = re.compile(sys.argv[3], re.I) if len(sys.argv) > 3 else re.compile('.')
for rva, s in out:
    if lo <= rva < hi and pat.search(s):
        print('%08x %s' % (rva, s.replace('\n', '\\n')[:220]))
