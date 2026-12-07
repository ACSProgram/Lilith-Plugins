// LutGrade：CSP 滤镜插件，加载 .cube LUT 并应用到当前栅格图层。
// 面板由 CSP 按 property 自动生成；入口、日志与面板构建来自 shared/。
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <commdlg.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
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
#include "lut_cube.h"
#include "version.h"

namespace {

constexpr const char* kModuleID = "7E2A5B1C-9D34-47F8-B6A0-3C8E5D2F1A97";
constexpr const char* kComponent = "LutGrade";

struct PluginState {
    std::wstring dllDir;
    int hostVersion = 0;

    bool dialogOpen = false;
    bool browseRequested = false;

    std::wstring lutPath;
    std::string lutKey;   // path + mtime + size，用来判断缓存是否失效
    std::string failKey;  // 上次失败的同一份文件，避免预览反复解析
    std::wstring failMsg;
    std::wstring lastSavedPath;
    lutgrade::LutApplier applier;
    bool lutReady = false;
    lilith::PanelState panel;
};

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
// 文件读写
// -----------------------------------------------------------------------------

std::string ReadWholeFile(const std::wstring& path) {
    FILE* f = nullptr;
    if (_wfopen_s(&f, path.c_str(), L"rb") != 0 || !f) return std::string();
    std::string out;
    char tmp[4096];
    size_t n;
    while ((n = fread(tmp, 1, sizeof(tmp), f)) > 0) out.append(tmp, n);
    fclose(f);
    return out;
}

// 上次使用的 LUT 路径，存在固定的用户目录里（不要跟着 DLL 目录走，
// 否则换了部署位置/插件数据目录就「忘记」上次的选择）。
// DLL 同目录下的旧文件只在首读失败时兜底读一次，用于迁移老版本。
std::wstring LastPathFile() {
    std::wstring dir = lilith::LocalAppDataDir();
    if (!dir.empty()) return dir + L"\\Lilith-LutGrade.lastpath";
    return L"Lilith-LutGrade.lastpath";
}

std::wstring LoadLastPath(const std::wstring& dllDir) {
    std::string text = ReadWholeFile(LastPathFile());
    if (text.empty() && !dllDir.empty()) {
        // 兼容旧版本写在 DLL 同目录里的文件
        text = ReadWholeFile(dllDir + L"\\LutGrade.lastpath");
    }
    while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) text.pop_back();
    return lilith::Utf8ToWide(text);
}

void SaveLastPath(const std::wstring& path) {
    FILE* f = nullptr;
    if (_wfopen_s(&f, LastPathFile().c_str(), L"wb") != 0 || !f) return;
    const std::string u = lilith::WideToUtf8(path);
    fwrite(u.data(), 1, u.size(), f);
    fclose(f);
}

// -----------------------------------------------------------------------------
// Rect 工具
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
// 文件对话框
// -----------------------------------------------------------------------------

std::wstring BrowseLutFile(HWND owner, const std::wstring& initial) {
    wchar_t file[MAX_PATH * 2] = {};
    if (!initial.empty() && initial.size() < MAX_PATH * 2) {
        wcsncpy_s(file, MAX_PATH * 2, initial.c_str(), _TRUNCATE);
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

bool ChooseAndRememberLut(PluginState* st) {
    if (!st || st->dialogOpen) return false;
    st->dialogOpen = true;
    HWND owner = GetActiveWindow();
    std::wstring picked = BrowseLutFile(owner, st->lastSavedPath);
    st->dialogOpen = false;
    if (picked.empty()) return false;
    st->lutPath = picked;
    st->lutReady = false;
    st->lutKey.clear();
    SaveLastPath(picked);
    st->lastSavedPath = picked;
    return true;
}

// -----------------------------------------------------------------------------
// LUT 缓存
// -----------------------------------------------------------------------------

std::string FileKey(const std::wstring& path) {
    WIN32_FILE_ATTRIBUTE_DATA fad{};
    std::string key = lilith::WideToUtf8(path);
    if (GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fad)) {
        key += "|";
        key += std::to_string((unsigned long long)fad.ftLastWriteTime.dwHighDateTime << 32 |
                              fad.ftLastWriteTime.dwLowDateTime);
        key += "|";
        key += std::to_string((unsigned long long)fad.nFileSizeHigh << 32 | fad.nFileSizeLow);
    }
    return key;
}

bool EnsureLut(PluginState* st, const std::wstring& path, std::wstring* err) {
    const std::string key = FileKey(path);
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
    // 只用局部 CubeLut：applier 已经建好 256³ 表，再留着原始 float 数组纯属浪费内存。
    lutgrade::CubeLut cube;
    if (!cube.LoadFile(path, &uerr)) {
        *err = L"LUT 加载失败：" + lilith::Utf8ToWide(uerr) + L"\n" + path;
        st->failKey = key;
        st->failMsg = *err;
        return false;
    }
    lutgrade::LutApplier ap;
    if (!ap.Prepare(cube, &uerr)) {
        *err = L"LUT 预处理失败：" + lilith::Utf8ToWide(uerr);
        st->failKey = key;
        st->failMsg = *err;
        return false;
    }
    st->applier = std::move(ap);
    st->lutPath = path;
    st->lutKey = key;
    st->lutReady = true;
    lilith::LogLine("lut loaded: %s (%s)", lilith::WideToUtf8(path).c_str(), st->applier.summary().c_str());
    return true;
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
    float strength = 100.f;
    const TriglavPlugInInt propertyResult = frr->getPropertyProc
        ? frr->getPropertyProc(&prop, host) : kTriglavPlugInAPIResultFailed;
    if (propertyResult == kTriglavPlugInAPIResultSuccess && prop) {
        strength = (float)lilith::ReadDecimal(ps, prop, kPropStrength, 100.0);
    }
    st->panel.hasLiveParams = true;

    const std::wstring path = st->lutPath.empty() ? LoadLastPath(st->dllDir) : st->lutPath;
    if (path.empty()) {
        lilith::SoftSkip(result, L"还没有选择 LUT 文件。请在面板里点「选择文件…」指定一个 .cube。");
        return;
    }
    if (strength < 0.f) strength = 0.f;
    if (strength > 100.f) strength = 100.f;

    // 先确认 LUT 可用，避免读了大图层才发现
    std::wstring lutErr;
    if (!EnsureLut(st, path, &lutErr)) {
        // LUT 无效时不写画布、也不返回 Failed（否则对话框会直接关掉），只提示日志
        lilith::SoftSkip(result, lutErr.c_str());
        return;
    }

    // 图层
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
    if (!os->getChannelOrderProc ||
        os->getChannelOrderProc(&order, src) != kTriglavPlugInAPIResultSuccess) {
        lilith::Fail(result, L"读取通道类型失败");
        return;
    }
    bool gray = false;
    if (order == kTriglavPlugInOffscreenChannelOrderGrayAlpha) gray = true;
    else if (order == kTriglavPlugInOffscreenChannelOrderRGBAlpha) gray = false;
    else {
        lilith::Fail(result, L"只支持彩色（RGB）或灰度栅格图层");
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

    // 每次只暂存一个宿主块，内存占用不随画布总面积增长。
    const RectI writeRect = hasSelection ? Intersect(rect, selRect) : rect;
    if (Empty(writeRect)) {
        if (frr->processProc) {
            TriglavPlugInInt pe = kTriglavPlugInFilterRunProcessResultContinue;
            st->panel.activeProcessState = kTriglavPlugInFilterRunProcessStateEnd;
            frr->processProc(&pe, host, kTriglavPlugInFilterRunProcessStateEnd);
            st->panel.activeProcessState = 0;
            if (pe == kTriglavPlugInFilterRunProcessResultRestart && restartRequested)
                *restartRequested = true;
        }
        *result = kTriglavPlugInCallResultSuccess;
        return;
    }

    TriglavPlugInInt dcr = cr, dcg = cg, dcb = cb;
    if (!gray && (!os->getRGBChannelIndexProc ||
        os->getRGBChannelIndexProc(&dcr, &dcg, &dcb, dst) != kTriglavPlugInAPIResultSuccess)) {
        lilith::Fail(result, L"读取目标通道索引失败");
        return;
    }
    if (gray) { dcr = dcg = dcb = 0; }

    std::vector<RectI> blocks;
    if (!CollectBlocks(dst, os, writeRect, blocks)) {
        lilith::Fail(result, L"目标图层分块读取失败");
        return;
    }

    if (frr->setProgressTotalProc)
        frr->setProgressTotalProc(host, (TriglavPlugInInt)(std::max)(1, (int)blocks.size()));
    int done = 0;
    std::vector<uint8_t> chunk;

    for (const RectI& blk : blocks) {
        if (frr->processProc) {
            TriglavPlugInInt processResult = kTriglavPlugInFilterRunProcessResultContinue;
            st->panel.activeProcessState = kTriglavPlugInFilterRunProcessStateContinue;
            frr->processProc(&processResult, host, kTriglavPlugInFilterRunProcessStateContinue);
            st->panel.activeProcessState = 0;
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

        RectI srcBlockRect = FromSdk(srcSdkRect);
        RectI dstBlockRect = FromSdk(dstSdkRect);
        RectI ir = Intersect(Intersect(Intersect(blk, writeRect), srcBlockRect), dstBlockRect);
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
                chunkPixel[3] = 255;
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
                        dstPixel[dcr] = (uint8_t)(((int)outPixel[0] * s + (int)dstPixel[dcr] * (255 - s)) / 255);
                        if (!gray) {
                            dstPixel[dcg] = (uint8_t)(((int)outPixel[1] * s + (int)dstPixel[dcg] * (255 - s)) / 255);
                            dstPixel[dcb] = (uint8_t)(((int)outPixel[2] * s + (int)dstPixel[dcb] * (255 - s)) / 255);
                        }
                        continue;
                    }
                }

                dstPixel[dcr] = outPixel[0];
                if (!gray) {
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
        st->panel.activeProcessState = kTriglavPlugInFilterRunProcessStateContinue;
        frr->processProc(&processResult, host, kTriglavPlugInFilterRunProcessStateContinue);
        st->panel.activeProcessState = 0;
        if (processResult == kTriglavPlugInFilterRunProcessResultRestart) {
            if (restartRequested) *restartRequested = true;
            *result = kTriglavPlugInCallResultSuccess;
            return;
        }
        if (processResult == kTriglavPlugInFilterRunProcessResultExit) {
            *result = kTriglavPlugInCallResultSuccess;
            return;
        }

        TriglavPlugInInt pe = kTriglavPlugInFilterRunProcessResultContinue;
        st->panel.activeProcessState = kTriglavPlugInFilterRunProcessStateEnd;
        frr->processProc(&pe, host, kTriglavPlugInFilterRunProcessStateEnd);
        st->panel.activeProcessState = 0;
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
    lilith::LogLine("v%s done: %dx%d strength=%.0f lut=%s", lilith::VersionString(),
                    (int)w, (int)h, strength, st->applier.summary().c_str());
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
        // 只在本次处理内合并重入的滑杆通知；Restart 会开启新一轮，必须接受新的编辑。
        st->panel.BeginPass();
        bool restartRequested = false;
        RunFilterOnce(st, server, result, callStart, &restartRequested);
        callStart = false;

        if (st->browseRequested) {
            st->browseRequested = false;
            ChooseAndRememberLut(st);
            restartRequested = true;
        }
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

// 回调里不回写属性值，避免宿主在通知栈里重建控件。
void TRIGLAV_PLUGIN_CALLBACK PropertyCallBack(TriglavPlugInInt* result,
                                             TriglavPlugInPropertyObject,
                                             const TriglavPlugInInt itemKey,
                                             const TriglavPlugInInt notify,
                                             TriglavPlugInPtr data) {
    if (!result) return;
    *result = kTriglavPlugInPropertyCallBackResultNoModify;

    PluginState* st = (PluginState*)data;
    if (!st) return;

    if (itemKey == kPropStrength && notify == kTriglavPlugInPropertyCallBackNotifyValueChanged) {
        // 宿主可能在 processProc 里重入这个回调。不要在这里读属性值，FilterRun 会读。
        // Start 阶段宿主校验 property 也会发一次 ValueChanged，当成编辑就会每轮多一次 Restart。
        if (lilith::LiveEditAllowed(st->panel)) lilith::RequestModify(st->panel, result);
        return;
    }

    if (itemKey != kPropBrowse) return;
    if (notify != kTriglavPlugInPropertyCallBackNotifyButtonPushed) return;
    if (st->dialogOpen) return;

    if (st->panel.inRun) {
        st->browseRequested = true;
        // 点「选择文件」必须重跑，即使本轮已经被滑杆用掉了合并额度；
        // 否则 End 返回 Exit，文件对话框要等宿主关掉面板才会弹。
        lilith::ForceModify(st->panel, result);
        return;
    }

    if (ChooseAndRememberLut(st)) *result = kTriglavPlugInPropertyCallBackResultModify;
}

// -----------------------------------------------------------------------------
// 面板
// -----------------------------------------------------------------------------

const lilith::PropItem kPanelItems[] = {
    // 选择文件：Decimal + PushButton
    { kPropBrowse, kStrBrowse, lilith::PropKind::Button, 0, 0.0, 0.0, 1.0 },
    { kPropStrength, kStrStrength, lilith::PropKind::Decimal, 0, 100.0, 0.0, 100.0 },
};

void FilterInitialize(TriglavPlugInInt* result, TriglavPlugInServer* server, void* data) {
    *result = kTriglavPlugInCallResultFailed;
    PluginState* st = (PluginState*)data;
    if (!st) {
        lilith::LogLine("filter init: no module state");
        return;
    }

    st->panel.hasLiveParams = false;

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
    st->dllDir = lilith::ModuleDir();
    st->hostVersion = hostVersion;
    st->lastSavedPath = LoadLastPath(st->dllDir);
    return st;
}

void DestroyState(void* data) {
    delete (PluginState*)data;
}

// 共享入口用 void* 传状态，这里做一次转换。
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
