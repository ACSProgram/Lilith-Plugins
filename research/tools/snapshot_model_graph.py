"""Snapshot or compare the live CSP color-model object graph."""
import pickle
import sys
from collections import deque

from cspmem import Proc, pid_of


def reachable(process):
    roots = []
    for class_name in (
        'PWColorSelectionModel@Planeswalker',
        'PWCurrentColorManager@Planeswalker',
        'PWColorSelectionController@Planeswalker',
    ):
        for vtable in process.vtables(class_name)[:1]:
            roots.extend(process.instances(vtable, 4))

    seen = set(roots)
    pending = deque((address, 0) for address in roots)
    objects = {}
    while pending:
        address, depth = pending.popleft()
        data = process.read(address, 0x180)
        if data:
            objects[address] = data
        if depth >= 4 or not data:
            continue
        for offset in range(0, 0x180, 8):
            pointer = process.read_q(address + offset)
            if pointer and 0x10000 < pointer < 0x7FFFFFFFF000 and pointer not in seen:
                seen.add(pointer)
                pending.append((pointer, depth + 1))
    return roots, objects


mode, path = sys.argv[1:3]
process = Proc(pid_of()[0])
roots, current = reachable(process)
if mode == 'save':
    with open(path, 'wb') as output:
        pickle.dump((process.pid, process.base, roots, current), output)
    print(f'saved pid={process.pid} roots={len(roots)} objects={len(current)} path={path}')
elif mode == 'diff':
    with open(path, 'rb') as source:
        old_pid, old_base, old_roots, previous = pickle.load(source)
    print(f'baseline pid={old_pid} base={old_base:#x} roots={len(old_roots)} objects={len(previous)}')
    print(f'current pid={process.pid} base={process.base:#x} roots={len(roots)} objects={len(current)}')
    changed = 0
    added = set(current) - set(previous)
    removed = set(previous) - set(current)
    print(f'added={len(added)} removed={len(removed)}')
    for address in sorted(set(current) & set(previous)):
        before, after = previous[address], current[address]
        offsets = [index for index, pair in enumerate(zip(before, after)) if pair[0] != pair[1]]
        if offsets:
            changed += 1
            windows = []
            for offset in offsets[:32]:
                start = max(0, offset - 8)
                end = min(len(after), offset + 16)
                windows.append((offset, before[start:end].hex(), after[start:end].hex()))
            print(f'changed {address:#x} bytes={len(offsets)} windows={windows}')
    print(f'changed_objects={changed}')
else:
    raise SystemExit('mode must be save or diff')
