// MixGrade 核心：6 个固定色相带的 HSL 调整。
#pragma once

#include <cstdint>
#include <string>

struct MixerParams {
    static const int kBandCount = 6;

    // 每个色相带三条曲线控制值，范围约定 -100..100。
    float hue[kBandCount] = {};
    float sat[kBandCount] = {};
    float lum[kBandCount] = {};

    bool IsNeutral() const;
};

// 就地对 RGBA8 像素做混色器处理。stride 单位为字节。
// originX/originY 是缓冲区左上角在整图里的坐标，用于抖动。
bool MixerApplyRgba8(uint8_t* rgba, int width, int height, int stride,
                     const MixerParams& params, std::string* err,
                     int originX = 0, int originY = 0);
