# CHANGELOG

## 0.1.0 — 2026-12-06

- 首个版本：官方 FilterPlugIn SDK 滤镜，调用 BEN3 输出黑白图（主体黑、背景白），DLL + JSON 配置，支持相对模型路径。
- 失败一律只写日志并返回 `Failed`，不弹系统窗口。
- 按官方滤镜顺序补齐初始化（`hostVersion >= 1` 继续、必设属性回调、不调用 `setItemStoreValueProc`），修复打开滤镜/刷新属性时的 BEX64。
- 移除图层像素数硬限制，改为按宿主分块读取、缩小采样与写回；羽化值改在 `ProcessStateStart` 后读取。
- 新增插件侧空闲自动卸载：最后一次推理后空闲 10 分钟 `POST /unload`，失败 5 分钟后重试，退出时 join 线程。
- 新增打包版 `Ben3CutoutBundled.dll`：DLL 同目录带服务与模型，不需要 JSON；运行库改名 `.bin` 避开 CSP 扫描，首次运行生成真实 DLL 名；CSP 退出停服务，崩溃由 Job 回收。
- 滤镜显示名改为 `BEN3 抠图`。
