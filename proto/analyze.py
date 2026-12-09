import re, sys
rows=[]
for path in sys.argv[1:]:
    for line in open(path):
        m=re.search(r'P=(\d+) N=(\d+) M=(\d+) m=(\d+) b=([0-9.e+-]+) k=(\d+) cl=(\d+) err=([0-9.e+-]+)', line)
        if m:
            p,n,M,mm,b,k,cl,e=m.groups()
            rows.append(dict(P=int(p),N=int(n),M=int(M),m=int(mm),b=float(b),k=int(k),cl=int(cl),e=float(e),line=line.strip()))
for r in sorted(rows,key=lambda r:r['e'])[:40]:
    print(f"err={r['e']:.3e} m={r['m']:2d} beta={r['b']:6.2f} ratio={r['b']/r['m']:4.2f} N={r['N']:4d} M={r['M']:4d} cl={r['cl']} k={r['k']}")
print('\nbest by m/cl for N=128')
for cl in (0,1):
  print('cl',cl)
  for mm in sorted(set(r['m'] for r in rows if r['N']==128)):
    rr=min((r for r in rows if r['N']==128 and r['cl']==cl and r['m']==mm), key=lambda r:r['e'])
    print(f"m={mm:2d} best={rr['e']:.3e} beta={rr['b']:6.2f} ratio={rr['b']/mm:4.2f}")
