#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <tlhelp32.h>
#include <stdio.h>
#include <stdint.h>

static const wchar_t* LOG_PATH = L"F:\\Programs\\.Tests\\ClipStudioPaint\\probes\\main_color_route_capture_probe.log";
static const uintptr_t WATCH_RVAS[4] = { 0x1C005A0, 0x1C005C0, 0x1C005E0, 0x1C003E0 };
static const char* WATCH_NAMES[4] = { "set-05a0", "set-05c0", "set-05e0", "commit-03e0" };
static uintptr_t g_watch_addresses[4];
static volatile LONG g_hits;
static volatile LONG g_log_lock;
static FILE* g_log;
static DWORD g_known_threads[4096];
static int g_known_count;

static void LogHit(PEXCEPTION_POINTERS exception) {
    CONTEXT* context = exception->ContextRecord;
    DWORD64 hit_mask = context->Dr6 & 0xF;
    for (int slot = 0; slot < 4; ++slot) {
        if ((hit_mask & (1ull << slot)) == 0) continue;
        switch (slot) {
        case 0: context->Dr0 = 0; break;
        case 1: context->Dr1 = 0; break;
        case 2: context->Dr2 = 0; break;
        case 3: context->Dr3 = 0; break;
        }
        context->Dr7 &= ~(1ull << (slot * 2));
        LONG hit = InterlockedIncrement(&g_hits);
        if (InterlockedCompareExchange(&g_log_lock, 1, 0) != 0) continue;

        uintptr_t model = static_cast<uintptr_t>(context->Rcx);
        uintptr_t input = slot == 3 ? static_cast<uintptr_t>(context->R8) :
                                     static_cast<uintptr_t>(context->Rdx);
        uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
        uint32_t index = 0xFFFFFFFF;
        uintptr_t saver_array = 0;
        uint32_t current_type = 0xFFFFFFFF;
        if (model) {
            ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<void*>(model + 0x70),
                              &index, sizeof(index), nullptr);
            ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<void*>(model + 0x58),
                              &saver_array, sizeof(saver_array), nullptr);
            if (saver_array && index <= 1) {
                ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<void*>(saver_array + index * 0x60 + 8),
                                  &current_type, sizeof(current_type), nullptr);
            }
        }

        if (g_log) {
            fprintf(g_log,
                "hit=%ld route=%s tid=%lu base=%p address=%p model=%p index=%u current-type=%u rdx=%p r8=%p rsp=%p\n",
                hit, WATCH_NAMES[slot], GetCurrentThreadId(), reinterpret_cast<void*>(base),
                reinterpret_cast<void*>(g_watch_addresses[slot]), reinterpret_cast<void*>(model),
                index, current_type, reinterpret_cast<void*>(context->Rdx),
                reinterpret_cast<void*>(context->R8), reinterpret_cast<void*>(context->Rsp));

            size_t bytes_to_read = slot == 3 ? 0x60 : 0x80;
            uint8_t bytes[0x80] = {};
            SIZE_T bytes_read = 0;
            if (input && ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<void*>(input),
                                          bytes, bytes_to_read, &bytes_read)) {
                fprintf(g_log, "%s-bytes=%llu ", slot == 3 ? "saver" : "input",
                    static_cast<unsigned long long>(bytes_read));
                for (SIZE_T i = 0; i < bytes_read; ++i) fprintf(g_log, "%02X", bytes[i]);
                fputc('\n', g_log);
            }
            uintptr_t stack[24] = {};
            SIZE_T stack_read = 0;
            if (ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<void*>(context->Rsp),
                                  stack, sizeof(stack), &stack_read)) {
                fprintf(g_log, "stack=");
                for (size_t i = 0; i < stack_read / sizeof(uintptr_t); ++i)
                    fprintf(g_log, "%s%p", i ? "," : "", reinterpret_cast<void*>(stack[i]));
                fputc('\n', g_log);
            }
            fflush(g_log);
        }
        InterlockedExchange(&g_log_lock, 0);
    }
    context->Dr6 &= ~0xFull;
}

static LONG CALLBACK OnSingleStep(PEXCEPTION_POINTERS exception) {
    if (exception->ExceptionRecord->ExceptionCode != EXCEPTION_SINGLE_STEP ||
        (exception->ContextRecord->Dr6 & 0xF) == 0) return EXCEPTION_CONTINUE_SEARCH;
    LogHit(exception);
    return EXCEPTION_CONTINUE_EXECUTION;
}

static bool ArmThread(DWORD thread_id) {
    HANDLE thread = OpenThread(THREAD_GET_CONTEXT | THREAD_SET_CONTEXT |
                               THREAD_SUSPEND_RESUME | THREAD_QUERY_INFORMATION,
                               FALSE, thread_id);
    if (!thread) return false;
    if (SuspendThread(thread) == static_cast<DWORD>(-1)) {
        CloseHandle(thread);
        return false;
    }
    CONTEXT context = {};
    context.ContextFlags = CONTEXT_DEBUG_REGISTERS;
    bool ok = GetThreadContext(thread, &context) != FALSE;
    if (ok) {
        context.Dr0 = g_watch_addresses[0];
        context.Dr1 = g_watch_addresses[1];
        context.Dr2 = g_watch_addresses[2];
        context.Dr3 = g_watch_addresses[3];
        context.Dr6 &= ~0xFull;
        context.Dr7 = (context.Dr7 & ~0xFFull) | 0x55ull;
        ok = SetThreadContext(thread, &context) != FALSE;
    }
    ResumeThread(thread);
    CloseHandle(thread);
    return ok;
}

static bool WasSeen(DWORD thread_id) {
    for (int i = 0; i < g_known_count; ++i) {
        if (g_known_threads[i] == thread_id) return true;
    }
    return false;
}

static int ArmCurrentThreads(DWORD process_id) {
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snapshot == INVALID_HANDLE_VALUE) return -1;
    THREADENTRY32 entry = {};
    entry.dwSize = sizeof(entry);
    int armed = 0;
    DWORD current_thread = GetCurrentThreadId();
    if (Thread32First(snapshot, &entry)) {
        do {
            if (entry.th32OwnerProcessID != process_id || entry.th32ThreadID == current_thread ||
                WasSeen(entry.th32ThreadID)) continue;
            if (g_known_count >= static_cast<int>(sizeof(g_known_threads) / sizeof(g_known_threads[0]))) break;
            if (ArmThread(entry.th32ThreadID)) {
                g_known_threads[g_known_count++] = entry.th32ThreadID;
                ++armed;
            }
        } while (Thread32Next(snapshot, &entry));
    }
    CloseHandle(snapshot);
    return armed;
}

static DWORD WINAPI Install(LPVOID) {
    uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    for (int i = 0; i < 4; ++i) g_watch_addresses[i] = base + WATCH_RVAS[i];
    if (!AddVectoredExceptionHandler(1, OnSingleStep)) return 1;
    int armed = ArmCurrentThreads(GetCurrentProcessId());
    if (g_log) {
        fprintf(g_log, "ready pid=%lu installer_tid=%lu base=%p addresses=%p,%p,%p,%p armed=%d\n",
            GetCurrentProcessId(), GetCurrentThreadId(), reinterpret_cast<void*>(base),
            reinterpret_cast<void*>(g_watch_addresses[0]), reinterpret_cast<void*>(g_watch_addresses[1]),
            reinterpret_cast<void*>(g_watch_addresses[2]), reinterpret_cast<void*>(g_watch_addresses[3]), armed);
        fflush(g_log);
    }
    while (InterlockedCompareExchange(&g_hits, 0, 0) == 0) {
        Sleep(250);
        ArmCurrentThreads(GetCurrentProcessId());
    }
    return 0;
}

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(instance);
        g_log = _wfopen(LOG_PATH, L"w");
        HANDLE worker = CreateThread(nullptr, 0, Install, nullptr, 0, nullptr);
        if (worker) CloseHandle(worker);
    }
    return TRUE;
}
