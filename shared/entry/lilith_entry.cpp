#include "lilith_entry.h"

#include <cstring>
#include <exception>
#include <new>

#include "lilith_io.h"

namespace lilith {
namespace {
void* g_state = nullptr;
}  // namespace

static void ModuleInitialize(TriglavPlugInInt* result, TriglavPlugInPtr* data,
                             TriglavPlugInServer* server) {
    *result = kTriglavPlugInCallResultFailed;
    if (!data) return;
    *data = nullptr;
    if (!server) return;

    const PluginHooks& hooks = Hooks();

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

    const char* moduleId = hooks.moduleId ? hooks.moduleId : "";
    TriglavPlugInStringObject id = nullptr;
    if (ss->createWithAsciiStringProc(&id, moduleId, (TriglavPlugInInt)strlen(moduleId)) !=
            kTriglavPlugInAPIResultSuccess ||
        !id) {
        return;
    }
    mir->setModuleIDProc(server->hostObject, id);
    ss->releaseProc(id);

    if (mir->setModuleKindProc(server->hostObject, kTriglavPlugInModuleSwitchKindFilter) !=
        kTriglavPlugInAPIResultSuccess) {
        return;
    }

    if (!hooks.createState) return;
    void* st = hooks.createState((int)hostVersion);
    if (!st) return;

    g_state = st;
    *data = st;
    *result = kTriglavPlugInCallResultSuccess;
    LogLine("plugin init: dllDir=%s", WideToUtf8(ModuleDir()).c_str());
}

static void ModuleTerminate(TriglavPlugInPtr* data) {
    const PluginHooks& hooks = Hooks();
    if (data && *data) {
        if (hooks.destroyState) hooks.destroyState(*data);
        *data = nullptr;
    }
    g_state = nullptr;
}

void* ActiveState() { return g_state; }

}  // namespace lilith

// -----------------------------------------------------------------------------
// 导出入口
// -----------------------------------------------------------------------------

extern "C" __declspec(dllexport) void TRIGLAV_PLUGIN_CALLBACK
TriglavPluginCall(TriglavPlugInInt* result,
                  TriglavPlugInPtr* data,
                  const TriglavPlugInInt selector,
                  TriglavPlugInServer* pluginServer,
                  TriglavPlugInPtr) {
    if (!result) return;
    const lilith::PluginHooks& hooks = lilith::Hooks();
    try {
        *result = kTriglavPlugInCallResultSuccess;
        switch (selector) {
            case kTriglavPlugInSelectorModuleInitialize:
                lilith::ModuleInitialize(result, data, pluginServer);
                break;
            case kTriglavPlugInSelectorModuleTerminate:
                lilith::ModuleTerminate(data);
                break;
            case kTriglavPlugInSelectorFilterInitialize:
                if (hooks.filterInitialize)
                    hooks.filterInitialize(result, pluginServer, lilith::ActiveState());
                break;
            case kTriglavPlugInSelectorFilterRun:
                if (!pluginServer) {
                    *result = kTriglavPlugInCallResultFailed;
                    break;
                }
                if (hooks.filterRun) hooks.filterRun(result, pluginServer, lilith::ActiveState());
                break;
            case kTriglavPlugInSelectorFilterTerminate:
                // 宿主关闭滤镜后仍可能触发属性回调；留一条日志让「关掉面板后崩」可追溯。
                lilith::LogLine("filter terminate");
                break;
            default:
                break;
        }
    } catch (const std::bad_alloc&) {
        lilith::LogLine("exception: bad_alloc");
        *result = kTriglavPlugInCallResultFailed;
    } catch (...) {
        lilith::LogLine("exception: unknown");
        *result = kTriglavPlugInCallResultFailed;
    }
}

BOOL WINAPI DllMain(HINSTANCE hinst, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        lilith::SetModuleInstance(hinst);
        const lilith::PluginHooks& hooks = lilith::Hooks();
        lilith::LogInit(hooks.component, hooks.version);
        DisableThreadLibraryCalls(hinst);
    }
    return TRUE;
}
