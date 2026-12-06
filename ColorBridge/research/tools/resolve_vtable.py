"""Resolve an in-process MSVC vtable address to its RTTI class name."""
import struct
import sys

from cspmem import Proc, pid_of


target = int(sys.argv[1], 0)
proc = Proc(int(sys.argv[2]) if len(sys.argv) > 2 else pid_of()[0])
rdata = proc.sec('.rdata')
start, size = rdata[1], rdata[2]
matches = []

for offset in range(start, start + size - 8, 8):
    value = struct.unpack_from('<Q', proc.img, offset)[0]
    if not proc.base <= value < proc.base + proc.soi:
        continue
    col_offset = value - proc.base
    if col_offset < 0 or col_offset + 20 > len(proc.img):
        continue
    signature, _, _, type_rva, _ = struct.unpack_from('<IIIII', proc.img, col_offset)
    if signature > 1 or type_rva >= len(proc.img):
        continue
    type_name = proc.img.find(b'.?AV', type_rva, min(type_rva + 256, len(proc.img)))
    if type_name < 0:
        continue
    terminator = proc.img.find(b'@@', type_name, min(type_name + 256, len(proc.img)))
    if terminator < 0:
        continue
    name = proc.img[type_name:terminator + 2].decode('latin1')
    vtable = proc.base + offset + 8
    if vtable == target:
        matches.append(name)

print('target', hex(target), 'classes', matches)
