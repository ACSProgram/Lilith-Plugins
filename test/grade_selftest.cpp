// LightGrade 离线自测：不启动 CSP，直接跑核心管线。
#include "grade_core.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#define NOMINMAX
#include <windows.h>
#include <algorithm>

static void PutBmp(const char* path, const uint8_t* rgba, int w, int h) {
    FILE* f = fopen(path, "wb");
    if (!f) return;
    int rowBytes = w * 3;
    int pad = (4 - (rowBytes % 4)) % 4;
    int dataSize = (rowBytes + pad) * h;
    uint8_t hdr[54] = {};
    hdr[0] = 'B'; hdr[1] = 'M';
    int fileSize = 54 + dataSize;
    memcpy(hdr + 2, &fileSize, 4);
    hdr[10] = 54; hdr[14] = 40;
    memcpy(hdr + 18, &w, 4);
    int negH = -h;
    memcpy(hdr + 22, &negH, 4);
    hdr[26] = 1; hdr[28] = 24;
    memcpy(hdr + 34, &dataSize, 4);
    fwrite(hdr, 1, 54, f);
    std::vector<uint8_t> row(rowBytes + pad, 0);
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            const uint8_t* p = rgba + ((size_t)y * w + x) * 4;
            row[x * 3 + 0] = p[2];
            row[x * 3 + 1] = p[1];
            row[x * 3 + 2] = p[0];
        }
        fwrite(row.data(), 1, row.size(), f);
    }
    fclose(f);
}

static float Lin(uint8_t v) {
    float x = (float)v / 255.f;
    if (x <= 0.04045f) return x / 12.92f;
    return std::pow((x + 0.055f) / 1.055f, 2.4f);
}

static float MeanY(const uint8_t* px, int w, int h, int x0, int x1) {
    double sum = 0.0;
    long long n = 0;
    for (int y = 0; y < h; y++)
        for (int x = x0; x < x1; x++) {
            const uint8_t* p = px + ((size_t)y * w + x) * 4;
            sum += 0.2126 * Lin(p[0]) + 0.7152 * Lin(p[1]) + 0.0722 * Lin(p[2]);
            n++;
        }
    return n ? (float)(sum / (double)n) : 0.f;
}

static float MeanChroma(const uint8_t* px, int w, int h) {
    double sum = 0.0;
    long long n = 0;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            const uint8_t* p = px + ((size_t)y * w + x) * 4;
            int mx = (int)std::max({ p[0], p[1], p[2] });
            int mn = (int)std::min({ p[0], p[1], p[2] });
            if (mx > 0) sum += (double)(mx - mn) / (double)mx;
            n++;
        }
    return n ? (float)(sum / (double)n) : 0.f;
}

static float StdY(const uint8_t* px, int w, int h) {
    double s = 0.0, s2 = 0.0;
    long long n = 0;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            const uint8_t* p = px + ((size_t)y * w + x) * 4;
            double v = 0.2126 * Lin(p[0]) + 0.7152 * Lin(p[1]) + 0.0722 * Lin(p[2]);
            s += v; s2 += v * v; n++;
        }
    if (!n) return 0.f;
    double m = s / n;
    double var = s2 / n - m * m;
    return var > 0 ? (float)std::sqrt(var) : 0.f;
}

static std::vector<uint8_t> MakeImage(int w, int h) {
    std::vector<uint8_t> px((size_t)w * h * 4, 255);
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            uint8_t* p = px.data() + ((size_t)y * w + x) * 4;
            if (x < w / 2) {
                int v = (int)((float)y / (float)h * 110.f); // 暗部渐变 0..110
                p[0] = p[1] = p[2] = (uint8_t)v;
            } else {
                int band = (y * 6) / h;
                switch (band) {
                    case 0: p[0] = 220; p[1] = 40;  p[2] = 40;  break;
                    case 1: p[0] = 230; p[1] = 130; p[2] = 30;  break;
                    case 2: p[0] = 230; p[1] = 210; p[2] = 60;  break;
                    case 3: p[0] = 40;  p[1] = 160; p[2] = 70;  break;
                    case 4: p[0] = 40;  p[1] = 90;  p[2] = 210; break;
                    default: p[0] = p[1] = p[2] = (uint8_t)((x - w / 2) * 255 / (w / 2)); break;
                }
            }
        }
    }
    return px;
}

static bool RunCase(const std::vector<uint8_t>& in, int w, int h,
                    const GradeParams& p, std::vector<uint8_t>& out, double* ms) {
    out = in;
    ULONGLONG t0 = GetTickCount64();
    std::string err;
    bool ok = GradeRgba8(out.data(), w, h, w * 4, p, &err);
    ULONGLONG t1 = GetTickCount64();
    if (ms) *ms = (double)(t1 - t0);
    if (!ok) printf("  grade failed: %s\n", err.c_str());
    return ok;
}

int main() {
    int w = 1200, h = 800;
    std::vector<uint8_t> src = MakeImage(w, h);
    PutBmp("build\\test_before.bmp", src.data(), w, h);

    std::vector<uint8_t> out;
    int fails = 0;

    // 1) 默认参数 = 原图
    {
        GradeParams p;
        double ms = 0;
        RunCase(src, w, h, p, out, &ms);
        int diff = 0;
        for (size_t i = 0; i < src.size(); i++) if (src[i] != out[i]) diff++;
        printf("[identity] diff bytes=%d (expect 0)\n", diff);
        if (diff != 0) fails++;
    }

    // 2) 曝光 +1EV ≈ 2 倍线性亮度
    {
        GradeParams p; p.exposure = 1.0f;
        double ms = 0;
        RunCase(src, w, h, p, out, &ms);
        float y0 = MeanY(src.data(), w, h, 0, w / 2);
        float y1 = MeanY(out.data(), w, h, 0, w / 2);
        float ratio = y0 > 1e-6f ? y1 / y0 : 0.f;
        printf("[exposure +1] Y %.5f -> %.5f (x%.2f), %.1f ms\n", y0, y1, ratio, ms);
        if (ratio < 1.7f || ratio > 2.3f) fails++;
    }

    // 3) 阴影 +100：暗部抬升，亮部基本不动
    {
        GradeParams p; p.shadows = 100.0f;
        double ms = 0;
        RunCase(src, w, h, p, out, &ms);
        float d0 = MeanY(src.data(), w, h, 0, w / 2);
        float d1 = MeanY(out.data(), w, h, 0, w / 2);
        float b0 = MeanY(src.data(), w, h, w / 2, w);
        float b1 = MeanY(out.data(), w, h, w / 2, w);
        printf("[shadows +100] dark %.5f -> %.5f (x%.2f), bright %.5f -> %.5f (x%.2f), %.1f ms\n",
               d0, d1, d0 > 1e-6f ? d1 / d0 : 0.f, b0, b1, b0 > 1e-6f ? b1 / b0 : 0.f, ms);
        if (d1 < d0 * 1.3f) fails++;
        if (b1 > b0 * 1.10f) fails++;
    }

    // 4) 高光 -100：亮部压暗
    {
        GradeParams p; p.highlights = -100.0f;
        double ms = 0;
        RunCase(src, w, h, p, out, &ms);
        float b0 = MeanY(src.data(), w, h, w / 2, w);
        float b1 = MeanY(out.data(), w, h, w / 2, w);
        printf("[highlights -100] bright %.5f -> %.5f (x%.2f), %.1f ms\n",
               b0, b1, b0 > 1e-6f ? b1 / b0 : 0.f, ms);
        if (b1 > b0 * 0.95f) fails++;
    }

    // 5) 饱和度 -100：几乎去色
    {
        GradeParams p; p.saturation = -100.0f;
        double ms = 0;
        RunCase(src, w, h, p, out, &ms);
        float c0 = MeanChroma(src.data(), w, h);
        float c1 = MeanChroma(out.data(), w, h);
        printf("[saturation -100] chroma %.4f -> %.4f, %.1f ms\n", c0, c1, ms);
        if (c1 > 0.02f) fails++;
    }

    // 6) 去朦胧：先加一层雾，再验证对比度回升
    {
        std::vector<uint8_t> hazy = src;
        for (size_t i = 0; i < hazy.size(); i += 4) {
            for (int c = 0; c < 3; c++)
                hazy[i + c] = (uint8_t)((int)hazy[i + c] * 65 / 100 + 200 * 35 / 100);
        }
        GradeParams p; p.dehaze = 100.0f;
        double ms = 0;
        RunCase(hazy, w, h, p, out, &ms);
        float s0 = StdY(hazy.data(), w, h);
        float s1 = StdY(out.data(), w, h);
        float m0 = MeanY(hazy.data(), w, h, 0, w);
        float m1 = MeanY(out.data(), w, h, 0, w);
        printf("[dehaze +100 on haze] std %.5f -> %.5f, Y %.4f -> %.4f, %.1f ms\n", s0, s1, m0, m1, ms);
        if (s1 < s0 * 1.05f) fails++;
        if (m1 > m0 * 0.9f) fails++;
    }

    // 7) 曲线单调性
    {
        float g[3] = { 1.f, 1.f, 1.f };
        GradeDebugWbGains(11.f, 0.f, g);
        printf("[wb +11] gains %.4f %.4f %.4f\n", g[0], g[1], g[2]);
        GradeDebugWbGains(-100.f, 0.f, g);
        printf("[wb -100] gains %.4f %.4f %.4f\n", g[0], g[1], g[2]);
        GradeDebugWbGains(0.f, 100.f, g);
        printf("[tint +100] gains %.4f %.4f %.4f\n", g[0], g[1], g[2]);
    }

    {
        std::string err;
        if (!GradeCurveSelfCheck(&err)) {
            printf("[curve] FAILED: %s\n", err.c_str());
            fails++;
        } else {
            printf("[curve] monotonic ok\n");
        }
    }

    // 8) 组合参数 + 出图
    {
        GradeParams p;
        p.profile = 0;
        p.temp = 11.f; p.tint = 0.f;
        p.exposure = -0.11f; p.contrast = 6.f;
        p.highlights = 0.f; p.shadows = 22.f;
        p.whites = -7.f; p.blacks = -5.f;
        p.texture = 0.f; p.clarity = 0.f; p.dehaze = 0.f;
        p.vibrance = 11.f; p.saturation = -1.f;
        double ms = 0;
        RunCase(src, w, h, p, out, &ms);
        printf("[preset] screenshot params, %.1f ms\n", ms);
    }

    PutBmp("build\\test_after.bmp", out.data(), w, h);
    printf(fails ? "FAILED (%d)\n" : "ALL OK\n", fails);
    return fails ? 1 : 0;
}
