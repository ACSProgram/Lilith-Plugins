// LutGrade：CSP 滤镜插件，加载 .cube LUT 并应用到当前栅格图层。
// 面板由 CSP 按 property 自动生成；入口、日志与面板构建来自 shared/。
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <commdlg.h>

#include <cstdint>
#include <cstdio>
#include <new>
#include <string>

#include "TriglavPlugInSDK/TriglavPlugInSDK.h"
#include "lilith_entry.h"
#include "lilith_host.h"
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

struct LutApplyCtx {
    const lutgrade::LutApplier* applier = nullptr;
    float strength = 1.f;
    bool gray = false;
};

bool ApplyLutBlock(void* data, uint8_t* rgba, int width, int height, int stride, int, int,
                   std::wstring*) {
    const LutApplyCtx* ctx = (const LutApplyCtx*)data;
    ctx->applier->ApplyRgba8(rgba, width, height, stride, ctx->strength, ctx->gray);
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

    // 读取参数：宿主服务每次从 server 取，不依赖缓存的 state
    TriglavPlugInFilterRunRecord* frr = server->recordSuite.filterRunRecord;
    if (!frr || !frr->getPropertyProc) {
        lilith::Fail(result, L"宿主滤镜接口不完整");
        return lilith::PassOutcome::Failed;
    }
    TriglavPlugInPropertyService* ps = server->serviceSuite.propertyService;
    TriglavPlugInPropertyObject prop = nullptr;
    float strength = 100.f;
    if (frr->getPropertyProc(&prop, server->hostObject) == kTriglavPlugInAPIResultSuccess && prop) {
        strength = (float)lilith::ReadDecimal(ps, prop, kPropStrength, 100.0);
    }
    st->panel.hasLiveParams = true;

    const std::wstring path = st->lutPath.empty() ? LoadLastPath(st->dllDir) : st->lutPath;
    if (path.empty()) {
        lilith::SoftSkip(result, L"还没有选择 LUT 文件。请在面板里点「选择文件…」指定一个 .cube。");
        return lilith::PassOutcome::Completed;
    }
    if (strength < 0.f) strength = 0.f;
    if (strength > 100.f) strength = 100.f;

    // 先确认 LUT 可用，避免读了大图层才发现
    std::wstring lutErr;
    if (!EnsureLut(st, path, &lutErr)) {
        // LUT 无效时不写画布、也不返回 Failed（否则对话框会直接关掉），只提示日志
        lilith::SoftSkip(result, lutErr.c_str());
        return lilith::PassOutcome::Completed;
    }

    lilith::LayerPair layer;
    std::wstring layerErr;
    if (!lilith::ResolveLayerPair(server, &layer, &layerErr)) {
        lilith::Fail(result, layerErr.c_str());
        return lilith::PassOutcome::Failed;
    }

    LutApplyCtx applyCtx;
    applyCtx.applier = &st->applier;
    applyCtx.strength = strength / 100.f;
    applyCtx.gray = layer.gray;
    lilith::BlockPassOptions options;
    outcome = lilith::RunBlockPass(server, st->panel, layer, options, &ApplyLutBlock, &applyCtx,
                                   &layerErr);
    if (outcome == lilith::PassOutcome::Failed) {
        lilith::Fail(result, layerErr.empty() ? L"LUT 应用失败" : layerErr.c_str());
        return outcome;
    }
    *result = kTriglavPlugInCallResultSuccess;
    if (outcome != lilith::PassOutcome::Completed) return outcome;

    if (st->lastSavedPath != path) {
        SaveLastPath(path);
        st->lastSavedPath = path;
    }
    lilith::LogLine("v%s done: %dx%d strength=%.0f lut=%s", lilith::VersionString(),
                    layer.width, layer.height, strength, st->applier.summary().c_str());
    return outcome;
}

lilith::PassOutcome RunPass(void* data, bool callStart) {
    RunCtx* c = (RunCtx*)data;
    const lilith::PassOutcome outcome = RunOnce(*c, callStart);

    // 「选择文件」在运行中只是置标记，这里统一处理；打开文件对话框后必须重跑。
    if (outcome != lilith::PassOutcome::Failed && c->state->browseRequested) {
        c->state->browseRequested = false;
        ChooseAndRememberLut(c->state);
        *c->result = kTriglavPlugInCallResultSuccess;
        return lilith::PassOutcome::Restarted;
    }
    return outcome;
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
