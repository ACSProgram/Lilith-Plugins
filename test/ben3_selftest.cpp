// 独立自测：不加载 CSP，直接跑 HTTP + MessagePack + BEN3，验证服务和配置是否可用。
// 用法：ben3_selftest.exe [host] [port] [modelPath]
#include "../plugin/ben3_core.h"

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
    SetLogPath(L"ben3_selftest.log");

    Ben3Config cfg;
    if (argc >= 2) cfg.host = Utf8ToWide(argv[1]);
    if (argc >= 3) cfg.port = atoi(argv[2]);
    if (argc >= 4) cfg.modelPath = Utf8ToWide(argv[3]);
    else cfg.modelPath = L"tests/resources/models/BEN3/ben3_fp32_opt.onnx";
    cfg.modelPathBase = L"server";
    cfg.autoLoad = true;
    cfg.timeoutMs = 30000;
    cfg.loadTimeoutMs = 180000;

    printf("host=%ls port=%d\n", cfg.host.c_str(), cfg.port);

    std::vector<uint8_t> rgb;
    MakeTestImage(rgb, 1024, 1024);

    std::vector<uint8_t> bmp = EncodeBmp24(rgb.data(), 1024, 1024);
    printf("bmp bytes=%zu\n", bmp.size());

    Ben3Status st = Ben3Status::Internal;
    std::wstring err;
    if (!EnsureBen3Loaded(cfg, L".", st, err)) {
        printf("ensure failed: %s\n%s\n",
               WideToUtf8(Ben3StatusText(st)).c_str(),
               WideToUtf8(err).c_str());
        return 2;
    }

    Ben3Result res;
    DWORD t0 = GetTickCount();
    st = Ben3Infer(cfg, bmp, res, err);
    DWORD ms = GetTickCount() - t0;

    if (st != Ben3Status::Ok) {
        printf("infer failed: %s\n%s\n",
               WideToUtf8(Ben3StatusText(st)).c_str(),
               WideToUtf8(err).c_str());
        return 3;
    }

    printf("infer ok: %dx%d, %u ms\n", res.width, res.height, (unsigned)ms);

    float center = res.alpha[(size_t)(res.height / 2) * res.width + res.width / 2];
    float corner = res.alpha[0];
    printf("alpha center=%.3f corner=%.3f\n", center, corner);

    FILE* f = fopen("selftest_alpha.pgm", "wb");
    if (f) {
        fprintf(f, "P5\n%d %d\n255\n", res.width, res.height);
        for (size_t i = 0; i < res.alpha.size(); i++) {
            int v = (int)std::lround(res.alpha[i] * 255.0f);
            v = (std::max)(0, (std::min)(255, v));
            fputc(v, f);
        }
        fclose(f);
    }

    if (center > 0.7f && corner < 0.2f) {
        printf("SELFTEST PASS\n");
        return 0;
    }

    printf("SELFTEST FAIL: unexpected alpha\n");
    return 4;
}
