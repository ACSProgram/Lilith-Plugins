"""把 DLL 注入到已在运行的 CLIPStudioPaint.exe 进程。
用法: python inject.py <dll路径>
"""
import ctypes, sys, os, subprocess
from ctypes import wintypes

k32 = ctypes.WinDLL('kernel32', use_last_error=True)

k32.OpenProcess.argtypes = [wintypes.DWORD, wintypes.BOOL, wintypes.DWORD]
k32.OpenProcess.restype = wintypes.HANDLE
k32.VirtualAllocEx.argtypes = [wintypes.HANDLE, wintypes.LPVOID, ctypes.c_size_t,
                              wintypes.DWORD, wintypes.DWORD]
k32.VirtualAllocEx.restype = wintypes.LPVOID
k32.WriteProcessMemory.argtypes = [wintypes.HANDLE, wintypes.LPVOID, wintypes.LPCVOID,
                                   ctypes.c_size_t, ctypes.POINTER(ctypes.c_size_t)]
k32.WriteProcessMemory.restype = wintypes.BOOL
k32.GetModuleHandleW.argtypes = [wintypes.LPCWSTR]
k32.GetModuleHandleW.restype = wintypes.HMODULE
k32.GetProcAddress.argtypes = [wintypes.HMODULE, wintypes.LPCSTR]
k32.GetProcAddress.restype = wintypes.LPVOID
k32.CreateRemoteThread.argtypes = [wintypes.HANDLE, wintypes.LPVOID, ctypes.c_size_t,
                                   wintypes.LPVOID, wintypes.LPVOID, wintypes.DWORD,
                                   ctypes.POINTER(wintypes.DWORD)]
k32.CreateRemoteThread.restype = wintypes.HANDLE

PROCESS_ALL = 0x1F0FFF
MEM_COMMIT_RESERVE = 0x3000
PAGE_RW = 0x04


def find_pid(name='CLIPStudioPaint.exe'):
    out = subprocess.run(['tasklist', '/FI', f'IMAGENAME eq {name}', '/FO', 'CSV', '/NH'],
                         capture_output=True, text=True).stdout.strip()
    pids = []
    for line in out.splitlines():
        parts = [p.strip('"') for p in line.split('","')]
        if len(parts) >= 2 and parts[0].lower() == name.lower():
            pids.append(int(parts[1]))
    return pids


def inject(pid, dll):
    h = k32.OpenProcess(PROCESS_ALL, False, pid)
    if not h:
        raise SystemExit(f'OpenProcess 失败: {ctypes.get_last_error()}')
    path = os.path.abspath(dll)
    n = (len(path) + 1) * 2
    cbuf = ctypes.create_unicode_buffer(path)
    addr = k32.VirtualAllocEx(h, None, n, MEM_COMMIT_RESERVE, PAGE_RW)
    if not addr:
        raise SystemExit(f'VirtualAllocEx 失败: {ctypes.get_last_error()}')
    written = ctypes.c_size_t(0)
    ok = k32.WriteProcessMemory(h, addr, ctypes.cast(cbuf, wintypes.LPCVOID), n,
                                ctypes.byref(written))
    if not ok:
        raise SystemExit(f'WriteProcessMemory 失败: {ctypes.get_last_error()} addr={addr}')
    loadlib = k32.GetProcAddress(k32.GetModuleHandleW('kernel32.dll'), b'LoadLibraryW')
    th = k32.CreateRemoteThread(h, None, 0, loadlib, addr, 0, ctypes.byref(wintypes.DWORD(0)))
    if not th:
        raise SystemExit(f'CreateRemoteThread 失败: {ctypes.get_last_error()}')
    k32.WaitForSingleObject(th, 5000)
    code = wintypes.DWORD(0)
    k32.GetExitCodeThread(th, ctypes.byref(code))
    print(f'pid={pid} LoadLibraryW=0x{code.value:X} {"OK" if code.value else "FAIL"}')
    k32.CloseHandle(th)
    k32.CloseHandle(h)


if __name__ == '__main__':
    d = sys.argv[1] if len(sys.argv) > 1 else str(
        os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'bridge', 'build',
                     'csp_main_color_bridge.dll'))
    pids = find_pid()
    if not pids:
        raise SystemExit('CSP 没在运行')
    print('找到进程:', pids)
    for p in pids:
        inject(p, d)
