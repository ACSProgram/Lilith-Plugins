#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <tlhelp32.h>
#include <stdio.h>
#include <stdint.h>

static const wchar_t* LOG_PATH = L"F:\\Programs\\.Tests\\ClipStudioPaint\\probes\\main_color_setter_probe_v3.log";
static const uintptr_t WATCH_ADDRESSES[] = {
    0x7FF7E80D05C0, // wrapper taking (model, color-object)
    0x7FF7E80D06E0, // indexed PWColorSaver update
};
static FILE* g_log;
static PVOID g_veh;
static volatile LONG g_log_lock;
static volatile LONG g_hits;
static volatile LONG g_verify_logged;
static DWORD g_known_threads[4096];
static int g_known_count;

static void LogHit(PEXCEPTION_POINTERS exception) {
    if (InterlockedCompareExchange(&g_log_lock, 1, 0) != 0) return;
    CONTEXT* c = exception->ContextRecord;
    DWORD64 flags = c->Dr6;
    uintptr_t watched = 0;
    int slot = -1;
    for (int i = 0; i < 2; ++i) {
        if (flags & (1ull << i)) {
            watched = WATCH_ADDRESSES[i];
            slot = i;
        }
    }
    LONG count = InterlockedIncrement(&g_hits);
    if (g_log && count <= 40) {
        fprintf(g_log,
            "hit=%ld slot=%d tid=%lu watched=%p rip=%p rsp=%p rcx=%p rdx=%p r8=%p r9=%p rax=%p rbx=%p rsi=%p rdi=%p rbp=%p\n",
            count, slot, GetCurrentThreadId(), (void*)watched, (void*)c->Rip,
            (void*)c->Rsp, (void*)c->Rcx, (void*)c->Rdx, (void*)c->R8,
            (void*)c->R9, (void*)c->Rax, (void*)c->Rbx, (void*)c->Rsi,
            (void*)c->Rdi, (void*)c->Rbp);
        uintptr_t* stack = (uintptr_t*)c->Rsp;
        fprintf(g_log, "stack=");
        for (int i = 0; i < 28; ++i) fprintf(g_log, "%s%p", i ? "," : "", (void*)stack[i]);
        fputc('\n', g_log);

        uintptr_t input = slot == 0 ? c->Rdx : c->R8;
        unsigned char input_data[0x80] = {};
        SIZE_T bytes_read = 0;
        if (input && ReadProcessMemory(GetCurrentProcess(), (LPCVOID)input,
                                       input_data, sizeof(input_data), &bytes_read) && bytes_read) {
            fprintf(g_log, "input=%p bytes=%llu ", (void*)input, (unsigned long long)bytes_read);
            for (SIZE_T i = 0; i < bytes_read; ++i) fprintf(g_log, "%02X", input_data[i]);
            fputc('\n', g_log);
        }
        unsigned char model_data[0x100] = {};
        bytes_read = 0;
        if (c->Rcx && ReadProcessMemory(GetCurrentProcess(), (LPCVOID)c->Rcx,
                                        model_data, sizeof(model_data), &bytes_read) && bytes_read) {
            fprintf(g_log, "model=%p bytes=%llu ", (void*)c->Rcx, (unsigned long long)bytes_read);
            for (SIZE_T i = 0; i < bytes_read; ++i) fprintf(g_log, "%02X", model_data[i]);
            fputc('\n', g_log);
        }
        fflush(g_log);
    }
    c->Dr6 = 0;
    c->Dr0 = 0;
    c->Dr1 = 0;
    c->Dr2 = 0;
    c->Dr3 = 0;
    c->Dr7 = 0;
    InterlockedExchange(&g_log_lock, 0);
}

static LONG CALLBACK OnSingleStep(PEXCEPTION_POINTERS exception) {
    if (exception->ExceptionRecord->ExceptionCode != EXCEPTION_SINGLE_STEP) {
        return EXCEPTION_CONTINUE_SEARCH;
    }
    if ((exception->ContextRecord->Dr6 & 0x3) == 0) return EXCEPTION_CONTINUE_SEARCH;
    LogHit(exception);
    return EXCEPTION_CONTINUE_EXECUTION;
}

static bool ArmThread(DWORD tid) {
    HANDLE thread = OpenThread(THREAD_GET_CONTEXT | THREAD_SET_CONTEXT |
                               THREAD_SUSPEND_RESUME | THREAD_QUERY_INFORMATION,
                               FALSE, tid);
    if (!thread) return false;
    if (SuspendThread(thread) == (DWORD)-1) { CloseHandle(thread); return false; }
    CONTEXT context = {};
    context.ContextFlags = CONTEXT_ALL;
    bool ok = GetThreadContext(thread, &context) != FALSE;
    if (ok) {
        context.Dr0 = WATCH_ADDRESSES[0];
        context.Dr1 = WATCH_ADDRESSES[1];
        context.Dr2 = context.Dr3 = 0;
        context.Dr6 = 0;
        context.Dr7 = 0x5ull;
        ok = SetThreadContext(thread, &context) != FALSE;
        if (ok && InterlockedCompareExchange(&g_verify_logged, 1, 0) == 0 && g_log) {
            CONTEXT verify = {};
            verify.ContextFlags = CONTEXT_ALL;
            if (GetThreadContext(thread, &verify)) {
                fprintf(g_log, "verify tid=%lu dr0=%p dr1=%p dr7=%llX\n",
                    tid, (void*)verify.Dr0, (void*)verify.Dr1, (unsigned long long)verify.Dr7);
                fflush(g_log);
            }
        }
    }
    ResumeThread(thread);
    CloseHandle(thread);
    return ok;
}

static bool Remembered(DWORD tid) {
    for (int i = 0; i < g_known_count; ++i) if (g_known_threads[i] == tid) return true;
    return false;
}

static void ArmNewThreads(DWORD process_id) {
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snapshot == INVALID_HANDLE_VALUE) return;
    THREADENTRY32 entry = {};
    entry.dwSize = sizeof(entry);
    if (Thread32First(snapshot, &entry)) {
        do {
            if (entry.th32OwnerProcessID != process_id || Remembered(entry.th32ThreadID)) continue;
            if (g_known_count >= (int)(sizeof(g_known_threads) / sizeof(g_known_threads[0]))) break;
            if (ArmThread(entry.th32ThreadID)) g_known_threads[g_known_count++] = entry.th32ThreadID;
        } while (Thread32Next(snapshot, &entry));
    }
    CloseHandle(snapshot);
}

static DWORD WINAPI Install(void*) {
    g_veh = AddVectoredExceptionHandler(1, OnSingleStep);
    if (!g_veh) return 1;
    DWORD process_id = GetCurrentProcessId();
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snapshot == INVALID_HANDLE_VALUE) return 2;
    THREADENTRY32 entry = {};
    entry.dwSize = sizeof(entry);
    int armed = 0, failed = 0;
    DWORD current_thread = GetCurrentThreadId();
    if (Thread32First(snapshot, &entry)) {
        do {
            if (entry.th32OwnerProcessID == process_id && entry.th32ThreadID != current_thread) {
                if (ArmThread(entry.th32ThreadID)) {
                    ++armed;
                    if (g_known_count < 4096) g_known_threads[g_known_count++] = entry.th32ThreadID;
                } else ++failed;
            }
        } while (Thread32Next(snapshot, &entry));
    }
    CloseHandle(snapshot);
    if (g_log) {
        fprintf(g_log, "watch-ready pid=%lu armed_threads=%d failed_threads=%d addresses=%p,%p\n",
            process_id, armed, failed, (void*)WATCH_ADDRESSES[0], (void*)WATCH_ADDRESSES[1]);
        fflush(g_log);
    }
    while (true) { Sleep(250); ArmNewThreads(process_id); }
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
