#pragma once

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <string>

#include "ben3_core.h"

// 打包版自己拉起的 OnnxRuntimeEngine 进程。
struct BundledServer {
    HANDLE job = nullptr;
    HANDLE process = nullptr;
    DWORD pid = 0;
    int port = 0;
};

// dllDir 是插件 DLL 所在目录；要求同目录下有：
//   OnnxRuntimeEngine\Lilith-OnnxRuntimeEngine-Server.exe
//   model\ben3_fp32_opt.onnx
// 启动成功后会把 host/port/modelPath 写进 cfg。
bool StartBundledServer(const std::wstring& dllDir, BundledServer& srv,
                        Ben3Config& cfg, std::wstring& err);

// 进程还活着返回 true；已经退出返回 false。
bool IsBundledServerRunning(const BundledServer& srv);

// 终止进程并关闭 Job 对象。幂等，可重复调用。
void StopBundledServer(BundledServer& srv);
