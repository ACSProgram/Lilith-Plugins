# 解析 PE 的 VS_VERSIONINFO（固定信息 + 翻译块 + 字符串），用于对比插件 DLL 的版本资源。
# 用法：python research\tools\dump_version_resource.py（默认比较正版 Zigzag/TPPAddNoise 与 bridge 产物）
import struct


def align4(n):
    return (n + 3) & ~3


def parse_nodes(buf, start, end, depth=0, out=None):
    if out is None:
        out = []
    pos = start
    while pos < end:
        if pos + 6 > end:
            break
        wlen, vlen, wtype = struct.unpack_from("<HHH", buf, pos)
        if wlen == 0:
            break
        key_start = pos + 6
        key_end = key_start
        while key_end + 1 < pos + wlen:
            if buf[key_end:key_end + 2] == b"\x00\x00":
                break
            key_end += 2
        key = buf[key_start:key_end].decode("utf-16le", "replace")
        body = key_end + 2
        body = pos + align4(body - pos)
        out.append(("  " * depth) + f"[{key}] len={wlen} vlen={vlen} type={wtype} @{pos}")
        nxt = pos + align4(wlen)
        if wtype == 1 and vlen and depth >= 1 and key != "VS_VERSION_INFO":
            pass
        if key == "VS_VERSION_INFO":
            fixed = buf[body:body + 52]
            sig = struct.unpack_from("<I", fixed, 0)[0]
            fv = struct.unpack_from("<II", fixed, 8)
            pv = struct.unpack_from("<II", fixed, 16)
            out.append("  " * depth + f"  sig=0x{sig:08X} filever={fv} prodver={pv}")
            child_start = body + align4(52) if vlen else body
            parse_nodes(buf, child_start, nxt, depth + 1, out)
        elif key == "StringFileInfo" or key == "VarFileInfo":
            parse_nodes(buf, body, nxt, depth + 1, out)
        elif key == "Translation":
            vals = [struct.unpack_from("<HH", buf, body + i)[0] for i in range(0, vlen, 4)]
            pairs = [(vals[i], vals[i + 1]) for i in range(0, len(vals) - 1, 2)]
            out.append("  " * depth + f"  pairs={[('0x%04x' % a, '0x%04x' % b) for a, b in pairs]}")
        elif depth >= 2 and wtype == 1 and vlen and len(key) != 8:
            val = buf[body:body + vlen * 2].decode("utf-16le", "replace")
            out.append("  " * depth + f"  = {val!r}")
        elif depth >= 2 and len(key) == 8:
            parse_nodes(buf, body, nxt, depth + 1, out)
        pos = nxt
    return out


def dump(path):
    data = open(path, "rb").read()
    sig_off = data.find(bytes.fromhex("bd04effe"))
    print(path, "sig at", sig_off)
    start = sig_off
    # walk backwards to find VS_VERSIONINFO header: search for 'VS_VERSION_INFO' utf16 before sig
    key = "VS_VERSION_INFO".encode("utf-16le")
    koff = data.rfind(key, max(0, sig_off - 200), sig_off)
    node_start = koff - 6
    wlen = struct.unpack_from("<H", data, node_start)[0]
    for line in parse_nodes(data, node_start, node_start + wlen):
        print(line)
    print()


dump(r"D:\Painting\CELSYS\CLIP STUDIO 1.5\CLIP STUDIO PAINT\PlugIn\PAINT\Zigzag.dll")
dump(r"D:\Painting\CELSYS\CLIP STUDIO 1.5\CLIP STUDIO PAINT\PlugIn\PAINT\TPPAddNoise.dll")
dump(r"F:\Programs\.Tests\ClipStudioPaint\bridge\build\plugin\CSPColorBridge.dll")

