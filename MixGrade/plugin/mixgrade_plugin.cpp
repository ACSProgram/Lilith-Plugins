// MixGrade：CSP 滤镜插件，LR Color Mixer 风格（6 个固定色相带）。
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <new>
#include <string>
#include <vector>

#include "TriglavPlugInSDK/TriglavPlugInSDK.h"
#include "mixgrade_core.h"

static const char* kModuleID = "2C2DCE4E-9547-441C-ACAA-D13D4813A48E";

static HINSTANCE g_hinst = nullptr;

struct PluginState {
    std::wstring dllDir;
    int hostVersion = 0;
    bool inRun = false;
    bool hasLiveParams = false;
    bool modifyIssuedThisPass = false;
    bool updatingUi = false;
    bool resetRequested = false;
    bool pendingBandSwitch = false;
    int resetBand = -1;

    int selectedBand = 0;
    MixerParams params;

    TriglavPlugInPropertySetDecimalValueProc setDecimalValueProc = nullptr;
    TriglavPlugInPropertyGetDecimalValueProc getDecimalValueProc = nullptr;
    TriglavPlugInPropertySetEnumerationValueProc setEnumerationValueProc = nullptr;
    TriglavPlugInPropertyGetEnumerationValueProc getEnumerationValueProc = nullptr;

    TriglavPlugInInt activeProcessState = 0;
};

static PluginState* g_state = nullptr;

// property 的 itemKey
enum {
    kPropColor = 1,
    kPropHue,
    kPropSat,
    kPropLum,
    kPropReset
};

// string 资源 ID
enum {
    kStrCategory = 101,
    kStrName = 102,
    kStrColor = 103,
    kStrHue = 104,
    kStrSat = 105,
    kStrLum = 106,
    kStrReset = 107,
    kStrColorRed = 201,
    kStrColorYellow = 202,
    kStrColorGreen = 203,
    kStrColorCyan = 204,
    kStrColorBlue = 205,
    kStrColorMagenta = 206
};

static std::string WideToUtf8(const std::wstring& s) {
    if (s.empty()) return std::string();
    int n = WideCharToMultiByte(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return std::string();
    std::string out((size_t)n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, s.c_str(), (int)s.size(), out.data(), n, nullptr, nullptr);
    return out;
}

static void LogLine(const char* fmt, ...) {
    std::wstring path;
    wchar_t local[MAX_PATH] = {};
    DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", local, MAX_PATH);
    if (n > 0 && n < MAX_PATH) path = std::wstring(local) + L"\\Lilith-MixGrade.log";
    else if (g_state && !g_state->dllDir.empty()) path = g_state->dllDir + L"\\MixGrade.log";
    else path = L"MixGrade.log";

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

static std::wstring GetDllDir() {
    wchar_t path[MAX_PATH] = {};
    if (!g_hinst) return std::wstring();
    if (!GetModuleFileNameW(g_hinst, path, MAX_PATH)) return std::wstring();
    std::wstring p = path;
    size_t pos = p.find_last_of(L"\\/");
    if (pos == std::wstring::npos) return std::wstring();
    return p.substr(0, pos);
}

// -----------------------------------------------------------------------------
// 几何与分块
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

static void Fail(PluginState* st, const wchar_t* msg) {
    LogLine("ERROR: %s", WideToUtf8(msg).c_str());
}

// -----------------------------------------------------------------------------
// 参数读写
// -----------------------------------------------------------------------------

static int BandFromEnum(TriglavPlugInInt value) {
    if (value < 0 || value >= MixerParams::kBandCount) return 0;
    return (int)value;
}

static void StoreBand(PluginState* st, int band, int axis, double value) {
    if (!st || band < 0 || band >= MixerParams::kBandCount) return;
    float* dst = axis == 0 ? &st->params.hue[band]
               : axis == 1 ? &st->params.sat[band]
                           : &st->params.lum[band];
    *dst = (float)value;
}

static void RefreshSliders(PluginState* st, TriglavPlugInPropertyObject prop) {
    if (!st || !prop || !st->setDecimalValueProc) return;
    int b = st->selectedBand;
    if (b < 0 || b >= MixerParams::kBandCount) return;
    st->updatingUi = true;
    st->setDecimalValueProc(prop, kPropHue, st->params.hue[b]);
    st->setDecimalValueProc(prop, kPropSat, st->params.sat[b]);
    st->setDecimalValueProc(prop, kPropLum, st->params.lum[b]);
    st->updatingUi = false;
}

static void ReadParams(TriglavPlugInServer* server, PluginState* st, int* gotOut) {
    *gotOut = 0;
    if (!server || !st) return;
    TriglavPlugInFilterRunRecord* frr = server->recordSuite.filterRunRecord;
    if (!frr || !frr->getPropertyProc) return;
    TriglavPlugInPropertyObject prop = nullptr;
    if (frr->getPropertyProc(&prop, server->hostObject) != kTriglavPlugInAPIResultSuccess || !prop) {
        LogLine("getPropertyProc failed");
        return;
    }

    TriglavPlugInPropertyService* ps = server->serviceSuite.propertyService;
    TriglavPlugInPropertyService2* ps2 = server->serviceSuite.propertyService2;
    if (!ps || !ps2) return;

    TriglavPlugInInt color = 0;
    bool haveColor = ps2->getEnumerationValueProc &&
        ps2->getEnumerationValueProc(&color, prop, kPropColor) == kTriglavPlugInAPIResultSuccess;
    int band = haveColor ? BandFromEnum(color) : st->selectedBand;
    bool bandChanged = band != st->selectedBand || st->pendingBandSwitch;
    st->selectedBand = band;
    if (haveColor) (*gotOut)++;

    // 切换颜色：不要把上一颜色的滑块值读进新颜色；只回写新颜色已存的值。
    // 如果复位后立刻切色，复位只作用于旧颜色，不能把新颜色一起清掉。
    if (bandChanged) {
        st->pendingBandSwitch = false;
        st->resetRequested = false;
        st->resetBand = -1;
        RefreshSliders(st, prop);
        return;
    }

    // 复位只清当前颜色这一页的三个值，其他颜色保持不动。
    if (st->resetRequested && st->resetBand == st->selectedBand) {
        int b = st->selectedBand;
        st->params.hue[b] = 0.0f;
        st->params.sat[b] = 0.0f;
        st->params.lum[b] = 0.0f;
        st->resetRequested = false;
        st->resetBand = -1;
        RefreshSliders(st, prop);
        LogLine("reset applied: band=%d", b);
        return;
    }
    st->resetRequested = false;
    st->resetBand = -1;

    double v = 0.0;
    if (ps->getDecimalValueProc && ps->getDecimalValueProc(&v, prop, kPropHue) == kTriglavPlugInAPIResultSuccess) {
        StoreBand(st, st->selectedBand, 0, v);
        (*gotOut)++;
    }
    if (ps->getDecimalValueProc && ps->getDecimalValueProc(&v, prop, kPropSat) == kTriglavPlugInAPIResultSuccess) {
        StoreBand(st, st->selectedBand, 1, v);
        (*gotOut)++;
    }
    if (ps->getDecimalValueProc && ps->getDecimalValueProc(&v, prop, kPropLum) == kTriglavPlugInAPIResultSuccess) {
        StoreBand(st, st->selectedBand, 2, v);
        (*gotOut)++;
    }
}

// -----------------------------------------------------------------------------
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

    int got = 0;
    ReadParams(server, st, &got);
    MixerParams params = st->params;
    auto t0 = std::chrono::steady_clock::now();
    LogLine("prepare: got=%d band=%d neutral=%d", got, st->selectedBand, params.IsNeutral() ? 1 : 0);

    // 不因 neutral 跳过像素处理：复位后必须把源像素重新写回目标，
    // 否则预览会停留在上一轮的调整结果。neutral 时核心是恒等，成本只是拷贝。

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
    if (!os->getChannelOrderProc || os->getChannelOrderProc(&order, src) != kTriglavPlugInAPIResultSuccess) {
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
    if (Empty(writeRect) || dstBlocks.empty()) {
        Fail(st, L"没有可写入的区域");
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

        // 无选区且源/目标都是 RGBA 直排时，直接把源块整段拷进目标块就地处理，
        // 省掉一次 gather/scatter。选区、灰度、通道重排仍走下面的中间缓冲路径。
        const bool directRgba = !hasSelection && srcPixelBytes == 4 && dstPixelBytes == 4 &&
            cr == 0 && cg == 1 && cb == 2 && dcr == 0 && dcg == 1 && dcb == 2;
        if (directRgba) {
            size_t copyBytes = (size_t)(ir.r - ir.l) * 4u;
            for (int y = ir.t; y < ir.b; y++) {
                const uint8_t* sourceRow = (const uint8_t*)srcAddr + (size_t)(y - blk.t) * (size_t)srcRowBytes;
                uint8_t* destinationRow = (uint8_t*)dstAddr + (size_t)(y - blk.t) * (size_t)dstRowBytes;
                std::memcpy(destinationRow + (size_t)(ir.l - blk.l) * 4u,
                            sourceRow + (size_t)(ir.l - blk.l) * 4u, copyBytes);
            }

            uint8_t* destinationPixels = (uint8_t*)dstAddr +
                (size_t)(ir.t - blk.t) * (size_t)dstRowBytes + (size_t)(ir.l - blk.l) * 4u;
            std::string err;
            if (!MixerApplyRgba8(destinationPixels, ir.r - ir.l, ir.b - ir.t, (int)dstRowBytes,
                                 params, &err, ir.l, ir.t)) {
                Fail(st, L"混色器计算失败");
                LogLine("block mix failed: %s", err.c_str());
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
        if (selectionAddr && (Empty(selectionRect) ||
            (long long)(std::min)(ir.r, selectionRect.r) - blk.l >
                                 selectionRowBytes / selectionPixelBytes)) {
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
                if (gray) {
                    chunkPixel[0] = chunkPixel[1] = chunkPixel[2] = sourcePixel[cr];
                } else {
                    chunkPixel[0] = sourcePixel[cr];
                    chunkPixel[1] = sourcePixel[cg];
                    chunkPixel[2] = sourcePixel[cb];
                }
                chunkPixel[3] = 255;
            }
        }

        std::string err;
        if (!MixerApplyRgba8(chunk.data(), chunkWidth, chunkHeight, (int)rowSize, params, &err, ir.l, ir.t)) {
            Fail(st, L"混色器计算失败");
            LogLine("block mix failed: %s", err.c_str());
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

    double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    LogLine("run %dx%d blocks=%d got=%d band=%d hue=%.0f sat=%.0f lum=%.0f %.0fms",
            (int)w, (int)h, done, got, st->selectedBand,
            params.hue[st->selectedBand], params.sat[st->selectedBand], params.lum[st->selectedBand], ms);
    *result = kTriglavPlugInCallResultSuccess;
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

static void IssueModify(PluginState* st, TriglavPlugInInt* result) {
    if (!st->inRun || !st->modifyIssuedThisPass) {
        *result = kTriglavPlugInPropertyCallBackResultModify;
        if (st->inRun) st->modifyIssuedThisPass = true;
    }
}

static void PropertyCallBack(TriglavPlugInInt* result,
                             TriglavPlugInPropertyObject prop,
                             const TriglavPlugInInt itemKey,
                             const TriglavPlugInInt notify,
                             TriglavPlugInPtr data) {
    if (!result) return;
    *result = kTriglavPlugInPropertyCallBackResultNoModify;
    PluginState* st = (PluginState*)data;
    if (!st || st->updatingUi) return;

    if (itemKey == kPropColor && notify == kTriglavPlugInPropertyCallBackNotifyValueChanged) {
        // 不在通知栈里读属性；只置待切换标记，下一次 RunFilter 在 Start 之后处理。
        st->pendingBandSwitch = true;
        *result = kTriglavPlugInPropertyCallBackResultModify;
        st->modifyIssuedThisPass = true;
        return;
    }

    if (itemKey == kPropReset) {
        if (notify != kTriglavPlugInPropertyCallBackNotifyButtonPushed) return;
        // 参考 LightGrade：按钮回调里直接把当前页三个值写 0，并置复位标记。
        // 只复位当前颜色，其他颜色带保持不动。
        int b = st->selectedBand;
        if (b >= 0 && b < MixerParams::kBandCount) {
            st->params.hue[b] = 0.0f;
            st->params.sat[b] = 0.0f;
            st->params.lum[b] = 0.0f;
        }
        st->resetBand = b;
        st->resetRequested = true;
        st->updatingUi = true;
        if (st->setDecimalValueProc) {
            st->setDecimalValueProc(prop, kPropHue, 0.0);
            st->setDecimalValueProc(prop, kPropSat, 0.0);
            st->setDecimalValueProc(prop, kPropLum, 0.0);
        }
        st->updatingUi = false;
        LogLine("reset requested: band=%d", b);
        // 按钮动作不能被滑杆通知的合并逻辑吞掉，强制发一次 Modify，刷新预览。
        *result = kTriglavPlugInPropertyCallBackResultModify;
        st->modifyIssuedThisPass = true;
        return;
    }

    if (itemKey >= kPropHue && itemKey <= kPropLum &&
        notify == kTriglavPlugInPropertyCallBackNotifyValueChanged) {
        // 不在回调里读值；下一次 Start 之后统一读。
        IssueModify(st, result);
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
    { kPropHue, kStrHue, 'h', 0.0, -100.0, 100.0 },
    { kPropSat, kStrSat, 's', 0.0, -100.0, 100.0 },
    { kPropLum, kStrLum, 'l', 0.0, -100.0, 100.0 },
};

struct ColorDef {
    int value;
    int stringId;
};

static const ColorDef kColorProps[] = {
    { 0, kStrColorRed },
    { 1, kStrColorYellow },
    { 2, kStrColorGreen },
    { 3, kStrColorCyan },
    { 4, kStrColorBlue },
    { 5, kStrColorMagenta },
};

static void FilterInitialize(TriglavPlugInInt* result, TriglavPlugInServer* server) {
    *result = kTriglavPlugInCallResultFailed;
    if (!server) return;

    TriglavPlugInFilterInitializeRecord* fir = server->recordSuite.filterInitializeRecord;
    TriglavPlugInStringService* ss = server->serviceSuite.stringService;
    TriglavPlugInPropertyService* ps = server->serviceSuite.propertyService;
    TriglavPlugInPropertyService2* ps2 = server->serviceSuite.propertyService2;
    if (!fir || !ss || !ps || !ps2 || !fir->setFilterCategoryNameProc || !fir->setFilterNameProc ||
        !fir->setTargetKindsProc || !ss->createWithStringIDProc || !ss->releaseProc ||
        !ps->createProc || !ps->releaseProc || !ps->addItemProc ||
        !ps2->addEnumerationItemProc || !ps2->setEnumerationValueProc || !ps2->setEnumerationDefaultValueProc) {
        LogLine("filter init: records missing");
        return;
    }

    PluginState* st = g_state;
    if (st) {
        st->params = MixerParams{};
        st->selectedBand = 0;
        st->resetRequested = false;
        st->setDecimalValueProc = ps->setDecimalValueProc;
        st->getDecimalValueProc = ps->getDecimalValueProc;
        st->setEnumerationValueProc = ps2->setEnumerationValueProc;
        st->getEnumerationValueProc = ps2->getEnumerationValueProc;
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

        // 颜色下拉：6 个固定色相
        TriglavPlugInStringObject colorCaption = nullptr;
        ss->createWithStringIDProc(&colorCaption, kStrColor, server->hostObject);
        if (!colorCaption || ps->addItemProc(prop, kPropColor, kTriglavPlugInPropertyValueTypeEnumeration,
                                             kTriglavPlugInPropertyValueKindDefault,
                                             kTriglavPlugInPropertyInputKindDefault,
                                             colorCaption, 'k') != kTriglavPlugInAPIResultSuccess) {
            ok = false;
        }
        if (colorCaption) ss->releaseProc(colorCaption);
        for (const ColorDef& c : kColorProps) {
            TriglavPlugInStringObject cap = nullptr;
            ss->createWithStringIDProc(&cap, c.stringId, server->hostObject);
            if (!cap || ps2->addEnumerationItemProc(prop, kPropColor, c.value, cap, 0) != kTriglavPlugInAPIResultSuccess) {
                ok = false;
            }
            if (cap) ss->releaseProc(cap);
            if (!ok) break;
        }
        if (ok) {
            ps2->setEnumerationDefaultValueProc(prop, kPropColor, 0);
            ps2->setEnumerationValueProc(prop, kPropColor, 0);
        }

        // 三条滑块
        if (ok) {
            for (const PropDef& d : kDecimalProps) {
                TriglavPlugInStringObject cap = nullptr;
                ss->createWithStringIDProc(&cap, d.stringId, server->hostObject);
                if (!cap || ps->addItemProc(prop, d.key, kTriglavPlugInPropertyValueTypeDecimal,
                                             kTriglavPlugInPropertyValueKindDefault,
                                             kTriglavPlugInPropertyInputKindDefault,
                                             cap, d.accessKey) != kTriglavPlugInAPIResultSuccess) {
                    ok = false;
                }
                if (cap) ss->releaseProc(cap);
                if (!ok) break;
                if (ps->setDecimalMinValueProc) ps->setDecimalMinValueProc(prop, d.key, d.minV);
                if (ps->setDecimalMaxValueProc) ps->setDecimalMaxValueProc(prop, d.key, d.maxV);
                if (ps->setDecimalDefaultValueProc) ps->setDecimalDefaultValueProc(prop, d.key, d.def);
                if (ps->setDecimalValueProc) ps->setDecimalValueProc(prop, d.key, d.def);
            }
        }

        // 复位
        if (ok) {
            TriglavPlugInStringObject resetCaption = nullptr;
            ss->createWithStringIDProc(&resetCaption, kStrReset, server->hostObject);
            if (!resetCaption || ps->addItemProc(prop, kPropReset, kTriglavPlugInPropertyValueTypeDecimal,
                                                 kTriglavPlugInPropertyValueKindDefault,
                                                 kTriglavPlugInPropertyInputKindPushButton,
                                                 resetCaption, 0) != kTriglavPlugInAPIResultSuccess) {
                ok = false;
            }
            if (resetCaption) ss->releaseProc(resetCaption);
            if (ok) {
                if (ps->setDecimalMinValueProc) ps->setDecimalMinValueProc(prop, kPropReset, 0.0);
                if (ps->setDecimalMaxValueProc) ps->setDecimalMaxValueProc(prop, kPropReset, 1.0);
                if (ps->setDecimalDefaultValueProc) ps->setDecimalDefaultValueProc(prop, kPropReset, 0.0);
                if (ps->setDecimalValueProc) ps->setDecimalValueProc(prop, kPropReset, 0.0);
            }
        }

        // 不调用 setItemStoreValueProc。参数由 RunFilter 在 Start 后读取。
        if (ok && st && st->hostVersion >= 2 && fir->setPropertyProc && fir->setPropertyCallBackProc) {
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
