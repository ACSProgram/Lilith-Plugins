"""列出目标进程中所有含关键字的 RTTI 类名（.?AV...@@）。"""
import ctypes, sys
from ctypes import wintypes

k32 = ctypes.WinDLL('kernel32', use_last_error=True)
k32.OpenProcess.argtypes = [wintypes.DWORD, wintypes.BOOL, wintypes.DWORD]
k32.OpenProcess.restype = wintypes.HANDLE
k32.VirtualQueryEx.argtypes = [wintypes.HANDLE, wintypes.LPCVOID, ctypes.c_void_p, ctypes.c_size_t]
k32.VirtualQueryEx.restype = ctypes.c_size_t
k32.ReadProcessMemory.argtypes = [wintypes.HANDLE, wintypes.LPCVOID, wintypes.LPVOID,
                                  ctypes.c_size_t, ctypes.POINTER(ctypes.c_size_t)]
k32.ReadProcessMemory.restype = wintypes.BOOL


class MBI(ctypes.Structure):
    _fields_ = [('BaseAddress', ctypes.c_void_p), ('AllocationBase', ctypes.c_void_p),
                ('AllocationProtect', wintypes.DWORD), ('__a1', wintypes.DWORD),
                ('RegionSize', ctypes.c_size_t), ('State', wintypes.DWORD),
                ('Protect', wintypes.DWORD), ('Type', wintypes.DWORD), ('__a2', wintypes.DWORD)]


def regions(h):
    addr = 0x10000
    mbi = MBI()
    while addr < 0x7FFFFFFF0000:
        if not k32.VirtualQueryEx(h, ctypes.c_void_p(addr), ctypes.byref(mbi), ctypes.sizeof(mbi)):
            break
        base = mbi.BaseAddress or 0
        size = mbi.RegionSize
        addr = base + size
        if size == 0:
            addr += 0x1000
            continue
        if mbi.State != 0x1000 or mbi.Protect & 0x101:
            continue
        yield base, size


pid = int(sys.argv[1])
kw = sys.argv[2] if len(sys.argv) > 2 else 'Color'
h = k32.OpenProcess(0x0438, False, pid)
nw = ctypes.c_size_t(0)
seen = set()
for base, size in regions(h):
    buf = ctypes.create_string_buffer(size)
    if not k32.ReadProcessMemory(h, ctypes.c_void_p(base), buf, size, ctypes.byref(nw)):
        continue
    data = buf.raw[:nw.value]
    i = 0
    while True:
        i = data.find(b'.?AV', i)
        if i < 0:
            break
        j = data.find(b'@@', i)
        if 0 < j < i + 80:
            name = data[i:j + 2].decode('latin1')
            if kw.lower() in name.lower():
                seen.add((name, base + i))
        i += 4
for name, va in sorted(seen):
    print(f'{va:016x}  {name}')
print('total', len(seen))
