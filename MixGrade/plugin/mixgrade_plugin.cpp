// MixGrade：CSP 滤镜插件，LR Color Mixer 风格（6 个固定色相带）。
// 面板由 CSP 按 property 自动生成；入口、日志与面板构建来自 shared/。
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <chrono>
#include <cstdint>
#include <new>
#include <string>

#include "TriglavPlugInSDK/TriglavPlugInSDK.h"
#include "lilith_entry.h"
#include "lilith_host.h"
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

struct MixApplyCtx {
    const MixerParams* params = nullptr;
    int calls = 0;
};

bool ApplyMixBlock(void* data, uint8_t* rgba, int width, int height, int stride, int originX,
                   int originY, std::wstring* err) {
    MixApplyCtx* ctx = (MixApplyCtx*)data;
    std::string coreErr;
    if (!MixerApplyRgba8(rgba, width, height, stride, *ctx->params, &coreErr, originX, originY)) {
        *err = L"混色器计算失败";
        lilith::LogLine("block mix failed: %s", coreErr.c_str());
        return false;
    }
    ctx->calls++;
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

    int got = 0;
    ReadParams(server, st, &got);
    const MixerParams params = st->params;
    const auto t0 = std::chrono::steady_clock::now();
    // 正常情况下 4 项（颜色 + 3 个滑杆）都能读到；读不全时留一条线索，
    // 免得每个 pass 都写一行日志把预览期间的文件刷满。
    if (got < 4) lilith::LogLine("params incomplete: got=%d band=%d", got, st->selectedBand);

    // 不因 neutral 跳过像素处理：复位后必须把源像素重新写回目标，
    // 否则预览会停留在上一轮的调整结果。neutral 时核心是恒等，成本只是拷贝。

    lilith::LayerPair layer;
    std::wstring layerErr;
    if (!lilith::ResolveLayerPair(server, &layer, &layerErr)) {
        lilith::Fail(result, layerErr.c_str());
        return lilith::PassOutcome::Failed;
    }

    MixApplyCtx applyCtx;
    applyCtx.params = &params;
    lilith::BlockPassOptions options;
    outcome = lilith::RunBlockPass(server, st->panel, layer, options, &ApplyMixBlock, &applyCtx,
                                   &layerErr);
    if (outcome == lilith::PassOutcome::Failed) {
        lilith::Fail(result, layerErr.empty() ? L"混色器计算失败" : layerErr.c_str());
        return outcome;
    }
    *result = kTriglavPlugInCallResultSuccess;
    if (outcome != lilith::PassOutcome::Completed) return outcome;

    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    lilith::LogLine("v%s run %dx%d blocks=%d got=%d band=%d hue=%.0f sat=%.0f lum=%.0f %.0fms",
                    lilith::VersionString(), layer.width, layer.height, applyCtx.calls, got,
                    st->selectedBand, params.hue[st->selectedBand], params.sat[st->selectedBand],
                    params.lum[st->selectedBand], ms);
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
