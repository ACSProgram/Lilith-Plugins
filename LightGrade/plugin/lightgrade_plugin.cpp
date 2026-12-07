// LightGrade：CSP 滤镜插件，Lightroom Basic 面板风格的 RGB 调色。
// 面板由 CSP 按 property 自动生成；入口、日志与面板构建来自 shared/。
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <new>
#include <string>

#include "TriglavPlugInSDK/TriglavPlugInSDK.h"
#include "grade_core.h"
#include "lilith_entry.h"
#include "lilith_host.h"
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
// 执行
// -----------------------------------------------------------------------------

struct GradeApplyCtx {
    const GradeParams* params = nullptr;
    int calls = 0;
};

bool ApplyGradeBlock(void* data, uint8_t* rgba, int width, int height, int stride, int originX,
                     int originY, std::wstring* err) {
    GradeApplyCtx* ctx = (GradeApplyCtx*)data;
    std::string coreErr;
    if (!GradeRgba8(rgba, width, height, stride, *ctx->params, &coreErr, nullptr, nullptr,
                    originX, originY)) {
        *err = L"分块调色计算失败";
        lilith::LogLine("block grade failed: %s", coreErr.c_str());
        return false;
    }
    ctx->calls++;
    return true;
}

struct GradePrepareCtx {
    const GradeParams* params = nullptr;
};

struct TickBridge {
    lilith::PrepareTick tick = nullptr;
    void* context = nullptr;
};

bool TickBridgeProc(int done, int total, void* data) {
    TickBridge* bridge = (TickBridge*)data;
    return bridge->tick(bridge->context, done, total);
}

bool PrepareGrade(void* data, uint8_t* rgba, int width, int height, int stride,
                  lilith::PrepareTick tick, void* tickCtx, std::wstring* err) {
    const GradeParams* params = ((GradePrepareCtx*)data)->params;
    TickBridge bridge{ tick, tickCtx };
    std::string coreErr;
    if (!GradeRgba8(rgba, width, height, stride, *params, &coreErr, &TickBridgeProc, &bridge)) {
        if (coreErr.empty()) *err = L"调色计算失败";
        else *err = L"调色计算失败：" + lilith::Utf8ToWide(coreErr);
        lilith::LogLine("grade failed: %s", coreErr.c_str());
        return false;
    }
    return true;
}

struct RunCtx {
    PluginState* state = nullptr;
    TriglavPlugInServer* server = nullptr;
    TriglavPlugInInt* result = nullptr;
};

lilith::PassOutcome RunOnce(RunCtx& c, bool callStart) {
    PluginState* st = c.state;
    TriglavPlugInServer* server = c.server;
    TriglavPlugInInt* result = c.result;
    *result = kTriglavPlugInCallResultFailed;

    if (lilith::IsLayerMaskSelected(server)) {
        lilith::Fail(result, L"当前选中的是图层蒙版，请选中图像图层");
        return lilith::PassOutcome::Failed;
    }

    lilith::PassOutcome outcome = lilith::PassOutcome::Completed;
    if (!lilith::BeginRun(server, st->panel, callStart, &outcome)) {
        *result = kTriglavPlugInCallResultSuccess;
        return outcome;
    }
    st->panel.hasLiveParams = true;

    GradeParams params;
    int got = 0;
    ReadParams(server, params, &got);
    ApplyResetOverrides(st, params);
    const auto t0 = std::chrono::steady_clock::now();

    lilith::LayerPair layer;
    std::wstring layerErr;
    if (!lilith::ResolveLayerPair(server, &layer, &layerErr)) {
        lilith::Fail(result, layerErr.c_str());
        return lilith::PassOutcome::Failed;
    }

    // 不依赖全图统计的参数逐块读、算、写，第一块完成后即可更新预览。
    // 纹理/清晰度/高光/阴影需要低频金字塔，去朦胧需要空气光估计，仍走整图路径。
    if (!RequiresFullImageStats(params)) {
        GradeApplyCtx applyCtx;
        applyCtx.params = &params;
        lilith::BlockPassOptions options;
        outcome = lilith::RunBlockPass(server, st->panel, layer, options, &ApplyGradeBlock,
                                       &applyCtx, &layerErr);
        if (outcome == lilith::PassOutcome::Failed) {
            lilith::Fail(result, layerErr.empty() ? L"分块调色计算失败" : layerErr.c_str());
            return outcome;
        }
        *result = kTriglavPlugInCallResultSuccess;
        if (outcome != lilith::PassOutcome::Completed) return outcome;

        lilith::LogLine("v%s stream run %dx%d blocks=%d got=%d bri=%.0f con=%.0f exp=%.2f",
                        lilith::VersionString(), layer.width, layer.height, applyCtx.calls, got,
                        params.brightness, params.contrast, params.exposure);
        return outcome;
    }

    // 局部效果先构建全图统计，再整图计算并分块写回。
    GradePrepareCtx prepareCtx;
    prepareCtx.params = &params;
    lilith::PreparedPassOptions options;
    options.prepareUnits = 1000;
    options.maxBufferBytes = kFullFrameMaxBytes;
    outcome = lilith::RunPreparedPass(server, st->panel, layer, options, &PrepareGrade,
                                      &prepareCtx, &layerErr);
    if (outcome == lilith::PassOutcome::Failed) {
        lilith::Fail(result, layerErr.empty() ? L"调色计算失败" : layerErr.c_str());
        return outcome;
    }
    *result = kTriglavPlugInCallResultSuccess;
    if (outcome != lilith::PassOutcome::Completed) return outcome;

    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    lilith::LogLine("v%s full-frame run %dx%d %.0fms got=%d "
                    "bri=%.0f con=%.0f exp=%.2f hi=%.0f sh=%.0f wh=%.0f bl=%.0f tint=%.0f temp=%.0f "
                    "sat=%.0f vib=%.0f tex=%.0f cla=%.0f deh=%.0f sel=%d",
                    lilith::VersionString(), layer.width, layer.height, ms, got,
                    params.brightness, params.contrast, params.exposure, params.highlights, params.shadows,
                    params.whites, params.blacks, params.tint, params.temp, params.saturation, params.vibrance,
                    params.texture, params.clarity, params.dehaze,
                    layer.hasSelection ? 1 : 0);
    return outcome;
}

lilith::PassOutcome RunPass(void* data, bool callStart) {
    return RunOnce(*(RunCtx*)data, callStart);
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
    RunCtx ctx;
    ctx.state = st;
    ctx.server = server;
    ctx.result = result;
    lilith::RunPassLoop(st->panel, &ctx, &RunPass);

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
