"""Latency benchmark for the CSP main-color bridge.

用法（CSP 已注入 bridge DLL、脚本在项目目录）：
    python bridge\bench\bench_client.py

分三项测量：
    1. 持久连接上的 ping：只测管道+服务端调度，不含颜色读写；
    2. 持久连接上的 get / set（写回当前同色）：端到端颜色读写的真实开销；
    3. 每次新建连接：模拟一次性的 CLI 调用形态。
"""
import json
import statistics
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "client"))
from csp_main_color_client import connect, request  # noqa: E402

import ctypes  # noqa: E402
from ctypes import wintypes  # noqa: E402

kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
kernel32.WriteFile.argtypes = [wintypes.HANDLE, wintypes.LPCVOID, wintypes.DWORD,
                               ctypes.POINTER(wintypes.DWORD), wintypes.LPVOID]
kernel32.ReadFile.argtypes = [wintypes.HANDLE, wintypes.LPVOID, wintypes.DWORD,
                              ctypes.POINTER(wintypes.DWORD), wintypes.LPVOID]
kernel32.CloseHandle.argtypes = [wintypes.HANDLE]


def send(handle, payload):
    data = (json.dumps(payload, separators=(",", ":")) + "\n").encode("utf-8")
    kernel32.WriteFile(handle, data, len(data), ctypes.byref(wintypes.DWORD(0)), None)


def recv(handle, buffer):
    got = wintypes.DWORD(0)
    kernel32.ReadFile(handle, buffer, 4096, ctypes.byref(got), None)
    return buffer.raw[: got.value]


def stats(samples):
    samples.sort()
    return {"mean": round(statistics.mean(samples), 3),
            "p50": round(samples[len(samples) // 2], 3),
            "p95": round(samples[int(len(samples) * 0.95)], 3),
            "max": round(samples[-1], 3)}


def main():
    buffer = ctypes.create_string_buffer(4096)
    for _ in range(5):
        request({"op": "ping"})

    rgb = request({"op": "get"})["rgb"]
    print("current rgb:", rgb)

    handle = connect()
    try:
        def roundtrip(payload):
            t0 = time.perf_counter()
            send(handle, payload)
            recv(handle, buffer)
            return (time.perf_counter() - t0) * 1000

        print("ping (persistent):", stats([roundtrip({"op": "ping"}) for _ in range(300)]))
        print("get  (persistent):", stats([roundtrip({"op": "get"}) for _ in range(300)]))
        print("set  (persistent):", stats([roundtrip({"op": "set", "rgb": rgb}) for _ in range(100)]))
    finally:
        kernel32.CloseHandle(handle)

    def one_shot():
        t0 = time.perf_counter()
        request({"op": "get"})
        return (time.perf_counter() - t0) * 1000

    print("get (new connection each call):", stats([one_shot() for _ in range(100)]))
    print("after:", request({"op": "get"}))


if __name__ == "__main__":
    main()
