// .cube LUT 解析与 8-bit RGBA 应用
#ifndef LUT_GRADE_CUBE_H
#define LUT_GRADE_CUBE_H

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace lutgrade {

// .cube 文件。支持 LUT_3D_SIZE / LUT_1D_SIZE、DOMAIN_MIN / DOMAIN_MAX。
struct CubeLut {
    bool is3D = false;
    int size = 0;
    float domainMin[3] = {0.f, 0.f, 0.f};
    float domainMax[3] = {1.f, 1.f, 1.f};
    // 3D: data[((b*size + g)*size + r)*3 + ch]
    // 1D: data[i*3 + ch]
    std::vector<float> data;
    std::string title;

    bool Parse(const char* text, size_t len, std::string* err);
    bool LoadFile(const std::wstring& path, std::string* err);
    std::string Summary() const;
};

// 把 LUT 预处理成 256 级查找表，然后按像素应用。
class LutApplier {
public:
    bool Prepare(const CubeLut& lut, std::string* err);

    // rgba: 4 字节/像素，连续存储；只改 RGB，alpha 原样保留。
    // strength01: 0..1。gray=true 时只读写第一个通道，按亮度取 LUT 结果。
    void ApplyRgba8(uint8_t* rgba, int width, int height, int stride,
                    float strength01, bool gray) const;

    bool valid() const { return ready_; }
    const std::string& summary() const { return summary_; }

private:
    bool ready_ = false;
    bool is3D_ = false;
    int size_ = 0;
    float dmin_[3] = {0.f, 0.f, 0.f};
    float dmax_[3] = {1.f, 1.f, 1.f};
    // 3D: 256^3 * 3，索引 ((r*256 + g)*256 + b)*3
    std::vector<uint8_t> table3d_;
    uint8_t table1d_[3][256] = {};
    mutable uint8_t mixTable_[256 * 256] = {};
    mutable float mixStrength_ = -1.f;
    // 输入 0..255 对应的网格坐标 [0, size-1]（逐通道，域可能不同）
    float grid_[3][256] = {};
    // 3D 表分配失败时的直算回退
    std::vector<float> raw_;
    std::string summary_;

    void Build3D(const CubeLut& lut);
};

}  // namespace lutgrade

#endif
