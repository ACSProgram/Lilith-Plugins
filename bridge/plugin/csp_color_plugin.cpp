// CSPColorBridge —— 放进 PlugIn\PAINT 的常驻插件 DLL
// 不让 CSP 注册滤镜：TriglavPluginCall 对 0x101 返回成功实例，CSP 跳过滤镜注册但 DLL 保持加载。
// 必须在同一目录放 csp_color_plugin.rc（版本资源 5.1.2.0 / CELSYS），否则过不了插件校验。
// 对外提供命名管道 \\.\pipe\CSPMainColorBridgeV4（JSON Lines）。
//
// 2026-12-05 v6：
//   - 增加副色读写（saver 索引 1）、颜色历史读取（PWColorHistoryManager）。
//   - 数据竞争加固：所有 CSP 内部颜色调用都编组到 CSP UI 线程执行（子类化主窗口
//     WndProc + 注册窗口消息 + SendMessageTimeout），管道线程不再直接碰颜色模型。
//     不使用新的逆向信息，只使用 docs/reverse-engineering.md 已确认的 RVA。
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
#pragma comment(lib, "user32.lib")

static const wchar_t* PIPE_NAME = L"\\\\.\\pipe\\CSPMainColorBridgeV4";
static const int PIPE_SERVER_THREADS = 6;
static const int MAX_LIVE_CALLS = 64;

// 仅对 5.1.1.0 x64 验证过的模块内偏移
static const uintptr_t MODEL_VTABLE_RVA = 0x459D058;
static const uintptr_t READ_RGB_RVA = 0x1BFE280;
static const uintptr_t SET_RGB_RVA = 0x1C00B40;
static const uintptr_t HISTORY_MANAGER_VTABLE_RVA = 0x45A2098;
static const uintptr_t HISTORY_CONTAINER_VTABLE_RVA = 0x45A66E8;
static const uintptr_t COLOR_SET_ITEM_VTABLE_RVA = 0x45A6738;

static const uintptr_t SAVER_STRIDE = 0x60;
static const uint32_t MAX_HISTORY = 1000;
static const uint32_t DEFAULT_HISTORY_LIMIT = 32;
static const DWORD UI_CALL_TIMEOUT_MS = 500;

enum Op {
    OP_NONE = 0,
    OP_GET = 1,
    OP_SET = 2,
    OP_GET_SUB = 3,
    OP_SET_SUB = 4,
    OP_HISTORY = 5,
    OP_PING = 6,
    OP_STATUS = 7,
};

enum Err {
    ERR_OK = 0,
    ERR_INVALID = 1,
    ERR_UNSUPPORTED = 2,
    ERR_NOT_READY = 3,
    ERR_SUB_UNAVAILABLE = 4,
    ERR_HISTORY_UNAVAILABLE = 5,
    ERR_UI_UNAVAILABLE = 6,
    ERR_UI_TIMEOUT = 7,
};

enum CallState {
    STATE_PENDING = 0,
    STATE_RUNNING = 1,
    STATE_DONE = 2,
    STATE_ABANDONED = 3,
};

struct BridgeCall {
    int op;
    uint8_t red;
    uint8_t green;
    uint8_t blue;
    int limit;
    int ok;
    int error;
    int count;
    int active;
    int sub_ok;
    uint8_t rgb[3];
    uint8_t sub_rgb[3];
    uint8_t colors[MAX_HISTORY * 3];
    volatile LONG refs;
    volatile LONG state;
};

static uintptr_t g_base;
static uintptr_t g_image_end;
static uintptr_t g_model;
static uintptr_t g_history;
static HINSTANCE g_instance;
static bool g_supported_build;
static bool g_refuse_init = false;
static bool g_verbose = false;
static FILE* g_log;
static CRITICAL_SECTION g_model_lock;
static CRITICAL_SECTION g_history_lock;
static CRITICAL_SECTION g_log_lock;
static CRITICAL_SECTION g_ui_lock;
static CRITICAL_SECTION g_call_lock;
static DWORD g_last_scan_tick;
static DWORD g_last_history_scan_tick;

// 活着的调用登记表：窗口过程只认这里登记过的指针，外部进程往主窗口发同号
// 注册消息时不会解引用野指针。
static BridgeCall* g_live_calls[MAX_LIVE_CALLS];
static int g_live_count;

static HWND g_main_hwnd;
static WNDPROC g_main_orig_proc;
static UINT g_call_message;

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

// 高频日志会拖慢管道线程；默认只记生命周期和错误，放 CSPColorBridge.verbose 文件才记成功请求
static void LogSuccess(const char* format, ...) {
    if (!g_log || !g_verbose) return;
    EnterCriticalSection(&g_log_lock);
    va_list args;
    va_start(args, format);
    vfprintf(g_log, format, args);
    va_end(args);
    fflush(g_log);
    LeaveCriticalSection(&g_log_lock);
}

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

static bool IsModulePointer(uintptr_t value) {
    return value >= g_base && value < g_image_end && (value & 7) == 0;
}

// 候选校验：模型自身 vtable 正确、索引合法、saver 数组首 8 字节是模块内 vtable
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

// 历史管理器校验：manager vtable -> +0x18 容器 -> +0x70 begin / +0x78 end 指针数组
static bool ValidateHistoryCand(uintptr_t manager) {
    __try {
        if (*reinterpret_cast<uintptr_t*>(manager) != g_base + HISTORY_MANAGER_VTABLE_RVA)
            return false;
        uintptr_t container = *reinterpret_cast<volatile uintptr_t*>(manager + 0x18);
        if (!container || (container & 7)) return false;
        if (*reinterpret_cast<uintptr_t*>(container) != g_base + HISTORY_CONTAINER_VTABLE_RVA)
            return false;
        uintptr_t begin = *reinterpret_cast<volatile uintptr_t*>(container + 0x70);
        uintptr_t end = *reinterpret_cast<volatile uintptr_t*>(container + 0x78);
        if (end < begin) return false;
        uintptr_t bytes = end - begin;
        if (bytes > 0x10000 || (bytes & 0xF)) return false;
        if (begin && (begin & 7)) return false;
        if (begin == end) return true;
        uintptr_t item = *reinterpret_cast<volatile uintptr_t*>(begin);
        if (!item) return true;
        if ((item & 7) || item < 0x10000 || item >= 0x7FFFFFFF0000ull) return false;
        return *reinterpret_cast<uintptr_t*>(item) == g_base + COLOR_SET_ITEM_VTABLE_RVA;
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

static uintptr_t FindHistoryManager() {
    SYSTEM_INFO system_info = {};
    GetSystemInfo(&system_info);
    uintptr_t address = reinterpret_cast<uintptr_t>(system_info.lpMinimumApplicationAddress);
    uintptr_t maximum = reinterpret_cast<uintptr_t>(system_info.lpMaximumApplicationAddress);
    MEMORY_BASIC_INFORMATION region = {};
    const uintptr_t expected_vtable = g_base + HISTORY_MANAGER_VTABLE_RVA;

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
            if (ValidateHistoryCand(candidate)) return candidate;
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

static uintptr_t ModelSnapshot() {
    EnterCriticalSection(&g_model_lock);
    uintptr_t model = g_model;
    LeaveCriticalSection(&g_model_lock);
    return model;
}

static uintptr_t HistorySnapshot() {
    EnterCriticalSection(&g_history_lock);
    uintptr_t manager = g_history;
    LeaveCriticalSection(&g_history_lock);
    return manager;
}

// CSP 启动早期颜色模型还不存在：第一次请求时才扫描；扫描无果后 3 秒内不重复扫描
static bool EnsureModel() {
    uintptr_t cached = ModelSnapshot();
    if (cached) {
        if (ValidateModelCand(cached)) return true;
        EnterCriticalSection(&g_model_lock);
        if (g_model == cached) g_model = 0;
        LeaveCriticalSection(&g_model_lock);
        Log("model became invalid, rescan\n");
    }
    DWORD now = GetTickCount();
    if (g_last_scan_tick && now - g_last_scan_tick < 3000) return false;
    g_last_scan_tick = now;
    uintptr_t found = FindMainColorModel();
    EnterCriticalSection(&g_model_lock);
    g_model = found;
    LeaveCriticalSection(&g_model_lock);
    if (found) {
        Log("model located at %p\n", reinterpret_cast<void*>(found));
        return true;
    }
    Log("model not found yet\n");
    return false;
}

static bool EnsureHistory() {
    uintptr_t cached = HistorySnapshot();
    if (cached) {
        if (ValidateHistoryCand(cached)) return true;
        EnterCriticalSection(&g_history_lock);
        if (g_history == cached) g_history = 0;
        LeaveCriticalSection(&g_history_lock);
        Log("history became invalid, rescan\n");
    }
    DWORD now = GetTickCount();
    if (g_last_history_scan_tick && now - g_last_history_scan_tick < 3000) return false;
    g_last_history_scan_tick = now;
    uintptr_t found = FindHistoryManager();
    EnterCriticalSection(&g_history_lock);
    g_history = found;
    LeaveCriticalSection(&g_history_lock);
    if (found) {
        Log("history manager located at %p\n", reinterpret_cast<void*>(found));
        return true;
    }
    Log("history manager not found yet\n");
    return false;
}

static uint8_t DecodeChannel(uint32_t word) {
    uint32_t value = word & 0xFFFFu;
    return static_cast<uint8_t>((value * 255u + 32767u) / 65535u);
}

// 当前选中的槽：模型 +0x70，0 = 主色，1 = 副色
static bool ReadActiveIndex(uintptr_t model, uint32_t* active) {
    __try {
        uint32_t value = *reinterpret_cast<volatile uint32_t*>(model + 0x70);
        if (value > 1) return false;
        *active = value;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// 读取指定索引的 saver（0=主色，1=副色）
static bool ReadColorIndex(uintptr_t model, uint32_t index, uint8_t* red, uint8_t* green,
                           uint8_t* blue) {
    __try {
        if (*reinterpret_cast<uintptr_t*>(model) != g_base + MODEL_VTABLE_RVA) return false;
        uintptr_t array = *reinterpret_cast<volatile uintptr_t*>(model + 0x58);
        if (!array) return false;
        uintptr_t saver = array + index * SAVER_STRIDE;
        uintptr_t saver_vtable = *reinterpret_cast<volatile uintptr_t*>(saver);
        if (!IsModulePointer(saver_vtable)) return false;

        uint8_t value[12] = {};
        using ReadRgb = void(__fastcall*)(void*, void*);
        reinterpret_cast<ReadRgb>(g_base + READ_RGB_RVA)(reinterpret_cast<void*>(saver), value);
        uint32_t channels[3] = {};
        memcpy(channels, value, sizeof(channels));
        *red = DecodeChannel(channels[0]);
        *green = DecodeChannel(channels[1]);
        *blue = DecodeChannel(channels[2]);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// 写入指定索引；由 CSP 自己提交状态并通知（只有写入当前选中槽时才会通知界面）
static bool WriteColorIndex(uintptr_t model, uint32_t index, uint8_t red, uint8_t green,
                            uint8_t blue) {
    __try {
        if (*reinterpret_cast<uintptr_t*>(model) != g_base + MODEL_VTABLE_RVA) return false;
        uintptr_t array = *reinterpret_cast<volatile uintptr_t*>(model + 0x58);
        if (!array) return false;
        uintptr_t saver = array + index * SAVER_STRIDE;
        if (!IsModulePointer(*reinterpret_cast<volatile uintptr_t*>(saver))) return false;

        uint8_t bytes[3] = { red, green, blue };
        uint32_t color_input[3] = {};
        for (int channel = 0; channel < 3; ++channel) {
            uint32_t replicated = static_cast<uint32_t>(bytes[channel]) * 0x0101u;
            color_input[channel] = replicated | (replicated << 16);
        }
        using SetRgb = void(__fastcall*)(void*, uint32_t, void*, uint32_t, uint32_t);
        reinterpret_cast<SetRgb>(g_base + SET_RGB_RVA)(
            reinterpret_cast<void*>(model), index, color_input, 0, 0);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// 颜色历史：manager+0x18 -> 容器；容器 +0x70 begin、+0x78 end；每项 0x10 字节
static bool ReadHistory(uintptr_t manager, uint32_t limit, BridgeCall* call) {
    __try {
        if (*reinterpret_cast<uintptr_t*>(manager) != g_base + HISTORY_MANAGER_VTABLE_RVA)
            return false;
        uintptr_t container = *reinterpret_cast<volatile uintptr_t*>(manager + 0x18);
        if (!container || (container & 7)) return false;
        if (*reinterpret_cast<uintptr_t*>(container) != g_base + HISTORY_CONTAINER_VTABLE_RVA)
            return false;
        uintptr_t begin = *reinterpret_cast<volatile uintptr_t*>(container + 0x70);
        uintptr_t end = *reinterpret_cast<volatile uintptr_t*>(container + 0x78);
        if (!begin) {
            if (!end) {
                call->count = 0;
                return true;
            }
            return false;
        }
        if (end < begin) return false;
        uintptr_t total = (end - begin) / 0x10;
        if (total > 0x1000) total = 0x1000;
        if (limit > total) limit = static_cast<uint32_t>(total);

        uint32_t found = 0;
        for (uint32_t i = 0; i < limit; ++i) {
            uintptr_t item = *reinterpret_cast<volatile uintptr_t*>(begin + i * 0x10);
            if (!item || (item & 7) || item < 0x10000 || item >= 0x7FFFFFFF0000ull) break;
            if (*reinterpret_cast<uintptr_t*>(item) != g_base + COLOR_SET_ITEM_VTABLE_RVA) break;
            uint32_t r = *reinterpret_cast<volatile uint32_t*>(item + 0x08);
            uint32_t g = *reinterpret_cast<volatile uint32_t*>(item + 0x0C);
            uint32_t b = *reinterpret_cast<volatile uint32_t*>(item + 0x10);
            if (((r >> 16) != (r & 0xFFFF)) || ((g >> 16) != (g & 0xFFFF)) ||
                ((b >> 16) != (b & 0xFFFF))) break;
            call->colors[found * 3 + 0] = DecodeChannel(r);
            call->colors[found * 3 + 1] = DecodeChannel(g);
            call->colors[found * 3 + 2] = DecodeChannel(b);
            ++found;
        }
        call->count = static_cast<int>(found);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// 只在 CSP UI 线程执行：所有 CSP 内部颜色函数都从这里调用
static void ExecuteCallOnUi(BridgeCall* call) {
    call->ok = 0;
    call->error = ERR_NOT_READY;
    call->count = 0;
    if (!g_supported_build) {
        call->error = ERR_UNSUPPORTED;
        return;
    }

    if (call->op == OP_HISTORY) {
        uintptr_t manager = HistorySnapshot();
        if (!manager) {
            call->error = ERR_HISTORY_UNAVAILABLE;
            return;
        }
        uint32_t limit = static_cast<uint32_t>(call->limit);
        if (limit == 0) limit = DEFAULT_HISTORY_LIMIT;
        if (limit > MAX_HISTORY) limit = MAX_HISTORY;
        if (!ReadHistory(manager, limit, call)) {
            call->error = ERR_HISTORY_UNAVAILABLE;
            return;
        }
        call->ok = 1;
        call->error = ERR_OK;
        return;
    }

    uintptr_t model = ModelSnapshot();
    if (!model || !ValidateModelCand(model)) {
        call->error = ERR_NOT_READY;
        return;
    }

    // 状态查询：当前选中槽 + 主/副色值，不改动任何状态
    if (call->op == OP_STATUS) {
        uint8_t red = 0, green = 0, blue = 0;
        uint32_t active = 0;
        if (!ReadColorIndex(model, 0, &red, &green, &blue) ||
            !ReadActiveIndex(model, &active)) {
            call->error = ERR_NOT_READY;
            return;
        }
        call->active = static_cast<int>(active);
        call->rgb[0] = red;
        call->rgb[1] = green;
        call->rgb[2] = blue;
        call->sub_ok = ReadColorIndex(model, 1, &red, &green, &blue) ? 1 : 0;
        if (call->sub_ok) {
            call->sub_rgb[0] = red;
            call->sub_rgb[1] = green;
            call->sub_rgb[2] = blue;
        }
        call->ok = 1;
        call->error = ERR_OK;
        return;
    }

    uint32_t index = (call->op == OP_GET_SUB || call->op == OP_SET_SUB) ? 1u : 0u;
    if (call->op == OP_SET || call->op == OP_SET_SUB) {
        if (!WriteColorIndex(model, index, call->red, call->green, call->blue)) {
            call->error = (index == 1) ? ERR_SUB_UNAVAILABLE : ERR_NOT_READY;
            return;
        }
    }
    uint8_t red = 0, green = 0, blue = 0;
    if (!ReadColorIndex(model, index, &red, &green, &blue)) {
        call->error = (index == 1) ? ERR_SUB_UNAVAILABLE : ERR_NOT_READY;
        return;
    }
    call->rgb[0] = red;
    call->rgb[1] = green;
    call->rgb[2] = blue;
    call->ok = 1;
    call->error = ERR_OK;
}

static bool RegisterCall(BridgeCall* call) {
    bool ok = false;
    EnterCriticalSection(&g_call_lock);
    if (g_live_count < MAX_LIVE_CALLS) {
        g_live_calls[g_live_count++] = call;
        ok = true;
    }
    LeaveCriticalSection(&g_call_lock);
    return ok;
}

static void UnregisterCall(BridgeCall* call) {
    EnterCriticalSection(&g_call_lock);
    for (int i = 0; i < g_live_count; ++i) {
        if (g_live_calls[i] == call) {
            g_live_calls[i] = g_live_calls[--g_live_count];
            break;
        }
    }
    LeaveCriticalSection(&g_call_lock);
}

// 只比较指针，不解引用，外部伪造的消息在这里被挡掉
static bool IsLiveCall(const BridgeCall* call) {
    bool found = false;
    EnterCriticalSection(&g_call_lock);
    for (int i = 0; i < g_live_count; ++i) {
        if (g_live_calls[i] == call) {
            found = true;
            break;
        }
    }
    LeaveCriticalSection(&g_call_lock);
    return found;
}

static void ReleaseCall(BridgeCall* call) {
    if (InterlockedDecrement(&call->refs) == 0) {
        UnregisterCall(call);
        free(call);
    }
}

static BridgeCall* AllocCall() {
    BridgeCall* call = static_cast<BridgeCall*>(calloc(1, sizeof(BridgeCall)));
    if (!call) return nullptr;
    call->refs = 2;  // 调用方 + 窗口消息
    call->state = STATE_PENDING;
    if (!RegisterCall(call)) {
        free(call);
        return nullptr;
    }
    return call;
}

static LRESULT CALLBACK MainWndProcThunk(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
    if (g_call_message && message == g_call_message && lparam) {
        BridgeCall* call = reinterpret_cast<BridgeCall*>(lparam);
        if (IsLiveCall(call)) {
            if (InterlockedCompareExchange(&call->state, STATE_RUNNING, STATE_PENDING) ==
                STATE_PENDING) {
                ExecuteCallOnUi(call);
                InterlockedExchange(&call->state, STATE_DONE);
            }
            ReleaseCall(call);
        }
        return 0;
    }
    if (g_main_orig_proc) {
        return CallWindowProcW(g_main_orig_proc, hwnd, message, wparam, lparam);
    }
    return DefWindowProcW(hwnd, message, wparam, lparam);
}

struct WindowSearch {
    DWORD pid;
    HWND best;
    LONGLONG best_area;
};

static BOOL CALLBACK EnumMainWindowProc(HWND hwnd, LPARAM lparam) {
    WindowSearch* search = reinterpret_cast<WindowSearch*>(lparam);
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid != search->pid) return TRUE;
    if (!IsWindowVisible(hwnd)) return TRUE;
    if (GetWindow(hwnd, GW_OWNER) != nullptr) return TRUE;
    RECT rect = {};
    if (!GetWindowRect(hwnd, &rect)) return TRUE;
    LONGLONG area = static_cast<LONGLONG>(rect.right - rect.left) *
        static_cast<LONGLONG>(rect.bottom - rect.top);
    if (area > search->best_area) {
        search->best_area = area;
        search->best = hwnd;
    }
    return TRUE;
}

static HWND FindMainWindow() {
    WindowSearch search = {};
    search.pid = GetCurrentProcessId();
    EnumWindows(EnumMainWindowProc, reinterpret_cast<LPARAM>(&search));
    return search.best;
}

static bool EnsureUiHost() {
    EnterCriticalSection(&g_ui_lock);
    if (!g_call_message) {
        g_call_message = RegisterWindowMessageW(L"CSPColorBridge.Call.v1");
        if (!g_call_message) {
            LeaveCriticalSection(&g_ui_lock);
            Log("RegisterWindowMessage failed\n");
            return false;
        }
    }
    if (g_main_hwnd && IsWindow(g_main_hwnd) &&
        GetWindowLongPtrW(g_main_hwnd, GWLP_WNDPROC) == reinterpret_cast<LONG_PTR>(MainWndProcThunk)) {
        LeaveCriticalSection(&g_ui_lock);
        return true;
    }
    HWND hwnd = FindMainWindow();
    if (!hwnd) {
        LeaveCriticalSection(&g_ui_lock);
        Log("main window not found\n");
        return false;
    }
    LONG_PTR current = GetWindowLongPtrW(hwnd, GWLP_WNDPROC);
    if (current != reinterpret_cast<LONG_PTR>(MainWndProcThunk)) {
        LONG_PTR original = SetWindowLongPtrW(hwnd, GWLP_WNDPROC,
                                              reinterpret_cast<LONG_PTR>(MainWndProcThunk));
        if (!original) {
            LeaveCriticalSection(&g_ui_lock);
            Log("SetWindowLongPtr failed hwnd=%p error=%lu\n",
                reinterpret_cast<void*>(hwnd), GetLastError());
            return false;
        }
        g_main_orig_proc = reinterpret_cast<WNDPROC>(original);
        Log("ui host attached hwnd=%p tid=%lu\n", reinterpret_cast<void*>(hwnd),
            GetWindowThreadProcessId(hwnd, nullptr));
    }
    g_main_hwnd = hwnd;
    LeaveCriticalSection(&g_ui_lock);
    return true;
}

// 返回 true 表示结果可用；false 时 call->error 给出原因
static bool InvokeOnUiThread(BridgeCall* call, bool* timed_out) {
    *timed_out = false;
    if (!EnsureUiHost()) {
        call->error = ERR_UI_UNAVAILABLE;
        return false;
    }
    DWORD_PTR result = 0;
    LRESULT sent = SendMessageTimeoutW(g_main_hwnd, g_call_message, 0,
                                       reinterpret_cast<LPARAM>(call),
                                       SMTO_ABORTIFHUNG | SMTO_BLOCK,
                                       UI_CALL_TIMEOUT_MS, &result);
    if (sent == 0) {
        DWORD last_error = GetLastError();
        LONG previous = InterlockedCompareExchange(&call->state, STATE_ABANDONED, STATE_PENDING);
        if (previous == STATE_PENDING) {
            // 只有超时才代表消息还留在队列里、稍后会被窗口过程释放；其他错误消息没有入队
            if (last_error != ERROR_TIMEOUT) ReleaseCall(call);
            *timed_out = true;
            call->error = (last_error == ERROR_TIMEOUT) ? ERR_UI_TIMEOUT : ERR_UI_UNAVAILABLE;
            return false;
        }
        // UI 已经开始执行，结果未知
        *timed_out = true;
        call->error = ERR_UI_TIMEOUT;
        return false;
    }
    // SendMessage 返回但消息没被我们的窗口过程接住（子类化失效等），消息引用不会有人释放
    if (InterlockedCompareExchange(&call->state, STATE_DONE, STATE_DONE) != STATE_DONE) {
        InterlockedCompareExchange(&call->state, STATE_ABANDONED, STATE_PENDING);
        *timed_out = true;
        call->error = ERR_UI_UNAVAILABLE;
        ReleaseCall(call);
        return false;
    }
    return true;
}

static bool JsonString(const char* json, const char* key, char* out, size_t capacity) {
    const char* cursor = strstr(json, key);
    if (!cursor) return false;
    cursor += strlen(key);
    while (*cursor == ' ' || *cursor == '\t' || *cursor == '\r' || *cursor == '\n') ++cursor;
    if (*cursor != ':') return false;
    ++cursor;
    while (*cursor == ' ' || *cursor == '\t' || *cursor == '\r' || *cursor == '\n') ++cursor;
    if (*cursor != '"') return false;
    ++cursor;
    size_t used = 0;
    while (*cursor && *cursor != '"') {
        if (used + 1 < capacity) out[used++] = *cursor;
        ++cursor;
    }
    out[used] = 0;
    return *cursor == '"';
}

static bool ParseRgb(const char* json, uint8_t* red, uint8_t* green, uint8_t* blue) {
    const char* rgb = strstr(json, "\"rgb\"");
    if (!rgb) return false;
    const char* cursor = strchr(rgb, '[');
    if (!cursor) return false;
    long values[3] = {};
    for (int i = 0; i < 3; ++i) {
        ++cursor;
        while (*cursor == ' ' || *cursor == '\t' || *cursor == '\r' || *cursor == '\n' ||
               *cursor == ',') ++cursor;
        char* end = nullptr;
        values[i] = strtol(cursor, &end, 10);
        if (end == cursor || values[i] < 0 || values[i] > 255) return false;
        cursor = end;
    }
    *red = static_cast<uint8_t>(values[0]);
    *green = static_cast<uint8_t>(values[1]);
    *blue = static_cast<uint8_t>(values[2]);
    return true;
}

static int ParseLimit(const char* json) {
    const char* limit = strstr(json, "\"limit\"");
    if (!limit) return DEFAULT_HISTORY_LIMIT;
    const char* cursor = strchr(limit, ':');
    if (!cursor) return DEFAULT_HISTORY_LIMIT;
    ++cursor;
    while (*cursor == ' ' || *cursor == '\t' || *cursor == '\r' || *cursor == '\n') ++cursor;
    char* end = nullptr;
    long value = strtol(cursor, &end, 10);
    if (end == cursor) return DEFAULT_HISTORY_LIMIT;
    if (value < 1) value = 1;
    if (value > MAX_HISTORY) value = MAX_HISTORY;
    return static_cast<int>(value);
}

static bool ParseRequest(const char* request, int* op, uint8_t* red, uint8_t* green,
                         uint8_t* blue, int* limit) {
    char name[64] = {};
    if (!JsonString(request, "\"op\"", name, sizeof(name))) return false;
    *limit = DEFAULT_HISTORY_LIMIT;
    if (strcmp(name, "ping") == 0) {
        *op = OP_PING;
        return true;
    }
    if (strcmp(name, "get") == 0) {
        *op = OP_GET;
        return true;
    }
    if (strcmp(name, "get_sub") == 0) {
        *op = OP_GET_SUB;
        return true;
    }
    if (strcmp(name, "history") == 0) {
        *op = OP_HISTORY;
        *limit = ParseLimit(request);
        return true;
    }
    if (strcmp(name, "status") == 0) {
        *op = OP_STATUS;
        return true;
    }
    if (strcmp(name, "set") == 0) {
        *op = OP_SET;
        return ParseRgb(request, red, green, blue);
    }
    if (strcmp(name, "set_sub") == 0) {
        *op = OP_SET_SUB;
        return ParseRgb(request, red, green, blue);
    }
    return false;
}

static const char* OpName(int op) {
    switch (op) {
    case OP_GET: return "get";
    case OP_GET_SUB: return "get_sub";
    case OP_SET: return "set";
    case OP_SET_SUB: return "set_sub";
    case OP_HISTORY: return "history";
    case OP_STATUS: return "status";
    default: return "ping";
    }
}

static const char* ErrorText(int error) {
    switch (error) {
    case ERR_INVALID: return "invalid request";
    case ERR_UNSUPPORTED: return "unsupported CSP build";
    case ERR_NOT_READY: return "color model not ready";
    case ERR_SUB_UNAVAILABLE: return "sub color unavailable";
    case ERR_HISTORY_UNAVAILABLE: return "color history unavailable";
    case ERR_UI_UNAVAILABLE: return "ui thread unavailable";
    case ERR_UI_TIMEOUT: return "ui thread busy";
    default: return "internal error";
    }
}

static void MakeResponse(const char* request, char* response, size_t response_size) {
    int op = OP_NONE;
    uint8_t red = 0, green = 0, blue = 0;
    int limit = DEFAULT_HISTORY_LIMIT;
    if (!ParseRequest(request, &op, &red, &green, &blue, &limit)) {
        strcpy_s(response, response_size, "{\"ok\":false,\"error\":\"invalid request\"}\n");
        return;
    }
    if (op == OP_PING) {
        strcpy_s(response, response_size, "{\"ok\":true,\"pong\":true}\n");
        return;
    }
    if (!g_supported_build) {
        strcpy_s(response, response_size, "{\"ok\":false,\"error\":\"unsupported CSP build\"}\n");
        return;
    }
    if (op == OP_HISTORY) {
        if (!EnsureHistory()) {
            strcpy_s(response, response_size, "{\"ok\":false,\"error\":\"color history unavailable\"}\n");
            Log("history unavailable\n");
            return;
        }
    } else if (!EnsureModel()) {
        strcpy_s(response, response_size, "{\"ok\":false,\"error\":\"color model not ready\"}\n");
        return;
    }

    BridgeCall* call = AllocCall();
    if (!call) {
        strcpy_s(response, response_size, "{\"ok\":false,\"error\":\"out of memory\"}\n");
        return;
    }
    call->op = op;
    call->red = red;
    call->green = green;
    call->blue = blue;
    call->limit = limit;

    bool timed_out = false;
    bool invoked = InvokeOnUiThread(call, &timed_out);
    if (!invoked) {
        int error = call->error ? call->error : ERR_UI_UNAVAILABLE;
        sprintf_s(response, response_size, "{\"ok\":false,\"error\":\"%s\"}\n", ErrorText(error));
        Log("%s failed: %s\n", OpName(op), ErrorText(error));
        ReleaseCall(call);
        return;
    }

    if (!call->ok) {
        int error = call->error ? call->error : ERR_NOT_READY;
        sprintf_s(response, response_size, "{\"ok\":false,\"error\":\"%s\"}\n", ErrorText(error));
        Log("%s failed: %s\n", OpName(op), ErrorText(error));
    } else if (op == OP_HISTORY) {
        size_t used = 0;
        used += static_cast<size_t>(sprintf_s(response + used, response_size - used,
            "{\"ok\":true,\"colors\":["));
        for (int i = 0; i < call->count; ++i) {
            used += static_cast<size_t>(sprintf_s(response + used, response_size - used,
                "%s[%u,%u,%u]", (i == 0) ? "" : ",",
                static_cast<unsigned>(call->colors[i * 3 + 0]),
                static_cast<unsigned>(call->colors[i * 3 + 1]),
                static_cast<unsigned>(call->colors[i * 3 + 2])));
        }
        sprintf_s(response + used, response_size - used, "],\"count\":%d}\n", call->count);
        LogSuccess("history -> count=%d\n", call->count);
    } else if (op == OP_STATUS) {
        unsigned m0 = call->rgb[0], m1 = call->rgb[1], m2 = call->rgb[2];
        if (call->sub_ok) {
            sprintf_s(response, response_size,
                "{\"ok\":true,\"active\":%d,\"main\":[%u,%u,%u],\"sub\":[%u,%u,%u]}\n",
                call->active, m0, m1, m2,
                static_cast<unsigned>(call->sub_rgb[0]),
                static_cast<unsigned>(call->sub_rgb[1]),
                static_cast<unsigned>(call->sub_rgb[2]));
        } else {
            sprintf_s(response, response_size,
                "{\"ok\":true,\"active\":%d,\"main\":[%u,%u,%u],\"sub\":null}\n",
                call->active, m0, m1, m2);
        }
        LogSuccess("status -> %s", response);
    } else {
        sprintf_s(response, response_size, "{\"ok\":true,\"rgb\":[%u,%u,%u]}\n",
            static_cast<unsigned>(call->rgb[0]),
            static_cast<unsigned>(call->rgb[1]),
            static_cast<unsigned>(call->rgb[2]));
        LogSuccess("%s -> %s", (op == OP_SET || op == OP_SET_SUB) ? "set" : "get", response);
    }
    ReleaseCall(call);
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
        char response[32768] = {};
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
    if (status) *status = 0;
    return 0;
}

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(instance);
        g_instance = instance;
        {
            wchar_t path[MAX_PATH] = {};
            if (GetModuleFileNameW(instance, path, MAX_PATH)) {
                wchar_t* slash = wcsrchr(path, L'\\');
                if (slash) {
                    wcscpy_s(slash + 1, MAX_PATH - (slash + 1 - path), L"CSPColorBridge.refuse_init");
                    g_refuse_init = GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES;
                }
                if (GetModuleFileNameW(instance, path, MAX_PATH)) {
                    wchar_t* dot = wcsrchr(path, L'.');
                    if (dot) {
                        wcscpy_s(dot, MAX_PATH - static_cast<size_t>(dot - path),
                                 L".verbose");
                        g_verbose = GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES;
                    }
                }
            }
        }
        InitializeCriticalSection(&g_model_lock);
        InitializeCriticalSection(&g_history_lock);
        InitializeCriticalSection(&g_log_lock);
        InitializeCriticalSection(&g_ui_lock);
        InitializeCriticalSection(&g_call_lock);
        g_base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
        __try {
            uint32_t pe = *reinterpret_cast<uint32_t*>(g_base + 0x3C);
            uint32_t image_size = *reinterpret_cast<uint32_t*>(g_base + pe + 0x50);
            g_image_end = g_base + image_size;
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            g_image_end = g_base + 0x4000000;
        }

        HMODULE pinned = nullptr;
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                           reinterpret_cast<LPCWSTR>(&TriglavPluginCall), &pinned);

        g_supported_build = IsSupportedBuild();

        HANDLE worker = CreateThread(nullptr, 0, StartServers, nullptr, 0, nullptr);
        if (worker) CloseHandle(worker);
    }
    return TRUE;
}
