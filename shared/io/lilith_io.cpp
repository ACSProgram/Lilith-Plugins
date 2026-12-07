#include "lilith_io.h"

#include <cstdarg>
#include <cstdio>

namespace lilith {
namespace {

HINSTANCE g_hinst = nullptr;
std::string g_component;
std::string g_version;
std::wstring g_logPath;
bool g_logRotated = false;

std::wstring BuildLogPath() {
    std::wstring name = L"Lilith-";
    if (!g_component.empty()) name += Utf8ToWide(g_component);
    else name += L"Plugin";
    name += L".log";

    std::wstring dir = LocalAppDataDir();
    if (!dir.empty()) return dir + L"\\" + name;
    std::wstring mod = ModuleDir();
    if (!mod.empty()) return mod + L"\\" + name;
    return name;
}

// 只在第一次写日志前检查一次：文件已经很大就滚到 .1.log，
// 避免每个进程每次启动都去 stat 一遍。
void RotateOnce(const std::wstring& path) {
    if (g_logRotated) return;
    g_logRotated = true;

    WIN32_FILE_ATTRIBUTE_DATA fad{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fad)) return;
    const unsigned long long size =
        ((unsigned long long)fad.nFileSizeHigh << 32) | (unsigned long long)fad.nFileSizeLow;
    if (size < kLogRotateBytes) return;

    std::wstring backup = path;
    backup += L".1";
    MoveFileExW(path.c_str(), backup.c_str(), MOVEFILE_REPLACE_EXISTING);
}

std::wstring LogFilePath() {
    if (g_logPath.empty()) g_logPath = BuildLogPath();
    return g_logPath;
}

}  // namespace

void SetModuleInstance(HINSTANCE hinst) { g_hinst = hinst; }

std::wstring ModuleDir() {
    wchar_t path[MAX_PATH] = {};
    if (!g_hinst) return std::wstring();
    if (!GetModuleFileNameW(g_hinst, path, MAX_PATH)) return std::wstring();
    std::wstring p = path;
    const size_t pos = p.find_last_of(L"\\/");
    if (pos == std::wstring::npos) return std::wstring();
    return p.substr(0, pos);
}

std::wstring LocalAppDataDir() {
    wchar_t buf[MAX_PATH] = {};
    const DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", buf, MAX_PATH);
    if (n > 0 && n < MAX_PATH) return std::wstring(buf);
    return std::wstring();
}

void LogInit(const char* component, const char* version) {
    g_component = component ? component : "";
    g_version = version ? version : "";
    g_logPath = BuildLogPath();
    g_logRotated = false;
}

const char* VersionString() { return g_version.c_str(); }

void LogLine(const char* fmt, ...) {
    const std::wstring path = LogFilePath();
    RotateOnce(path);

    FILE* f = nullptr;
    if (_wfopen_s(&f, path.c_str(), L"a") != 0 || !f) return;

    SYSTEMTIME t = {};
    GetLocalTime(&t);
    fprintf(f, "[%04d-%02d-%02d %02d:%02d:%02d.%03d] ",
            (int)t.wYear, (int)t.wMonth, (int)t.wDay,
            (int)t.wHour, (int)t.wMinute, (int)t.wSecond, (int)t.wMilliseconds);

    va_list ap;
    va_start(ap, fmt);
    vfprintf(f, fmt, ap);
    va_end(ap);
    fputc('\n', f);
    fclose(f);
}

void Fail(TriglavPlugInInt* result, const wchar_t* msg) {
    LogLine("ERROR: %s", WideToUtf8(msg ? msg : L"").c_str());
    if (result) *result = kTriglavPlugInCallResultFailed;
}

void SoftSkip(TriglavPlugInInt* result, const wchar_t* msg) {
    LogLine("skip: %s", WideToUtf8(msg ? msg : L"").c_str());
    if (result) *result = kTriglavPlugInCallResultSuccess;
}

std::string WideToUtf8(const std::wstring& s) {
    if (s.empty()) return std::string();
    const int n = WideCharToMultiByte(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return std::string();
    std::string out((size_t)n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, s.c_str(), (int)s.size(), out.data(), n, nullptr, nullptr);
    return out;
}

std::wstring Utf8ToWide(const std::string& s) {
    if (s.empty()) return std::wstring();
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
    if (n <= 0) return std::wstring();
    std::wstring out((size_t)n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), out.data(), n);
    return out;
}

}  // namespace lilith
