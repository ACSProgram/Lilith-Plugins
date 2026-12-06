#include "lut_cube.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <exception>

namespace lutgrade {

namespace {

const size_t kMaxCubeFileBytes = 64u * 1024u * 1024u;
const int kMax3DSize = 129;
const int kMax1DSize = 65536;

std::string Trim(const std::string& s) {
    size_t b = 0, e = s.size();
    while (b < e && (s[b] == ' ' || s[b] == '\t' || s[b] == '\r' || s[b] == '\n')) b++;
    while (e > b && (s[e - 1] == ' ' || s[e - 1] == '\t' || s[e - 1] == '\r' || s[e - 1] == '\n')) e--;
    return s.substr(b, e - b);
}

std::string Upper(std::string s) {
    for (char& c : s) {
        if (c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A');
    }
    return s;
}

bool ParseDouble(const char* b, const char* e, float* out) {
    while (b < e && (*b == ' ' || *b == '\t')) b++;
    while (e > b && (*(e - 1) == ' ' || *(e - 1) == '\t' || *(e - 1) == '\r')) e--;
    if (b >= e) return false;
    double v = 0.0;
    auto r = std::from_chars(b, e, v);
    if (r.ec != std::errc() || r.ptr != e) return false;
    if (!std::isfinite(v)) return false;
    *out = (float)v;
    return true;
}

bool ParseInt(const char* b, const char* e, int* out) {
    while (b < e && (*b == ' ' || *b == '\t')) b++;
    while (e > b && (*(e - 1) == ' ' || *(e - 1) == '\t' || *(e - 1) == '\r')) e--;
    if (b >= e) return false;
    int v = 0;
    auto r = std::from_chars(b, e, v);
    if (r.ec != std::errc() || r.ptr != e) return false;
    *out = v;
    return true;
}

// 按空白切分，最多取 n 个 token
int SplitTokens(const std::string& line, std::string* tokens, int maxTokens) {
    int n = 0;
    size_t i = 0;
    while (i < line.size() && n < maxTokens) {
        while (i < line.size() && (line[i] == ' ' || line[i] == '\t')) i++;
        if (i >= line.size()) break;
        size_t j = i;
        while (j < line.size() && line[j] != ' ' && line[j] != '\t') j++;
        tokens[n++] = line.substr(i, j - i);
        i = j;
    }
    return n;
}

inline int ClampByte(float v) {
    if (!(v >= 0.f)) return 0;  // 同时吃掉 NaN
    if (v > 255.f) return 255;
    return (int)(v + 0.5f);
}

// r,g,b 为网格坐标 [0, size-1]
inline void TetraSample(const float* d, int n, float r, float g, float b, float out[3]) {
    int i = (int)r, j = (int)g, k = (int)b;
    if (i < 0) i = 0;
    if (j < 0) j = 0;
    if (k < 0) k = 0;
    if (i > n - 2) i = n - 2;
    if (j > n - 2) j = n - 2;
    if (k > n - 2) k = n - 2;
    float fr = r - (float)i, fg = g - (float)j, fb = b - (float)k;
    if (fr < 0.f) fr = 0.f;
    if (fg < 0.f) fg = 0.f;
    if (fb < 0.f) fb = 0.f;
    if (fr > 1.f) fr = 1.f;
    if (fg > 1.f) fg = 1.f;
    if (fb > 1.f) fb = 1.f;

    auto idx = [n](int ri, int gi, int bi) -> size_t {
        return ((size_t)bi * (size_t)n + (size_t)gi) * (size_t)n * 3u + (size_t)ri * 3u;
    };

    size_t c0 = 0, c1 = 0, c2 = 0, c3 = 0;
    float w0 = 0.f, w1 = 0.f, w2 = 0.f, w3 = 0.f;
    if (fr >= fg) {
        if (fg >= fb) {  // r >= g >= b
            c0 = idx(i, j, k); c1 = idx(i + 1, j, k); c2 = idx(i + 1, j + 1, k); c3 = idx(i + 1, j + 1, k + 1);
            w0 = 1.f - fr; w1 = fr - fg; w2 = fg - fb; w3 = fb;
        } else if (fr >= fb) {  // r >= b >= g
            c0 = idx(i, j, k); c1 = idx(i + 1, j, k); c2 = idx(i + 1, j, k + 1); c3 = idx(i + 1, j + 1, k + 1);
            w0 = 1.f - fr; w1 = fr - fb; w2 = fb - fg; w3 = fg;
        } else {  // b >= r >= g
            c0 = idx(i, j, k); c1 = idx(i, j, k + 1); c2 = idx(i + 1, j, k + 1); c3 = idx(i + 1, j + 1, k + 1);
            w0 = 1.f - fb; w1 = fb - fr; w2 = fr - fg; w3 = fg;
        }
    } else {
        if (fb >= fg) {  // b >= g >= r
            c0 = idx(i, j, k); c1 = idx(i, j, k + 1); c2 = idx(i, j + 1, k + 1); c3 = idx(i + 1, j + 1, k + 1);
            w0 = 1.f - fb; w1 = fb - fg; w2 = fg - fr; w3 = fr;
        } else if (fb >= fr) {  // g >= b >= r
            c0 = idx(i, j, k); c1 = idx(i, j + 1, k); c2 = idx(i, j + 1, k + 1); c3 = idx(i + 1, j + 1, k + 1);
            w0 = 1.f - fg; w1 = fg - fb; w2 = fb - fr; w3 = fr;
        } else {  // g >= r >= b
            c0 = idx(i, j, k); c1 = idx(i, j + 1, k); c2 = idx(i + 1, j + 1, k); c3 = idx(i + 1, j + 1, k + 1);
            w0 = 1.f - fg; w1 = fg - fr; w2 = fr - fb; w3 = fb;
        }
    }

    for (int ch = 0; ch < 3; ch++) {
        out[ch] = w0 * d[c0 + ch] + w1 * d[c1 + ch] + w2 * d[c2 + ch] + w3 * d[c3 + ch];
    }
}

}  // namespace

std::string CubeLut::Summary() const {
    char buf[96];
    if (is3D) {
        std::snprintf(buf, sizeof(buf), "3D LUT %d^3", size);
    } else {
        std::snprintf(buf, sizeof(buf), "1D LUT %d", size);
    }
    return std::string(buf);
}

bool CubeLut::Parse(const char* text, size_t len, std::string* err) {
    is3D = false;
    size = 0;
    data.clear();
    title.clear();
    domainMin[0] = domainMin[1] = domainMin[2] = 0.f;
    domainMax[0] = domainMax[1] = domainMax[2] = 1.f;

    bool got1D = false, got3D = false;
    bool gotDomainMin = false, gotDomainMax = false;
    int declared = 0;
    size_t lineNo = 0;

    size_t pos = 0;
    // UTF-8 BOM
    if (len >= 3 && (unsigned char)text[0] == 0xEF && (unsigned char)text[1] == 0xBB &&
        (unsigned char)text[2] == 0xBF) {
        pos = 3;
    }

    while (pos < len) {
        size_t end = pos;
        while (end < len && text[end] != '\n') end++;
        std::string line(text + pos, end - pos);
        pos = (end < len) ? end + 1 : len;
        lineNo++;

        std::string t = Trim(line);
        if (t.empty() || t[0] == '#') continue;

        std::string tokens[4];
        int nt = SplitTokens(t, tokens, 4);
        if (nt <= 0) continue;

        std::string key = Upper(tokens[0]);
        if (key == "TITLE") {
            size_t sp = t.find_first_of(" \t");
            std::string rest = (sp == std::string::npos) ? std::string() : Trim(t.substr(sp));
            if (rest.size() >= 2 && rest.front() == '"' && rest.back() == '"')
                rest = rest.substr(1, rest.size() - 2);
            title = rest;
            continue;
        }
        if (key == "LUT_1D_SIZE") {
            if (got3D || got1D) { if (err) *err = "重复或冲突的 LUT 尺寸声明"; return false; }
            if (nt < 2 || !ParseInt(tokens[1].data(), tokens[1].data() + tokens[1].size(), &declared) ||
                declared < 2 || declared > kMax1DSize) { if (err) *err = "LUT_1D_SIZE 无效"; return false; }
            got1D = true;
            continue;
        }
        if (key == "LUT_3D_SIZE") {
            if (got3D || got1D) { if (err) *err = "重复或冲突的 LUT 尺寸声明"; return false; }
            if (nt < 2 || !ParseInt(tokens[1].data(), tokens[1].data() + tokens[1].size(), &declared) ||
                declared < 2 || declared > kMax3DSize) { if (err) *err = "LUT_3D_SIZE 无效"; return false; }
            got3D = true;
            continue;
        }
        if (key == "DOMAIN_MIN" || key == "DOMAIN_MAX") {
            float v[3];
            for (int c = 0; c < 3; c++) {
                if (nt < c + 2 || !ParseDouble(tokens[c + 1].data(), tokens[c + 1].data() + tokens[c + 1].size(), &v[c])) {
                    if (err) *err = key + " 需要 3 个数值";
                    return false;
                }
            }
            if (key == "DOMAIN_MIN") {
                for (int c = 0; c < 3; c++) domainMin[c] = v[c];
                gotDomainMin = true;
            } else {
                for (int c = 0; c < 3; c++) domainMax[c] = v[c];
                gotDomainMax = true;
            }
            continue;
        }
        if (key == "LUT_3D_INPUT_RANGE" || key == "LUT_1D_INPUT_RANGE") {
            float lo = 0.f, hi = 1.f;
            if (nt >= 3) {
                if (!ParseDouble(tokens[1].data(), tokens[1].data() + tokens[1].size(), &lo) ||
                    !ParseDouble(tokens[2].data(), tokens[2].data() + tokens[2].size(), &hi)) {
                    if (err) *err = key + " 需要 2 个数值";
                    return false;
                }
            } else if (nt == 2) {
                if (!ParseDouble(tokens[1].data(), tokens[1].data() + tokens[1].size(), &lo)) {
                    if (err) *err = key + " 数值无效";
                    return false;
                }
                hi = lo;
            } else {
                if (err) *err = key + " 缺少数值";
                return false;
            }
            if (hi < lo) std::swap(lo, hi);
            for (int c = 0; c < 3; c++) { domainMin[c] = lo; domainMax[c] = hi; }
            gotDomainMin = gotDomainMax = true;
            continue;
        }

        // 数据行：3 个浮点
        float v[3];
        for (int c = 0; c < 3; c++) {
            if (nt < c + 1 || !ParseDouble(tokens[c].data(), tokens[c].data() + tokens[c].size(), &v[c])) {
                if (err) *err = "第 " + std::to_string(lineNo) + " 行不是合法的 LUT 数据";
                return false;
            }
        }
        if (data.size() > kMaxCubeFileBytes / sizeof(float)) {
            if (err) *err = "LUT 数据过大";
            return false;
        }
        data.push_back(v[0]);
        data.push_back(v[1]);
        data.push_back(v[2]);
    }

    if (!got1D && !got3D) {
        if (err) *err = "缺少 LUT_3D_SIZE 或 LUT_1D_SIZE";
        return false;
    }
    is3D = got3D;
    size = declared;
    for (int c = 0; c < 3; c++) {
        if (!(domainMax[c] > domainMin[c])) {
            if (err) *err = "DOMAIN_MIN / DOMAIN_MAX 区间无效";
            return false;
        }
    }
    (void)gotDomainMin;
    (void)gotDomainMax;

    size_t want = is3D ? (size_t)size * size * size * 3u : (size_t)size * 3u;
    if (data.size() != want) {
        if (err) *err = "LUT 数据条数与声明尺寸不符";
        return false;
    }
    for (float v : data) {
        if (!std::isfinite(v)) {
            if (err) *err = "LUT 数据包含 NaN/Inf";
            return false;
        }
    }
    return true;
}

bool CubeLut::LoadFile(const std::wstring& path, std::string* err) {
    if (path.empty()) {
        if (err) *err = "LUT 路径为空";
        return false;
    }
    FILE* f = _wfopen(path.c_str(), L"rb");
    if (!f) {
        if (err) *err = "无法打开 LUT 文件";
        return false;
    }
    std::vector<char> buf;
    bool ok = false;
    try {
        if (fseek(f, 0, SEEK_END) == 0) {
            long long n = _ftelli64(f);
            if (n > 0 && (size_t)n <= kMaxCubeFileBytes) {
                buf.resize((size_t)n);
                fseek(f, 0, SEEK_SET);
                if (fread(buf.data(), 1, buf.size(), f) == buf.size()) ok = true;
            }
        }
    } catch (const std::exception&) {
        ok = false;
    }
    fclose(f);
    if (!ok) {
        if (err) *err = "读取 LUT 文件失败";
        return false;
    }
    if (!Parse(buf.data(), buf.size(), err)) return false;
    return true;
}

bool LutApplier::Prepare(const CubeLut& lut, std::string* err) {
    ready_ = false;
    is3D_ = lut.is3D;
    size_ = lut.size;
    for (int c = 0; c < 3; c++) {
        dmin_[c] = lut.domainMin[c];
        dmax_[c] = lut.domainMax[c];
        for (int v = 0; v < 256; v++) {
            float t = ((float)v / 255.f - dmin_[c]) / (dmax_[c] - dmin_[c]);
            if (!(t >= 0.f)) t = 0.f;
            if (t > 1.f) t = 1.f;
            grid_[c][v] = t * (float)(size_ - 1);
        }
    }
    summary_ = lut.Summary();

    for (int ch = 0; ch < 3; ch++) {
        for (int v = 0; v < 256; v++) {
            float x = grid_[ch][v];
            int i = (int)x;
            if (i > size_ - 2) i = size_ - 2;
            if (i < 0) i = 0;
            float f = x - (float)i;
            if (f < 0.f) f = 0.f;
            if (f > 1.f) f = 1.f;
            float a = lut.data[(size_t)i * 3 + ch];
            float b = lut.data[(size_t)(i + 1) * 3 + ch];
            table1d_[ch][v] = (uint8_t)ClampByte((a * (1.f - f) + b * f) * 255.f);
        }
    }

    if (!is3D_) {
        ready_ = true;
        return true;
    }

    raw_ = lut.data;
    table3d_.clear();
    try {
        table3d_.resize((size_t)256 * 256 * 256 * 3);
    } catch (const std::exception&) {
        table3d_.clear();
    }
    if (!table3d_.empty()) {
        Build3D(lut);
    } else if (err) {
        // 也允许退化成逐像素直算，这里只提示一次
    }
    ready_ = true;
    return true;
}

void LutApplier::Build3D(const CubeLut& lut) {
    const int n = size_;
    const float* d = lut.data.data();
    uint8_t* out = table3d_.data();
    for (int r = 0; r < 256; r++) {
        float gr = grid_[0][r];
        for (int g = 0; g < 256; g++) {
            float gg = grid_[1][g];
            size_t base = ((size_t)r * 256 + (size_t)g) * 256 * 3;
            for (int b = 0; b < 256; b++) {
                float rgb[3];
                TetraSample(d, n, gr, gg, grid_[2][b], rgb);
                out[base + (size_t)b * 3 + 0] = (uint8_t)ClampByte(rgb[0] * 255.f);
                out[base + (size_t)b * 3 + 1] = (uint8_t)ClampByte(rgb[1] * 255.f);
                out[base + (size_t)b * 3 + 2] = (uint8_t)ClampByte(rgb[2] * 255.f);
            }
        }
    }
}

void LutApplier::ApplyRgba8(uint8_t* rgba, int width, int height, int stride,
                            float strength01, bool gray) const {
    if (!ready_ || !rgba || width <= 0 || height <= 0) return;
    if (strength01 < 0.f) strength01 = 0.f;
    if (strength01 > 1.f) strength01 = 1.f;

    // mix[ch][in][lut]
    std::vector<uint8_t> mix((size_t)3 * 256 * 256);
    for (int ch = 0; ch < 3; ch++) {
        for (int in = 0; in < 256; in++) {
            for (int lv = 0; lv < 256; lv++) {
                float v = (float)in * (1.f - strength01) + (float)lv * strength01;
                mix[((size_t)ch * 256 + (size_t)in) * 256 + (size_t)lv] = (uint8_t)ClampByte(v);
            }
        }
    }

    const bool tableOk = !table3d_.empty();
    const uint8_t* t3 = tableOk ? table3d_.data() : nullptr;
    const float* raw = raw_.empty() ? nullptr : raw_.data();
    const int n = size_;

    for (int y = 0; y < height; y++) {
        uint8_t* row = rgba + (size_t)y * (size_t)stride;
        for (int x = 0; x < width; x++) {
            uint8_t* px = row + (size_t)x * 4;
            int lv[3];
            if (is3D_) {
                float rgb[3];
                if (tableOk) {
                    size_t idx;
                    if (gray) {
                        int v = px[0];
                        idx = (((size_t)v * 256 + (size_t)v) * 256 + (size_t)v) * 3;
                    } else {
                        idx = (((size_t)px[0] * 256 + (size_t)px[1]) * 256 + (size_t)px[2]) * 3;
                    }
                    lv[0] = t3[idx];
                    lv[1] = t3[idx + 1];
                    lv[2] = t3[idx + 2];
                } else if (raw) {
                    if (gray) {
                        int v = px[0];
                        TetraSample(raw, n, grid_[0][v], grid_[1][v], grid_[2][v], rgb);
                    } else {
                        TetraSample(raw, n, grid_[0][px[0]], grid_[1][px[1]], grid_[2][px[2]], rgb);
                    }
                    lv[0] = ClampByte(rgb[0] * 255.f);
                    lv[1] = ClampByte(rgb[1] * 255.f);
                    lv[2] = ClampByte(rgb[2] * 255.f);
                } else {
                    continue;
                }
            } else {
                lv[0] = table1d_[0][px[0]];
                lv[1] = table1d_[1][gray ? px[0] : px[1]];
                lv[2] = table1d_[2][gray ? px[0] : px[2]];
            }

            if (gray) {
                int in = px[0];
                float r = mix[(size_t)0 * 65536 + (size_t)in * 256 + (size_t)lv[0]];
                float g = mix[(size_t)1 * 65536 + (size_t)in * 256 + (size_t)lv[1]];
                float b = mix[(size_t)2 * 65536 + (size_t)in * 256 + (size_t)lv[2]];
                float y = 0.2126f * r + 0.7152f * g + 0.0722f * b;
                px[0] = (uint8_t)ClampByte(y);
            } else {
                px[0] = mix[(size_t)0 * 65536 + (size_t)px[0] * 256 + (size_t)lv[0]];
                px[1] = mix[(size_t)1 * 65536 + (size_t)px[1] * 256 + (size_t)lv[1]];
                px[2] = mix[(size_t)2 * 65536 + (size_t)px[2] * 256 + (size_t)lv[2]];
            }
        }
    }
}

}  // namespace lutgrade
