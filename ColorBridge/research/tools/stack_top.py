# -*- coding: utf-8 -*-
"""打印崩溃转储里异常线程的栈顶若干槽（配合 analyze_crash_dump 使用）。"""
import sys
from minidump.minidumpfile import MinidumpFile
import analyze_crash_dump as a

dump = MinidumpFile.parse(sys.argv[1])

# 取异常线程
exc = dump.exception
tid = None
if exc is not None:
    try:
        tid = exc.exception_records[0].thread_id
    except Exception:
        tid = getattr(exc, "thread_id", None)
ctx = None
for t in dump.threads.threads:
    if tid is not None and t.ThreadId == tid:
        ctx = t.ContextObject
        break
if ctx is None:
    ctx = dump.threads.threads[0].ContextObject
rsp = ctx.Rsp
print("thread=%s rsp=0x%x rip=0x%x" % (tid, rsp, ctx.Rip))
data = a.read_stack(dump, rsp, 0x200)
for i in range(0, min(len(data), 0x200) - 8, 8):
    q = int.from_bytes(data[i:i+8], "little")
    if q == 0:
        continue
    s = a.fmt(dump, q)
    print("RSP+0x%03x  0x%016x  %s" % (i, q, s or "-"))
