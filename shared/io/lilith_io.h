// 共享基础设施：模块实例、路径、日志、失败口径、UTF-8 转换。
// 三个滤镜共用；每个 DLL 各编译一份，状态天然隔离。
#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <string>

#include "TriglavPlugInSDK/TriglavPlugInSDK.h"

namespace lilith {

// DllMain 里调用一次；之后 ModuleDir() 才有效。
void SetModuleInstance(HINSTANCE hinst);

std::wstring ModuleDir();
std::wstring LocalAppDataDir();

// component 决定日志文件名（%LOCALAPPDATA%\Lilith-<component>.log），
// version 供 VersionString() 返回，运行结束行用它标版本。
// 必须在任何 LogLine 之前调用。
void LogInit(const char* component, const char* version);
const char* VersionString();

// 每条日志带「本地日期 时间.毫秒」前缀。
// 进程首次写日志前检查一次：文件超过 kLogRotateBytes 就改名为 <日志文件名>.1（覆盖旧备份）。
void LogLine(const char* fmt, ...);

// 失败：写一行 ERROR 日志并把 *result 置 Failed，调用方只管 return。
// 不弹窗、也不负责不写像素（半途失败时前几块可能已写入）。
void Fail(TriglavPlugInInt* result, const wchar_t* msg);

// 软失败：只用于「还没就绪」（如还没选 LUT）。记日志、返回成功，让面板保持打开。
// 返回 Failed 会让 CSP 直接关掉滤镜对话框，所以这类情况不能算错。
void SoftSkip(TriglavPlugInInt* result, const wchar_t* msg);

std::string WideToUtf8(const std::wstring& s);
std::wstring Utf8ToWide(const std::string& s);

constexpr unsigned long long kLogRotateBytes = 8ull * 1024 * 1024;

}  // namespace lilith
