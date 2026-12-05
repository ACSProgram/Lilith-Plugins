"""CSP 进程内存读写与 RTTI 定位的公共工具。"""
import ctypes, struct, subprocess
from ctypes import wintypes

k32 = ctypes.WinDLL('kernel32', use_last_error=True)
k32.OpenProcess.argtypes = [wintypes.DWORD, wintypes.BOOL, wintypes.DWORD]
k32.OpenProcess.restype = wintypes.HANDLE
k32.VirtualQueryEx.argtypes = [wintypes.HANDLE, wintypes.LPCVOID, ctypes.c_void_p, ctypes.c_size_t]
k32.VirtualQueryEx.restype = ctypes.c_size_t
k32.ReadProcessMemory.argtypes = [wintypes.HANDLE, wintypes.LPCVOID, wintypes.LPVOID,
                                  ctypes.c_size_t, ctypes.POINTER(ctypes.c_size_t)]
k32.ReadProcessMemory.restype = wintypes.BOOL
k32.WriteProcessMemory.argtypes = [wintypes.HANDLE, wintypes.LPVOID, wintypes.LPCVOID,
                                   ctypes.c_size_t, ctypes.POINTER(ctypes.c_size_t)]
k32.WriteProcessMemory.restype = wintypes.BOOL

EXE = r'D:\Painting\CELSYS\CLIP STUDIO 1.5\CLIP STUDIO PAINT\CLIPStudioPaint.exe'


class MBI(ctypes.Structure):
    _fields_ = [('BaseAddress', ctypes.c_void_p), ('AllocationBase', ctypes.c_void_p),
                ('AllocationProtect', wintypes.DWORD), ('__a1', wintypes.DWORD),
                ('RegionSize', ctypes.c_size_t), ('State', wintypes.DWORD),
                ('Protect', wintypes.DWORD), ('Type', wintypes.DWORD), ('__a2', wintypes.DWORD)]


def pid_of(name='CLIPStudioPaint.exe'):
    out = subprocess.run(['tasklist', '/FI', f'IMAGENAME eq {name}', '/FO', 'CSV', '/NH'],
                         capture_output=True, text=True).stdout.strip()
    pids = []
    for line in out.splitlines():
        parts = [p.strip('"') for p in line.split('","')]
        if len(parts) >= 2 and parts[0].lower() == name.lower():
            pids.append(int(parts[1]))
    return pids


def load_headers():
    f = open(EXE, 'rb')
    hdr = f.read(8192)
    f.close()
    e = struct.unpack_from('<I', hdr, 0x3c)[0]
    nsec = struct.unpack_from('<H', hdr, e + 6)[0]
    optsz = struct.unpack_from('<H', hdr, e + 20)[0]
    opt = e + 24
    soi = struct.unpack_from('<I', hdr, opt + 56)[0]
    secs = []
    so = opt + optsz
    for i in range(nsec):
        s = so + 40 * i
        nm = hdr[s:s + 8].rstrip(b'\0').decode()
        vs, va, rs, ra = struct.unpack_from('<IIII', hdr, s + 8)
        secs.append((nm, va, vs, ra, rs))
    return secs, soi


class Proc:
    def __init__(self, pid):
        self.pid = pid
        self.h = k32.OpenProcess(0x0438, False, pid)
        if not self.h:
            raise RuntimeError('OpenProcess failed')
        self.secs, self.soi = load_headers()
        self.base = self._find_base()
        self.img = self._read_image()

    def _find_base(self):
        import psutil
        for m in psutil.Process(self.pid).memory_maps(grouped=False):
            if m.path and m.path.lower().endswith('clipstudio paint.exe'):
                return int(m.addr, 16)
            if m.path and 'CLIPStudioPaint.exe' in m.path:
                return int(m.addr, 16)
        raise RuntimeError('base not found')

    def _read_image(self):
        buf = (ctypes.c_char * self.soi)()
        got = ctypes.c_size_t(0)
        k32.ReadProcessMemory(self.h, ctypes.c_void_p(self.base), buf,
                              self.soi, ctypes.byref(got))
        return bytes(buf[:got.value])

    def sec(self, name):
        for s in self.secs:
            if s[0] == name:
                return s
        return None

    def read(self, addr, size):
        buf = (ctypes.c_char * size)()
        got = ctypes.c_size_t(0)
        if not k32.ReadProcessMemory(self.h, ctypes.c_void_p(addr), buf, size, ctypes.byref(got)):
            return None
        return bytes(buf[:got.value])

    def read_q(self, addr):
        d = self.read(addr, 8)
        return struct.unpack('<Q', d)[0] if d and len(d) == 8 else None

    def read_f(self, addr, n=1):
        d = self.read(addr, 4 * n)
        return list(struct.unpack('<%df' % n, d)) if d and len(d) == 4 * n else None

    def write(self, addr, data):
        buf = ctypes.create_string_buffer(data, len(data))
        n = ctypes.c_size_t(0)
        return bool(k32.WriteProcessMemory(self.h, ctypes.c_void_p(addr),
                                          ctypes.cast(buf, wintypes.LPCVOID),
                                          len(data), ctypes.byref(n)))

    def regions(self):
        addr = 0x10000
        mbi = MBI()
        while addr < 0x7FFFFFFF0000:
            if not k32.VirtualQueryEx(self.h, ctypes.c_void_p(addr), ctypes.byref(mbi),
                                     ctypes.sizeof(mbi)):
                break
            b = mbi.BaseAddress or 0
            sz = mbi.RegionSize
            addr = b + sz
            if sz == 0:
                addr += 0x1000
                continue
            if mbi.State != 0x1000 or (mbi.Protect & 0x101):
                continue
            yield b, sz, mbi.Protect

    def td_rva(self, cls):
        """cls 形如 'PWColorSelectionModel@Planeswalker'"""
        full = ('.?AV' + cls + '@@').encode()
        off = self.img.find(full)
        return None if off < 0 else off - 16

    def vtables(self, cls):
        rva = self.td_rva(cls)
        if rva is None:
            return []
        rd = self.sec('.rdata')
        lo, hi = rd[1], rd[1] + rd[2]
        out = []
        for j in range(lo, hi - 8, 8):
            o = j - 8
            if o < 0 or o + 24 > len(self.img):
                continue
            q = struct.unpack_from('<Q', self.img, o + 8)[0]
            if not (self.base <= q < self.base + self.soi):
                continue
            k = q - self.base
            sig, ofs, cdoff, tdf, chd = struct.unpack_from('<IIIII', self.img, k)
            if sig <= 1 and tdf == rva:
                out.append(self.base + o + 16)
        return out

    def instances(self, vt, limit=48):
        out = []
        for b, sz, prot in self.regions():
            if sz > 0x40000000:
                continue
            data = self.read(b, sz)
            if not data:
                continue
            i = 0
            while True:
                i = data.find(struct.pack('<Q', vt), i)
                if i < 0:
                    break
                if i % 8 == 0:
                    out.append(b + i)
                i += 1
                if len(out) >= limit:
                    return out
        return out
