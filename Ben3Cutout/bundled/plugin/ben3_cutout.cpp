// BEN3 抠图滤镜插件（CSP 5.x / 官方 FilterPlugIn SDK）
//
// 输出：黑白图 —— 主体黑色，背景白色。alpha 不变。
// 之后在 CSP 里执行“亮度转不透明度”，白色变透明。
//
// 设计原则：任何失败都只返回 Failed 并写日志/弹错误框，绝不抛出到宿主。

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <exception>
#include <mutex>
#include <new>
#include <string>
#include <thread>
#include <vector>

#include "TriglavPlugInSDK/TriglavPlugInSDK.h"
#include "ben3_core.h"
#include "server_process.h"

static const char* kModuleID = "C3F1A9E2-7B4D-4F8A-9E2C-5A1D3B6C8F07";

static HINSTANCE g_hinst = nullptr;
static std::wstring g_dllDir;

struct PluginState {
    Ben3Config cfg;
    std::wstring dllDir;
    std::wstring lastError;
    int hostVersion = 0;

    // 插件侧空闲卸载：只在有 BEN3 推理时刷新 lastUse，后台线程按 idleUnloadMs 调 /unload。
    // modelMutex 同时保护模型加载/推理/卸载，避免“正在推理时被卸载”。
    std::mutex modelMutex;
    std::chrono::steady_clock::time_point lastUse = std::chrono::steady_clock::now();
    std::chrono::steady_clock::time_point lastUnloadAttempt{};
    bool modelLoaded = false;

    std::mutex idleMutex;
    std::condition_variable idleCv;
    std::thread idleThread;
    bool idleStop = false;

    BundledServer server;

    ~PluginState() {
        StopIdleUnload();
        StopBundledServer(server);
    }

    void StartIdleUnload() {
        if (cfg.idleUnloadMs <= 0 || idleThread.joinable()) return;
        {
            std::lock_guard lock(idleMutex);
            idleStop = false;
        }
        lastUse = std::chrono::steady_clock::now();
        idleThread = std::thread([this] { IdleUnloadLoop(); });
    }

    void StopIdleUnload() {
        {
            std::lock_guard lock(idleMutex);
            idleStop = true;
        }
        idleCv.notify_all();
        if (idleThread.joinable()) idleThread.join();
    }

    void IdleUnloadLoop() {
        const auto timeout = std::chrono::milliseconds(cfg.idleUnloadMs);
        // 默认 10 分钟时每 30 秒检查一次；测试时把 idleUnloadMs 调小，检查间隔也会跟着缩短。
        const auto checkEvery = std::chrono::milliseconds(
            (std::min)(30000LL, (std::max)(1000LL, cfg.idleUnloadMs / 4)));
        while (true) {
            {
                std::unique_lock lock(idleMutex);
                idleCv.wait_for(lock, checkEvery, [this] { return idleStop; });
                if (idleStop) return;
            }

            std::unique_lock modelLock(modelMutex);
            if (!modelLoaded) continue;

            const auto now = std::chrono::steady_clock::now();
            if (now - lastUse < timeout) continue;

            // 卸载失败（例如服务端暂时不可用）后 5 分钟内不再重试，避免刷日志。
            if (lastUnloadAttempt != std::chrono::steady_clock::time_point{} &&
                now - lastUnloadAttempt < std::chrono::minutes(5)) {
                continue;
            }
            lastUnloadAttempt = now;

            std::wstring err;
            if (UnloadBen3(cfg, err)) {
                modelLoaded = false;
            } else {
                LogLine("idle unload deferred: %s", WideToUtf8(err).c_str());
            }
        }
    }
    // 打包版自己管理服务进程：首次抠图时启动，CSP 退出时直接停掉。
    bool EnsureServer(Ben3Status& st, std::wstring& err) {
        if (IsBundledServerRunning(server)) return true;

        StopBundledServer(server);
        ResetBen3LoadedFlag();
        modelLoaded = false;

        if (!StartBundledServer(dllDir, server, cfg, err)) {
            st = Ben3Status::PortUnavailable;
            return false;
        }
        lastUse = std::chrono::steady_clock::now();
        return true;
    }

    void Shutdown() {
        StopIdleUnload();
        std::lock_guard<std::mutex> modelLock(modelMutex);
        StopBundledServer(server);
        modelLoaded = false;
        ResetBen3LoadedFlag();
    }
};

static PluginState* g_state = nullptr;

// -----------------------------------------------------------------------------
// 小工具
// -----------------------------------------------------------------------------

static std::wstring GetDllDir() {
    wchar_t path[MAX_PATH] = {};
    if (!g_hinst) return std::wstring();
    if (!GetModuleFileNameW(g_hinst, path, MAX_PATH)) return std::wstring();
    std::wstring p = path;
    size_t pos = p.find_last_of(L"\\/");
    if (pos == std::wstring::npos) return std::wstring();
    return p.substr(0, pos);
}

static void LogFailure(PluginState* st, const std::wstring& msg) {
    if (st) st->lastError = msg;
    LogLine("ERROR: %s", WideToUtf8(msg).c_str());
}

static void ReportFailure(PluginState* st, const std::wstring& msg) {
    // 官方 FilterPlugIn SDK 没有给插件“弹宿主对话框”的接口。
    // PlugIn\PAINT 里的官方滤镜也只返回 Failed，不弹 MessageBox。
    // 这里只写日志，让 CSP 自己处理失败，避免系统窗口盖在 CSP 上面。
    LogFailure(st, msg);
}

struct RectI {
    int l = 0, t = 0, r = 0, b = 0;
};

static bool Empty(const RectI& r) { return r.r <= r.l || r.b <= r.t; }

static RectI FromSdk(const TriglavPlugInRect& r) {
    RectI o;
    o.l = (int)r.left;
    o.t = (int)r.top;
    o.r = (int)r.right;
    o.b = (int)r.bottom;
    return o;
}

static TriglavPlugInRect ToSdk(const RectI& r) {
    TriglavPlugInRect o;
    o.left = r.l;
    o.top = r.t;
    o.right = r.r;
    o.bottom = r.b;
    return o;
}

static RectI Intersect(const RectI& a, const RectI& b) {
    RectI o;
    o.l = (std::max)(a.l, b.l);
    o.t = (std::max)(a.t, b.t);
    o.r = (std::min)(a.r, b.r);
    o.b = (std::min)(a.b, b.b);
    return o;
}

static int ClampInt(int v, int lo, int hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

// -----------------------------------------------------------------------------
// 读取图层
// -----------------------------------------------------------------------------

struct LayerInfo {
    RectI rect;
    int width = 0;
    int height = 0;
    bool gray = false;
    TriglavPlugInOffscreenObject source = nullptr;
    TriglavPlugInOffscreenObject dest = nullptr;
    TriglavPlugInOffscreenService* offscreenService = nullptr;
};

static bool CollectBlocks(TriglavPlugInOffscreenObject obj,
                          TriglavPlugInOffscreenService* os,
                          const RectI& bounds,
                          std::vector<RectI>& out) {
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
        RectI r = FromSdk(br);
        r = Intersect(r, bounds);
        if (!Empty(r)) out.push_back(r);
    }
    return !out.empty();
}

// 把源图层缩小累加到 sw*sh 的 RGB 图里（box 平均）。透明处铺白。
static bool BuildDownscaledSource(const LayerInfo& layer, int maxSide,
                                  std::vector<uint8_t>& rgbOut, int& outW, int& outH,
                                  std::wstring& err) {
    if (!layer.source || !layer.offscreenService) {
        err = L"源图层对象为空";
        return false;
    }

    double scale = 1.0;
    int longest = (std::max)(layer.width, layer.height);
    if (longest > maxSide) scale = (double)maxSide / (double)longest;
    outW = (std::max)(1, (int)std::lround(layer.width * scale));
    outH = (std::max)(1, (int)std::lround(layer.height * scale));

    std::vector<float> acc((size_t)outW * outH * 3, 0.0f);
    std::vector<uint32_t> cnt((size_t)outW * outH, 0);

    std::vector<RectI> blocks;
    if (!CollectBlocks(layer.source, layer.offscreenService, layer.rect, blocks)) {
        err = L"读取图层分块失败（图层可能为空或尺寸异常）";
        return false;
    }

    TriglavPlugInOffscreenService* os = layer.offscreenService;

    TriglavPlugInInt cr = 0, cg = 0, cb = 0;
    if (layer.gray) {
        cr = cg = cb = 0;
    } else {
        if (!os->getRGBChannelIndexProc ||
            os->getRGBChannelIndexProc(&cr, &cg, &cb, layer.source) != kTriglavPlugInAPIResultSuccess) {
            err = L"读取 RGB 通道索引失败";
            return false;
        }
    }

    const int W = layer.width;
    const int H = layer.height;

    for (const RectI& blk : blocks) {
        TriglavPlugInPoint pos = { blk.l, blk.t };
        void* imageAddr = nullptr;
        void* alphaAddr = nullptr;
        TriglavPlugInInt rowBytes = 0, pixelBytes = 0;
        TriglavPlugInInt alphaRowBytes = 0, alphaPixelBytes = 1;
        TriglavPlugInRect imgRect = {};
        TriglavPlugInRect alphaRect = {};
        bool alphaValid = false;

        if (!os->getBlockImageProc ||
            os->getBlockImageProc(&imageAddr, &rowBytes, &pixelBytes, &imgRect,
                                  layer.source, &pos) != kTriglavPlugInAPIResultSuccess) {
            continue;
        }
        if (!imageAddr || rowBytes <= 0 || pixelBytes <= 0) continue;

        if (os->getBlockAlphaProc) {
            void* a = nullptr;
            TriglavPlugInInt aRow = 0, aPixel = 0;
            if (os->getBlockAlphaProc(&a, &aRow, &aPixel, &alphaRect, layer.source, &pos) ==
                kTriglavPlugInAPIResultSuccess && a && aRow > 0 && aPixel > 0) {
                alphaAddr = a;
                alphaRowBytes = aRow;
                alphaPixelBytes = aPixel;
                alphaValid = true;
            }
        }

        RectI ir = Intersect(FromSdk(imgRect), blk);
        if (Empty(ir)) continue;

        int maxIdx = (int)cr;
        if (!layer.gray) {
            if ((int)cg > maxIdx) maxIdx = (int)cg;
            if ((int)cb > maxIdx) maxIdx = (int)cb;
        }
        if (maxIdx >= (int)pixelBytes) {
            LogLine("bad channel index: max=%d, pixelBytes=%d", maxIdx, (int)pixelBytes);
            continue;
        }
        if ((long long)(ir.r - blk.l - 1) * pixelBytes + maxIdx >= (long long)rowBytes) {
            LogLine("bad rowBytes: need=%lld, rowBytes=%d",
                    (long long)(ir.r - blk.l - 1) * pixelBytes + maxIdx, (int)rowBytes);
            continue;
        }

        RectI ar = alphaValid ? Intersect(FromSdk(alphaRect), blk) : RectI{};

        int bl = (std::max)(ir.l, layer.rect.l), bt = (std::max)(ir.t, layer.rect.t);
        int br = (std::min)(ir.r, layer.rect.r), bb = (std::min)(ir.b, layer.rect.b);
        if (br <= bl || bb <= bt) continue;

        for (int y = bt; y < bb; y++) {
            const uint8_t* row = (const uint8_t*)imageAddr + (size_t)(y - blk.t) * (size_t)rowBytes;
            const uint8_t* arow = alphaAddr
                ? ((const uint8_t*)alphaAddr + (size_t)(y - blk.t) * (size_t)alphaRowBytes)
                : nullptr;

            for (int x = bl; x < br; x++) {
                const uint8_t* px = row + (size_t)(x - blk.l) * (size_t)pixelBytes;
                uint8_t r8 = 0, g8 = 0, b8 = 0;
                if (layer.gray) {
                    r8 = g8 = b8 = px[cr];
                } else {
                    r8 = px[cr];
                    g8 = px[cg];
                    b8 = px[cb];
                }

                uint8_t a8 = 255;
                if (arow && alphaValid && !Empty(ar) &&
                    x >= ar.l && x < ar.r && y >= ar.t && y < ar.b) {
                    a8 = arow[(size_t)(x - blk.l) * (size_t)alphaPixelBytes];
                }

                float af = (float)a8 / 255.0f;
                float R = (float)r8 * af + 255.0f * (1.0f - af);
                float G = (float)g8 * af + 255.0f * (1.0f - af);
                float B = (float)b8 * af + 255.0f * (1.0f - af);

                int sx = (int)(((long long)(x - layer.rect.l) * outW) / W);
                int sy = (int)(((long long)(y - layer.rect.t) * outH) / H);
                if (sx < 0) sx = 0;
                if (sx >= outW) sx = outW - 1;
                if (sy < 0) sy = 0;
                if (sy >= outH) sy = outH - 1;

                size_t idx = (size_t)sy * outW + sx;
                acc[idx * 3 + 0] += R;
                acc[idx * 3 + 1] += G;
                acc[idx * 3 + 2] += B;
                cnt[idx]++;
            }
        }
    }

    rgbOut.resize((size_t)outW * outH * 3);
    for (size_t i = 0; i < cnt.size(); i++) {
        if (cnt[i] == 0) {
            rgbOut[i * 3 + 0] = 255;
            rgbOut[i * 3 + 1] = 255;
            rgbOut[i * 3 + 2] = 255;
        } else {
            float c = (float)cnt[i];
            rgbOut[i * 3 + 0] = (uint8_t)ClampInt((int)std::lround(acc[i * 3 + 0] / c), 0, 255);
            rgbOut[i * 3 + 1] = (uint8_t)ClampInt((int)std::lround(acc[i * 3 + 1] / c), 0, 255);
            rgbOut[i * 3 + 2] = (uint8_t)ClampInt((int)std::lround(acc[i * 3 + 2] / c), 0, 255);
        }
    }
    return true;
}

// -----------------------------------------------------------------------------
// 羽化（在 1024 mask 上做两次 box blur）
// -----------------------------------------------------------------------------

static void BoxBlurH(const std::vector<float>& in, std::vector<float>& out, int w, int h, int r) {
    float inv = 1.0f / (float)(2 * r + 1);
    for (int y = 0; y < h; y++) {
        const float* row = in.data() + (size_t)y * w;
        float sum = 0.0f;
        for (int i = -r; i <= r; i++) sum += row[ClampInt(i, 0, w - 1)];
        for (int x = 0; x < w; x++) {
            out[(size_t)y * w + x] = sum * inv;
            int add = ClampInt(x + r + 1, 0, w - 1);
            int del = ClampInt(x - r, 0, w - 1);
            sum += row[add] - row[del];
        }
    }
}

static void BoxBlurV(const std::vector<float>& in, std::vector<float>& out, int w, int h, int r) {
    float inv = 1.0f / (float)(2 * r + 1);
    for (int x = 0; x < w; x++) {
        float sum = 0.0f;
        for (int i = -r; i <= r; i++) sum += in[(size_t)ClampInt(i, 0, h - 1) * w + x];
        for (int y = 0; y < h; y++) {
            out[(size_t)y * w + x] = sum * inv;
            int add = ClampInt(y + r + 1, 0, h - 1);
            int del = ClampInt(y - r, 0, h - 1);
            sum += in[(size_t)add * w + x] - in[(size_t)del * w + x];
        }
    }
}

static void FeatherMask(std::vector<float>& mask, int w, int h, int radius) {
    if (radius <= 0) return;
    if (radius > 64) radius = 64;
    std::vector<float> tmp(mask.size());
    BoxBlurH(mask, tmp, w, h, radius);
    BoxBlurV(tmp, mask, w, h, radius);
}

// -----------------------------------------------------------------------------
// 写回：黑白图（主体黑、背景白），alpha 不动
// -----------------------------------------------------------------------------

static bool WriteBwResult(const LayerInfo& layer, const std::vector<float>& mask,
                          int maskW, int maskH, const RectI& writeRect,
                          const std::vector<RectI>& blocks,
                          TriglavPlugInFilterRunRecord* runRecord,
                          TriglavPlugInHostObject host,
                          std::wstring& err) {
    if (blocks.empty()) return true;

    TriglavPlugInOffscreenService* os = layer.offscreenService;
    TriglavPlugInInt cr = 0, cg = 0, cb = 0;
    if (layer.gray) {
        cr = cg = cb = 0;
    } else {
        if (!os->getRGBChannelIndexProc ||
            os->getRGBChannelIndexProc(&cr, &cg, &cb, layer.dest) != kTriglavPlugInAPIResultSuccess) {
            err = L"读取目标图层 RGB 通道索引失败";
            return false;
        }
    }

    TriglavPlugInBool hasSel = kTriglavPlugInBoolFalse;
    if (runRecord->hasSelectAreaOffscreenProc) {
        runRecord->hasSelectAreaOffscreenProc(&hasSel, host);
    }
    TriglavPlugInOffscreenObject selObj = nullptr;
    if (hasSel && runRecord->getSelectAreaOffscreenProc) {
        runRecord->getSelectAreaOffscreenProc(&selObj, host);
    }
    if (hasSel != kTriglavPlugInBoolFalse && !selObj) {
        err = L"选区对象在写入阶段丢失，已放弃写入";
        return false;
    }
    const bool selectionActive = (hasSel != kTriglavPlugInBoolFalse) && selObj != nullptr;

    if (runRecord->setProgressTotalProc) {
        runRecord->setProgressTotalProc(host, (TriglavPlugInInt)blocks.size());
    }

    const int W = layer.width;
    const int H = layer.height;
    const int totalBlocks = (int)blocks.size();
    int done = 0;

    for (int bi = 0; bi < totalBlocks; bi++) {
        if ((bi & 15) == 0 && runRecord->processProc) {
            TriglavPlugInInt pr = kTriglavPlugInFilterRunProcessResultContinue;
            runRecord->processProc(&pr, host, kTriglavPlugInFilterRunProcessStateContinue);
            if (pr == kTriglavPlugInFilterRunProcessResultExit ||
                pr == kTriglavPlugInFilterRunProcessResultRestart) {
                LogLine("process cancelled at block %d/%d", bi, totalBlocks);
                break;
            }
        }

        const RectI& blk = blocks[bi];
        TriglavPlugInPoint pos = { blk.l, blk.t };
        void* imageAddr = nullptr;
        TriglavPlugInInt rowBytes = 0, pixelBytes = 0;
        TriglavPlugInRect imgRect = {};

        if (!os->getBlockImageProc ||
            os->getBlockImageProc(&imageAddr, &rowBytes, &pixelBytes, &imgRect,
                                  layer.dest, &pos) != kTriglavPlugInAPIResultSuccess) {
            continue;
        }
        if (!imageAddr || rowBytes <= 0 || pixelBytes <= 0) continue;

        RectI ir = Intersect(FromSdk(imgRect), blk);
        if (Empty(ir)) continue;

        int maxIdx = (int)cr;
        if (!layer.gray) {
            if ((int)cg > maxIdx) maxIdx = (int)cg;
            if ((int)cb > maxIdx) maxIdx = (int)cb;
        }
        if (maxIdx >= (int)pixelBytes) {
            LogLine("write: bad channel index max=%d pixelBytes=%d", maxIdx, (int)pixelBytes);
            continue;
        }
        if ((long long)(ir.r - blk.l - 1) * pixelBytes + maxIdx >= (long long)rowBytes) {
            LogLine("write: bad rowBytes need=%lld rowBytes=%d",
                    (long long)(ir.r - blk.l - 1) * pixelBytes + maxIdx, (int)rowBytes);
            continue;
        }

        void* selAddr = nullptr;
        TriglavPlugInInt selRow = 0, selPixel = 0;
        TriglavPlugInRect selRect = {};
        RectI si = {};
        if (selObj && os->getBlockSelectAreaProc) {
            os->getBlockSelectAreaProc(&selAddr, &selRow, &selPixel, &selRect, selObj, &pos);
        }
        if (selectionActive) {
            if (!selAddr || selRow <= 0 || selPixel <= 0) {
                continue; // 该分块不在选区内
            }
            si = Intersect(FromSdk(selRect), blk);
            if (Empty(si)) continue;
            if ((long long)(si.r - blk.l - 1) * selPixel >= (long long)selRow) {
                LogLine("write: bad sel rowBytes");
                continue;
            }
        }

        int l = (std::max)(ir.l, writeRect.l);
        int t = (std::max)(ir.t, writeRect.t);
        int r = (std::min)(ir.r, writeRect.r);
        int bb = (std::min)(ir.b, writeRect.b);
        if (selectionActive) {
            l = (std::max)(l, si.l);
            t = (std::max)(t, si.t);
            r = (std::min)(r, si.r);
            bb = (std::min)(bb, si.b);
        }
        if (r <= l || bb <= t) continue;

        for (int y = t; y < bb; y++) {
            uint8_t* row = (uint8_t*)imageAddr + (size_t)(y - blk.t) * (size_t)rowBytes;
            const uint8_t* srow = nullptr;
            if (selAddr) srow = (const uint8_t*)selAddr + (size_t)(y - blk.t) * (size_t)selRow;

            for (int x = l; x < r; x++) {
                uint8_t sel = 255;
                if (srow) {
                    sel = srow[(size_t)(x - blk.l) * (size_t)selPixel];
                } else if (selectionActive) {
                    continue;
                }
                if (sel == 0) continue;

                float u = ((float)(x - layer.rect.l) + 0.5f) * (float)maskW / (float)W;
                float v = ((float)(y - layer.rect.t) + 0.5f) * (float)maskH / (float)H;
                if (u < 0.0f) u = 0.0f;
                if (u > (float)(maskW - 1)) u = (float)(maskW - 1);
                if (v < 0.0f) v = 0.0f;
                if (v > (float)(maskH - 1)) v = (float)(maskH - 1);

                int x0 = (int)u, y0 = (int)v;
                int x1 = (std::min)(x0 + 1, maskW - 1);
                int y1 = (std::min)(y0 + 1, maskH - 1);
                float fx = u - (float)x0, fy = v - (float)y0;

                float m00 = mask[(size_t)y0 * maskW + x0];
                float m10 = mask[(size_t)y0 * maskW + x1];
                float m01 = mask[(size_t)y1 * maskW + x0];
                float m11 = mask[(size_t)y1 * maskW + x1];
                float m = (m00 * (1 - fx) + m10 * fx) * (1 - fy) +
                          (m01 * (1 - fx) + m11 * fx) * fy;

                if (!std::isfinite(m)) m = 0.0f;
                if (m < 0.0f) m = 0.0f;
                if (m > 1.0f) m = 1.0f;

                // BEN3 alpha: 1=主体。输出黑白图：主体黑、背景白
                uint8_t gray = (uint8_t)ClampInt((int)std::lround((1.0f - m) * 255.0f), 0, 255);

                uint8_t* px = row + (size_t)(x - blk.l) * (size_t)pixelBytes;
                if (layer.gray) {
                    uint8_t oldv = px[cr];
                    px[cr] = (uint8_t)(((int)oldv * (255 - sel) + (int)gray * sel + 127) / 255);
                } else {
                    uint8_t oldr = px[cr], oldg = px[cg], oldb = px[cb];
                    px[cr] = (uint8_t)(((int)oldr * (255 - sel) + (int)gray * sel + 127) / 255);
                    px[cg] = (uint8_t)(((int)oldg * (255 - sel) + (int)gray * sel + 127) / 255);
                    px[cb] = (uint8_t)(((int)oldb * (255 - sel) + (int)gray * sel + 127) / 255);
                }
            }
        }

        if (runRecord->updateDestinationOffscreenRectProc) {
            TriglavPlugInRect ur = ToSdk(blk);
            runRecord->updateDestinationOffscreenRectProc(host, &ur);
        }

        done++;
        if (runRecord->setProgressDoneProc) {
            runRecord->setProgressDoneProc(host, (TriglavPlugInInt)done);
        }
    }
    return true;
}

// -----------------------------------------------------------------------------
// 滤镜执行
// -----------------------------------------------------------------------------

static void RunFilter(PluginState* st, TriglavPlugInServer* server, TriglavPlugInInt* result) {
    *result = kTriglavPlugInCallResultFailed;

    TriglavPlugInHostObject host = server->hostObject;
    TriglavPlugInRecordSuite* rs = &server->recordSuite;
    TriglavPlugInServiceSuite* ss = &server->serviceSuite;
    TriglavPlugInFilterRunRecord* frr = rs->filterRunRecord;
    TriglavPlugInOffscreenService* os = ss->offscreenService;

    if (!frr || !os || !frr->getSourceOffscreenProc || !frr->getDestinationOffscreenProc) {
        ReportFailure(st, L"宿主滤镜接口不完整");
        return;
    }

    // 属性：羽化
    int feather = st ? st->cfg.feather : 0;
    if (frr->getPropertyProc && ss->propertyService && ss->propertyService->getIntegerValueProc) {
        TriglavPlugInPropertyObject prop = nullptr;
        if (frr->getPropertyProc(&prop, host) == kTriglavPlugInAPIResultSuccess && prop) {
            TriglavPlugInInt v = feather;
            if (ss->propertyService->getIntegerValueProc(&v, prop, 1) == kTriglavPlugInAPIResultSuccess) {
                feather = (int)v;
            }
        }
    }
    feather = ClampInt(feather, 0, 100);

    // 基础状态
    TriglavPlugInBool maskSelected = kTriglavPlugInBoolFalse;
    if (frr->isLayerMaskSelectedProc) frr->isLayerMaskSelectedProc(&maskSelected, host);
    if (maskSelected) {
        ReportFailure(st, L"当前选中的是图层蒙版。请选中图像图层本身再执行。");
        return;
    }

    TriglavPlugInInt processState = kTriglavPlugInFilterRunProcessResultContinue;
    if (frr->processProc) {
        frr->processProc(&processState, host, kTriglavPlugInFilterRunProcessStateStart);
        if (processState == kTriglavPlugInFilterRunProcessResultExit) {
            *result = kTriglavPlugInCallResultSuccess;
            return;
        }
    }

    LayerInfo layer;
    layer.offscreenService = os;

    if (frr->getSourceOffscreenProc(&layer.source, host) != kTriglavPlugInAPIResultSuccess || !layer.source) {
        ReportFailure(st, L"读取源图层失败");
        return;
    }
    if (frr->getDestinationOffscreenProc(&layer.dest, host) != kTriglavPlugInAPIResultSuccess || !layer.dest) {
        ReportFailure(st, L"读取目标图层失败");
        return;
    }

    TriglavPlugInInt w = 0, h = 0;
    if (!os->getWidthProc || !os->getHeightProc ||
        os->getWidthProc(&w, layer.source) != kTriglavPlugInAPIResultSuccess ||
        os->getHeightProc(&h, layer.source) != kTriglavPlugInAPIResultSuccess ||
        w <= 0 || h <= 0) {
        ReportFailure(st, L"图层尺寸读取失败");
        return;
    }

    layer.width = (int)w;
    layer.height = (int)h;

    if ((long long)layer.width * layer.height > (st ? st->cfg.maxPixels : 150000000LL)) {
        ReportFailure(st, L"图层像素数超过上限，已拒绝处理（可调大 maxPixels）");
        return;
    }

    TriglavPlugInRect lr = {};
    if (os->getRectProc && os->getRectProc(&lr, layer.source) == kTriglavPlugInAPIResultSuccess) {
        layer.rect = FromSdk(lr);
    } else {
        layer.rect = { 0, 0, layer.width, layer.height };
    }
    if (Empty(layer.rect) || (layer.rect.r - layer.rect.l) != layer.width ||
        (layer.rect.b - layer.rect.t) != layer.height) {
        layer.rect = { 0, 0, layer.width, layer.height };
    }

    TriglavPlugInInt order = 0;
    if (!os->getChannelOrderProc ||
        os->getChannelOrderProc(&order, layer.source) != kTriglavPlugInAPIResultSuccess) {
        ReportFailure(st, L"读取图层通道类型失败");
        return;
    }

    if (order == kTriglavPlugInOffscreenChannelOrderGrayAlpha) {
        layer.gray = true;
    } else if (order == kTriglavPlugInOffscreenChannelOrderRGBAlpha) {
        layer.gray = false;
    } else {
        ReportFailure(st, L"只支持彩色或灰度栅格图层（不支持 CMYK/二值图层）");
        return;
    }

    // 选区：有选区时必须严格只写选区内，读不到选区信息就放弃，避免写到外面破坏撤销
    bool hasSelection = false;
    RectI selRect = layer.rect;
    TriglavPlugInBool hasSel = kTriglavPlugInBoolFalse;
    if (frr->hasSelectAreaOffscreenProc) frr->hasSelectAreaOffscreenProc(&hasSel, host);
    if (hasSel) {
        TriglavPlugInOffscreenObject selObj = nullptr;
        if (!frr->getSelectAreaOffscreenProc ||
            frr->getSelectAreaOffscreenProc(&selObj, host) != kTriglavPlugInAPIResultSuccess || !selObj) {
            ReportFailure(st, L"检测到选区，但读取选区对象失败，已放弃写入");
            return;
        }
        TriglavPlugInRect sr = {};
        if (!frr->getSelectAreaRectProc ||
            frr->getSelectAreaRectProc(&sr, host) != kTriglavPlugInAPIResultSuccess) {
            ReportFailure(st, L"检测到选区，但读取选区范围失败，已放弃写入");
            return;
        }
        RectI rr = FromSdk(sr);
        if (Empty(rr)) {
            ReportFailure(st, L"选区为空，已放弃写入");
            return;
        }
        selRect = Intersect(rr, layer.rect);
        if (Empty(selRect)) {
            ReportFailure(st, L"选区与图层不相交，已放弃写入");
            return;
        }
        hasSelection = true;
    }

    // 1) 源图层 -> 缩小 RGB
    std::vector<uint8_t> rgb;
    int sw = 0, sh = 0;
    std::wstring err;
    if (!BuildDownscaledSource(layer, st ? st->cfg.maxSide : 1024, rgb, sw, sh, err)) {
        ReportFailure(st, err);
        return;
    }
    LogLine("source %dx%d -> infer %dx%d, gray=%d, feather=%d", layer.width, layer.height, sw, sh, layer.gray ? 1 : 0, feather);

    // 2) BMP + 推理
    std::vector<uint8_t> bmp = EncodeBmp24(rgb.data(), sw, sh);
    if (bmp.empty()) {
        ReportFailure(st, L"图片编码失败");
        return;
    }

    Ben3Status bst = Ben3Status::Internal;
    std::wstring berr;
    if (!st) {
        ReportFailure(nullptr, L"插件状态丢失");
        return;
    }

    Ben3Result br;
    long long totalMs = 0;
    {
        // 与空闲卸载线程共用一把锁：推理期间不会被 /unload 插进来。
        std::lock_guard<std::mutex> modelLock(st->modelMutex);
        st->lastUse = std::chrono::steady_clock::now();

        // 第一次抠图才拉起打包的 OnnxRuntimeEngine，端口由插件自己挑。
        if (!st->EnsureServer(bst, berr)) {
            ReportFailure(st, std::wstring(Ben3StatusText(bst)) + L"\n" + berr);
            return;
        }

        if (!EnsureBen3Loaded(st->cfg, st->dllDir, bst, berr)) {
            ReportFailure(st, std::wstring(Ben3StatusText(bst)) + L"\n" + berr);
            return;
        }
        st->modelLoaded = true;

        DWORD t0 = GetTickCount();
        bst = Ben3Infer(st->cfg, bmp, br, berr);

        if (bst == Ben3Status::NotLoaded) {
            LogLine("infer says model not loaded, retry load");
            ResetBen3LoadedFlag();
            if (!EnsureBen3Loaded(st->cfg, st->dllDir, bst, berr)) {
                ReportFailure(st, std::wstring(Ben3StatusText(bst)) + L"\n" + berr);
                return;
            }
            st->modelLoaded = true;
            bst = Ben3Infer(st->cfg, bmp, br, berr);
        }

        totalMs = (long long)(GetTickCount() - t0);
    }

    if (bst != Ben3Status::Ok) {
        ReportFailure(st, std::wstring(Ben3StatusText(bst)) + L"\n" + berr);
        return;
    }
    if ((int)br.alpha.size() != 1024 * 1024) {
        ReportFailure(st, L"BEN3 返回的 alpha 尺寸异常");
        return;
    }

    LogLine("infer ok: http=%lldms total=%lldms", br.httpMs, totalMs);

    // 3) 羽化
    int radius = 0;
    if (feather > 0) {
        int longest = (std::max)(layer.width, layer.height);
        radius = (int)std::lround((double)feather * 1024.0 / (double)longest);
        if (radius < 1) radius = 1;
        FeatherMask(br.alpha, 1024, 1024, radius);
    }

    // 4) 黑白图写回（alpha 不动）
    RectI writeRect = hasSelection ? Intersect(layer.rect, selRect) : layer.rect;
    if (Empty(writeRect)) {
        *result = kTriglavPlugInCallResultSuccess;
        return;
    }

    std::vector<RectI> blocks;
    if (!CollectBlocks(layer.dest, os, writeRect, blocks)) {
        ReportFailure(st, L"目标图层分块读取失败（图层可能为空）");
        return;
    }

    if (!WriteBwResult(layer, br.alpha, 1024, 1024, writeRect, blocks, frr, host, err)) {
        ReportFailure(st, err);
        return;
    }

    if (frr->processProc) {
        TriglavPlugInInt pe = kTriglavPlugInFilterRunProcessResultContinue;
        frr->processProc(&pe, host, kTriglavPlugInFilterRunProcessStateEnd);
    }

    *result = kTriglavPlugInCallResultSuccess;
    LogLine("done");
}

// -----------------------------------------------------------------------------
// 模块初始化 / 滤镜初始化
// -----------------------------------------------------------------------------

static void ModuleTerminate(PluginState** data) {
    PluginState* st = (data && *data) ? (PluginState*)*data : g_state;
    if (st) {
        // 先停空闲线程，再停掉自己拉起的服务进程；Job 关闭会一起收掉子进程。
        st->Shutdown();
        delete st;
    }
    if (data) *data = nullptr;
    if (g_state == st) g_state = nullptr;
}

static void ModuleInitialize(TriglavPlugInInt* result, TriglavPlugInPtr* data, TriglavPlugInServer* server) {
    *result = kTriglavPlugInCallResultFailed;
    if (!data) return;
    *data = nullptr;

    // CSP 可能重复调用 ModuleInitialize；复用同一个状态，先停掉旧线程。
    PluginState* st = g_state;
    if (st) {
        st->StopIdleUnload();
        std::lock_guard<std::mutex> lock(st->modelMutex);
    }

    if (!server) {
        LogLine("module init: server null");
        return;
    }

    TriglavPlugInModuleInitializeRecord* mir = server->recordSuite.moduleInitializeRecord;
    TriglavPlugInStringService* ss = server->serviceSuite.stringService;
    if (!mir || !ss ||
        !mir->getHostVersionProc || !mir->setModuleIDProc || !mir->setModuleKindProc ||
        !ss->createWithAsciiStringProc || !ss->releaseProc) {
        LogLine("module init: host records missing");
        return;
    }

    TriglavPlugInInt hostVersion = 0;
    if (mir->getHostVersionProc(&hostVersion, server->hostObject) != kTriglavPlugInAPIResultSuccess) {
        LogLine("module init: get host version failed");
        return;
    }
    LogLine("module init: host version=%ld", (long)hostVersion);
    // 官方 SDK 基础滤镜要求 >= 1；属性回调是 v2 接口，v1 上不挂属性。
    if (hostVersion < 1) {
        LogLine("module init: host version too old (%ld)", (long)hostVersion);
        return;
    }

    TriglavPlugInStringObject id = nullptr;
    if (ss->createWithAsciiStringProc(&id, kModuleID, (TriglavPlugInInt)strlen(kModuleID)) != kTriglavPlugInAPIResultSuccess || !id) {
        LogLine("module init: create module id failed");
        return;
    }
    mir->setModuleIDProc(server->hostObject, id);
    ss->releaseProc(id);

    if (mir->setModuleKindProc(server->hostObject, kTriglavPlugInModuleSwitchKindFilter) !=
        kTriglavPlugInAPIResultSuccess) {
        LogLine("module init: set module kind failed");
        return;
    }

    g_dllDir = GetDllDir();

    bool fresh = false;
    if (!st) {
        st = new (std::nothrow) PluginState();
        if (!st) {
            LogLine("module init: out of memory");
            return;
        }
        fresh = true;
    }
    st->dllDir = g_dllDir;
    st->lastError.clear();
    st->hostVersion = (int)hostVersion;
    st->lastUse = std::chrono::steady_clock::now();
    st->lastUnloadAttempt = std::chrono::steady_clock::time_point{};

    if (fresh) {
        // 打包版没有 JSON：服务、模型都在 DLL 同目录，端口由插件自己挑。
        st->cfg = Ben3Config{};
        st->cfg.host = L"127.0.0.1";
        st->cfg.port = 0;
        st->cfg.modelPath = JoinPath(JoinPath(g_dllDir, L"model"), L"ben3_fp32_opt.onnx");
        st->cfg.modelPathBase = L"plugin";
        st->cfg.modelBaseDir.clear();
        st->cfg.autoLoad = true;
        st->cfg.timeoutMs = 20000;
        st->cfg.loadTimeoutMs = 120000;
        st->cfg.maxSide = 1024;
        st->cfg.maxPixels = 150000000;
        st->cfg.feather = 0;
        st->cfg.idleUnloadMs = 600000;
        st->cfg.logPath.clear();
        st->modelLoaded = false;
    } else {
        // CSP 重复初始化：保留已启动的进程与端口。
        if (st->server.port > 0) st->cfg.port = st->server.port;
    }

    // 打包版日志和外部版分开，避免两个 DLL 抢同一个文件。
    std::wstring defaultLog;
    wchar_t local[MAX_PATH] = {};
    DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", local, MAX_PATH);
    if (n > 0 && n < MAX_PATH) {
        defaultLog = std::wstring(local) + L"\\Lilith-Ben3Cutout-Bundled.log";
    } else {
        defaultLog = g_dllDir.empty() ? L"Ben3Cutout-Bundled.log" : (g_dllDir + L"\\Ben3Cutout-Bundled.log");
    }
    SetLogPath(defaultLog);

    LogLine("bundled init: dllDir=%s, serverRunning=%d, port=%d",
            WideToUtf8(g_dllDir).c_str(),
            IsBundledServerRunning(st->server) ? 1 : 0,
            st->server.port);

    if (st->cfg.autoLoad && st->cfg.idleUnloadMs > 0) {
        try {
            st->StartIdleUnload();
            LogLine("idle unload: enabled, timeout=%lldms", st->cfg.idleUnloadMs);
        } catch (const std::exception& e) {
            LogLine("idle unload: thread start failed: %s", e.what());
        } catch (...) {
            LogLine("idle unload: thread start failed: unknown");
        }
    }

    *data = st;
    g_state = st;
    *result = kTriglavPlugInCallResultSuccess;
}

// 属性回调：CSP 会调用它来确认参数是否变化。
// 本滤镜没有实时预览，参数变化不需要重算，直接返回 NoModify。
// 这个回调必须设置，否则宿主在打开滤镜/刷新属性时可能调用空指针。
static void TRIGLAV_PLUGIN_CALLBACK FilterPropertyCallBack(TriglavPlugInInt* result,
                                                           TriglavPlugInPropertyObject /*propertyObject*/,
                                                           const TriglavPlugInInt /*itemKey*/,
                                                           const TriglavPlugInInt /*notify*/,
                                                           TriglavPlugInPtr /*data*/) {
    if (result) *result = kTriglavPlugInPropertyCallBackResultNoModify;
}

static void FilterInitialize(TriglavPlugInInt* result, TriglavPlugInServer* server) {
    *result = kTriglavPlugInCallResultFailed;
    if (!server) return;

    TriglavPlugInFilterInitializeRecord* fir = server->recordSuite.filterInitializeRecord;
    TriglavPlugInStringService* ss = server->serviceSuite.stringService;
    TriglavPlugInPropertyService* ps = server->serviceSuite.propertyService;
    TriglavPlugInPropertyService2* ps2 = server->serviceSuite.propertyService2;
    if (!fir || !ss || !ps ||
        !fir->setFilterCategoryNameProc || !fir->setFilterNameProc || !fir->setTargetKindsProc ||
        !ss->createWithStringIDProc || !ss->releaseProc || !ps->createProc || !ps->releaseProc) {
        LogLine("filter init: records missing");
        return;
    }

    TriglavPlugInStringObject category = nullptr;
    TriglavPlugInStringObject name = nullptr;
    TriglavPlugInStringObject caption = nullptr;

    bool ok = true;
    LogLine("filter init: step 1 create strings");
    if (ss->createWithStringIDProc(&category, 101, server->hostObject) != kTriglavPlugInAPIResultSuccess || !category) ok = false;
    if (ss->createWithStringIDProc(&name, 102, server->hostObject) != kTriglavPlugInAPIResultSuccess || !name) ok = false;
    if (ss->createWithStringIDProc(&caption, 103, server->hostObject) != kTriglavPlugInAPIResultSuccess || !caption) ok = false;
    LogLine("filter init: strings category=%p name=%p caption=%p", (void*)category, (void*)name, (void*)caption);

    if (ok) {
        LogLine("filter init: step 2 set category/name");
        if (fir->setFilterCategoryNameProc(server->hostObject, category, 'l') != kTriglavPlugInAPIResultSuccess) {
            LogLine("filter init: set category failed");
        }
        if (fir->setFilterNameProc(server->hostObject, name, 'b') != kTriglavPlugInAPIResultSuccess) {
            LogLine("filter init: set name failed");
        }

        LogLine("filter init: step 3 set preview/targets");
        if (fir->setCanPreviewProc) {
            fir->setCanPreviewProc(server->hostObject, kTriglavPlugInBoolFalse);
        }

        TriglavPlugInInt kinds[2] = {
            kTriglavPlugInFilterTargetKindRasterLayerGrayAlpha,
            kTriglavPlugInFilterTargetKindRasterLayerRGBAlpha
        };
        if (fir->setTargetKindsProc(server->hostObject, kinds, 2) != kTriglavPlugInAPIResultSuccess) {
            LogLine("filter init: set target kinds failed");
        }

        // 羽化参数
        LogLine("filter init: step 4 create property");
        TriglavPlugInPropertyObject prop = nullptr;
        if (ps->createProc(&prop) == kTriglavPlugInAPIResultSuccess && prop) {
            int feather = g_state ? g_state->cfg.feather : 0;
            bool itemOk = false;
            if (ps->addItemProc) {
                if (ps->addItemProc(prop, 1,
                                    kTriglavPlugInPropertyValueTypeInteger,
                                    kTriglavPlugInPropertyValueKindDefault,
                                    kTriglavPlugInPropertyInputKindDefault,
                                    caption, 'f') == kTriglavPlugInAPIResultSuccess) {
                    itemOk = true;
                } else {
                    LogLine("filter init: add item failed");
                }
            } else {
                LogLine("filter init: addItemProc missing");
            }

            if (itemOk) {
                // 官方内置滤镜会调用 PropertyService2::setItemStoreValueProc，
                // 让 CSP 记住这个参数值；不调用时参数不会被保存。
                if (ps2 && ps2->setItemStoreValueProc) {
                    ps2->setItemStoreValueProc(prop, 1, kTriglavPlugInBoolTrue);
                }
                if (ps->setIntegerValueProc) ps->setIntegerValueProc(prop, 1, feather);
                if (ps->setIntegerDefaultValueProc) ps->setIntegerDefaultValueProc(prop, 1, feather);
                if (ps->setIntegerMinValueProc) ps->setIntegerMinValueProc(prop, 1, 0);
                if (ps->setIntegerMaxValueProc) ps->setIntegerMaxValueProc(prop, 1, 100);
            }

            LogLine("filter init: step 5 set property + callback");
            // 官方内置滤镜（Dust 等）成对设置 property 和 propertyCallback。
            // 该回调是 v2 接口；宿主版本低于 2 或没有回调接口时，宁可不挂属性，
            // 也不能让 CSP 之后调用空回调。
            const bool canUseProperty = g_state && g_state->hostVersion >= 2;
            if (itemOk && canUseProperty && fir->setPropertyProc && fir->setPropertyCallBackProc) {
                fir->setPropertyProc(server->hostObject, prop);
                fir->setPropertyCallBackProc(server->hostObject, FilterPropertyCallBack, g_state);
            } else if (itemOk) {
                LogLine("filter init: property callback unavailable, skip property");
            }
            LogLine("filter init: step 6 release property");
            ps->releaseProc(prop);
        } else {
            LogLine("filter init: property create failed");
        }
    }

    LogLine("filter init: step 8 release strings");
    if (category) ss->releaseProc(category);
    if (name) ss->releaseProc(name);
    if (caption) ss->releaseProc(caption);

    if (!ok) {
        LogLine("filter init: string resource missing (101/102/103)");
        return;
    }

    // 该状态也用于 run 里拿配置
    *result = kTriglavPlugInCallResultSuccess;
    LogLine("filter registered");
}

// -----------------------------------------------------------------------------
// 导出入口
// -----------------------------------------------------------------------------

extern "C" __declspec(dllexport)
void TRIGLAV_PLUGIN_CALLBACK TriglavPluginCall(TriglavPlugInInt* result,
                                               TriglavPlugInPtr* data,
                                               const TriglavPlugInInt selector,
                                               TriglavPlugInServer* pluginServer,
                                               TriglavPlugInPtr /*reserved*/) {
    if (!result) return;

    try {
        *result = kTriglavPlugInCallResultSuccess;

        switch (selector) {
            case kTriglavPlugInSelectorModuleInitialize:
                ModuleInitialize(result, data, pluginServer);
                break;

            case kTriglavPlugInSelectorModuleTerminate:
                ModuleTerminate((PluginState**)data);
                *result = kTriglavPlugInCallResultSuccess;
                break;

            case kTriglavPlugInSelectorFilterInitialize:
                FilterInitialize(result, pluginServer);
                break;

            case kTriglavPlugInSelectorFilterRun:
                if (!pluginServer) {
                    *result = kTriglavPlugInCallResultFailed;
                    LogLine("run: server null");
                    break;
                }
                RunFilter(g_state, pluginServer, result);
                break;

            case kTriglavPlugInSelectorFilterTerminate:
                *result = kTriglavPlugInCallResultSuccess;
                break;

            default:
                *result = kTriglavPlugInCallResultSuccess;
                break;
        }
    } catch (const std::bad_alloc&) {
        *result = kTriglavPlugInCallResultFailed;
        try { LogLine("exception: bad_alloc"); } catch (...) {}
    } catch (const std::exception& e) {
        *result = kTriglavPlugInCallResultFailed;
        try { LogLine("exception: %s", e.what()); } catch (...) {}
    } catch (...) {
        *result = kTriglavPlugInCallResultFailed;
        try { LogLine("exception: unknown"); } catch (...) {}
    }
}

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        g_hinst = instance;
        DisableThreadLibraryCalls(instance);
    }
    return TRUE;
}
