# 主色桥接实现

两种形态，共用同一套代码和协议：

- **插件形态（交付形态）**：`CSPColorBridge.dll` 放进 `PlugIn\PAINT`，CSP 启动时自动加载，不需要注入。
- **注入形态（开发调试）**：`csp_main_color_bridge.dll` 由外部脚本注入已运行的 CSP，改代码不用重启。

## 1. 架构

```
外部进程 ── 命名管道 \\.\pipe\CSPMainColorBridgeV4（JSON Lines）──▶ CSP 进程内的 DLL
                                                                    │
                                                                    ├─ RVA 0x1BFE280  读 saver → RGB
                                                                    └─ RVA 0x1C00B40  提交索引 0 主色
```

不使用官方 SDK，不修改 CSP 安装目录里的任何既有文件。DLL 加载后起 3 个管道线程，空闲时全部阻塞在 `ConnectNamedPipe`/`ReadFile`，CPU 占用为 0。

## 2. 文件

| 路径 | 说明 |
| --- | --- |
| `bridge/plugin/csp_color_plugin.cpp` | 插件形态源码（含 `TriglavPluginCall` 导出） |
| `bridge/plugin/csp_color_plugin.rc` | 版本资源（5.1.2.0 / CELSYS），过插件校验必需 |
| `bridge/build/compile_plugin.bat` | 编译插件，输出 `bridge/build/plugin/CSPColorBridge.dll` |
| `bridge/src/csp_main_color_bridge.cpp` | 注入形态源码 |
| `bridge/build/compile_bridge.bat` | 编译注入版 |
| `bridge/client/csp_main_color_client.py` | 外部 Python 客户端 |
| `bridge/bench/bench_client.py` | 延迟基准 |
| `research/tools/inject.py` | 注入器（开发用） |

## 3. 协议

一行一条 UTF-8 JSON，一问一答，同一条连接可连发多条。

| 请求 | 响应 |
| --- | --- |
| `{"op":"get"}` | `{"ok":true,"rgb":[r,g,b]}` |
| `{"op":"set","rgb":[r,g,b]}` | `{"ok":true,"rgb":[r,g,b]}`（写后读回值） |
| `{"op":"ping"}` | `{"ok":true,"pong":true}` |
| 非法请求 | `{"ok":false,"error":"invalid request"}` |
| 版本不匹配 | `{"ok":false,"error":"unsupported CSP build"}` |
| 模型还没初始化 | `{"ok":false,"error":"color model not ready"}` |

## 4. 构建与安装

插件形态：

```bat
bridge\build\compile_plugin.bat
:: 把 bridge\build\plugin\CSPColorBridge.dll 复制到
::   D:\Painting\CELSYS\CLIP STUDIO 1.5\CLIP STUDIO PAINT\PlugIn\PAINT\
:: 重启 CSP
python bridge\client\csp_main_color_client.py get
```

注入形态（开发用）：

```bat
bridge\build\compile_bridge.bat
python research\tools\inject.py bridge\build\csp_main_color_bridge.dll
```

## 5. 插件形态的关键点

- **过校验**：`PlugIn\PAINT` 下的 DLL 在 CSP 启动时全部加载。校验只看版本资源（5.1.2.0 / CELSYS）；没有版本资源会被拒绝。
- **按成功初始化**：`TriglavPluginCall(int* status, void** instance, uint32_t command, void* host)` 的 `0x101`（创建实例）写 `*instance` 为一块 0x40 字节不透明实例、`*status = 0`，不注册任何滤镜；`0x102` 释放；其余命令（含 `0x201` 滤镜注册）按成功返回、不做任何事。滤镜列表不会多出项目。
- **启动提示框（已解决）**：正版插件在 `0x101` 里先向宿主查询接口版本，版本不满足就写 `*status = -1`；CSP 对 `-1` 统一走“插件不适用于当前 PAINT”分支，弹“只有 PAINT 的最新版才能使用下列文件名的插件”。我们之前为跳过注册一直返回 `-1`，所以每次启动必弹；改成成功初始化后提示消失（2026-12-05 实机验证）。插件目录里放空文件 `CSPColorBridge.refuse_init` 可退回 `-1` 的旧行为。
- **防止卸载**：`GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_PIN)` 把自身钉在进程里，避免宿主释放插件时管道线程代码被卸载。
- **日志**：`%LOCALAPPDATA%\CSPColorBridge\csp_color_plugin.log`，不在安装目录写任何东西。

## 6. 安全校验与容错

- 启动时校验三处代码前缀：模型 vtable 首方法、读函数、写函数。任一不匹配就拒绝服务，不调用内部地址。
- 模型实例惰性定位：第一次请求时才扫描（约 0.3 s / 1 GB 内存），启动阶段不扫描。
- 候选校验：模型 vtable 正确 + 索引 ≤ 1 + saver 数组首 8 字节是模块内 vtable。最后一条用来排除栈上的临时数据（实测出现过误报，加这条后消失）。
- 找到的模型失效时立即重扫，不等 3 秒节流；扫描无果才节流 3 秒，避免反复扫内存。
- 模型访问有临界区保护；内部函数调用包在 SEH 里，异常只让本次请求失败。

## 7. 实测（2026-12-05）

注入形态，CSP PID 30184：

| 项 | 结果 |
| --- | --- |
| 注入脚本耗时（含 Python 启动） | ≈ 250 ms |
| 注入到可服务（含模型扫描） | ≈ 530 ms |
| `ping` 持久连接 | p50 0.023 ms / p95 0.042 ms |
| `get` 持久连接 | p50 0.026 ms / p95 0.040 ms |
| `set` 同色写回，持久连接 | p50 0.030 ms / p95 0.055 ms |
| 每次新建连接的 `get` | p50 0.098 ms / p95 0.136 ms |

插件形态，CSP PID 27156（重启后从 `PlugIn\PAINT` 加载）：

| 项 | 结果 |
| --- | --- |
| 启动提示框 | 已修复：按成功初始化返回，提示不再出现（2026-12-05 实机验证） |
| 加载 | 日志确认模块路径为 `...\PlugIn\PAINT\CSPColorBridge.dll` |
| `ping` / `get` / `set` | 全部成功，读回 `(126,100,107)` 与界面一致 |
| 空载 CPU（5 秒采样） | 0.000 s |

界面刷新是异步的：`set` 返回只代表 CSP 已提交状态并发通知，重绘由 CSP 的 UI 线程在下一帧完成，接口不等待重绘。

## 8. 能力边界

- 只有**主色**（索引 0）；子色在同一数组索引 1，未暴露。
- 只有 8-bit RGB；内部 16-bit，写入按 `b * 0x0101` 复制，读回量化，误差 ±1/255。
- 只支持 5.1.1.0 x64；版本不符时拒绝调用。
- 插件形态已按成功初始化返回，启动不再弹提示框；注入形态需要每次重启后重新注入。
- 无鉴权：本机任何能打开该管道的进程都能改色。
- 内部提交函数在我们的线程执行，不是 CSP UI 线程。读是纯读；写实测稳定，但属于跨线程调用内部状态，存在理论上的竞争风险。

## 9. 两种形态取舍

| | 插件形态 | 注入形态 |
| --- | --- | --- |
| 启动加载 | 自动 | 手动 |
| 需要动安装目录 | 是（用户放置） | 否 |
| 每次启动提示框 | 无（成功初始化，2026-12-05 验证） | 无 |
| 改代码后验证 | 需重启 CSP | 直接注入 |
| 稳定性 | 已验证可用 | 已验证可用 |

交付用插件形态；开发调试用注入形态。
