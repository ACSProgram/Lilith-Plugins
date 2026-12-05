#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <tlhelp32.h>
#include <stdio.h>
#include <stdlib.h>

int wmain(int argc, wchar_t** argv) {
    if (argc != 2) return 2;
    DWORD process_id = wcstoul(argv[1], nullptr, 10);
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snapshot == INVALID_HANDLE_VALUE) return 3;
    THREADENTRY32 entry = {};
    entry.dwSize = sizeof(entry);
    int cleared = 0;
    int failed = 0;
    if (Thread32First(snapshot, &entry)) {
        do {
            if (entry.th32OwnerProcessID != process_id) continue;
            HANDLE thread = OpenThread(THREAD_GET_CONTEXT | THREAD_SET_CONTEXT |
                                       THREAD_SUSPEND_RESUME | THREAD_QUERY_INFORMATION,
                                       FALSE, entry.th32ThreadID);
            if (!thread) {
                ++failed;
                continue;
            }
            if (SuspendThread(thread) == (DWORD)-1) {
                ++failed;
                CloseHandle(thread);
                continue;
            }
            CONTEXT context = {};
            context.ContextFlags = CONTEXT_ALL;
            bool ok = GetThreadContext(thread, &context) != FALSE;
            if (ok) {
                context.Dr0 = 0;
                context.Dr1 = 0;
                context.Dr2 = 0;
                context.Dr3 = 0;
                context.Dr6 = 0;
                context.Dr7 = 0;
                ok = SetThreadContext(thread, &context) != FALSE;
            }
            ResumeThread(thread);
            CloseHandle(thread);
            if (ok) ++cleared;
            else ++failed;
        } while (Thread32Next(snapshot, &entry));
    }
    CloseHandle(snapshot);
    wprintf(L"pid=%lu cleared=%d failed=%d\n", process_id, cleared, failed);
    return failed ? 1 : 0;
}
