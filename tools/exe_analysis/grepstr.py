import pickle, re, sys
out = pickle.load(open('strings.pkl', 'rb'))
pat = re.compile(sys.argv[1], re.I)
neg = re.compile(sys.argv[2], re.I) if len(sys.argv) > 2 else None
for rva, s in out:
    if pat.search(s) and not (neg and neg.search(s)):
        print('%08x %s' % (rva, s.replace('\n', '\n')[:230]))
