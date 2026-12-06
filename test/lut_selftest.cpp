// LutGrade 独立自测：不依赖 CSP，验证 .cube 解析、插值和混合。
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
#include <windows.h>

#include "../plugin/lut_cube.h"

static int g_fail = 0;

static void Check(bool ok, const char* what) {
    std::printf("%s  %s\n", ok ? "[ OK ]" : "[FAIL]", what);
    if (!ok) g_fail++;
}

static std::string MakeCube3D(int n, bool invert) {
    std::string s;
    s += "# generated\n";
    s += "LUT_3D_SIZE " + std::to_string(n) + "\n";
    for (int b = 0; b < n; b++) {
        for (int g = 0; g < n; g++) {
            for (int r = 0; r < n; r++) {
                float vr = (float)r / (float)(n - 1);
                float vg = (float)g / (float)(n - 1);
                float vb = (float)b / (float)(n - 1);
                if (invert) { vr = 1.f - vr; vg = 1.f - vg; vb = 1.f - vb; }
                char buf[96];
                std::snprintf(buf, sizeof(buf), "%.6f %.6f %.6f\n", vr, vg, vb);
                s += buf;
            }
        }
    }
    return s;
}

static std::string MakeCube1D(int n, bool invert) {
    std::string s;
    s += "LUT_1D_SIZE " + std::to_string(n) + "\n";
    for (int i = 0; i < n; i++) {
        float v = (float)i / (float)(n - 1);
        if (invert) v = 1.f - v;
        char buf[64];
        std::snprintf(buf, sizeof(buf), "%.6f %.6f %.6f\n", v, v, v);
        s += buf;
    }
    return s;
}

struct Pixel { uint8_t c[4]; };

static Pixel ApplyOne(const lutgrade::LutApplier& ap, int r, int g, int b, bool gray = false) {
    Pixel p;
    p.c[0] = (uint8_t)r;
    p.c[1] = (uint8_t)g;
    p.c[2] = (uint8_t)b;
    p.c[3] = 200;
    ap.ApplyRgba8(&p.c[0], 1, 1, 4, 1.f, gray);
    return p;
}

static void TestIdentity3D() {
    std::string text = MakeCube3D(2, false);
    lutgrade::CubeLut cube;
    std::string err;
    Check(cube.Parse(text.data(), text.size(), &err), "3D 2^3 解析");
    Check(cube.is3D && cube.size == 2, "3D 尺寸识别");
    lutgrade::LutApplier ap;
    Check(ap.Prepare(cube, &err), "3D 预处理");

    Pixel p = ApplyOne(ap, 255, 0, 0);
    Check(p.c[0] == 255 && p.c[1] == 0 && p.c[2] == 0, "3D 恒等：纯红");
    p = ApplyOne(ap, 12, 200, 33);
    Check(p.c[0] == 12 && p.c[1] == 200 && p.c[2] == 33, "3D 恒等：中间色");
    Check(p.c[3] == 200, "alpha 不变");
}

static void TestInvert3D() {
    std::string text = MakeCube3D(2, true);
    lutgrade::CubeLut cube;
    std::string err;
    cube.Parse(text.data(), text.size(), &err);
    lutgrade::LutApplier ap;
    ap.Prepare(cube, &err);
    Pixel p = ApplyOne(ap, 10, 20, 30);
    Check(p.c[0] == 245 && p.c[1] == 235 && p.c[2] == 225, "3D 反相");
}

static void TestChannelSwap3D() {
    // size 2，反转通道 r<->b
    std::string s = "LUT_3D_SIZE 2\n";
    for (int b = 0; b < 2; b++)
        for (int g = 0; g < 2; g++)
            for (int r = 0; r < 2; r++) {
                char buf[64];
                std::snprintf(buf, sizeof(buf), "%d %d %d\n", b, g, r);
                s += buf;
            }
    lutgrade::CubeLut cube;
    std::string err;
    Check(cube.Parse(s.data(), s.size(), &err), "通道交换 LUT 解析");
    lutgrade::LutApplier ap;
    ap.Prepare(cube, &err);
    Pixel p = ApplyOne(ap, 255, 128, 0);
    Check(p.c[0] == 0 && p.c[2] == 255, "3D 通道交换 r/b");
}

static void Test1D() {
    std::string text = MakeCube1D(2, true);
    lutgrade::CubeLut cube;
    std::string err;
    Check(cube.Parse(text.data(), text.size(), &err), "1D 解析");
    Check(!cube.is3D && cube.size == 2, "1D 尺寸识别");
    lutgrade::LutApplier ap;
    Check(ap.Prepare(cube, &err), "1D 预处理");
    Pixel p = ApplyOne(ap, 0, 128, 255);
    Check(p.c[0] == 255 && p.c[1] == 127 && p.c[2] == 0, "1D 反相 + 线性插值");
}

static void TestGray() {
    std::string text = MakeCube1D(2, false);
    lutgrade::CubeLut cube;
    std::string err;
    cube.Parse(text.data(), text.size(), &err);
    lutgrade::LutApplier ap;
    ap.Prepare(cube, &err);
    Pixel p = ApplyOne(ap, 77, 77, 77, true);
    Check(p.c[0] == 77, "灰度恒等");
}

static void TestDomain() {
    std::string s = "LUT_3D_SIZE 2\nDOMAIN_MIN 0.2 0.2 0.2\nDOMAIN_MAX 0.8 0.8 0.8\n";
    for (int b = 0; b < 2; b++)
        for (int g = 0; g < 2; g++)
            for (int r = 0; r < 2; r++) {
                char buf[64];
                std::snprintf(buf, sizeof(buf), "%d %d %d\n", r, g, b);
                s += buf;
            }
    lutgrade::CubeLut cube;
    std::string err;
    Check(cube.Parse(s.data(), s.size(), &err), "DOMAIN 解析");
    lutgrade::LutApplier ap;
    ap.Prepare(cube, &err);
    Pixel in = ApplyOne(ap, 51, 51, 51);
    Check(in.c[0] == 0, "DOMAIN：下限外压到 0");
    Pixel mid = ApplyOne(ap, 128, 128, 128);
    Check(mid.c[0] >= 126 && mid.c[0] <= 130, "DOMAIN：中段近似恒等");
    Pixel hi = ApplyOne(ap, 255, 255, 255);
    Check(hi.c[0] == 255, "DOMAIN：上限外压到 255");
}

static void TestStrength() {
    std::string text = MakeCube3D(2, true);
    lutgrade::CubeLut cube;
    std::string err;
    cube.Parse(text.data(), text.size(), &err);
    lutgrade::LutApplier ap;
    ap.Prepare(cube, &err);
    Pixel p;
    p.c[0] = 10; p.c[1] = 20; p.c[2] = 30; p.c[3] = 255;
    ap.ApplyRgba8(&p.c[0], 1, 1, 4, 0.5f, false);
    // 反相 LUT 下 50% 混合，三个通道都会落到中灰
    Check(p.c[0] == 128 && p.c[1] == 128 && p.c[2] == 128, "50% 强度混合");
}

static void TestBadInput() {
    lutgrade::CubeLut cube;
    std::string err;
    auto bad = [&](const std::string& s) {
        err.clear();
        return !cube.Parse(s.data(), s.size(), &err);
    };
    Check(bad("0 0 0\n"), "缺尺寸应失败");
    Check(bad("LUT_3D_SIZE 2\n0 0 0\n"), "数据不足应失败");
    Check(bad("LUT_3D_SIZE 2\nDOMAIN_MIN 1 0 0\nDOMAIN_MAX 0 1 1\n"), "DOMAIN 区间非法应失败");
    Check(bad("LUT_1D_SIZE 2\nabc 1 1\n"), "非数字应失败");
}

static void TestFileLoad() {
    std::string text = MakeCube3D(2, false);
    const wchar_t* path = L"lut_selftest_tmp.cube";
    FILE* f = _wfopen(path, L"wb");
    if (!f) { Check(false, "写临时 cube"); return; }
    fwrite(text.data(), 1, text.size(), f);
    fclose(f);

    lutgrade::CubeLut cube;
    std::string err;
    Check(cube.LoadFile(path, &err), "LoadFile 读取");
    lutgrade::LutApplier ap;
    ap.Prepare(cube, &err);
    Pixel p = ApplyOne(ap, 1, 2, 3);
    Check(p.c[0] == 1 && p.c[2] == 3, "LoadFile 后应用");
    _wremove(path);
}

static void Bench() {
    std::string text = MakeCube3D(33, true);
    lutgrade::CubeLut cube;
    std::string err;
    if (!cube.Parse(text.data(), text.size(), &err)) { Check(false, "bench 解析"); return; }
    lutgrade::LutApplier ap;

    ULONGLONG t0 = GetTickCount64();
    ap.Prepare(cube, &err);
    ULONGLONG t1 = GetTickCount64();
    std::printf("[TIME] 33^3 建 256^3 表: %llu ms\n", (unsigned long long)(t1 - t0));

    int w = 2048, h = 2048;
    std::vector<uint8_t> img((size_t)w * h * 4);
    for (size_t i = 0; i < img.size(); i++) img[i] = (uint8_t)(i * 37 + 11);
    t0 = GetTickCount64();
    ap.ApplyRgba8(img.data(), w, h, w * 4, 1.f, false);
    t1 = GetTickCount64();
    std::printf("[TIME] %dx%d 应用: %llu ms\n", w, h, (unsigned long long)(t1 - t0));
}

int main(int argc, char** argv) {
    std::printf("LutGrade self-test\n");
    TestIdentity3D();
    TestInvert3D();
    TestChannelSwap3D();
    Test1D();
    TestGray();
    TestDomain();
    TestStrength();
    TestBadInput();
    TestFileLoad();
    Bench();

    if (argc > 1) {
        // 附带一个 .cube 路径时，额外验证真实文件
        std::wstring path;
        for (const char* p = argv[1]; *p; p++) path.push_back((wchar_t)*p);
        lutgrade::CubeLut cube;
        std::string err;
        bool ok = cube.LoadFile(path, &err);
        std::printf("[%s] 读取 %s  %s\n", ok ? " OK " : "FAIL", argv[1], err.c_str());
        if (ok) {
            lutgrade::LutApplier ap;
            ok = ap.Prepare(cube, &err);
            std::printf("[%s] 预处理  %s\n", ok ? " OK " : "FAIL", err.c_str());
            if (ok) {
                Pixel p = ApplyOne(ap, 10, 20, 30);
                std::printf("       输入(10,20,30) -> (%d,%d,%d)  %s\n", p.c[0], p.c[1], p.c[2],
                            ap.summary().c_str());
                if (!(p.c[0] == 10 && p.c[1] == 20 && p.c[2] == 30)) {
                    // 只有恒等 LUT 才要求完全一致
                }
            }
        }
    }

    std::printf(g_fail ? "FAILED: %d\n" : "ALL PASSED\n", g_fail);
    return g_fail ? 1 : 0;
}
