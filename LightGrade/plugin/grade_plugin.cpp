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
    bool inRun = false;
    bool hasLiveParams = false;
    bool modifyIssuedThisPass = false;
    TriglavPlugInInt activeProcessState = 0;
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

// 属性读取

// 从 property 对象读全部参数；返回成功读取的项数（14 项中小于 14 说明有项读不到）
static int ReadParamsFrom(TriglavPlugInPropertyService* ps, TriglavPlugInPropertyService2* ps2,
                          TriglavPlugInPropertyObject prop, GradeParams& p) {
    if (!prop) return 0;
    int got = 0;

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
        if (ps->getIntegerValueProc(&v, prop, kPropProfile) == kTriglavPlugInAPIResultSuccess) {
            profile = (int)v;
            gotProfile = true;
        }
    }
    p.profile = (profile >= 0 && profile <= 3) ? profile : 0;
    if (gotProfile) got++;

    struct Item { int key; float* dst; };
    const Item items[] = {
        { kPropTemp, &p.temp }, { kPropTint, &p.tint }, { kPropExposure, &p.exposure },
        { kPropContrast, &p.contrast }, { kPropHighlights, &p.highlights }, { kPropShadows, &p.shadows },
        { kPropWhites, &p.whites }, { kPropBlacks, &p.blacks }, { kPropTexture, &p.texture },
        { kPropClarity, &p.clarity }, { kPropDehaze, &p.dehaze }, { kPropVibrance, &p.vibrance },
        { kPropSaturation, &p.saturation }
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
        for (int key = kPropTemp; key <= kPropSaturation; key++) {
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

static void Fail(PluginState* st, const wchar_t* msg) {
    if (st) st->lastError = msg;
    LogLine("ERROR: %s", WideToUtf8(msg).c_str());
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

    // 1) 源 -> 连续 RGBA 缓冲
    // 走分块直读：CSP 6 上 getBitmapProc/setBitmapProc 单次就要 2.5s 以上，
    // 而 Ben3Cutout 验证过的路径是 getBlockImageProc 直接拿图层像素指针。
    const size_t W = (size_t)w, H = (size_t)h;
    std::vector<uint8_t> buf(W * H * 4, 255);

    auto tRead0 = std::chrono::steady_clock::now();
    std::vector<RectI> srcBlocks;
    if (!os->getBlockImageProc || !CollectBlocks(src, os, rect, srcBlocks)) {
        Fail(st, L"读取源图层分块失败（图层可能为空）");
        return;
    }

    for (const RectI& blk : srcBlocks) {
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
    }
    double msRead = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - tRead0).count();

    // 2) 调色
    std::string err;
    auto tCore0 = std::chrono::steady_clock::now();
    if (!GradeRgba8(buf.data(), (int)w, (int)h, (int)W * 4, params, &err)) {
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
    RectI writeRect = hasSelection ? Intersect(rect, selRect) : rect;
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

    TriglavPlugInInt dcr = cr, dcg = cg, dcb = cb;
    if (!gray && (!os->getRGBChannelIndexProc ||
        os->getRGBChannelIndexProc(&dcr, &dcg, &dcb, dst) != kTriglavPlugInAPIResultSuccess)) {
        Fail(st, L"读取目标通道索引失败");
        return;
    }
    if (gray) { dcr = dcg = dcb = 0; }

    // 3) 写回：直接写目标图层分块
    auto tWrite0 = std::chrono::steady_clock::now();
    if (hasSelection && !os->getBlockSelectAreaProc) {
        Fail(st, L"选区蒙版接口不可用");
        return;
    }
    std::vector<RectI> dstBlocks;
    if (!os->getBlockImageProc || !CollectBlocks(dst, os, writeRect, dstBlocks)) {
        Fail(st, L"读取目标图层分块失败（图层可能为空）");
        return;
    }

    if (frr->setProgressTotalProc) frr->setProgressTotalProc(host, (TriglavPlugInInt)dstBlocks.size());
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
        if (frr->setProgressDoneProc) frr->setProgressDoneProc(host, (TriglavPlugInInt)done);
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
    LogLine("v0.4.3 run %dx%d %.0fms (read=%.0f core=%.0f write=%.0f) got=%d prof=%d t=%.1f/%.1f exp=%.2f con=%.0f hi=%.0f sh=%.0f wh=%.0f bl=%.0f tex=%.0f cla=%.0f deh=%.0f vib=%.0f sat=%.0f sel=%d",
            (int)w, (int)h, ms, msRead, msCore, msWrite, got,
            params.profile, params.temp, params.tint, params.exposure,
            params.contrast, params.highlights, params.shadows, params.whites, params.blacks,
            params.texture, params.clarity, params.dehaze, params.vibrance, params.saturation,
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
    if (result) *result = kTriglavPlugInPropertyCallBackResultNoModify;
    (void)prop;
    PluginState* st = (PluginState*)data;
    if (itemKey != kPropExposure && itemKey != kPropContrast &&
        itemKey != kPropTemp && itemKey != kPropTint &&
        (itemKey < kPropProfile || itemKey > kPropSaturation)) return;
    if (notify != kTriglavPlugInPropertyCallBackNotifyValueChanged || !st || !st->hasLiveParams ||
        st->activeProcessState == kTriglavPlugInFilterRunProcessStateStart) return;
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
    // 预览保持开启：0.3 时对话框能正常打开、有 run 记录，说明崩的不是预览；
    // 0.4 打开面板即崩，是新增的 PushButton 项缺 min/max 让宿主布局崩掉（0.4.1 已移除该项）。
    if (fir->setCanPreviewProc) fir->setCanPreviewProc(server->hostObject, kTriglavPlugInBoolTrue);

    TriglavPlugInInt kinds[2] = {
        kTriglavPlugInFilterTargetKindRasterLayerRGBAlpha,
        kTriglavPlugInFilterTargetKindRasterLayerGrayAlpha
    };
    fir->setTargetKindsProc(server->hostObject, kinds, 2);

    TriglavPlugInPropertyObject prop = nullptr;
    bool ok = false;
    PluginState* st = g_state;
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
