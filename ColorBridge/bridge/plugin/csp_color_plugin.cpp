// CSPColorBridge —— 放进 PlugIn\PAINT 的常驻插件 DLL
// 不让 CSP 注册滤镜：TriglavPluginCall 对 0x101 返回成功实例，CSP 跳过滤镜注册但 DLL 保持加载。
// 必须在同一目录放 csp_color_plugin.rc（版本资源，位号见 bridge/plugin/version.h），否则过不了插件校验。
// 对外提供命名管道 \\.\pipe\CSPMainColorBridgeV4（JSON Lines）。
//
// 2026-12-05 v6：
//   - 增加副色读写（saver 索引 1）、颜色历史读取（PWColorHistoryManager）。
//   - 数据竞争加固：所有 CSP 内部颜色调用都编组到 CSP UI 线程执行。不使用新的逆向信息，
//     只使用 docs/reverse-engineering.md 已确认的 RVA。
// 2026-12-05 v7：
//   - 新增事件通道 \\.\pipe\CSPColorBridgeEvents：外部程序可注册热键，命中时收到 JSON 事件。
//   - 键盘钩子用 WH_KEYBOARD_LL 装在本进程的消息循环线程上，回调里判断前台窗口是否属于本进程，
//     效果等价于"CSP 内热键"；没有绑定时不装钩子，插件加载后零行为。
//   - 修饰键精确匹配（绑定 S 不会被 Ctrl+S 触发）；允许单键；默认不吞键。
//   - 事件推送走重叠（异步）写 + 每客户端队列，一个不读的客户端不会拖住插件线程。
//   - 文本编辑态门控：PWEditBox / PWTextLayerEdit 的 ctor/dtor 上挂硬件执行断点维护实例计数。
// 2026-12-06 v8：
//   - UI 线程编组换掉旧的“子类化主窗口 WndProc + 注册消息 + SendMessageTimeout”。旧做法在
//     CSP 的窗口过程已被 comctl32 子类化链接管时会把插件过程变成链的终点，自我递归到栈溢出
//     （0xC00000FD，10 个 dump 确认）。现在改用装在该 UI 线程上的 WH_GETMESSAGE 钩子，
//     由 GetMessage/PeekMessage 触发执行；主窗口只用来定位线程，不改它的任何状态。
//   - 每个调用自带事件对象，PostThreadMessage/PostMessage(WM_NULL) 唤醒 UI 线程；
//     引用计数在锁内递减，超时后仍在执行的对象由钩子引用收尾，不会悬空。
// 2026-12-06 v9：
//   - 钩子改由常驻线程 UiHookOwnerThread 独占安装/重挂。SetWindowsHookEx 的钩子归安装它的
//     线程所有，安装线程一退出系统就撤掉（v8 把它装在创完管道线程就退出的 StartServers 上，
//     结果之后所有请求都 500 ms 超时）。其它线程只复用已挂好的钩子，需要时发请求等 owner 动手。
// 2026-12-06 v10：
//   - 挂载前自检“这条线程真的在抽消息”：两轮探针（60 ms → 等 200 ms → 300 ms），避免启动早期
//     因 UI 线程还没进消息循环而假阴性；候选窗口按面积排序、跳过最小化窗口，最多 6 个。
//   - 线程钩子的 hMod 按文档传 NULL；连续 3 次超时标记钩子失效，下一次请求触发重挂并自检。
//   - 排查用的诊断日志：hook entry #n / ui execute #n / timeout op=… 各自只记前几条。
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
#include "hotkey_parse.h"
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "user32.lib")

static const wchar_t* PIPE_NAME = L"\\\\.\\pipe\\CSPMainColorBridgeV4";
static const int PIPE_SERVER_THREADS = 6;
static const int MAX_LIVE_CALLS = 64;

// 仅对 5.1.1.0 x64 验证过的模块内偏移，与 docs/reverse-engineering.md 第 7 节 RVA 表一一对应
static const uintptr_t MODEL_VTABLE_RVA = 0x459D058;
static const uintptr_t MODEL_FIRST_METHOD_RVA = 0x1BFF650;  // 模型 vtable 首方法，签名校验用
static const uintptr_t READ_RGB_RVA = 0x1BFE280;
static const uintptr_t SET_RGB_RVA = 0x1C00B40;
static const uintptr_t HISTORY_MANAGER_VTABLE_RVA = 0x45A2098;
static const uintptr_t HISTORY_CONTAINER_VTABLE_RVA = 0x45A66E8;
static const uintptr_t COLOR_SET_ITEM_VTABLE_RVA = 0x45A6738;

// 文本编辑态门控用的两类编辑控件生命周期入口（reverse-engineering.md 第 15、16 条）
static const uintptr_t EDIT_BOX_CTOR_RVA = 0x1A4B4C0;           // PWEditBox 构造函数
static const uintptr_t EDIT_BOX_DTOR_RVA = 0x1A4B840;           // PWEditBox 删除析构
static const uintptr_t TEXT_LAYER_EDIT_CTOR_RVA = 0x24A99C0;    // PWTextLayerEdit 构造函数
static const uintptr_t TEXT_LAYER_EDIT_DTOR_RVA = 0x24AB0E0;    // PWTextLayerEdit 删除析构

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
    HANDLE done;            // UI 线程执行完置位（manual reset，晚到也不会丢）
    volatile LONG refs;     // 调用方 1 个 + 钩子取走时临时加的引用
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

// 活着的调用登记表：UI 线程的钩子只认这里登记过的指针，表项生命周期由引用计数管，
// 并且引用计数只在 g_call_lock 里增减，避免指针被并发释放。
static BridgeCall* g_live_calls[MAX_LIVE_CALLS];
static int g_live_count;

// UI 线程编组：不碰主窗口的 WndProc，只用一条装在该线程上的 WH_GETMESSAGE 钩子。
// 该窗口/proc 链由 CSP 和 comctl32 自己管理，插件只读地拿它当“线程定位器”。
static HWND g_ui_hwnd;
static DWORD g_ui_thread_id;
static HHOOK g_ui_hook;
static volatile LONG g_pending_calls;   // 已登记、等 UI 线程执行的调用数（快速路径闸门）
static volatile LONG g_ui_busy;         // UI 线程内部的重入保护
static volatile LONG g_hook_seen;       // 钩子被调用过的次数（装钩子后用它自检“这条线程真的在抽消息”）
static volatile LONG g_exec_seen;       // 在 UI 线程执行过的调用数（只用于前几条诊断日志）
static volatile LONG g_ui_fail_streak;  // 连续超时次数，用来判断钩子已失效并重挂
static volatile LONG g_ui_stale;        // 钩子疑似失效（线程换了/消息泵没了）
static volatile DWORD g_attach_fail_tick; // 上次挂载失败的时间（owner 写、各请求线程读），避免每个请求都去探一遍

// 钩子归“调用 SetWindowsHookEx 的那个线程”所有：那个线程一退出，系统就撤掉钩子。
// 所以挂载/重挂只在 UiHookOwnerThread 上做，其它线程发请求并等结果，绝不自己装。
static HANDLE g_ui_attach_wake;         // auto-reset，唤醒 owner 线程去挂载
static volatile LONG g_ui_attach_gen;   // 每次挂载尝试结束 +1，请求方靠它判断“这次尝试做完了”
static volatile LONG g_ui_owner_tid;    // owner 线程 id：只许它装钩子
static volatile LONG g_hook_attach_seen; // 本次挂载内钩子被调用次数（重挂后重新记几条诊断日志）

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
    return HasBytes(g_base + MODEL_FIRST_METHOD_RVA, model_vtable_signature,
                    sizeof(model_vtable_signature)) &&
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

// 引用计数在锁内递减：减到 0 时同时从登记表摘掉再释放。这样钩子在锁内扫描表时
// 看到的对象要么还活着（可以安全加引用），要么已经不在表里，不会有“正在释放”的中间态。
static void ReleaseCall(BridgeCall* call) {
    bool free_call = false;
    EnterCriticalSection(&g_call_lock);
    if (InterlockedDecrement(&call->refs) == 0) {
        for (int i = 0; i < g_live_count; ++i) {
            if (g_live_calls[i] == call) {
                g_live_calls[i] = g_live_calls[--g_live_count];
                break;
            }
        }
        free_call = true;
    }
    LeaveCriticalSection(&g_call_lock);
    if (free_call) {
        if (call->done) CloseHandle(call->done);
        free(call);
    }
}

static BridgeCall* AllocCall() {
    BridgeCall* call = static_cast<BridgeCall*>(calloc(1, sizeof(BridgeCall)));
    if (!call) return nullptr;
    call->done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!call->done) {
        free(call);
        return nullptr;
    }
    call->refs = 1;  // 只算调用方；钩子取走时会临时加引用
    call->state = STATE_PENDING;
    EnterCriticalSection(&g_call_lock);
    bool registered = false;
    if (g_live_count < MAX_LIVE_CALLS) {
        g_live_calls[g_live_count++] = call;
        // 计数必须和登记在同一把锁里自增：否则钩子可能先执行、后计数，把闸门计数减成负数
        InterlockedIncrement(&g_pending_calls);
        registered = true;
    }
    LeaveCriticalSection(&g_call_lock);
    if (!registered) {
        CloseHandle(call->done);
        free(call);
        return nullptr;
    }
    return call;
}

static LRESULT CALLBACK UiGetMessageHook(int code, WPARAM wparam, LPARAM lparam);

// 候选窗口：主窗口只当“线程定位器”用，读它属于哪个线程，不改它的窗口过程/样式/属性。
// CSP 的顶层窗口不一定都在同一个线程上，所以按面积取几个，逐个实测“这条线程真在抽消息”。
struct UiCandidate {
    HWND hwnd;
    DWORD tid;
    LONGLONG area;
};

static const int MAX_UI_CANDIDATES = 6;

struct CandidateSearch {
    DWORD pid;
    UiCandidate items[MAX_UI_CANDIDATES];
    int count;
};

static BOOL CALLBACK EnumCandidateProc(HWND hwnd, LPARAM lparam) {
    CandidateSearch* search = reinterpret_cast<CandidateSearch*>(lparam);
    DWORD pid = 0;
    DWORD tid = GetWindowThreadProcessId(hwnd, &pid);   // 返回线程号，顺手当窗口有效性检查
    if (!tid || pid != search->pid) return TRUE;
    if (!IsWindowVisible(hwnd)) return TRUE;
    if (GetWindow(hwnd, GW_OWNER) != nullptr) return TRUE;
    if (IsIconic(hwnd)) return TRUE;   // 最小化窗口的坐标在 -32000，不参与面积排序
    RECT rect = {};
    if (!GetWindowRect(hwnd, &rect)) return TRUE;

    for (int i = 0; i < search->count; ++i) {
        if (search->items[i].tid == tid) return TRUE;  // 一个线程只留一个候选
    }

    LONGLONG area = static_cast<LONGLONG>(rect.right - rect.left) *
        static_cast<LONGLONG>(rect.bottom - rect.top);
    if (search->count == MAX_UI_CANDIDATES && area <= search->items[search->count - 1].area)
        return TRUE;

    int slot = search->count < MAX_UI_CANDIDATES ? search->count++ : MAX_UI_CANDIDATES - 1;
    while (slot > 0 && search->items[slot - 1].area < area) {
        search->items[slot] = search->items[slot - 1];
        --slot;
    }
    search->items[slot].hwnd = hwnd;
    search->items[slot].tid = tid;
    search->items[slot].area = area;
    return TRUE;
}

// 按面积从大到小返回候选窗口（同一线程只留面积最大的那个），最多 capacity 个。
static int CollectUiCandidates(UiCandidate* out, int capacity) {
    if (capacity <= 0) return 0;
    CandidateSearch search = {};
    search.pid = GetCurrentProcessId();
    EnumWindows(EnumCandidateProc, reinterpret_cast<LPARAM>(&search));
    int count = search.count < capacity ? search.count : capacity;
    for (int i = 0; i < count; ++i) out[i] = search.items[i];
    return count;
}

// 主窗口 = 面积最大的候选。只在编组钩子不可用时给编辑门控兜底。
static HWND FindMainWindow() {
    UiCandidate candidates[MAX_UI_CANDIDATES] = {};
    return CollectUiCandidates(candidates, MAX_UI_CANDIDATES) > 0 ? candidates[0].hwnd : nullptr;
}

static const DWORD UI_ATTACH_COOLDOWN_MS = 1500;  // 挂载失败后的冷静期，避免每个请求都去探一轮
static const DWORD UI_ATTACH_WAIT_MS = 2000;      // 请求方等 owner 线程出结果的上限

// 装好钩子后自检：往这条线程发 WM_NULL（线程消息 + 窗口消息各一条），看钩子有没有被调用。
// 分两轮：先短探 60 ms，不成再等 200 ms 长探 300 ms。CSP 启动早期 UI 线程常常还没进消息循环，
// 单轮短探针会假阴性（2026-12-06 实机：探针超时后几毫秒同一条线程就正常收到消息）。
static bool ProbeUiThread(HWND hwnd, DWORD thread_id) {
    LONG before = g_hook_seen;
    for (int round = 0; round < 2; ++round) {
        PostThreadMessageW(thread_id, WM_NULL, 0, 0);
        PostMessageW(hwnd, WM_NULL, 0, 0);
        int steps = round ? 20 : 6;
        for (int i = 0; i < steps; ++i) {
            Sleep(round ? 15 : 10);
            if (g_hook_seen != before) return true;
        }
        if (round == 0) Sleep(200);   // 给启动期的 UI 线程一点时间进消息循环
    }
    Log("hook probe timeout hwnd=%p tid=%lu\n", reinterpret_cast<void*>(hwnd), thread_id);
    return false;
}

// 已挂好的钩子是否还能用。只读快照：这些字段只有 owner 线程写，对齐的 4/8 字节读不会撕裂，
// 所以这里不取锁，免得请求方在 owner 挂载期间被挡住（单个候选的探针最长约 0.6 s，最多 6 个候选）。
static bool HookUsable() {
    if (!g_ui_hook || !g_ui_thread_id || !g_ui_hwnd) return false;
    if (InterlockedCompareExchange(&g_ui_stale, 0, 0)) return false;
    if (!IsWindow(g_ui_hwnd)) return false;
    return GetWindowThreadProcessId(g_ui_hwnd, nullptr) == g_ui_thread_id;
}

// 真正装钩子：只允许 owner 线程调用（钩子归安装它的线程所有，见 UiHookOwnerThread 的注释）。
static bool AttachUiHook() {
    DWORD self = GetCurrentThreadId();
    if (self != static_cast<DWORD>(InterlockedCompareExchange(&g_ui_owner_tid, 0, 0))) {
        Log("ui attach refused: tid=%lu is not owner\n", self);
        return HookUsable();
    }
    EnterCriticalSection(&g_ui_lock);
    if (HookUsable()) {
        LeaveCriticalSection(&g_ui_lock);
        return true;
    }
    // 冷静期只在请求方（EnsureUiThread）判，owner 自己的重试不受限；这里保留一次兜底，
    // 正常情况下 owner 启动重试的间隔（300/600/900/1200 ms）已足够错开。
    if (g_attach_fail_tick && GetTickCount() - g_attach_fail_tick < UI_ATTACH_COOLDOWN_MS) {
        LeaveCriticalSection(&g_ui_lock);
        return false;
    }

    if (g_ui_hook) {
        UnhookWindowsHookEx(g_ui_hook);
        g_ui_hook = nullptr;
    }
    g_ui_hwnd = nullptr;
    g_ui_thread_id = 0;
    InterlockedExchange(&g_ui_stale, 0);

    UiCandidate candidates[MAX_UI_CANDIDATES] = {};
    int count = CollectUiCandidates(candidates, MAX_UI_CANDIDATES);
    if (!count) {
        LeaveCriticalSection(&g_ui_lock);
        Log("ui window not found\n");
        return false;
    }
    for (int i = 0; i < count; ++i) {
        // 线程钩子的 hMod 按文档要传 NULL（钩子过程在本进程内）；传模块句柄属于未定义用法
        HHOOK hook = SetWindowsHookExW(WH_GETMESSAGE, UiGetMessageHook, nullptr,
                                       candidates[i].tid);
        if (!hook) {
            Log("getmessage hook install failed tid=%lu error=%lu\n",
                candidates[i].tid, GetLastError());
            continue;
        }
        g_ui_hook = hook;
        if (ProbeUiThread(candidates[i].hwnd, candidates[i].tid)) {
            g_ui_hwnd = candidates[i].hwnd;
            g_ui_thread_id = candidates[i].tid;
            g_attach_fail_tick = 0;
            InterlockedExchange(&g_ui_fail_streak, 0);
            InterlockedExchange(&g_hook_attach_seen, 0);
            InterlockedExchange(&g_exec_seen, 0);
            LeaveCriticalSection(&g_ui_lock);
            Log("ui message hook attached hwnd=%p tid=%lu (candidate %d/%d)\n",
                reinterpret_cast<void*>(candidates[i].hwnd), candidates[i].tid, i + 1, count);
            return true;
        }
        UnhookWindowsHookEx(hook);
        g_ui_hook = nullptr;
    }
    g_attach_fail_tick = GetTickCount();
    LeaveCriticalSection(&g_ui_lock);
    Log("ui message hook attach failed: no pumping ui thread in %d candidates\n", count);
    return false;
}

// 任意线程可用：已挂好就用；不能用就唤起 owner 线程挂载并等它出结果（成功/失败都会推进代数）。
// 等待按挂钟截止时间算，不按 Sleep 次数累加：Sleep(5) 的实际精度约 15 ms，按次数算会把 2 s 拖成好几秒。
static bool EnsureUiThread() {
    if (HookUsable()) return true;
    if (GetCurrentThreadId() == static_cast<DWORD>(InterlockedCompareExchange(&g_ui_owner_tid, 0, 0))) {
        bool ok = AttachUiHook();
        InterlockedIncrement(&g_ui_attach_gen);
        return ok;
    }
    if (g_attach_fail_tick && GetTickCount() - g_attach_fail_tick < UI_ATTACH_COOLDOWN_MS) return false;
    if (!g_ui_attach_wake) return false;   // owner 线程没起来，没人会去挂载
    LONG ticket = InterlockedCompareExchange(&g_ui_attach_gen, 0, 0);
    SetEvent(g_ui_attach_wake);
    ULONGLONG deadline = GetTickCount64() + UI_ATTACH_WAIT_MS;
    while (GetTickCount64() < deadline) {
        Sleep(5);
        if (InterlockedCompareExchange(&g_ui_attach_gen, 0, 0) != ticket) break;
    }
    return HookUsable();
}

// 在 CSP UI 线程执行登记的调用：由该线程的 GetMessage/PeekMessage 触发，不经过任何
// 窗口过程，因此不会和 CSP/comctl32 的子类链互相调用。没活儿时只做一次原子读。
// 执行期间可能触发 CSP 重绘、重新抽消息：用 g_ui_busy 挡住嵌套，剩下的一次由外层跑完。
static LRESULT CALLBACK UiGetMessageHook(int code, WPARAM wparam, LPARAM lparam) {
    if (code != HC_ACTION) return CallNextHookEx(g_ui_hook, code, wparam, lparam);
    InterlockedIncrement(&g_hook_seen);   // 挂载自检靠它判断“这条线程真的在抽消息”
    LONG attach_seen = InterlockedIncrement(&g_hook_attach_seen);
    if (attach_seen <= 3) {   // 每次挂载只记前 3 条，重挂后仍然能看到“钩子确实在跑”
        MSG* msg = reinterpret_cast<MSG*>(lparam);
        Log("hook entry #%ld msg=0x%X hwnd=%p pending=%ld thread=%lu\n", attach_seen,
            msg ? msg->message : 0,
            msg ? reinterpret_cast<void*>(msg->hwnd) : nullptr,
            g_pending_calls, GetCurrentThreadId());
    }
    if (g_pending_calls > 0 &&
        InterlockedCompareExchange(&g_ui_busy, 1, 0) == 0) {
        for (;;) {
            BridgeCall* batch[MAX_LIVE_CALLS];
            int count = 0;
            EnterCriticalSection(&g_call_lock);
            for (int i = 0; i < g_live_count && count < MAX_LIVE_CALLS; ++i) {
                BridgeCall* call = g_live_calls[i];
                if (call->state == STATE_PENDING) {
                    InterlockedIncrement(&call->refs);   // 锁内加引用，防止被并发释放
                    batch[count++] = call;
                }
            }
            LeaveCriticalSection(&g_call_lock);

            for (int i = 0; i < count; ++i) {
                BridgeCall* call = batch[i];
                if (InterlockedCompareExchange(&call->state, STATE_RUNNING, STATE_PENDING) ==
                    STATE_PENDING) {
                    LONG executed = InterlockedIncrement(&g_exec_seen);
                    if (executed <= 6) {
                        Log("ui execute #%ld op=%d thread=%lu\n", executed, call->op,
                            GetCurrentThreadId());
                    }
                    ExecuteCallOnUi(call);
                    InterlockedExchange(&call->state, STATE_DONE);
                    SetEvent(call->done);
                    InterlockedDecrement(&g_pending_calls);
                }
                ReleaseCall(call);
            }
            if (count == 0) break;
        }
        InterlockedExchange(&g_ui_busy, 0);
    }
    return CallNextHookEx(g_ui_hook, code, wparam, lparam);
}

// 返回 ERR_OK 表示调用已执行、结果可读；其他返回值只保证错误码，不能读结果字段
// （超时后调用可能还在 UI 线程上跑，引用计数会把它的生命周期管到执行结束）。
static int InvokeOnUiThread(BridgeCall* call) {
    if (!EnsureUiThread()) {
        if (InterlockedCompareExchange(&call->state, STATE_DONE, STATE_DONE) == STATE_DONE) {
            return ERR_OK;  // 没先唤醒也被别的消息顺手执行了
        }
        if (InterlockedCompareExchange(&call->state, STATE_ABANDONED, STATE_PENDING) ==
            STATE_PENDING) {
            InterlockedDecrement(&g_pending_calls);
        }
        call->error = ERR_UI_UNAVAILABLE;
        return ERR_UI_UNAVAILABLE;
    }

    // 唤醒 UI 线程：线程消息 + 主窗口消息各发一条，任一条能被它的消息循环取到就够。
    // 都是 WM_NULL，不改变任何状态；只用 Post，不等它的窗口过程。
    // 这两个字段只有 owner 线程写，对齐的 4/8 字节读不会撕裂，这里不取锁（避免挂载期间被挡住）。
    DWORD thread_id = g_ui_thread_id;
    HWND hwnd = g_ui_hwnd;
    PostThreadMessageW(thread_id, WM_NULL, 0, 0);
    if (hwnd) PostMessageW(hwnd, WM_NULL, 0, 0);

    if (WaitForSingleObject(call->done, UI_CALL_TIMEOUT_MS) == WAIT_OBJECT_0) {
        InterlockedExchange(&g_ui_fail_streak, 0);
        return ERR_OK;
    }
    if (InterlockedCompareExchange(&call->state, STATE_ABANDONED, STATE_PENDING) ==
        STATE_PENDING) {
        InterlockedDecrement(&g_pending_calls);   // 没人会再执行它，自己把闸门计数还回去
    }
    Log("timeout op=%d state=%ld pending=%ld hook_seen=%ld thread=%lu\n", call->op,
        call->state, g_pending_calls, g_hook_seen, g_ui_thread_id);
    // 连续多次超时说明钩子已不可用（线程换了、消息泵没了）：标记失效，下次请求会重挂并自检
    if (InterlockedIncrement(&g_ui_fail_streak) >= 3) {
        if (InterlockedCompareExchange(&g_ui_stale, 1, 0) == 0) {
            Log("ui thread unresponsive, re-attach scheduled\n");
        }
    }
    call->error = ERR_UI_TIMEOUT;
    return ERR_UI_TIMEOUT;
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
    case OP_PING: return "ping";
    default: return "unknown";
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

static void WriteError(char* response, size_t response_size, const char* error) {
    sprintf_s(response, response_size, "{\"ok\":false,\"error\":\"%s\"}\n", error);
}

static void MakeResponse(const char* request, char* response, size_t response_size) {
    int op = OP_NONE;
    uint8_t red = 0, green = 0, blue = 0;
    int limit = DEFAULT_HISTORY_LIMIT;
    if (!ParseRequest(request, &op, &red, &green, &blue, &limit)) {
        WriteError(response, response_size, "invalid request");
        return;
    }
    if (op == OP_PING) {
        strcpy_s(response, response_size, "{\"ok\":true,\"pong\":true}\n");
        return;
    }
    if (!g_supported_build) {
        WriteError(response, response_size, ErrorText(ERR_UNSUPPORTED));
        return;
    }
    if (op == OP_HISTORY) {
        if (!EnsureHistory()) {
            WriteError(response, response_size, ErrorText(ERR_HISTORY_UNAVAILABLE));
            Log("history unavailable\n");
            return;
        }
    } else if (!EnsureModel()) {
        WriteError(response, response_size, ErrorText(ERR_NOT_READY));
        return;
    }

    BridgeCall* call = AllocCall();
    if (!call) {
        WriteError(response, response_size, "too many pending calls");
        return;
    }
    call->op = op;
    call->red = red;
    call->green = green;
    call->blue = blue;
    call->limit = limit;

    int outcome = InvokeOnUiThread(call);
    if (outcome != ERR_OK) {
        WriteError(response, response_size, ErrorText(outcome));
        Log("%s failed: %s\n", OpName(op), ErrorText(outcome));
        ReleaseCall(call);  // 调用方引用；超时后仍在 UI 线程执行的由钩子引用收尾
        return;
    }

    if (!call->ok) {
        int error = call->error ? call->error : ERR_NOT_READY;
        WriteError(response, response_size, ErrorText(error));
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

// ---------------- 事件通道（热键） ----------------
//
// 外部程序连 \\.\pipe\CSPColorBridgeEvents 注册热键；CSP 在前台按下时推一行 JSON。
// 不注册全局热键：WH_KEYBOARD_LL 钩子装在本进程自己的消息循环线程上，回调里先判断
// 前台窗口是否属于本进程，别的程序前台时完全不处理。
// 没有绑定时不装钩子，因此插件加载后对 CSP 行为零影响。

static const wchar_t* EVENT_PIPE_NAME = L"\\\\.\\pipe\\CSPColorBridgeEvents";
static const int EVENT_CLIENT_SLOTS = 4;
static const int MAX_HOTKEY_BINDINGS = 64;
static const int HOTKEY_EVENT_QUEUE = 32;
static const size_t MAX_HOTKEY_ID_LENGTH = 63;

struct HotkeyBinding {
    bool used;
    int owner;
    int owner_generation;
    char id[64];
    char keys[80];
    uint32_t vk;
    uint32_t mods;
    bool swallow;
};

struct EventClient {
    CRITICAL_SECTION write_lock;   // 保护 pipe 句柄的写入与关闭
    CRITICAL_SECTION queue_lock;   // 保护 queue / q_head / q_count
    HANDLE pipe;
    HANDLE wake;
    HANDLE read_event;
    HANDLE write_event;
    OVERLAPPED read_ov;
    OVERLAPPED write_ov;
    volatile LONG closing;
    int slot;
    bool active;
    LONG generation;
    int q_head;
    int q_count;
    struct QueuedEvent {
        int generation;
        char line[4096];
    } queue[HOTKEY_EVENT_QUEUE];
};

static HotkeyBinding g_bindings[MAX_HOTKEY_BINDINGS];
static SRWLOCK g_binding_lock = SRWLOCK_INIT;
static volatile LONG g_binding_count;
// 事件投递走每客户端独立队列（见 EventClient::queue），不用全局环形缓冲：
// 一个客户端不读只影响它自己，队列满时丢最旧的一条。
static EventClient g_event_clients[EVENT_CLIENT_SLOTS];
static CRITICAL_SECTION g_client_lock;
static CRITICAL_SECTION g_hook_lock;
static HHOOK g_keyboard_hook;
static uint32_t g_swallowed_vk;
static uint32_t g_hook_mods;   // 钩子线程自己跟踪的修饰键状态（回调线程没有消息队列）
static bool g_event_system_started;

static int BindingCount() {
    return static_cast<int>(g_binding_count);
}

// 钩子回调线程没有消息队列，GetKeyState 读到的是过期状态，所以修饰键由钩子自己跟踪。
// 这个函数只用于装钩子那一刻把"已经按住的修饰键"补进初始状态，因此用 GetAsyncKeyState。
static uint32_t CurrentModifiers() {
    uint32_t mods = 0;
    if (GetAsyncKeyState(VK_CONTROL) & 0x8000) mods |= HOTKEY_MOD_CTRL;
    if (GetAsyncKeyState(VK_SHIFT) & 0x8000) mods |= HOTKEY_MOD_SHIFT;
    if (GetAsyncKeyState(VK_MENU) & 0x8000) mods |= HOTKEY_MOD_ALT;
    if ((GetAsyncKeyState(VK_LWIN) & 0x8000) || (GetAsyncKeyState(VK_RWIN) & 0x8000)) {
        mods |= HOTKEY_MOD_WIN;
    }
    return mods;
}

// 所有服务端→客户端的数据（事件与请求应答）都走同一条队列，由每客户端写线程串行发出。
// 入队永不阻塞；队列满时丢最旧的一条。
static bool EnqueueClientLine(int slot, int generation, const char* line) {
    if (slot < 0 || slot >= EVENT_CLIENT_SLOTS || !line || !*line) return false;
    EventClient* client = &g_event_clients[slot];

    EnterCriticalSection(&client->queue_lock);
    int index;
    if (client->q_count == HOTKEY_EVENT_QUEUE) {
        // 满了：丢最旧，保住最新事件
        index = client->q_head;
        client->q_head = (client->q_head + 1) % HOTKEY_EVENT_QUEUE;
        --client->q_count;
    } else {
        index = (client->q_head + client->q_count) % HOTKEY_EVENT_QUEUE;
    }
    client->queue[index].generation = generation;
    strncpy_s(client->queue[index].line, sizeof(client->queue[index].line), line, _TRUNCATE);
    ++client->q_count;
    LeaveCriticalSection(&client->queue_lock);

    if (client->wake) SetEvent(client->wake);
    return true;
}

// 钩子回调只做格式化 + 入队：这里绝不能写文件或做其他阻塞操作。
// WH_KEYBOARD_LL 是系统级钩子，回调超时（LowLevelHooksTimeout，默认 300 ms）会被系统静默卸载。
static void PushHotkeyEvent(const HotkeyBinding& binding) {
    if (binding.owner < 0 || binding.owner >= EVENT_CLIENT_SLOTS) return;

    char line[512] = {};
    sprintf_s(line, sizeof(line),
              "{\"event\":\"hotkey\",\"id\":\"%s\",\"keys\":\"%s\",\"vk\":%u,\"swallowed\":%s,"
              "\"at\":%llu}\n",
              binding.id, binding.keys, binding.vk, binding.swallow ? "true" : "false",
              static_cast<unsigned long long>(GetTickCount64()));
    EnqueueClientLine(binding.owner, binding.owner_generation, line);
}

// ---- 文本编辑门控 ----
// CSP 在文本输入时抑制单键快捷键；其内部判断分支没有还原，但两条编辑路径的构造函数/析构函数
// 已实机核对（docs/reverse-engineering.md 第 15、16 条）。这里用硬件执行断点跟踪实例计数：
// 计数 > 0 表示正在文本编辑，键盘钩子不触发、也不吞键。开销只发生在进入/退出编辑时。

static volatile LONG g_edit_object_count;
static bool g_edit_gate_installed;
static PVOID g_edit_gate_veh;
static DWORD g_last_suppress_log;

static LONG WINAPI EditGateExceptionHandler(PEXCEPTION_POINTERS info) {
    if (!info || !info->ExceptionRecord || !info->ContextRecord) return EXCEPTION_CONTINUE_SEARCH;
    if (info->ExceptionRecord->ExceptionCode != EXCEPTION_SINGLE_STEP) {
        return EXCEPTION_CONTINUE_SEARCH;
    }

    uintptr_t rip = static_cast<uintptr_t>(info->ContextRecord->Rip);
    if (rip == g_base + EDIT_BOX_CTOR_RVA || rip == g_base + TEXT_LAYER_EDIT_CTOR_RVA) {
        InterlockedIncrement(&g_edit_object_count);
    } else if (rip == g_base + EDIT_BOX_DTOR_RVA || rip == g_base + TEXT_LAYER_EDIT_DTOR_RVA) {
        LONG value = InterlockedDecrement(&g_edit_object_count);
        if (value < 0) InterlockedExchange(&g_edit_object_count, 0);
    } else {
        return EXCEPTION_CONTINUE_SEARCH;
    }

    // 硬件执行断点命中后置 RF，避免同一指令重复触发
    info->ContextRecord->EFlags |= 0x10000;
    return EXCEPTION_CONTINUE_EXECUTION;
}

static HWND HotkeyTargetWindow() {
    // 编辑门控只能装在 CSP 主 UI 线程上（ctor/dtor 都在该线程执行）。这里必须用编组钩子
    // 已经挂上的那个窗口所属的线程：运行期重新枚举可能选到另一个顶层窗口，装到别的线程
    // 会完全收不到命中（2026-12-05 实测踩过）。
    if (g_ui_hwnd && IsWindow(g_ui_hwnd)) return g_ui_hwnd;
    return FindMainWindow();
}

static bool InstallEditGateBreakpoints() {
    if (g_edit_gate_installed) return true;
    // 编组钩子没挂上时这里会退化成重新枚举窗口，可能选到别的线程（门控就完全收不到命中），
    // 所以失败要留一行日志，方便对照"edit gate installed"的 tid 是不是编组线程。
    if (!EnsureUiThread()) {
        Log("edit gate: ui thread hook unavailable, falling back to window enumeration\n");
    }

    if (!g_edit_gate_veh) {
        g_edit_gate_veh = AddVectoredExceptionHandler(1, EditGateExceptionHandler);
        if (!g_edit_gate_veh) {
            Log("edit gate: AddVectoredExceptionHandler failed\n");
            return false;
        }
    }

    HWND main = HotkeyTargetWindow();
    if (!main) {
        Log("edit gate skipped: main window not available\n");
        return false;
    }
    DWORD thread_id = GetWindowThreadProcessId(main, nullptr);
    HANDLE thread = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_SET_CONTEXT,
                               FALSE, thread_id);
    if (!thread) {
        Log("edit gate: OpenThread failed error=%lu\n", GetLastError());
        return false;
    }

    bool ok = false;
    if (SuspendThread(thread) != static_cast<DWORD>(-1)) {
        CONTEXT context = {};
        context.ContextFlags = CONTEXT_FULL | CONTEXT_DEBUG_REGISTERS;
        if (GetThreadContext(thread, &context)) {
            context.Dr0 = g_base + EDIT_BOX_CTOR_RVA;
            context.Dr1 = g_base + EDIT_BOX_DTOR_RVA;
            context.Dr2 = g_base + TEXT_LAYER_EDIT_CTOR_RVA;
            context.Dr3 = g_base + TEXT_LAYER_EDIT_DTOR_RVA;
            context.Dr6 = 0;
            context.Dr7 = 0x55;               // L0-L3 启用，RW=00 执行，LEN=00
            ok = SetThreadContext(thread, &context) != FALSE;
            if (!ok) Log("edit gate: SetThreadContext failed error=%lu\n", GetLastError());
        } else {
            Log("edit gate: GetThreadContext failed error=%lu\n", GetLastError());
        }
        ResumeThread(thread);
    } else {
        Log("edit gate: SuspendThread failed error=%lu\n", GetLastError());
    }
    CloseHandle(thread);
    if (!ok) return false;

    g_edit_gate_installed = true;
    Log("edit gate installed hwnd=%p tid=%lu\n", reinterpret_cast<void*>(main), thread_id);
    return true;
}

static LRESULT CALLBACK LowLevelKeyboardProc(int code, WPARAM wparam, LPARAM lparam) {
    if (code != HC_ACTION) return CallNextHookEx(g_keyboard_hook, code, wparam, lparam);

    const KBDLLHOOKSTRUCT* info = reinterpret_cast<const KBDLLHOOKSTRUCT*>(lparam);
    uint32_t vk = info->vkCode;
    bool is_key_up = (wparam == WM_KEYUP || wparam == WM_SYSKEYUP);

    // 只在 CSP 自身是前台时响应：效果等价于“CSP 内热键”，不干扰其他程序
    HWND fg = GetForegroundWindow();
    DWORD fg_pid = 0;
    if (fg) GetWindowThreadProcessId(fg, &fg_pid);
    bool in_csp = fg_pid == GetCurrentProcessId();

    static bool s_key_down[256] = {};

    // 修饰键状态由钩子自己跟踪：低层钩子回调线程没有消息队列，
    // GetKeyState 会读到无效/过期状态，导致裸键被误判成带修饰。
    switch (vk) {
    case VK_CONTROL: case VK_LCONTROL: case VK_RCONTROL:
        if (is_key_up) g_hook_mods &= ~HOTKEY_MOD_CTRL; else g_hook_mods |= HOTKEY_MOD_CTRL;
        break;
    case VK_SHIFT: case VK_LSHIFT: case VK_RSHIFT:
        if (is_key_up) g_hook_mods &= ~HOTKEY_MOD_SHIFT; else g_hook_mods |= HOTKEY_MOD_SHIFT;
        break;
    case VK_MENU: case VK_LMENU: case VK_RMENU:
        if (is_key_up) g_hook_mods &= ~HOTKEY_MOD_ALT; else g_hook_mods |= HOTKEY_MOD_ALT;
        break;
    case VK_LWIN: case VK_RWIN:
        if (is_key_up) g_hook_mods &= ~HOTKEY_MOD_WIN; else g_hook_mods |= HOTKEY_MOD_WIN;
        break;
    default: break;
    }

    if (is_key_up) {
        if (vk < 256) s_key_down[vk] = false;
        if (g_swallowed_vk && g_swallowed_vk == vk) {
            g_swallowed_vk = 0;
            return 1;
        }
        return CallNextHookEx(g_keyboard_hook, code, wparam, lparam);
    }

    if (vk < 256) {
        if (s_key_down[vk]) return CallNextHookEx(g_keyboard_hook, code, wparam, lparam);  // 自动重复只算一次
        s_key_down[vk] = true;
    }
    // 上一次 keyup 丢失（切窗口、钩子中途安装）时复位，避免这一轮抬起被误吞
    if (g_swallowed_vk == vk) g_swallowed_vk = 0;

    if (!in_csp) return CallNextHookEx(g_keyboard_hook, code, wparam, lparam);
    if (BindingCount() == 0) return CallNextHookEx(g_keyboard_hook, code, wparam, lparam);

    uint32_t mods = g_hook_mods;
    bool editing = g_edit_object_count > 0;
    bool matched = false;
    bool swallowed = false;
    AcquireSRWLockShared(&g_binding_lock);
    for (int i = 0; i < MAX_HOTKEY_BINDINGS; ++i) {
        const HotkeyBinding& binding = g_bindings[i];
        if (!binding.used) continue;
        if (!HotkeyMatches(ParsedHotkey{binding.vk, binding.mods}, vk, mods)) continue;
        matched = true;
        if (editing) continue;  // 文本编辑中：CSP 自己会吃掉这个键，我们既不触发也不吞
        PushHotkeyEvent(binding);
        if (binding.swallow) swallowed = true;
    }
    ReleaseSRWLockShared(&g_binding_lock);

    if (matched && editing) {
        // 只有诊断需要的一行，且只在 verbose 模式下写：钩子回调里做文件 I/O 会拖慢全系统按键。
        if (g_verbose) {
            DWORD now = GetTickCount();
            if (now - g_last_suppress_log > 2000) {
                g_last_suppress_log = now;
                LogSuccess("hotkey suppressed while text editing vk=%u\n", vk);
            }
        }
        return CallNextHookEx(g_keyboard_hook, code, wparam, lparam);
    }
    if (!matched) return CallNextHookEx(g_keyboard_hook, code, wparam, lparam);

    if (swallowed) {
        g_swallowed_vk = vk;
        return 1;
    }
    return CallNextHookEx(g_keyboard_hook, code, wparam, lparam);
}

// 低层键盘钩子的回调只能在“装钩子且正在抽消息”的线程上收到。
// 插件自己的客户端/广播线程不抽消息，所以单独开一个只跑消息循环的线程。
static HANDLE g_hook_thread;
static HANDLE g_hook_ready;

static DWORD WINAPI HookThreadProc(void*) {
    g_keyboard_hook = SetWindowsHookExW(WH_KEYBOARD_LL, LowLevelKeyboardProc, g_instance, 0);
    if (!g_keyboard_hook) {
        Log("hotkey low-level hook install failed error=%lu\n", GetLastError());
        SetEvent(g_hook_ready);
        return 0;
    }
    // 装钩子时可能已经按着修饰键，先补进初始状态，避免裸键被误判
    g_hook_mods = CurrentModifiers();
    Log("hotkey low-level hook installed thread=%lu (filtered to this process)\n",
        GetCurrentThreadId());
    SetEvent(g_hook_ready);

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return 0;
}

// 懒安装：只有存在绑定时才装钩子；装上后不再卸载（空表时钩子几乎零成本）
static bool EnsureKeyboardHook() {
    EnterCriticalSection(&g_hook_lock);
    if (g_keyboard_hook) {
        LeaveCriticalSection(&g_hook_lock);
        InstallEditGateBreakpoints();
        return true;
    }
    if (BindingCount() == 0) {
        LeaveCriticalSection(&g_hook_lock);
        return false;
    }
    if (!g_hook_thread) {
        if (!g_hook_ready) g_hook_ready = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        g_hook_thread = CreateThread(nullptr, 0, HookThreadProc, nullptr, 0, nullptr);
        if (!g_hook_thread) Log("hotkey hook thread creation failed\n");
    }
    LeaveCriticalSection(&g_hook_lock);

    if (g_hook_ready) WaitForSingleObject(g_hook_ready, 5000);
    if (g_keyboard_hook) InstallEditGateBreakpoints();
    return g_keyboard_hook != nullptr;
}

static bool IsSafeHotkeyId(const char* id) {
    size_t length = strlen(id);
    if (length == 0 || length > MAX_HOTKEY_ID_LENGTH) return false;
    for (size_t i = 0; i < length; ++i) {
        char c = id[i];
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
            c == '_' || c == '-' || c == '.' || c == ':' || c == '@') {
            continue;
        }
        return false;
    }
    return true;
}

static bool AddBinding(int owner, const char* id, const char* keys, bool swallow, char* error,
                       size_t error_size, bool* armed) {
    *armed = false;
    if (!IsSafeHotkeyId(id)) {
        strcpy_s(error, error_size, "invalid id");
        return false;
    }
    if (strlen(keys) >= sizeof(g_bindings[0].keys)) {
        strcpy_s(error, error_size, "hotkey too long");
        return false;
    }
    ParsedHotkey parsed = {};
    HotkeyParseResult parsed_result = ParseHotkey(keys, &parsed);
    if (parsed_result != HOTKEY_PARSE_OK) {
        strcpy_s(error, error_size, HotkeyParseErrorText(parsed_result));
        return false;
    }

    bool stored = false;
    bool added = false;
    AcquireSRWLockExclusive(&g_binding_lock);
    int free_slot = -1;
    int existing = -1;
    for (int i = 0; i < MAX_HOTKEY_BINDINGS; ++i) {
        HotkeyBinding& binding = g_bindings[i];
        if (!binding.used) {
            if (free_slot < 0) free_slot = i;
            continue;
        }
        if (binding.owner == owner && strcmp(binding.id, id) == 0) {
            existing = i;
            break;
        }
    }
    int target = (existing >= 0) ? existing : free_slot;
    if (target >= 0) {
        HotkeyBinding& binding = g_bindings[target];
        added = !binding.used;
        binding.used = true;
        binding.owner = owner;
        binding.owner_generation = InterlockedCompareExchange(&g_event_clients[owner].generation, 0, 0);
        strncpy_s(binding.id, sizeof(binding.id), id, _TRUNCATE);
        strncpy_s(binding.keys, sizeof(binding.keys), keys, _TRUNCATE);
        binding.vk = parsed.vk;
        binding.mods = parsed.mods;
        binding.swallow = swallow;
        stored = true;
        if (added) InterlockedIncrement(&g_binding_count);
    }
    ReleaseSRWLockExclusive(&g_binding_lock);

    if (!stored) {
        strcpy_s(error, error_size, "too many bindings");
        return false;
    }
    *armed = EnsureKeyboardHook();
    Log("hotkey bind slot=%d id=%s keys=%s swallow=%d armed=%d\n", owner, id, keys,
        swallow ? 1 : 0, *armed ? 1 : 0);
    return true;
}

static void RemoveBinding(int owner, const char* id) {
    AcquireSRWLockExclusive(&g_binding_lock);
    for (int i = 0; i < MAX_HOTKEY_BINDINGS; ++i) {
        HotkeyBinding& binding = g_bindings[i];
        if (binding.used && binding.owner == owner && strcmp(binding.id, id) == 0) {
            binding.used = false;
            InterlockedDecrement(&g_binding_count);
            break;
        }
    }
    ReleaseSRWLockExclusive(&g_binding_lock);
}

static void RemoveOwnerBindings(int owner) {
    int removed = 0;
    AcquireSRWLockExclusive(&g_binding_lock);
    for (int i = 0; i < MAX_HOTKEY_BINDINGS; ++i) {
        HotkeyBinding& binding = g_bindings[i];
        if (binding.used && binding.owner == owner) {
            binding.used = false;
            InterlockedDecrement(&g_binding_count);
            ++removed;
        }
    }
    ReleaseSRWLockExclusive(&g_binding_lock);
    if (removed) Log("hotkey removed %d binding(s) slot=%d\n", removed, owner);
}

static int ClaimClientSlot(HANDLE pipe) {
    int slot = -1;
    EnterCriticalSection(&g_client_lock);
    for (int i = 0; i < EVENT_CLIENT_SLOTS; ++i) {
        if (!g_event_clients[i].active) {
            EventClient* client = &g_event_clients[i];
            client->active = true;
            client->pipe = pipe;
            InterlockedExchange(&client->closing, 0);
            EnterCriticalSection(&client->queue_lock);
            client->q_head = 0;
            client->q_count = 0;
            LeaveCriticalSection(&client->queue_lock);
            InterlockedIncrement(&client->generation);
            slot = i;
            break;
        }
    }
    LeaveCriticalSection(&g_client_lock);
    return slot;
}

static void ReleaseClientSlot(int slot) {
    if (slot < 0 || slot >= EVENT_CLIENT_SLOTS) return;
    EventClient* client = &g_event_clients[slot];

    // 先让写线程和读线程退出等待，再在 write_lock 里关句柄：
    // write_lock 被写线程持有到自己的重叠写完成/取消为止，这样不会在半途关句柄。
    InterlockedExchange(&client->closing, 1);
    HANDLE pipe = client->pipe;
    if (pipe) {
        CancelIoEx(pipe, &client->read_ov);
        CancelIoEx(pipe, &client->write_ov);
    }
    EnterCriticalSection(&client->write_lock);
    client->pipe = nullptr;
    if (pipe) CloseHandle(pipe);
    LeaveCriticalSection(&client->write_lock);

    EnterCriticalSection(&g_client_lock);
    client->active = false;
    LeaveCriticalSection(&g_client_lock);
}

// 代次由调用方传入：槽位可能已被新连接复用，代次不一致的排队数据在写出前丢弃，
// 避免把上一条连接的事件投给下一个客户端。
static void ClientSend(int slot, int generation, const char* line) {
    if (slot < 0 || slot >= EVENT_CLIENT_SLOTS) return;
    EnqueueClientLine(slot, generation, line);
}

static bool JsonBoolTrue(const char* json, const char* key) {
    const char* cursor = strstr(json, key);
    if (!cursor) return false;
    cursor += strlen(key);
    while (*cursor == ' ' || *cursor == '\t') ++cursor;
    if (*cursor != ':') return false;
    ++cursor;
    while (*cursor == ' ' || *cursor == '\t') ++cursor;
    return strncmp(cursor, "true", 4) == 0;
}

static void BuildBindingList(int owner, char* response, size_t response_size) {
    size_t used = static_cast<size_t>(
        sprintf_s(response, response_size, "{\"ok\":true,\"bindings\":["));
    bool first = true;
    AcquireSRWLockShared(&g_binding_lock);
    for (int i = 0; i < MAX_HOTKEY_BINDINGS; ++i) {
        const HotkeyBinding& binding = g_bindings[i];
        if (!binding.used || binding.owner != owner) continue;
        used += static_cast<size_t>(sprintf_s(response + used, response_size - used,
            "%s{\"id\":\"%s\",\"keys\":\"%s\",\"swallow\":%s}", first ? "" : ",",
            binding.id, binding.keys, binding.swallow ? "true" : "false"));
        first = false;
    }
    ReleaseSRWLockShared(&g_binding_lock);
    sprintf_s(response + used, response_size - used, "]}\n");
}

static void HandleEventRequest(int slot, const char* request, char* response,
                               size_t response_size) {
    char op[32] = {};
    if (!JsonString(request, "\"op\"", op, sizeof(op))) {
        WriteError(response, response_size, "invalid request");
        return;
    }
    if (strcmp(op, "ping") == 0) {
        strcpy_s(response, response_size, "{\"ok\":true}\n");
        return;
    }
    if (strcmp(op, "bind") == 0) {
        char id[64] = {};
        char keys[80] = {};
        if (!JsonString(request, "\"id\"", id, sizeof(id)) ||
            !JsonString(request, "\"keys\"", keys, sizeof(keys))) {
            WriteError(response, response_size, "invalid request");
            return;
        }
        char error[64] = {};
        bool armed = false;
        bool swallow = JsonBoolTrue(request, "\"swallow\"");
        if (!AddBinding(slot, id, keys, swallow, error, sizeof(error), &armed)) {
            sprintf_s(response, response_size, "{\"ok\":false,\"error\":\"%s\"}\n", error);
            return;
        }
        sprintf_s(response, response_size,
                  "{\"ok\":true,\"id\":\"%s\",\"keys\":\"%s\",\"swallow\":%s,\"armed\":%s}\n",
                  id, keys, swallow ? "true" : "false", armed ? "true" : "false");
        return;
    }
    if (strcmp(op, "unbind") == 0) {
        char id[64] = {};
        if (!JsonString(request, "\"id\"", id, sizeof(id))) {
            WriteError(response, response_size, "invalid request");
            return;
        }
        RemoveBinding(slot, id);
        strcpy_s(response, response_size, "{\"ok\":true}\n");
        return;
    }
    if (strcmp(op, "clear") == 0) {
        RemoveOwnerBindings(slot);
        strcpy_s(response, response_size, "{\"ok\":true}\n");
        return;
    }
    if (strcmp(op, "list") == 0) {
        BuildBindingList(slot, response, response_size);
        return;
    }
    WriteError(response, response_size, "invalid request");
}

// 读请求字节：句柄是重叠模式，必须带 OVERLAPPED；一次只读一个字节，保持原来的行解析逻辑
static bool ReadRequestByte(int slot, char* out) {
    EventClient* client = &g_event_clients[slot];
    HANDLE pipe = client->pipe;
    if (!pipe || !out) return false;
    DWORD read = 0;
    if (ReadFile(pipe, out, 1, &read, &client->read_ov)) return read == 1;
    if (GetLastError() != ERROR_IO_PENDING) return false;
    if (WaitForSingleObject(client->read_event, INFINITE) != WAIT_OBJECT_0) return false;
    DWORD transferred = 0;
    if (!GetOverlappedResult(pipe, &client->read_ov, &transferred, FALSE)) return false;
    return transferred == 1;
}

static DWORD WINAPI EventClientThread(LPVOID parameter) {
    int slot = static_cast<int>(reinterpret_cast<intptr_t>(parameter));
    EventClient* client = &g_event_clients[slot];
    // 本连接在槽位上的代次：本线程独占该槽直到 ReleaseClientSlot，取一次即可
    const int generation = InterlockedCompareExchange(&client->generation, 0, 0);

    char hello[160] = {};
    sprintf_s(hello, sizeof(hello),
              "{\"event\":\"hello\",\"protocol\":1,\"armed\":%s,\"edit_gate\":%s}\n",
              g_keyboard_hook ? "true" : "false", g_edit_gate_installed ? "true" : "false");
    ClientSend(slot, generation, hello);
    Log("event client connected slot=%d gen=%d\n", slot, generation);

    char request[1024] = {};
    size_t used = 0;
    char byte = 0;
    while (ReadRequestByte(slot, &byte)) {
        if (byte == '\n') {
            request[used] = 0;
            char response[8192] = {};
            HandleEventRequest(slot, request, response, sizeof(response));
            ClientSend(slot, generation, response);
            used = 0;
            memset(request, 0, sizeof(request));
        } else if (used + 1 < sizeof(request)) {
            request[used++] = byte;
        }
    }
    Log("event client disconnected slot=%d\n", slot);
    RemoveOwnerBindings(slot);
    ReleaseClientSlot(slot);
    return 0;
}

static bool ConnectPipeOverlapped(HANDLE pipe) {
    OVERLAPPED ov = {};
    ov.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!ov.hEvent) return false;

    BOOL connected = ConnectNamedPipe(pipe, &ov);
    bool ok = false;
    if (connected) {
        ok = true;
    } else {
        DWORD error = GetLastError();
        if (error == ERROR_PIPE_CONNECTED) {
            ok = true;
        } else if (error == ERROR_IO_PENDING) {
            if (WaitForSingleObject(ov.hEvent, INFINITE) == WAIT_OBJECT_0) {
                DWORD transferred = 0;
                ok = GetOverlappedResult(pipe, &ov, &transferred, FALSE) != FALSE;
            }
        }
    }
    CloseHandle(ov.hEvent);
    return ok;
}

static DWORD WINAPI EventServerThread(LPVOID) {
    for (;;) {
        // 绑定先到、主窗口后到（CSP 启动早期）时补装门控。
        // 限频 5 秒：装门控要挂起一次 UI 线程，不能每次连接都试。
        static DWORD s_gate_retry_tick = 0;
        if (BindingCount() > 0 && !g_edit_gate_installed) {
            DWORD now = GetTickCount();
            if (!s_gate_retry_tick || now - s_gate_retry_tick > 5000) {
                s_gate_retry_tick = now;
                InstallEditGateBreakpoints();
            }
        }
        HANDLE pipe = CreateNamedPipeW(EVENT_PIPE_NAME,
                                       PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED,
                                       PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT,
                                       EVENT_CLIENT_SLOTS, 65536, 65536, 0, nullptr);
        if (pipe == INVALID_HANDLE_VALUE) {
            Sleep(1000);
            continue;
        }
        if (!ConnectPipeOverlapped(pipe)) {
            CloseHandle(pipe);
            continue;
        }
        int slot = ClaimClientSlot(pipe);
        if (slot < 0) {
            Log("event client rejected: all slots busy\n");
            CloseHandle(pipe);
            continue;
        }
        HANDLE worker = CreateThread(nullptr, 0, EventClientThread,
                                     reinterpret_cast<LPVOID>(static_cast<intptr_t>(slot)),
                                     0, nullptr);
        if (worker) {
            CloseHandle(worker);
        } else {
            RemoveOwnerBindings(slot);
            ReleaseClientSlot(slot);
        }
    }
}

static DWORD WINAPI EventWriterThread(LPVOID param) {
    int slot = static_cast<int>(reinterpret_cast<intptr_t>(param));
    EventClient* client = &g_event_clients[slot];
    if (!client->wake) return 0;   // 初始化失败：不进入等待，否则 WaitForSingleObject(NULL) 会立即返回并空转

    for (;;) {
        WaitForSingleObject(client->wake, INFINITE);
        for (;;) {
            if (InterlockedCompareExchange(&client->closing, 0, 0)) break;

            char line[4096] = {};
            int generation = 0;
            EnterCriticalSection(&client->queue_lock);
            if (client->q_count == 0) {
                LeaveCriticalSection(&client->queue_lock);
                break;
            }
            strncpy_s(line, sizeof(line), client->queue[client->q_head].line, _TRUNCATE);
            generation = client->queue[client->q_head].generation;
            client->q_head = (client->q_head + 1) % HOTKEY_EVENT_QUEUE;
            --client->q_count;
            LeaveCriticalSection(&client->queue_lock);

            EnterCriticalSection(&client->write_lock);
            HANDLE pipe = client->pipe;
            if (!pipe) {
                LeaveCriticalSection(&client->write_lock);
                break;
            }
            if (generation != InterlockedCompareExchange(&client->generation, 0, 0)) {
                LeaveCriticalSection(&client->write_lock);
                continue;   // 上一条连接遗留的数据，丢弃
            }

            DWORD written = 0;
            bool ok = true;
            BOOL issued = WriteFile(pipe, line, static_cast<DWORD>(strlen(line)), &written,
                                    &client->write_ov);
            if (!issued && GetLastError() == ERROR_IO_PENDING) {
                DWORD wait = WaitForSingleObject(client->write_event, 3000);
                if (wait == WAIT_OBJECT_0) {
                    DWORD transferred = 0;
                    ok = GetOverlappedResult(pipe, &client->write_ov, &transferred, FALSE) != FALSE;
                } else {
                    ok = false;
                    Log("event write timeout slot=%d: dropping client\n", slot);
                }
            } else if (!issued) {
                ok = false;
            }

            if (!ok) {
                InterlockedExchange(&client->closing, 1);
                CancelIoEx(pipe, &client->write_ov);
                CancelIoEx(pipe, &client->read_ov);
                LeaveCriticalSection(&client->write_lock);
                break;
            }
            LeaveCriticalSection(&client->write_lock);
        }
    }
}

static void StartEventSystem() {
    if (g_event_system_started) return;

    InitializeCriticalSection(&g_client_lock);
    InitializeCriticalSection(&g_hook_lock);
    bool ready = true;
    for (int i = 0; i < EVENT_CLIENT_SLOTS; ++i) {
        EventClient* client = &g_event_clients[i];
        InitializeCriticalSection(&client->write_lock);
        InitializeCriticalSection(&client->queue_lock);
        client->wake = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        client->read_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        client->write_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (!client->wake || !client->read_event || !client->write_event) ready = false;
        ZeroMemory(&client->read_ov, sizeof(client->read_ov));
        ZeroMemory(&client->write_ov, sizeof(client->write_ov));
        client->read_ov.hEvent = client->read_event;
        client->write_ov.hEvent = client->write_event;
        client->slot = i;
        client->active = false;
        client->closing = 0;
        client->pipe = nullptr;
        client->generation = 0;
        client->q_head = 0;
        client->q_count = 0;
    }
    if (!ready) {
        // 事件对象都建不出来时直接放弃事件通道：管道不创建，客户端会得到“管道不存在”并自行重试
        Log("event channel disabled: event creation failed\n");
        return;
    }
    g_event_system_started = true;

    for (int i = 0; i < EVENT_CLIENT_SLOTS; ++i) {
        HANDLE writer = CreateThread(nullptr, 0, EventWriterThread,
                                     reinterpret_cast<LPVOID>(static_cast<intptr_t>(i)), 0, nullptr);
        if (writer) CloseHandle(writer);
    }

    HANDLE server = CreateThread(nullptr, 0, EventServerThread, nullptr, 0, nullptr);
    if (server) CloseHandle(server);
    Log("event channel listening on %ls\n", EVENT_PIPE_NAME);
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

// 钩子归“调用 SetWindowsHookEx 的那个线程”所有：那个线程一退出，系统就把钩子撤掉，之后再也
// 不会触发（2026-12-06 实测：工作线程装完立刻退出 → 钩子零命中；同线程留着不退出 → 正常命中）。
// 所以装钩子这件事只在这个常驻线程上做；其它线程（管道线程、事件连接线程、热键线程）只允许
// 复用已挂好的钩子，需要挂载时通过 g_ui_attach_wake 请求这里动手并等结果。
static DWORD WINAPI UiHookOwnerThread(LPVOID) {
    InterlockedExchange(&g_ui_owner_tid, static_cast<LONG>(GetCurrentThreadId()));
    // 启动早期 CSP 可能还没建好主窗口、或 UI 线程还没进消息循环：几轮递增间隔重试。
    // 间隔小于冷静期（1.5 s）的那几次会被 AttachUiHook 直接拒掉、等于空转，只花一次判断。
    for (int i = 0; i < 4; ++i) {
        if (AttachUiHook()) break;
        Sleep(300 * (i + 1));
    }
    InterlockedIncrement(&g_ui_attach_gen);
    for (;;) {
        // 线程必须一直活着，钩子才不会被系统撤掉；空闲时只等唤醒事件。
        // 事件对象万一建不出来（内存耗尽）退化成 1 s 轮询，不能空转。
        if (g_ui_attach_wake) WaitForSingleObject(g_ui_attach_wake, INFINITE);
        else Sleep(1000);
        AttachUiHook();
        InterlockedIncrement(&g_ui_attach_gen);
    }
}

static DWORD WINAPI StartServers(LPVOID) {
    OpenLog();
    wchar_t module_path[MAX_PATH] = {};
    GetModuleFileNameW(g_instance, module_path, MAX_PATH);
    Log("plugin loaded module=%ls pid=%lu base=%p build-check=%u\n", module_path,
        GetCurrentProcessId(), reinterpret_cast<void*>(g_base), g_supported_build ? 1u : 0u);
    if (!g_ui_attach_wake) g_ui_attach_wake = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    HANDLE owner = CreateThread(nullptr, 0, UiHookOwnerThread, nullptr, 0, nullptr);
    if (owner) CloseHandle(owner);
    StartEventSystem();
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
