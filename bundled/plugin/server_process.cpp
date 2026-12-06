// 打包版的进程管理：启动/停止随 DLL 分发的 OnnxRuntimeEngine。
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <windows.h>

#include <string>
#include <vector>

#include "server_process.h"

static std::wstring NormalizePath(const std::wstring& path) {
    DWORD n = GetFullPathNameW(path.c_str(), 0, nullptr, nullptr);
    if (n == 0) return path;
    std::vector<wchar_t> buf(n + 1, L'\0');
    if (GetFullPathNameW(path.c_str(), n + 1, buf.data(), nullptr) == 0) return path;
    return std::wstring(buf.data());
}

static bool EnsureDir(const std::wstring& dir) {
    if (dir.empty()) return false;
    if (CreateDirectoryW(dir.c_str(), nullptr)) return true;
    return GetLastError() == ERROR_ALREADY_EXISTS;
}

static bool EndsWith(const std::wstring& s, const std::wstring& suffix) {
    return s.size() >= suffix.size() &&
           s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0;
}

// 运行时目录必须放在 PAINT 之外，否则 CSP 仍会递归扫描真实 .dll。
// 兼容两种情况：DLL 直接在 PAINT 下，或整个包放在 PAINT 的子目录里。
static std::wstring RuntimeBaseDir(const std::wstring& dllDir) {
    std::wstring path = NormalizePath(dllDir);
    std::wstring upper = path;
    if (!upper.empty()) CharUpperBuffW(upper.data(), (DWORD)upper.size());

    size_t pos = upper.rfind(L"\\PAINT\\");
    if (pos == std::wstring::npos) {
        size_t tail = upper.rfind(L"\\PAINT");
        if (tail != std::wstring::npos && tail + 6 == upper.size()) pos = tail;
    }
    if (pos != std::wstring::npos) {
        return path.substr(0, pos); // PAINT 的上一级，例如 PlugIn
    }
    return NormalizePath(JoinPath(path, L".."));
}

// 打包目录里的运行库以 .dll.bin 存放，避免 CSP 把 OnnxRuntimeEngine 里的 DLL
// 当成插件加载。启动前在 PAINT 之外准备一份真实 .dll 名字的运行时。
static bool PrepareRuntime(const std::wstring& dllDir, std::wstring& runtimeDir, std::wstring& err) {
    const std::wstring sourceDir = JoinPath(dllDir, L"OnnxRuntimeEngine");
    if (GetFileAttributesW(sourceDir.c_str()) == INVALID_FILE_ATTRIBUTES) {
        err = L"缺少 OnnxRuntimeEngine 文件夹";
        return false;
    }

    // 优先放在 PAINT 的同级目录：同盘可以直接硬链接，不复制 1.4GB。
    std::wstring candidate = NormalizePath(JoinPath(RuntimeBaseDir(dllDir), L"Ben3CutoutRuntime"));
    if (!EnsureDir(candidate)) {
        candidate.clear();
    }

    if (candidate.empty()) {
        // 没写权限时退到 LOCALAPPDATA；跨盘会走复制。
        wchar_t local[MAX_PATH] = {};
        DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", local, MAX_PATH);
        if (n == 0 || n >= MAX_PATH) {
            err = L"无法创建运行时目录（PAINT 同级不可写，LOCALAPPDATA 不可用）";
            return false;
        }
        candidate = NormalizePath(std::wstring(local) + L"\\Lilith-Ben3Cutout-Bundled\\runtime");
        std::wstring base = NormalizePath(std::wstring(local) + L"\\Lilith-Ben3Cutout-Bundled");
        EnsureDir(base);
        if (!EnsureDir(candidate)) {
            err = L"无法创建运行时目录: " + candidate;
            return false;
        }
    }

    WIN32_FIND_DATAW fd{};
    HANDLE find = FindFirstFileW((sourceDir + L"\\*").c_str(), &fd);
    if (find == INVALID_HANDLE_VALUE) {
        err = L"读取 OnnxRuntimeEngine 目录失败";
        return false;
    }

    bool ok = true;
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;

        std::wstring name = fd.cFileName;
        std::wstring destName;
        if (EndsWith(name, L".dll.bin")) {
            destName = name.substr(0, name.size() - 4); // 兼容旧包：xxx.dll.bin -> xxx.dll
        } else if (EndsWith(name, L".bin")) {
            destName = name.substr(0, name.size() - 4) + L".dll"; // xxx.bin -> xxx.dll
        } else {
            destName = name;
        }
        const std::wstring src = JoinPath(sourceDir, name);
        const std::wstring dst = JoinPath(candidate, destName);

        DeleteFileW(dst.c_str());
        if (!CreateHardLinkW(dst.c_str(), src.c_str(), nullptr)) {
            if (!CopyFileW(src.c_str(), dst.c_str(), TRUE)) {
                err = L"准备运行时文件失败: " + destName +
                      L"（错误 " + std::to_wstring(GetLastError()) + L"）";
                ok = false;
                break;
            }
        }
    } while (FindNextFileW(find, &fd));
    FindClose(find);

    if (!ok) return false;
    runtimeDir = candidate;
    LogLine("bundled: runtime prepared at %s", WideToUtf8(runtimeDir).c_str());
    return true;
}

static int FindFreePort() {
    WSADATA wsa{};
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return 18767;

    int result = 0;
    // 先用固定区间，方便看日志；都被占用时退回到系统临时端口。
    for (int p = 18767; p <= 18820; ++p) {
        SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (s == INVALID_SOCKET) continue;

        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = htons((u_short)p);
        if (bind(s, (sockaddr*)&addr, sizeof(addr)) == 0) {
            result = p;
            closesocket(s);
            break;
        }
        closesocket(s);
    }

    if (!result) {
        SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (s != INVALID_SOCKET) {
            sockaddr_in addr{};
            addr.sin_family = AF_INET;
            addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            addr.sin_port = 0;
            if (bind(s, (sockaddr*)&addr, sizeof(addr)) == 0) {
                int len = sizeof(addr);
                if (getsockname(s, (sockaddr*)&addr, &len) == 0) {
                    result = (int)ntohs(addr.sin_port);
                }
            }
            closesocket(s);
        }
    }

    WSACleanup();
    return result;
}

bool IsBundledServerRunning(const BundledServer& srv) {
    if (!srv.process) return false;
    return WaitForSingleObject(srv.process, 0) == WAIT_TIMEOUT;
}

void StopBundledServer(BundledServer& srv) {
    if (srv.process) {
        TerminateProcess(srv.process, 0);
        WaitForSingleObject(srv.process, 3000);
        CloseHandle(srv.process);
        srv.process = nullptr;
    }
    if (srv.job) {
        // 如果进程还没退干净，关掉 Job 会把整棵子进程一起收掉。
        CloseHandle(srv.job);
        srv.job = nullptr;
    }
    srv.pid = 0;
    srv.port = 0;
}

bool StartBundledServer(const std::wstring& dllDir, BundledServer& srv,
                        Ben3Config& cfg, std::wstring& err) {
    err.clear();
    StopBundledServer(srv);

    if (dllDir.empty()) {
        err = L"插件 DLL 目录为空";
        return false;
    }

    std::wstring serverDir;
    if (!PrepareRuntime(dllDir, serverDir, err)) {
        return false;
    }
    const std::wstring serverExe = JoinPath(serverDir, L"Lilith-OnnxRuntimeEngine-Server.exe");
    const std::wstring modelPath = JoinPath(JoinPath(dllDir, L"model"), L"ben3_fp32_opt.onnx");

    if (GetFileAttributesW(serverExe.c_str()) == INVALID_FILE_ATTRIBUTES) {
        err = L"缺少 OnnxRuntimeEngine\\Lilith-OnnxRuntimeEngine-Server.exe";
        LogLine("bundled: server exe missing: %s", WideToUtf8(serverExe).c_str());
        return false;
    }
    if (GetFileAttributesW(modelPath.c_str()) == INVALID_FILE_ATTRIBUTES) {
        err = L"缺少 model\\ben3_fp32_opt.onnx";
        LogLine("bundled: model missing: %s", WideToUtf8(modelPath).c_str());
        return false;
    }

    int port = FindFreePort();
    if (port <= 0) {
        err = L"找不到可用端口";
        return false;
    }

    std::wstring cmd = L"\"" + serverExe + L"\" --port " + std::to_wstring(port);
    std::vector<wchar_t> cmdLine(cmd.begin(), cmd.end());
    cmdLine.push_back(L'\0');

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;

    PROCESS_INFORMATION pi{};
    HANDLE job = CreateJobObjectW(nullptr, nullptr);
    if (job) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION info{};
        info.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        SetInformationJobObject(job, JobObjectExtendedLimitInformation, &info, sizeof(info));
    }

    // 先挂起创建，放进 Job 后再恢复，避免 CSP 崩溃时留下孤儿进程。
    BOOL ok = CreateProcessW(serverExe.c_str(), cmdLine.data(), nullptr, nullptr, FALSE,
                             CREATE_SUSPENDED | CREATE_NO_WINDOW, nullptr, serverDir.c_str(),
                             &si, &pi);
    if (!ok) {
        if (job) CloseHandle(job);
        err = L"启动 OnnxRuntimeEngine 失败（错误 " + std::to_wstring(GetLastError()) + L"）";
        LogLine("bundled: CreateProcess failed: %s", WideToUtf8(err).c_str());
        return false;
    }

    if (job) {
        if (!AssignProcessToJobObject(job, pi.hProcess)) {
            LogLine("bundled: AssignProcessToJobObject failed (error %lu), fallback to process handle",
                    GetLastError());
            CloseHandle(job);
            job = nullptr;
        }
    }

    if (ResumeThread(pi.hThread) == (DWORD)-1) {
        err = L"恢复 OnnxRuntimeEngine 进程失败";
        TerminateProcess(pi.hProcess, 0);
        WaitForSingleObject(pi.hProcess, 3000);
        CloseHandle(pi.hProcess);
        CloseHandle(pi.hThread);
        if (job) CloseHandle(job);
        return false;
    }
    CloseHandle(pi.hThread);

    srv.job = job;
    srv.process = pi.hProcess;
    srv.pid = pi.dwProcessId;
    srv.port = port;

    cfg.host = L"127.0.0.1";
    cfg.port = port;
    cfg.modelPath = modelPath;
    cfg.modelPathBase = L"plugin";
    cfg.modelBaseDir.clear();

    LogLine("bundled: started server pid=%lu port=%d exe=%s",
            (unsigned long)pi.dwProcessId, port, WideToUtf8(serverExe).c_str());

    const DWORD start = GetTickCount();
    while (GetTickCount() - start < 30000) {
        if (!IsBundledServerRunning(srv)) {
            DWORD exitCode = 0;
            GetExitCodeProcess(srv.process, &exitCode);
            err = L"OnnxRuntimeEngine 启动后退出（退出码 " + std::to_wstring(exitCode) + L"）";
            LogLine("bundled: server exited during startup, code=%lu", (unsigned long)exitCode);
            StopBundledServer(srv);
            return false;
        }

        std::wstring healthErr;
        if (Ben3Health(cfg, 1000, healthErr)) {
            LogLine("bundled: server ready in %lu ms", (unsigned long)(GetTickCount() - start));
            return true;
        }
        Sleep(250);
    }

    err = L"OnnxRuntimeEngine 启动超时（30 秒）";
    LogLine("bundled: server startup timeout");
    StopBundledServer(srv);
    return false;
}
