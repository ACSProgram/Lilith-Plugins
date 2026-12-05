"""通用三值搜索：支持 f4/f8/i4 三种编码，允许元素间最多 20 个 grid 的 padding。"""
import sys
import numpy as np
sys.path.insert(0, r'F:\Programs\.Tests\ClipStudioPaint\probes')
from cspmem import Proc, pid_of

dtype = sys.argv[1]
vals = [float(x) for x in sys.argv[2:5]]
tol = float(sys.argv[5])
gap = int(sys.argv[6]) if len(sys.argv) > 6 else 20
npdt = {'f4': '<f4', 'f8': '<f8', 'i4': '<i4', 'i2': '<i2'}[dtype]
isz = np.dtype(npdt).itemsize

pid = pid_of()[0]
p = Proc(pid)
anchor = None
print('pid', pid, dtype, vals, 'tol', tol)

hits = 0
for b, sz, prot in p.regions():
    if sz > 0x20000000:
        continue
    data = p.read(b, sz)
    if not data or len(data) < isz * 4:
        continue
    a = np.frombuffer(data[:len(data) // isz * isz], dtype=npdt).astype('f8')
    pos = [np.where(np.abs(a - v) <= tol)[0] for v in vals]
    anchor = min(range(3), key=lambda i: len(pos[i]))
    if len(pos[anchor]) == 0 or len(pos[anchor]) > 200000:
        continue
    for i in pos[anchor]:
        ok = True
        for o in (0, 1, 2):
            if o == anchor:
                continue
            cand = pos[o]
            before = o < anchor
            lo = np.searchsorted(cand, i - gap)
            hi = np.searchsorted(cand, i + gap + 1)
            sel = [c for c in cand[lo:hi] if (c < i) == before]
            if not sel:
                ok = False
                break
        if ok:
            hits += 1
            if hits <= 25:
                print(f'  {b + i * isz:016x} ' +
                      ' '.join(f'{a[j]:.4g}' for j in range(max(0, i - 4), min(len(a), i + 6))))
print('hits', hits)
