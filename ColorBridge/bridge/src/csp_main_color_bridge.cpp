// csp_main_color_bridge —— 注入式主色读写桥
// 目标：CLIP STUDIO PAINT EX 5.1.1.0 x64
// 通道：命名管道 \\.\pipe\CSPMainColorBridgeV4，JSON Lines
// 日志：与 DLL 同目录的 csp_main_color_bridge.log
#define WIN32_LEAN_AND_MEAN
#define _CRT_SECURE_NO_WARNINGS
#include <windows.h>
#include <stdio.h>
#include <stdint.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

static const wchar_t* PIPE_NAME = L"\\\\.\\pipe\\CSPMainColorBridgeV4";
static const int PIPE_SERVER_THREADS = 3;

// 仅对 5.1.1.0 x64 验证过的模块内偏移
static const uintptr_t MODEL_VTABLE_RVA = 0x459D058;
static const uintptr_t READ_RGB_RVA = 0x1BFE280;
static const uintptr_t SET_RGB_RVA = 0x1C00B40;

static uintptr_t g_base;
static uintptr_t g_model;
static bool g_supported_build;
static FILE* g_log;
static CRITICAL_SECTION g_model_lock;
static CRITICAL_SECTION g_log_lock;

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

static void OpenLog(HINSTANCE instance) {
    wchar_t path[MAX_PATH] = {};
    if (!GetModuleFileNameW(instance, path, MAX_PATH)) return;
    wchar_t* dot = wcsrchr(path, L'.');
    if (!dot) return;
    wcscpy_s(dot, MAX_PATH - static_cast<size_t>(dot - path), L".log");
    g_log = _wfopen(path, L"w");
}

static bool IsReadableProtection(DWORD protection) {
    protection &= 0xFF;
    return protection == PAGE_READONLY || protection == PAGE_READWRITE ||
           protection == PAGE_WRITECOPY || protection == PAGE_EXECUTE_READ ||
           protection == PAGE_EXECUTE_READWRITE || protection == PAGE_EXECUTE_WRITECOPY;
}

// 扫描已提交内存，找到 vtable 匹配且 +0x58/+0x70 布局自洽的 PWColorSelectionModel 实例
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
                uint32_t index = *reinterpret_cast<volatile uint32_t*>(candidate + 0x70);
                uintptr_t saver_array = *reinterpret_cast<volatile uintptr_t*>(candidate + 0x58);
                if (index <= 1 && saver_array) return candidate;
            } __except (EXCEPTION_EXECUTE_HANDLER) {
            }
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
    uintptr_t first_vtable_method = g_base + 0x1BFF650;
    return HasBytes(first_vtable_method, model_vtable_signature, sizeof(model_vtable_signature)) &&
        HasBytes(g_base + READ_RGB_RVA, read_rgb_signature, sizeof(read_rgb_signature)) &&
        HasBytes(g_base + SET_RGB_RVA, set_rgb_signature, sizeof(set_rgb_signature));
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

    // 每个 32-bit 字里是重复的 16-bit 通道值（0..65535）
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

    // 类型 1 包装函数：构造 PWColorSaver 并提交到模型索引 0，由 CSP 自己触发重绘/通知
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
    if (!g_supported_build || !g_model) {
        strcpy_s(response, response_size, "{\"ok\":false,\"error\":\"unsupported CSP build or color model unavailable\"}\n");
        return;
    }

    EnterCriticalSection(&g_model_lock);
    bool ok = true;
    if (is_set) ok = SetMainRgb(red, green, blue);
    if (ok) ok = GetMainRgb(&red, &green, &blue);
    if (ok) {
        sprintf_s(response, response_size,
            "{\"ok\":true,\"rgb\":[%u,%u,%u]}\n", red, green, blue);
        Log("%s -> %s", is_set ? "set" : "get", response);
    } else {
        strcpy_s(response, response_size, "{\"ok\":false,\"error\":\"CSP color model unavailable\"}\n");
        Log("request failed: model unavailable\n");
    }
    LeaveCriticalSection(&g_model_lock);
}

static DWORD WINAPI PipeServer(LPVOID) {
    for (;;) {
        HANDLE pipe = CreateNamedPipeW(PIPE_NAME, PIPE_ACCESS_DUPLEX,
            PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT, PIPE_UNLIMITED_INSTANCES,
            4096, 4096, 0, nullptr);
        if (pipe == INVALID_HANDLE_VALUE) {
            Log("CreateNamedPipe failed error=%lu\n", GetLastError());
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

static DWORD WINAPI Initialize(LPVOID) {
    g_base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    g_supported_build = IsSupportedBuild();
    if (g_supported_build) g_model = FindMainColorModel();
    Log("started pid=%lu base=%p supported-build=%u model=%p\n",
        GetCurrentProcessId(), reinterpret_cast<void*>(g_base),
        g_supported_build ? 1u : 0u, reinterpret_cast<void*>(g_model));

    for (int i = 0; i < PIPE_SERVER_THREADS; ++i) {
        HANDLE worker = CreateThread(nullptr, 0, PipeServer, nullptr, 0, nullptr);
        if (worker) CloseHandle(worker);
    }
    return 0;
}

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(instance);
        InitializeCriticalSection(&g_model_lock);
        InitializeCriticalSection(&g_log_lock);
        OpenLog(instance);
        HANDLE worker = CreateThread(nullptr, 0, Initialize, nullptr, 0, nullptr);
        if (worker) CloseHandle(worker);
    }
    return TRUE;
}
