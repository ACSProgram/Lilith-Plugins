# 主色桥接实现

两种形态，共用同一套代码和协议：

- **插件形态（交付形态）**：`CSPColorBridge.dll` 放进 `PlugIn\PAINT`，CSP 启动时自动加载，不需要注入。
- **注入形态（开发调试）**：`csp_main_color_bridge.dll` 由外部脚本注入已运行的 CSP，改代码不用重启。

## 1. 架构

```
外部进程 ── 命名管道 \\.\pipe\CSPMainColorBridgeV4（JSON Lines）──▶ CSP 进程内的 DLL
                                                                    │
                                                                    ├─ 管道线程：解析请求、定位模型/历史，校验候选、登记调用
                                                                    │  PostThreadMessage / PostMessage(WM_NULL) 唤醒 UI 线程
                                                                    │
                                                                    └─ WH_GETMESSAGE 钩子（装在该 UI 线程上）
                                                                          ├─ RVA 0x1BFE280  读 saver → RGB（索引 0/1）
                                                                          └─ RVA 0x1C00B40  提交（type 1，第二参数 = 索引）
```

不使用官方 SDK，不修改 CSP 安装目录里的任何既有文件，也不改主窗口的窗口过程、样式和属性。DLL 加载后起 6 个管道线程，每个线程持有一个管道实例，空闲时全部阻塞在 `ConnectNamedPipe`/`ReadFile`，CPU 占用为 0；即最多 6 个并发连接。

另有一条只做订阅与推送的管道 `\\.\pipe\CSPColorBridgeEvents`（热键事件，见第 10 节）：它不参与请求应答，重叠写 + 每客户端队列，一个不读的客户端不会影响其他客户端。

所有 CSP 内部颜色函数（读、写、历史解码）都编组到 CSP UI 线程执行：管道线程只做内存扫描和候选校验，把调用块登记进指针表，然后 Post 一条 `WM_NULL` 唤醒 UI 线程；装在 CSP 该线程上的 `WH_GETMESSAGE` 钩子在它的 `GetMessage`/`PeekMessage` 里取出登记项、执行、`SetEvent`。这样内部状态只被一个线程碰，跨线程的撕裂、通知回调线程错位和模型生命周期竞争都不再存在。

**这里不子类化主窗口**（旧版用 `SetWindowLongPtrW(GWLP_WNDPROC)` + 注册消息，会与 CSP 自身的 comctl32 子类链互相调用，导致 0xC00000FD 栈溢出崩溃，见第 11 节）。主窗口只用来定位“哪个线程是 UI 线程”和给编辑门控取线程号，全程只读。

## 2. 文件

| 路径 | 说明 |
| --- | --- |
| `bridge/plugin/csp_color_plugin.cpp` | 插件形态源码（含 `TriglavPluginCall` 导出） |
| `bridge/plugin/csp_color_plugin.rc` | 版本资源，过插件校验必需；位号只在 `bridge/plugin/version.h` 定义 |
| `bridge/build/compile_plugin.bat` | 编译插件，输出 `bridge/build/plugin/CSPColorBridge.dll` |
| `bridge/src/csp_main_color_bridge.cpp` | 注入形态源码 |
| `bridge/build/compile_bridge.bat` | 编译注入版 |
| `bridge/client/csp_main_color_client.py` | 外部 Python 客户端 |
| `bridge/client/csp_event_client.py` | 事件通道客户端：注册热键、订阅事件 |
| `bridge/build/run_hotkey_test.bat` | 热键手工测试的循环启动脚本（客户端断开后自动重连） |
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
| UI 线程找不到/失效 | `{"ok":false,"error":"ui thread unavailable"}`（钩子装不上、主窗口已不属于原线程，或挂载失败后的 1.5 s 冷静期内又来请求） |
| UI 线程 500 ms 内没接 | `{"ok":false,"error":"ui thread busy"}`（UI 忙时重试；超时的那次调用可能仍会在 UI 线程上执行完，只是结果被丢弃，`set` 需要自行以读回为准） |
| 并发调用超过 64 条 | `{"ok":false,"error":"too many pending calls"}`（等前一批完成再发） |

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

- **过校验**：`PlugIn\PAINT` 下的 DLL 在 CSP 启动时全部加载。校验只看「有没有版本资源」，位号不敏感；没有版本资源会被拒绝。
- **按成功初始化**：`TriglavPluginCall(int* status, void** instance, uint32_t command, void* host)` 的 `0x101`（创建实例）写 `*instance` 为一块 0x40 字节不透明实例、`*status = 0`，不注册任何滤镜；`0x102` 释放；其余命令（含 `0x201` 滤镜注册）按成功返回、不做任何事。滤镜列表不会多出项目。
- **启动提示框（已解决）**：正版插件在 `0x101` 里先向宿主查询接口版本，版本不满足就写 `*status = -1`；CSP 对 `-1` 统一走“插件不适用于当前 PAINT”分支，弹“只有 PAINT 的最新版才能使用下列文件名的插件”。我们之前为跳过注册一直返回 `-1`，所以每次启动必弹；改成成功初始化后提示消失（2026-12-05 实机验证）。插件目录里放空文件 `CSPColorBridge.refuse_init` 可退回 `-1` 的旧行为。
- **不碰主窗口过程**：只读地读主窗口所属线程号，不改 `GWLP_WNDPROC`、不改窗口样式/属性、不给窗口挂自己的消息号。CSP 的窗口过程链由它自己和 comctl32 管理，插件不参与。
- **防止卸载**：`GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_PIN)` 把自身钉在进程里，避免宿主释放插件时管道线程和钩子代码被卸载。
- **日志**：`%LOCALAPPDATA%\CSPColorBridge\csp_color_plugin.log`，不在安装目录写任何东西。

## 6. 安全校验与容错

- 启动时校验三处代码前缀：模型 vtable 首方法、读函数、写函数。任一不匹配就拒绝服务，不调用内部地址。
- 模型实例惰性定位：第一次请求时才扫描（约 0.3 s / 1 GB 内存），启动阶段不扫描。
- 候选校验：模型 vtable 正确 + 索引 ≤ 1 + saver 数组首 8 字节是模块内 vtable。最后一条用来排除栈上的临时数据（实测出现过误报，加这条后消失）。
- 找到的模型失效时立即重扫，不等 3 秒节流；扫描无果才节流 3 秒，避免反复扫内存。
- 读、写、历史解码全部在 CSP UI 线程执行，内部状态只被一个线程碰；模型/历史的定位与候选校验在工作线程做。
- **编组入口是线程钩子，不是窗口消息**：`SetWindowsHookExW(WH_GETMESSAGE, …, 该 UI 线程 id)`，回调在该线程 `GetMessage`/`PeekMessage` 取到消息时执行，不经过任何窗口过程。唤醒只用 `WM_NULL`（线程消息 + 主窗口消息各一条），无参数，外部进程无法用它伪造调用。
- **钩子只由一个常驻线程安装**：`SetWindowsHookEx` 的钩子归安装它的线程所有，安装线程一退出系统就撤掉，所以挂载/重挂只发生在 `UiHookOwnerThread`（它常驻等 `g_ui_attach_wake`，启动期还会带 300/600/900/1200 ms 间隔的递增重试）。其它线程（管道、事件连接、热键）只用已挂好的钩子；需要挂载时发请求并最多等 2 s（按挂钟计时，不受 `Sleep` 精度影响），`AttachUiHook` 里另有“非 owner 直接拒绝”的断言。事件连接线程是一次性的，绝不能在上面装钩子（2026-12-06 实机踩过：客户端断开后钩子消失，之后请求全部超时）。
- **挂载自检分两轮**：装好后往该线程发 `WM_NULL`（线程消息 + 窗口消息各一条），先探 60 ms，不成再等 200 ms 探 300 ms，仍接不到就换下一个候选。CSP 启动早期 UI 线程常常还没进消息循环，单轮短探针会假阴性（实机见过“探针超时 → 几毫秒后同一条线程正常收消息”）。
- **候选窗口按面积排序、跳过最小化窗口，最多 6 个（同一线程只留一个）**，第一个通过自检的候选被采用。自检只证明“这条线程在抽消息”，不证明它是承载颜色模型的 UI 线程，所以主窗口优先、按面积排序仍然重要；编辑门控也复用同一个窗口的线程号。
- 钩子回调里只有“原子读闸门计数 → 扫登记表 → 执行”三步，没活儿时开销是一条原子读；执行时会挡掉嵌套回调，由最外层把剩余调用跑完。
- 每次调用先登记到指针表（上限 64），钩子只处理表里 `PENDING` 的项；引用计数在 `g_call_lock` 内递减，减到 0 时同时摘表再释放，所以“超时但仍在 UI 线程执行”的调用不会被提前释放。
- 主窗口只用于定位 UI 线程号（编辑门控同源），插件不改它的任何状态。
- 内部函数调用包在 SEH 里，异常只让本次请求失败。

## 7. 实测摘要

插件形态已在 5.1.1.0 上实机验证读写往返、事件通道和稳定性；分版本的实测表与过程记录见 `docs/archive/bridge-tests-and-incidents.md`。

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

请求管道之外另开一条连接：`\\.\pipe\CSPColorBridgeEvents`。事件走**服务端推送**：重叠（异步）写 + 每客户端独立队列，写永远不会卡住插件线程；客户端只是按行读，不需要任何握手。

连接后服务端先发一行 hello。`armed` 表示键盘钩子已安装，`edit_gate` 表示文本编辑门控已安装：

```json
{"event":"hello","protocol":1,"armed":false,"edit_gate":false}
```

客户端注册热键：

```json
{"op":"bind","id":"ps.open","keys":"S","swallow":false}
```

回执：

```json
{"ok":true,"id":"ps.open","keys":"S","swallow":false,"armed":true}
```

之后命中才推事件；没有命中时这条管道上不会有任何数据（应答只回请求）：

```json
{"event":"hotkey","id":"ps.open","keys":"S","vk":83,"swallowed":false,"at":123456}
```

`at` 取 `GetTickCount64()`，单位毫秒、基准是系统启动时刻，不是 Unix 时间，只适合算间隔。

其他请求：`{"op":"unbind","id":"ps.open"}`、`{"op":"clear"}`、`{"op":"list"}`、`{"op":"ping"}`。

- `bind` 的 `id` 是**连接内**的名字：同一连接重复 bind 同一个 `id` 视为覆盖（换键位）；不同连接互不影响，绑定按 (连接槽, id) 区分。
- `id` 允许 `A-Za-z0-9_-.:@`，长度 1–63；键位串上限 79 字节。
- `list` 只返回本连接的绑定。
- `unbind` / `clear` 对不存在的 id 也返回 `ok:true`，可重复调用。
- 请求解析是最小扫描器：按字段名取第一个匹配、不支持转义。字段值由上面的字符集约束，够用但不要指望它兼容任意 JSON 写法。

规则：

- **只在 CSP 有焦点时触发**。用 `SetWindowsHookEx(WH_KEYBOARD_LL)` 装在插件自己的消息循环线程上，回调里判断前台窗口的进程号是否为本进程；别的程序前台时完全不处理，因此不是全局热键。
- **修饰键精确匹配**。绑定 `S` 时按 `Ctrl+S`、`Shift+S`、`Alt+S` 都不触发；绑定 `Ctrl+S` 时按 `Ctrl+Shift+S` 也不触发。这是基础防误触。
- 允许单键；自动重复只算一次。
- 绑定跟随连接：断开即撤销，不留幽灵热键。
- `swallow:true` 时吞掉该键的 keydown/keyup，CSP 自己收不到；默认不吞。
- 钩子**懒安装**：没有任何绑定时不装钩子，插件加载后对 CSP 零影响。装上后不卸载，空表时只是每次按键多一次空循环。
- 上限：64 条绑定、4 个并发事件客户端；每客户端事件队列 32 条、每条 4096 字节，满了丢最旧，绝不阻塞 CSP 输入。
- 写入是重叠 I/O：客户端不读时写请求只是挂起，不占线程；超过 3 秒仍未完成则断开该客户端，其他客户端不受影响。
- 钩子回调里**不做任何文件 I/O**：`WH_KEYBOARD_LL` 是系统级钩子，回调超过 `LowLevelHooksTimeout`（默认 300 ms）会被系统静默卸载，所以回调只做匹配、格式化和入队。被编辑态抑制的诊断日志只在 verbose 模式下写。

已知边界：

- 文本编辑态有门控：`PWEditBox` / `PWTextLayerEdit` 的 ctor/dtor 上挂硬件执行断点维护实例计数，计数 >0 时单键绑定既不触发也不吞键；退出编辑后计数回落，恢复触发。
- 门控只在 CSP 主 UI 线程生效（两个类的 ctor/dtor 都在该线程执行）；门控装失败时 `hello.edit_gate` 为 `false`，此时单键绑定在文本框里也会触发。
- 计数只靠 dtor 递减。若某次析构没被命中（异常路径），计数会停在 >0，单键热键从此一直被抑制，只能重启 CSP 恢复；日志里每 2 秒会出现一行 `hotkey suppressed while text editing`（需 verbose）。
- 事件通道无鉴权，本机任何进程都能连。
- 早期版本用同步阻塞写推送，一个停止读取的客户端会拖死整个投递线程；现已改为重叠写 + 每客户端队列，这个坑不要再回退。

状态：事件投递、快捷键不误触、多客户端隔离、编辑态门控均已实机验证；未覆盖 3 秒超时断开分支（需要写满 64KB 管道才能触发）。验证记录见 `docs/archive/bridge-tests-and-incidents.md`。

## 11. 历史故障（已归档）

编组入口的三次故障（WndProc 子类化栈溢出、钩子随安装线程退出、重挂落到一次性线程）的过程与 dump 证据见 `docs/archive/bridge-tests-and-incidents.md`；结论已并入第 5、6 节。

