#include "lilith_host.h"

#include <algorithm>
#include <exception>
#include <limits>

#include "lilith_entry.h"
#include "lilith_io.h"

namespace lilith {
namespace {

constexpr TriglavPlugInInt kStateContinue = kTriglavPlugInFilterRunProcessStateContinue;
constexpr TriglavPlugInInt kStateStart = kTriglavPlugInFilterRunProcessStateStart;
constexpr TriglavPlugInInt kStateEnd = kTriglavPlugInFilterRunProcessStateEnd;

constexpr TriglavPlugInInt kResultContinue = kTriglavPlugInFilterRunProcessResultContinue;
constexpr TriglavPlugInInt kResultRestart = kTriglavPlugInFilterRunProcessResultRestart;
constexpr TriglavPlugInInt kResultExit = kTriglavPlugInFilterRunProcessResultExit;

bool MaxChannelFits(const ChannelMap& ch, int pixelBytes) {
    if (pixelBytes <= 0 || ch.r < 0 || ch.g < 0 || ch.b < 0) return false;
    const TriglavPlugInInt maxCh = (std::max)({ch.r, ch.g, ch.b});
    return (int)maxCh < pixelBytes;
}

// 校验一个块内的像素布局：通道下标在像素内，取到的最后一行不越出 rowBytes。
bool LayoutFits(const RectI& blk, const RectI& used, int pixelBytes, int rowBytes,
                const ChannelMap& ch) {
    if (!MaxChannelFits(ch, pixelBytes) || rowBytes <= 0) return false;
    const long long usedBytes = (long long)(used.r - blk.l) * pixelBytes;
    return usedBytes <= rowBytes;
}

void ReadImageLayout(const TriglavPlugInOffscreenObject object,
                     TriglavPlugInOffscreenService* os, const RectI& bounds,
                     std::vector<RectI>* out, std::wstring* err) {
    out->clear();
    err->clear();
    if (!os->getBlockRectCountProc || !os->getBlockRectProc) {
        *err = L"图层分块接口不可用";
        return;
    }
    TriglavPlugInRect b = ToSdk(bounds);
    TriglavPlugInInt count = 0;
    if (os->getBlockRectCountProc(&count, object, &b) != kTriglavPlugInAPIResultSuccess) {
        *err = L"读取图层分块数量失败";
        return;
    }
    if (count <= 0) return;
    if (count > 4000000) {
        *err = L"图层分块数量异常";
        return;
    }
    out->reserve((size_t)count);
    for (TriglavPlugInInt i = 0; i < count; i++) {
        TriglavPlugInRect br = {};
        if (os->getBlockRectProc(&br, i, object, &b) != kTriglavPlugInAPIResultSuccess) {
            out->clear();
            *err = L"读取图层分块范围失败";
            return;
        }
        const RectI r = Intersect(FromSdk(br), bounds);
        if (!Empty(r)) out->push_back(r);
    }
}

bool ReadChannelOrder(const TriglavPlugInOffscreenObject object,
                      TriglavPlugInOffscreenService* os, bool* gray, ChannelMap* ch,
                      std::wstring* err) {
    TriglavPlugInInt order = 0;
    if (!os->getChannelOrderProc ||
        os->getChannelOrderProc(&order, object) != kTriglavPlugInAPIResultSuccess) {
        *err = L"读取通道类型失败";
        return false;
    }
    if (order == kTriglavPlugInOffscreenChannelOrderGrayAlpha) {
        *gray = true;
        *ch = ChannelMap{0, 0, 0};
        return true;
    }
    if (order != kTriglavPlugInOffscreenChannelOrderRGBAlpha) {
        *err = L"只支持彩色（RGB）或灰度栅格图层";
        return false;
    }
    *gray = false;
    if (!os->getRGBChannelIndexProc ||
        os->getRGBChannelIndexProc(&ch->r, &ch->g, &ch->b, object) !=
            kTriglavPlugInAPIResultSuccess) {
        *err = L"读取 RGB 通道索引失败";
        return false;
    }
    return true;
}

bool ContinuePass(TriglavPlugInFilterRunRecord* frr, PanelState& panel,
                  TriglavPlugInHostObject host, PassOutcome* outcome) {
    *outcome = PassOutcome::Completed;
    if (!frr->processProc) return true;
    TriglavPlugInInt result = kResultContinue;
    panel.activeProcessState = kStateContinue;
    frr->processProc(&result, host, kStateContinue);
    panel.activeProcessState = 0;
    if (result == kResultRestart) {
        *outcome = PassOutcome::Restarted;
        return false;
    }
    if (result == kResultExit) {
        *outcome = PassOutcome::Exited;
        return false;
    }
    return true;
}

// 正常完成时发 End；End 也可能要求重跑或退出。
PassOutcome FinishPass(TriglavPlugInFilterRunRecord* frr, PanelState& panel,
                       TriglavPlugInHostObject host) {
    if (!frr->processProc) return PassOutcome::Completed;
    TriglavPlugInInt result = kResultContinue;
    panel.activeProcessState = kStateEnd;
    frr->processProc(&result, host, kStateEnd);
    panel.activeProcessState = 0;
    if (result == kResultRestart) return PassOutcome::Restarted;
    if (result == kResultExit) return PassOutcome::Exited;
    return PassOutcome::Completed;
}

struct PrepareProgress {
    TriglavPlugInFilterRunRecord* frr = nullptr;
    PanelState* panel = nullptr;
    TriglavPlugInHostObject host = nullptr;
    int offset = 0;  // 整图阶段之前的进度（读源块的块数）
    int units = 0;   // 整图阶段本身占的份额
    bool exitRequested = false;
    bool restartRequested = false;
};

bool EngineTick(void* data, int done, int total) {
    PrepareProgress* p = (PrepareProgress*)data;
    if (p->frr->processProc) {
        TriglavPlugInInt result = kResultContinue;
        p->panel->activeProcessState = kStateContinue;
        p->frr->processProc(&result, p->host, kStateContinue);
        p->panel->activeProcessState = 0;
        if (result == kResultRestart) {
            p->restartRequested = true;
            return false;
        }
        if (result == kResultExit) {
            p->exitRequested = true;
            return false;
        }
    }
    // prepare 的刻度可以是任意值，按 units 归一化后再叠加 offset。
    if (p->units > 0 && p->frr->setProgressDoneProc) {
        int mapped = total > 0 ? (int)((long long)done * p->units / total) : done;
        if (mapped < 0) mapped = 0;
        if (mapped > p->units) mapped = p->units;
        p->frr->setProgressDoneProc(p->host, (TriglavPlugInInt)(p->offset + mapped));
    }
    return true;
}

// 读取一个块的选区蒙版；不可用时返回 nullptr，本块不写像素。
// 蒙版缓冲以本块左上角（我们传进去的 pos）为原点，所以下标用 blk.l / blk.t 换算。
const uint8_t* ReadSelectionBlock(const LayerPair& layer,
                                  TriglavPlugInOffscreenService* os, const RectI& blk,
                                  TriglavPlugInInt* rowBytes, TriglavPlugInInt* pixelBytes,
                                  RectI* clip) {
    *rowBytes = 0;
    *pixelBytes = 0;
    *clip = RectI{};
    if (!layer.hasSelection || !os->getBlockSelectAreaProc) return nullptr;

    TriglavPlugInPoint pos = { blk.l, blk.t };
    void* addr = nullptr;
    TriglavPlugInInt row = 0;
    TriglavPlugInInt pixel = 0;
    TriglavPlugInRect rect = {};
    if (os->getBlockSelectAreaProc(&addr, &row, &pixel, &rect, layer.selObj, &pos) !=
            kTriglavPlugInAPIResultSuccess ||
        !addr || row <= 0 || pixel <= 0) {
        return nullptr;
    }

    // 用实际交集校验，而不是“端点减块原点”这种可能为负的表达式。
    const RectI sel = Intersect(FromSdk(rect), blk);
    if (Empty(sel)) return nullptr;
    if ((long long)(sel.r - blk.l) * pixel > row) return nullptr;

    *rowBytes = row;
    *pixelBytes = pixel;
    *clip = sel;
    return (const uint8_t*)addr;
}

// 把一个源块展开成 RGBA8：灰度复制单通道，彩色按通道下标重排。
// dst 的第一行对应块内 used.t，行距单位为字节；fillAlpha 用于中间缓冲。
void GatherBlock(const uint8_t* srcAddr, int srcRowBytes, int srcPixelBytes, const RectI& blk,
                 const RectI& used, const LayerPair& layer, uint8_t* dst, int dstStride,
                 bool fillAlpha) {
    for (int y = used.t; y < used.b; y++) {
        const uint8_t* sourceRow = srcAddr + (size_t)(y - blk.t) * (size_t)srcRowBytes;
        uint8_t* outRow = dst + (size_t)(y - used.t) * (size_t)dstStride;
        for (int x = used.l; x < used.r; x++) {
            const uint8_t* sourcePixel = sourceRow + (size_t)(x - blk.l) * (size_t)srcPixelBytes;
            uint8_t* outPixel = outRow + (size_t)(x - used.l) * 4u;
            if (layer.gray) {
                outPixel[0] = outPixel[1] = outPixel[2] = sourcePixel[layer.srcCh.r];
            } else {
                outPixel[0] = sourcePixel[layer.srcCh.r];
                outPixel[1] = sourcePixel[layer.srcCh.g];
                outPixel[2] = sourcePixel[layer.srcCh.b];
            }
            if (fillAlpha) outPixel[3] = 255;
        }
    }
}

// 取一个像素的蒙版值；越出蒙版块范围按 0 处理（不写）。
int MaskAt(const uint8_t* maskRow, const RectI& clip, int maskPixelBytes, const RectI& blk, int x) {
    if (!maskRow || x < clip.l || x >= clip.r) return 0;
    return maskRow[(size_t)(x - blk.l) * (size_t)maskPixelBytes];
}

// 按蒙版把一个 RGBA8 结果写回目标像素：alpha 不动，灰度只写单通道。
void WriteBack(uint8_t* dstPixel, const LayerPair& layer, const uint8_t* outPixel, int mask) {
    if (mask < 255) {
        dstPixel[layer.dstCh.r] = (uint8_t)(
            ((int)outPixel[0] * mask + (int)dstPixel[layer.dstCh.r] * (255 - mask)) / 255);
        if (!layer.gray) {
            dstPixel[layer.dstCh.g] = (uint8_t)(
                ((int)outPixel[1] * mask + (int)dstPixel[layer.dstCh.g] * (255 - mask)) / 255);
            dstPixel[layer.dstCh.b] = (uint8_t)(
                ((int)outPixel[2] * mask + (int)dstPixel[layer.dstCh.b] * (255 - mask)) / 255);
        }
        return;
    }
    dstPixel[layer.dstCh.r] = outPixel[0];
    if (!layer.gray) {
        dstPixel[layer.dstCh.g] = outPixel[1];
        dstPixel[layer.dstCh.b] = outPixel[2];
    }
}

// 把一个 RGBA8 结果块写回目标块；src 的第一行对应块内 used.t。
void ScatterBlock(const uint8_t* src, int srcStride, uint8_t* dstAddr, int dstRowBytes,
                  int dstPixelBytes, const RectI& blk, const RectI& used, const LayerPair& layer,
                  const uint8_t* selAddr, int selRowBytes, int selPixelBytes,
                  const RectI& selClip) {
    for (int y = used.t; y < used.b; y++) {
        uint8_t* dstRow = dstAddr + (size_t)(y - blk.t) * (size_t)dstRowBytes;
        const uint8_t* outRow = src + (size_t)(y - used.t) * (size_t)srcStride;
        const uint8_t* maskRow =
            selAddr && y >= selClip.t && y < selClip.b
                ? selAddr + (size_t)(y - blk.t) * (size_t)selRowBytes
                : nullptr;
        for (int x = used.l; x < used.r; x++) {
            const int mask =
                layer.hasSelection ? MaskAt(maskRow, selClip, selPixelBytes, blk, x) : 255;
            if (mask <= 0) continue;
            WriteBack(dstRow + (size_t)(x - blk.l) * (size_t)dstPixelBytes, layer,
                      outRow + (size_t)(x - used.l) * 4u, mask);
        }
    }
}

}  // namespace

bool Empty(const RectI& rect) { return rect.r <= rect.l || rect.b <= rect.t; }

RectI FromSdk(const TriglavPlugInRect& rect) {
    return { (int)rect.left, (int)rect.top, (int)rect.right, (int)rect.bottom };
}

TriglavPlugInRect ToSdk(const RectI& rect) {
    TriglavPlugInRect out{};
    out.left = rect.l;
    out.top = rect.t;
    out.right = rect.r;
    out.bottom = rect.b;
    return out;
}

RectI Intersect(const RectI& a, const RectI& b) {
    return { (std::max)(a.l, b.l), (std::max)(a.t, b.t),
             (std::min)(a.r, b.r), (std::min)(a.b, b.b) };
}

bool IsLayerMaskSelected(TriglavPlugInServer* server) {
    if (!server) return false;
    TriglavPlugInFilterRunRecord* frr = server->recordSuite.filterRunRecord;
    if (!frr || !frr->isLayerMaskSelectedProc) return false;
    TriglavPlugInBool selected = kTriglavPlugInBoolFalse;
    frr->isLayerMaskSelectedProc(&selected, server->hostObject);
    return selected != kTriglavPlugInBoolFalse;
}

bool EnumerateBlocks(TriglavPlugInOffscreenObject object, TriglavPlugInOffscreenService* os,
                     const RectI& bounds, std::vector<RectI>* out, std::wstring* err) {
    if (!out || !err) return false;
    out->clear();
    err->clear();
    if (!object || !os) {
        *err = L"图层分块接口不可用";
        return false;
    }
    ReadImageLayout(object, os, bounds, out, err);
    return err->empty();
}

bool ResolveLayerPair(TriglavPlugInServer* server, LayerPair* out, std::wstring* err) {
    *out = LayerPair{};
    if (!err) return false;
    err->clear();
    if (!server) {
        *err = L"宿主滤镜接口不完整";
        return false;
    }

    TriglavPlugInFilterRunRecord* frr = server->recordSuite.filterRunRecord;
    TriglavPlugInOffscreenService* os = server->serviceSuite.offscreenService;
    if (!frr || !os || !frr->getSourceOffscreenProc || !frr->getDestinationOffscreenProc) {
        *err = L"宿主滤镜接口不完整";
        return false;
    }

    if (frr->getSourceOffscreenProc(&out->src, server->hostObject) !=
            kTriglavPlugInAPIResultSuccess ||
        !out->src ||
        frr->getDestinationOffscreenProc(&out->dst, server->hostObject) !=
            kTriglavPlugInAPIResultSuccess ||
        !out->dst) {
        *err = L"读取图层失败";
        return false;
    }

    TriglavPlugInInt width = 0;
    TriglavPlugInInt height = 0;
    if (!os->getWidthProc || !os->getHeightProc ||
        os->getWidthProc(&width, out->src) != kTriglavPlugInAPIResultSuccess ||
        os->getHeightProc(&height, out->src) != kTriglavPlugInAPIResultSuccess || width <= 0 ||
        height <= 0) {
        *err = L"图层尺寸读取失败";
        return false;
    }
    out->width = (int)width;
    out->height = (int)height;
    out->rect = { 0, 0, (int)width, (int)height };

    TriglavPlugInRect rc = {};
    if (os->getRectProc && os->getRectProc(&rc, out->src) == kTriglavPlugInAPIResultSuccess) {
        const RectI r = FromSdk(rc);
        if (!Empty(r) && (r.r - r.l) == out->width && (r.b - r.t) == out->height) out->rect = r;
    }

    if (!ReadChannelOrder(out->src, os, &out->gray, &out->srcCh, err)) return false;
    if (out->gray) {
        out->dstCh = out->srcCh;
    } else {
        out->dstCh = out->srcCh;
        if (out->dst != out->src &&
            (!os->getRGBChannelIndexProc ||
             os->getRGBChannelIndexProc(&out->dstCh.r, &out->dstCh.g, &out->dstCh.b, out->dst) !=
                 kTriglavPlugInAPIResultSuccess)) {
            *err = L"读取目标通道索引失败";
            return false;
        }
    }

    TriglavPlugInBool hasSel = kTriglavPlugInBoolFalse;
    if (frr->hasSelectAreaOffscreenProc)
        frr->hasSelectAreaOffscreenProc(&hasSel, server->hostObject);
    if (hasSel == kTriglavPlugInBoolFalse) return true;

    if (!frr->getSelectAreaOffscreenProc || !frr->getSelectAreaRectProc ||
        frr->getSelectAreaOffscreenProc(&out->selObj, server->hostObject) !=
            kTriglavPlugInAPIResultSuccess ||
        !out->selObj) {
        *err = L"读取选区失败";
        return false;
    }
    TriglavPlugInRect sr = {};
    if (frr->getSelectAreaRectProc(&sr, server->hostObject) != kTriglavPlugInAPIResultSuccess) {
        *err = L"读取选区范围失败";
        return false;
    }
    const RectI sel = Intersect(FromSdk(sr), out->rect);
    if (Empty(sel)) {
        *err = L"选区为空";
        return false;
    }
    out->hasSelection = true;
    out->selRect = sel;
    return true;
}

bool BeginRun(TriglavPlugInServer* server, PanelState& panel, bool callStart,
              PassOutcome* outcome) {
    *outcome = PassOutcome::Completed;
    if (!callStart || !server) return true;
    TriglavPlugInFilterRunRecord* frr = server->recordSuite.filterRunRecord;
    if (!frr || !frr->processProc) return true;

    TriglavPlugInInt result = kResultContinue;
    panel.activeProcessState = kStateStart;
    frr->processProc(&result, server->hostObject, kStateStart);
    panel.activeProcessState = 0;
    if (result == kResultRestart) {
        *outcome = PassOutcome::Restarted;
        return false;
    }
    if (result == kResultExit) {
        *outcome = PassOutcome::Exited;
        return false;
    }
    return true;
}

PassOutcome RunBlockPass(TriglavPlugInServer* server, PanelState& panel, const LayerPair& layer,
                         const BlockPassOptions& options, BlockApply apply, void* ctx,
                         std::wstring* err) {
    if (!err) return PassOutcome::Failed;
    err->clear();
    if (!server || !apply) {
        *err = L"宿主滤镜接口不完整";
        return PassOutcome::Failed;
    }
    TriglavPlugInFilterRunRecord* frr = server->recordSuite.filterRunRecord;
    TriglavPlugInOffscreenService* os = server->serviceSuite.offscreenService;
    if (!frr || !os || !os->getBlockImageProc) {
        *err = L"宿主滤镜接口不完整";
        return PassOutcome::Failed;
    }

    // selRect 在 ResolveLayerPair 里已经与图层 rect 求过交。
    const RectI writeRect = layer.hasSelection ? layer.selRect : layer.rect;
    if (layer.hasSelection && !os->getBlockSelectAreaProc) {
        *err = L"选区蒙版接口不可用";
        return PassOutcome::Failed;
    }

    std::vector<RectI> blocks;
    if (!Empty(writeRect)) {
        std::wstring layoutErr;
        ReadImageLayout(layer.dst, os, writeRect, &blocks, &layoutErr);
        if (!layoutErr.empty()) {
            *err = layoutErr;
            return PassOutcome::Failed;
        }
    }
    if (blocks.empty()) {
        // 空写区不是错误：发 End 让宿主正常收尾，面板保持打开。
        LogLine("empty write area, nothing to do");
        return FinishPass(frr, panel, server->hostObject);
    }

    if (frr->setProgressTotalProc)
        frr->setProgressTotalProc(server->hostObject,
                                  (TriglavPlugInInt)(std::max)(1, (int)blocks.size()));

    std::vector<uint8_t> chunk;
    int done = 0;
    for (const RectI& blk : blocks) {
        PassOutcome outcome = PassOutcome::Completed;
        if (!ContinuePass(frr, panel, server->hostObject, &outcome)) return outcome;

        TriglavPlugInPoint pos = { blk.l, blk.t };
        void* srcAddr = nullptr;
        TriglavPlugInInt srcRowBytes = 0;
        TriglavPlugInInt srcPixelBytes = 0;
        TriglavPlugInRect srcRect = {};
        if (!os->getBlockImageProc ||
            os->getBlockImageProc(&srcAddr, &srcRowBytes, &srcPixelBytes, &srcRect, layer.src,
                                  &pos) != kTriglavPlugInAPIResultSuccess) {
            LogLine("skip block %d,%d: source image unavailable", blk.l, blk.t);
            continue;
        }

        void* dstAddr = nullptr;
        TriglavPlugInInt dstRowBytes = 0;
        TriglavPlugInInt dstPixelBytes = 0;
        TriglavPlugInRect dstRect = {};
        if (os->getBlockImageProc(&dstAddr, &dstRowBytes, &dstPixelBytes, &dstRect, layer.dst,
                                  &pos) != kTriglavPlugInAPIResultSuccess) {
            LogLine("skip block %d,%d: destination image unavailable", blk.l, blk.t);
            continue;
        }
        // 宿主返回空指针时不能碰像素，否则就是空指针解引用。
        if (!srcAddr || !dstAddr) {
            LogLine("skip block %d,%d: null pixel buffer", blk.l, blk.t);
            continue;
        }

        const RectI used = Intersect(Intersect(blk, writeRect),
                                     Intersect(FromSdk(srcRect), FromSdk(dstRect)));
        if (Empty(used) || !LayoutFits(blk, used, srcPixelBytes, srcRowBytes, layer.srcCh) ||
            !LayoutFits(blk, used, dstPixelBytes, dstRowBytes, layer.dstCh)) {
            LogLine("skip block %d,%d: invalid pixel layout", blk.l, blk.t);
            continue;
        }

        const bool direct = options.allowDirectRgba && !layer.hasSelection &&
            srcPixelBytes == 4 && dstPixelBytes == 4 && layer.srcCh.r == 0 &&
            layer.srcCh.g == 1 && layer.srcCh.b == 2 && layer.dstCh.r == 0 &&
            layer.dstCh.g == 1 && layer.dstCh.b == 2;
        if (direct) {
            // 只拷 RGB，alpha 保持目标层原值，保证直写与缓冲路径逐字节一致。
            for (int y = used.t; y < used.b; y++) {
                const uint8_t* sourceRow =
                    (const uint8_t*)srcAddr + (size_t)(y - blk.t) * (size_t)srcRowBytes;
                uint8_t* destinationRow =
                    (uint8_t*)dstAddr + (size_t)(y - blk.t) * (size_t)dstRowBytes;
                for (int x = used.l; x < used.r; x++) {
                    const uint8_t* s = sourceRow + (size_t)(x - blk.l) * 4u;
                    uint8_t* d = destinationRow + (size_t)(x - blk.l) * 4u;
                    d[0] = s[0];
                    d[1] = s[1];
                    d[2] = s[2];
                }
            }

            uint8_t* destinationPixels = (uint8_t*)dstAddr +
                (size_t)(used.t - blk.t) * (size_t)dstRowBytes +
                (size_t)(used.l - blk.l) * 4u;
            if (!apply(ctx, destinationPixels, used.r - used.l, used.b - used.t,
                       (int)dstRowBytes, used.l, used.t, err)) {
                if (err->empty()) *err = L"分块计算失败";
                return PassOutcome::Failed;
            }
        } else {
            TriglavPlugInInt selRow = 0;
            TriglavPlugInInt selPixel = 0;
            RectI selClip{};
            const uint8_t* selAddr =
                ReadSelectionBlock(layer, os, blk, &selRow, &selPixel, &selClip);
            if (layer.hasSelection && !selAddr) {
                LogLine("skip block %d,%d: selection mask unavailable", blk.l, blk.t);
                continue;
            }

            const int chunkWidth = used.r - used.l;
            const int chunkHeight = used.b - used.t;
            const size_t rowSize = (size_t)chunkWidth * 4u;
            if ((size_t)chunkHeight > (std::numeric_limits<size_t>::max)() / rowSize) {
                *err = L"图层分块缓冲区尺寸溢出";
                return PassOutcome::Failed;
            }
            try {
                chunk.resize(rowSize * (size_t)chunkHeight);
            } catch (const std::exception&) {
                *err = L"图层分块缓冲内存不足";
                return PassOutcome::Failed;
            }

            GatherBlock((const uint8_t*)srcAddr, srcRowBytes, srcPixelBytes, blk, used, layer,
                        chunk.data(), (int)rowSize, true);
            if (!apply(ctx, chunk.data(), chunkWidth, chunkHeight, (int)rowSize, used.l, used.t,
                       err)) {
                if (err->empty()) *err = L"分块计算失败";
                return PassOutcome::Failed;
            }
            ScatterBlock(chunk.data(), (int)rowSize, (uint8_t*)dstAddr, dstRowBytes, dstPixelBytes,
                         blk, used, layer, selAddr, selRow, selPixel, selClip);
        }

        if (frr->updateDestinationOffscreenRectProc) {
            const TriglavPlugInRect ur = ToSdk(used);
            frr->updateDestinationOffscreenRectProc(server->hostObject, &ur);
        }
        done++;
        if (frr->setProgressDoneProc)
            frr->setProgressDoneProc(server->hostObject, (TriglavPlugInInt)done);
    }

    PassOutcome outcome = PassOutcome::Completed;
    if (!ContinuePass(frr, panel, server->hostObject, &outcome)) return outcome;
    return FinishPass(frr, panel, server->hostObject);
}

PassOutcome RunPreparedPass(TriglavPlugInServer* server, PanelState& panel, const LayerPair& layer,
                            const PreparedPassOptions& options, PrepareBuffer prepare, void* ctx,
                            std::wstring* err) {
    if (!err) return PassOutcome::Failed;
    err->clear();
    if (!server || !prepare) {
        *err = L"宿主滤镜接口不完整";
        return PassOutcome::Failed;
    }
    TriglavPlugInFilterRunRecord* frr = server->recordSuite.filterRunRecord;
    TriglavPlugInOffscreenService* os = server->serviceSuite.offscreenService;
    if (!frr || !os || !os->getBlockImageProc) {
        *err = L"宿主滤镜接口不完整";
        return PassOutcome::Failed;
    }

    // selRect 在 ResolveLayerPair 里已经与图层 rect 求过交。
    const RectI writeRect = layer.hasSelection ? layer.selRect : layer.rect;
    if (layer.hasSelection && !os->getBlockSelectAreaProc) {
        *err = L"选区蒙版接口不可用";
        return PassOutcome::Failed;
    }

    if (Empty(writeRect)) {
        LogLine("empty write area, nothing to do");
        return FinishPass(frr, panel, server->hostObject);
    }

    std::vector<RectI> dstBlocks;
    std::wstring layoutErr;
    ReadImageLayout(layer.dst, os, writeRect, &dstBlocks, &layoutErr);
    if (!layoutErr.empty()) {
        *err = layoutErr;
        return PassOutcome::Failed;
    }
    if (dstBlocks.empty()) {
        LogLine("empty write area, nothing to do");
        return FinishPass(frr, panel, server->hostObject);
    }

    std::vector<RectI> srcBlocks;
    ReadImageLayout(layer.src, os, layer.rect, &srcBlocks, &layoutErr);
    if (!layoutErr.empty()) {
        *err = layoutErr;
        return PassOutcome::Failed;
    }
    if (srcBlocks.empty()) {
        *err = L"读取源图层分块失败（图层可能为空）";
        return PassOutcome::Failed;
    }

    const size_t W = (size_t)layer.width;
    const size_t H = (size_t)layer.height;
    if (W > (std::numeric_limits<size_t>::max)() / 4 / (H ? H : 1) ||
        W > (size_t)((std::numeric_limits<int>::max)() / 4)) {
        // 后半条：行距要以 int 传给 prepare，超了就是未定义行为。
        *err = L"图层尺寸超出可处理范围";
        return PassOutcome::Failed;
    }
    const size_t fullBytes = W * H * 4;
    if (options.maxBufferBytes > 0 && fullBytes > options.maxBufferBytes) {
        LogLine("full-frame buffer too large: %llu bytes (limit %llu)",
                (unsigned long long)fullBytes, (unsigned long long)options.maxBufferBytes);
        *err = L"图层过大，局部效果需要整图缓冲";
        return PassOutcome::Failed;
    }

    std::vector<uint8_t> buffer;
    try {
        buffer.assign(fullBytes, 255);
    } catch (const std::exception&) {
        LogLine("full-frame buffer alloc failed: %llu bytes", (unsigned long long)fullBytes);
        *err = L"整图缓冲内存不足";
        return PassOutcome::Failed;
    }

    const int prepareUnits = (std::max)(0, options.prepareUnits);
    const int total = (std::max)(1, (int)srcBlocks.size() + prepareUnits + (int)dstBlocks.size());
    if (frr->setProgressTotalProc)
        frr->setProgressTotalProc(server->hostObject, (TriglavPlugInInt)total);

    int readDone = 0;
    for (const RectI& blk : srcBlocks) {
        PassOutcome outcome = PassOutcome::Completed;
        if (!ContinuePass(frr, panel, server->hostObject, &outcome)) return outcome;

        TriglavPlugInPoint pos = { blk.l, blk.t };
        void* addr = nullptr;
        TriglavPlugInInt rowBytes = 0;
        TriglavPlugInInt pixelBytes = 0;
        TriglavPlugInRect rect = {};
        if (!os->getBlockImageProc ||
            os->getBlockImageProc(&addr, &rowBytes, &pixelBytes, &rect, layer.src, &pos) !=
                kTriglavPlugInAPIResultSuccess) {
            LogLine("skip block %d,%d: source image unavailable", blk.l, blk.t);
            continue;
        }
        if (!addr) {
            LogLine("skip block %d,%d: null pixel buffer", blk.l, blk.t);
            continue;
        }
        const RectI used = Intersect(FromSdk(rect), blk);
        if (Empty(used) || !LayoutFits(blk, used, pixelBytes, rowBytes, layer.srcCh)) {
            LogLine("skip block %d,%d: invalid pixel layout", blk.l, blk.t);
            continue;
        }

        uint8_t* gatherTarget = buffer.data() +
            ((size_t)(used.t - layer.rect.t) * W + (size_t)(used.l - layer.rect.l)) * 4u;
        GatherBlock((const uint8_t*)addr, rowBytes, pixelBytes, blk, used, layer, gatherTarget,
                    (int)(W * 4), false);
        readDone++;
        if (frr->setProgressDoneProc)
            frr->setProgressDoneProc(server->hostObject, (TriglavPlugInInt)readDone);
    }

    PrepareProgress progress;
    progress.frr = frr;
    progress.panel = &panel;
    progress.host = server->hostObject;
    progress.offset = (int)srcBlocks.size();
    progress.units = prepareUnits;
    bool prepared = false;
    try {
        prepared = prepare(ctx, buffer.data(), layer.width, layer.height, (int)(W * 4), &EngineTick,
                           &progress, err);
    } catch (const std::exception&) {
        *err = L"整图计算失败";
        return PassOutcome::Failed;
    }
    if (progress.restartRequested) return PassOutcome::Restarted;
    if (progress.exitRequested) return PassOutcome::Exited;
    if (!prepared) {
        if (err->empty()) *err = L"整图计算失败";
        return PassOutcome::Failed;
    }

    int done = 0;
    for (const RectI& blk : dstBlocks) {
        PassOutcome outcome = PassOutcome::Completed;
        if (!ContinuePass(frr, panel, server->hostObject, &outcome)) return outcome;

        TriglavPlugInPoint pos = { blk.l, blk.t };
        void* addr = nullptr;
        TriglavPlugInInt rowBytes = 0;
        TriglavPlugInInt pixelBytes = 0;
        TriglavPlugInRect rect = {};
        if (!os->getBlockImageProc ||
            os->getBlockImageProc(&addr, &rowBytes, &pixelBytes, &rect, layer.dst, &pos) !=
                kTriglavPlugInAPIResultSuccess) {
            LogLine("skip block %d,%d: destination image unavailable", blk.l, blk.t);
            continue;
        }
        if (!addr) {
            LogLine("skip block %d,%d: null pixel buffer", blk.l, blk.t);
            continue;
        }
        const RectI used = Intersect(Intersect(blk, writeRect), FromSdk(rect));
        if (Empty(used) || !LayoutFits(blk, used, pixelBytes, rowBytes, layer.dstCh)) {
            LogLine("skip block %d,%d: invalid pixel layout", blk.l, blk.t);
            continue;
        }

        TriglavPlugInInt selRow = 0;
        TriglavPlugInInt selPixel = 0;
        RectI selClip{};
        const uint8_t* selAddr =
            ReadSelectionBlock(layer, os, blk, &selRow, &selPixel, &selClip);
        if (layer.hasSelection && !selAddr) {
            LogLine("skip block %d,%d: selection mask unavailable", blk.l, blk.t);
            continue;
        }

        const uint8_t* scatterSource = buffer.data() +
            ((size_t)(used.t - layer.rect.t) * W + (size_t)(used.l - layer.rect.l)) * 4u;
        ScatterBlock(scatterSource, (int)(W * 4), (uint8_t*)addr, rowBytes, pixelBytes, blk, used,
                     layer, selAddr, selRow, selPixel, selClip);

        if (frr->updateDestinationOffscreenRectProc) {
            const TriglavPlugInRect ur = ToSdk(used);
            frr->updateDestinationOffscreenRectProc(server->hostObject, &ur);
        }
        done++;
        if (frr->setProgressDoneProc)
            frr->setProgressDoneProc(server->hostObject,
                                     (TriglavPlugInInt)((int)srcBlocks.size() + prepareUnits +
                                                        done));
    }

    PassOutcome outcome = PassOutcome::Completed;
    if (!ContinuePass(frr, panel, server->hostObject, &outcome)) return outcome;
    return FinishPass(frr, panel, server->hostObject);
}

void RunPassLoop(PanelState& panel, void* ctx, PassFn pass) {
    if (panel.inRun) return;
    struct RunGuard {
        PanelState* panel;
        explicit RunGuard(PanelState* p) : panel(p) { panel->inRun = true; }
        ~RunGuard() {
            panel->inRun = false;
            panel->activeProcessState = 0;
        }
    } guard(&panel);

    bool callStart = true;
    int passes = 0;
    for (;;) {
        panel.BeginPass();
        const PassOutcome outcome = pass ? pass(ctx, callStart) : PassOutcome::Failed;
        callStart = false;
        if (outcome != PassOutcome::Restarted) break;
        if (++passes >= kMaxRestartPasses) {
            LogLine("restart limit reached (%d), stop", passes);
            break;
        }
    }
}

}  // namespace lilith
