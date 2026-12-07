// MixGrade 离线自测：恒等、6 带寻址、色相/饱和度/明度基本响应。
#include "mixgrade_core.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

static int g_fail = 0;

static void Expect(bool cond, const char* what) {
    if (!cond) {
        std::printf("FAIL: %s\n", what);
        g_fail++;
    } else {
        std::printf("ok: %s\n", what);
    }
}

static void SetPixel(uint8_t* p, uint8_t r, uint8_t g, uint8_t b) {
    p[0] = r; p[1] = g; p[2] = b; p[3] = 255;
}

static float HueOf(const uint8_t* p) {
    float r = p[0] / 255.0f, g = p[1] / 255.0f, b = p[2] / 255.0f;
    float mx = std::max({ r, g, b }), mn = std::min({ r, g, b });
    float d = mx - mn;
    if (d < 1e-4f) return 0.0f;
    float h;
    if (mx == r) h = 60.0f * std::fmod((g - b) / d, 6.0f);
    else if (mx == g) h = 60.0f * ((b - r) / d + 2.0f);
    else h = 60.0f * ((r - g) / d + 4.0f);
    if (h < 0) h += 360.0f;
    return h;
}

int main() {
    MixerParams p{};
    Expect(p.IsNeutral(), "default params are neutral");

    p.hue[0] = 12.0f;
    Expect(!p.IsNeutral(), "hue change breaks neutral");

    p = MixerParams{};
    p.sat[MixerParams::kBandCount - 1] = -5.0f;
    Expect(!p.IsNeutral(), "last band saturation breaks neutral");

    std::vector<uint8_t> px(4 * 4 * 4, 0);
    for (int i = 0; i < 4 * 4; i++) SetPixel(&px[i * 4], 10, 20, 30);
    std::vector<uint8_t> before = px;
    std::string err;
    MixerParams neutral{};
    Expect(MixerApplyRgba8(px.data(), 4, 4, 16, neutral, &err), "identity apply succeeds");
    Expect(std::memcmp(px.data(), before.data(), px.size()) == 0, "identity leaves pixels unchanged");

    Expect(!MixerApplyRgba8(nullptr, 4, 4, 16, neutral, &err), "null buffer rejected");
    Expect(!MixerApplyRgba8(px.data(), 4, 4, 8, neutral, &err), "short stride rejected");

    // 色相：纯红 +100 应往橙方向移动约 30°。
    uint8_t red[4] = { 255, 0, 0, 255 };
    p = MixerParams{};
    p.hue[0] = 100.0f;
    Expect(MixerApplyRgba8(red, 1, 1, 4, p, &err), "red hue shift applies");
    Expect(HueOf(red) > 20.0f && HueOf(red) < 40.0f, "red +100 lands near 30 degrees");
    Expect(red[0] > 200 && red[1] > 90 && red[2] < 40, "red +100 becomes orange");

    // 饱和度：纯红 -100 应去色。
    uint8_t red2[4] = { 255, 0, 0, 255 };
    p = MixerParams{};
    p.sat[0] = -100.0f;
    Expect(MixerApplyRgba8(red2, 1, 1, 4, p, &err), "red desaturate applies");
    int mn = std::min({ red2[0], red2[1], red2[2] });
    int mx = std::max({ red2[0], red2[1], red2[2] });
    Expect(mx - mn <= 2, "red -100 becomes neutral");

    // 明度：中红 +100 应提亮。
    uint8_t mid[4] = { 128, 0, 0, 255 };
    uint8_t mid0[4] = { 128, 0, 0, 255 };
    p = MixerParams{};
    p.lum[0] = 100.0f;
    Expect(MixerApplyRgba8(mid, 1, 1, 4, p, &err), "red luminance applies");
    Expect(mid[0] > mid0[0], "red +100 luminance brightens");

    // 6 个带都能独立命中：绿 +100 提饱和不应影响红。
    uint8_t green[4] = { 0, 255, 0, 255 };
    p = MixerParams{};
    p.sat[2] = 100.0f;
    Expect(MixerApplyRgba8(green, 1, 1, 4, p, &err), "green sat applies");
    Expect(green[0] < 5 && green[1] > 250, "green stays green");

    // 分块一致性：同一张图整体处理与按 64×64 分块处理（各自带绝对原点）必须逐字节相同。
    // 整幅 256×256 会走多线程，单块 4096 像素只走单线程，这条同时验证线程化不改变结果。
    {
        const int W = 256, H = 256, T = 64;
        std::vector<uint8_t> whole((size_t)W * H * 4, 255);
        for (int y = 0; y < H; y++) {
            for (int x = 0; x < W; x++) {
                uint8_t* q = &whole[((size_t)y * W + x) * 4];
                SetPixel(q, (uint8_t)(x * 255 / (W - 1)), (uint8_t)(y * 255 / (H - 1)),
                         (uint8_t)((x + y) * 255 / (W + H - 2)));
            }
        }
        std::vector<uint8_t> tiled = whole;

        MixerParams bp{};
        bp.hue[0] = 40.0f; bp.hue[2] = -30.0f;
        bp.sat[1] = 60.0f; bp.sat[4] = -50.0f;
        bp.lum[3] = 25.0f; bp.lum[5] = -20.0f;

        Expect(MixerApplyRgba8(whole.data(), W, H, W * 4, bp, &err), "whole-image apply succeeds");
        bool tiledOk = true;
        for (int by = 0; by < H && tiledOk; by += T) {
            for (int bx = 0; bx < W && tiledOk; bx += T) {
                uint8_t* tile = &tiled[((size_t)by * W + bx) * 4];
                tiledOk = MixerApplyRgba8(tile, T, T, W * 4, bp, &err, bx, by);
            }
        }
        Expect(tiledOk, "tiled apply succeeds");
        Expect(std::memcmp(whole.data(), tiled.data(), whole.size()) == 0,
               "tiled apply matches whole-image result");
    }

    if (g_fail) {
        std::printf("%d failure(s)\n", g_fail);
        return 1;
    }
    std::printf("all checks passed\n");
    return 0;
}
