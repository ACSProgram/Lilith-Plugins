#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdint.h>
#include <stdarg.h>

static const wchar_t* LOG_PATH = L"F:\\Programs\\.Tests\\ClipStudioPaint\\probes\\main_color_read_probe.log";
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
            !IsReadableProtection(region.Protect) || region.RegionSize < sizeof(uintptr_t)) {
            continue;
        }

        for (uintptr_t candidate = (begin + 7) & ~uintptr_t(7);
             candidate + 0x80 <= end; candidate += sizeof(uintptr_t)) {
            __try {
                if (*reinterpret_cast<uintptr_t*>(candidate) != expected_vtable) continue;
                auto* model = reinterpret_cast<volatile uint8_t*>(candidate);
                uint32_t index = *reinterpret_cast<volatile uint32_t*>(model + 0x70);
                uintptr_t saver_array = *reinterpret_cast<volatile uintptr_t*>(model + 0x58);
                if (index > 1 || !saver_array) continue;
                uintptr_t saver = saver_array + static_cast<uintptr_t>(index) * 0x60;
                uint32_t type = *reinterpret_cast<volatile uint32_t*>(saver + 8);
                if (type == 4) return candidate;
            } __except (EXCEPTION_EXECUTE_HANDLER) {
            }
        }
    }
    return 0;
}

static DWORD WINAPI ReadOnce(void*) {
    g_log = _wfopen(LOG_PATH, L"w");
    if (!g_log) return 1;

    HMODULE executable = GetModuleHandleW(nullptr);
    uintptr_t base = reinterpret_cast<uintptr_t>(executable);
    constexpr uintptr_t model_vtable_rva = 0x459D058;
    constexpr uintptr_t convert_to_four_channel_rva = 0x1BFE030;
    uintptr_t model = FindMainColorModel(base + model_vtable_rva);
    if (!model) {
        Log("model-not-found base=%p expected-vtable=%p\n", reinterpret_cast<void*>(base),
            reinterpret_cast<void*>(base + model_vtable_rva));
        fclose(g_log);
        g_log = nullptr;
        return 2;
    }

    uintptr_t saver_array = *reinterpret_cast<volatile uintptr_t*>(model + 0x58);
    uint32_t index = *reinterpret_cast<volatile uint32_t*>(model + 0x70);
    uintptr_t saver = saver_array + static_cast<uintptr_t>(index) * 0x60;
    uint32_t type = *reinterpret_cast<volatile uint32_t*>(saver + 8);
    uint32_t flags_before = *reinterpret_cast<volatile uint32_t*>(saver + 0x0C);
    Log("pid=%lu base=%p model=%p index=%u saver=%p type=%u flags=%u\n",
        GetCurrentProcessId(), reinterpret_cast<void*>(base), reinterpret_cast<void*>(model),
        index, reinterpret_cast<void*>(saver), type, flags_before);

    uint8_t rgb_value[12] = {};
    using ConvertToRgb = void(__fastcall*)(void*, void*);
    auto convert_to_rgb = reinterpret_cast<ConvertToRgb>(base + 0x1BFE280);
    __try {
        convert_to_rgb(reinterpret_cast<void*>(saver), rgb_value);
        uint32_t channels[3] = {};
        memcpy(channels, rgb_value, sizeof(channels));
        uint16_t rgb16[3] = {
            static_cast<uint16_t>(channels[0]),
            static_cast<uint16_t>(channels[1]),
            static_cast<uint16_t>(channels[2]),
        };
        Log("rgb-cache=%08X,%08X,%08X rgb16=%u,%u,%u rgb8=%u,%u,%u flags-after-rgb=%u\n",
            channels[0], channels[1], channels[2], rgb16[0], rgb16[1], rgb16[2],
            (rgb16[0] * 255u + 32767u) / 65535u,
            (rgb16[1] * 255u + 32767u) / 65535u,
            (rgb16[2] * 255u + 32767u) / 65535u,
            *reinterpret_cast<volatile uint32_t*>(saver + 0x0C));
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        Log("rgb-converter-exception=%08lX\n", GetExceptionCode());
    }

    uint8_t converted[16] = {};
    using ConvertToFourChannel = void(__fastcall*)(void*, void*);
    auto convert = reinterpret_cast<ConvertToFourChannel>(base + convert_to_four_channel_rva);
    __try {
        convert(reinterpret_cast<void*>(saver), converted);
        float channels[4] = {};
        memcpy(channels, converted, sizeof(channels));
        Log("converted=%08X%08X%08X%08X floats=%.9g,%.9g,%.9g,%.9g flags-after=%u\n",
            *reinterpret_cast<uint32_t*>(&converted[0]), *reinterpret_cast<uint32_t*>(&converted[4]),
            *reinterpret_cast<uint32_t*>(&converted[8]), *reinterpret_cast<uint32_t*>(&converted[12]),
            channels[0], channels[1], channels[2], channels[3],
            *reinterpret_cast<volatile uint32_t*>(saver + 0x0C));
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        Log("converter-exception=%08lX\n", GetExceptionCode());
    }

    fclose(g_log);
    g_log = nullptr;
    return 0;
}

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(instance);
        HANDLE worker = CreateThread(nullptr, 0, ReadOnce, nullptr, 0, nullptr);
        if (worker) CloseHandle(worker);
    }
    return TRUE;
}
