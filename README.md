# CSP 插件集合

给 CLIP STUDIO PAINT EX 5.1.1.0 x64 用的滤镜/桥接插件集合，一个 git 仓库统一管理。插件彼此独立部署；四个滤镜共用源码级 `shared/` 层（Ben3Cutout 只用 `sdk` 与 `host`），并共用同一套宿主约束、构建环境和文档约定；ColorBridge 不接共享层。

## 插件一览

| 目录 | 插件 | 形态 | 当前状态 |
| --- | --- | --- | --- |
| `Ben3Cutout` | BEN3 抠图（ONNX 推理，输出黑白图） | 滤镜 DLL，外部服务版 + 打包版 | 可用；无预览，输出后需在 CSP 里做一次「亮度转不透明度」 |
| `ColorBridge` | 颜色桥：主色/副色读写、颜色历史、热键事件通道 | 进程内插件 + 本机命名管道，另有注入调试形态 | 可用；插件形态已实机验证读写往返、事件通道与稳定性 |
| `LightGrade` | LR 风格调色（曝光/对比/高光阴影/清晰度/去朦胧等） | 滤镜 DLL，带自测与照片试跑工具 | 可用；面板与预览正常 |
| `LutGrade` | `.cube` LUT 调色（3D/1D） | 滤镜 DLL，带自测 | 可用；分块处理大图，按钮选文件 + 强度，预览正常 |
| `MixGrade` | LR 混色器风格（6 固定色相带的色相/饱和度/明度） | 滤镜 DLL，带自测 | 可用；分块处理大图，6 色相带与预览正常；点颜色暂未做 |

版本号以各插件目录内的版本头为唯一来源：四个滤镜是 `plugin/version.h`，ColorBridge 是 `bridge/plugin/version.h`；本文件不重复。

## 仓库结构

```text
Plugins/
  AGENTS.md          agent 工作规则（边界、流程、git、文档约定）
  README.md          本文件：项目概览
  docs/              跨插件通用经验：CSP 插件开发、逆向方法、过程归档
  shared/            源码级共享层，编进各滤镜 DLL（见下）
  tools/             共享构建脚本与文档一致性检查
  Ben3Cutout/        抠图滤镜
  ColorBridge/       颜色桥 + 事件通道（另有 docs/ 逆向结论）
  LightGrade/        调色滤镜
  LutGrade/          LUT 调色滤镜
  MixGrade/          混色器滤镜
```

每个插件目录自带 `README.md`（该项目的定位、用法、构建、已知限制）、`CHANGELOG.md`、源码和自测；深层结论放各自的 `docs/`。

## 共享层

`shared/` 只有源码，不产出 helper DLL（CSP 会加载 `PlugIn\PAINT` 下每个 DLL，多一个文件就会被当插件扫描）：

| 目录 | 内容 |
| --- | --- |
| `shared/sdk/` | 官方 TriglavPlugInSDK 头文件，全仓唯一一份 |
| `shared/io/` | 模块实例、DLL 目录、日志（日期时间戳 + 8 MB 轮转）、UTF-8 转换 |
| `shared/entry/` | `DllMain`、`TriglavPluginCall` 分发、模块初始化/终止、`FilterTerminate` 日志 |
| `shared/props/` | 声明式属性面板构建 + 回调门控（Start 阶段抑制、同轮 Modify 合并） |
| `shared/host/` | 分块引擎：图层解析、gather/scatter、选区混合、直写快路径、Start/Continue/End 协议、整图预处理路径 |
| `shared/tests/` | 不加载 CSP 的 mock host 与分块引擎自测 |

三个滤镜（LightGrade / LutGrade / MixGrade）的入口、日志与面板也全部走共享层，插件自己只保留滤镜算法与面板项表。Ben3Cutout 使用 `shared/sdk` 与 `shared/host`（图层解析、分块写回），入口与日志仍是自己的实现（它要读 JSON 配置并允许覆盖日志路径）；ColorBridge 不接共享层。

分块引擎自测（不需要 CSP）：

```bat
shared\tests\build\compile_test.bat
shared\tests\build\host_selftest.exe
```

`tools/`：

- `vcenv.bat`：探测 Visual Studio（vswhere → `VSINSTALLDIR` → 固定路径）并初始化 x64 环境。
- `build_plugin.bat` / `build_exe.bat`：插件 DLL 与控制台程序的共享构建驱动，各插件脚本只声明参数。
- `check_docs.ps1`：文档一致性检查（版本三方一致、README 章节白名单、CHANGELOG 格式等），改动文档或版本号后必跑。

## 宿主与通用约定

- 目标宿主锁定 CLIP STUDIO PAINT EX 5.1.1.0 x64（host version 6），其他版本未验证。
- 不修改 CSP 安装目录（`D:\Painting\CELSYS`）下任何文件；DLL 由用户自己放进 `PlugIn\PAINT` 并重启。
- CSP 内的 UI 操作一律由用户执行，agent 不做 UI 测试、不模拟输入。
- 构建产物（DLL / obj / exe / 日志 / 快照 / 模型包）不入库。
- 文档只写当前状态、架构、未完成计划和必要经验，不堆历史流水账；git 与文档规则见 `AGENTS.md`。

## 快速开始

| 插件 | 构建 | 安装后入口 |
| --- | --- | --- |
| Ben3Cutout | `Ben3Cutout\build\compile.bat`（外部服务版）、`build\compile_bundled.bat`（打包版） | 滤镜 → Lilith → BEN3 抠图 |
| ColorBridge | `ColorBridge\bridge\build\compile_plugin.bat` | 无菜单；启动即加载，客户端走本机管道 |
| LightGrade | `LightGrade\build\compile.bat` | 滤镜 → Lilith → 调色（LR 风格） |
| LutGrade | `LutGrade\build\compile.bat` | 滤镜 → Lilith → LUT 调色 |
| MixGrade | `MixGrade\build\compile.bat` | 滤镜 → Lilith → 混色器（LR 风格） |

各插件的安装步骤、参数、自测命令见对应目录的 `README.md`。

## 文档地图

跨插件：

- `shared/README.md`：共享层边界、各目录职责与使用方。
- `docs/plugin-dev.md`：CSP FilterPlugIn 开发经验——插件加载与 ABI、初始化顺序、属性面板、预览协议、像素读写、色彩、失败处理、崩溃坑速查、构建环境、分块引擎与 mock host。
- `docs/reverse-engineering.md`：逆向方法——对象定位、动态验证手段、线程与消息编组、已排除方向、稳定性与记录规范。目前只有 ColorBridge 用到。
- `docs/archive/`：顶层过程记录与事故复盘（结论已提炼进正文，这里只留证据）。

各插件：

- `ColorBridge/docs/reverse-engineering.md`：颜色相关的具体 RVA 表与结论（按插件版本维护，升级后先做签名校验）。
- `ColorBridge/docs/bridge.md`：桥接架构、协议、实测数据与事故结论。
- `ColorBridge/docs/archive/`：原始过程记录。
- `MixGrade/docs/architecture.md`：参数模型、色相权重、色彩空间、管线顺序与校准方法。

## 未完成计划

- 插件级遗留问题见各插件 `README.md` 的「已知限制」，不在这里重复维护。
- `Ben3Cutout` 的入口与日志仍是自有实现，尚未接入 `shared/entry` / `shared/io`；接入前要先解决 JSON 配置与可配置日志路径。
- `ColorBridge` 不接共享层，保持独立的逆向与管道结构。
- 新增插件放在同级目录，并在本文件表格登记。
