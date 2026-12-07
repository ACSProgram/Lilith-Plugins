// BEN3 抠图滤镜插件（CSP 5.x / 官方 FilterPlugIn SDK）
//
// 输出：黑白图 —— 主体黑色，背景白色。alpha 不变。
// 之后在 CSP 里执行“亮度转不透明度”，白色变透明。
//
// 设计原则：任何失败都只返回 Failed 并写日志，绝不抛出到宿主，也不弹系统窗口。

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
#include "lilith_host.h"
#include "lilith_io.h"
#ifdef BEN3_BUNDLED
#include "server_process.h"
#endif

// shared/host 只通过 lilith::LogLine 记日志。Ben3 保留自己的 JSON 配置与可配置
// 日志路径，所以把共享层这少量日志转发到 Ben3 的日志文件，不另开一个日志。
namespace lilith {
void LogLine(const char* fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    ::LogLine("%s", buf);
}
}  // namespace lilith

#ifdef BEN3_BUNDLED
static const char* kModuleID = "C3F1A9E2-7B4D-4F8A-9E2C-5A1D3B6C8F07";
#else
static const char* kModuleID = "8A5E5A4C-3B7D-4E2A-9C1F-6D2B0A7E5C31";
#endif

using lilith::Empty;
using lilith::FromSdk;
using lilith::Intersect;
using RectI = lilith::RectI;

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

#ifdef BEN3_BUNDLED
    BundledServer server;
#endif

    ~PluginState() {
        StopIdleUnload();
#ifdef BEN3_BUNDLED
        StopBundledServer(server);
#endif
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
    // CSP 正常退出时收尾：外部版最后尝试一次 /unload，打包版直接停掉自己拉起的服务。
    void Shutdown() {
        StopIdleUnload();
        std::lock_guard<std::mutex> modelLock(modelMutex);
#ifdef BEN3_BUNDLED
        StopBundledServer(server);
        modelLoaded = false;
        ResetBen3LoadedFlag();
#else
        if (!modelLoaded) return;
        std::wstring err;
        if (UnloadBen3(cfg, err, 2000)) {
            modelLoaded = false;
            LogLine("terminate unload: BEN3 unloaded");
        } else {
            LogLine("terminate unload skipped: %s", WideToUtf8(err).c_str());
        }
#endif
    }

#ifdef BEN3_BUNDLED
    // 打包版首次抠图时拉起服务；重复初始化保留了端口的话直接复用。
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
#endif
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

static void ReportFailure(PluginState* st, const std::wstring& msg) {
    // 官方 FilterPlugIn SDK 没有给插件“弹宿主对话框”的接口，
    // PlugIn\PAINT 里的官方滤镜也只返回 Failed，所以这里只记日志。
    if (st) st->lastError = msg;
    LogLine("ERROR: %s", WideToUtf8(msg).c_str());
}

static int ClampInt(int v, int lo, int hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

// -----------------------------------------------------------------------------
// 缩放采样（源块读取仍需 alpha，所以留在插件里）
// -----------------------------------------------------------------------------

// 把源图层缩小累加到 sw*sh 的 RGB 图里（box 平均）。透明处铺白。
static bool BuildDownscaledSource(const lilith::LayerPair& layer,
                                  TriglavPlugInOffscreenService* os, int maxSide,
                                  std::vector<uint8_t>& rgbOut, int& outW, int& outH,
                                  std::wstring& err) {
    if (!layer.src || !os) {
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
    if (!lilith::EnumerateBlocks(layer.src, os, layer.rect, &blocks, &err)) {
        return false;
    }
    if (blocks.empty()) {
        err = L"读取图层分块失败（图层可能为空或尺寸异常）";
        return false;
    }

    const TriglavPlugInInt cr = layer.srcCh.r;
    const TriglavPlugInInt cg = layer.srcCh.g;
    const TriglavPlugInInt cb = layer.srcCh.b;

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
                                  layer.src, &pos) != kTriglavPlugInAPIResultSuccess) {
            continue;
        }
        if (!imageAddr || rowBytes <= 0 || pixelBytes <= 0) continue;

        if (os->getBlockAlphaProc) {
            void* a = nullptr;
            TriglavPlugInInt aRow = 0, aPixel = 0;
            if (os->getBlockAlphaProc(&a, &aRow, &aPixel, &alphaRect, layer.src, &pos) ==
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
// 写回：shared/host 逐块回调，把 1024 mask 上采样成黑白图
// -----------------------------------------------------------------------------

struct BwWriteContext {
    const std::vector<float>* mask = nullptr;
    int maskW = 0;
    int maskH = 0;
    const lilith::LayerPair* layer = nullptr;
};

static bool ApplyBw(void* data, uint8_t* rgba, int width, int height, int stride,
                    int originX, int originY, std::wstring* err) {
    (void)err;
    const BwWriteContext& ctx = *(const BwWriteContext*)data;
    const float* mask = ctx.mask->data();
    const lilith::LayerPair& layer = *ctx.layer;
    const int maskW = ctx.maskW;
    const int maskH = ctx.maskH;
    const int W = layer.width;
    const int H = layer.height;

    for (int y = 0; y < height; y++) {
        uint8_t* row = rgba + (size_t)y * (size_t)stride;
        const float v = ((float)(originY + y - layer.rect.t) + 0.5f) * (float)maskH / (float)H;
        const float cv = (std::min)((std::max)(v, 0.0f), (float)(maskH - 1));
        const int y0 = (int)cv;
        const int y1 = (std::min)(y0 + 1, maskH - 1);
        const float fy = cv - (float)y0;

        for (int x = 0; x < width; x++) {
            const float u = ((float)(originX + x - layer.rect.l) + 0.5f) * (float)maskW / (float)W;
            const float cu = (std::min)((std::max)(u, 0.0f), (float)(maskW - 1));
            const int x0 = (int)cu;
            const int x1 = (std::min)(x0 + 1, maskW - 1);
            const float fx = cu - (float)x0;

            const float m00 = mask[(size_t)y0 * maskW + x0];
            const float m10 = mask[(size_t)y0 * maskW + x1];
            const float m01 = mask[(size_t)y1 * maskW + x0];
            const float m11 = mask[(size_t)y1 * maskW + x1];
            float m = (m00 * (1 - fx) + m10 * fx) * (1 - fy) +
                      (m01 * (1 - fx) + m11 * fx) * fy;

            if (!std::isfinite(m)) m = 0.0f;
            if (m < 0.0f) m = 0.0f;
            if (m > 1.0f) m = 1.0f;

            // BEN3 alpha: 1=主体。输出黑白图：主体黑、背景白
            const uint8_t gray =
                (uint8_t)ClampInt((int)std::lround((1.0f - m) * 255.0f), 0, 255);
            uint8_t* px = row + (size_t)x * 4u;
            px[0] = gray;
            px[1] = gray;
            px[2] = gray;
        }
    }
    return true;
}

// -----------------------------------------------------------------------------
// 滤镜执行
// -----------------------------------------------------------------------------

static void RunFilter(PluginState* st, TriglavPlugInServer* server, TriglavPlugInInt* result) {
    *result = kTriglavPlugInCallResultFailed;
    if (!st) {
        ReportFailure(nullptr, L"插件状态丢失");
        return;
    }

    TriglavPlugInHostObject host = server->hostObject;
    TriglavPlugInRecordSuite* rs = &server->recordSuite;
    TriglavPlugInServiceSuite* ss = &server->serviceSuite;
    TriglavPlugInFilterRunRecord* frr = rs->filterRunRecord;
    TriglavPlugInOffscreenService* os = ss->offscreenService;

    if (!frr || !os || !frr->getSourceOffscreenProc || !frr->getDestinationOffscreenProc) {
        ReportFailure(st, L"宿主滤镜接口不完整");
        return;
    }

    if (lilith::IsLayerMaskSelected(server)) {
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

    // 宿主在开始处理时会把面板当前值同步到 property 对象。必须在 Start 之后读，
    // 否则拿到的是上一次的值。
    int feather = st->cfg.feather;
    if (frr->getPropertyProc && ss->propertyService && ss->propertyService->getIntegerValueProc) {
        TriglavPlugInPropertyObject prop = nullptr;
        TriglavPlugInInt propertyResult = frr->getPropertyProc(&prop, host);
        if (propertyResult == kTriglavPlugInAPIResultSuccess && prop) {
            TriglavPlugInInt v = feather;
            TriglavPlugInInt valueResult = ss->propertyService->getIntegerValueProc(&v, prop, 1);
            if (valueResult == kTriglavPlugInAPIResultSuccess) {
                feather = (int)v;
            }
        }
    }
    feather = ClampInt(feather, 0, 100);

    // 图层解析、通道序与选区校验统一交给 shared/host。
    lilith::LayerPair layer;
    std::wstring err;
    if (!lilith::ResolveLayerPair(server, &layer, &err)) {
        ReportFailure(st, err);
        return;
    }

    // 1) 源图层 -> 缩小 RGB
    std::vector<uint8_t> rgb;
    int sw = 0, sh = 0;
    if (!BuildDownscaledSource(layer, os, st->cfg.maxSide, rgb, sw, sh, err)) {
        ReportFailure(st, err);
        return;
    }
    LogLine("source %dx%d -> infer %dx%d, gray=%d, feather=%d", layer.width, layer.height, sw, sh,
            layer.gray ? 1 : 0, feather);

    // 2) BMP + 推理
    std::vector<uint8_t> bmp = EncodeBmp24(rgb.data(), sw, sh);
    if (bmp.empty()) {
        ReportFailure(st, L"图片编码失败");
        return;
    }

    Ben3Status bst = Ben3Status::Internal;
    std::wstring berr;

    Ben3Result br;
    long long totalMs = 0;
    {
        // 与空闲卸载线程共用一把锁：推理期间不会被 /unload 插进来。
        std::lock_guard<std::mutex> modelLock(st->modelMutex);
        st->lastUse = std::chrono::steady_clock::now();
#ifdef BEN3_BUNDLED
        // 第一次抠图才拉起打包的 OnnxRuntimeEngine，端口由插件自己挑。
        if (!st->EnsureServer(bst, berr)) {
            ReportFailure(st, std::wstring(Ben3StatusText(bst)) + L"\n" + berr);
            return;
        }
#else
        // 本次尝试之后，空闲到点就让服务端 /unload（接口幂等，没加载也安全）。
        st->modelLoaded = true;
#endif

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

    // 4) 黑白图写回：图层块枚举、选区混合、进度与 End 都由 shared/host 处理。
    BwWriteContext writeCtx;
    writeCtx.mask = &br.alpha;
    writeCtx.maskW = 1024;
    writeCtx.maskH = 1024;
    writeCtx.layer = &layer;

    // 本插件不接 shared/props，也没有重跑循环，这个状态对象只用来承接
    // RunBlockPass 在 Continue / End 期间打的标记。
    lilith::PanelState panel;
    lilith::BlockPassOptions options;
    const lilith::PassOutcome outcome =
        lilith::RunBlockPass(server, panel, layer, options, ApplyBw, &writeCtx, &err);
    if (outcome == lilith::PassOutcome::Failed) {
        ReportFailure(st, err);
        return;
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
        // 先停空闲线程，再收尾（外部版 /unload，打包版停服务进程）。
        st->Shutdown();
        {
            // 等正在跑的滤镜读像素结束，再把状态删掉。
            std::lock_guard<std::mutex> lock(st->modelMutex);
        }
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

    if (!st) {
        st = new (std::nothrow) PluginState();
        if (!st) {
            LogLine("module init: out of memory");
            return;
        }
    }
    // 重复初始化时把旧配置/状态清掉，但保留已分配的线程对象。
    st->dllDir = g_dllDir;
    st->lastError.clear();
    st->hostVersion = (int)hostVersion;
    st->lastUse = std::chrono::steady_clock::now();
    st->lastUnloadAttempt = std::chrono::steady_clock::time_point{};

    wchar_t local[MAX_PATH] = {};
    DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", local, MAX_PATH);

#ifdef BEN3_BUNDLED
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
    st->cfg.feather = 0;
    st->cfg.idleUnloadMs = 600000;
    st->cfg.logPath.clear();
    st->modelLoaded = false;
    // CSP 重复初始化：保留已启动的进程与端口。
    if (st->server.port > 0) st->cfg.port = st->server.port;

    // 打包版日志和外部版分开，避免两个 DLL 抢同一个文件。
    std::wstring defaultLog;
    if (n > 0 && n < MAX_PATH) {
        defaultLog = std::wstring(local) + L"\\Lilith-Ben3Cutout-Bundled.log";
    } else {
        defaultLog = g_dllDir.empty() ? L"Ben3Cutout-Bundled.log"
                                      : (g_dllDir + L"\\Ben3Cutout-Bundled.log");
    }
    SetLogPath(defaultLog);

    LogLine("bundled init: dllDir=%s, serverRunning=%d, port=%d",
            WideToUtf8(g_dllDir).c_str(), IsBundledServerRunning(st->server) ? 1 : 0,
            st->server.port);
#else
    st->cfg = Ben3Config{};

    // 默认日志，先开起来，配置读取失败也有记录
    std::wstring defaultLog;
    if (n > 0 && n < MAX_PATH) {
        defaultLog = std::wstring(local) + L"\\Lilith-Ben3Cutout.log";
    } else {
        defaultLog = g_dllDir.empty() ? L"Ben3Cutout.log" : (g_dllDir + L"\\Ben3Cutout.log");
    }
    SetLogPath(defaultLog);

    std::wstring cfgPath = g_dllDir.empty() ? L"Ben3Cutout.json" : (g_dllDir + L"\\Ben3Cutout.json");
    std::wstring cerr;
    bool cfgOk = LoadConfigFile(cfgPath, st->cfg, cerr);
    if (!cfgOk) {
        LogLine("config: %s", WideToUtf8(cerr).c_str());
    } else {
        LogLine("config loaded: %s", WideToUtf8(cfgPath).c_str());
    }

    // 读配置后再决定。autoLoad 模式下先假定服务端可能有 BEN3；到点直接 /unload（幂等），
    // 这样即使 CSP 上次退出时没来得及卸载，下次启动 10 分钟后也会清掉残留。
    st->modelLoaded = st->cfg.autoLoad;

    if (!st->cfg.logPath.empty()) {
        std::wstring lp = IsAbsolutePath(st->cfg.logPath) ? st->cfg.logPath : JoinPath(g_dllDir, st->cfg.logPath);
        SetLogPath(lp);
    }

    LogLine("plugin init: dllDir=%s, host=%s:%d, modelBase=%s, autoLoad=%d",
            WideToUtf8(g_dllDir).c_str(),
            WideToUtf8(st->cfg.host).c_str(), st->cfg.port,
            WideToUtf8(st->cfg.modelPathBase).c_str(), st->cfg.autoLoad ? 1 : 0);
#endif

    if (st->cfg.autoLoad && st->cfg.idleUnloadMs > 0) {
        try {
            st->StartIdleUnload();
            LogLine("idle unload: enabled, timeout=%lldms", st->cfg.idleUnloadMs);
        } catch (const std::exception& e) {
            LogLine("idle unload: thread start failed: %s", e.what());
        } catch (...) {
            LogLine("idle unload: thread start failed: unknown");
        }
    } else {
        LogLine("idle unload: disabled (autoLoad=%d, idleUnloadMs=%lld)",
                st->cfg.autoLoad ? 1 : 0, st->cfg.idleUnloadMs);
    }

    *data = st;
    g_state = st;
    *result = kTriglavPlugInCallResultSuccess;
}

// 羽化值在 ProcessStateStart 后读取。通知回调不访问属性对象，避免重入宿主属性服务。
// 这个回调必须设置，否则宿主在打开滤镜/刷新属性时可能调用空指针。
static void TRIGLAV_PLUGIN_CALLBACK FilterPropertyCallBack(TriglavPlugInInt* result,
                                                           TriglavPlugInPropertyObject,
                                                           const TriglavPlugInInt,
                                                           const TriglavPlugInInt /*notify*/,
                                                           TriglavPlugInPtr) {
    if (result) *result = kTriglavPlugInPropertyCallBackResultNoModify;
}

static void FilterInitialize(TriglavPlugInInt* result, TriglavPlugInServer* server) {
    *result = kTriglavPlugInCallResultFailed;
    if (!server) return;

    TriglavPlugInFilterInitializeRecord* fir = server->recordSuite.filterInitializeRecord;
    TriglavPlugInStringService* ss = server->serviceSuite.stringService;
    TriglavPlugInPropertyService* ps = server->serviceSuite.propertyService;
    if (!fir || !ss || !ps ||
        !fir->setFilterCategoryNameProc || !fir->setFilterNameProc || !fir->setTargetKindsProc ||
        !ss->createWithStringIDProc || !ss->releaseProc || !ps->createProc || !ps->releaseProc) {
        LogLine("filter init: records missing");
        return;
    }

    // 字符串是 101 分类 / 102 名称 / 103 羽化参数标题，缺一个就整体失败。
    TriglavPlugInStringObject category = nullptr;
    TriglavPlugInStringObject name = nullptr;
    TriglavPlugInStringObject caption = nullptr;
    const bool stringsOk =
        ss->createWithStringIDProc(&category, 101, server->hostObject) == kTriglavPlugInAPIResultSuccess &&
        category &&
        ss->createWithStringIDProc(&name, 102, server->hostObject) == kTriglavPlugInAPIResultSuccess &&
        name &&
        ss->createWithStringIDProc(&caption, 103, server->hostObject) == kTriglavPlugInAPIResultSuccess &&
        caption;
    if (!stringsOk) {
        LogLine("filter init: string resource missing (101/102/103)");
        if (category) ss->releaseProc(category);
        if (name) ss->releaseProc(name);
        if (caption) ss->releaseProc(caption);
        return;
    }

    if (fir->setFilterCategoryNameProc(server->hostObject, category, 'l') != kTriglavPlugInAPIResultSuccess) {
        LogLine("filter init: set category failed");
    }
    if (fir->setFilterNameProc(server->hostObject, name, 'b') != kTriglavPlugInAPIResultSuccess) {
        LogLine("filter init: set name failed");
    }
    // 推理要几十秒到几分钟，宿主预览会把同一轮重复跑，所以关掉预览。
    if (fir->setCanPreviewProc) fir->setCanPreviewProc(server->hostObject, kTriglavPlugInBoolFalse);

    TriglavPlugInInt kinds[2] = {
        kTriglavPlugInFilterTargetKindRasterLayerGrayAlpha,
        kTriglavPlugInFilterTargetKindRasterLayerRGBAlpha
    };
    if (fir->setTargetKindsProc(server->hostObject, kinds, 2) != kTriglavPlugInAPIResultSuccess) {
        LogLine("filter init: set target kinds failed");
    }

    // 羽化参数：Integer + Default 的整数滑杆，0..100。
    TriglavPlugInPropertyObject prop = nullptr;
    if (ps->createProc(&prop) == kTriglavPlugInAPIResultSuccess && prop) {
        const int feather = g_state ? g_state->cfg.feather : 0;
        bool itemOk = false;
        if (!ps->addItemProc) {
            LogLine("filter init: addItemProc missing");
        } else if (ps->addItemProc(prop, 1,
                                   kTriglavPlugInPropertyValueTypeInteger,
                                   kTriglavPlugInPropertyValueKindDefault,
                                   kTriglavPlugInPropertyInputKindDefault,
                                   caption, 'f') == kTriglavPlugInAPIResultSuccess) {
            itemOk = true;
        } else {
            LogLine("filter init: add item failed");
        }

        if (itemOk) {
            if (ps->setIntegerValueProc) ps->setIntegerValueProc(prop, 1, feather);
            if (ps->setIntegerDefaultValueProc) ps->setIntegerDefaultValueProc(prop, 1, feather);
            if (ps->setIntegerMinValueProc) ps->setIntegerMinValueProc(prop, 1, 0);
            if (ps->setIntegerMaxValueProc) ps->setIntegerMaxValueProc(prop, 1, 100);
        }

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
        ps->releaseProc(prop);
    } else {
        LogLine("filter init: property create failed");
    }

    ss->releaseProc(category);
    ss->releaseProc(name);
    ss->releaseProc(caption);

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
