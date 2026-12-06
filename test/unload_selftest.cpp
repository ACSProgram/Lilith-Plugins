// 只验证 UnloadBen3 的 HTTP 契约：POST /unload {"name":"BEN3"}。
// 用法：unload_selftest.exe [host] [port]
#include "../plugin/ben3_core.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <cstdio>
#include <string>

int main(int argc, char** argv) {
    SetLogPath(L"unload_selftest.log");

    Ben3Config cfg;
    cfg.host = L"127.0.0.1";
    cfg.port = 18767;
    if (argc >= 2) cfg.host = Utf8ToWide(argv[1]);
    if (argc >= 3) cfg.port = atoi(argv[2]);

    std::wstring err;
    bool ok = UnloadBen3(cfg, err);
    printf("unload: %s\n", ok ? "PASS" : "FAIL");
    if (!ok)
        printf("error: %ls\n", err.c_str());
    return ok ? 0 : 1;
}
