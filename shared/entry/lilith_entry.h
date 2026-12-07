// 共享入口：DllMain、TriglavPluginCall 分发、模块初始化/终止、FilterTerminate 日志。
// 每个 DLL 编译一份；插件只提供 Hooks() 与两个滤镜回调。
#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include "TriglavPlugInSDK/TriglavPlugInSDK.h"

namespace lilith {

// 宿主若持续返回 Restart，RunFilter 的 for(;;) 会一直转。超限就停。
constexpr int kMaxRestartPasses = 64;

// 由各插件实现，返回一个静态常量结构（必须可常量初始化，不能抛异常）。
struct PluginHooks {
    const char* moduleId;   // 模块 GUID
    const char* component;  // 日志组件名，如 "LutGrade"
    const char* version;    // 与 .rc 的 FileVersion 一致
    void* (*createState)(int hostVersion);
    void (*destroyState)(void* state);
    void (*filterInitialize)(TriglavPlugInInt* result, TriglavPlugInServer* server, void* state);
    void (*filterRun)(TriglavPlugInInt* result, TriglavPlugInServer* server, void* state);
};

const PluginHooks& Hooks();

// 当前模块状态；ModuleInitialize 成功后非空。
void* ActiveState();

}  // namespace lilith
