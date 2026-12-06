#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <tlhelp32.h>
#include <stdio.h>
#include <stdint.h>

static const wchar_t* LOG_PATH = L"F:\\Programs\\.Tests\\ClipStudioPaint\\probes\\main_color_input_capture_probe_v3.log";
static volatile LONG g_captured;
static volatile LONG g_log_lock;
static uintptr_t g_setter_address;
static FILE* g_log;
static DWORD g_known_threads[4096];
static int g_known_count;

static void LogCapture(PEXCEPTION_POINTERS exception) {
    CONTEXT* context = exception->ContextRecord;
    context->Dr0 = 0;
    context->Dr6 &= ~1ull;
    context->Dr7 &= ~3ull;

    if (InterlockedCompareExchange(&g_captured, 1, 0) != 0) return;
    if (InterlockedCompareExchange(&g_log_lock, 1, 0) != 0) return;

    uintptr_t model = static_cast<uintptr_t>(context->Rcx);
    uintptr_t input = static_cast<uintptr_t>(context->Rdx);
    uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    uint32_t index = 0xFFFFFFFF;
    uintptr_t saver_array = 0;
    uint32_t saver_type = 0xFFFFFFFF;
    if (model) {
        ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<void*>(model + 0x70),
                          &index, sizeof(index), nullptr);
        ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<void*>(model + 0x58),
                          &saver_array, sizeof(saver_array), nullptr);
        if (saver_array && index <= 1) {
            ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<void*>(saver_array + index * 0x60 + 8),
                              &saver_type, sizeof(saver_type), nullptr);
        }
    }

    if (g_log) {
        fprintf(g_log, "captured pid=%lu tid=%lu base=%p setter=%p model=%p index=%u saver-type=%u input=%p rsp=%p\n",
            GetCurrentProcessId(), GetCurrentThreadId(), reinterpret_cast<void*>(base),
            reinterpret_cast<void*>(g_setter_address), reinterpret_cast<void*>(model), index,
            saver_type, reinterpret_cast<void*>(input), reinterpret_cast<void*>(context->Rsp));
        uint8_t bytes[0x80] = {};
        SIZE_T read = 0;
        if (input && ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<void*>(input),
                                      bytes, sizeof(bytes), &read)) {
            fprintf(g_log, "input-bytes=%llu ", static_cast<unsigned long long>(read));
            for (SIZE_T i = 0; i < read; ++i) fprintf(g_log, "%02X", bytes[i]);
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

static LONG CALLBACK OnSingleStep(PEXCEPTION_POINTERS exception) {
    if (exception->ExceptionRecord->ExceptionCode != EXCEPTION_SINGLE_STEP ||
        (exception->ContextRecord->Dr6 & 1) == 0) return EXCEPTION_CONTINUE_SEARCH;
    LogCapture(exception);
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
        context.Dr0 = g_setter_address;
        context.Dr6 &= ~1ull;
        context.Dr7 = (context.Dr7 & ~0xFull) | 1ull;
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
    g_setter_address = base + 0x1C006C0;
    PVOID handler = AddVectoredExceptionHandler(1, OnSingleStep);
    if (!handler) return 1;

    DWORD process_id = GetCurrentProcessId();
    int armed = ArmCurrentThreads(process_id);
    if (g_log) {
        fprintf(g_log, "ready pid=%lu installer_tid=%lu base=%p setter=%p armed=%d\n",
            process_id, GetCurrentThreadId(), reinterpret_cast<void*>(base),
            reinterpret_cast<void*>(g_setter_address), armed);
        fflush(g_log);
    }

    while (InterlockedCompareExchange(&g_captured, 0, 0) == 0) {
        Sleep(250);
        ArmCurrentThreads(process_id);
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
