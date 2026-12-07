#include "mixgrade_core.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace {

constexpr float kPi = 3.14159265358979323846f;
constexpr float kMaxHueDegrees = 30.0f;   // 色相滑块 ±100 对应的最大偏移
constexpr float kMaxEv = 1.5f;            // 明度滑块 ±100 对应的曝光增益
constexpr float kSatGateLo = 0.02f;
constexpr float kSatGateHi = 0.12f;

struct SrgbTables {
    float decode[1025];
    float encode[4097];

    SrgbTables() {
        for (int i = 0; i <= 1024; i++) {
            float x = (float)i / 1024.0f;
            decode[i] = x <= 0.04045f ? x / 12.92f : std::pow((x + 0.055f) / 1.055f, 2.4f);
        }
        for (int i = 0; i <= 4096; i++) {
            float x = (float)i / 4096.0f;
            encode[i] = x <= 0.0031308f ? x * 12.92f : 1.055f * std::pow(x, 1.0f / 2.4f) - 0.055f;
        }
    }
};

const SrgbTables& Tables() {
    static SrgbTables tables;
    return tables;
}

float Clamp01(float v) {
    return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v);
}

float SmoothStep(float lo, float hi, float v) {
    if (v <= lo) return 0.0f;
    if (v >= hi) return 1.0f;
    float t = (v - lo) / (hi - lo);
    return t * t * (3.0f - 2.0f * t);
}

float DecodeGamma(float v) {
    const SrgbTables& t = Tables();
    float f = Clamp01(v) * 1024.0f;
    int i = (int)f;
    if (i >= 1024) return t.decode[1024];
    float a = f - (float)i;
    return t.decode[i] * (1.0f - a) + t.decode[i + 1] * a;
}

float EncodeGamma(float v) {
    const SrgbTables& t = Tables();
    float f = Clamp01(v) * 4096.0f;
    int i = (int)f;
    if (i >= 4096) return t.encode[4096];
    float a = f - (float)i;
    return t.encode[i] * (1.0f - a) + t.encode[i + 1] * a;
}

// RGB(0..1, gamma sRGB) -> HSL。灰色返回 S=0。
void RgbToHsl(float r, float g, float b, float* h, float* s, float* l) {
    float mx = (std::max)({ r, g, b });
    float mn = (std::min)({ r, g, b });
    float lv = (mx + mn) * 0.5f;
    float d = mx - mn;
    float sv = 0.0f;
    float hv = 0.0f;
    if (d > 1e-6f) {
        float denom = 1.0f - std::fabs(2.0f * lv - 1.0f);
        sv = denom > 1e-6f ? Clamp01(d / denom) : 0.0f;
        if (mx == r) hv = 60.0f * std::fmod((g - b) / d, 6.0f);
        else if (mx == g) hv = 60.0f * ((b - r) / d + 2.0f);
        else hv = 60.0f * ((r - g) / d + 4.0f);
        if (hv < 0.0f) hv += 360.0f;
    }
    *h = hv;
    *s = sv;
    *l = lv;
}

// HSL -> RGB(0..1, gamma sRGB)。
void HslToRgb(float h, float s, float l, float* r, float* g, float* b) {
    h = std::fmod(h, 360.0f);
    if (h < 0.0f) h += 360.0f;
    s = Clamp01(s);
    l = Clamp01(l);

    float c = (1.0f - std::fabs(2.0f * l - 1.0f)) * s;
    float hp = h / 60.0f;
    float x = c * (1.0f - std::fabs(std::fmod(hp, 2.0f) - 1.0f));
    float m = l - c * 0.5f;
    float rr = 0.0f, gg = 0.0f, bb = 0.0f;
    if (hp < 1.0f)      { rr = c; gg = x; }
    else if (hp < 2.0f) { rr = x; gg = c; }
    else if (hp < 3.0f) { gg = c; bb = x; }
    else if (hp < 4.0f) { gg = x; bb = c; }
    else if (hp < 5.0f) { rr = x; bb = c; }
    else                { rr = c; bb = x; }
    *r = rr + m;
    *g = gg + m;
    *b = bb + m;
}

// 线性光下的保色相压回：以亮度为中心缩小色度，直到落回 [0,1]。
void GamutMapLinear(float* r, float* g, float* b) {
    if (*r >= 0.0f && *r <= 1.0f && *g >= 0.0f && *g <= 1.0f && *b >= 0.0f && *b <= 1.0f)
        return;

    float y = 0.2126f * (*r) + 0.7152f * (*g) + 0.0722f * (*b);
    y = Clamp01(y);
    float scale = 1.0f;
    for (int i = 0; i < 8; i++) {
        *r = y + (*r - y) * scale;
        *g = y + (*g - y) * scale;
        *b = y + (*b - y) * scale;
        if (*r >= 0.0f && *r <= 1.0f && *g >= 0.0f && *g <= 1.0f && *b >= 0.0f && *b <= 1.0f)
            return;
        scale *= 0.75f;
    }
    *r = Clamp01(*r);
    *g = Clamp01(*g);
    *b = Clamp01(*b);
}

// 4x4 Bayer，幅度约 ±0.5/255。
const float kBayer[4][4] = {
    { -0.5f,  0.0f, -0.375f,  0.125f },
    {  0.25f, -0.25f,  0.375f, -0.125f },
    { -0.3125f, 0.1875f, -0.4375f, 0.0625f },
    {  0.4375f, -0.0625f, 0.3125f, -0.1875f }
};

inline uint8_t ToByteDithered(float v, int x, int y) {
    float d = kBayer[y & 3][x & 3] / 255.0f;
    float out = Clamp01(v + d) * 255.0f;
    return (uint8_t)(out + 0.5f);
}

} // namespace

bool MixerParams::IsNeutral() const {
    for (int i = 0; i < kBandCount; i++) {
        if (std::fabs(hue[i]) > 0.01f) return false;
        if (std::fabs(sat[i]) > 0.01f) return false;
        if (std::fabs(lum[i]) > 0.01f) return false;
    }
    return true;
}

bool MixerApplyRgba8(uint8_t* rgba, int width, int height, int stride,
                     const MixerParams& params, std::string* err,
                     int originX, int originY) {
    if (!rgba || width <= 0 || height <= 0 || stride < width * 4) {
        if (err) *err = "invalid image buffer";
        return false;
    }
    if (params.IsNeutral()) return true;

    for (int y = 0; y < height; y++) {
        uint8_t* row = rgba + (size_t)y * (size_t)stride;
        for (int x = 0; x < width; x++) {
            uint8_t* p = row + (size_t)x * 4u;
            float r = (float)p[0] / 255.0f;
            float g = (float)p[1] / 255.0f;
            float b = (float)p[2] / 255.0f;

            float h = 0.0f, s = 0.0f, l = 0.0f;
            RgbToHsl(r, g, b, &h, &s, &l);

            float gate = SmoothStep(kSatGateLo, kSatGateHi, s);

            int band = (int)(h / 60.0f);
            if (band < 0) band = 0;
            band %= MixerParams::kBandCount;
            int next = (band + 1) % MixerParams::kBandCount;
            float t = (h - (float)band * 60.0f) / 60.0f;
            t = t < 0.0f ? 0.0f : (t > 1.0f ? 1.0f : t);
            float w0 = std::cos(kPi * t * 0.5f);
            w0 *= w0;
            float w1 = std::sin(kPi * t * 0.5f);
            w1 *= w1;

            float hueSlider = w0 * params.hue[band] + w1 * params.hue[next];
            float satSlider = w0 * params.sat[band] + w1 * params.sat[next];
            float lumSlider = w0 * params.lum[band] + w1 * params.lum[next];

            float dh = hueSlider / 100.0f * kMaxHueDegrees * gate;
            float satFactor = 1.0f + satSlider / 100.0f * gate;
            float ev = lumSlider / 100.0f * kMaxEv * gate;

            h += dh;
            s = Clamp01(s * satFactor);

            HslToRgb(h, s, l, &r, &g, &b);

            // 明度在线性光里做等比增益，避免 HSL 的 L 把颜色洗淡。
            float gain = std::pow(2.0f, ev);
            float lr = DecodeGamma(r) * gain;
            float lg = DecodeGamma(g) * gain;
            float lb = DecodeGamma(b) * gain;
            GamutMapLinear(&lr, &lg, &lb);

            p[0] = ToByteDithered(EncodeGamma(lr), x + originX, y + originY);
            p[1] = ToByteDithered(EncodeGamma(lg), x + originX, y + originY);
            p[2] = ToByteDithered(EncodeGamma(lb), x + originX, y + originY);
        }
    }
    return true;
}
