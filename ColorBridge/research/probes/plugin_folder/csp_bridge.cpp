// csp_bridge.dll —— 只读探针（带正版插件所需的版本资源与导出）
// 不做断点、不写内存；只定位内部颜色缓冲并记录其值
#define _CRT_SECURE_NO_WARNINGS
#include <windows.h>
#include <stdio.h>
#include <stdint.h>
#include <vector>

#define LOGPATH L"F:\\Programs\\.Tests\\ClipStudioPaint\\probe.log"

static FILE* g_fp = nullptr;
static CRITICAL_SECTION g_cs;
static uint64_t g_base = 0, g_xyz = 0;

static void Log(const char* fmt, ...) {
    if (!g_fp) return;
    EnterCriticalSection(&g_cs);
    va_list ap; va_start(ap, fmt);
    vfprintf(g_fp, fmt, ap);
    va_end(ap);
    fflush(g_fp);
    LeaveCriticalSection(&g_cs);
}

static uint64_t TryRead64(uint64_t a) {
    __try { return *(volatile uint64_t*)a; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}
static float TryReadF32(uint64_t a) {
    __try { return *(volatile float*)a; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return -1.0f; }
}
static uint32_t TryRead32(uint64_t a) {
    __try { return *(volatile uint32_t*)a; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return 0xFFFFFFFF; }
}

static void PeInfo(uint64_t* rdata_lo, uint64_t* rdata_hi) {
    uint8_t* b = (uint8_t*)g_base;
    uint32_t pe = *(uint32_t*)(b + 0x3C);
    uint16_t nsec = *(uint16_t*)(b + pe + 6);
    uint16_t optsz = *(uint16_t*)(b + pe + 20);
    uint8_t* sec = b + pe + 24 + optsz;
    *rdata_lo = ~0ull; *rdata_hi = 0;
    for (int i = 0; i < nsec; i++, sec += 40) {
        char nm[9] = {0};
        memcpy(nm, sec, 8);
        uint32_t vs = *(uint32_t*)(sec + 8), va = *(uint32_t*)(sec + 12);
        if (!strcmp(nm, ".rdata")) { *rdata_lo = g_base + va; *rdata_hi = *rdata_lo + vs; }
    }
}

static int MemEq(uint64_t p, const char* s, size_t n) {
    __try { return memcmp((void*)p, s, n) == 0; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}

static uint64_t FindVtable(const char* mangled) {
    uint64_t rl, rh; PeInfo(&rl, &rh);
    if (rh <= rl) return 0;
    size_t len = strlen(mangled);
    uint64_t td = 0;
    for (uint64_t p = rl; p + len < rh; p++) {
        if (((uint8_t*)p)[0] != 0x2E) continue;
        if (MemEq(p, mangled, len)) { td = p; break; }
    }
    if (!td) return 0;
    uint32_t td_rva = (uint32_t)(td - g_base);
    for (uint64_t p = rl; p + 4 < rh; p += 4) {
        if (TryRead32(p) != td_rva) continue;
        uint64_t col = p - 0xC;
        if (TryRead32(col) == 1 && TryRead32(col + 0xC) == td_rva) return col + 8;
    }
    return 0;
}

static int ScanPageQ(uint64_t vt, uint64_t page, int n, std::vector<uint64_t>* out) {
    __try {
        uint8_t* q = (uint8_t*)page;
        for (int i = 0; i + 8 <= n; i += 8)
            if (*(uint64_t*)(q + i) == vt) out->push_back(page + i);
        return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}

static void FindInstances(uint64_t vt, std::vector<uint64_t>* out, int limit) {
    uint64_t addr = 0x10000;
    MEMORY_BASIC_INFORMATION mbi;
    while (addr < 0x7FFFFFFF0000ull && (int)out->size() < limit) {
        if (!VirtualQuery((void*)addr, &mbi, sizeof(mbi))) break;
        uint64_t ba = (uint64_t)mbi.BaseAddress, sz = mbi.RegionSize;
        addr = ba + sz;
        if (mbi.State != MEM_COMMIT) continue;
        if (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) continue;
        for (uint64_t p = ba; p + 8 <= ba + sz; p += 0x1000) {
            int n = (int)((ba + sz - p) > 0x1000 ? 0x1000 : (ba + sz - p));
            if (!ScanPageQ(vt, p, n, out)) break;
            if ((int)out->size() >= limit) return;
        }
    }
}

static DWORD WINAPI Worker(LPVOID) {
    Log("== csp_bridge loaded tick=%lu\n", GetTickCount());
    Sleep(15000);
    g_base = (uint64_t)GetModuleHandleW(nullptr);
    Log("base=%016llx\n", (unsigned long long)g_base);

    const char* names[2] = {
        ".?AVPWICCColorManagementModule@Planeswalker@@",
        ".?AVPWCurrentColorManager@Planeswalker@@",
    };
    uint64_t vt = 0;
    for (int i = 0; i < 2 && !vt; i++) {
        vt = FindVtable(names[i]);
        Log("RTTI %s -> %016llx\n", names[i], (unsigned long long)vt);
    }
    if (!vt) { Log("rtti fail\n"); return 0; }

    std::vector<uint64_t> inst;
    FindInstances(vt, &inst, 24);
    Log("instances=%d\n", (int)inst.size());
    for (size_t i = 0; i < inst.size() && !g_xyz; i++) {
        uint64_t p40 = TryRead64(inst[i] + 0x40);
        if (p40 > 0x10000 && p40 < 0x7FFFFFFF0000ull) {
            float x = TryReadF32(p40 + 0xE0), y = TryReadF32(p40 + 0xE4), z = TryReadF32(p40 + 0xE8);
            Log("  inst[%d]=%016llx +40=%016llx v=(%.4f %.4f %.4f)\n", (int)i,
                (unsigned long long)inst[i], (unsigned long long)p40, x, y, z);
            if (x >= -0.001f && x <= 1.2f && y >= -0.001f && y <= 1.2f && z >= -0.001f && z <= 1.2f)
                g_xyz = p40 + 0xE0;
        }
    }
    if (!g_xyz) { Log("xyz not found\n"); return 0; }
    Log("XYZ=%016llx\n", (unsigned long long)g_xyz);

    for (int i = 0; i < 3000; i++) {
        Log("[t=%d] xyz=(%.4f %.4f %.4f)\n", i,
            TryReadF32(g_xyz), TryReadF32(g_xyz + 4), TryReadF32(g_xyz + 8));
        Sleep(1500);
    }
    return 0;
}

extern "C" __declspec(dllexport) long long TriglavPluginCall(void*, void*, void*, void*) {
    return 0;
}

BOOL WINAPI DllMain(HINSTANCE, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        InitializeCriticalSection(&g_cs);
        g_fp = _wfopen(LOGPATH, L"w");
        HANDLE h = CreateThread(nullptr, 0, Worker, nullptr, 0, nullptr);
        if (h) CloseHandle(h);
    }
    return TRUE;
}
