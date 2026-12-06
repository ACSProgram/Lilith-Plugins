// LightGrade：CSP 滤镜插件，Lightroom Basic 面板风格的 RGB 调色。
// 依赖官方 TriglavPlugInSDK；UI 由 CSP 根据 property 自动生成。
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <exception>
#include <new>
#include <string>
#include <vector>

#include "TriglavPlugInSDK/TriglavPlugInSDK.h"
#include "grade_core.h"

static const char* kModuleID = "C4B1E0A7-2D35-4F19-9A6E-7B3C5D8E1F42";

static HINSTANCE g_hinst = nullptr;

struct PluginState {
    std::wstring dllDir;
    int hostVersion = 0;
    std::wstring lastError;
};

static PluginState* g_state = nullptr;

// property 的 itemKey
enum {
    kPropProfile = 1,
    kPropTemp,
    kPropTint,
    kPropExposure,
    kPropContrast,
    kPropHighlights,
    kPropShadows,
    kPropWhites,
    kPropBlacks,
    kPropTexture,
    kPropClarity,
    kPropDehaze,
    kPropVibrance,
    kPropSaturation,
    kPropCount
};

// string 资源 ID
enum {
    kStrCategory = 101,
    kStrName = 102,
    kStrProfile = 103,
    kStrTemp = 104,
    kStrTint = 105,
    kStrExposure = 106,
    kStrContrast = 107,
    kStrHighlights = 108,
    kStrShadows = 109,
    kStrWhites = 110,
    kStrBlacks = 111,
    kStrTexture = 112,
    kStrClarity = 113,
    kStrDehaze = 114,
    kStrVibrance = 115,
    kStrSaturation = 116,
    kStrProfileColor = 117,
    kStrProfileNeutral = 118,
    kStrProfilePortrait = 119,
    kStrProfileFlat = 120
};

static void LogLine(const char* fmt, ...) {
    std::wstring path;
    wchar_t local[MAX_PATH] = {};
    DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", local, MAX_PATH);
    if (n > 0 && n < MAX_PATH) path = std::wstring(local) + L"\\Lilith-LightGrade.log";
    else if (g_state && !g_state->dllDir.empty()) path = g_state->dllDir + L"\\LightGrade.log";
    else path = L"LightGrade.log";

    FILE* f = _wfopen(path.c_str(), L"a");
    if (!f) return;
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

static std::wstring GetDllDir() {
    wchar_t path[MAX_PATH] = {};
    if (!g_hinst) return std::wstring();
    if (!GetModuleFileNameW(g_hinst, path, MAX_PATH)) return std::wstring();
    std::wstring p = path;
    size_t pos = p.find_last_of(L"\\/");
    if (pos == std::wstring::npos) return std::wstring();
    return p.substr(0, pos);
}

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

// 属性读取
static float GetDecimal(TriglavPlugInPropertyService* ps, TriglavPlugInPropertyObject prop,
                        int key, float def) {
    if (!ps || !prop || !ps->getDecimalValueProc) return def;
    TriglavPlugInDouble v = def;
    if (ps->getDecimalValueProc(&v, prop, key) != kTriglavPlugInAPIResultSuccess) return def;
    return (float)v;
}

static void ReadParams(TriglavPlugInServer* server, GradeParams& p) {
    TriglavPlugInPropertyObject prop = nullptr;
    TriglavPlugInFilterRunRecord* frr = server->recordSuite.filterRunRecord;
    if (!frr || !frr->getPropertyProc) return;
    if (frr->getPropertyProc(&prop, server->hostObject) != kTriglavPlugInAPIResultSuccess || !prop) return;

    TriglavPlugInPropertyService* ps = server->serviceSuite.propertyService;
    TriglavPlugInPropertyService2* ps2 = server->serviceSuite.propertyService2;

    int profile = 0;
    bool gotProfile = false;
    if (ps2 && ps2->getEnumerationValueProc) {
        TriglavPlugInInt v = 0;
        if (ps2->getEnumerationValueProc(&v, prop, kPropProfile) == kTriglavPlugInAPIResultSuccess) {
            profile = (int)v;
            gotProfile = true;
        }
    }
    if (!gotProfile && ps && ps->getIntegerValueProc) {
        TriglavPlugInInt v = 0;
        if (ps->getIntegerValueProc(&v, prop, kPropProfile) == kTriglavPlugInAPIResultSuccess) profile = (int)v;
    }
    p.profile = (profile >= 0 && profile <= 3) ? profile : 0;

    p.temp       = GetDecimal(ps, prop, kPropTemp, 0.f);
    p.tint       = GetDecimal(ps, prop, kPropTint, 0.f);
    p.exposure   = GetDecimal(ps, prop, kPropExposure, 0.f);
    p.contrast   = GetDecimal(ps, prop, kPropContrast, 0.f);
    p.highlights = GetDecimal(ps, prop, kPropHighlights, 0.f);
    p.shadows    = GetDecimal(ps, prop, kPropShadows, 0.f);
    p.whites     = GetDecimal(ps, prop, kPropWhites, 0.f);
    p.blacks     = GetDecimal(ps, prop, kPropBlacks, 0.f);
    p.texture    = GetDecimal(ps, prop, kPropTexture, 0.f);
    p.clarity    = GetDecimal(ps, prop, kPropClarity, 0.f);
    p.dehaze     = GetDecimal(ps, prop, kPropDehaze, 0.f);
    p.vibrance   = GetDecimal(ps, prop, kPropVibrance, 0.f);
    p.saturation = GetDecimal(ps, prop, kPropSaturation, 0.f);
}

static void Fail(PluginState* st, const wchar_t* msg) {
    if (st) st->lastError = msg;
    LogLine("ERROR: %s", WideToUtf8(msg).c_str());
}

// -----------------------------------------------------------------------------
// 整块 offscreen 拷贝到插件 bitmap：块路径在稀疏图层上会产生海量小块，
// 一次 1.6MP 图层能跑出几十秒。bitmap 拷贝是一次 memcpy 级别的操作。
static bool CopyOffscreenToBitmap(TriglavPlugInBitmapService* bs, TriglavPlugInOffscreenService* os,
                                  TriglavPlugInOffscreenObject obj, const RectI& rect,
                                  int w, int h, int depth,
                                  TriglavPlugInBitmapObject* outBmp, void** outAddr,
                                  TriglavPlugInInt* outRow, TriglavPlugInInt* outPix) {
    if (!outBmp || !outAddr || !outRow || !outPix) return false;
    *outBmp = nullptr; *outAddr = nullptr; *outRow = 0; *outPix = 0;
    if (!bs || !bs->createProc || !bs->getAddressProc || !bs->getRowBytesProc ||
        !bs->getPixelBytesProc || !bs->releaseProc || !os || !os->getBitmapProc) return false;

    TriglavPlugInBitmapObject bmp = nullptr;
    if (bs->createProc(&bmp, w, h, depth, kTriglavPlugInBitmapScanlineHorizontalLeftTop) != kTriglavPlugInAPIResultSuccess || !bmp)
        return false;

    TriglavPlugInPoint bp = { 0, 0 };
    TriglavPlugInPoint op = { rect.l, rect.t };
    if (os->getBitmapProc(bmp, &bp, obj, &op, w, h, kTriglavPlugInOffscreenCopyModeNormal) != kTriglavPlugInAPIResultSuccess) {
        bs->releaseProc(bmp);
        return false;
    }

    void* addr = nullptr;
    TriglavPlugInInt rowBytes = 0, pixelBytes = 0;
    if (bs->getAddressProc(&addr, bmp, &bp) != kTriglavPlugInAPIResultSuccess || !addr) {
        bs->releaseProc(bmp);
        return false;
    }
    bs->getRowBytesProc(&rowBytes, bmp);
    bs->getPixelBytesProc(&pixelBytes, bmp);
    if (rowBytes <= 0 || pixelBytes <= 0) {
        bs->releaseProc(bmp);
        return false;
    }
    *outBmp = bmp; *outAddr = addr; *outRow = rowBytes; *outPix = pixelBytes;
    return true;
}

// 执行
// -----------------------------------------------------------------------------

static void RunFilter(PluginState* st, TriglavPlugInServer* server, TriglavPlugInInt* result) {
    *result = kTriglavPlugInCallResultFailed;

    TriglavPlugInHostObject host = server->hostObject;
    TriglavPlugInFilterRunRecord* frr = server->recordSuite.filterRunRecord;
    TriglavPlugInOffscreenService* os = server->serviceSuite.offscreenService;
    if (!frr || !os || !frr->getSourceOffscreenProc || !frr->getDestinationOffscreenProc) {
        Fail(st, L"宿主滤镜接口不完整");
        return;
    }

    TriglavPlugInBool maskSelected = kTriglavPlugInBoolFalse;
    if (frr->isLayerMaskSelectedProc) frr->isLayerMaskSelectedProc(&maskSelected, host);
    if (maskSelected) {
        Fail(st, L"当前选中的是图层蒙版，请选中图像图层");
        return;
    }

    if (frr->processProc) {
        TriglavPlugInInt state = kTriglavPlugInFilterRunProcessResultContinue;
        frr->processProc(&state, host, kTriglavPlugInFilterRunProcessStateStart);
        if (state == kTriglavPlugInFilterRunProcessResultExit ||
            state == kTriglavPlugInFilterRunProcessResultRestart) {
            *result = kTriglavPlugInCallResultSuccess;
            return;
        }
    }

    GradeParams params;
    ReadParams(server, params);
    auto t0 = std::chrono::steady_clock::now();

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
    if ((long long)w * h > 64000000LL) {
        Fail(st, L"图层过大（>64MP），已拒绝处理");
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
        Fail(st, L"只支持彩色或灰度栅格图层");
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

    // 1) 源 -> 连续 RGBA 缓冲（整幅 bitmap 拷贝）
    const size_t W = (size_t)w, H = (size_t)h;
    std::vector<uint8_t> buf(W * H * 4, 255);

    TriglavPlugInBitmapService* bs = server->serviceSuite.bitmapService;
    TriglavPlugInBitmapObject srcBmp = nullptr;
    void* sbAddr = nullptr;
    TriglavPlugInInt sbRow = 0, sbPix = 0;
    if (!CopyOffscreenToBitmap(bs, os, src, rect, (int)W, (int)H, 32, &srcBmp, &sbAddr, &sbRow, &sbPix)) {
        Fail(st, L"读取源图层失败");
        return;
    }

    if ((int)(std::max)({ (int)cr, (int)cg, (int)cb }) >= (int)sbPix) {
        bs->releaseProc(srcBmp);
        Fail(st, L"通道数与像素大小不匹配");
        return;
    }

    for (int y = 0; y < (int)H; y++) {
        const uint8_t* row = (const uint8_t*)sbAddr + (size_t)y * (size_t)sbRow;
        uint8_t* drow = buf.data() + (size_t)y * W * 4;
        for (int x = 0; x < (int)W; x++) {
            const uint8_t* px = row + (size_t)x * (size_t)sbPix;
            if (gray) {
                drow[x * 4] = drow[x * 4 + 1] = drow[x * 4 + 2] = px[cr];
            } else {
                drow[x * 4] = px[cr];
                drow[x * 4 + 1] = px[cg];
                drow[x * 4 + 2] = px[cb];
            }
        }
    }
    bs->releaseProc(srcBmp);

    // 2) 调色
    std::string err;
    if (!GradeRgba8(buf.data(), (int)w, (int)h, (int)W * 4, params, &err)) {
        Fail(st, L"调色计算失败");
        LogLine("grade failed: %s", err.c_str());
        return;
    }

    if (frr->processProc) {
        TriglavPlugInInt pr = kTriglavPlugInFilterRunProcessResultContinue;
        frr->processProc(&pr, host, kTriglavPlugInFilterRunProcessStateContinue);
        if (pr == kTriglavPlugInFilterRunProcessResultExit ||
            pr == kTriglavPlugInFilterRunProcessResultRestart) {
            *result = kTriglavPlugInCallResultSuccess;
            return;
        }
    }

    // 3) 写回（只写选区内）
    RectI writeRect = hasSelection ? Intersect(rect, selRect) : rect;
    if (Empty(writeRect)) {
        if (frr->processProc) {
            TriglavPlugInInt pe = kTriglavPlugInFilterRunProcessResultContinue;
            frr->processProc(&pe, host, kTriglavPlugInFilterRunProcessStateEnd);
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

    // 目标整幅 bitmap
    TriglavPlugInBitmapObject dstBmp = nullptr;
    void* dbAddr = nullptr;
    TriglavPlugInInt dbRow = 0, dbPix = 0;
    if (!CopyOffscreenToBitmap(bs, os, dst, rect, (int)W, (int)H, 32, &dstBmp, &dbAddr, &dbRow, &dbPix)) {
        Fail(st, L"读取目标图层失败");
        return;
    }
    if ((int)(std::max)({ (int)dcr, (int)dcg, (int)dcb }) >= (int)dbPix) {
        bs->releaseProc(dstBmp);
        Fail(st, L"目标通道数与像素大小不匹配");
        return;
    }

    // 选区蒙版（8bit）
    TriglavPlugInBitmapObject selBmp = nullptr;
    void* slAddr = nullptr;
    TriglavPlugInInt slRow = 0, slPix = 0;
    bool selMaskOk = false;
    if (hasSelection && selObj) {
        selMaskOk = CopyOffscreenToBitmap(bs, os, selObj, rect, (int)W, (int)H, 8, &selBmp, &slAddr, &slRow, &slPix);
        if (!selMaskOk) {
            bs->releaseProc(dstBmp);
            Fail(st, L"读取选区蒙版失败");
            return;
        }
    }

    const int rows = writeRect.b - writeRect.t;
    if (frr->setProgressTotalProc) frr->setProgressTotalProc(host, (TriglavPlugInInt)((rows + 63) / 64));
    int done = 0;
    bool cancelled = false;

    for (int y = writeRect.t; y < writeRect.b; y++) {
        if (((y - writeRect.t) & 63) == 0 && frr->processProc) {
            TriglavPlugInInt pr = kTriglavPlugInFilterRunProcessResultContinue;
            frr->processProc(&pr, host, kTriglavPlugInFilterRunProcessStateContinue);
            if (pr == kTriglavPlugInFilterRunProcessResultExit ||
                pr == kTriglavPlugInFilterRunProcessResultRestart) {
                cancelled = true;
                break;
            }
        }

        uint8_t* drow = (uint8_t*)dbAddr + (size_t)(y - rect.t) * (size_t)dbRow;
        const uint8_t* brow = buf.data() + ((size_t)(y - rect.t) * W + (size_t)(writeRect.l - rect.l)) * 4;
        const uint8_t* srow = selMaskOk ? ((const uint8_t*)slAddr + (size_t)(y - rect.t) * (size_t)slRow) : nullptr;

        for (int x = writeRect.l; x < writeRect.r; x++) {
            uint8_t* dp = drow + (size_t)(x - rect.l) * (size_t)dbPix;
            const uint8_t* bp = brow + (size_t)(x - writeRect.l) * 4;

            int s = 255;
            if (srow) s = srow[(size_t)(x - rect.l) * (size_t)slPix];
            if (s <= 0) continue;
            if (s < 255) {
                dp[dcr] = (uint8_t)(((int)bp[0] * s + (int)dp[dcr] * (255 - s)) / 255);
                dp[dcg] = (uint8_t)(((int)bp[1] * s + (int)dp[dcg] * (255 - s)) / 255);
                dp[dcb] = (uint8_t)(((int)bp[2] * s + (int)dp[dcb] * (255 - s)) / 255);
                continue;
            }
            dp[dcr] = bp[0];
            dp[dcg] = bp[1];
            dp[dcb] = bp[2];
        }

        if (((y - writeRect.t) & 63) == 63) {
            done++;
            if (frr->setProgressDoneProc) frr->setProgressDoneProc(host, (TriglavPlugInInt)done);
        }
    }

    if (selBmp) bs->releaseProc(selBmp);

    if (cancelled) {
        bs->releaseProc(dstBmp);
    } else {
        TriglavPlugInPoint bp = { 0, 0 };
        TriglavPlugInPoint op = { rect.l, rect.t };
        os->setBitmapProc(dst, &op, dstBmp, &bp, (int)W, (int)H, kTriglavPlugInOffscreenCopyModeNormal);
        bs->releaseProc(dstBmp);
        if (frr->updateDestinationOffscreenRectProc) {
            TriglavPlugInRect ur = ToSdk(writeRect);
            frr->updateDestinationOffscreenRectProc(host, &ur);
        }
    }

    // 宿主让 Exit/Restart 时不能发 End：End 表示「这次运行正常结束」，
    // 发出去会让 CSP 把预览运行当成完成，取消预览/改参数就会直接把对话框关掉。
    if (cancelled) {
        *result = kTriglavPlugInCallResultSuccess;
        LogLine("run cancelled by host after %d blocks", done);
        return;
    }

    if (frr->processProc) {
        TriglavPlugInInt pe = kTriglavPlugInFilterRunProcessResultContinue;
        frr->processProc(&pe, host, kTriglavPlugInFilterRunProcessStateEnd);
    }

    *result = kTriglavPlugInCallResultSuccess;
    double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    LogLine("v0.3 run %dx%d %.0fms prof=%d t=%.1f/%.1f exp=%.2f con=%.0f hi=%.0f sh=%.0f wh=%.0f bl=%.0f tex=%.0f cla=%.0f deh=%.0f vib=%.0f sat=%.0f sel=%d",
            (int)w, (int)h, ms, params.profile, params.temp, params.tint, params.exposure,
            params.contrast, params.highlights, params.shadows, params.whites, params.blacks,
            params.texture, params.clarity, params.dehaze, params.vibrance, params.saturation,
            hasSelection ? 1 : 0);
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

    *data = st;
    g_state = st;
    *result = kTriglavPlugInCallResultSuccess;
    LogLine("plugin init: dllDir=%s", WideToUtf8(st->dllDir).c_str());
}

static void TRIGLAV_PLUGIN_CALLBACK PropertyCallBack(TriglavPlugInInt* result,
                                                     TriglavPlugInPropertyObject,
                                                     const TriglavPlugInInt,
                                                     const TriglavPlugInInt,
                                                     TriglavPlugInPtr) {
    if (result) *result = kTriglavPlugInPropertyCallBackResultNoModify;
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
    { kPropTemp,       kStrTemp,       't', 0.0,  -100.0, 100.0 },
    { kPropTint,       kStrTint,       'y', 0.0,  -100.0, 100.0 },
    { kPropExposure,   kStrExposure,   'e', 0.0,  -5.0,   5.0   },
    { kPropContrast,   kStrContrast,   'c', 0.0,  -100.0, 100.0 },
    { kPropHighlights, kStrHighlights, 'h', 0.0,  -100.0, 100.0 },
    { kPropShadows,    kStrShadows,    's', 0.0,  -100.0, 100.0 },
    { kPropWhites,     kStrWhites,     'w', 0.0,  -100.0, 100.0 },
    { kPropBlacks,     kStrBlacks,     'b', 0.0,  -100.0, 100.0 },
    { kPropTexture,    kStrTexture,    'x', 0.0,  -100.0, 100.0 },
    { kPropClarity,    kStrClarity,    'k', 0.0,  -100.0, 100.0 },
    { kPropDehaze,     kStrDehaze,     'd', 0.0,  -100.0, 100.0 },
    { kPropVibrance,   kStrVibrance,   'v', 0.0,  -100.0, 100.0 },
    { kPropSaturation, kStrSaturation, 'a', 0.0,  -100.0, 100.0 },
};

static void FilterInitialize(TriglavPlugInInt* result, TriglavPlugInServer* server) {
    *result = kTriglavPlugInCallResultFailed;
    if (!server) return;

    TriglavPlugInFilterInitializeRecord* fir = server->recordSuite.filterInitializeRecord;
    TriglavPlugInStringService* ss = server->serviceSuite.stringService;
    TriglavPlugInPropertyService* ps = server->serviceSuite.propertyService;
    TriglavPlugInPropertyService2* ps2 = server->serviceSuite.propertyService2;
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
    fir->setFilterNameProc(server->hostObject, name, 0);
    if (fir->setCanPreviewProc) fir->setCanPreviewProc(server->hostObject, kTriglavPlugInBoolTrue);

    TriglavPlugInInt kinds[2] = {
        kTriglavPlugInFilterTargetKindRasterLayerRGBAlpha,
        kTriglavPlugInFilterTargetKindRasterLayerGrayAlpha
    };
    fir->setTargetKindsProc(server->hostObject, kinds, 2);

    TriglavPlugInPropertyObject prop = nullptr;
    bool ok = false;
    if (ps->createProc(&prop) == kTriglavPlugInAPIResultSuccess && prop) {
        ok = true;

        // 配置文件（枚举，退化时用整数）
        TriglavPlugInStringObject pcap = nullptr;
        ss->createWithStringIDProc(&pcap, kStrProfile, server->hostObject);
        bool enumOk = false;
        if (ps2 && ps2->addEnumerationItemProc && ps2->setEnumerationDefaultValueProc) {
            if (ps->addItemProc(prop, kPropProfile, kTriglavPlugInPropertyValueTypeEnumeration,
                                kTriglavPlugInPropertyValueKindDefault, kTriglavPlugInPropertyInputKindDefault,
                                pcap, 'p') == kTriglavPlugInAPIResultSuccess) {
                TriglavPlugInStringObject cap = nullptr;
                ss->createWithStringIDProc(&cap, kStrProfileColor, server->hostObject);
                if (cap) { ps2->addEnumerationItemProc(prop, kPropProfile, 0, cap, '1'); ss->releaseProc(cap); }
                cap = nullptr;
                ss->createWithStringIDProc(&cap, kStrProfileNeutral, server->hostObject);
                if (cap) { ps2->addEnumerationItemProc(prop, kPropProfile, 1, cap, '2'); ss->releaseProc(cap); }
                cap = nullptr;
                ss->createWithStringIDProc(&cap, kStrProfilePortrait, server->hostObject);
                if (cap) { ps2->addEnumerationItemProc(prop, kPropProfile, 2, cap, '3'); ss->releaseProc(cap); }
                cap = nullptr;
                ss->createWithStringIDProc(&cap, kStrProfileFlat, server->hostObject);
                if (cap) { ps2->addEnumerationItemProc(prop, kPropProfile, 3, cap, '4'); ss->releaseProc(cap); }
                ps2->setEnumerationDefaultValueProc(prop, kPropProfile, 0);
                if (ps2->setEnumerationValueProc) ps2->setEnumerationValueProc(prop, kPropProfile, 0);
                enumOk = true;
            }
        }
        if (!enumOk) {
            ps->addItemProc(prop, kPropProfile, kTriglavPlugInPropertyValueTypeInteger,
                            kTriglavPlugInPropertyValueKindDefault, kTriglavPlugInPropertyInputKindDefault,
                            pcap, 'p');
            if (ps->setIntegerMinValueProc) ps->setIntegerMinValueProc(prop, kPropProfile, 0);
            if (ps->setIntegerMaxValueProc) ps->setIntegerMaxValueProc(prop, kPropProfile, 3);
            if (ps->setIntegerDefaultValueProc) ps->setIntegerDefaultValueProc(prop, kPropProfile, 0);
        }
        if (pcap) ss->releaseProc(pcap);

        for (const PropDef& d : kDecimalProps) {
            TriglavPlugInStringObject cap = nullptr;
            ss->createWithStringIDProc(&cap, d.stringId, server->hostObject);
            if (!cap) { ok = false; break; }
            if (ps->addItemProc(prop, d.key, kTriglavPlugInPropertyValueTypeDecimal,
                                kTriglavPlugInPropertyValueKindDefault, kTriglavPlugInPropertyInputKindDefault,
                                cap, d.accessKey) != kTriglavPlugInAPIResultSuccess) {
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

        // 不调用 setItemStoreValueProc：让 CSP 每次打开滤镜都从默认值（全 0）开始，
        // 而不是记住上一次的参数。


        if (ok && g_state && g_state->hostVersion >= 2 && fir->setPropertyProc && fir->setPropertyCallBackProc) {
            fir->setPropertyProc(server->hostObject, prop);
            fir->setPropertyCallBackProc(server->hostObject, PropertyCallBack, g_state);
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
