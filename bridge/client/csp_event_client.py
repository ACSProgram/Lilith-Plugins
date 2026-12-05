"""订阅 CSP 桥的事件通道，并注册热键。

与请求管道（CSPMainColorBridgeV4）分开：这是一条只推事件的连接。
协议见 F:\\Programs\\ClipStudioPaint\\Plugins\\docs\\bridge.md 第 10 节。

用法：
    python csp_event_client.py --keys S
    python csp_event_client.py --keys Ctrl+Alt+P --keys F9
    python csp_event_client.py --keys S --swallow
"""
import argparse
import ctypes
import json
import sys
import time
from ctypes import wintypes

PIPE_NAME = r"\\.\pipe\CSPColorBridgeEvents"
GENERIC_READ = 0x80000000
GENERIC_WRITE = 0x40000000
OPEN_EXISTING = 3
INVALID_HANDLE_VALUE = ctypes.c_void_p(-1).value
ERROR_FILE_NOT_FOUND = 2
ERROR_PIPE_BUSY = 231

kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
kernel32.CreateFileW.argtypes = [
    wintypes.LPCWSTR, wintypes.DWORD, wintypes.DWORD, wintypes.LPVOID,
    wintypes.DWORD, wintypes.DWORD, wintypes.HANDLE,
]
kernel32.CreateFileW.restype = wintypes.HANDLE
kernel32.ReadFile.argtypes = [
    wintypes.HANDLE, wintypes.LPVOID, wintypes.DWORD,
    ctypes.POINTER(wintypes.DWORD), wintypes.LPVOID,
]
kernel32.ReadFile.restype = wintypes.BOOL
kernel32.WriteFile.argtypes = [
    wintypes.HANDLE, wintypes.LPCVOID, wintypes.DWORD,
    ctypes.POINTER(wintypes.DWORD), wintypes.LPVOID,
]
kernel32.WriteFile.restype = wintypes.BOOL
kernel32.CloseHandle.argtypes = [wintypes.HANDLE]


def connect(retries=40, delay=0.002):
    for attempt in range(retries):
        handle = kernel32.CreateFileW(
            PIPE_NAME, GENERIC_READ | GENERIC_WRITE, 0, None, OPEN_EXISTING, 0, None,
        )
        if handle != INVALID_HANDLE_VALUE:
            return handle
        error = ctypes.get_last_error()
        if error not in (ERROR_FILE_NOT_FOUND, ERROR_PIPE_BUSY) or attempt + 1 >= retries:
            raise ctypes.WinError(error)
        time.sleep(delay)
    raise RuntimeError("pipe connect retries exhausted")


def send_line(handle, payload):
    data = (json.dumps(payload, separators=(",", ":"), ensure_ascii=False) + "\n").encode("utf-8")
    written = wintypes.DWORD()
    if not kernel32.WriteFile(handle, data, len(data), ctypes.byref(written), None):
        raise ctypes.WinError(ctypes.get_last_error())


def read_line(handle):
    """阻塞读一行；连接被关闭时返回 None。"""
    buffer = bytearray()
    while True:
        chunk = ctypes.create_string_buffer(1)
        received = wintypes.DWORD()
        if not kernel32.ReadFile(handle, chunk, 1, ctypes.byref(received), None):
            raise ctypes.WinError(ctypes.get_last_error())
        if received.value == 0:
            return None
        if chunk.raw == b"\n":
            return buffer.decode("utf-8", "replace")
        buffer.extend(chunk.raw[:received.value])


def main():
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--keys", action="append", default=None,
                        help="要注册的热键，可重复；默认 Ctrl+Alt+P")
    parser.add_argument("--swallow", action="store_true",
                        help="命中时吞掉按键，CSP 自己不再收到")
    args = parser.parse_args()

    keys = args.keys or ["Ctrl+Alt+P"]
    handle = connect()
    try:
        hello = read_line(handle)
        if hello is None:
            print("event pipe closed before hello", file=sys.stderr)
            return 1
        print("hello:", hello)

        for index, key in enumerate(keys):
            send_line(handle, {"op": "bind", "id": f"cli{index}", "keys": key,
                               "swallow": bool(args.swallow)})
            print("bind:", read_line(handle))

        print("listening; press Ctrl+C to stop")
        while True:
            line = read_line(handle)
            if line is None:
                print("event pipe closed", file=sys.stderr)
                return 1
            try:
                event = json.loads(line)
            except json.JSONDecodeError:
                print("raw:", line)
                continue
            if event.get("event") == "hotkey":
                print(f"HOTKEY {event.get('keys')} id={event.get('id')} "
                      f"swallowed={event.get('swallowed')}")
            else:
                print("event:", line)
    except KeyboardInterrupt:
        return 0
    finally:
        kernel32.CloseHandle(handle)


if __name__ == "__main__":
    raise SystemExit(main())
