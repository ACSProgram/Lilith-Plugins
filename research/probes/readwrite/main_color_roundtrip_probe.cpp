#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdint.h>
#include <stdarg.h>

static const wchar_t* LOG_PATH = L"F:\\Programs\\.Tests\\ClipStudioPaint\\probes\\main_color_roundtrip_probe.log";
static FILE* g_log;

static void Log(const char* format, ...) {
    if (!g_log) return;
    va_list args;
    va_start(args, format);
    vfprintf(g_log, format, args);
    va_end(args);
    fflush(g_log);
}

static bool IsReadableProtection(DWORD protection) {
    protection &= 0xFF;
    return protection == PAGE_READONLY || protection == PAGE_READWRITE ||
           protection == PAGE_WRITECOPY || protection == PAGE_EXECUTE_READ ||
           protection == PAGE_EXECUTE_READWRITE || protection == PAGE_EXECUTE_WRITECOPY;
}

static uintptr_t FindMainColorModel(uintptr_t expected_vtable) {
    SYSTEM_INFO system_info = {};
    GetSystemInfo(&system_info);
    uintptr_t address = reinterpret_cast<uintptr_t>(system_info.lpMinimumApplicationAddress);
    uintptr_t maximum = reinterpret_cast<uintptr_t>(system_info.lpMaximumApplicationAddress);
    MEMORY_BASIC_INFORMATION region = {};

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
                auto* model = reinterpret_cast<volatile uint8_t*>(candidate);
                uint32_t index = *reinterpret_cast<volatile uint32_t*>(model + 0x70);
                uintptr_t saver_array = *reinterpret_cast<volatile uintptr_t*>(model + 0x58);
                if (index > 1 || !saver_array) continue;
                uintptr_t saver = saver_array + static_cast<uintptr_t>(index) * 0x60;
                if (*reinterpret_cast<volatile uint32_t*>(saver + 8) == 4) return candidate;
            } __except (EXCEPTION_EXECUTE_HANDLER) {
            }
        }
    }
    return 0;
}

static bool ReadRgb(uintptr_t model, uintptr_t converter, uint16_t rgb[3]) {
    auto* model_bytes = reinterpret_cast<volatile uint8_t*>(model);
    uint32_t index = *reinterpret_cast<volatile uint32_t*>(model_bytes + 0x70);
    uintptr_t saver_array = *reinterpret_cast<volatile uintptr_t*>(model_bytes + 0x58);
    uintptr_t saver = saver_array + static_cast<uintptr_t>(index) * 0x60;
    uint8_t value[12] = {};
    using ConvertToRgb = void(__fastcall*)(void*, void*);
    reinterpret_cast<ConvertToRgb>(converter)(reinterpret_cast<void*>(saver), value);
    for (int i = 0; i < 3; ++i) {
        uint32_t word = 0;
        memcpy(&word, value + i * 4, sizeof(word));
        rgb[i] = static_cast<uint16_t>(word);
    }
    return true;
}

static DWORD WINAPI RunProbe(void*) {
    g_log = _wfopen(LOG_PATH, L"w");
    if (!g_log) return 1;
    uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    uintptr_t model = FindMainColorModel(base + 0x459D058);
    if (!model) {
        Log("model-not-found base=%p\n", reinterpret_cast<void*>(base));
        fclose(g_log);
        g_log = nullptr;
        return 2;
    }

    uintptr_t saver_array = *reinterpret_cast<volatile uintptr_t*>(model + 0x58);
    uint32_t index = *reinterpret_cast<volatile uint32_t*>(model + 0x70);
    uintptr_t saver = saver_array + static_cast<uintptr_t>(index) * 0x60;
    uint8_t hsl[16] = {};
    uint16_t before[3] = {};
    uint16_t test_color[3] = {};
    uint16_t after[3] = {};
    using ConvertToHsl = void(__fastcall*)(void*, void*);
    using SetFromHsl = void(__fastcall*)(void*, void*);
    auto to_hsl = reinterpret_cast<ConvertToHsl>(base + 0x1BFE030);
    auto set_from_hsl = reinterpret_cast<SetFromHsl>(base + 0x1C005A0);
    uintptr_t to_rgb = base + 0x1BFE280;

    __try {
        ReadRgb(model, to_rgb, before);
        to_hsl(reinterpret_cast<void*>(saver), hsl);
        Log("before-rgb16=%u,%u,%u hsl-bytes=", before[0], before[1], before[2]);
        for (unsigned char byte : hsl) Log("%02X", byte);
        Log("\n");

        uint32_t red[4] = { 0x00000000, 0xFFFFFFFF, 0x80008000, 0 };
        set_from_hsl(reinterpret_cast<void*>(model), red);
        ReadRgb(model, to_rgb, test_color);
        Log("red-test-rgb8=%u,%u,%u\n",
            (test_color[0] * 255u + 32767u) / 65535u,
            (test_color[1] * 255u + 32767u) / 65535u,
            (test_color[2] * 255u + 32767u) / 65535u);

        set_from_hsl(reinterpret_cast<void*>(model), hsl);
        ReadRgb(model, to_rgb, after);
        Log("restored-rgb16=%u,%u,%u restored-rgb8=%u,%u,%u\n",
            after[0], after[1], after[2],
            (after[0] * 255u + 32767u) / 65535u,
            (after[1] * 255u + 32767u) / 65535u,
            (after[2] * 255u + 32767u) / 65535u);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        Log("roundtrip-exception=%08lX\n", GetExceptionCode());
    }

    fclose(g_log);
    g_log = nullptr;
    return 0;
}

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(instance);
        HANDLE worker = CreateThread(nullptr, 0, RunProbe, nullptr, 0, nullptr);
        if (worker) CloseHandle(worker);
    }
    return TRUE;
}
