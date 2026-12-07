// LightGrade 核心：与 CSP SDK 无关的调色管线，纯 RGBA8 输入输出。
// 目标：在 sRGB 8bit 图上模拟 Lightroom Basic 面板的手感。
// 关键：线性光计算 + log 亮度域的 base/detail 局部影调。
#pragma once

#include <cstdint>
#include <string>

struct GradeParams {
    float brightness = 0.0f; // -100..100，中间调亮度，向两端渐弱
    float contrast = 0.0f;   // -100..100
    float exposure = 0.0f;  // EV, -5..5
    float highlights = 0.0f;
    float shadows = 0.0f;
    float whites = 0.0f;
    float blacks = 0.0f;
    float temp = 0.0f;      // -100..100，右暖左冷
    float tint = 0.0f;      // -100..100，右洋红左绿
    float saturation = 0.0f;
    float vibrance = 0.0f;
    float texture = 0.0f;
    float clarity = 0.0f;
    float dehaze = 0.0f;
};

using GradeProgressCallback = bool (*)(int done, int total, void* context);
constexpr int kGradeRowsPerChunk = 256;

// 原地处理 RGBA8（alpha 不动）。
// strideBytes 为一行字节数，必须 >= width*4。
// origin 用于保证分块抖动相位与整图一致。allowParallel 控制行并行，关闭比值查表用于自测参考。
bool GradeRgba8(uint8_t* pixels, int width, int height, int strideBytes,
                const GradeParams& params, std::string* error,
                GradeProgressCallback progress = nullptr, void* progressContext = nullptr,
                int originX = 0, int originY = 0, bool allowParallel = true,
                bool useToneRatioTable = true);

// 给离线自测用：检查色调曲线在极端参数下仍然单调。
bool GradeCurveSelfCheck(std::string* error);

// 给离线自测用：查看当前白平衡的通道增益。
void GradeDebugWbGains(float temp, float tint, float outGains[3]);
