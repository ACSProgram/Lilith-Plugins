// MixGrade：CSP 滤镜插件，LR Color Mixer 风格（6 个固定色相带）。
// 面板由 CSP 按 property 自动生成；入口、日志与面板构建来自 shared/。
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <exception>
#include <limits>
#include <new>
#include <string>
#include <vector>

#include "TriglavPlugInSDK/TriglavPlugInSDK.h"
#include "lilith_entry.h"
#include "lilith_io.h"
#include "lilith_props.h"
#include "mixgrade_core.h"
#include "version.h"

namespace {

constexpr const char* kModuleID = "2C2DCE4E-9547-441C-ACAA-D13D4813A48E";
constexpr const char* kComponent = "MixGrade";

struct PluginState {
    int hostVersion = 0;

    bool resetRequested = false;
    bool pendingBandSwitch = false;
    int resetBand = -1;

    int selectedBand = 0;
    MixerParams params;

    // 回写控件用：宿主在 FilterInitialize 传进来的服务指针，生命周期覆盖回调。
    TriglavPlugInPropertySetDecimalValueProc setDecimalValueProc = nullptr;

    lilith::PanelState panel;
};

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

// -----------------------------------------------------------------------------
// 参数读写
// -----------------------------------------------------------------------------

int BandFromEnum(TriglavPlugInInt value) {
    if (value < 0 || value >= MixerParams::kBandCount) return 0;
    return (int)value;
}

void StoreBand(PluginState* st, int band, int axis, double value) {
    if (!st || band < 0 || band >= MixerParams::kBandCount) return;
    float* dst = axis == 0 ? &st->params.hue[band]
               : axis == 1 ? &st->params.sat[band]
                           : &st->params.lum[band];
    *dst = (float)value;
}

void WriteSliders(PluginState* st, TriglavPlugInPropertyObject prop) {
    if (!st || !prop || !st->setDecimalValueProc) return;
    const int b = st->selectedBand;
    if (b < 0 || b >= MixerParams::kBandCount) return;
    st->panel.updatingUi = true;
    st->setDecimalValueProc(prop, kPropHue, st->params.hue[b]);
    st->setDecimalValueProc(prop, kPropSat, st->params.sat[b]);
    st->setDecimalValueProc(prop, kPropLum, st->params.lum[b]);
    st->panel.updatingUi = false;
}

void ReadParams(TriglavPlugInServer* server, PluginState* st, int* gotOut) {
    *gotOut = 0;
    if (!server || !st) return;
    TriglavPlugInFilterRunRecord* frr = server->recordSuite.filterRunRecord;
    if (!frr || !frr->getPropertyProc) return;
    TriglavPlugInPropertyObject prop = nullptr;
    if (frr->getPropertyProc(&prop, server->hostObject) != kTriglavPlugInAPIResultSuccess || !prop) {
        lilith::LogLine("getPropertyProc failed");
        return;
    }

    TriglavPlugInPropertyService* ps = server->serviceSuite.propertyService;
    TriglavPlugInPropertyService2* ps2 = server->serviceSuite.propertyService2;
    if (!ps || !ps2) return;

    TriglavPlugInInt color = 0;
    const bool haveColor = ps2->getEnumerationValueProc &&
        ps2->getEnumerationValueProc(&color, prop, kPropColor) == kTriglavPlugInAPIResultSuccess;
    const int band = haveColor ? BandFromEnum(color) : st->selectedBand;
    const bool bandChanged = band != st->selectedBand || st->pendingBandSwitch;
    st->selectedBand = band;
    if (haveColor) (*gotOut)++;

    // 切换颜色：不要把上一颜色的滑块值读进新颜色；只回写新颜色已存的值。
    // 如果复位后立刻切色，复位只作用于旧颜色，不能把新颜色一起清掉。
    if (bandChanged) {
        st->pendingBandSwitch = false;
        st->resetRequested = false;
        st->resetBand = -1;
        WriteSliders(st, prop);
        return;
    }

    // 复位只清当前颜色这一页的三个值，其他颜色保持不动。
    if (st->resetRequested && st->resetBand == st->selectedBand) {
        const int b = st->selectedBand;
        st->params.hue[b] = 0.0f;
        st->params.sat[b] = 0.0f;
        st->params.lum[b] = 0.0f;
        st->resetRequested = false;
        st->resetBand = -1;
        WriteSliders(st, prop);
        lilith::LogLine("reset applied: band=%d", b);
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

    int got = 0;
    ReadParams(server, st, &got);
    const MixerParams params = st->params;
    const auto t0 = std::chrono::steady_clock::now();
    lilith::LogLine("prepare: got=%d band=%d neutral=%d", got, st->selectedBand, params.IsNeutral() ? 1 : 0);

    // 不因 neutral 跳过像素处理：复位后必须把源像素重新写回目标，
    // 否则预览会停留在上一轮的调整结果。neutral 时核心是恒等，成本只是拷贝。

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
    if (Empty(writeRect) || dstBlocks.empty()) {
        lilith::Fail(result, L"没有可写入的区域");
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

        // 无选区且源/目标都是 RGBA 直排时，直接把源块整段拷进目标块就地处理，
        // 省掉一次 gather/scatter。选区、灰度、通道重排仍走下面的中间缓冲路径。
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
            if (!MixerApplyRgba8(destinationPixels, ir.r - ir.l, ir.b - ir.t, (int)dstRowBytes,
                                 params, &err, ir.l, ir.t)) {
                lilith::Fail(result, L"混色器计算失败");
                lilith::LogLine("block mix failed: %s", err.c_str());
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
            lilith::Fail(result, L"混色器计算失败");
            lilith::LogLine("block mix failed: %s", err.c_str());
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

    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    lilith::LogLine("v%s run %dx%d blocks=%d got=%d band=%d hue=%.0f sat=%.0f lum=%.0f %.0fms",
                    lilith::VersionString(), (int)w, (int)h, done, got, st->selectedBand,
                    params.hue[st->selectedBand], params.sat[st->selectedBand],
                    params.lum[st->selectedBand], ms);
    *result = kTriglavPlugInCallResultSuccess;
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
        if (!restartRequested) return;
        // 宿主若持续返回 Restart，裸 for(;;) 会一直转。
        if (++passes >= lilith::kMaxRestartPasses) {
            lilith::LogLine("restart limit reached (%d), stop", passes);
            return;
        }
    }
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

    if (itemKey == kPropColor && notify == kTriglavPlugInPropertyCallBackNotifyValueChanged) {
        // 不在通知栈里读属性；只置待切换标记，下一次 RunFilter 在 Start 之后处理。
        st->pendingBandSwitch = true;
        lilith::ForceModify(st->panel, result);
        return;
    }

    if (itemKey == kPropReset) {
        if (notify != kTriglavPlugInPropertyCallBackNotifyButtonPushed) return;
        // 只复位当前颜色，其他颜色带保持不动。
        const int b = st->selectedBand;
        if (b >= 0 && b < MixerParams::kBandCount) {
            st->params.hue[b] = 0.0f;
            st->params.sat[b] = 0.0f;
            st->params.lum[b] = 0.0f;
        }
        st->resetBand = b;
        st->resetRequested = true;
        st->panel.updatingUi = true;
        if (st->setDecimalValueProc) {
            st->setDecimalValueProc(prop, kPropHue, 0.0);
            st->setDecimalValueProc(prop, kPropSat, 0.0);
            st->setDecimalValueProc(prop, kPropLum, 0.0);
        }
        st->panel.updatingUi = false;
        lilith::LogLine("reset requested: band=%d", b);
        // 按钮动作不能被滑杆通知的合并逻辑吞掉，强制发一次 Modify，刷新预览。
        lilith::ForceModify(st->panel, result);
        return;
    }

    if (itemKey >= kPropHue && itemKey <= kPropLum &&
        notify == kTriglavPlugInPropertyCallBackNotifyValueChanged) {
        // 不在回调里读值；下一次 Start 之后统一读。
        // Start 阶段宿主自检触发的 ValueChanged 不算用户编辑，否则每轮多一次 Restart。
        if (lilith::LiveEditAllowed(st->panel)) lilith::RequestModify(st->panel, result);
    }
}

// -----------------------------------------------------------------------------
// 面板
// -----------------------------------------------------------------------------

const lilith::EnumEntry kColorEnums[] = {
    { 0, kStrColorRed },
    { 1, kStrColorYellow },
    { 2, kStrColorGreen },
    { 3, kStrColorCyan },
    { 4, kStrColorBlue },
    { 5, kStrColorMagenta },
};

const lilith::PropItem kPanelItems[] = {
    // 颜色下拉：6 个固定色相
    { kPropColor, kStrColor, lilith::PropKind::Enumeration, 'k', 0.0, 0.0, 0.0,
      kColorEnums, (int)(sizeof(kColorEnums) / sizeof(kColorEnums[0])) },
    { kPropHue, kStrHue, lilith::PropKind::Decimal, 'h', 0.0, -100.0, 100.0 },
    { kPropSat, kStrSat, lilith::PropKind::Decimal, 's', 0.0, -100.0, 100.0 },
    { kPropLum, kStrLum, lilith::PropKind::Decimal, 'l', 0.0, -100.0, 100.0 },
    { kPropReset, kStrReset, lilith::PropKind::Button, 0, 0.0, 0.0, 1.0 },
};

void FilterInitialize(TriglavPlugInInt* result, TriglavPlugInServer* server, void* data) {
    *result = kTriglavPlugInCallResultFailed;
    PluginState* st = (PluginState*)data;
    if (!st) {
        lilith::LogLine("filter init: no module state");
        return;
    }

    st->params = MixerParams{};
    st->selectedBand = 0;
    st->resetRequested = false;
    st->resetBand = -1;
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
