"""Read or set the CSP main/sub color and read the color history through the bridge.

Protocol: one UTF-8 JSON object per line, one JSON reply per line.
    {"op":"get"}                     -> {"ok":true,"rgb":[r,g,b]}
    {"op":"get_sub"}                 -> {"ok":true,"rgb":[r,g,b]}
    {"op":"set","rgb":[r,g,b]}       -> {"ok":true,"rgb":[r,g,b]}
    {"op":"set_sub","rgb":[r,g,b]}   -> {"ok":true,"rgb":[r,g,b]}
    {"op":"history","limit":N}       -> {"ok":true,"colors":[[r,g,b],...],"count":N}
    {"op":"status"}                  -> {"ok":true,"active":0/1,"main":[r,g,b],"sub":[r,g,b]|null}
    {"op":"ping"}                    -> {"ok":true,"pong":true}
"""
import argparse
import ctypes
import json
import time
from ctypes import wintypes

PIPE_NAME = r"\\.\pipe\CSPMainColorBridgeV4"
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
kernel32.WriteFile.argtypes = [
    wintypes.HANDLE, wintypes.LPCVOID, wintypes.DWORD,
    ctypes.POINTER(wintypes.DWORD), wintypes.LPVOID,
]
kernel32.WriteFile.restype = wintypes.BOOL
kernel32.ReadFile.argtypes = [
    wintypes.HANDLE, wintypes.LPVOID, wintypes.DWORD,
    ctypes.POINTER(wintypes.DWORD), wintypes.LPVOID,
]
kernel32.ReadFile.restype = wintypes.BOOL
kernel32.CloseHandle.argtypes = [wintypes.HANDLE]
kernel32.CloseHandle.restype = wintypes.BOOL


def connect(retries=40, delay=0.002):
    """连接管道；服务端在断开/重建实例的瞬间会短暂不可用，这里做重试。"""
    for attempt in range(retries):
        handle = kernel32.CreateFileW(
            PIPE_NAME, GENERIC_READ | GENERIC_WRITE, 0, None,
            OPEN_EXISTING, 0, None,
        )
        if handle != INVALID_HANDLE_VALUE:
            return handle
        error = ctypes.get_last_error()
        if error not in (ERROR_FILE_NOT_FOUND, ERROR_PIPE_BUSY) or attempt + 1 >= retries:
            raise ctypes.WinError(error)
        time.sleep(delay)
    raise RuntimeError("pipe connect retries exhausted")


def request(payload):
    handle = connect()
    try:
        request_bytes = (json.dumps(payload, separators=(",", ":")) + "\n").encode("utf-8")
        written = wintypes.DWORD()
        if not kernel32.WriteFile(handle, request_bytes, len(request_bytes), ctypes.byref(written), None):
            raise ctypes.WinError(ctypes.get_last_error())

        response = bytearray()
        while True:
            chunk = ctypes.create_string_buffer(1)
            received = wintypes.DWORD()
            if not kernel32.ReadFile(handle, chunk, 1, ctypes.byref(received), None):
                raise ctypes.WinError(ctypes.get_last_error())
            if received.value == 0:
                raise RuntimeError("pipe closed before a complete response")
            if chunk.raw == b"\n":
                break
            response.extend(chunk.raw[:received.value])
        return json.loads(response.decode("utf-8"))
    finally:
        kernel32.CloseHandle(handle)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    subparsers = parser.add_subparsers(dest="command", required=True)
    subparsers.add_parser("get", help="read the current main color")
    subparsers.add_parser("get-sub", help="read the current sub color")
    for name, help_text in (("set", "set the main color from RGB bytes"),
                            ("set-sub", "set the sub color from RGB bytes")):
        set_parser = subparsers.add_parser(name, help=help_text)
        set_parser.add_argument("red", type=int)
        set_parser.add_argument("green", type=int)
        set_parser.add_argument("blue", type=int)
    history_parser = subparsers.add_parser("history", help="read color history, newest first")
    history_parser.add_argument("--limit", type=int, default=32, help="max entries (1-1000)")
    subparsers.add_parser("status", help="read the selected slot and both colors")
    args = parser.parse_args()

    if args.command == "get":
        result = request({"op": "get"})
    elif args.command == "get-sub":
        result = request({"op": "get_sub"})
    elif args.command == "set":
        result = request({"op": "set", "rgb": [args.red, args.green, args.blue]})
    elif args.command == "set-sub":
        result = request({"op": "set_sub", "rgb": [args.red, args.green, args.blue]})
    elif args.command == "status":
        result = request({"op": "status"})
    else:
        result = request({"op": "history", "limit": args.limit})
    print(json.dumps(result, ensure_ascii=False))
    if not result.get("ok"):
        raise SystemExit(1)


if __name__ == "__main__":
    main()
