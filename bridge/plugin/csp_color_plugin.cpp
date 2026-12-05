// CSPColorBridge —— 放进 PlugIn\PAINT 的常驻插件 DLL
// 不让 CSP 注册滤镜：TriglavPluginCall 对 0x101 返回失败，CSP 跳过注册但 DLL 保持加载。
// 必须在同一目录放 csp_color_plugin.rc（版本资源 5.1.2.0 / CELSYS），否则过不了插件校验。
// 对外提供与注入版相同的命名管道 \\.\pipe\CSPMainColorBridgeV4（JSON Lines）。
#define WIN32_LEAN_AND_MEAN
#define _CRT_SECURE_NO_WARNINGS
#include <windows.h>
#include <stdio.h>
#include <stdint.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <shlobj.h>
#include <cwchar>
#pragma comment(lib, "shell32.lib")

static const wchar_t* PIPE_NAME = L"\\\\.\\pipe\\CSPMainColorBridgeV4";
static const int PIPE_SERVER_THREADS = 3;

// 仅对 5.1.1.0 x64 验证过的模块内偏移
static const uintptr_t MODEL_VTABLE_RVA = 0x459D058;
static const uintptr_t READ_RGB_RVA = 0x1BFE280;
static const uintptr_t SET_RGB_RVA = 0x1C00B40;

static uintptr_t g_base;
static uintptr_t g_image_end;
static uintptr_t g_model;
static HINSTANCE g_instance;
static bool g_supported_build;
static bool g_refuse_init = false;
static FILE* g_log;
static CRITICAL_SECTION g_model_lock;
static CRITICAL_SECTION g_log_lock;
static DWORD g_last_scan_tick;

static void Log(const char* format, ...) {
    if (!g_log) return;
    EnterCriticalSection(&g_log_lock);
    va_list args;
    va_start(args, format);
    vfprintf(g_log, format, args);
    va_end(args);
    fflush(g_log);
    LeaveCriticalSection(&g_log_lock);
}

// 日志放 %LOCALAPPDATA%，不在 CSP 安装目录里写任何东西
static void OpenLog() {
    wchar_t dir[MAX_PATH] = {};
    if (FAILED(SHGetFolderPathW(nullptr, CSIDL_LOCAL_APPDATA, nullptr, 0, dir))) return;
    wcscat_s(dir, L"\\CSPColorBridge");
    CreateDirectoryW(dir, nullptr);
    wcscat_s(dir, L"\\csp_color_plugin.log");
    g_log = _wfopen(dir, L"a");
    if (g_log) Log("\n==== log open pid=%lu ====\n", GetCurrentProcessId());
}

static bool IsReadableProtection(DWORD protection) {
    protection &= 0xFF;
    return protection == PAGE_READONLY || protection == PAGE_READWRITE ||
           protection == PAGE_WRITECOPY || protection == PAGE_EXECUTE_READ ||
           protection == PAGE_EXECUTE_READWRITE || protection == PAGE_EXECUTE_WRITECOPY;
}

// 候选校验：模型自身 vtable 正确、索引合法、saver 数组首 8 字节是模块内 vtable
// （栈上的临时数据可能碰巧命中前两项，第三项能把它滤掉）
static bool ValidateModelCand(uintptr_t model) {
    __try {
        if (*reinterpret_cast<uintptr_t*>(model) != g_base + MODEL_VTABLE_RVA) return false;
        uint32_t index = *reinterpret_cast<volatile uint32_t*>(model + 0x70);
        if (index > 1) return false;
        uintptr_t array = *reinterpret_cast<volatile uintptr_t*>(model + 0x58);
        if (!array || (array & 7)) return false;
        if (array < 0x10000 || array >= 0x7FFFFFFF0000ull) return false;
        uintptr_t saver_vtable = *reinterpret_cast<volatile uintptr_t*>(array);
        return saver_vtable >= g_base && saver_vtable < g_image_end;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

static uintptr_t FindMainColorModel() {
    SYSTEM_INFO system_info = {};
    GetSystemInfo(&system_info);
    uintptr_t address = reinterpret_cast<uintptr_t>(system_info.lpMinimumApplicationAddress);
    uintptr_t maximum = reinterpret_cast<uintptr_t>(system_info.lpMaximumApplicationAddress);
    MEMORY_BASIC_INFORMATION region = {};
    const uintptr_t expected_vtable = g_base + MODEL_VTABLE_RVA;

    while (address < maximum) {
        if (!VirtualQuery(reinterpret_cast<void*>(address), &region, sizeof(region))) break;
        uintptr_t begin = reinterpret_cast<uintptr_t>(region.BaseAddress);
        uintptr_t end = begin + region.RegionSize;
        address = end;

        if (region.State != MEM_COMMIT || (region.Protect & (PAGE_NOACCESS | PAGE_GUARD)) ||
            !IsReadableProtection(region.Protect) || region.RegionSize < 0x80) continue;

        for (uintptr_t candidate = (begin + 7) & ~uintptr_t(7);
             candidate + 0x80 <= end; candidate += sizeof(uintptr_t)) {
            __try {
                if (*reinterpret_cast<uintptr_t*>(candidate) != expected_vtable) continue;
            } __except (EXCEPTION_EXECUTE_HANDLER) {
                continue;
            }
            if (ValidateModelCand(candidate)) return candidate;
        }
    }
    return 0;
}

static bool HasBytes(uintptr_t address, const uint8_t* expected, size_t count) {
    __try {
        return memcmp(reinterpret_cast<const void*>(address), expected, count) == 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

static bool IsSupportedBuild() {
    static const uint8_t model_vtable_signature[] = { 0x40, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8D };
    static const uint8_t read_rgb_signature[] = { 0x48, 0x89, 0x5C, 0x24, 0x18, 0x56 };
    static const uint8_t set_rgb_signature[] = { 0x83, 0xFA, 0x01, 0x0F, 0x87 };
    return HasBytes(g_base + 0x1BFF650, model_vtable_signature, sizeof(model_vtable_signature)) &&
        HasBytes(g_base + READ_RGB_RVA, read_rgb_signature, sizeof(read_rgb_signature)) &&
        HasBytes(g_base + SET_RGB_RVA, set_rgb_signature, sizeof(set_rgb_signature));
}

// CSP 启动早期颜色模型还不存在：第一次请求时才扫描；扫描无果后 3 秒内不重复扫描
static bool EnsureModel() {
    if (g_model) {
        if (ValidateModelCand(g_model)) return true;
        g_model = 0;
        Log("model became invalid, rescan\n");
    }
    DWORD now = GetTickCount();
    if (g_last_scan_tick && now - g_last_scan_tick < 3000) return false;
    g_last_scan_tick = now;
    uintptr_t found = FindMainColorModel();
    if (found) {
        g_model = found;
        Log("model located at %p\n", reinterpret_cast<void*>(found));
    } else {
        Log("model not found yet\n");
    }
    return g_model != 0;
}

static bool GetModelState(uintptr_t* saver_array, uint32_t* selected_index) {
    if (!g_model) return false;
    __try {
        if (*reinterpret_cast<volatile uintptr_t*>(g_model) != g_base + MODEL_VTABLE_RVA)
            return false;
        uint32_t index = *reinterpret_cast<volatile uint32_t*>(g_model + 0x70);
        uintptr_t array = *reinterpret_cast<volatile uintptr_t*>(g_model + 0x58);
        if (index > 1 || !array) return false;
        *saver_array = array;
        *selected_index = index;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

static bool GetMainRgb(uint8_t* red, uint8_t* green, uint8_t* blue) {
    uintptr_t saver_array = 0;
    uint32_t selected_index = 0;
    if (!GetModelState(&saver_array, &selected_index)) return false;
    uint8_t value[12] = {};
    using ReadRgb = void(__fastcall*)(void*, void*);
    __try {
        reinterpret_cast<ReadRgb>(g_base + READ_RGB_RVA)(reinterpret_cast<void*>(saver_array), value);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }

    uint32_t channels[3] = {};
    memcpy(channels, value, sizeof(channels));
    uint16_t normalized[3] = {
        static_cast<uint16_t>(channels[0]),
        static_cast<uint16_t>(channels[1]),
        static_cast<uint16_t>(channels[2]),
    };
    *red = static_cast<uint8_t>((normalized[0] * 255u + 32767u) / 65535u);
    *green = static_cast<uint8_t>((normalized[1] * 255u + 32767u) / 65535u);
    *blue = static_cast<uint8_t>((normalized[2] * 255u + 32767u) / 65535u);
    return true;
}

static bool SetMainRgb(uint8_t red, uint8_t green, uint8_t blue) {
    uintptr_t saver_array = 0;
    uint32_t current_index = 0;
    if (!GetModelState(&saver_array, &current_index) || !saver_array) return false;
    const uint8_t bytes[3] = { red, green, blue };
    uint32_t color_input[3] = {};
    for (int channel = 0; channel < 3; ++channel) {
        uint32_t replicated_u16 = static_cast<uint32_t>(bytes[channel]) * 0x0101u;
        color_input[channel] = replicated_u16 | (replicated_u16 << 16);
    }

    using SetRgb = void(__fastcall*)(void*, uint32_t, void*, uint32_t, uint32_t);
    __try {
        reinterpret_cast<SetRgb>(g_base + SET_RGB_RVA)(
            reinterpret_cast<void*>(g_model), 0, color_input, 0, 0);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    return true;
}

static bool ParseRequest(const char* request, uint8_t* red, uint8_t* green, uint8_t* blue,
                         bool* is_set, bool* is_ping) {
    const char* operation = strstr(request, "\"op\"");
    if (!operation) return false;
    *is_ping = strstr(operation, "\"ping\"") != nullptr;
    if (*is_ping) return true;

    const char* get = strstr(operation, "\"get\"");
    const char* set = strstr(operation, "\"set\"");
    if (get && (!set || get < set)) {
        *is_set = false;
        return true;
    }
    if (!set) return false;
    const char* rgb = strstr(set, "\"rgb\"");
    if (!rgb) return false;
    const char* cursor = strchr(rgb, '[');
    if (!cursor) return false;
    char* end = nullptr;
    long values[3] = {};
    for (int i = 0; i < 3; ++i) {
        ++cursor;
        while (*cursor == ' ' || *cursor == '\t' || *cursor == '\r' || *cursor == '\n' || *cursor == ',') ++cursor;
        values[i] = strtol(cursor, &end, 10);
        if (end == cursor || values[i] < 0 || values[i] > 255) return false;
        cursor = end;
    }
    *red = static_cast<uint8_t>(values[0]);
    *green = static_cast<uint8_t>(values[1]);
    *blue = static_cast<uint8_t>(values[2]);
    *is_set = true;
    return true;
}

static void MakeResponse(const char* request, char* response, size_t response_size) {
    uint8_t red = 0, green = 0, blue = 0;
    bool is_set = false, is_ping = false;
    if (!ParseRequest(request, &red, &green, &blue, &is_set, &is_ping)) {
        strcpy_s(response, response_size, "{\"ok\":false,\"error\":\"invalid request\"}\n");
        return;
    }
    if (is_ping) {
        strcpy_s(response, response_size, "{\"ok\":true,\"pong\":true}\n");
        return;
    }

    EnterCriticalSection(&g_model_lock);
    bool ok = g_supported_build && EnsureModel();
    if (ok && is_set) ok = SetMainRgb(red, green, blue);
    if (ok) ok = GetMainRgb(&red, &green, &blue);
    if (ok) {
        sprintf_s(response, response_size,
            "{\"ok\":true,\"rgb\":[%u,%u,%u]}\n", red, green, blue);
        Log("%s -> %s", is_set ? "set" : "get", response);
    } else if (!g_supported_build) {
        strcpy_s(response, response_size, "{\"ok\":false,\"error\":\"unsupported CSP build\"}\n");
    } else {
        strcpy_s(response, response_size, "{\"ok\":false,\"error\":\"color model not ready\"}\n");
    }
    LeaveCriticalSection(&g_model_lock);
}

static DWORD WINAPI PipeServer(LPVOID) {
    for (;;) {
        HANDLE pipe = CreateNamedPipeW(PIPE_NAME, PIPE_ACCESS_DUPLEX,
            PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT, PIPE_UNLIMITED_INSTANCES,
            4096, 4096, 0, nullptr);
        if (pipe == INVALID_HANDLE_VALUE) {
            Sleep(1000);
            continue;
        }

        BOOL connected = ConnectNamedPipe(pipe, nullptr);
        if (!connected && GetLastError() != ERROR_PIPE_CONNECTED) {
            CloseHandle(pipe);
            continue;
        }

        char request[4096] = {};
        char response[4096] = {};
        DWORD used = 0;
        char byte = 0;
        while (ReadFile(pipe, &byte, 1, &used, nullptr) && used == 1) {
            if (byte == '\n') {
                request[sizeof(request) - 1] = 0;
                MakeResponse(request, response, sizeof(response));
                DWORD written = 0;
                WriteFile(pipe, response, static_cast<DWORD>(strlen(response)), &written, nullptr);
                memset(request, 0, sizeof(request));
                memset(response, 0, sizeof(response));
                continue;
            }
            size_t length = strlen(request);
            if (length + 1 < sizeof(request)) {
                request[length] = byte;
                request[length + 1] = 0;
            }
        }
        FlushFileBuffers(pipe);
        DisconnectNamedPipe(pipe);
        CloseHandle(pipe);
    }
}

static DWORD WINAPI StartServers(LPVOID) {
    // 放在这里而不是 DllMain：避免在 loader lock 下调用 shell API
    OpenLog();
    wchar_t module_path[MAX_PATH] = {};
    GetModuleFileNameW(g_instance, module_path, MAX_PATH);
    Log("plugin loaded module=%ls pid=%lu base=%p build-check=%u\n", module_path,
        GetCurrentProcessId(), reinterpret_cast<void*>(g_base), g_supported_build ? 1u : 0u);
    for (int i = 0; i < PIPE_SERVER_THREADS; ++i) {
        HANDLE worker = CreateThread(nullptr, 0, PipeServer, nullptr, 0, nullptr);
        if (worker) CloseHandle(worker);
    }
    return 0;
}

// 与正版插件同签名：RCX=&status, RDX=&instance, R8D=command, R9=host services
// 0x101=创建实例：正版插件在这里向宿主上报接口版本，失败时写 *status=-1，
//       CSP 收到 -1 就弹“只有 PAINT 的最新版才能使用下列文件名的插件”。
//       我们默认按“成功”返回（分配一个不透明实例），避免该提示；
//       旁边放 CSPColorBridge.refuse_init 文件可退回旧的“拒绝初始化”行为（应急）。
// 0x102=销毁实例
extern "C" __declspec(dllexport) int TriglavPluginCall(int* status, void** instance,
                                                      unsigned int command, void* host) {
    static volatile LONG calls = 0;
    LONG n = InterlockedIncrement(&calls);
    if (n <= 50) {
        Log("TriglavPluginCall #%ld cmd=0x%X status=%p instance=%p host=%p\n", n, command,
            reinterpret_cast<void*>(status), reinterpret_cast<void*>(instance), host);
    }
    if (command == 0x101) {
        if (g_refuse_init) {
            if (status) *status = -1;
            if (instance) *instance = nullptr;
            return 0;
        }
        void* state = calloc(1, 0x40);
        if (!state) {
            if (status) *status = -1;
            if (instance) *instance = nullptr;
            return 0;
        }
        if (instance) *instance = state;
        if (status) *status = 0;
        Log("init accepted, instance=%p\n", state);
        return 0;
    }
    if (command == 0x102) {
        if (instance && *instance) free(*instance);
        if (instance) *instance = nullptr;
        if (status) *status = 0;
        return 0;
    }
    // 其余命令（0x201 注册滤镜等）：不注册任何滤镜，按成功返回
    if (status) *status = 0;
    return 0;
}

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(instance);
        g_instance = instance;
        {
            // 应急开关：插件目录里放 CSPColorBridge.refuse_init 即退回旧的“拒绝初始化”行为
            wchar_t path[MAX_PATH] = {};
            if (GetModuleFileNameW(instance, path, MAX_PATH)) {
                wchar_t* slash = wcsrchr(path, L'\\');
                if (slash) {
                    wcscpy_s(slash + 1, MAX_PATH - (slash + 1 - path), L"CSPColorBridge.refuse_init");
                    g_refuse_init = GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES;
                }
            }
        }
        InitializeCriticalSection(&g_model_lock);
        InitializeCriticalSection(&g_log_lock);
        g_base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
        __try {
            uint32_t pe = *reinterpret_cast<uint32_t*>(g_base + 0x3C);
            uint32_t image_size = *reinterpret_cast<uint32_t*>(g_base + pe + 0x50);
            g_image_end = g_base + image_size;
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            g_image_end = g_base + 0x4000000;
        }

        // 防止宿主在用完插件后 FreeLibrary，导致管道线程的代码被卸载
        HMODULE pinned = nullptr;
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                           reinterpret_cast<LPCWSTR>(&TriglavPluginCall), &pinned);

        g_supported_build = IsSupportedBuild();

        HANDLE worker = CreateThread(nullptr, 0, StartServers, nullptr, 0, nullptr);
        if (worker) CloseHandle(worker);
    }
    return TRUE;
}
