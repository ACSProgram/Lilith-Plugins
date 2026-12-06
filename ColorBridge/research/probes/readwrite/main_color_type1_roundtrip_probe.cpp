#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>

static const wchar_t* LOG_PATH = L"F:\\Programs\\.Tests\\ClipStudioPaint\\probes\\main_color_type1_roundtrip_probe.log";

static bool Readable(DWORD protection) {
    protection &= 0xFF;
    return protection == PAGE_READONLY || protection == PAGE_READWRITE ||
           protection == PAGE_WRITECOPY || protection == PAGE_EXECUTE_READ ||
           protection == PAGE_EXECUTE_READWRITE || protection == PAGE_EXECUTE_WRITECOPY;
}

static uintptr_t FindModel(uintptr_t vtable) {
    SYSTEM_INFO info = {};
    GetSystemInfo(&info);
    uintptr_t address = reinterpret_cast<uintptr_t>(info.lpMinimumApplicationAddress);
    uintptr_t maximum = reinterpret_cast<uintptr_t>(info.lpMaximumApplicationAddress);
    MEMORY_BASIC_INFORMATION region = {};
    while (address < maximum) {
        if (!VirtualQuery(reinterpret_cast<void*>(address), &region, sizeof(region))) break;
        uintptr_t begin = reinterpret_cast<uintptr_t>(region.BaseAddress);
        uintptr_t end = begin + region.RegionSize;
        address = end;
        if (region.State != MEM_COMMIT || (region.Protect & (PAGE_NOACCESS | PAGE_GUARD)) ||
            !Readable(region.Protect) || region.RegionSize < 0x80) continue;
        for (uintptr_t candidate = (begin + 7) & ~uintptr_t(7);
             candidate + 0x80 <= end; candidate += sizeof(uintptr_t)) {
            __try {
                if (*reinterpret_cast<uintptr_t*>(candidate) != vtable) continue;
                uint32_t index = *reinterpret_cast<volatile uint32_t*>(candidate + 0x70);
                uintptr_t array = *reinterpret_cast<volatile uintptr_t*>(candidate + 0x58);
                if (index <= 1 && array) return candidate;
            } __except (EXCEPTION_EXECUTE_HANDLER) {
            }
        }
    }
    return 0;
}

static void ReadMainRgb(uintptr_t model, uint32_t* channels, uint32_t* type, uint32_t* flags) {
    uint32_t index = *reinterpret_cast<volatile uint32_t*>(model + 0x70);
    uintptr_t array = *reinterpret_cast<volatile uintptr_t*>(model + 0x58);
    uintptr_t saver = array + static_cast<uintptr_t>(index) * 0x60;
    *type = *reinterpret_cast<volatile uint32_t*>(saver + 8);
    *flags = *reinterpret_cast<volatile uint32_t*>(saver + 0x0C);
    memcpy(channels, reinterpret_cast<void*>(saver + 0x10), 3 * sizeof(uint32_t));
}

static DWORD WINAPI Probe(LPVOID) {
    FILE* log = _wfopen(LOG_PATH, L"w");
    if (!log) return 1;
    uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    uintptr_t model = FindModel(base + 0x459D058);
    if (!model) {
        fprintf(log, "model-not-found base=%p\n", reinterpret_cast<void*>(base));
        fclose(log);
        return 2;
    }

    uint32_t before[3] = {}, after[3] = {};
    uint32_t type_before = 0, flags_before = 0, type_after = 0, flags_after = 0;
    ReadMainRgb(model, before, &type_before, &flags_before);
    uint32_t index = *reinterpret_cast<volatile uint32_t*>(model + 0x70);
    using SetFromType1 = void(__fastcall*)(void*, uint32_t, void*, uint32_t, uint32_t);
    auto setter = reinterpret_cast<SetFromType1>(base + 0x1C00B40);
    __try {
        setter(reinterpret_cast<void*>(model), index, before, 0, 0);
        ReadMainRgb(model, after, &type_after, &flags_after);
        fprintf(log,
            "pid=%lu base=%p model=%p index=%u before-type=%u before-flags=%u before=%08X,%08X,%08X after-type=%u after-flags=%u after=%08X,%08X,%08X\n",
            GetCurrentProcessId(), reinterpret_cast<void*>(base), reinterpret_cast<void*>(model), index,
            type_before, flags_before, before[0], before[1], before[2],
            type_after, flags_after, after[0], after[1], after[2]);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        fprintf(log, "setter-exception=%08lX\n", GetExceptionCode());
    }
    fflush(log);
    fclose(log);
    return 0;
}

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(instance);
        HANDLE worker = CreateThread(nullptr, 0, Probe, nullptr, 0, nullptr);
        if (worker) CloseHandle(worker);
    }
    return TRUE;
}
