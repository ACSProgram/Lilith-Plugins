// BEN3 抠图插件 - 与 CSP SDK 无关的通用部分：配置 / 日志 / HTTP / MessagePack / BMP
// 目标：所有失败都返回错误码和错误文本，不抛异常到调用方。
#pragma once

#include <cstdint>
#include <string>
#include <vector>

struct Ben3Config {
    std::wstring host = L"127.0.0.1";
    int port = 18766;

    // 模型路径。可以是绝对路径，也可以是相对路径。
    std::wstring modelPath;
    // "server"：原样发给服务端，由服务端按自己的工作目录解析（推荐）
    // "plugin"：由插件按 DLL 所在目录（或 modelBaseDir）解析成绝对路径再发送
    std::wstring modelPathBase = L"server";
    // 可选，plugin 模式下的相对基准目录；为空则用 DLL 目录
    std::wstring modelBaseDir;

    bool autoLoad = true;
    int timeoutMs = 20000;
    int loadTimeoutMs = 120000;

    int maxSide = 1024;              // 发给 BEN3 前的最长边
    long long maxPixels = 150000000; // 超过这个像素数直接拒绝，避免爆内存
    int feather = 0;                 // 默认羽化像素
    long long idleUnloadMs = 600000;  // 空闲多久后自动 /unload；0 表示不自动卸载

    std::wstring logPath;            // 为空则写 %LOCALAPPDATA%\Lilith-Ben3Cutout.log
};

enum class Ben3Status {
    Ok = 0,
    NotLoaded,
    PortUnavailable,
    Timeout,
    HttpError,
    BadResponse,
    ModelError,
    BadInput,
    OutOfMemory,
    Internal
};

const wchar_t* Ben3StatusText(Ben3Status s);

// 配置
bool LoadConfigFile(const std::wstring& path, Ben3Config& cfg, std::wstring& err);
std::wstring ResolveModelPath(const std::wstring& dllDir, const Ben3Config& cfg);
std::wstring JoinPath(const std::wstring& a, const std::wstring& b);
bool IsAbsolutePath(const std::wstring& p);

// 日志
void SetLogPath(const std::wstring& path);
void LogLine(const char* fmt, ...);
void CloseLog();

// 编码
std::string WideToUtf8(const std::wstring& s);
std::wstring Utf8ToWide(const std::string& s);
std::vector<uint8_t> EncodeBmp24(const uint8_t* rgb, int w, int h);

// BEN3
void ResetBen3LoadedFlag();
bool EnsureBen3Loaded(const Ben3Config& cfg, const std::wstring& dllDir,
                      Ben3Status& st, std::wstring& err);

// 只探测 HTTP 服务是否可达（GET /health 返回 200），不判断模型是否已加载。
bool Ben3Health(const Ben3Config& cfg, int timeoutMs, std::wstring& err);
// 显式让服务端卸载 BEN3；成功或本来就没加载都返回 true。
// timeoutMs 默认 5000；进程退出路径可传更短，避免服务端不在时拖住关闭。
bool UnloadBen3(const Ben3Config& cfg, std::wstring& err, int timeoutMs = 5000);

struct Ben3Result {
    int width = 0;
    int height = 0;
    std::vector<float> alpha; // width * height
    long long httpMs = 0;
};

// 只做推理，不做自动加载；调用方负责先 EnsureBen3Loaded。
Ben3Status Ben3Infer(const Ben3Config& cfg, const std::vector<uint8_t>& imageBytes,
                     Ben3Result& out, std::wstring& err);
