# 本地 mock 服务：不加载 BEN3，只验证插件的 HTTP / MessagePack / BMP 编解码。
# 用法：python mock_server.py 18799
import array
import json
import struct
import sys
from http.server import BaseHTTPRequestHandler, HTTPServer

PORT = int(sys.argv[1]) if len(sys.argv) > 1 else 18799
MODE = sys.argv[2] if len(sys.argv) > 2 else 'ok'


def parse_str(d, p):
    t = d[p]
    p += 1
    if (t & 0xE0) == 0xA0:
        n = t & 0x1F
        return d[p:p + n].decode('utf-8', 'replace'), p + n
    if t == 0xD9:
        n = d[p]; p += 1
        return d[p:p + n].decode('utf-8', 'replace'), p + n
    raise ValueError('not a string')


def parse_val(d, p):
    t = d[p]
    if (t & 0xE0) == 0xA0 or t == 0xD9:
        return parse_str(d, p)
    if t == 0xC6:
        n = struct.unpack('>I', d[p + 1:p + 5])[0]
        return d[p + 5:p + 5 + n], p + 5 + n
    if t == 0xC4:
        n = d[p + 1]
        return d[p + 2:p + 2 + n], p + 2 + n
    raise ValueError('unsupported type 0x%02x' % t)


def parse_request(d):
    t = d[0]
    if (t & 0xF0) != 0x80:
        raise ValueError('not a map')
    count = t & 0x0F
    p = 1
    out = {}
    for _ in range(count):
        k, p = parse_str(d, p)
        v, p = parse_val(d, p)
        out[k] = v
    return out


# 固定 alpha：中心圆 = 1，其余 = 0
N = 1024
ALPHA = array.array('f', [0.0]) * (N * N)
for y in range(N):
    for x in range(N):
        dx = x - N // 2
        dy = y - N // 2
        if dx * dx + dy * dy <= 300 * 300:
            ALPHA[y * N + x] = 1.0
ALPHA_BYTES = ALPHA.tobytes()


def mp_str(s):
    b = s.encode('utf-8')
    return bytes([0xA0 | len(b)]) + b


def mp_bin(b):
    return b'\xc6' + struct.pack('>I', len(b)) + b


class Handler(BaseHTTPRequestHandler):
    def log_message(self, fmt, *args):
        print('[mock] ' + fmt % args)

    def _send(self, code, body, ctype):
        self.send_response(code)
        self.send_header('Content-Type', ctype)
        self.send_header('Content-Length', str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):
        if self.path == '/health':
            if MODE == 'loadfail':
                body = json.dumps({"status": "ok", "models": {}}).encode()
            else:
                body = json.dumps({"status": "ok", "models": {"ben3": "cuda"}}).encode()
            self._send(200, body, 'application/json')
        else:
            self._send(404, b'{}', 'application/json')

    def do_POST(self):
        n = int(self.headers.get('Content-Length', '0'))
        data = self.rfile.read(n)

        if self.path == '/load':
            if MODE == 'loadfail':
                self._send(500, '{"message":"模型文件损坏或显存不足"}'.encode(), 'application/json')
            else:
                self._send(200, b'{"status":"success"}', 'application/json')
            return

        if self.path == '/unload':
            print('[mock] unload body: %s' % data.decode('utf-8', 'replace'))
            self._send(200, b'{"status":"success","name":"BEN3"}', 'application/json')
            return

        if self.path != '/infer':
            self._send(404, b'{"message":"not found"}', 'application/json')
            return

        try:
            req = parse_request(data)
            image = req.get('image', b'')
            if req.get('name') != 'BEN3':
                raise ValueError('bad name')
            if not image:
                raise ValueError('empty image')
            fmt = struct.unpack('<H', image[0:2])[0]
            w, h = struct.unpack('<ii', image[18:26])
            bpp = struct.unpack('<H', image[28:30])[0]
            print('[mock] infer image: %dx%d %dbpp fmt=%d bytes=%d' % (w, h, bpp, fmt, len(image)))
            if fmt != 0x4D42 or bpp != 24:
                raise ValueError('bad bmp')
            open('mock_input.bmp', 'wb').write(image)
        except Exception as e:
            self._send(422, ('{"message":"%s"}' % str(e).replace('"', "'")).encode(),
                       'application/json')
            return

        alpha = b'\x00' * 100 if MODE == 'badalpha' else ALPHA_BYTES
        body = (b'\x82' + mp_str('status') + mp_str('success') +
                mp_str('alpha') + mp_bin(alpha))
        self._send(200, body, 'application/msgpack')


print('[mock] listening on %d' % PORT)
HTTPServer(('127.0.0.1', PORT), Handler).serve_forever()
