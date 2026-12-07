// LightGrade：CSP 滤镜插件，Lightroom Basic 面板风格的 RGB 调色。
// 面板由 CSP 按 property 自动生成；入口、日志与面板构建来自 shared/。
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <exception>
#include <limits>
#include <new>
#include <string>
#include <vector>

#include "TriglavPlugInSDK/TriglavPlugInSDK.h"
#include "grade_core.h"
#include "lilith_entry.h"
#include "lilith_io.h"
#include "lilith_props.h"
#include "version.h"

namespace {

constexpr const char* kModuleID = "C4B1E0A7-2D35-4F19-9A6E-7B3C5D8E1F42";
constexpr const char* kComponent = "LightGrade";

constexpr int kSliderCount = 14;

// 全图路径一次性分配 W*H*4。给一个明确上限，超了就报错，
// 而不是让 bad_alloc 冒到外层变成一句无信息量的 "exception: bad_alloc"。
constexpr size_t kFullFrameMaxBytes = 1536ull * 1024 * 1024;

struct PluginState {
    int hostVersion = 0;

    bool resetRequested = false;
    unsigned int resetOverrideMask = 0;

    // 回写滑块用：宿主在 FilterInitialize 传进来的服务指针，生命周期覆盖回调。
    TriglavPlugInPropertySetDecimalValueProc setDecimalValueProc = nullptr;

    lilith::PanelState panel;
};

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

// -----------------------------------------------------------------------------
// 几何与分块
// -----------------------------------------------------------------------------

struct RectI { int l, t, r, b; };
bool Empty(const RectI& r) { return r.r <= r.l || r.b <= r.t; }
RectI FromSdk(const TriglavPlugInRect& r) { return { (int)r.left, (int)r.top, (int)r.right, (int)r.bottom }; }
TriglavPlugInRect ToSdk(const RectI& r) {
    TriglavPlugInRect o{};
    o.left = r.l; o.top = r.t; o.right = r.r; o.bottom = r.b;
    return o;
}
RectI Intersect(const RectI& a, const RectI& b) {
    return { (std::max)(a.l, b.l), (std::max)(a.t, b.t), (std::min)(a.r, b.r), (std::min)(a.b, b.b) };
}

bool CollectBlocks(TriglavPlugInOffscreenObject obj, TriglavPlugInOffscreenService* os,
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

bool RequiresFullImageStats(const GradeParams& params) {
    return std::fabs(params.texture) > 0.01f || std::fabs(params.clarity) > 0.01f ||
        std::fabs(params.highlights) > 0.01f || std::fabs(params.shadows) > 0.01f ||
        std::fabs(params.dehaze) > 0.01f;
}

// -----------------------------------------------------------------------------
// 参数读取
// -----------------------------------------------------------------------------

// 从 property 对象读全部参数；返回成功读取的项数（14 项中小于 14 说明有项读不到）。
int ReadParamsFrom(TriglavPlugInPropertyService* ps, TriglavPlugInPropertyObject prop, GradeParams& p) {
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

void ReadParams(TriglavPlugInServer* server, GradeParams& p, int* gotOut) {
    *gotOut = 0;
    TriglavPlugInPropertyObject prop = nullptr;
    TriglavPlugInFilterRunRecord* frr = server->recordSuite.filterRunRecord;
    if (!frr || !frr->getPropertyProc) return;
    const TriglavPlugInInt apiRes = frr->getPropertyProc(&prop, server->hostObject);
    if (apiRes != kTriglavPlugInAPIResultSuccess || !prop) {
        lilith::LogLine("getPropertyProc res=%ld prop=%p", (long)apiRes, (void*)prop);
        return;
    }

    TriglavPlugInPropertyService* ps = server->serviceSuite.propertyService;
    *gotOut = ReadParamsFrom(ps, prop, p);

    // 读不全时逐项打印返回码，定位是「项不存在」还是「值读不出」
    if (*gotOut < kSliderCount && ps && ps->getDecimalValueProc) {
        char codes[128] = {};
        size_t pos = 0;
        for (int key = kPropBrightness; key <= kPropDehaze; key++) {
            TriglavPlugInDouble v = 0.0;
            const TriglavPlugInInt rc = ps->getDecimalValueProc(&v, prop, key);
            pos += (size_t)snprintf(codes + pos, sizeof(codes) - pos, "%d:%ld ", key, (long)rc);
            if (pos >= sizeof(codes) - 16) break;
        }
        lilith::LogLine("decimal read codes %s", codes);
        if (ps->getDecimalDefaultValueProc) {
            TriglavPlugInDouble dv = -1.0;
            const TriglavPlugInInt rc = ps->getDecimalDefaultValueProc(&dv, prop, kPropExposure);
            lilith::LogLine("exposure default rc=%ld v=%.2f", (long)rc, (double)dv);
        }
    }
}

void ApplyResetOverrides(PluginState* st, GradeParams& params) {
    if (!st) return;
    if (st->resetRequested) {
        st->resetOverrideMask = (1u << kSliderCount) - 1u;
        st->resetRequested = false;
        lilith::LogLine("reset: enabled zero overrides for %d parameters", kSliderCount);
    }

    float* values[] = { &params.brightness, &params.contrast, &params.exposure,
        &params.highlights, &params.shadows, &params.whites, &params.blacks,
        &params.tint, &params.temp, &params.saturation, &params.vibrance,
        &params.texture, &params.clarity, &params.dehaze };
    for (int i = 0; i < kSliderCount; i++)
        if (st->resetOverrideMask & (1u << i)) *values[i] = 0.f;
}

// -----------------------------------------------------------------------------
// 进度回调（整图路径用）
// -----------------------------------------------------------------------------

struct CoreProgressContext {
    PluginState* state;
    TriglavPlugInFilterRunRecord* record;
    TriglavPlugInHostObject host;
    int total;
    int offset = 0;
    bool exitRequested = false;
    bool restartRequested = false;
};

bool ReportCoreProgress(int done, int, void* context) {
    CoreProgressContext* progress = (CoreProgressContext*)context;
    if (progress->record->processProc) {
        TriglavPlugInInt result = kTriglavPlugInFilterRunProcessResultContinue;
        progress->state->panel.activeProcessState = kTriglavPlugInFilterRunProcessStateContinue;
        progress->record->processProc(&result, progress->host, kTriglavPlugInFilterRunProcessStateContinue);
        progress->state->panel.activeProcessState = 0;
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

// -----------------------------------------------------------------------------
// 执行
// -----------------------------------------------------------------------------

// 灰度层只有 dcr 有效：dcg/dcb 等于 dcr，重复写同一个字节会让结果取决于最后一次写。
void WritePixel(uint8_t* dstPixel, bool gray, TriglavPlugInInt dcr, TriglavPlugInInt dcg,
                TriglavPlugInInt dcb, const uint8_t* rgb) {
    dstPixel[dcr] = rgb[0];
    if (!gray) {
        dstPixel[dcg] = rgb[1];
        dstPixel[dcb] = rgb[2];
    }
}

void BlendPixel(uint8_t* dstPixel, bool gray, TriglavPlugInInt dcr, TriglavPlugInInt dcg,
                TriglavPlugInInt dcb, const uint8_t* rgb, int mask) {
    dstPixel[dcr] = (uint8_t)(((int)rgb[0] * mask + (int)dstPixel[dcr] * (255 - mask)) / 255);
    if (!gray) {
        dstPixel[dcg] = (uint8_t)(((int)rgb[1] * mask + (int)dstPixel[dcg] * (255 - mask)) / 255);
        dstPixel[dcb] = (uint8_t)(((int)rgb[2] * mask + (int)dstPixel[dcb] * (255 - mask)) / 255);
    }
}

void RunFilterOnce(PluginState* st, TriglavPlugInServer* server, TriglavPlugInInt* result,
                   bool callStart, bool* restartRequested) {
    *result = kTriglavPlugInCallResultFailed;
    if (restartRequested) *restartRequested = false;

    TriglavPlugInHostObject host = server->hostObject;
    TriglavPlugInFilterRunRecord* frr = server->recordSuite.filterRunRecord;
    TriglavPlugInOffscreenService* os = server->serviceSuite.offscreenService;
    if (!st || !frr || !os || !frr->getSourceOffscreenProc || !frr->getDestinationOffscreenProc) {
        lilith::Fail(result, L"宿主滤镜接口不完整");
        return;
    }

    TriglavPlugInBool maskSelected = kTriglavPlugInBoolFalse;
    if (frr->isLayerMaskSelectedProc) frr->isLayerMaskSelectedProc(&maskSelected, host);
    if (maskSelected) {
        lilith::Fail(result, L"当前选中的是图层蒙版，请选中图像图层");
        return;
    }

    if (callStart && frr->processProc) {
        TriglavPlugInInt state = kTriglavPlugInFilterRunProcessResultContinue;
        st->panel.activeProcessState = kTriglavPlugInFilterRunProcessStateStart;
        frr->processProc(&state, host, kTriglavPlugInFilterRunProcessStateStart);
        st->panel.activeProcessState = 0;
        if (state == kTriglavPlugInFilterRunProcessResultExit ||
            state == kTriglavPlugInFilterRunProcessResultRestart) {
            if (state == kTriglavPlugInFilterRunProcessResultRestart && restartRequested)
                *restartRequested = true;
            *result = kTriglavPlugInCallResultSuccess;
            return;
        }
    }
    st->panel.hasLiveParams = true;

    GradeParams params;
    int got = 0;
    ReadParams(server, params, &got);
    ApplyResetOverrides(st, params);
    const auto t0 = std::chrono::steady_clock::now();

    TriglavPlugInOffscreenObject src = nullptr;
    TriglavPlugInOffscreenObject dst = nullptr;
    if (frr->getSourceOffscreenProc(&src, host) != kTriglavPlugInAPIResultSuccess || !src ||
        frr->getDestinationOffscreenProc(&dst, host) != kTriglavPlugInAPIResultSuccess || !dst) {
        lilith::Fail(result, L"读取图层失败");
        return;
    }

    TriglavPlugInInt w = 0, h = 0;
    if (!os->getWidthProc || !os->getHeightProc ||
        os->getWidthProc(&w, src) != kTriglavPlugInAPIResultSuccess ||
        os->getHeightProc(&h, src) != kTriglavPlugInAPIResultSuccess || w <= 0 || h <= 0) {
        lilith::Fail(result, L"图层尺寸读取失败");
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
        lilith::Fail(result, L"读取通道类型失败");
        return;
    }
    bool gray = false;
    if (order == kTriglavPlugInOffscreenChannelOrderGrayAlpha) gray = true;
    else if (order == kTriglavPlugInOffscreenChannelOrderRGBAlpha) gray = false;
    else {
        lilith::Fail(result, L"只支持彩色或灰度栅格图层");
        return;
    }

    TriglavPlugInInt cr = 0, cg = 1, cb = 2;
    if (!gray && (!os->getRGBChannelIndexProc ||
        os->getRGBChannelIndexProc(&cr, &cg, &cb, src) != kTriglavPlugInAPIResultSuccess)) {
        lilith::Fail(result, L"读取 RGB 通道索引失败");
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
            lilith::Fail(result, L"读取选区失败");
            return;
        }
        TriglavPlugInRect sr = {};
        if (frr->getSelectAreaRectProc(&sr, host) != kTriglavPlugInAPIResultSuccess) {
            lilith::Fail(result, L"读取选区范围失败");
            return;
        }
        RectI rr = Intersect(FromSdk(sr), rect);
        if (Empty(rr)) {
            lilith::Fail(result, L"选区为空");
            return;
        }
        selRect = rr;
        hasSelection = true;
    }

    const RectI writeRect = hasSelection ? Intersect(rect, selRect) : rect;
    std::vector<RectI> dstBlocks;
    if (!Empty(writeRect) && !CollectBlocks(dst, os, writeRect, dstBlocks)) {
        lilith::Fail(result, L"读取目标图层分块失败（图层可能为空）");
        return;
    }
    TriglavPlugInInt dcr = cr, dcg = cg, dcb = cb;
    if (!gray && (!os->getRGBChannelIndexProc ||
        os->getRGBChannelIndexProc(&dcr, &dcg, &dcb, dst) != kTriglavPlugInAPIResultSuccess)) {
        lilith::Fail(result, L"读取目标通道索引失败");
        return;
    }
    if (gray) { dcr = dcg = dcb = 0; }
    if (hasSelection && !os->getBlockSelectAreaProc) {
        lilith::Fail(result, L"选区蒙版接口不可用");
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
                st->panel.activeProcessState = kTriglavPlugInFilterRunProcessStateContinue;
                frr->processProc(&processResult, host, kTriglavPlugInFilterRunProcessStateContinue);
                st->panel.activeProcessState = 0;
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
                lilith::Fail(result, L"读取源图层分块失败");
                return;
            }

            void* dstAddr = nullptr;
            TriglavPlugInInt dstRowBytes = 0, dstPixelBytes = 0;
            TriglavPlugInRect dstSdkRect = {};
            if (os->getBlockImageProc(&dstAddr, &dstRowBytes, &dstPixelBytes, &dstSdkRect, dst, &pos) != kTriglavPlugInAPIResultSuccess ||
                !dstAddr || dstRowBytes <= 0 || dstPixelBytes <= 0) {
                lilith::Fail(result, L"读取目标图层分块失败");
                return;
            }

            RectI ir = Intersect(Intersect(Intersect(blk, writeRect), FromSdk(srcSdkRect)), FromSdk(dstSdkRect));
            if (Empty(ir)) {
                lilith::Fail(result, L"源图层与目标图层分块范围不匹配");
                return;
            }
            if ((int)(std::max)({ (int)cr, (int)cg, (int)cb }) >= srcPixelBytes ||
                (int)(std::max)({ (int)dcr, (int)dcg, (int)dcb }) >= dstPixelBytes ||
                (long long)(ir.r - blk.l) * srcPixelBytes > srcRowBytes ||
                (long long)(ir.r - blk.l) * dstPixelBytes > dstRowBytes) {
                lilith::Fail(result, L"图层分块像素布局无效");
                return;
            }

            const bool directRgba = !hasSelection && srcPixelBytes == 4 && dstPixelBytes == 4 &&
                cr == 0 && cg == 1 && cb == 2 && dcr == 0 && dcg == 1 && dcb == 2;
            if (directRgba) {
                const size_t copyBytes = (size_t)(ir.r - ir.l) * 4u;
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
                    lilith::Fail(result, L"分块调色计算失败");
                    lilith::LogLine("block grade failed: %s", err.c_str());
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

            const int chunkWidth = ir.r - ir.l;
            const int chunkHeight = ir.b - ir.t;
            const size_t rowSize = (size_t)chunkWidth * 4u;
            if ((size_t)chunkHeight > (std::numeric_limits<size_t>::max)() / rowSize) {
                lilith::Fail(result, L"图层分块缓冲区尺寸溢出");
                return;
            }
            try {
                chunk.resize(rowSize * (size_t)chunkHeight);
            } catch (const std::exception&) {
                lilith::Fail(result, L"图层分块缓冲内存不足");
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
                lilith::Fail(result, L"分块调色计算失败");
                lilith::LogLine("block grade failed: %s", err.c_str());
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
                        const int mask = selectionRow && x >= selectionRect.l && x < selectionRect.r
                            ? selectionRow[(size_t)(x - blk.l) * (size_t)selectionPixelBytes] : 0;
                        if (mask <= 0) continue;
                        if (mask < 255) {
                            BlendPixel(destinationPixel, gray, dcr, dcg, dcb, outputPixel, mask);
                            continue;
                        }
                    }
                    WritePixel(destinationPixel, gray, dcr, dcg, dcb, outputPixel);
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
            st->panel.activeProcessState = kTriglavPlugInFilterRunProcessStateContinue;
            frr->processProc(&processResult, host, kTriglavPlugInFilterRunProcessStateContinue);
            st->panel.activeProcessState = 0;
            if (processResult == kTriglavPlugInFilterRunProcessResultExit ||
                processResult == kTriglavPlugInFilterRunProcessResultRestart) {
                if (processResult == kTriglavPlugInFilterRunProcessResultRestart && restartRequested)
                    *restartRequested = true;
                *result = kTriglavPlugInCallResultSuccess;
                return;
            }
            st->panel.activeProcessState = kTriglavPlugInFilterRunProcessStateEnd;
            frr->processProc(&processResult, host, kTriglavPlugInFilterRunProcessStateEnd);
            st->panel.activeProcessState = 0;
            if (processResult == kTriglavPlugInFilterRunProcessResultExit ||
                processResult == kTriglavPlugInFilterRunProcessResultRestart) {
                if (processResult == kTriglavPlugInFilterRunProcessResultRestart && restartRequested)
                    *restartRequested = true;
                *result = kTriglavPlugInCallResultSuccess;
                return;
            }
        }

        *result = kTriglavPlugInCallResultSuccess;
        lilith::LogLine("v%s stream run %dx%d blocks=%d got=%d bri=%.0f con=%.0f exp=%.2f",
                        lilith::VersionString(),
                        (int)w, (int)h, done, got, params.brightness, params.contrast, params.exposure);
        return;
    }

    // 局部效果先构建全图统计，再沿用整图计算与分块写回路径。
    std::vector<RectI> srcBlocks;
    if (!os->getBlockImageProc || !CollectBlocks(src, os, rect, srcBlocks)) {
        lilith::Fail(result, L"读取源图层分块失败（图层可能为空）");
        return;
    }

    const size_t W = (size_t)w, H = (size_t)h;
    if (W > (std::numeric_limits<int>::max)() / 4 || W > (std::numeric_limits<size_t>::max)() / 4 / H) {
        lilith::Fail(result, L"图层尺寸超出可处理范围");
        return;
    }
    const size_t fullBytes = W * H * 4;
    if (fullBytes > kFullFrameMaxBytes) {
        lilith::LogLine("full-frame buffer too large: %llu bytes (limit %llu)",
                        (unsigned long long)fullBytes, (unsigned long long)kFullFrameMaxBytes);
        lilith::Fail(result, L"图层过大，局部效果需要整图缓冲");
        return;
    }
    std::vector<uint8_t> buf;
    try {
        buf.assign(fullBytes, 255);
    } catch (const std::exception&) {
        lilith::LogLine("full-frame buffer alloc failed: %llu bytes", (unsigned long long)fullBytes);
        lilith::Fail(result, L"整图缓冲内存不足");
        return;
    }

    const auto tRead0 = std::chrono::steady_clock::now();

    const int coreProgressUnits = 1000;
    CoreProgressContext coreProgress{ st, frr, host,
        (int)srcBlocks.size() + coreProgressUnits + (int)dstBlocks.size() };
    if (frr->setProgressTotalProc)
        frr->setProgressTotalProc(host, (TriglavPlugInInt)(std::max)(coreProgress.total, 1));

    int readDone = 0;
    for (const RectI& blk : srcBlocks) {
        if (frr->processProc) {
            TriglavPlugInInt processResult = kTriglavPlugInFilterRunProcessResultContinue;
            st->panel.activeProcessState = kTriglavPlugInFilterRunProcessStateContinue;
            frr->processProc(&processResult, host, kTriglavPlugInFilterRunProcessStateContinue);
            st->panel.activeProcessState = 0;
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
        const RectI ir = Intersect(FromSdk(imgRect), blk);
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
    const double msRead = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - tRead0).count();

    // 2) 调色
    std::string err;
    const auto tCore0 = std::chrono::steady_clock::now();
    coreProgress.offset = (int)srcBlocks.size();
    const bool coreOk = GradeRgba8(buf.data(), (int)w, (int)h, (int)W * 4, params, &err,
                                   ReportCoreProgress, &coreProgress);
    if (!coreOk && (coreProgress.exitRequested || coreProgress.restartRequested)) {
        if (coreProgress.restartRequested && restartRequested) *restartRequested = true;
        *result = kTriglavPlugInCallResultSuccess;
        return;
    }
    if (!coreOk) {
        lilith::Fail(result, L"调色计算失败");
        lilith::LogLine("grade failed: %s", err.c_str());
        return;
    }

    const double msCore = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - tCore0).count();

    if (frr->processProc) {
        TriglavPlugInInt pr = kTriglavPlugInFilterRunProcessResultContinue;
        st->panel.activeProcessState = kTriglavPlugInFilterRunProcessStateContinue;
        frr->processProc(&pr, host, kTriglavPlugInFilterRunProcessStateContinue);
        st->panel.activeProcessState = 0;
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
            st->panel.activeProcessState = kTriglavPlugInFilterRunProcessStateEnd;
            frr->processProc(&pe, host, kTriglavPlugInFilterRunProcessStateEnd);
            st->panel.activeProcessState = 0;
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

    const auto tWrite0 = std::chrono::steady_clock::now();
    int done = 0;
    bool cancelled = false;

    for (const RectI& blk : dstBlocks) {
        if (frr->processProc) {
            TriglavPlugInInt pr = kTriglavPlugInFilterRunProcessResultContinue;
            st->panel.activeProcessState = kTriglavPlugInFilterRunProcessStateContinue;
            frr->processProc(&pr, host, kTriglavPlugInFilterRunProcessStateContinue);
            st->panel.activeProcessState = 0;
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

        const RectI ir = Intersect(Intersect(FromSdk(imgRect), blk), writeRect);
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
                    BlendPixel(dp, gray, dcr, dcg, dcb, bp, s);
                    continue;
                }
                WritePixel(dp, gray, dcr, dcg, dcb, bp);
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
    const double msWrite = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - tWrite0).count();

    // 宿主让 Exit/Restart 时不能发 End：End 表示「这次运行正常结束」，
    // 发出去会让 CSP 把预览运行当成完成，取消预览/改参数就会直接把对话框关掉。
    if (cancelled) {
        *result = kTriglavPlugInCallResultSuccess;
        if (restartRequested && *restartRequested) return;
        lilith::LogLine("run cancelled by host after %d blocks", done);
        return;
    }

    if (frr->processProc) {
        TriglavPlugInInt pe = kTriglavPlugInFilterRunProcessResultContinue;
        st->panel.activeProcessState = kTriglavPlugInFilterRunProcessStateEnd;
        frr->processProc(&pe, host, kTriglavPlugInFilterRunProcessStateEnd);
        st->panel.activeProcessState = 0;
        if (pe == kTriglavPlugInFilterRunProcessResultExit ||
            pe == kTriglavPlugInFilterRunProcessResultRestart) {
            if (pe == kTriglavPlugInFilterRunProcessResultRestart && restartRequested)
                *restartRequested = true;
            *result = kTriglavPlugInCallResultSuccess;
            return;
        }
    }

    *result = kTriglavPlugInCallResultSuccess;
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    lilith::LogLine("v%s full-frame run %dx%d %.0fms (read=%.0f core=%.0f write=%.0f) got=%d "
                    "bri=%.0f con=%.0f exp=%.2f hi=%.0f sh=%.0f wh=%.0f bl=%.0f tint=%.0f temp=%.0f "
                    "sat=%.0f vib=%.0f tex=%.0f cla=%.0f deh=%.0f sel=%d",
                    lilith::VersionString(),
                    (int)w, (int)h, ms, msRead, msCore, msWrite, got,
                    params.brightness, params.contrast, params.exposure, params.highlights, params.shadows,
                    params.whites, params.blacks, params.tint, params.temp, params.saturation, params.vibrance,
                    params.texture, params.clarity, params.dehaze,
                    hasSelection ? 1 : 0);
}

void RunFilter(PluginState* st, TriglavPlugInServer* server, TriglavPlugInInt* result) {
    if (!st) {
        *result = kTriglavPlugInCallResultFailed;
        return;
    }
    if (st->panel.inRun) {
        *result = kTriglavPlugInCallResultSuccess;
        return;
    }
    struct RunGuard {
        lilith::PanelState* panel;
        explicit RunGuard(lilith::PanelState* p) : panel(p) { panel->inRun = true; }
        ~RunGuard() { panel->inRun = false; panel->activeProcessState = 0; }
    } guard(&st->panel);

    bool callStart = true;
    int passes = 0;
    for (;;) {
        st->panel.BeginPass();
        bool restartRequested = false;
        RunFilterOnce(st, server, result, callStart, &restartRequested);
        callStart = false;
        if (!restartRequested) break;
        // 宿主若持续返回 Restart，裸 for(;;) 会一直转。
        if (++passes >= lilith::kMaxRestartPasses) {
            lilith::LogLine("restart limit reached (%d), stop", passes);
            break;
        }
    }

    // 复位掩码与 resetRequested 同生命周期：一次运行结束就清掉。
    // 否则复位 → 关面板 → 重开 → 只调一项，其余 13 项仍被强制为 0。
    st->resetOverrideMask = 0;
}

// -----------------------------------------------------------------------------
// 属性回调
// -----------------------------------------------------------------------------

void TRIGLAV_PLUGIN_CALLBACK PropertyCallBack(TriglavPlugInInt* result,
                                             TriglavPlugInPropertyObject prop,
                                             const TriglavPlugInInt itemKey,
                                             const TriglavPlugInInt notify,
                                             TriglavPlugInPtr data) {
    if (!result) return;
    *result = kTriglavPlugInPropertyCallBackResultNoModify;
    PluginState* st = (PluginState*)data;
    if (!st || st->panel.updatingUi) return;

    if (itemKey == kPropReset) {
        if (notify != kTriglavPlugInPropertyCallBackNotifyButtonPushed) return;
        int resetValues = 0;
        st->panel.updatingUi = true;
        if (prop && st->setDecimalValueProc) {
            for (int key = kPropBrightness; key <= kPropDehaze; key++) {
                if (st->setDecimalValueProc(prop, key, 0.0) == kTriglavPlugInAPIResultSuccess)
                    resetValues++;
            }
        }
        st->panel.updatingUi = false;
        st->resetRequested = true;
        lilith::LogLine("reset button: reset %d slider values", resetValues);
        lilith::ForceModify(st->panel, result);
        return;
    }

    if (itemKey < kPropBrightness || itemKey > kPropDehaze) return;
    if (notify != kTriglavPlugInPropertyCallBackNotifyValueChanged) return;
    // Start 阶段宿主自检会发一次 ValueChanged，不算用户编辑。
    if (!lilith::LiveEditAllowed(st->panel)) return;

    st->resetOverrideMask &= ~(1u << (itemKey - kPropBrightness));
    lilith::RequestModify(st->panel, result);
}

// -----------------------------------------------------------------------------
// 面板
// -----------------------------------------------------------------------------

const lilith::PropItem kPanelItems[] = {
    { kPropBrightness, kStrBrightness, lilith::PropKind::Decimal, 'b', 0.0,  -100.0, 100.0 },
    { kPropContrast,   kStrContrast,   lilith::PropKind::Decimal, 'c', 0.0,  -100.0, 100.0 },
    { kPropExposure,   kStrExposure,   lilith::PropKind::Decimal, 'e', 0.0,  -5.0,   5.0   },
    { kPropHighlights, kStrHighlights, lilith::PropKind::Decimal, 'h', 0.0,  -100.0, 100.0 },
    { kPropShadows,    kStrShadows,    lilith::PropKind::Decimal, 's', 0.0,  -100.0, 100.0 },
    { kPropWhites,     kStrWhites,     lilith::PropKind::Decimal, 'w', 0.0,  -100.0, 100.0 },
    { kPropBlacks,     kStrBlacks,     lilith::PropKind::Decimal, 'l', 0.0,  -100.0, 100.0 },
    { kPropTint,       kStrTint,       lilith::PropKind::Decimal, 't', 0.0,  -100.0, 100.0 },
    { kPropTemp,       kStrTemp,       lilith::PropKind::Decimal, 'm', 0.0,  -100.0, 100.0 },
    { kPropSaturation, kStrSaturation, lilith::PropKind::Decimal, 'a', 0.0,  -100.0, 100.0 },
    { kPropVibrance,   kStrVibrance,   lilith::PropKind::Decimal, 'v', 0.0,  -100.0, 100.0 },
    { kPropTexture,    kStrTexture,    lilith::PropKind::Decimal, 'x', 0.0,  -100.0, 100.0 },
    { kPropClarity,    kStrClarity,    lilith::PropKind::Decimal, 'r', 0.0,  -100.0, 100.0 },
    { kPropDehaze,     kStrDehaze,     lilith::PropKind::Decimal, 'd', 0.0,  -100.0, 100.0 },
    { kPropReset,      kStrReset,      lilith::PropKind::Button,  0,   0.0,  0.0,    1.0   },
};

void FilterInitialize(TriglavPlugInInt* result, TriglavPlugInServer* server, void* data) {
    *result = kTriglavPlugInCallResultFailed;
    PluginState* st = (PluginState*)data;
    if (!st) {
        lilith::LogLine("filter init: no module state");
        return;
    }

    st->panel.hasLiveParams = false;

    // 属性回调会用它回写滑块，必须在挂回调之前取到。
    TriglavPlugInPropertyService* ps = server ? server->serviceSuite.propertyService : nullptr;
    st->setDecimalValueProc = ps ? ps->setDecimalValueProc : nullptr;

    lilith::PanelSpec spec{};
    spec.categoryStringId = kStrCategory;
    spec.nameStringId = kStrName;
    spec.items = kPanelItems;
    spec.itemCount = (int)(sizeof(kPanelItems) / sizeof(kPanelItems[0]));
    spec.hostVersion = st->hostVersion;
    lilith::BuildPanel(result, server, spec, PropertyCallBack, st);
}

// -----------------------------------------------------------------------------
// 模块状态
// -----------------------------------------------------------------------------

void* CreateState(int hostVersion) {
    PluginState* st = new (std::nothrow) PluginState();
    if (!st) return nullptr;
    st->hostVersion = hostVersion;
    return st;
}

void DestroyState(void* data) {
    delete (PluginState*)data;
}

void FilterRunHook(TriglavPlugInInt* result, TriglavPlugInServer* server, void* data) {
    RunFilter((PluginState*)data, server, result);
}

}  // namespace

namespace lilith {

const PluginHooks& Hooks() {
    static const PluginHooks kHooks = {
        kModuleID,
        kComponent,
        LILITH_VERSION_STRING,
        &CreateState,
        &DestroyState,
        &FilterInitialize,
        &FilterRunHook,
    };
    return kHooks;
}

}  // namespace lilith
