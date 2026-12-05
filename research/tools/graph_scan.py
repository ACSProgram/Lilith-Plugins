"""从若干根对象做指针 BFS，在可达内存里搜索目标浮点值。"""
import sys, struct
from collections import deque
sys.path.insert(0, r'F:\Programs\.Tests\ClipStudioPaint\probes')
from cspmem import Proc, pid_of

p = Proc(pid_of()[0])
val = float(sys.argv[1])
tol = float(sys.argv[2]) if len(sys.argv) > 2 else 0.004
depth = int(sys.argv[3]) if len(sys.argv) > 3 else 3

roots = []
for cls in ['PWColorSelectionModel@Planeswalker', 'PWCurrentColorManager@Planeswalker',
            'PWSmartColorBoxCtrl@Planeswalker', 'PWColorSelectionController@Planeswalker',
            'PWColorHistoryManager@Planeswalker']:
    vt = p.vtables(cls)
    if vt:
        roots += p.instances(vt[0], 4)
print('roots', [hex(r) for r in roots])

seen = set(roots)
q = deque((r, 0) for r in roots)
objs = []
while q:
    a, d = q.popleft()
    objs.append(a)
    if d >= depth:
        continue
    for off in range(0, 0x100, 8):
        v = p.read_q(a + off)
        if not v or v < 0x10000 or v >= 0x7FFFFFFF0000 or v in seen:
            continue
        seen.add(v)
        q.append((v, d + 1))
print('reachable objects', len(objs))

hits = []
for a in objs:
    data = p.read(a, 0x100)
    if not data:
        continue
    f = struct.unpack('<%df' % (len(data) // 4), data[:len(data) // 4 * 4])
    for i, x in enumerate(f):
        if abs(x - val) <= tol:
            hits.append((a, i * 4, x))
print('hits', len(hits))
for a, off, x in hits[:40]:
    nb = p.read_f(a + max(0, off - 8), 6)
    print(f'{a:016x} +{off:03x} v={x:.6f}  nb={nb}')
