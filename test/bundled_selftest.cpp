// 打包版自测：启动 dist 里的 OnnxRuntimeEngine，加载 dist/model，推理一次后停掉。
// 用法：bundled_selftest.exe [distDir]
#include "../bundled/plugin/ben3_core.h"
#include "../bundled/plugin/server_process.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

static void MakeTestImage(std::vector<uint8_t>& rgb, int w, int h) {
    rgb.assign((size_t)w * h * 3, 255);
    int cx = w / 2, cy = h / 2;
    int r = (std::min)(w, h) / 3;
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            int dx = x - cx, dy = y - cy;
            if (dx * dx + dy * dy <= r * r) {
                size_t i = ((size_t)y * w + x) * 3;
                rgb[i + 0] = 20;
                rgb[i + 1] = 20;
                rgb[i + 2] = 20;
            }
        }
    }
}

int main(int argc, char** argv) {
    SetLogPath(L"bundled_selftest.log");

    std::wstring dist = L"F:\\Programs\\ClipStudioPaint\\Plugins\\Ben3Cutout\\dist";
    if (argc >= 2) dist = Utf8ToWide(argv[1]);

    Ben3Config cfg;
    cfg.autoLoad = true;
    cfg.timeoutMs = 30000;
    cfg.loadTimeoutMs = 180000;

    BundledServer srv;
    std::wstring err;
    if (!StartBundledServer(dist, srv, cfg, err)) {
        printf("start failed: %s\n", WideToUtf8(err).c_str());
        return 2;
    }
    printf("server pid=%lu port=%d\n", (unsigned long)srv.pid, srv.port);

    Ben3Status st = Ben3Status::Internal;
    if (!EnsureBen3Loaded(cfg, dist, st, err)) {
        printf("load failed: %s\n%s\n", WideToUtf8(Ben3StatusText(st)).c_str(),
               WideToUtf8(err).c_str());
        StopBundledServer(srv);
        return 3;
    }

    std::vector<uint8_t> rgb;
    MakeTestImage(rgb, 1024, 1024);
    std::vector<uint8_t> bmp = EncodeBmp24(rgb.data(), 1024, 1024);

    Ben3Result res;
    st = Ben3Infer(cfg, bmp, res, err);
    if (st != Ben3Status::Ok) {
        printf("infer failed: %s\n%s\n", WideToUtf8(Ben3StatusText(st)).c_str(),
               WideToUtf8(err).c_str());
        StopBundledServer(srv);
        return 4;
    }

    float center = res.alpha[(size_t)(res.height / 2) * res.width + res.width / 2];
    float corner = res.alpha[0];
    printf("infer ok: %dx%d center=%.3f corner=%.3f\n", res.width, res.height, center, corner);

    StopBundledServer(srv);
    printf("server stopped, running=%d\n", IsBundledServerRunning(srv) ? 1 : 0);

    if (center > 0.7f && corner < 0.2f) {
        printf("BUNDLED SELFTEST PASS\n");
        return 0;
    }
    printf("BUNDLED SELFTEST FAIL: unexpected alpha\n");
    return 5;
}
