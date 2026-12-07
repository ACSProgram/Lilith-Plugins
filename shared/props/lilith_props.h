// 共享属性面板：声明式建面板 + 回调门控。
// 宿主由 CSP 按 property 生成 UI，插件只能决定「加什么控件、按什么顺序」。
#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include "TriglavPlugInSDK/TriglavPlugInSDK.h"

namespace lilith {

enum class PropKind {
    Decimal,      // Decimal + InputKindDefault：滑杆/数值框
    Button,       // Decimal + InputKindPushButton：按钮（值恒 0..1）
    Enumeration,  // Enumeration + 枚举项：下拉框
};

struct EnumEntry {
    int value;
    int stringId;
};

struct PropItem {
    int key;
    int stringId;
    PropKind kind;
    char accessKey;   // 0 表示不设快捷键
    double def;
    double minV;
    double maxV;
    const EnumEntry* enums = nullptr;  // 仅 Enumeration 用
    int enumCount = 0;
};

struct PanelSpec {
    int categoryStringId;
    int nameStringId;
    const PropItem* items;
    int itemCount;
    int hostVersion;  // 属性回调需要 hostVersion >= 2
};

// 回调门控状态。放进各插件的 PluginState，RunFilter 与回调共享。
struct PanelState {
    bool inRun = false;                 // RunFilter 正在执行
    bool hasLiveParams = false;         // 已经读过一次真实参数
    bool modifyIssuedThisPass = false;  // 本轮已发过 Modify，后续值变更合并掉
    bool updatingUi = false;            // 插件正在回写控件，忽略回调
    int activeProcessState = 0;         // 最近一次 processProc 的 state；0 表示不在运行中

    void BeginPass() { modifyIssuedThisPass = false; }
};

// 值变更是否应视为用户编辑。
// Start 阶段宿主会为自检触发一次 ValueChanged，把它当编辑会导致每轮多一次 Restart。
bool LiveEditAllowed(const PanelState& s);

// 请求重跑。同一 pass 内只发一次；不在 RunFilter 里时每次都发。
bool RequestModify(PanelState& s, TriglavPlugInInt* result);

// 强制重跑（按钮、枚举切换）。不参与合并，否则会被滑杆的 Modify 吞掉。
void ForceModify(PanelState& s, TriglavPlugInInt* result);

// 按 spec 建面板并挂回调。成功返回 true，*result 置 Success。
bool BuildPanel(TriglavPlugInInt* result, TriglavPlugInServer* server, const PanelSpec& spec,
                TriglavPlugInPropertyCallBackProc callback, TriglavPlugInPtr callbackData);

// 读一个 decimal 属性；读不到返回 def。
double ReadDecimal(TriglavPlugInPropertyService* ps, TriglavPlugInPropertyObject prop,
                   int key, double def);

}  // namespace lilith
