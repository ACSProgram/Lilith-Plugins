# 列出 PE 资源目录（类型/名称/语言/大小），用于对比正版插件与自建 DLL 的资源差异。
# 用法：python research\tools\list_pe_resources.py
import struct


def parse_res(path):
    data = open(path, "rb").read()
    pe = struct.unpack_from("<I", data, 0x3C)[0]
    nsec = struct.unpack_from("<H", data, pe + 6)[0]
    optsz = struct.unpack_from("<H", data, pe + 20)[0]
    secs = []
    for i in range(nsec):
        off = pe + 24 + optsz + i * 40
        name = data[off:off + 8].decode(errors="ignore").strip("\0")
        vsize, va, rawsize, rawptr = struct.unpack_from("<IIII", data, off + 8)
        secs.append({"name": name, "va": va, "size": vsize, "rawsize": rawsize, "rawptr": rawptr})
    # resource dir RVA: data directory index 2
    ddir = pe + 24 + 112
    res_rva = struct.unpack_from("<I", data, ddir + 16)[0]
    base_off = None
    for s in secs:
        if s["va"] <= res_rva < s["va"] + s["size"]:
            base_off = s["rawptr"] + (res_rva - s["va"])

    def walk(off, depth, path=""):
        chars, ts, major, minor, ncnt, icnt = struct.unpack_from("<IIHHHH", data, off)
        out = []
        for i in range(ncnt + icnt):
            e = off + 16 + i * 8
            nameid, off2 = struct.unpack_from("<II", data, e)
            if nameid & 0x80000000:
                noff = base_off + (nameid & 0x7FFFFFFF)
                ln = struct.unpack_from("<H", data, noff)[0]
                nm = data[noff + 2: noff + 2 + ln * 2].decode("utf-16le", "replace")
            else:
                nm = str(nameid)
            if off2 & 0x80000000:
                sub = walk(base_off + (off2 & 0x7FFFFFFF), depth + 1, path + "/" + nm)
                out.extend(sub)
            else:
                doff = base_off + off2
                drva, dsz, cp, _ = struct.unpack_from("<IIII", data, doff)
                out.append((path + "/" + nm, dsz))
        return out

    return walk(base_off, 0)


for p in [r"D:\Painting\CELSYS\CLIP STUDIO 1.5\CLIP STUDIO PAINT\PlugIn\PAINT\Zigzag.dll",
          r"D:\Painting\CELSYS\CLIP STUDIO 1.5\CLIP STUDIO PAINT\PlugIn\PAINT\TPPAddNoise.dll",
          r"F:\Programs\.Tests\ClipStudioPaint\bridge\build\plugin\CSPColorBridge.dll"]:
    print("\n==", p)
    for item in parse_res(p):
        print("  ", item)
