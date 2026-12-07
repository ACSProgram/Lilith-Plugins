// LightGrade 照片试跑：读 24/32bpp BMP，按参数调色，输出前后两张 BMP。
// 用法：grade_photo.exe <in.bmp> [亮度 对比度 曝光度 高光 阴影 白阶 黑阶 色调 色温 饱和度 鲜艳度 纹理 清晰度 去朦胧]
#include "grade_core.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

static bool ReadBmp(const char* path, std::vector<uint8_t>& rgba, int& w, int& h) {
    FILE* f = fopen(path, "rb");
    if (!f) return false;
    uint8_t hdr[54] = {};
    if (fread(hdr, 1, 54, f) != 54 || hdr[0] != 'B' || hdr[1] != 'M') { fclose(f); return false; }
    int off = 0, dib = 0;
    memcpy(&off, hdr + 10, 4);
    memcpy(&dib, hdr + 14, 4);
    if (dib < 40) { fclose(f); return false; }
    int32_t bw = 0, bh = 0;
    int16_t bpp = 0;
    memcpy(&bw, hdr + 18, 4);
    memcpy(&bh, hdr + 22, 4);
    memcpy(&bpp, hdr + 28, 2);
    if (bw <= 0 || bh == 0 || (bpp != 24 && bpp != 32)) { fclose(f); return false; }
    int comp = 0;
    memcpy(&comp, hdr + 30, 4);
    if (comp != 0) { fclose(f); return false; } // 只支持 BI_RGB

    int topDown = bh < 0;
    h = topDown ? -bh : bh;
    w = bw;
    rgba.assign((size_t)w * h * 4, 255);

    int rowBytes = w * (bpp / 8);
    int pad = (4 - (rowBytes % 4)) % 4;
    std::vector<uint8_t> row(rowBytes + pad, 0);
    fseek(f, off, SEEK_SET);
    for (int i = 0; i < h; i++) {
        int y = topDown ? i : (h - 1 - i);
        if (fread(row.data(), 1, row.size(), f) != row.size()) { fclose(f); return false; }
        for (int x = 0; x < w; x++) {
            const uint8_t* p = row.data() + (size_t)x * (bpp / 8);
            uint8_t* d = rgba.data() + ((size_t)y * w + x) * 4;
            d[0] = p[2]; d[1] = p[1]; d[2] = p[0];
            if (bpp == 32) d[3] = p[3];
        }
    }
    fclose(f);
    return true;
}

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

int main(int argc, char** argv) {
    if (argc < 2) {
        printf("usage: grade_photo <in.bmp> [brightness contrast exposure highlights shadows whites blacks tint temp saturation vibrance texture clarity dehaze]\n");
        return 2;
    }
    std::vector<uint8_t> px;
    int w = 0, h = 0;
    if (!ReadBmp(argv[1], px, w, h)) {
        printf("read failed\n");
        return 1;
    }

    // 默认用用户截图里的参数
    GradeParams p;
    p.brightness = 0;
    p.contrast = 6;
    p.exposure = -0.11f;
    p.highlights = 0; p.shadows = 22;
    p.whites = -7; p.blacks = -5;
    p.temp = 11; p.tint = 0;
    p.saturation = -1; p.vibrance = 11;
    p.texture = 0; p.clarity = 0; p.dehaze = 0;

    float vals[14] = { p.brightness, p.contrast, p.exposure, p.highlights, p.shadows,
                       p.whites, p.blacks, p.tint, p.temp, p.saturation,
                       p.vibrance, p.texture, p.clarity, p.dehaze };
    int n = (argc - 2 < 14) ? argc - 2 : 14;
    for (int i = 0; i < n; i++) vals[i] = (float)atof(argv[2 + i]);
    p.brightness = vals[0]; p.contrast = vals[1]; p.exposure = vals[2];
    p.highlights = vals[3]; p.shadows = vals[4]; p.whites = vals[5]; p.blacks = vals[6];
    p.tint = vals[7]; p.temp = vals[8]; p.saturation = vals[9]; p.vibrance = vals[10];
    p.texture = vals[11]; p.clarity = vals[12]; p.dehaze = vals[13];

    PutBmp("build\\photo_before.bmp", px.data(), w, h);

    std::string err;
    if (!GradeRgba8(px.data(), w, h, w * 4, p, &err)) {
        printf("grade failed: %s\n", err.c_str());
        return 1;
    }
    PutBmp("build\\photo_after.bmp", px.data(), w, h);
    printf("ok %dx%d (%.2f MP)\n", w, h, (double)w * h / 1e6);
    return 0;
}
