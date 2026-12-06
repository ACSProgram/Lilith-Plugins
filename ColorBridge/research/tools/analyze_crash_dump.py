# -*- coding: utf-8 -*-
"""CLIPStudioPaint 崩溃 dump 的轻量分析工具（无调试器/无符号时的替代方案）。

用法：
    python research/tools/analyze_crash_dump.py <dump 路径> [--stack N]

输出：
  - 异常码、异常地址、异常时的模块归属
  - 触发线程的寄存器（RIP/RSP/RBP 等）
  - 触发线程栈上所有能解析到模块的指针（按地址从低到高），
    用来判断是否是同一帧反复出现的递归/栈溢出

仅依赖 minidump（pip install minidump）。不加载 PDB，函数名一律用 模块+文件内偏移 表示，
偏移可以通过 docs/reverse-engineering.md 的 RVA 表对照。
"""
import argparse
import sys
from collections import Counter

from minidump.minidumpfile import MinidumpFile


REG_NAMES = ["Rax", "Rcx", "Rdx", "Rbx", "Rsp", "Rbp", "Rsi", "Rdi",
             "R8", "R9", "R10", "R11", "R12", "R13", "R14", "R15", "Rip"]


def module_for(dump, address):
    for mod in dump.modules.modules:
        if mod.baseaddress <= address < mod.endaddress:
            return mod.name
    return None


def module_base(dump, name):
    for mod in dump.modules.modules:
        if mod.name == name:
            return mod.baseaddress
    return 0


def fmt(dump, address):
    name = module_for(dump, address)
    if not name:
        return None
    return "%s+0x%x" % (name.rsplit("\\", 1)[-1], address - module_base(dump, name))


def read_stack(dump, start, size):
    data = b""
    segments = dump.memory_segments.memory_segments
    fh = dump.file_handle
    for seg in segments:
        seg_start = seg.start_virtual_address
        seg_end = seg.end_virtual_address
        if seg_end <= start or seg_start >= start + size:
            continue
        lo = max(start, seg_start)
        hi = min(start + size, seg_end)
        try:
            chunk = seg.read(lo, hi - lo, fh)
        except Exception:
            continue
        if not chunk:
            continue
        if lo > start + len(data):
            data += b"\x00" * (lo - start - len(data))
        data += chunk
    return data


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("dump")
    ap.add_argument("--stack", type=int, default=0x40000,
                    help="从 RSP 向上扫描多少字节（默认 256 KB）")
    ap.add_argument("--all-threads", action="store_true")
    args = ap.parse_args()

    dump = MinidumpFile.parse(args.dump)

    print("== 基本信息 ==")
    sysinfo = getattr(dump, "sysinfo", None)
    if sysinfo:
        print("  OS 版本    : %s" % getattr(sysinfo, "os_version", "?"))
        print("  处理器架构 : %s" % getattr(sysinfo, "processor_architecture", "?"))
        print("  处理器数量 : %s" % getattr(sysinfo, "number_of_processors", "?"))

    thread = None
    context = None
    exc = dump.exception
    if exc and exc.exception_records:
        stream = exc.exception_records[0]
        rec = stream.ExceptionRecord
        print("== 异常 ==")
        print("  代码       : %s" % rec.ExceptionCode)
        print("  地址       : 0x%016X  (%s)" % (rec.ExceptionAddress,
                                              fmt(dump, rec.ExceptionAddress) or "?"))
        print("  线程 ID    : %s" % stream.ThreadId)
        params = getattr(rec, "ExceptionInformation", None)
        if params:
            print("  参数       : %s" % " ".join("0x%X" % p for p in params))
        for t in dump.threads.threads:
            if t.ThreadId == stream.ThreadId:
                thread = t
                context = t.ContextObject
                break
    if context is None:
        for t in dump.threads.threads:
            if t.ContextObject is not None:
                thread = t
                context = t.ContextObject
                break
    if context is None:
        print("没有可用的线程上下文")
        return

    print("== 触发线程寄存器 ==")
    values = {}
    for name in REG_NAMES:
        attr = getattr(context, name, None)
        if attr is None:
            continue
        values[name] = attr
        print("  %-4s : 0x%016X  %s" % (name, attr, fmt(dump, attr) or ""))

    rip = values.get("Rip", 0)
    rsp = values.get("Rsp", 0)
    print("  RIP 归属   : %s" % (fmt(dump, rip) or "?"))
    if thread is not None:
        print("  栈范围     : 0x%X - 0x%X (size 0x%X)" % (
            thread.Stack.StartOfMemoryRange,
            thread.Stack.StartOfMemoryRange + thread.Stack.MemoryLocation.DataSize,
            thread.Stack.MemoryLocation.DataSize))
        print("  RSP 距栈顶 : 0x%X" % (
            thread.Stack.StartOfMemoryRange + thread.Stack.MemoryLocation.DataSize - rsp))

    print("\n== 栈上可解析指针（从 RSP 往上，%d 字节） ==" % args.stack)
    stack = read_stack(dump, rsp, args.stack)
    hits = []
    for off in range(0, max(0, len(stack) - 8), 8):
        value = int.from_bytes(stack[off:off + 8], "little")
        if not value:
            continue
        name = fmt(dump, value)
        if name:
            hits.append((rsp + off, value, name))

    for addr, value, name in hits[:400]:
        marker = "  <== RSP+0x%X" % (addr - rsp) if addr - rsp < 0x400 else ""
        print("  0x%016X  %-40s%s" % (addr, name, marker))
    if len(hits) > 400:
        print("  ... 共 %d 条，只显示前 400 条" % len(hits))

    print("\n== 出现次数最多的返回地址（递归特征） ==")
    # 只看 CSP 本模块与插件 DLL：栈溢出通常是同一帧反复出现
    interesting = [h for h in hits if "CLIPStudioPaint" in h[2] or "CSPColorBridge" in h[2]]
    for name, count in Counter([h[2] for h in interesting]).most_common(25):
        print("  %-45s x%d" % (name, count))


if __name__ == "__main__":
    main()
