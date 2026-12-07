# ClipStudioPaint 颜色桥

给 CLIP STUDIO PAINT EX 5.1.1.0 x64 提供"外部进程读写主色/副色、读取颜色历史"的能力。不依赖官方 SDK（官方 SDK 没有颜色接口），通过进程内 DLL + 本机命名管道（JSON Lines）实现。

## 当前状态

**0.8.0**，可用。插件形态与注入形态都可读写。插件形态（`WH_GETMESSAGE` 钩子编组、钩子只由常驻线程安装、不子类化主窗口）已在 v10 构建上实机验证 `ping`/`get`/`get_sub`/`set`/`set_sub`/`status`/`history` 的往返与写后读回，同一连接连发 200 次 `get` p50 0.05 ms（过程记录见 `docs/archive/bridge-tests-and-incidents.md`）。

## 目录

```
bridge/
  plugin/              插件形态源码 + 版本资源（交付形态）
  src/                 注入形态源码（开发调试）
  build/               编译脚本（产物不入库）
  client/              Python 客户端
  bench/               延迟基准
research/              逆向部分：工具、关键探针源码、证据数据
docs/
  reverse-engineering.md   逆向结论（RVA 表、排除清单、失败经验）
  bridge.md                桥接架构、协议、插件细节、实测数据
  archive/                 原始过程记录
```

## 快速开始（插件形态）

```bat
bridge\build\compile_plugin.bat
:: 把 bridge\build\plugin\CSPColorBridge.dll 复制到
::   D:\Painting\CELSYS\CLIP STUDIO 1.5\CLIP STUDIO PAINT\PlugIn\PAINT\
:: 然后重启 CSP

python bridge\client\csp_main_color_client.py get
python bridge\client\csp_main_color_client.py get-sub
python bridge\client\csp_main_color_client.py status
python bridge\client\csp_main_color_client.py history --limit 20
python bridge\client\csp_main_color_client.py set 120 80 200
python bridge\client\csp_main_color_client.py set-sub 30 30 30
python bridge\client\csp_event_client.py --keys S
```

最后一条是事件通道：独立管道 `\\.\pipe\CSPColorBridgeEvents`，注册热键后按一下自测（只在 CSP 前台生效）。

插件会按“成功初始化”返回（不注册任何滤镜），CSP 启动时不再弹插件提示框（已实机验证）。

开发调试用注入形态，改代码不必重启 CSP：

```bat
bridge\build\compile_bridge.bat
python research\tools\inject.py bridge\build\csp_main_color_bridge.dll
python bridge\bench\bench_client.py
```

## 重要结论

- 主色不是可读写的数值字段，必须走 CSP 内部的 saver 读取函数（RVA `0x1BFE280`）和 type 1 提交函数（RVA `0x1C00B40`，第二参数是槽索引）。副色是同一数组的索引 1。
- 插件 DLL 必须带 `VERSIONINFO` 版本资源，否则 CSP 拒绝加载；**具体位号不敏感**——本插件用 `CELSYS 5.1.2.0`，三个滤镜插件用 `Lilith 0.x`，都能加载。`TriglavPluginCall` 对 `0x101` 按成功初始化返回（写不透明实例、不注册滤镜），CSP 才不会弹提示框。
- 全内存 RGB/Lab/XYZ 搜索、ICC PCS 缓存、已列出的 vtable 槽 hook 均已排除，不要重复。详见 `docs/reverse-engineering.md` 第 5、6 节。
- 版本锁定 5.1.1.0：升级后桥接会校验失败并拒绝调用，不会乱写。
- 热键走独立事件通道（`docs/bridge.md` §10）：低层键盘钩子装在本进程，只处理 CSP 前台时的按键，不是全局热键；修饰键精确匹配，没有绑定时不装钩子。事件用重叠写推送，客户端不读不会拖住 CSP。已实机验证（投递、`Ctrl+S` 不误触、多客户端隔离、编辑态门控）。
- **不要子类化 CSP 主窗口的 WndProc**：它已经被 comctl32 子类化链接管，裸 `SetWindowLongPtr(GWLP_WNDPROC)` 会让链以插件过程收尾并自我递归，CSP 直接栈溢出（dump 与故障过程见 `docs/archive/bridge-tests-and-incidents.md`）。UI 线程编组改用该线程上的 `WH_GETMESSAGE` 钩子。
- **钩子必须由常驻线程安装，且只许一个线程装**：`SetWindowsHookEx` 的钩子归调用它的线程所有，那个线程一退出系统就撤掉、之后永不触发。早期挂载和所有重挂都只发生在 `UiHookOwnerThread`，其它线程只复用或请求它动手（`docs/archive/bridge-tests-and-incidents.md`）。

## 维护

仓库由 agent 维护，规则见 `AGENTS.md`。
