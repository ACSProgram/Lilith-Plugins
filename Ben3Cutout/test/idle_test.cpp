// 只测插件侧空闲线程：把 ben3_cutout.cpp 直接编进测试程序，
// 启动 PluginState 的 idle 线程，等它向 mock 服务发 /unload。
#include "../plugin/ben3_cutout.cpp"

#include <cstdio>

int main() {
    SetLogPath(L"idle_test.log");

    PluginState st;
    st.cfg.host = L"127.0.0.1";
    st.cfg.port = 18768;
    st.cfg.autoLoad = true;
    st.cfg.idleUnloadMs = 1500; // 1.5 秒空闲就卸载，便于测试
    st.modelLoaded = true;

    st.StartIdleUnload();
    Sleep(4000);
    st.StopIdleUnload();

    printf("idle test done\n");
    return 0;
}
