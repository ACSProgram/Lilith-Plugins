# Changelog

- 2026-12-06：初版。官方 FilterPlugIn SDK 滤镜，调用 BEN3 输出黑白图（主体黑、背景白），DLL + JSON 配置，支持相对模型路径和完整失败处理。
- 2026-12-06：崩溃修复。对照 `PlugIn\PAINT` 里的官方滤镜（Dust/GaussBlur）反汇编后确认：
  1. 官方滤镜要求 `hostVersion >= 2`，原版只检查 >=1；
  2. 官方滤镜一定会设置属性回调 `setPropertyCallBackProc`，原版没设，CSP 打开滤镜/刷新属性时调用空指针，表现为 BEX64 / c0000005 / 在地址 0 执行；
  3. 本项目在 CSP 5.1.1.0 上调用 `PropertyService2::setItemStoreValueProc` 会导致属性面板崩溃，因此不调用；
  4. 官方滤镜不调用 `setUseBlankImageProc`。
  已按官方顺序补齐：创建属性 → `setPropertyProc` → `setPropertyCallBackProc`（空回调返回 NoModify）→ 释放属性；并加上每个初始化步骤的日志，便于再次定位。
- 2026-12-06：失败提示改为 CSP 内部处理。官方 FilterPlugIn SDK 没有提供插件调用宿主对话框/消息框的接口，`PlugIn\PAINT` 里的官方滤镜也只返回 `Failed`、不弹 MessageBox。已删除所有 `MessageBoxW` 和 `showErrorDialog` 配置，失败只写日志并返回 `Failed`，不再弹系统窗口。
- 2026-12-06：修复退出卸载后的 422。`/health` 的 `models` 只记录最近加载选中的设备，`/unload` 后仍会列着 BEN3；旧逻辑据此误判“已加载”，跳过 `/load`，推理就收到 `Model 'BEN3' has not been loaded`。现在 `/health` 只用来确认服务可达，首轮一定走 `/load`。
- 2026-12-06：CSP 正常退出时，`ModuleTerminate` 会先停空闲线程，再用 2 秒短超时补一次 `POST /unload`；强制结束或崩溃退出无法执行插件代码，仍可能留下模型。
- 2026-12-06：滤镜显示名从 `BEN3 抠图（黑白）` 改为 `BEN3 抠图`。
- 2026-12-06：修复打包版被 CSP 递归扫描子目录 DLL 的问题。`OnnxRuntimeEngine` 里的运行库改成 `.bin`（原名去掉 `.dll`），启动前在 `PlugIn\Ben3CutoutRuntime` 生成真实 `.dll` 名（同盘硬链接，失败再复制），PAINT 里只剩插件 DLL 和模型。
- 2026-12-06：新增独立的打包版 `Ben3CutoutBundled.dll`。DLL 同目录带 `OnnxRuntimeEngine\` 和 `model\`，不再需要 JSON；首次滤镜自动启动服务、自动选端口，CSP 退出时停进程，崩溃时由 Job 对象兜底杀子进程。外部服务版代码和产物不变。
- 2026-12-06：新增插件侧空闲自动卸载。`idleUnloadMs` 默认 600000（10 分钟），后台线程在最后一次推理后空闲到点就 `POST /unload {"name":"BEN3"}`；推理与卸载共用锁，卸载失败 5 分钟后重试，退出时 join 线程。服务端代码未改。
- 2026-12-06：移除图层像素数硬限制，继续通过宿主分块读取、缩小采样和写回；BEN3 推理仍使用单张最长边不超过 1024 的输入图。移除已知会导致 CSP 属性面板崩溃的参数持久化调用。
- 2026-12-06：修正羽化值读取时序，在 `ProcessStateStart` 后读取当前属性值；源图按宿主分块缩小与写回，超大图可处理。
