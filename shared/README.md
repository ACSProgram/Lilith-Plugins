# shared — 源码级共享层

只放多个插件真正共用的宿主胶水。共享层不产出 helper DLL：CSP 启动会加载 `PlugIn\PAINT` 下每个 DLL，多一个文件既会被当插件扫描，也让部署从 1 个 DLL 变成 2 个。各插件构建时把自己的 `shared/*/*.cpp` 编进 DLL。

## 目录

| 目录 | 内容 | 使用方 |
| --- | --- | --- |
| `sdk/` | 官方 TriglavPlugInSDK 头文件，全仓唯一一份，不要修改 | 四个滤镜 |
| `io/` | 模块实例、DLL 目录、日志（时间戳 + 8 MB 轮转）、UTF-8 转换、`Fail` / `SoftSkip` | 三个滤镜 |
| `entry/` | `DllMain`、`TriglavPluginCall` 分发、模块初始化/终止、`FilterTerminate` 日志 | 三个滤镜 |
| `props/` | 声明式属性面板（`PropItem` 表）与回调门控（`PanelState`） | 三个滤镜 |
| `host/` | 图层解析、分块 gather/scatter、选区混合、直写快路径、整图预处理、`Start/Continue/End` 协议 | 四个滤镜 |
| `tests/` | 不加载 CSP 的 mock host 与分块引擎自测 | 只用于离线验证 |

Ben3Cutout 是部分接入：用 `sdk` 与 `host`，入口与日志保留自己的实现（它要读 JSON 配置并允许覆盖日志路径）；`host` 只依赖 `io` 里的 `lilith::LogLine`，所以 Ben3 不编 `io/*.cpp`，而是在插件里定义这个函数转发到自己的日志文件。`host` 其余部分不要引入新的 `io` 依赖，否则 Ben3 也要跟着编 `io`。ColorBridge 完全不接共享层。

## 边界

- 加代码的前提是**至少两个插件真的在用**；只服务一个插件的逻辑留在插件里。
- 只抽宿主胶水。滤镜算法、参数语义、LUT 缓存、色相表、ONNX 推理、HTTP、打包进程生命周期都不进共享层。
- 共享层源码保持 `/W4` 零警告；测试程序由 `build_exe.bat` 单独开宏，不要在共享层里加。
- `tests/` 不编进任何 DLL。
- 共享层改动先跑 `tests/build/compile_test.bat` → `host_selftest.exe`，再跑受影响插件的自测。

构建参数、版本来源与详细宿主结论见 `../docs/plugin-dev.md`。
