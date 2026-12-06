// LutGrade：CSP 滤镜插件，加载 .cube LUT 并应用到当前栅格图层。
// 依赖官方 TriglavPlugInSDK；面板由 CSP 按 property 自动生成。
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <commdlg.h>

#include <algorithm>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <exception>
#include <limits>
#include <new>
#include <string>
#include <vector>

#include "TriglavPlugInSDK/TriglavPlugInSDK.h"
#include "lut_cube.h"

static const char* kModuleID = "7E2A5B1C-9D34-47F8-B6A0-3C8E5D2F1A97";

static HINSTANCE g_hinst = nullptr;

struct PluginState {
    std::wstring dllDir;
    int hostVersion = 0;

    bool dialogOpen = false;
    bool browseRequested = false;
    bool hasLiveStrength = false;

    std::wstring lutPath;
    std::string lutKey;  // path + mtime + size，用来判断缓存是否失效
    std::string failKey;  // 上次失败的同一份文件，避免预览反复解析
    std::wstring failMsg;
    std::wstring lastSavedPath;
    lutgrade::CubeLut cube;
    lutgrade::LutApplier applier;
    bool lutReady = false;
    bool inRun = false;   // 防止宿主在预览运行中再次回调导致重入（会踩同一份缓冲/LUT）
    TriglavPlugInInt activeProcessState = 0;
    bool modifyIssuedThisPass = false;
};

static PluginState* g_state = nullptr;

// property 的 itemKey
enum {
    kPropBrowse = 2,
    kPropStrength = 3
};

// string 资源 ID
enum {
    kStrCategory = 101,
    kStrName = 102,
    kStrBrowse = 103,
    kStrStrength = 104
};

// -----------------------------------------------------------------------------
// 日志与编码
// -----------------------------------------------------------------------------

static std::wstring LogPath() {
    if (g_state) {
        std::wstring p = g_state->dllDir;
        (void)p;
    }
    wchar_t local[MAX_PATH] = {};
    DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", local, MAX_PATH);
    if (n > 0 && n < MAX_PATH) return std::wstring(local) + L"\\Lilith-LutGrade.log";
    if (g_state && !g_state->dllDir.empty()) return g_state->dllDir + L"\\LutGrade.log";
    return L"LutGrade.log";
}

static void LogLine(const char* fmt, ...) {
    std::wstring path = LogPath();
    FILE* f = _wfopen(path.c_str(), L"a");
    if (!f) return;
    fprintf(f, "[%6llu] ", (unsigned long long)(GetTickCount64() % 3600000ULL));
    va_list ap;
    va_start(ap, fmt);
    vfprintf(f, fmt, ap);
    va_end(ap);
    fputc('\n', f);
    fclose(f);
}

static std::string WideToUtf8(const std::wstring& s) {
    if (s.empty()) return std::string();
    int n = WideCharToMultiByte(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return std::string();
    std::string out((size_t)n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, s.c_str(), (int)s.size(), out.data(), n, nullptr, nullptr);
    return out;
}

static std::wstring Utf8ToWide(const std::string& s) {
    if (s.empty()) return std::wstring();
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
    if (n <= 0) return std::wstring();
    std::wstring out((size_t)n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), out.data(), n);
    return out;
}

static std::wstring GetDllDir() {
    wchar_t path[MAX_PATH] = {};
    if (!g_hinst) return std::wstring();
    if (!GetModuleFileNameW(g_hinst, path, MAX_PATH)) return std::wstring();
    std::wstring p = path;
    size_t pos = p.find_last_of(L"\\/");
    if (pos == std::wstring::npos) return std::wstring();
    return p.substr(0, pos);
}

static std::string ReadWholeFile(const std::wstring& path) {
    FILE* f = _wfopen(path.c_str(), L"rb");
    if (!f) return std::string();
    std::string out;
    char tmp[4096];
    size_t n;
    while ((n = fread(tmp, 1, sizeof(tmp), f)) > 0) out.append(tmp, n);
    fclose(f);
    return out;
}

// 上次使用的 LUT 路径，存在固定的用户目录里（不要跟着 DLL 目录走，
// 否则换了部署位置/插件数据目录就“忘记”上次的选择）
static std::wstring LastPathFile() {
    wchar_t buf[MAX_PATH] = {};
    DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", buf, MAX_PATH);
    if (n > 0 && n < MAX_PATH) return std::wstring(buf) + L"\\Lilith-LutGrade.lastpath";
    return L"Lilith-LutGrade.lastpath";
}

static std::wstring LoadLastPath() {
    std::string text = ReadWholeFile(LastPathFile());
    if (text.empty() && g_state && !g_state->dllDir.empty()) {
        // 兼容旧版本写在 DLL 同目录里的文件
        text = ReadWholeFile(g_state->dllDir + L"\\LutGrade.lastpath");
    }
    while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) text.pop_back();
    return Utf8ToWide(text);
}

static void SaveLastPath(const std::wstring& path) {
    std::wstring file = LastPathFile();
    FILE* f = _wfopen(file.c_str(), L"wb");
    if (!f) return;
    std::string u = WideToUtf8(path);
    fwrite(u.data(), 1, u.size(), f);
    fclose(f);
}

// -----------------------------------------------------------------------------
// Rect 工具
// -----------------------------------------------------------------------------

struct RectI { int l, t, r, b; };
static bool Empty(const RectI& r) { return r.r <= r.l || r.b <= r.t; }
static RectI FromSdk(const TriglavPlugInRect& r) { return { (int)r.left, (int)r.top, (int)r.right, (int)r.bottom }; }
static TriglavPlugInRect ToSdk(const RectI& r) {
    TriglavPlugInRect o{};
    o.left = r.l; o.top = r.t; o.right = r.r; o.bottom = r.b;
    return o;
}
static RectI Intersect(const RectI& a, const RectI& b) {
    return { (std::max)(a.l, b.l), (std::max)(a.t, b.t), (std::min)(a.r, b.r), (std::min)(a.b, b.b) };
}

static bool CollectBlocks(TriglavPlugInOffscreenObject obj, TriglavPlugInOffscreenService* os,
                          const RectI& bounds, std::vector<RectI>& out) {
    out.clear();
    if (!obj || !os || !os->getBlockRectCountProc || !os->getBlockRectProc || Empty(bounds)) return false;
    TriglavPlugInRect b = ToSdk(bounds);
    TriglavPlugInInt count = 0;
    if (os->getBlockRectCountProc(&count, obj, &b) != kTriglavPlugInAPIResultSuccess) return false;
    if (count <= 0 || count > 4000000) return false;
    out.reserve((size_t)count);
    for (TriglavPlugInInt i = 0; i < count; i++) {
        TriglavPlugInRect br = {};
        if (os->getBlockRectProc(&br, i, obj, &b) != kTriglavPlugInAPIResultSuccess) return false;
        RectI r = Intersect(FromSdk(br), bounds);
        if (!Empty(r)) out.push_back(r);
    }
    return !out.empty();
}

// -----------------------------------------------------------------------------
// 属性
// -----------------------------------------------------------------------------

static float GetDecimal(TriglavPlugInPropertyService* ps, TriglavPlugInPropertyObject prop,
                        int key, float def) {
    if (!ps || !prop || !ps->getDecimalValueProc) return def;
    TriglavPlugInDouble v = def;
    if (ps->getDecimalValueProc(&v, prop, key) != kTriglavPlugInAPIResultSuccess) return def;
    return (float)v;
}

// -----------------------------------------------------------------------------
// 文件对话框
// -----------------------------------------------------------------------------

static std::wstring BrowseLutFile(HWND owner, const std::wstring& initial) {
    wchar_t file[MAX_PATH * 2] = {};
    if (!initial.empty() && initial.size() < MAX_PATH * 2) {
        wcsncpy(file, initial.c_str(), MAX_PATH * 2 - 1);
    }
    static const wchar_t filter[] =
        L"LUT 文件 (*.cube)\0*.cube\0所有文件 (*.*)\0*.*\0\0";
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = owner;
    ofn.lpstrFilter = filter;
    ofn.lpstrFile = file;
    ofn.nMaxFile = MAX_PATH * 2;
    ofn.lpstrTitle = L"选择 LUT 文件";
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR | OFN_HIDEREADONLY;
    if (!GetOpenFileNameW(&ofn)) return std::wstring();
    return std::wstring(file);
}

static bool ChooseAndRememberLut(PluginState* st) {
    if (!st || st->dialogOpen) return false;
    st->dialogOpen = true;
    HWND owner = GetActiveWindow();
    std::wstring picked = BrowseLutFile(owner, st->lastSavedPath);
    st->dialogOpen = false;
    if (picked.empty()) {
        return false;
    }
    st->lutPath = picked;
    st->lutReady = false;
    st->lutKey.clear();
    SaveLastPath(picked);
    st->lastSavedPath = picked;
    return true;
}

// -----------------------------------------------------------------------------
// 错误只记日志，避免从宿主处理回调里弹模态窗口。
// -----------------------------------------------------------------------------

static void Fail(PluginState* st, const std::wstring& msg) {
    if (!st) return;
    LogLine("ERROR: %s", WideToUtf8(msg).c_str());

}

// 软失败：预演阶段常见的“还没选 LUT”不属于错误。
// 返回 Failed 会让 CSP 直接关掉滤镜对话框，所以这类情况只记日志、返回成功。
static void SoftSkip(PluginState* st, TriglavPlugInInt* result, const std::wstring& msg) {
    if (st) {
        LogLine("skip: %s", WideToUtf8(msg).c_str());
    }
    if (result) *result = kTriglavPlugInCallResultSuccess;
}

// -----------------------------------------------------------------------------
// LUT 缓存
// -----------------------------------------------------------------------------

static std::string FileKey(const std::wstring& path) {
    WIN32_FILE_ATTRIBUTE_DATA fad{};
    std::string key = WideToUtf8(path);
    if (GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fad)) {
        key += "|";
        key += std::to_string((unsigned long long)fad.ftLastWriteTime.dwHighDateTime << 32 |
                              fad.ftLastWriteTime.dwLowDateTime);
        key += "|";
        key += std::to_string((unsigned long long)fad.nFileSizeHigh << 32 | fad.nFileSizeLow);
    }
    return key;
}

static bool EnsureLut(PluginState* st, const std::wstring& path, std::wstring* err) {
    std::string key = FileKey(path);
    if (st->lutReady && st->lutPath == path && st->lutKey == key) return true;
    if (!st->failKey.empty() && st->failKey == key) {
        *err = st->failMsg;
        return false;
    }

    st->lutReady = false;
    st->lutPath.clear();
    st->lutKey.clear();
    st->failKey.clear();
    st->failMsg.clear();

    std::string uerr;
    lutgrade::CubeLut cube;
    if (!cube.LoadFile(path, &uerr)) {
        *err = L"LUT 加载失败：" + Utf8ToWide(uerr) + L"\n" + path;
        st->failKey = key;
        st->failMsg = *err;
        return false;
    }
    lutgrade::LutApplier ap;
    if (!ap.Prepare(cube, &uerr)) {
        *err = L"LUT 预处理失败：" + Utf8ToWide(uerr);
        st->failKey = key;
        st->failMsg = *err;
        return false;
    }
    st->cube = std::move(cube);
    st->applier = std::move(ap);
    st->lutPath = path;
    st->lutKey = key;
    st->lutReady = true;
    LogLine("lut loaded: %s (%s)", WideToUtf8(path).c_str(), st->applier.summary().c_str());
    return true;
}

// -----------------------------------------------------------------------------
// 执行
// -----------------------------------------------------------------------------

static void RunFilterOnce(PluginState* st, TriglavPlugInServer* server,
                          TriglavPlugInInt* result, bool* restartRequested,
                          bool callStart) {
    *result = kTriglavPlugInCallResultFailed;
    if (restartRequested) *restartRequested = false;

    TriglavPlugInHostObject host = server->hostObject;
    TriglavPlugInFilterRunRecord* frr = server->recordSuite.filterRunRecord;
    TriglavPlugInOffscreenService* os = server->serviceSuite.offscreenService;
    if (!st || !frr || !os || !frr->getSourceOffscreenProc || !frr->getDestinationOffscreenProc) {
        Fail(st, L"宿主滤镜接口不完整");
        return;
    }

    TriglavPlugInBool maskSelected = kTriglavPlugInBoolFalse;
    if (frr->isLayerMaskSelectedProc) frr->isLayerMaskSelectedProc(&maskSelected, host);
    if (maskSelected) {
        Fail(st, L"当前选中的是图层蒙版，请选中图像图层");
        return;
    }

    TriglavPlugInInt state = kTriglavPlugInFilterRunProcessResultContinue;
    if (callStart && frr->processProc) {
        st->activeProcessState = kTriglavPlugInFilterRunProcessStateStart;
        frr->processProc(&state, host, kTriglavPlugInFilterRunProcessStateStart);
        st->activeProcessState = 0;
        if (state == kTriglavPlugInFilterRunProcessResultRestart) {
            if (restartRequested) *restartRequested = true;
            *result = kTriglavPlugInCallResultSuccess;
            return;
        }
        if (state == kTriglavPlugInFilterRunProcessResultExit) {
            *result = kTriglavPlugInCallResultSuccess;
            return;
        }
    }

    // 读取参数：宿主服务每次从 server 取，不依赖缓存的 state
    TriglavPlugInPropertyService* ps = server->serviceSuite.propertyService;

    TriglavPlugInPropertyObject prop = nullptr;
    std::wstring path;
    float strength = 100.f;
    TriglavPlugInInt propertyResult = frr->getPropertyProc
        ? frr->getPropertyProc(&prop, host) : kTriglavPlugInAPIResultFailed;
    if (propertyResult == kTriglavPlugInAPIResultSuccess && prop) {
        strength = GetDecimal(ps, prop, kPropStrength, 100.f);
    }
    st->hasLiveStrength = true;
    path = st->lutPath.empty() ? LoadLastPath() : st->lutPath;
    if (path.empty()) {
        SoftSkip(st, result, L"还没有选择 LUT 文件。请在面板里点“选择文件…”指定一个 .cube。");
        return;
    }
    if (strength < 0.f) strength = 0.f;
    if (strength > 100.f) strength = 100.f;

    // 先确认 LUT 可用，避免读了大图层才发现
    std::wstring lutErr;
    if (!EnsureLut(st, path, &lutErr)) {
        // LUT 无效时不写画布、也不返回 Failed（否则对话框会直接关掉），只提示日志
        SoftSkip(st, result, lutErr);
        return;
    }

    // 图层
    TriglavPlugInOffscreenObject src = nullptr;
    TriglavPlugInOffscreenObject dst = nullptr;
    if (frr->getSourceOffscreenProc(&src, host) != kTriglavPlugInAPIResultSuccess || !src ||
        frr->getDestinationOffscreenProc(&dst, host) != kTriglavPlugInAPIResultSuccess || !dst) {
        Fail(st, L"读取图层失败");
        return;
    }

    TriglavPlugInInt w = 0, h = 0;
    if (!os->getWidthProc || !os->getHeightProc ||
        os->getWidthProc(&w, src) != kTriglavPlugInAPIResultSuccess ||
        os->getHeightProc(&h, src) != kTriglavPlugInAPIResultSuccess || w <= 0 || h <= 0) {
        Fail(st, L"图层尺寸读取失败");
        return;
    }
    TriglavPlugInRect rc = {};
    RectI rect = { 0, 0, (int)w, (int)h };
    if (os->getRectProc && os->getRectProc(&rc, src) == kTriglavPlugInAPIResultSuccess) {
        RectI r = FromSdk(rc);
        if (!Empty(r) && (r.r - r.l) == (int)w && (r.b - r.t) == (int)h) rect = r;
    }

    TriglavPlugInInt order = 0;
    if (!os->getChannelOrderProc ||
        os->getChannelOrderProc(&order, src) != kTriglavPlugInAPIResultSuccess) {
        Fail(st, L"读取通道类型失败");
        return;
    }
    bool gray = false;
    if (order == kTriglavPlugInOffscreenChannelOrderGrayAlpha) gray = true;
    else if (order == kTriglavPlugInOffscreenChannelOrderRGBAlpha) gray = false;
    else {
        Fail(st, L"只支持彩色（RGB）或灰度栅格图层");
        return;
    }

    TriglavPlugInInt cr = 0, cg = 1, cb = 2;
    if (!gray && (!os->getRGBChannelIndexProc ||
        os->getRGBChannelIndexProc(&cr, &cg, &cb, src) != kTriglavPlugInAPIResultSuccess)) {
        Fail(st, L"读取 RGB 通道索引失败");
        return;
    }
    if (gray) { cr = cg = cb = 0; }

    // 选区
    bool hasSelection = false;
    RectI selRect = rect;
    TriglavPlugInBool hasSel = kTriglavPlugInBoolFalse;
    if (frr->hasSelectAreaOffscreenProc) frr->hasSelectAreaOffscreenProc(&hasSel, host);
    TriglavPlugInOffscreenObject selObj = nullptr;
    if (hasSel) {
        if (!frr->getSelectAreaOffscreenProc || !frr->getSelectAreaRectProc ||
            frr->getSelectAreaOffscreenProc(&selObj, host) != kTriglavPlugInAPIResultSuccess || !selObj) {
            Fail(st, L"读取选区失败");
            return;
        }
        TriglavPlugInRect sr = {};
        if (frr->getSelectAreaRectProc(&sr, host) != kTriglavPlugInAPIResultSuccess) {
            Fail(st, L"读取选区范围失败");
            return;
        }
        RectI rr = Intersect(FromSdk(sr), rect);
        if (Empty(rr)) {
            Fail(st, L"选区为空");
            return;
        }
        selRect = rr;
        hasSelection = true;
    }

    // 每次只暂存一个宿主块，内存占用不随画布总面积增长。
    RectI writeRect = hasSelection ? Intersect(rect, selRect) : rect;
    if (Empty(writeRect)) {
        if (frr->processProc) {
            TriglavPlugInInt pe = kTriglavPlugInFilterRunProcessResultContinue;
            st->activeProcessState = kTriglavPlugInFilterRunProcessStateEnd;
            frr->processProc(&pe, host, kTriglavPlugInFilterRunProcessStateEnd);
            st->activeProcessState = 0;
            if (pe == kTriglavPlugInFilterRunProcessResultRestart && restartRequested)
                *restartRequested = true;
        }
        *result = kTriglavPlugInCallResultSuccess;
        return;
    }

    TriglavPlugInInt dcr = cr, dcg = cg, dcb = cb;
    if (!gray && (!os->getRGBChannelIndexProc ||
        os->getRGBChannelIndexProc(&dcr, &dcg, &dcb, dst) != kTriglavPlugInAPIResultSuccess)) {
        Fail(st, L"读取目标通道索引失败");
        return;
    }
    if (gray) { dcr = dcg = dcb = 0; }

    std::vector<RectI> blocks;
    if (!CollectBlocks(dst, os, writeRect, blocks)) {
        Fail(st, L"目标图层分块读取失败");
        return;
    }

    if (frr->setProgressTotalProc)
        frr->setProgressTotalProc(host, (TriglavPlugInInt)blocks.size());
    int done = 0;
    std::vector<uint8_t> chunk;

    for (const RectI& blk : blocks) {
        if (frr->processProc) {
            TriglavPlugInInt processResult = kTriglavPlugInFilterRunProcessResultContinue;
            st->activeProcessState = kTriglavPlugInFilterRunProcessStateContinue;
            frr->processProc(&processResult, host, kTriglavPlugInFilterRunProcessStateContinue);
            st->activeProcessState = 0;
            if (processResult == kTriglavPlugInFilterRunProcessResultRestart) {
                if (restartRequested) *restartRequested = true;
                *result = kTriglavPlugInCallResultSuccess;
                return;
            }
            if (processResult == kTriglavPlugInFilterRunProcessResultExit) {
                *result = kTriglavPlugInCallResultSuccess;
                return;
            }
        }

        TriglavPlugInPoint pos = { blk.l, blk.t };
        void* srcAddr = nullptr;
        TriglavPlugInInt srcRowBytes = 0, srcPixelBytes = 0;
        TriglavPlugInRect srcSdkRect = {};
        if (!os->getBlockImageProc ||
            os->getBlockImageProc(&srcAddr, &srcRowBytes, &srcPixelBytes, &srcSdkRect, src, &pos) != kTriglavPlugInAPIResultSuccess ||
            !srcAddr || srcRowBytes <= 0 || srcPixelBytes <= 0) {
            Fail(st, L"读取源图层分块失败");
            return;
        }

        void* dstAddr = nullptr;
        TriglavPlugInInt dstRowBytes = 0, dstPixelBytes = 0;
        TriglavPlugInRect dstSdkRect = {};
        if (os->getBlockImageProc(&dstAddr, &dstRowBytes, &dstPixelBytes, &dstSdkRect, dst, &pos) != kTriglavPlugInAPIResultSuccess ||
            !dstAddr || dstRowBytes <= 0 || dstPixelBytes <= 0) {
            Fail(st, L"读取目标图层分块失败");
            return;
        }

        RectI srcBlockRect = FromSdk(srcSdkRect);
        RectI dstBlockRect = FromSdk(dstSdkRect);
        RectI ir = Intersect(Intersect(Intersect(blk, writeRect), srcBlockRect), dstBlockRect);
        if (Empty(ir)) {
            Fail(st, L"源图层与目标图层分块范围不匹配");
            return;
        }
        if ((int)(std::max)({ (int)cr, (int)cg, (int)cb }) >= srcPixelBytes ||
            (int)(std::max)({ (int)dcr, (int)dcg, (int)dcb }) >= dstPixelBytes ||
            (long long)(ir.r - blk.l) * srcPixelBytes > srcRowBytes ||
            (long long)(ir.r - blk.l) * dstPixelBytes > dstRowBytes) {
            Fail(st, L"图层分块像素布局无效");
            return;
        }

        void* saddr = nullptr;
        TriglavPlugInInt sRow = 0, sPixel = 0;
        TriglavPlugInRect sRect = {};
        if (hasSelection && selObj && os->getBlockSelectAreaProc &&
            os->getBlockSelectAreaProc(&saddr, &sRow, &sPixel, &sRect, selObj, &pos) == kTriglavPlugInAPIResultSuccess &&
            (!saddr || sRow <= 0 || sPixel <= 0)) {
            saddr = nullptr;
        }

        RectI selectionRect = saddr ? FromSdk(sRect) : RectI{ 0, 0, 0, 0 };
        if (saddr && ((int)(sRect.right - sRect.left) <= 0 ||
                      (long long)(std::min)(ir.r, selectionRect.r) - blk.l > sRow / sPixel)) {
            saddr = nullptr;
            selectionRect = { 0, 0, 0, 0 };
        }
        const int chunkWidth = ir.r - ir.l;
        const int chunkHeight = ir.b - ir.t;
        const size_t rowSize = (size_t)chunkWidth * 4u;
        if ((size_t)chunkHeight > (std::numeric_limits<size_t>::max)() / rowSize) {
            Fail(st, L"图层分块缓冲区尺寸溢出");
            return;
        }
        try {
            chunk.resize(rowSize * (size_t)chunkHeight);
        } catch (const std::exception&) {
            Fail(st, L"图层分块缓冲内存不足");
            return;
        }

        for (int y = ir.t; y < ir.b; y++) {
            const uint8_t* srcRow = (const uint8_t*)srcAddr + (size_t)(y - blk.t) * (size_t)srcRowBytes;
            uint8_t* chunkRow = chunk.data() + (size_t)(y - ir.t) * rowSize;
            for (int x = ir.l; x < ir.r; x++) {
                const uint8_t* srcPixel = srcRow + (size_t)(x - blk.l) * (size_t)srcPixelBytes;
                uint8_t* chunkPixel = chunkRow + (size_t)(x - ir.l) * 4u;
                if (gray) {
                    chunkPixel[0] = chunkPixel[1] = chunkPixel[2] = srcPixel[cr];
                } else {
                    chunkPixel[0] = srcPixel[cr];
                    chunkPixel[1] = srcPixel[cg];
                    chunkPixel[2] = srcPixel[cb];
                }
            }
        }

        st->applier.ApplyRgba8(chunk.data(), chunkWidth, chunkHeight, (int)rowSize, strength / 100.f, gray);

        for (int y = ir.t; y < ir.b; y++) {
            uint8_t* dstRow = (uint8_t*)dstAddr + (size_t)(y - blk.t) * (size_t)dstRowBytes;
            const uint8_t* chunkRow = chunk.data() + (size_t)(y - ir.t) * rowSize;
            const uint8_t* selectionRow = saddr && y >= selectionRect.t && y < selectionRect.b
                ? (const uint8_t*)saddr + (size_t)(y - blk.t) * (size_t)sRow : nullptr;
            for (int x = ir.l; x < ir.r; x++) {
                uint8_t* dstPixel = dstRow + (size_t)(x - blk.l) * (size_t)dstPixelBytes;
                const uint8_t* outPixel = chunkRow + (size_t)(x - ir.l) * 4u;

                if (hasSelection) {
                    int s = 0;
                    if (selectionRow && x >= selectionRect.l && x < selectionRect.r)
                        s = selectionRow[(size_t)(x - blk.l) * (size_t)sPixel];
                    if (s <= 0) continue;
                    if (s < 255) {
                        if (gray) {
                            dstPixel[dcr] = (uint8_t)(((int)outPixel[0] * s + (int)dstPixel[dcr] * (255 - s)) / 255);
                        } else {
                            dstPixel[dcr] = (uint8_t)(((int)outPixel[0] * s + (int)dstPixel[dcr] * (255 - s)) / 255);
                            dstPixel[dcg] = (uint8_t)(((int)outPixel[1] * s + (int)dstPixel[dcg] * (255 - s)) / 255);
                            dstPixel[dcb] = (uint8_t)(((int)outPixel[2] * s + (int)dstPixel[dcb] * (255 - s)) / 255);
                        }
                        continue;
                    }
                }

                if (gray) {
                    dstPixel[dcr] = outPixel[0];
                } else {
                    dstPixel[dcr] = outPixel[0];
                    dstPixel[dcg] = outPixel[1];
                    dstPixel[dcb] = outPixel[2];
                }
            }
        }

        if (frr->updateDestinationOffscreenRectProc) {
            TriglavPlugInRect ur = ToSdk(ir);
            frr->updateDestinationOffscreenRectProc(host, &ur);
        }
        done++;
        if (frr->setProgressDoneProc) frr->setProgressDoneProc(host, (TriglavPlugInInt)done);
    }

    if (frr->processProc) {
        TriglavPlugInInt processResult = kTriglavPlugInFilterRunProcessResultContinue;
        st->activeProcessState = kTriglavPlugInFilterRunProcessStateContinue;
        frr->processProc(&processResult, host, kTriglavPlugInFilterRunProcessStateContinue);
        st->activeProcessState = 0;
        if (processResult == kTriglavPlugInFilterRunProcessResultRestart) {
            if (restartRequested) *restartRequested = true;
            *result = kTriglavPlugInCallResultSuccess;
            return;
        }
        if (processResult == kTriglavPlugInFilterRunProcessResultExit) {
            *result = kTriglavPlugInCallResultSuccess;
            return;
        }
    }

    if (frr->processProc) {
        TriglavPlugInInt pe = kTriglavPlugInFilterRunProcessResultContinue;
        st->activeProcessState = kTriglavPlugInFilterRunProcessStateEnd;
        frr->processProc(&pe, host, kTriglavPlugInFilterRunProcessStateEnd);
        st->activeProcessState = 0;
        if (pe == kTriglavPlugInFilterRunProcessResultRestart) {
            if (restartRequested) *restartRequested = true;
            *result = kTriglavPlugInCallResultSuccess;
            return;
        }
        if (pe == kTriglavPlugInFilterRunProcessResultExit) {
            *result = kTriglavPlugInCallResultSuccess;
            return;
        }
    }

    if (st->lastSavedPath != path) {
        SaveLastPath(path);
        st->lastSavedPath = path;
    }
    *result = kTriglavPlugInCallResultSuccess;
    LogLine("done: %dx%d strength=%.0f lut=%s", (int)w, (int)h, strength, st->applier.summary().c_str());
}

static void RunFilter(PluginState* st, TriglavPlugInServer* server, TriglavPlugInInt* result) {
    if (!st) {
        *result = kTriglavPlugInCallResultFailed;
        return;
    }
    if (st->inRun) {
        *result = kTriglavPlugInCallResultSuccess;
        return;
    }
    struct RunGuard {
        bool* flag;
        explicit RunGuard(bool* value) : flag(value) { *flag = true; }
        ~RunGuard() { *flag = false; }
    } guard(&st->inRun);
    bool callStart = true;
    for (;;) {
        // Coalesce reentrant slider notifications only within this processing
        // pass. A Restart begins a new pass and must accept another edit.
        st->modifyIssuedThisPass = false;
        bool restartRequested = false;
        RunFilterOnce(st, server, result, &restartRequested, callStart);
        callStart = false;

        if (st->browseRequested) {
            st->browseRequested = false;
            ChooseAndRememberLut(st);
            restartRequested = true;
        }
        if (!restartRequested) return;
    }
}

// -----------------------------------------------------------------------------
// 初始化
// -----------------------------------------------------------------------------

static void ModuleTerminate(PluginState** data) {
    if (data && *data) {
        delete *data;
        *data = nullptr;
    }
    g_state = nullptr;
}

static void ModuleInitialize(TriglavPlugInInt* result, TriglavPlugInPtr* data, TriglavPlugInServer* server) {
    *result = kTriglavPlugInCallResultFailed;
    if (!data) return;
    *data = nullptr;
    if (!server) return;

    TriglavPlugInModuleInitializeRecord* mir = server->recordSuite.moduleInitializeRecord;
    TriglavPlugInStringService* ss = server->serviceSuite.stringService;
    if (!mir || !ss || !mir->getHostVersionProc || !mir->setModuleIDProc || !mir->setModuleKindProc ||
        !ss->createWithAsciiStringProc || !ss->releaseProc) {
        LogLine("module init: records missing");
        return;
    }

    TriglavPlugInInt hostVersion = 0;
    if (mir->getHostVersionProc(&hostVersion, server->hostObject) != kTriglavPlugInAPIResultSuccess) return;
    LogLine("module init: host version=%ld", (long)hostVersion);
    if (hostVersion < 1) return;

    TriglavPlugInStringObject id = nullptr;
    if (ss->createWithAsciiStringProc(&id, kModuleID, (TriglavPlugInInt)strlen(kModuleID)) != kTriglavPlugInAPIResultSuccess || !id)
        return;
    mir->setModuleIDProc(server->hostObject, id);
    ss->releaseProc(id);

    if (mir->setModuleKindProc(server->hostObject, kTriglavPlugInModuleSwitchKindFilter) != kTriglavPlugInAPIResultSuccess)
        return;

    PluginState* st = new (std::nothrow) PluginState();
    if (!st) return;
    st->dllDir = GetDllDir();
    st->hostVersion = (int)hostVersion;

    g_state = st;
    st->lastSavedPath = LoadLastPath();

    *data = st;
    *result = kTriglavPlugInCallResultSuccess;
    LogLine("plugin init: dllDir=%s", WideToUtf8(st->dllDir).c_str());
}

// 属性回调只处理强度重跑请求与文件选择按钮。
// 回调里不回写属性值，避免宿主在通知栈里重建控件。
static void TRIGLAV_PLUGIN_CALLBACK PropertyCallBack(TriglavPlugInInt* result,
                                                     TriglavPlugInPropertyObject,
                                                     const TriglavPlugInInt itemKey,
                                                     const TriglavPlugInInt notify,
                                                     TriglavPlugInPtr data) {
    if (!result) return;
    *result = kTriglavPlugInPropertyCallBackResultNoModify;

    PluginState* st = (PluginState*)data;
    if (itemKey == kPropStrength && notify == kTriglavPlugInPropertyCallBackNotifyValueChanged) {
        // The host may invoke this callback reentrantly from processProc. Do not
        // call property service getters here. FilterRun reads the actual value.
        // The callback also fires during Start as the host validates the current
        // property object. Treating that notification as an edit requests an
        // unnecessary Restart on every pass.
        bool modify = st && st->hasLiveStrength &&
            st->activeProcessState != kTriglavPlugInFilterRunProcessStateStart &&
            // Coalesce only while a FilterRun is pumping callbacks. Outside that
            // run, every user edit must request a new pass.
            (!st->inRun || !st->modifyIssuedThisPass);
        if (modify) {
            *result = kTriglavPlugInPropertyCallBackResultModify;
            if (st->inRun) st->modifyIssuedThisPass = true;
        }
        return;
    }

    if (itemKey != kPropBrowse) {
        return;
    }
    if (notify == kTriglavPlugInPropertyCallBackNotifyValueCheck) {
        return;
    }

    if (!st || st->dialogOpen) return;

    bool pushed = notify == kTriglavPlugInPropertyCallBackNotifyButtonPushed;
    if (!pushed) {
        return;
    }

    if (st->inRun) {
        st->browseRequested = true;
        // A browse click must request a restart even if a strength change has
        // already used this run's coalesced Modify. Otherwise End can return
        // Exit and the picker is opened only after the host closes the dialog.
        *result = kTriglavPlugInPropertyCallBackResultModify;
        st->modifyIssuedThisPass = true;
        return;
    }

    if (ChooseAndRememberLut(st))
        *result = kTriglavPlugInPropertyCallBackResultModify;
}

struct PropDef {
    int key;
    int stringId;
    char accessKey;
    double def;
    double minV;
    double maxV;
};

static const PropDef kDecimalProps[] = {
    { kPropStrength, kStrStrength, 0, 100.0, 0.0, 100.0 },
};

static void FilterInitialize(TriglavPlugInInt* result, TriglavPlugInServer* server) {
    *result = kTriglavPlugInCallResultFailed;
    if (!server) return;

    TriglavPlugInFilterInitializeRecord* fir = server->recordSuite.filterInitializeRecord;
    TriglavPlugInStringService* ss = server->serviceSuite.stringService;
    TriglavPlugInPropertyService* ps = server->serviceSuite.propertyService;
    if (!fir || !ss || !ps || !fir->setFilterCategoryNameProc || !fir->setFilterNameProc ||
        !fir->setTargetKindsProc || !ss->createWithStringIDProc || !ss->releaseProc ||
        !ps->createProc || !ps->releaseProc || !ps->addItemProc) {
        LogLine("filter init: records missing");
        return;
    }

    TriglavPlugInStringObject category = nullptr;
    TriglavPlugInStringObject name = nullptr;
    ss->createWithStringIDProc(&category, kStrCategory, server->hostObject);
    ss->createWithStringIDProc(&name, kStrName, server->hostObject);
    if (!category || !name) {
        if (category) ss->releaseProc(category);
        if (name) ss->releaseProc(name);
        LogLine("filter init: name strings missing");
        return;
    }

    fir->setFilterCategoryNameProc(server->hostObject, category, 'l');
    // 不设快捷键：accessKey 传 0
    fir->setFilterNameProc(server->hostObject, name, 0);
    // The button and preview path are the verified production configuration.
    if (fir->setCanPreviewProc)
        fir->setCanPreviewProc(server->hostObject, kTriglavPlugInBoolTrue);

    TriglavPlugInInt kinds[2] = {
        kTriglavPlugInFilterTargetKindRasterLayerRGBAlpha,
        kTriglavPlugInFilterTargetKindRasterLayerGrayAlpha
    };
    fir->setTargetKindsProc(server->hostObject, kinds, 2);

    PluginState* st = g_state;
    if (!st) {
        LogLine("filter init: no module state");
        return;
    }
    // The service pointers passed during filter initialization are the ones whose
    // lifetime covers the property callback. Do not use ModuleInitialize's copies.
    st->hasLiveStrength = false;
    LogLine("filter init: begin");

    TriglavPlugInPropertyObject prop = nullptr;
    bool ok = false;
    if (ps->createProc(&prop) == kTriglavPlugInAPIResultSuccess && prop) {
        ok = true;

        // LUT file button. Keep the verified Decimal + PushButton combination.
        if (ok) {
            TriglavPlugInStringObject capBrowse = nullptr;
            ss->createWithStringIDProc(&capBrowse, kStrBrowse, server->hostObject);

            TriglavPlugInInt r = kTriglavPlugInAPIResultFailed;
            if (capBrowse) {
                r = ps->addItemProc(prop, kPropBrowse, kTriglavPlugInPropertyValueTypeDecimal,
                                    kTriglavPlugInPropertyValueKindDefault,
                                    kTriglavPlugInPropertyInputKindPushButton, capBrowse, 0);
            }
            if (r == kTriglavPlugInAPIResultSuccess) {
                if (ps->setDecimalMinValueProc) ps->setDecimalMinValueProc(prop, kPropBrowse, 0.0);
                if (ps->setDecimalMaxValueProc) ps->setDecimalMaxValueProc(prop, kPropBrowse, 1.0);
                if (ps->setDecimalDefaultValueProc) ps->setDecimalDefaultValueProc(prop, kPropBrowse, 0.0);
                if (ps->setDecimalValueProc) ps->setDecimalValueProc(prop, kPropBrowse, 0.0);
                LogLine("filter init: browse item added");
            } else {
                LogLine("filter init: browse item add failed");
            }
            if (capBrowse) ss->releaseProc(capBrowse);
        }

        // 3) 强度
        for (const PropDef& d : kDecimalProps) {
            TriglavPlugInStringObject cap = nullptr;
            ss->createWithStringIDProc(&cap, d.stringId, server->hostObject);
            if (!cap) { ok = false; break; }
            if (ps->addItemProc(prop, d.key, kTriglavPlugInPropertyValueTypeDecimal,
                                kTriglavPlugInPropertyValueKindDefault,
                                kTriglavPlugInPropertyInputKindDefault, cap, d.accessKey) != kTriglavPlugInAPIResultSuccess) {
                ok = false;
                ss->releaseProc(cap);
                break;
            }
            if (ps->setDecimalMinValueProc) ps->setDecimalMinValueProc(prop, d.key, d.minV);
            if (ps->setDecimalMaxValueProc) ps->setDecimalMaxValueProc(prop, d.key, d.maxV);
            if (ps->setDecimalDefaultValueProc) ps->setDecimalDefaultValueProc(prop, d.key, d.def);
            if (ps->setDecimalValueProc) ps->setDecimalValueProc(prop, d.key, d.def);
            ss->releaseProc(cap);
        }
        LogLine("filter init: strength added");

        // Deliberately do not call setItemStoreValueProc. On CSP 5.1.1 it caused
        // the LightGrade property dialog to crash during initialization, and it
        // also made persisted values lag behind the current slider value.

        if (ok && st && st->hostVersion >= 2 && fir->setPropertyProc && fir->setPropertyCallBackProc) {
            LogLine("filter init: attach property + callback");
            fir->setPropertyProc(server->hostObject, prop);
            fir->setPropertyCallBackProc(server->hostObject, PropertyCallBack, st);
        } else if (ok) {
            LogLine("filter init: property callback unavailable, skip");
            ok = false;
        }

        ps->releaseProc(prop);
    }

    ss->releaseProc(category);
    ss->releaseProc(name);

    if (!ok) {
        LogLine("filter init: property setup failed");
        return;
    }
    *result = kTriglavPlugInCallResultSuccess;
    LogLine("filter registered");
}

// -----------------------------------------------------------------------------
// 入口
// -----------------------------------------------------------------------------

extern "C" __declspec(dllexport)
void TRIGLAV_PLUGIN_CALLBACK TriglavPluginCall(TriglavPlugInInt* result,
                                               TriglavPlugInPtr* data,
                                               const TriglavPlugInInt selector,
                                               TriglavPlugInServer* pluginServer,
                                               TriglavPlugInPtr) {
    if (!result) return;
    try {
        *result = kTriglavPlugInCallResultSuccess;
        switch (selector) {
            case kTriglavPlugInSelectorModuleInitialize:
                ModuleInitialize(result, data, pluginServer);
                break;
            case kTriglavPlugInSelectorModuleTerminate:
                ModuleTerminate((PluginState**)data);
                break;
            case kTriglavPlugInSelectorFilterInitialize:
                FilterInitialize(result, pluginServer);
                break;
            case kTriglavPlugInSelectorFilterRun:
                if (!pluginServer) { *result = kTriglavPlugInCallResultFailed; break; }
                RunFilter(g_state, pluginServer, result);
                break;
            case kTriglavPlugInSelectorFilterTerminate:
                break;
            default:
                break;
        }
    } catch (const std::bad_alloc&) {
        LogLine("exception: bad_alloc");
        *result = kTriglavPlugInCallResultFailed;
    } catch (...) {
        LogLine("exception: unknown");
        *result = kTriglavPlugInCallResultFailed;
    }
}

BOOL WINAPI DllMain(HINSTANCE hinst, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        g_hinst = hinst;
        DisableThreadLibraryCalls(hinst);
    }
    return TRUE;
}
