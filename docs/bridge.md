# 主色桥接实现

两种形态，共用同一套代码和协议：

- **插件形态（交付形态）**：`CSPColorBridge.dll` 放进 `PlugIn\PAINT`，CSP 启动时自动加载，不需要注入。
- **注入形态（开发调试）**：`csp_main_color_bridge.dll` 由外部脚本注入已运行的 CSP，改代码不用重启。

## 1. 架构

```
外部进程 ── 命名管道 \\.\pipe\CSPMainColorBridgeV4（JSON Lines）──▶ CSP 进程内的 DLL
                                                                    │
                                                                    ├─ 管道线程：解析请求、定位模型/历史，校验候选
                                                                    │
                                                                    └─ SendMessageTimeout ──▶ CSP UI 线程（子类化主窗口 WndProc）
                                                                          ├─ RVA 0x1BFE280  读 saver → RGB（索引 0/1）
                                                                          └─ RVA 0x1C00B40  提交（type 1，第二参数 = 索引）
```

不使用官方 SDK，不修改 CSP 安装目录里的任何既有文件。DLL 加载后起 6 个管道线程，每个线程持有一个管道实例，空闲时全部阻塞在 `ConnectNamedPipe`/`ReadFile`，CPU 占用为 0；即最多 6 个并发连接。

所有 CSP 内部颜色函数（读、写、历史解码）都编组到 CSP UI 线程执行：管道线程只做内存扫描和候选校验，然后通过 `RegisterWindowMessageW` + `SendMessageTimeout`（500 ms，`SMTO_ABORTIFHUNG`）把调用交给 UI 线程。这样内部状态只被一个线程碰，跨线程的撕裂、通知回调线程错位和模型生命周期竞争都不再存在。

## 2. 文件

| 路径 | 说明 |
| --- | --- |
| `bridge/plugin/csp_color_plugin.cpp` | 插件形态源码（含 `TriglavPluginCall` 导出） |
| `bridge/plugin/csp_color_plugin.rc` | 版本资源（5.1.2.0 / CELSYS），过插件校验必需 |
| `bridge/build/compile_plugin.bat` | 编译插件，输出 `bridge/build/plugin/CSPColorBridge.dll` |
| `bridge/src/csp_main_color_bridge.cpp` | 注入形态源码 |
| `bridge/build/compile_bridge.bat` | 编译注入版 |
| `bridge/client/csp_main_color_client.py` | 外部 Python 客户端 |
| `bridge/client/csp_event_client.py` | 事件通道客户端：注册热键、订阅事件 |
| `bridge/plugin/hotkey_parse.h` | 热键字符串解析（纯函数，可离线测试） |
| `bridge/test/hotkey_parse_test.cpp` | 解析测试；`bridge/build/compile_test.bat` 构建并运行 |
| `bridge/bench/bench_client.py` | 延迟基准 |
| `research/tools/inject.py` | 注入器（开发用） |

## 3. 协议

一行一条 UTF-8 JSON，一问一答，同一条连接可连发多条。以下协议只适用于插件形态；注入形态还是旧版，只支持 `get`/`set`/`ping`，且没有 UI 线程编组。

| 请求 | 响应 |
| --- | --- |
| `{"op":"get"}` | `{"ok":true,"rgb":[r,g,b]}`（主色，saver 索引 0） |
| `{"op":"get_sub"}` | `{"ok":true,"rgb":[r,g,b]}`（副色，saver 索引 1） |
| `{"op":"set","rgb":[r,g,b]}` | `{"ok":true,"rgb":[r,g,b]}`（写后读回值） |
| `{"op":"set_sub","rgb":[r,g,b]}` | `{"ok":true,"rgb":[r,g,b]}`（写副色；不通知界面，见第 8 节） |
| `{"op":"history","limit":N}` | `{"ok":true,"colors":[[r,g,b],...],"count":N}`，最新在前，N ≤ 1000 |
| `{"op":"status"}` | `{"ok":true,"active":0,"main":[r,g,b],"sub":[r,g,b]}`；`active` 0=主色 1=副色；副色不可读时 `sub` 为 `null` |
| `{"op":"ping"}` | `{"ok":true,"pong":true}` |
| 非法请求 | `{"ok":false,"error":"invalid request"}` |
| 版本不匹配 | `{"ok":false,"error":"unsupported CSP build"}` |
| 模型还没初始化 | `{"ok":false,"error":"color model not ready"}` |
| 副色槽不可用 | `{"ok":false,"error":"sub color unavailable"}` |
| 历史不可用 | `{"ok":false,"error":"color history unavailable"}` |
| UI 线程找不到/失效 | `{"ok":false,"error":"ui thread unavailable"}` |
| UI 线程 500 ms 内没接 | `{"ok":false,"error":"ui thread busy"}`（UI 忙时重试） |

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
- 读、写、历史解码全部在 CSP UI 线程执行，内部状态只被一个线程碰；模型/历史的定位与候选校验在工作线程做。
- 每次调用先登记到指针表，窗口过程只处理登记过的指针；外部进程即使知道注册消息号，发来的伪造消息也会被丢弃，不会解引用野指针。
- 调用块用引用计数（调用方 + 窗口消息）管理：超时但消息仍在队列时由窗口过程释放，其余失败路径由调用方释放，成功后两方各释放一次。
- 内部函数调用包在 SEH 里，异常只让本次请求失败。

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

主色写现在同步在 UI 线程执行：同色写不触发刷新，约 0.17 ms；真实变色要等 CSP 提交并重绘，单次 1.6–11.8 ms（取决于当时 UI 是否正在忙）。

### 2026-12-05 v6 实测（插件形态，PID 36076，DLL 167,424 B / SHA256 `B0C8DE45…E02A61`）

CSP EX 5.1.1.0 x64，客户端全部走持久连接。

| 项 | 结果 |
| --- | --- |
| 主色 `get` / `set` 往返 | 一致，读回与写入逐字节相同 |
| 副色 `get_sub` / `set_sub` 往返 | 一致，索引 1 写入后立即读回正确 |
| `history` 1000 项 | count=1000，15,019 B，16.6 ms（客户端逐字节读是主要开销） |
| 100 Hz 交替 `get`/`get_sub` 10 s | 1000 次，0 错误，p50 0.168 ms / p99 0.473 ms / max 0.689 ms |
| 100 Hz `set_sub` 变色 10 s | 1000 次，0 错误，p50 0.176 ms / p99 0.601 ms / max 1.892 ms |
| 100 Hz `set` 同色 3 s | 300 次，0 错误，p50 0.174 ms / p99 0.368 ms |
| 100 Hz `set` 变色 3 s | 300 次，0 错误，p50 1.599 ms / p99 7.548 ms / max 8.503 ms；另一轮 UI 同时在忙时 p50 11.8 ms / max 31.8 ms |
| 6 个客户端混合压测 8 s | 4,080 次请求，0 错误，p50 0.608 ms / p99 8.246 ms / max 11.167 ms |
| 压测期间 CSP 主窗口 `WM_NULL` 往返 | p50 0.15 ms / max 8.4 ms（界面未卡死） |
| 撕裂检查（1 写 A/B + 1 读，3 s） | 398 次读，全部等于 A 或 B，0 个中间值 |
| `status` ↔ `get`/`get_sub` | 一致；界面切到副色后 `active` 由 0 变 1，主/副色值不变 |
| 100 Hz `status` 5 s | 500 次，0 错误，p50 0.230 ms / p99 1.579 ms |
| 日志增量 | 全程仅 445 B（只有生命周期行，无失败记录） |
| 压测后 CSP | Responding=True，488 MB 工作集，69 线程 |

## 8. 能力边界

- 主色与副色（saver 索引 0/1）可读可写；颜色历史只读，最多 1000 项，最新在前。
- `status` 只读：返回模型 `+0x70` 的当前选中槽和两个 saver 的值，不改选中状态。
- 颜色历史是“用过的颜色”记录：桥接写入不会追加历史（实测 `set` 后 `history[0]` 不变），`history[0]` 也不保证等于当前主色。
- 副色通常不是当前选中槽：写索引 1 只更新 saver，不触发 CSP 的提交通知，界面副色块不会立即刷新（本次未截图核对，按内部函数的通知语义推断）。
- 只有 8-bit RGB；内部 16-bit，写入按 `b * 0x0101` 复制，读回量化，误差 ±1/255。
- 只支持 5.1.1.0 x64；版本不符时拒绝调用。
- 插件形态按成功初始化返回，启动不弹提示框；注入形态每次重启后需要重新注入。
- 管道服务端 6 个实例，最多 6 个并发连接；第 7 个连接会在客户端重试约 120 ms 后拿到 `WinError 231`。本地单个客户端使用时不会碰到。
- 主色真实变色写的 UI 成本是 1.6–11.8 ms/次，持续高频变色时实际上限约 60–600 次/秒，低于 100 Hz；这是 CSP 重绘的成本，不是桥接的锁竞争。
- 无鉴权：本机任何能打开该管道的进程都能改色。

## 9. 两种形态取舍

| | 插件形态 | 注入形态 |
| --- | --- | --- |
| 启动加载 | 自动 | 手动 |
| 需要动安装目录 | 是（用户放置） | 否 |
| 每次启动提示框 | 无（成功初始化，2026-12-05 验证） | 无 |
| 改代码后验证 | 需重启 CSP | 直接注入 |
| 稳定性 | 已验证可用 | 已验证可用 |

交付用插件形态；开发调试用注入形态。

## 10. 事件通道（热键）

请求管道之外另开一条连接，只用来推事件：`\\.\pipe\CSPColorBridgeEvents`。同一个 DLL、同一行一条 JSON，但职责分开——请求管道一问一答，这条只做订阅与推送。

连接后服务端先发：

```json
{"event":"hello","protocol":1,"armed":false}
```

客户端注册热键：

```json
{"op":"bind","id":"ps.open","keys":"S","swallow":false}
```

回执：

```json
{"ok":true,"id":"ps.open","keys":"S","swallow":false,"armed":true}
```

命中时推：

```json
{"event":"hotkey","id":"ps.open","keys":"S","vk":83,"swallowed":false,"at":123456}
```

其他请求：`{"op":"unbind","id":"ps.open"}`、`{"op":"clear"}`、`{"op":"list"}`、`{"op":"ping"}`。

规则：

- **只在 CSP 有焦点时触发**。键盘钩子用 `SetWindowsHookEx(WH_KEYBOARD)` 装在 CSP 的 UI 线程上，不是全局热键；CSP 在后台时该线程不收到按键，事件自然不发生。
- **修饰键精确匹配**。绑定 `S` 时按 `Ctrl+S`、`Shift+S`、`Alt+S` 都不触发；绑定 `Ctrl+S` 时按 `Ctrl+Shift+S` 也不触发。这是基础防误触。
- 允许单键；自动重复只算一次。
- 绑定跟随连接：断开即撤销，不留幽灵热键。
- `swallow:true` 时吞掉该键的 keydown/keyup，CSP 自己收不到；默认不吞。
- 钩子**懒安装**：没有任何绑定时不装钩子，插件加载后对 CSP 零影响。装上后不卸载，空表时只是每次按键多一次空循环。
- 上限：64 条绑定、4 个并发事件客户端；事件环形队列 128 条，满了丢弃，绝不阻塞 CSP 输入。

已知边界：

- 不判断文本输入焦点，因此在 CSP 的文本框里打字也会触发单键绑定。焦点级防误触需要另找 CSP 的判据（`PWKeyboardDispatcher` 一类），本轮未做。
- 只覆盖 CSP 主窗口所在线程；打开外部文件对话框时不触发。
- 事件通道无鉴权，本机任何进程都能连。

状态：2026-12-05 已编译、`hotkey_parse` 单测通过；**未在 CSP 实机验证**（当时 CSP 正被逆向占用，未注入、未重启）。
