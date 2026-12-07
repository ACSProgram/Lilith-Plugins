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
#include <limits>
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
    bool inRun = false;
    bool hasLiveParams = false;
    bool modifyIssuedThisPass = false;
    bool resetRequested = false;
    bool resettingValues = false;
    unsigned int resetOverrideMask = 0;
    TriglavPlugInPropertySetDecimalValueProc setDecimalValueProc = nullptr;
    TriglavPlugInInt activeProcessState = 0;
};

static PluginState* g_state = nullptr;

// property 的 itemKey
enum {
    kPropBrightness = 1,
    kPropContrast,
    kPropExposure,
    kPropHighlights,
    kPropShadows,
    kPropWhites,
    kPropBlacks,
    kPropTint,
    kPropTemp,
    kPropSaturation,
    kPropVibrance,
    kPropTexture,
    kPropClarity,
    kPropDehaze,
    kPropReset,
    kPropCount
};

// string 资源 ID
enum {
    kStrCategory = 101,
    kStrName = 102,
    kStrBrightness = 103,
    kStrContrast = 104,
    kStrExposure = 105,
    kStrHighlights = 106,
    kStrShadows = 107,
    kStrWhites = 108,
    kStrBlacks = 109,
    kStrTint = 110,
    kStrTemp = 111,
    kStrSaturation = 112,
    kStrVibrance = 113,
    kStrTexture = 114,
    kStrClarity = 115,
    kStrDehaze = 116,
    kStrReset = 117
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
    SYSTEMTIME stime = {};
    GetLocalTime(&stime);
    fprintf(f, "[%02d:%02d:%02d.%03d] ", (int)stime.wHour, (int)stime.wMinute, (int)stime.wSecond, (int)stime.wMilliseconds);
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

static bool RequiresFullImageStats(const GradeParams& params) {
    return std::fabs(params.texture) > 0.01f || std::fabs(params.clarity) > 0.01f ||
        std::fabs(params.highlights) > 0.01f || std::fabs(params.shadows) > 0.01f ||
        std::fabs(params.dehaze) > 0.01f;
}

// 属性读取

// 从 property 对象读全部参数；返回成功读取的项数（14 项中小于 14 说明有项读不到）
static int ReadParamsFrom(TriglavPlugInPropertyService* ps, TriglavPlugInPropertyService2* ps2,
                          TriglavPlugInPropertyObject prop, GradeParams& p) {
    if (!prop) return 0;
    int got = 0;

    struct Item { int key; float* dst; };
    const Item items[] = {
        { kPropBrightness, &p.brightness }, { kPropContrast, &p.contrast }, { kPropExposure, &p.exposure },
        { kPropHighlights, &p.highlights }, { kPropShadows, &p.shadows }, { kPropWhites, &p.whites },
        { kPropBlacks, &p.blacks }, { kPropTint, &p.tint }, { kPropTemp, &p.temp },
        { kPropSaturation, &p.saturation }, { kPropVibrance, &p.vibrance }, { kPropTexture, &p.texture },
        { kPropClarity, &p.clarity }, { kPropDehaze, &p.dehaze }
    };
    for (const Item& it : items) {
        *it.dst = 0.f;
        if (!ps || !ps->getDecimalValueProc) continue;
        TriglavPlugInDouble v = 0.0;
        if (ps->getDecimalValueProc(&v, prop, it.key) == kTriglavPlugInAPIResultSuccess) {
            *it.dst = (float)v;
            got++;
        }
    }
    return got;
}

static void ReadParams(TriglavPlugInServer* server, GradeParams& p, int* gotOut) {
    *gotOut = 0;
    TriglavPlugInPropertyObject prop = nullptr;
    TriglavPlugInFilterRunRecord* frr = server->recordSuite.filterRunRecord;
    if (!frr || !frr->getPropertyProc) return;
    TriglavPlugInInt apiRes = frr->getPropertyProc(&prop, server->hostObject);
    if (apiRes != kTriglavPlugInAPIResultSuccess || !prop) {
        LogLine("getPropertyProc res=%ld prop=%p", (long)apiRes, (void*)prop);
        return;
    }

    TriglavPlugInPropertyService* ps = server->serviceSuite.propertyService;
    TriglavPlugInPropertyService2* ps2 = server->serviceSuite.propertyService2;
    *gotOut = ReadParamsFrom(ps, ps2, prop, p);

    // 读不全时逐项打印返回码，定位是「项不存在」还是「值读不出」
    if (*gotOut < 14 && ps && ps->getDecimalValueProc) {
        char codes[128] = {};
        size_t pos = 0;
        for (int key = kPropBrightness; key <= kPropDehaze; key++) {
            TriglavPlugInDouble v = 0.0;
            TriglavPlugInInt rc = ps->getDecimalValueProc(&v, prop, key);
            pos += (size_t)snprintf(codes + pos, sizeof(codes) - pos, "%d:%ld ", key, (long)rc);
            if (pos >= sizeof(codes) - 16) break;
        }
        LogLine("decimal read codes %s", codes);
        if (ps->getDecimalDefaultValueProc) {
            TriglavPlugInDouble dv = -1.0;
            TriglavPlugInInt rc = ps->getDecimalDefaultValueProc(&dv, prop, kPropExposure);
            LogLine("exposure default rc=%ld v=%.2f", (long)rc, (double)dv);
        }
    }
}

static void ApplyResetOverrides(PluginState* st, GradeParams& params) {
    if (!st) return;
    if (st->resetRequested) {
        st->resetOverrideMask = (1u << 14) - 1u;
        st->resetRequested = false;
        LogLine("reset: enabled zero overrides for 14 parameters");
    }

    float* values[] = { &params.brightness, &params.contrast, &params.exposure,
        &params.highlights, &params.shadows, &params.whites, &params.blacks,
        &params.tint, &params.temp, &params.saturation, &params.vibrance,
        &params.texture, &params.clarity, &params.dehaze };
    for (int i = 0; i < 14; i++)
        if (st->resetOverrideMask & (1u << i)) *values[i] = 0.f;
}

static void Fail(PluginState* st, const wchar_t* msg) {
    if (st) st->lastError = msg;
    LogLine("ERROR: %s", WideToUtf8(msg).c_str());
}

struct CoreProgressContext {
    PluginState* state;
    TriglavPlugInFilterRunRecord* record;
    TriglavPlugInHostObject host;
    int total;
    int offset = 0;
    bool exitRequested = false;
    bool restartRequested = false;
};

static bool ReportCoreProgress(int done, int, void* context) {
    CoreProgressContext* progress = (CoreProgressContext*)context;
    if (progress->record->processProc) {
        TriglavPlugInInt result = kTriglavPlugInFilterRunProcessResultContinue;
        progress->state->activeProcessState = kTriglavPlugInFilterRunProcessStateContinue;
        progress->record->processProc(&result, progress->host, kTriglavPlugInFilterRunProcessStateContinue);
        progress->state->activeProcessState = 0;
        if (result == kTriglavPlugInFilterRunProcessResultExit ||
            result == kTriglavPlugInFilterRunProcessResultRestart) {
            progress->exitRequested = result == kTriglavPlugInFilterRunProcessResultExit;
            progress->restartRequested = result == kTriglavPlugInFilterRunProcessResultRestart;
            return false;
        }
    }
    if (progress->record->setProgressDoneProc)
        progress->record->setProgressDoneProc(progress->host, (TriglavPlugInInt)(progress->offset + done));
    return true;
}

// 执行
// -----------------------------------------------------------------------------

static void RunFilterOnce(PluginState* st, TriglavPlugInServer* server, TriglavPlugInInt* result,
                          bool callStart, bool* restartRequested) {
    *result = kTriglavPlugInCallResultFailed;
    if (restartRequested) *restartRequested = false;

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

    if (callStart && frr->processProc) {
        TriglavPlugInInt state = kTriglavPlugInFilterRunProcessResultContinue;
        st->activeProcessState = kTriglavPlugInFilterRunProcessStateStart;
        frr->processProc(&state, host, kTriglavPlugInFilterRunProcessStateStart);
        st->activeProcessState = 0;
        if (state == kTriglavPlugInFilterRunProcessResultExit ||
            state == kTriglavPlugInFilterRunProcessResultRestart) {
            if (state == kTriglavPlugInFilterRunProcessResultRestart && restartRequested)
                *restartRequested = true;
            *result = kTriglavPlugInCallResultSuccess;
            return;
        }
    }
    st->hasLiveParams = true;

    GradeParams params;
    int got = 0;
    ReadParams(server, params, &got);
    ApplyResetOverrides(st, params);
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

    RectI writeRect = hasSelection ? Intersect(rect, selRect) : rect;
    std::vector<RectI> dstBlocks;
    if (!Empty(writeRect) && !CollectBlocks(dst, os, writeRect, dstBlocks)) {
        Fail(st, L"读取目标图层分块失败（图层可能为空）");
        return;
    }
    TriglavPlugInInt dcr = cr, dcg = cg, dcb = cb;
    if (!gray && (!os->getRGBChannelIndexProc ||
        os->getRGBChannelIndexProc(&dcr, &dcg, &dcb, dst) != kTriglavPlugInAPIResultSuccess)) {
        Fail(st, L"读取目标通道索引失败");
        return;
    }
    if (gray) { dcr = dcg = dcb = 0; }
    if (hasSelection && !os->getBlockSelectAreaProc) {
        Fail(st, L"选区蒙版接口不可用");
        return;
    }

    std::vector<RectI> srcBlocks;
    if (!os->getBlockImageProc || !CollectBlocks(src, os, rect, srcBlocks)) {
        Fail(st, L"读取源图层分块失败（图层可能为空）");
        return;
    }

    // 不依赖全图统计的参数逐块读、算、写，第一块完成后即可更新预览。
    // 纹理/清晰度/高光/阴影需要低频金字塔，去朦胧需要空气光估计，仍走整图路径。
    if (!RequiresFullImageStats(params)) {
        if (frr->setProgressTotalProc)
            frr->setProgressTotalProc(host, (TriglavPlugInInt)(std::max)(1, (int)dstBlocks.size()));
        std::vector<uint8_t> chunk;
        int done = 0;
        for (const RectI& blk : dstBlocks) {
            if (frr->processProc) {
                TriglavPlugInInt processResult = kTriglavPlugInFilterRunProcessResultContinue;
                st->activeProcessState = kTriglavPlugInFilterRunProcessStateContinue;
                frr->processProc(&processResult, host, kTriglavPlugInFilterRunProcessStateContinue);
                st->activeProcessState = 0;
                if (processResult == kTriglavPlugInFilterRunProcessResultExit ||
                    processResult == kTriglavPlugInFilterRunProcessResultRestart) {
                    if (processResult == kTriglavPlugInFilterRunProcessResultRestart && restartRequested)
                        *restartRequested = true;
                    *result = kTriglavPlugInCallResultSuccess;
                    return;
                }
            }

            TriglavPlugInPoint pos = { blk.l, blk.t };
            void* srcAddr = nullptr;
            TriglavPlugInInt srcRowBytes = 0, srcPixelBytes = 0;
            TriglavPlugInRect srcSdkRect = {};
            if (os->getBlockImageProc(&srcAddr, &srcRowBytes, &srcPixelBytes, &srcSdkRect, src, &pos) != kTriglavPlugInAPIResultSuccess ||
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

            RectI ir = Intersect(Intersect(Intersect(blk, writeRect), FromSdk(srcSdkRect)), FromSdk(dstSdkRect));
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

            const bool directRgba = !hasSelection && srcPixelBytes == 4 && dstPixelBytes == 4 &&
                cr == 0 && cg == 1 && cb == 2 && dcr == 0 && dcg == 1 && dcb == 2;
            if (directRgba) {
                size_t copyBytes = (size_t)(ir.r - ir.l) * 4u;
                for (int y = ir.t; y < ir.b; y++) {
                    const uint8_t* sourceRow = (const uint8_t*)srcAddr + (size_t)(y - blk.t) * (size_t)srcRowBytes;
                    uint8_t* destinationRow = (uint8_t*)dstAddr + (size_t)(y - blk.t) * (size_t)dstRowBytes;
                    memcpy(destinationRow + (size_t)(ir.l - blk.l) * 4u,
                           sourceRow + (size_t)(ir.l - blk.l) * 4u, copyBytes);
                }

                uint8_t* destinationPixels = (uint8_t*)dstAddr +
                    (size_t)(ir.t - blk.t) * (size_t)dstRowBytes + (size_t)(ir.l - blk.l) * 4u;
                std::string err;
                if (!GradeRgba8(destinationPixels, ir.r - ir.l, ir.b - ir.t, (int)dstRowBytes,
                                params, &err, nullptr, nullptr, ir.l, ir.t)) {
                    Fail(st, L"分块调色计算失败");
                    LogLine("block grade failed: %s", err.c_str());
                    return;
                }

                if (frr->updateDestinationOffscreenRectProc) {
                    TriglavPlugInRect updateRect = ToSdk(ir);
                    frr->updateDestinationOffscreenRectProc(host, &updateRect);
                }
                done++;
                if (frr->setProgressDoneProc) frr->setProgressDoneProc(host, (TriglavPlugInInt)done);
                continue;
            }

            void* selectionAddr = nullptr;
            TriglavPlugInInt selectionRowBytes = 0, selectionPixelBytes = 0;
            TriglavPlugInRect selectionSdkRect = {};
            if (hasSelection && os->getBlockSelectAreaProc &&
                os->getBlockSelectAreaProc(&selectionAddr, &selectionRowBytes, &selectionPixelBytes,
                                           &selectionSdkRect, selObj, &pos) == kTriglavPlugInAPIResultSuccess &&
                (!selectionAddr || selectionRowBytes <= 0 || selectionPixelBytes <= 0)) {
                selectionAddr = nullptr;
            }
            RectI selectionRect = selectionAddr ? FromSdk(selectionSdkRect) : RectI{ 0, 0, 0, 0 };
            if (selectionAddr && (long long)(std::min)(ir.r, selectionRect.r) - blk.l >
                                     selectionRowBytes / selectionPixelBytes) {
                selectionAddr = nullptr;
                selectionRect = { 0, 0, 0, 0 };
            }

            int chunkWidth = ir.r - ir.l;
            int chunkHeight = ir.b - ir.t;
            size_t rowSize = (size_t)chunkWidth * 4u;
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
                const uint8_t* sourceRow = (const uint8_t*)srcAddr + (size_t)(y - blk.t) * (size_t)srcRowBytes;
                uint8_t* chunkRow = chunk.data() + (size_t)(y - ir.t) * rowSize;
                for (int x = ir.l; x < ir.r; x++) {
                    const uint8_t* sourcePixel = sourceRow + (size_t)(x - blk.l) * (size_t)srcPixelBytes;
                    uint8_t* chunkPixel = chunkRow + (size_t)(x - ir.l) * 4u;
                    if (gray) chunkPixel[0] = chunkPixel[1] = chunkPixel[2] = sourcePixel[cr];
                    else {
                        chunkPixel[0] = sourcePixel[cr];
                        chunkPixel[1] = sourcePixel[cg];
                        chunkPixel[2] = sourcePixel[cb];
                    }
                    chunkPixel[3] = 255;
                }
            }

            std::string err;
            if (!GradeRgba8(chunk.data(), chunkWidth, chunkHeight, (int)rowSize, params, &err,
                            nullptr, nullptr, ir.l, ir.t)) {
                Fail(st, L"分块调色计算失败");
                LogLine("block grade failed: %s", err.c_str());
                return;
            }

            for (int y = ir.t; y < ir.b; y++) {
                uint8_t* destinationRow = (uint8_t*)dstAddr + (size_t)(y - blk.t) * (size_t)dstRowBytes;
                const uint8_t* chunkRow = chunk.data() + (size_t)(y - ir.t) * rowSize;
                const uint8_t* selectionRow = selectionAddr && y >= selectionRect.t && y < selectionRect.b
                    ? (const uint8_t*)selectionAddr + (size_t)(y - blk.t) * (size_t)selectionRowBytes : nullptr;
                for (int x = ir.l; x < ir.r; x++) {
                    uint8_t* destinationPixel = destinationRow + (size_t)(x - blk.l) * (size_t)dstPixelBytes;
                    const uint8_t* outputPixel = chunkRow + (size_t)(x - ir.l) * 4u;
                    if (hasSelection) {
                        int mask = selectionRow && x >= selectionRect.l && x < selectionRect.r
                            ? selectionRow[(size_t)(x - blk.l) * (size_t)selectionPixelBytes] : 0;
                        if (mask <= 0) continue;
                        if (mask < 255) {
                            destinationPixel[dcr] = (uint8_t)(((int)outputPixel[0] * mask + (int)destinationPixel[dcr] * (255 - mask)) / 255);
                            if (!gray) {
                                destinationPixel[dcg] = (uint8_t)(((int)outputPixel[1] * mask + (int)destinationPixel[dcg] * (255 - mask)) / 255);
                                destinationPixel[dcb] = (uint8_t)(((int)outputPixel[2] * mask + (int)destinationPixel[dcb] * (255 - mask)) / 255);
                            }
                            continue;
                        }
                    }
                    destinationPixel[dcr] = outputPixel[0];
                    if (!gray) {
                        destinationPixel[dcg] = outputPixel[1];
                        destinationPixel[dcb] = outputPixel[2];
                    }
                }
            }

            if (frr->updateDestinationOffscreenRectProc) {
                TriglavPlugInRect updateRect = ToSdk(ir);
                frr->updateDestinationOffscreenRectProc(host, &updateRect);
            }
            done++;
            if (frr->setProgressDoneProc) frr->setProgressDoneProc(host, (TriglavPlugInInt)done);
        }

        if (frr->processProc) {
            TriglavPlugInInt processResult = kTriglavPlugInFilterRunProcessResultContinue;
            st->activeProcessState = kTriglavPlugInFilterRunProcessStateContinue;
            frr->processProc(&processResult, host, kTriglavPlugInFilterRunProcessStateContinue);
            st->activeProcessState = 0;
            if (processResult == kTriglavPlugInFilterRunProcessResultExit ||
                processResult == kTriglavPlugInFilterRunProcessResultRestart) {
                if (processResult == kTriglavPlugInFilterRunProcessResultRestart && restartRequested)
                    *restartRequested = true;
                *result = kTriglavPlugInCallResultSuccess;
                return;
            }
            st->activeProcessState = kTriglavPlugInFilterRunProcessStateEnd;
            frr->processProc(&processResult, host, kTriglavPlugInFilterRunProcessStateEnd);
            st->activeProcessState = 0;
            if (processResult == kTriglavPlugInFilterRunProcessResultExit ||
                processResult == kTriglavPlugInFilterRunProcessResultRestart) {
                if (processResult == kTriglavPlugInFilterRunProcessResultRestart && restartRequested)
                    *restartRequested = true;
                *result = kTriglavPlugInCallResultSuccess;
                return;
            }
        }

        *result = kTriglavPlugInCallResultSuccess;
        LogLine("v0.5.2 stream run %dx%d blocks=%d got=%d bri=%.0f con=%.0f exp=%.2f",
                (int)w, (int)h, done, got, params.brightness, params.contrast, params.exposure);
        return;
    }

    // 局部效果先构建全图统计，再沿用现有整图计算与分块写回路径。
    const size_t W = (size_t)w, H = (size_t)h;
    if (W > (size_t)(std::numeric_limits<int>::max)() / 4 ||
        W > (std::numeric_limits<size_t>::max)() / 4 / H) {
        Fail(st, L"图层尺寸超出可处理范围");
        return;
    }
    std::vector<uint8_t> buf(W * H * 4, 255);

    auto tRead0 = std::chrono::steady_clock::now();

    const int coreProgressUnits = 1000;
    CoreProgressContext coreProgress{ st, frr, host,
        (int)srcBlocks.size() + coreProgressUnits + (int)dstBlocks.size() };
    if (frr->setProgressTotalProc)
        frr->setProgressTotalProc(host, (TriglavPlugInInt)(std::max)(coreProgress.total, 1));

    int readDone = 0;
    for (const RectI& blk : srcBlocks) {
        if (frr->processProc) {
            TriglavPlugInInt processResult = kTriglavPlugInFilterRunProcessResultContinue;
            st->activeProcessState = kTriglavPlugInFilterRunProcessStateContinue;
            frr->processProc(&processResult, host, kTriglavPlugInFilterRunProcessStateContinue);
            st->activeProcessState = 0;
            if (processResult == kTriglavPlugInFilterRunProcessResultExit ||
                processResult == kTriglavPlugInFilterRunProcessResultRestart) {
                if (processResult == kTriglavPlugInFilterRunProcessResultRestart && restartRequested)
                    *restartRequested = true;
                *result = kTriglavPlugInCallResultSuccess;
                return;
            }
        }
        TriglavPlugInPoint pos = { blk.l, blk.t };
        void* addr = nullptr;
        TriglavPlugInInt rowBytes = 0, pixelBytes = 0;
        TriglavPlugInRect imgRect = {};
        if (os->getBlockImageProc(&addr, &rowBytes, &pixelBytes, &imgRect, src, &pos) != kTriglavPlugInAPIResultSuccess || !addr) continue;
        if (rowBytes <= 0 || pixelBytes <= 0) continue;
        if ((int)(std::max)({ (int)cr, (int)cg, (int)cb }) >= (int)pixelBytes) continue;
        RectI ir = Intersect(FromSdk(imgRect), blk);
        if (Empty(ir)) continue;
        if ((long long)(ir.r - 1 - blk.l) * pixelBytes + (int)(std::max)({ (int)cr, (int)cg, (int)cb }) >= (long long)rowBytes) continue;
        for (int y = ir.t; y < ir.b; y++) {
            const uint8_t* row = (const uint8_t*)addr + (size_t)(y - blk.t) * (size_t)rowBytes;
            uint8_t* drow = buf.data() + ((size_t)(y - rect.t) * W + (size_t)(ir.l - rect.l)) * 4;
            for (int x = ir.l; x < ir.r; x++) {
                const uint8_t* px = row + (size_t)(x - blk.l) * (size_t)pixelBytes;
                uint8_t* dp = drow + (size_t)(x - ir.l) * 4;
                if (gray) {
                    dp[0] = dp[1] = dp[2] = px[cr];
                } else {
                    dp[0] = px[cr];
                    dp[1] = px[cg];
                    dp[2] = px[cb];
                }
            }
        }
        readDone++;
        if (frr->setProgressDoneProc)
            frr->setProgressDoneProc(host, (TriglavPlugInInt)readDone);
    }
    double msRead = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - tRead0).count();

    // 2) 调色
    std::string err;
    auto tCore0 = std::chrono::steady_clock::now();
    coreProgress.offset = (int)srcBlocks.size();
    bool coreOk = GradeRgba8(buf.data(), (int)w, (int)h, (int)W * 4, params, &err,
                             ReportCoreProgress, &coreProgress);
    if (!coreOk && (coreProgress.exitRequested || coreProgress.restartRequested)) {
        if (coreProgress.restartRequested && restartRequested) *restartRequested = true;
        *result = kTriglavPlugInCallResultSuccess;
        return;
    }
    if (!coreOk) {
        Fail(st, L"调色计算失败");
        LogLine("grade failed: %s", err.c_str());
        return;
    }

    double msCore = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - tCore0).count();

    if (frr->processProc) {
        TriglavPlugInInt pr = kTriglavPlugInFilterRunProcessResultContinue;
        st->activeProcessState = kTriglavPlugInFilterRunProcessStateContinue;
        frr->processProc(&pr, host, kTriglavPlugInFilterRunProcessStateContinue);
        st->activeProcessState = 0;
        if (pr == kTriglavPlugInFilterRunProcessResultExit ||
            pr == kTriglavPlugInFilterRunProcessResultRestart) {
            if (pr == kTriglavPlugInFilterRunProcessResultRestart && restartRequested)
                *restartRequested = true;
            *result = kTriglavPlugInCallResultSuccess;
            return;
        }
    }

    // 3) 写回（只写选区内）
    if (Empty(writeRect)) {
        if (frr->processProc) {
            TriglavPlugInInt pe = kTriglavPlugInFilterRunProcessResultContinue;
            st->activeProcessState = kTriglavPlugInFilterRunProcessStateEnd;
            frr->processProc(&pe, host, kTriglavPlugInFilterRunProcessStateEnd);
            st->activeProcessState = 0;
            if (pe == kTriglavPlugInFilterRunProcessResultExit ||
                pe == kTriglavPlugInFilterRunProcessResultRestart) {
                if (pe == kTriglavPlugInFilterRunProcessResultRestart && restartRequested)
                    *restartRequested = true;
                *result = kTriglavPlugInCallResultSuccess;
                return;
            }
        }
        *result = kTriglavPlugInCallResultSuccess;
        return;
    }

    // 3) 写回：直接写目标图层分块
    auto tWrite0 = std::chrono::steady_clock::now();
    int done = 0;
    bool cancelled = false;

    for (const RectI& blk : dstBlocks) {
        if (frr->processProc) {
            TriglavPlugInInt pr = kTriglavPlugInFilterRunProcessResultContinue;
            st->activeProcessState = kTriglavPlugInFilterRunProcessStateContinue;
            frr->processProc(&pr, host, kTriglavPlugInFilterRunProcessStateContinue);
            st->activeProcessState = 0;
            if (pr == kTriglavPlugInFilterRunProcessResultExit ||
                pr == kTriglavPlugInFilterRunProcessResultRestart) {
                cancelled = true;
                if (pr == kTriglavPlugInFilterRunProcessResultRestart && restartRequested)
                    *restartRequested = true;
                break;
            }
        }

        TriglavPlugInPoint pos = { blk.l, blk.t };
        void* addr = nullptr;
        TriglavPlugInInt rowBytes = 0, pixelBytes = 0;
        TriglavPlugInRect imgRect = {};
        if (os->getBlockImageProc(&addr, &rowBytes, &pixelBytes, &imgRect, dst, &pos) != kTriglavPlugInAPIResultSuccess || !addr) continue;
        if (rowBytes <= 0 || pixelBytes <= 0) continue;
        if ((int)(std::max)({ (int)dcr, (int)dcg, (int)dcb }) >= (int)pixelBytes) continue;

        RectI ir = Intersect(Intersect(FromSdk(imgRect), blk), writeRect);
        if (Empty(ir)) continue;

        void* selAddr = nullptr;
        TriglavPlugInInt selRow = 0, selPix = 0;
        TriglavPlugInRect selBlockRect = {};
        if (hasSelection && selObj && os->getBlockSelectAreaProc) {
            os->getBlockSelectAreaProc(&selAddr, &selRow, &selPix, &selBlockRect, selObj, &pos);
        }

        for (int y = ir.t; y < ir.b; y++) {
            uint8_t* row = (uint8_t*)addr + (size_t)(y - blk.t) * (size_t)rowBytes;
            const uint8_t* brow = buf.data() + ((size_t)(y - rect.t) * W + (size_t)(ir.l - rect.l)) * 4;
            const uint8_t* srow = selAddr ? ((const uint8_t*)selAddr + (size_t)(y - blk.t) * (size_t)selRow) : nullptr;

            for (int x = ir.l; x < ir.r; x++) {
                uint8_t* dp = row + (size_t)(x - blk.l) * (size_t)pixelBytes;
                const uint8_t* bp = brow + (size_t)(x - ir.l) * 4;

                int s = 255;
                if (hasSelection) {
                    if (!srow) continue;
                    s = srow[(size_t)(x - blk.l) * (size_t)selPix];
                }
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
        }

        if (frr->updateDestinationOffscreenRectProc) {
            TriglavPlugInRect ur = ToSdk(ir);
            frr->updateDestinationOffscreenRectProc(host, &ur);
        }
        done++;
        if (frr->setProgressDoneProc)
            frr->setProgressDoneProc(host, (TriglavPlugInInt)((int)srcBlocks.size() + coreProgressUnits + done));
    }
    double msWrite = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - tWrite0).count();

    // 宿主让 Exit/Restart 时不能发 End：End 表示「这次运行正常结束」，
    // 发出去会让 CSP 把预览运行当成完成，取消预览/改参数就会直接把对话框关掉。
    if (cancelled) {
        *result = kTriglavPlugInCallResultSuccess;
        if (restartRequested && *restartRequested) return;
        LogLine("run cancelled by host after %d blocks", done);
        return;
    }

    if (frr->processProc) {
        TriglavPlugInInt pe = kTriglavPlugInFilterRunProcessResultContinue;
        st->activeProcessState = kTriglavPlugInFilterRunProcessStateEnd;
        frr->processProc(&pe, host, kTriglavPlugInFilterRunProcessStateEnd);
        st->activeProcessState = 0;
        if (pe == kTriglavPlugInFilterRunProcessResultExit ||
            pe == kTriglavPlugInFilterRunProcessResultRestart) {
            if (pe == kTriglavPlugInFilterRunProcessResultRestart && restartRequested)
                *restartRequested = true;
            *result = kTriglavPlugInCallResultSuccess;
            return;
        }
    }

    *result = kTriglavPlugInCallResultSuccess;
    double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    LogLine("v0.5.2 full-frame run %dx%d %.0fms (read=%.0f core=%.0f write=%.0f) got=%d bri=%.0f con=%.0f exp=%.2f hi=%.0f sh=%.0f wh=%.0f bl=%.0f tint=%.0f temp=%.0f sat=%.0f vib=%.0f tex=%.0f cla=%.0f deh=%.0f sel=%d",
            (int)w, (int)h, ms, msRead, msCore, msWrite, got,
            params.brightness, params.contrast, params.exposure, params.highlights, params.shadows,
            params.whites, params.blacks, params.tint, params.temp, params.saturation, params.vibrance,
            params.texture, params.clarity, params.dehaze,
            hasSelection ? 1 : 0);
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
        PluginState* state;
        explicit RunGuard(PluginState* value) : state(value) { state->inRun = true; }
        ~RunGuard() { state->inRun = false; state->activeProcessState = 0; }
    } guard(st);

    bool callStart = true;
    for (;;) {
        st->modifyIssuedThisPass = false;
        bool restartRequested = false;
        RunFilterOnce(st, server, result, callStart, &restartRequested);
        callStart = false;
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

    *data = st;
    g_state = st;
    *result = kTriglavPlugInCallResultSuccess;
    LogLine("plugin init: dllDir=%s", WideToUtf8(st->dllDir).c_str());
}

static void TRIGLAV_PLUGIN_CALLBACK PropertyCallBack(TriglavPlugInInt* result,
                                                     TriglavPlugInPropertyObject prop,
                                                     const TriglavPlugInInt itemKey,
                                                     const TriglavPlugInInt notify,
                                                     TriglavPlugInPtr data) {
    if (!result) return;
    *result = kTriglavPlugInPropertyCallBackResultNoModify;
    PluginState* st = (PluginState*)data;
    if (st && st->resettingValues) return;
    if (itemKey == kPropReset) {
        if (!st || notify != kTriglavPlugInPropertyCallBackNotifyButtonPushed) return;
        int resetValues = 0;
        st->resettingValues = true;
        if (prop && st->setDecimalValueProc) {
            for (int key = kPropBrightness; key <= kPropDehaze; key++) {
                if (st->setDecimalValueProc(prop, key, 0.0) == kTriglavPlugInAPIResultSuccess)
                    resetValues++;
            }
        }
        st->resettingValues = false;
        st->resetRequested = true;
        LogLine("reset button: reset %d slider values", resetValues);
        *result = kTriglavPlugInPropertyCallBackResultModify;
        if (st->inRun) st->modifyIssuedThisPass = true;
        return;
    }
    if (itemKey < kPropBrightness || itemKey > kPropDehaze) return;
    if (notify != kTriglavPlugInPropertyCallBackNotifyValueChanged || !st || !st->hasLiveParams ||
        st->activeProcessState == kTriglavPlugInFilterRunProcessStateStart) return;
    st->resetOverrideMask &= ~(1u << (itemKey - kPropBrightness));
    if (!st->inRun || !st->modifyIssuedThisPass) {
        *result = kTriglavPlugInPropertyCallBackResultModify;
        if (st->inRun) st->modifyIssuedThisPass = true;
    }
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
    { kPropBrightness, kStrBrightness, 'b', 0.0,  -100.0, 100.0 },
    { kPropContrast,   kStrContrast,   'c', 0.0,  -100.0, 100.0 },
    { kPropExposure,   kStrExposure,   'e', 0.0,  -5.0,   5.0   },
    { kPropHighlights, kStrHighlights, 'h', 0.0,  -100.0, 100.0 },
    { kPropShadows,    kStrShadows,    's', 0.0,  -100.0, 100.0 },
    { kPropWhites,     kStrWhites,     'w', 0.0,  -100.0, 100.0 },
    { kPropBlacks,     kStrBlacks,     'l', 0.0,  -100.0, 100.0 },
    { kPropTint,       kStrTint,       't', 0.0,  -100.0, 100.0 },
    { kPropTemp,       kStrTemp,       'm', 0.0,  -100.0, 100.0 },
    { kPropSaturation, kStrSaturation, 'a', 0.0,  -100.0, 100.0 },
    { kPropVibrance,   kStrVibrance,   'v', 0.0,  -100.0, 100.0 },
    { kPropTexture,    kStrTexture,    'x', 0.0,  -100.0, 100.0 },
    { kPropClarity,    kStrClarity,    'r', 0.0,  -100.0, 100.0 },
    { kPropDehaze,     kStrDehaze,     'd', 0.0,  -100.0, 100.0 },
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
    fir->setFilterNameProc(server->hostObject, name, 0);
    // 复位按钮使用 Decimal + PushButton，并在注册时设置完整取值范围。
    if (fir->setCanPreviewProc) fir->setCanPreviewProc(server->hostObject, kTriglavPlugInBoolTrue);

    TriglavPlugInInt kinds[2] = {
        kTriglavPlugInFilterTargetKindRasterLayerRGBAlpha,
        kTriglavPlugInFilterTargetKindRasterLayerGrayAlpha
    };
    fir->setTargetKindsProc(server->hostObject, kinds, 2);

    TriglavPlugInPropertyObject prop = nullptr;
    bool ok = false;
    PluginState* st = g_state;
    if (st) st->setDecimalValueProc = ps->setDecimalValueProc;
    if (ps->createProc(&prop) == kTriglavPlugInAPIResultSuccess && prop) {
        ok = true;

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
        TriglavPlugInStringObject resetCaption = nullptr;
        ss->createWithStringIDProc(&resetCaption, kStrReset, server->hostObject);
        if (!resetCaption || ps->addItemProc(prop, kPropReset, kTriglavPlugInPropertyValueTypeDecimal,
                                            kTriglavPlugInPropertyValueKindDefault,
                                            kTriglavPlugInPropertyInputKindPushButton,
                                            resetCaption, 0) != kTriglavPlugInAPIResultSuccess) {
            ok = false;
        } else {
            if (ps->setDecimalMinValueProc) ps->setDecimalMinValueProc(prop, kPropReset, 0.0);
            if (ps->setDecimalMaxValueProc) ps->setDecimalMaxValueProc(prop, kPropReset, 1.0);
            if (ps->setDecimalDefaultValueProc) ps->setDecimalDefaultValueProc(prop, kPropReset, 0.0);
            if (ps->setDecimalValueProc) ps->setDecimalValueProc(prop, kPropReset, 0.0);
        }
        if (resetCaption) ss->releaseProc(resetCaption);
        // 不调用 setItemStoreValueProc。参数在 RunFilter 的 Start 之后从当前 property 读取。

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
