// 模拟 CSP 宿主：伪造 offscreen service、filter run record 与 property service。
// 只用于离线自测 shared/host，不链接任何宿主代码。
#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

#include "TriglavPlugInSDK/TriglavPlugInSDK.h"
#include "lilith_host.h"

namespace mock {

struct Block {
    lilith::RectI rect{};
    std::vector<uint8_t> pixels;
    int pixelBytes = 4;
    int rowBytes = 0;
    int forcedPixelBytes = -1;  // >=0 时覆盖返回值，用来构造非法布局
    int forcedRowBytes = -1;
};

struct Offscreen {
    int width = 0;
    int height = 0;
    lilith::RectI rect{};
    int channelOrder = kTriglavPlugInOffscreenChannelOrderRGBAlpha;
    int rgb[3] = { 0, 1, 2 };
    int pixelBytes = 4;
    int forcedRowBytes = -1;
    std::vector<Block> blocks;
};

struct Host {
    Offscreen src;
    Offscreen dst;
    Offscreen sel;  // 选区蒙版：每像素 1 字节

    bool maskSelected = false;
    bool hasSelection = false;
    lilith::RectI selRect{};

    double decimals[64] = {};
    int enumerations[64] = {};

    // processProc 脚本；用完后一律返回 Continue。
    std::vector<int> startResults;
    std::vector<int> continueResults;
    std::vector<int> endResults;
    size_t startIndex = 0;
    size_t continueIndex = 0;
    size_t endIndex = 0;

    // 观测：每次 processProc 的 (state, 返回结果)。
    std::vector<std::pair<int, int>> calls;
    int progressTotal = 0;
    std::vector<int> progressDone;
    std::vector<lilith::RectI> updates;

    TriglavPlugInFilterRunRecord frr{};
    TriglavPlugInOffscreenService os{};
    TriglavPlugInPropertyService ps{};
    TriglavPlugInPropertyService2 ps2{};
    TriglavPlugInServer server{};

    void Wire();
};

// -----------------------------------------------------------------------------
// 宿主接口实现
// -----------------------------------------------------------------------------

inline bool Intersects(const lilith::RectI& a, const lilith::RectI& b) {
    return a.l < b.r && b.l < a.r && a.t < b.b && b.t < a.b;
}

inline Host* AsHost(TriglavPlugInHostObject host) { return (Host*)host; }
inline Offscreen* AsOffscreen(TriglavPlugInOffscreenObject object) { return (Offscreen*)object; }

inline TriglavPlugInInt TRIGLAV_PLUGIN_API MockGetWidth(TriglavPlugInInt* width,
                                                        TriglavPlugInOffscreenObject object) {
    *width = AsOffscreen(object)->width;
    return kTriglavPlugInAPIResultSuccess;
}

inline TriglavPlugInInt TRIGLAV_PLUGIN_API MockGetHeight(TriglavPlugInInt* height,
                                                         TriglavPlugInOffscreenObject object) {
    *height = AsOffscreen(object)->height;
    return kTriglavPlugInAPIResultSuccess;
}

inline TriglavPlugInInt TRIGLAV_PLUGIN_API MockGetRect(TriglavPlugInRect* rect,
                                                       TriglavPlugInOffscreenObject object) {
    *rect = lilith::ToSdk(AsOffscreen(object)->rect);
    return kTriglavPlugInAPIResultSuccess;
}

inline TriglavPlugInInt TRIGLAV_PLUGIN_API
MockGetChannelOrder(TriglavPlugInInt* order, TriglavPlugInOffscreenObject object) {
    *order = AsOffscreen(object)->channelOrder;
    return kTriglavPlugInAPIResultSuccess;
}

inline TriglavPlugInInt TRIGLAV_PLUGIN_API
MockGetRgbIndex(TriglavPlugInInt* r, TriglavPlugInInt* g, TriglavPlugInInt* b,
                TriglavPlugInOffscreenObject object) {
    const Offscreen* off = AsOffscreen(object);
    *r = off->rgb[0];
    *g = off->rgb[1];
    *b = off->rgb[2];
    return kTriglavPlugInAPIResultSuccess;
}

inline TriglavPlugInInt TRIGLAV_PLUGIN_API
MockGetBlockRectCount(TriglavPlugInInt* count, TriglavPlugInOffscreenObject object,
                      TriglavPlugInRect* bounds) {
    const Offscreen* off = AsOffscreen(object);
    const lilith::RectI b = bounds ? lilith::FromSdk(*bounds) : off->rect;
    int n = 0;
    for (const Block& blk : off->blocks)
        if (Intersects(blk.rect, b)) n++;
    *count = n;
    return kTriglavPlugInAPIResultSuccess;
}

inline TriglavPlugInInt TRIGLAV_PLUGIN_API
MockGetBlockRect(TriglavPlugInRect* rect, TriglavPlugInInt index,
                 TriglavPlugInOffscreenObject object, TriglavPlugInRect* bounds) {
    const Offscreen* off = AsOffscreen(object);
    const lilith::RectI b = bounds ? lilith::FromSdk(*bounds) : off->rect;
    int seen = 0;
    for (const Block& blk : off->blocks) {
        if (!Intersects(blk.rect, b)) continue;
        if (seen++ == index) {
            *rect = lilith::ToSdk(blk.rect);
            return kTriglavPlugInAPIResultSuccess;
        }
    }
    return kTriglavPlugInAPIResultFailed;
}

inline TriglavPlugInInt TRIGLAV_PLUGIN_API
MockGetBlockImage(TriglavPlugInPtr* address, TriglavPlugInInt* rowBytes,
                  TriglavPlugInInt* pixelBytes, TriglavPlugInRect* rect,
                  TriglavPlugInOffscreenObject object, TriglavPlugInPoint* pos) {
    Offscreen* off = AsOffscreen(object);
    for (Block& blk : off->blocks) {
        if (blk.rect.l != pos->x || blk.rect.t != pos->y) continue;
        *address = blk.pixels.empty() ? nullptr : blk.pixels.data();
        *rowBytes = blk.forcedRowBytes >= 0
            ? blk.forcedRowBytes
            : (blk.rowBytes > 0 ? blk.rowBytes
                                : (blk.rect.r - blk.rect.l) * blk.pixelBytes);
        *pixelBytes = blk.forcedPixelBytes >= 0 ? blk.forcedPixelBytes : blk.pixelBytes;
        *rect = lilith::ToSdk(blk.rect);
        return kTriglavPlugInAPIResultSuccess;
    }
    return kTriglavPlugInAPIResultFailed;
}

inline TriglavPlugInInt TRIGLAV_PLUGIN_API
MockGetSelectAreaBlock(TriglavPlugInPtr* address, TriglavPlugInInt* rowBytes,
                       TriglavPlugInInt* pixelBytes, TriglavPlugInRect* rect,
                       TriglavPlugInOffscreenObject object, TriglavPlugInPoint* pos) {
    return MockGetBlockImage(address, rowBytes, pixelBytes, rect, object, pos);
}

inline TriglavPlugInInt TRIGLAV_PLUGIN_API
MockIsLayerMaskSelected(TriglavPlugInBool* selected, TriglavPlugInHostObject host) {
    *selected = AsHost(host)->maskSelected ? kTriglavPlugInBoolTrue : kTriglavPlugInBoolFalse;
    return kTriglavPlugInAPIResultSuccess;
}

inline TriglavPlugInInt TRIGLAV_PLUGIN_API
MockHasSelectArea(TriglavPlugInBool* has, TriglavPlugInHostObject host) {
    *has = AsHost(host)->hasSelection ? kTriglavPlugInBoolTrue : kTriglavPlugInBoolFalse;
    return kTriglavPlugInAPIResultSuccess;
}

inline TriglavPlugInInt TRIGLAV_PLUGIN_API
MockGetSelectAreaRect(TriglavPlugInRect* rect, TriglavPlugInHostObject host) {
    *rect = lilith::ToSdk(AsHost(host)->selRect);
    return kTriglavPlugInAPIResultSuccess;
}

inline TriglavPlugInInt TRIGLAV_PLUGIN_API
MockGetSelectArea(TriglavPlugInOffscreenObject* object, TriglavPlugInHostObject host) {
    *object = reinterpret_cast<TriglavPlugInOffscreenObject>(&AsHost(host)->sel);
    return kTriglavPlugInAPIResultSuccess;
}

inline TriglavPlugInInt TRIGLAV_PLUGIN_API
MockGetSource(TriglavPlugInOffscreenObject* object, TriglavPlugInHostObject host) {
    *object = reinterpret_cast<TriglavPlugInOffscreenObject>(&AsHost(host)->src);
    return kTriglavPlugInAPIResultSuccess;
}

inline TriglavPlugInInt TRIGLAV_PLUGIN_API
MockGetDestination(TriglavPlugInOffscreenObject* object, TriglavPlugInHostObject host) {
    *object = reinterpret_cast<TriglavPlugInOffscreenObject>(&AsHost(host)->dst);
    return kTriglavPlugInAPIResultSuccess;
}

inline int NextScript(std::vector<int>& script, size_t* index) {
    if (*index < script.size()) return script[(*index)++];
    return kTriglavPlugInFilterRunProcessResultContinue;
}

inline TriglavPlugInInt TRIGLAV_PLUGIN_API
MockProcess(TriglavPlugInInt* result, TriglavPlugInHostObject host,
            const TriglavPlugInInt state) {
    Host* h = AsHost(host);
    int value = kTriglavPlugInFilterRunProcessResultContinue;
    if (state == kTriglavPlugInFilterRunProcessStateStart)
        value = NextScript(h->startResults, &h->startIndex);
    else if (state == kTriglavPlugInFilterRunProcessStateContinue)
        value = NextScript(h->continueResults, &h->continueIndex);
    else if (state == kTriglavPlugInFilterRunProcessStateEnd)
        value = NextScript(h->endResults, &h->endIndex);
    h->calls.push_back({ (int)state, value });
    *result = value;
    return kTriglavPlugInAPIResultSuccess;
}

inline TriglavPlugInInt TRIGLAV_PLUGIN_API
MockSetProgressTotal(TriglavPlugInHostObject host, const TriglavPlugInInt total) {
    AsHost(host)->progressTotal = (int)total;
    return kTriglavPlugInAPIResultSuccess;
}

inline TriglavPlugInInt TRIGLAV_PLUGIN_API
MockSetProgressDone(TriglavPlugInHostObject host, const TriglavPlugInInt done) {
    AsHost(host)->progressDone.push_back((int)done);
    return kTriglavPlugInAPIResultSuccess;
}

inline TriglavPlugInInt TRIGLAV_PLUGIN_API
MockUpdateRect(TriglavPlugInHostObject host, const TriglavPlugInRect* rect) {
    AsHost(host)->updates.push_back(lilith::FromSdk(*rect));
    return kTriglavPlugInAPIResultSuccess;
}

inline TriglavPlugInInt TRIGLAV_PLUGIN_API
MockGetProperty(TriglavPlugInPropertyObject* property, TriglavPlugInHostObject host) {
    *property = (TriglavPlugInPropertyObject)host;
    return kTriglavPlugInAPIResultSuccess;
}

inline TriglavPlugInInt TRIGLAV_PLUGIN_API
MockGetDecimal(TriglavPlugInDouble* value, TriglavPlugInPropertyObject property,
               const TriglavPlugInInt key) {
    *value = AsHost((TriglavPlugInHostObject)property)->decimals[key & 63];
    return kTriglavPlugInAPIResultSuccess;
}

inline TriglavPlugInInt TRIGLAV_PLUGIN_API
MockGetEnumeration(TriglavPlugInInt* value, TriglavPlugInPropertyObject property,
                   const TriglavPlugInInt key) {
    *value = AsHost((TriglavPlugInHostObject)property)->enumerations[key & 63];
    return kTriglavPlugInAPIResultSuccess;
}

inline void Host::Wire() {
    src.pixelBytes = src.pixelBytes > 0 ? src.pixelBytes : 4;
    dst.pixelBytes = dst.pixelBytes > 0 ? dst.pixelBytes : 4;
    sel.pixelBytes = 1;
    sel.channelOrder = kTriglavPlugInOffscreenChannelOrderSelectArea;

    frr.isLayerMaskSelectedProc = &MockIsLayerMaskSelected;
    frr.getSourceOffscreenProc = &MockGetSource;
    frr.getDestinationOffscreenProc = &MockGetDestination;
    frr.getSelectAreaRectProc = &MockGetSelectAreaRect;
    frr.hasSelectAreaOffscreenProc = &MockHasSelectArea;
    frr.getSelectAreaOffscreenProc = &MockGetSelectArea;
    frr.updateDestinationOffscreenRectProc = &MockUpdateRect;
    frr.getPropertyProc = &MockGetProperty;
    frr.processProc = &MockProcess;
    frr.setProgressTotalProc = &MockSetProgressTotal;
    frr.setProgressDoneProc = &MockSetProgressDone;

    os.getWidthProc = &MockGetWidth;
    os.getHeightProc = &MockGetHeight;
    os.getRectProc = &MockGetRect;
    os.getChannelOrderProc = &MockGetChannelOrder;
    os.getRGBChannelIndexProc = &MockGetRgbIndex;
    os.getBlockRectCountProc = &MockGetBlockRectCount;
    os.getBlockRectProc = &MockGetBlockRect;
    os.getBlockImageProc = &MockGetBlockImage;
    os.getBlockSelectAreaProc = &MockGetSelectAreaBlock;

    ps.getDecimalValueProc = &MockGetDecimal;
    ps2.getEnumerationValueProc = &MockGetEnumeration;

    server.recordSuite.filterRunRecord = &frr;
    server.serviceSuite.offscreenService = &os;
    server.serviceSuite.propertyService = &ps;
    server.serviceSuite.propertyService2 = &ps2;
    server.hostObject = (TriglavPlugInHostObject)this;
}

// 往 Offscreen 里加一个块，按块尺寸分配像素缓冲。
inline Block& AddBlock(Offscreen& off, const lilith::RectI& rect) {
    Block blk;
    blk.rect = rect;
    blk.pixelBytes = off.pixelBytes;
    blk.rowBytes = (rect.r - rect.l) * off.pixelBytes;
    blk.pixels.assign((size_t)blk.rowBytes * (size_t)(rect.b - rect.t), 0);
    off.blocks.push_back(std::move(blk));
    return off.blocks.back();
}

inline uint8_t* PixelAt(Block& blk, int x, int y) {
    return blk.pixels.data() + (size_t)(y - blk.rect.t) * (size_t)blk.rowBytes +
        (size_t)(x - blk.rect.l) * (size_t)blk.pixelBytes;
}

inline const uint8_t* PixelAt(const Block& blk, int x, int y) {
    return blk.pixels.data() + (size_t)(y - blk.rect.t) * (size_t)blk.rowBytes +
        (size_t)(x - blk.rect.l) * (size_t)blk.pixelBytes;
}

}  // namespace mock
