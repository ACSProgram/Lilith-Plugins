"""订阅 CSP 桥的事件通道，并注册热键；用于手动测试热键与文本编辑门控。

连接失败会持续重试（默认 180 秒），用于在 CSP 重启后自动接上。
终端里实时打印；同时可用 --log 写一份文件。
读用重叠 I/O + 200 ms 短超时轮询，所以管道上没有事件时 Ctrl+C 也能立即生效。
用法：
    python csp_event_client.py                      # 默认绑定 S、Ctrl+Alt+P
    python csp_event_client.py --keys S --keys F9
    python csp_event_client.py --keys S --swallow --log out.log
"""
import argparse
import ctypes
import json
import time
from ctypes import wintypes

PIPE_NAME = r"\\.\pipe\CSPColorBridgeEvents"
GENERIC_READ = 0x80000000
GENERIC_WRITE = 0x40000000
OPEN_EXISTING = 3
FILE_FLAG_OVERLAPPED = 0x40000000
INVALID_HANDLE_VALUE = ctypes.c_void_p(-1).value
ERROR_FILE_NOT_FOUND = 2
ERROR_PIPE_BUSY = 231
ERROR_IO_PENDING = 997
WAIT_TIMEOUT = 0x102
POLL_MS = 200
READ_CHUNK = 4096
WRITE_TIMEOUT_MS = 5000


class Overlapped(ctypes.Structure):
    _fields_ = [
        ("Internal", ctypes.c_void_p),
        ("InternalHigh", ctypes.c_void_p),
        ("Offset", wintypes.DWORD),
        ("OffsetHigh", wintypes.DWORD),
        ("hEvent", wintypes.HANDLE),
    ]


kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
kernel32.CreateFileW.argtypes = [
    wintypes.LPCWSTR, wintypes.DWORD, wintypes.DWORD, wintypes.LPVOID,
    wintypes.DWORD, wintypes.DWORD, wintypes.HANDLE,
]
kernel32.CreateFileW.restype = wintypes.HANDLE
kernel32.CreateEventW.argtypes = [wintypes.LPVOID, wintypes.BOOL, wintypes.BOOL,
                                  wintypes.LPCWSTR]
kernel32.CreateEventW.restype = wintypes.HANDLE
kernel32.ReadFile.argtypes = [
    wintypes.HANDLE, wintypes.LPVOID, wintypes.DWORD,
    ctypes.POINTER(wintypes.DWORD), ctypes.POINTER(Overlapped),
]
kernel32.ReadFile.restype = wintypes.BOOL
kernel32.WriteFile.argtypes = [
    wintypes.HANDLE, wintypes.LPCVOID, wintypes.DWORD,
    ctypes.POINTER(wintypes.DWORD), ctypes.POINTER(Overlapped),
]
kernel32.WriteFile.restype = wintypes.BOOL
kernel32.GetOverlappedResult.argtypes = [
    wintypes.HANDLE, ctypes.POINTER(Overlapped), ctypes.POINTER(wintypes.DWORD),
    wintypes.BOOL,
]
kernel32.GetOverlappedResult.restype = wintypes.BOOL
kernel32.WaitForSingleObject.argtypes = [wintypes.HANDLE, wintypes.DWORD]
kernel32.WaitForSingleObject.restype = wintypes.DWORD
kernel32.WaitNamedPipeW.argtypes = [wintypes.LPCWSTR, wintypes.DWORD]
kernel32.WaitNamedPipeW.restype = wintypes.BOOL
kernel32.CloseHandle.argtypes = [wintypes.HANDLE]

_log_handle = None


def emit(text):
    if _log_handle:
        try:
            _log_handle.write(text + "\n")
            _log_handle.flush()
        except Exception:
            pass
    try:
        print(text, flush=True)
    except Exception:
        pass


def connect(timeout):
    """连上事件管道；超时返回 None。"""
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        handle = kernel32.CreateFileW(
            PIPE_NAME, GENERIC_READ | GENERIC_WRITE, 0, None, OPEN_EXISTING,
            FILE_FLAG_OVERLAPPED, None,
        )
        if handle != INVALID_HANDLE_VALUE:
            return handle
        error = ctypes.get_last_error()
        if error == ERROR_PIPE_BUSY:
            # 4 个实例都被占用：等一个空出来，比盲睡更准
            kernel32.WaitNamedPipeW(PIPE_NAME, POLL_MS)
        elif error != ERROR_FILE_NOT_FOUND:
            raise ctypes.WinError(error)
        time.sleep(0.05)
    return None


class EventPipe:
    """事件管道的按行读写。句柄是重叠模式，读走事件等待，写走完成等待。"""

    def __init__(self, handle):
        self.handle = handle
        self._buffer = ctypes.create_string_buffer(READ_CHUNK)
        self._pending = bytearray()
        self._pending_read = False
        self._eof = False
        self._read_ov = Overlapped()
        self._read_event = kernel32.CreateEventW(None, False, False, None)
        self._read_ov.hEvent = self._read_event
        self._write_ov = Overlapped()
        self._write_event = kernel32.CreateEventW(None, False, False, None)
        self._write_ov.hEvent = self._write_event
        if not self._read_event or not self._write_event:
            # 没有事件对象就不能等重叠 I/O，否则会变成空转
            self.close()
            raise OSError("CreateEvent 失败：%s" % ctypes.WinError(ctypes.get_last_error()))

    def close(self):
        # 关句柄会取消挂起的 I/O，服务端随即看到断开并撤销绑定
        kernel32.CloseHandle(self.handle)
        for event in (self._read_event, self._write_event):
            if event:
                kernel32.CloseHandle(event)

    def _pump_read(self):
        """推进一次读；返回 False 表示管道已断开。超时返回 True，让调用方回到 Python 层。"""
        if not self._pending_read:
            received = wintypes.DWORD(0)
            self._pending_read = True
            if kernel32.ReadFile(self.handle, self._buffer, READ_CHUNK,
                                 ctypes.byref(received), ctypes.byref(self._read_ov)):
                self._pending_read = False
                self._take(received.value)
                return True
            if ctypes.get_last_error() != ERROR_IO_PENDING:
                self._pending_read = False
                return False
        if kernel32.WaitForSingleObject(self._read_event, POLL_MS) != 0:
            return True
        received = wintypes.DWORD(0)
        done = kernel32.GetOverlappedResult(self.handle, ctypes.byref(self._read_ov),
                                            ctypes.byref(received), False)
        self._pending_read = False
        if not done:
            return False
        self._take(received.value)
        return True

    def _take(self, count):
        if count <= 0:
            self._eof = True
            return
        self._pending.extend(self._buffer.raw[:count])

    def read_line(self):
        """读一整行；管道关闭返回 None。"""
        while True:
            index = self._pending.find(b"\n")
            if index >= 0:
                line = bytes(self._pending[:index])
                del self._pending[:index + 1]
                return line.decode("utf-8", "replace")
            if self._eof:
                return None
            if not self._pump_read():
                return None

    def write_line(self, payload):
        data = (json.dumps(payload, separators=(",", ":"), ensure_ascii=False) + "\n").encode("utf-8")
        written = wintypes.DWORD(0)
        if not kernel32.WriteFile(self.handle, data, len(data), ctypes.byref(written),
                                  ctypes.byref(self._write_ov)):
            error = ctypes.get_last_error()
            if error != ERROR_IO_PENDING:
                raise ctypes.WinError(error)
            if kernel32.WaitForSingleObject(self._write_event, WRITE_TIMEOUT_MS) != 0:
                raise TimeoutError("写入事件管道超时")
            if not kernel32.GetOverlappedResult(self.handle, ctypes.byref(self._write_ov),
                                                ctypes.byref(written), False):
                raise ctypes.WinError(ctypes.get_last_error())
        if written.value != len(data):
            raise OSError("短写：%d/%d 字节" % (written.value, len(data)))


def run_session(keys, swallow, wait_seconds):
    """跑一次连接；返回 True 表示可以重连，False 表示应当退出。"""
    pipe = None
    try:
        handle = connect(wait_seconds)
        if handle is None:
            emit("等待事件管道超时：CSP 还没有加载新版 DLL")
            return False
        pipe = EventPipe(handle)
        emit("hello: " + str(pipe.read_line()))
        for index, key in enumerate(keys):
            pipe.write_line({"op": "bind", "id": "test%d" % index, "keys": key,
                             "swallow": bool(swallow)})
            emit("bind %s -> %s" % (key, pipe.read_line()))
        emit("listening")
        while True:
            line = pipe.read_line()
            if line is None:
                emit("event pipe closed")
                return True
            try:
                event = json.loads(line)
            except json.JSONDecodeError:
                emit("raw: " + line)
                continue
            stamp = time.strftime("%H:%M:%S")
            if event.get("event") == "hotkey":
                emit("%s  HOTKEY %s  id=%s  swallowed=%s" % (
                    stamp, event.get("keys"), event.get("id"), event.get("swallowed")))
            else:
                emit("%s  event %s" % (stamp, line))
    except KeyboardInterrupt:
        emit("收到中断，退出")
        return False
    except OSError as exc:
        emit("连接中断：%s" % exc)
        return True
    except Exception as exc:  # 测试工具不因为一次异常就退出
        emit("测试客户端异常：%s" % exc)
        return True
    finally:
        if pipe is not None:
            pipe.close()


def main():
    global _log_handle
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--keys", action="append", default=None,
                        help="要注册的热键，可重复；默认 S 与 Ctrl+Alt+P")
    parser.add_argument("--swallow", action="store_true", help="命中时吞掉按键")
    parser.add_argument("--wait", type=float, default=180,
                        help="等待管道出现的秒数，默认 180")
    parser.add_argument("--log", default=None, help="同时把输出写入该文件")
    args = parser.parse_args()

    if args.log:
        _log_handle = open(args.log, "a", encoding="utf-8", errors="replace")
        _log_handle.write("\n==== test session %s ====\n" % time.strftime("%Y-%m-%d %H:%M:%S"))
        _log_handle.flush()

    keys = args.keys or ["S", "Ctrl+Alt+P"]
    try:
        while True:
            try:
                if not run_session(keys, args.swallow, args.wait):
                    return 0
            except Exception as exc:  # 任何异常都不让测试端退出
                emit("会话异常：%s" % exc)
            emit("CSP 连接断开，等待重连…")
            time.sleep(0.5)
    except KeyboardInterrupt:
        return 0
    finally:
        if _log_handle:
            _log_handle.close()


if __name__ == "__main__":
    raise SystemExit(main())
