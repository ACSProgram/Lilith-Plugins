// 只测 CSP 退出路径：PluginState 析构前调用 UnloadOnTerminate，向 mock 服务发 /unload。
#include "../plugin/ben3_cutout.cpp"

#include <cstdio>

int main() {
    SetLogPath(L"terminate_test.log");

    PluginState st;
    st.cfg.host = L"127.0.0.1";
    st.cfg.port = 18769;
    st.cfg.autoLoad = true;
    st.cfg.idleUnloadMs = 0; // 关闭后台线程，只测退出卸载
    st.modelLoaded = true;

    st.UnloadOnTerminate();

    printf("terminate test done\n");
    return 0;
}
