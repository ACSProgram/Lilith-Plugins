# 主色桥接实现（bridge）

## 1. 形态

```
外部进程 ── 命名管道 \\.\pipe\CSPMainColorBridgeV4（JSON Lines）──▶ 注入在 CSP 内的 DLL
                                                                      │
                                                                      ├─ RVA 0x1BFE280  读 saver → RGB
                                                                      └─ RVA 0x1C00B40  提交索引 0 主色
```

不使用官方 SDK，不修改 CSP 安装目录，注入由外部脚本完成。DLL 加载后在 CSP 进程内起一个线程扫描内存定位 `PWColorSelectionModel` 实例，再起 3 个管道服务线程。

## 2. 文件

| 路径 | 说明 |
| --- | --- |
| `bridge/src/csp_main_color_bridge.cpp` | 桥接 DLL 源码 |
| `bridge/build/compile_bridge.bat` | 编译脚本（在仓库任意位置双击/命令行执行） |
| `bridge/build/csp_main_color_bridge.dll` | 编译产物，不入库 |
| `bridge/client/csp_main_color_client.py` | 外部 Python 客户端（`get` / `set`） |
| `bridge/bench/bench_client.py` | 延迟基准脚本 |
| `research/tools/inject.py` | 注入器（`CreateRemoteThread + LoadLibraryW`） |

## 3. 协议

一行一条 UTF-8 JSON，一问一答。管道断开即结束会话；同一条连接可连续发多条请求。

| 请求 | 响应 |
| --- | --- |
| `{"op":"get"}` | `{"ok":true,"rgb":[r,g,b]}` |
| `{"op":"set","rgb":[r,g,b]}` | `{"ok":true,"rgb":[r,g,b]}`（写后读回值） |
| `{"op":"ping"}` | `{"ok":true,"pong":true}` |
| 非法请求 | `{"ok":false,"error":"invalid request"}` |
| 版本/模型不匹配 | `{"ok":false,"error":"unsupported CSP build or color model unavailable"}` |

RGB 取值 0..255。`set` 内部会写后立即读回，响应中的值就是 CSP 当前值；如果与请求值不同，说明被量化或被其他状态覆盖。

## 4. 构建与使用

```bat
:: 编译（任意目录）
bridge\build\compile_bridge.bat

:: 注入到正在运行的 CSP（管理员权限的 CSP 需要管理员终端）
python research\tools\inject.py bridge\build\csp_main_color_bridge.dll

:: 读写
python bridge\client\csp_main_color_client.py get
python bridge\client\csp_main_color_client.py set 120 80 200
```

日志写在 DLL 同目录的 `csp_main_color_bridge.log`，记录启动参数与每次 get/set 结果。

## 5. 安全校验与容错

- 启动时校验三处代码前缀：模型 vtable 首方法、读函数、写函数。任一不匹配就拒绝服务，不调用内部地址。
- 实例地址每次启动重新扫描，不用上一次会话的绝对地址。
- 模块基址从 `GetModuleHandleW(nullptr)` 取，CSP 重定位/ASLR 后自动适配。
- 模型访问有临界区保护；读函数与写函数的调用包在 SEH 里，异常时返回错误而不是拖垮进程。
- 管道 3 个实例，客户端在服务端重建实例的空隙会自动重试，单个客户端不会因为"管道忙"失败。
- 注入时扫描约 1 GB 内存，约 0.3 s；这段时间内请求会失败（可以先用 `ping` 等待就绪）。

## 6. 实测（2026-12-05，CSP PID 30184，EX 5.1.1.0 x64）

| 项 | 结果 |
| --- | --- |
| 注入脚本耗时（含 Python 启动） | ≈ 250 ms |
| 注入到可服务（含模型扫描） | ≈ 530 ms |
| `ping`，持久连接 | p50 0.023 ms / p95 0.042 ms |
| `get`，持久连接 | p50 0.026 ms / p95 0.040 ms |
| `set`（写回当前同色），持久连接 | p50 0.030 ms / p95 0.055 ms |
| 每次新建连接的 `get` | p50 0.098 ms / p95 0.136 ms |
| 早期单实例版本 + 逐字节读取客户端 | p50 ≈ 2.5 ms |

差异来源：早期版本只有 1 个管道实例，客户端在服务端断开/重建的空隙会撞上"管道忙/找不到"，靠 2 ms 重试等待；改成 3 个常驻实例后一次性调用降到 0.1 ms 量级。颜色读写本身只有几十微秒，瓶颈在管道连接与 Python 进程启动（CLI 单次调用另计约 100 ms 解释器启动）。

界面刷新是**异步**的：`set` 返回只代表 CSP 已提交状态并发出通知，重绘由 CSP 自己的 UI 线程在下一帧完成，接口不等待重绘。画笔/调色板与模型同源，所以状态一致。

## 7. 能力边界

- 只有**主色**（`PWColorSelectionModel` 索引 0）。子色在同一数组的索引 1，尚未暴露。
- 只有 8-bit RGB。内部是 16-bit 通道，写入时按 `b * 0x0101` 复制，读回再量化，理论误差 ±1/255。
- 只支持 CPS EX 5.1.1.0 x64。升级后 RVA 和签名都会变，桥接会主动拒绝而不是乱写。
- 不持久：CSP 重启后 DLL 消失，需要重新注入（或改用插件目录方案，见下）。
- 无鉴权：本机任何能打开该管道的进程都能改颜色。
- 调用 CSP 内部提交函数发生在管道线程，不是 CSP UI 线程。实测稳定，但属于跨线程调用内部状态，极端情况下仍可能与 UI 竞争；临界区只保护桥接自身。

## 8. 与"放进插件文件夹"的对比

| | 运行时注入（当前） | 插件目录 DLL |
| --- | --- | --- |
| 加载时机 | 手动，随时 | CSP 启动时自动 |
| 需要改安装目录 | 否 | 是（用户自己放/删） |
| 过校验 | 不涉及 | 需要版本资源 + `TriglavPluginCall` 导出 |
| 宿主稳定性 | 已验证 | 未验证：导出必须转发给正版插件实现，否则 CSP 启动崩溃 |
| 升级影响 | 手动重注入 | 可能被 CSP 更新覆盖 |

结论：机制上可以不用动态注入，但需要解决 `TriglavPluginCall` 的转发；在此之前目录方案不可交付。
